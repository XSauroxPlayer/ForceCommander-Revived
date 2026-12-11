/* The port's renderer, game side: IDirectDraw7, IDirectDrawSurface7, IDirectDrawClipper. See dd7.h. */
#include "dd7.h"
#include "port.h"
#include "log.h"
#include <stdlib.h>

CRITICAL_SECTION g_dd7_lock;
static const IDirectDraw7Vtbl dd_vtbl;
static const IDirectDrawSurface7Vtbl surf_vtbl;
static const IDirectDrawClipperVtbl clip_vtbl;


BOOL dd7_gpu(void)
{
    if (gpu_ready()) return TRUE;
    HWND hwnd = game_window();
    if (!hwnd) {
        log_once("dd7: no game window yet for the Direct3D 9 device");
        return FALSE;
    }
    return gpu_init(hwnd);
}

/* ---- pixel formats ---- */

static void pf_of(int format, DDPIXELFORMAT *pf)
{
    ZeroMemory(pf, sizeof *pf);
    pf->dwSize = sizeof *pf;
    switch (format) {
    case GPU_FMT_D16:
        pf->dwFlags = DDPF_ZBUFFER; pf->dwZBufferBitDepth = 16; pf->dwZBitMask = 0xffff; return;
    case GPU_FMT_D24X8:
        pf->dwFlags = DDPF_ZBUFFER; pf->dwZBufferBitDepth = 32; pf->dwZBitMask = 0xffffff; return;
    case GPU_FMT_D24S8:
        pf->dwFlags = DDPF_ZBUFFER | DDPF_STENCILBUFFER; pf->dwZBufferBitDepth = 32; pf->dwStencilBitDepth = 8;
        pf->dwZBitMask = 0xffffff; pf->dwStencilBitMask = 0xff000000; return;
    }
    pf->dwFlags = DDPF_RGB;
    switch (format) {
    case GPU_FMT_A8R8G8B8: pf->dwFlags |= DDPF_ALPHAPIXELS; pf->dwRGBAlphaBitMask = 0xff000000; /* fall through */
    case GPU_FMT_X8R8G8B8: pf->dwRGBBitCount = 32; pf->dwRBitMask = 0xff0000; pf->dwGBitMask = 0xff00; pf->dwBBitMask = 0xff; break;
    case GPU_FMT_R5G6B5: pf->dwRGBBitCount = 16; pf->dwRBitMask = 0xf800; pf->dwGBitMask = 0x7e0; pf->dwBBitMask = 0x1f; break;
    case GPU_FMT_A1R5G5B5: pf->dwFlags |= DDPF_ALPHAPIXELS; pf->dwRGBAlphaBitMask = 0x8000; /* fall through */
    case GPU_FMT_X1R5G5B5: pf->dwRGBBitCount = 16; pf->dwRBitMask = 0x7c00; pf->dwGBitMask = 0x3e0; pf->dwBBitMask = 0x1f; break;
    case GPU_FMT_A4R4G4B4: pf->dwFlags |= DDPF_ALPHAPIXELS; pf->dwRGBAlphaBitMask = 0xf000;
        pf->dwRGBBitCount = 16; pf->dwRBitMask = 0xf00; pf->dwGBitMask = 0xf0; pf->dwBBitMask = 0xf; break;
    }
}

static int format_of(const DDPIXELFORMAT *pf)
{
    if (pf->dwFlags & DDPF_ZBUFFER) {
        if (pf->dwZBufferBitDepth == 16) return GPU_FMT_D16;
        return (pf->dwFlags & DDPF_STENCILBUFFER) || pf->dwStencilBitDepth ? GPU_FMT_D24S8 : GPU_FMT_D24X8;
    }
    if (!(pf->dwFlags & DDPF_RGB)) return 0;
    BOOL alpha = (pf->dwFlags & DDPF_ALPHAPIXELS) && pf->dwRGBAlphaBitMask;
    if (pf->dwRGBBitCount == 32) return alpha ? GPU_FMT_A8R8G8B8 : GPU_FMT_X8R8G8B8;
    if (pf->dwRGBBitCount == 16) {
        if (pf->dwRBitMask == 0xf800) return GPU_FMT_R5G6B5;
        if (pf->dwRBitMask == 0x7c00) return alpha ? GPU_FMT_A1R5G5B5 : GPU_FMT_X1R5G5B5;
        if (pf->dwRBitMask == 0xf00) return GPU_FMT_A4R4G4B4;
    }
    return 0;
}

static int shift_of(DWORD m) { int s = 0; if (!m) return 0; while (!(m & 1)) { m >>= 1; s++; } return s; }
static int bits_of(DWORD m) { int n = 0; while (m) { n += m & 1; m >>= 1; } return n; }

static DWORD chan_get(DWORD p, DWORD mask, DWORD fallback)
{
    if (!mask) return fallback;
    int b = bits_of(mask);
    return ((p & mask) >> shift_of(mask)) * 255 / ((1u << b) - 1);
}

static DWORD chan_put(DWORD v, DWORD mask)
{
    if (!mask) return 0;
    return (v * ((1u << bits_of(mask)) - 1) / 255) << shift_of(mask) & mask;
}

static DWORD to_argb(const DDPIXELFORMAT *pf, DWORD p)
{
    return chan_get(p, (pf->dwFlags & DDPF_ALPHAPIXELS) ? pf->dwRGBAlphaBitMask : 0, 255) << 24 |
           chan_get(p, pf->dwRBitMask, 0) << 16 | chan_get(p, pf->dwGBitMask, 0) << 8 | chan_get(p, pf->dwBBitMask, 0);
}

static DWORD from_argb(const DDPIXELFORMAT *pf, DWORD c)
{
    return chan_put(c >> 24, (pf->dwFlags & DDPF_ALPHAPIXELS) ? pf->dwRGBAlphaBitMask : 0) |
           chan_put(c >> 16 & 255, pf->dwRBitMask) | chan_put(c >> 8 & 255, pf->dwGBitMask) | chan_put(c & 255, pf->dwBBitMask);
}

static DWORD get_px(const BYTE *p, int bpp) { return bpp == 4 ? *(const DWORD *)p : *(const WORD *)p; }
static void put_px(BYTE *p, int bpp, DWORD v) { if (bpp == 4) *(DWORD *)p = v; else *(WORD *)p = (WORD)v; }

DWORD fvf_stride(DWORD fvf)
{
    DWORD n = 0;
    switch (fvf & D3DFVF_POSITION_MASK) {
    case D3DFVF_XYZ: n = 12; break;
    case D3DFVF_XYZRHW: n = 16; break;
    case D3DFVF_XYZB1: n = 16; break;
    case D3DFVF_XYZB2: n = 20; break;
    case D3DFVF_XYZB3: n = 24; break;
    case D3DFVF_XYZB4: n = 28; break;
    case D3DFVF_XYZB5: n = 32; break;
    }
    if (fvf & D3DFVF_NORMAL) n += 12;
    if (fvf & D3DFVF_RESERVED1) n += 4;
    if (fvf & D3DFVF_DIFFUSE) n += 4;
    if (fvf & D3DFVF_SPECULAR) n += 4;
    DWORD tex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    for (DWORD i = 0; i < tex; i++) {
        static const DWORD size[4] = { 8, 12, 16, 4 };
        n += size[fvf >> (16 + i * 2) & 3];
    }
    return n;
}

/* ---- surfaces: memory and GPU copies ---- */

static void ensure_cpu(Surface *s)
{
    if (s->kind == S_TARGET && s->gpu_newer && s->target) {
        gpu_target_read(s->target, s->mem, s->desc.lPitch);
        s->gpu_newer = FALSE;
    }
}

static void cpu_changed(Surface *s)
{
    if (s->kind == S_TARGET) s->cpu_newer = TRUE;
    else if (s->kind == S_TEXTURE) s->top->dirty = TRUE;
}

void surface_to_gpu(Surface *s)
{
    if (s && s->kind == S_TARGET && s->cpu_newer && s->target) {
        gpu_target_write(s->target, s->mem, s->desc.lPitch);
        s->cpu_newer = FALSE;
    }
}

void surface_drawn(Surface *s)
{
    if (s && s->kind == S_TARGET) s->gpu_newer = TRUE;
}

void surface_sync_texture(Surface *s)
{
    if (!s || s->kind != S_TEXTURE) return;
    Surface *top = s->top;
    if (!top->tex) {
        if (!dd7_gpu()) return;
        int levels = 0;
        for (Surface *l = top; l; l = l->next) levels++;
        top->tex = gpu_tex_create(top->desc.dwWidth, top->desc.dwHeight, levels, top->format);
        top->dirty = TRUE;
        if (!top->tex) return;
    }
    if (!top->dirty) return;
    int level = 0;
    for (Surface *l = top; l; l = l->next, level++)
        gpu_tex_upload(top->tex, level, l->mem, l->desc.lPitch, l->desc.dwWidth, l->desc.dwHeight);
    top->dirty = FALSE;
}

static Surface *surface_new(DDraw *dd, const DDSURFACEDESC2 *d, int kind, int format, int w, int h)
{
    Surface *s = calloc(1, sizeof *s);
    s->iface.lpVtbl = (IDirectDrawSurface7Vtbl *)&surf_vtbl;
    s->ref = 1;
    s->dd = dd;
    s->kind = kind;
    s->format = format;
    s->top = s;
    s->desc = *d;
    s->desc.dwSize = sizeof s->desc;
    s->desc.dwFlags |= DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT | DDSD_PIXELFORMAT | DDSD_PITCH;
    s->desc.dwWidth = w;
    s->desc.dwHeight = h;
    pf_of(format, &s->desc.ddpfPixelFormat);
    s->bpp = format == GPU_FMT_D16 || (format >= GPU_FMT_R5G6B5 && format <= GPU_FMT_A4R4G4B4) ? 2 : 4;
    s->desc.lPitch = (w * s->bpp + 3) & ~3;
    s->desc.lpSurface = NULL;
    if (!(s->desc.ddsCaps.dwCaps & DDSCAPS_SYSTEMMEMORY) && kind != S_PLAIN)
        s->desc.ddsCaps.dwCaps |= DDSCAPS_VIDEOMEMORY | DDSCAPS_LOCALVIDMEM;
    /* The movie scaler (0x68ccb0) writes up to two lines past the end of the screen: memory of the video card had
       room there, ours gets four spare lines. */
    if (kind != S_PRIMARY && kind != S_DEPTH) s->mem = calloc(s->desc.lPitch, h + 4);
    return s;
}

static void surface_free(Surface *s)
{
    if (s == g_dd7_target) g_dd7_target = NULL;
    for (Surface *l = s->next; l; ) {
        Surface *n = l->next;
        free(l->mem);
        free(l);
        l = n;
    }
    gpu_tex_free(s->tex);
    gpu_target_free(s->target);
    if (s->depth) IDirectDrawSurface7_Release(&s->depth->iface);
    if (s->back) {
        s->back->ref = 1;
        IDirectDrawSurface7_Release(&s->back->iface);
    }
    if (s->clipper) IDirectDrawClipper_Release(s->clipper);
    if (s->dc) {
        SelectObject(s->dc, s->old_bitmap);
        DeleteDC(s->dc);
        DeleteObject(s->dib);
    }
    free(s->mem);
    free(s);
}

static void desktop_size(DWORD *w, DWORD *h)
{
    *w = GetSystemMetrics(SM_CXSCREEN);
    *h = GetSystemMetrics(SM_CYSCREEN);
}

static HRESULT create_surface(DDraw *dd, DDSURFACEDESC2 *d, Surface **out)
{
    DWORD caps = d->ddsCaps.dwCaps;
    DWORD w = (d->dwFlags & DDSD_WIDTH) ? d->dwWidth : 0, h = (d->dwFlags & DDSD_HEIGHT) ? d->dwHeight : 0;
    int format = (d->dwFlags & DDSD_PIXELFORMAT) ? format_of(&d->ddpfPixelFormat) : GPU_FMT_X8R8G8B8;
    int kind = (caps & DDSCAPS_PRIMARYSURFACE) ? S_PRIMARY : (caps & DDSCAPS_ZBUFFER) ? S_DEPTH :
               (caps & DDSCAPS_TEXTURE) ? S_TEXTURE : (caps & DDSCAPS_3DDEVICE) ? S_TARGET : S_PLAIN;
    if (kind == S_DEPTH && !(d->dwFlags & DDSD_PIXELFORMAT)) format = GPU_FMT_D16;
    if (!format) {
        log_once("dd7: CreateSurface: unsupported pixel format (flags %lx, %lu bits)", d->ddpfPixelFormat.dwFlags,
                 d->ddpfPixelFormat.dwRGBBitCount);
        return DDERR_INVALIDPIXELFORMAT;
    }
    if (kind == S_PRIMARY) {
        desktop_size(&w, &h);
        format = GPU_FMT_X8R8G8B8;
    }
    if (!w || !h) return DDERR_INVALIDPARAMS;

    Surface *s = surface_new(dd, d, kind, format, w, h);
    if (kind == S_TARGET || kind == S_DEPTH) {
        if (!dd7_gpu() || !(s->target = gpu_target_create(w, h, format, kind == S_DEPTH))) {
            surface_free(s);
            return DDERR_OUTOFVIDEOMEMORY;
        }
    }
    if (kind == S_TEXTURE && (caps & DDSCAPS_MIPMAP)) {
        DWORD levels = (d->dwFlags & DDSD_MIPMAPCOUNT) ? d->dwMipMapCount : 0;
        if (!levels) for (DWORD m = max(w, h); m; m >>= 1) levels++;
        s->desc.dwFlags |= DDSD_MIPMAPCOUNT;
        s->desc.dwMipMapCount = levels;
        Surface *prev = s;
        for (DWORD i = 1; i < levels; i++) {
            DDSURFACEDESC2 ld = s->desc;
            ld.ddsCaps.dwCaps2 |= DDSCAPS2_MIPMAPSUBLEVEL;
            ld.dwMipMapCount = levels - i;
            Surface *l = surface_new(dd, &ld, S_TEXTURE, format, max(w >> i, 1), max(h >> i, 1));
            l->top = s;
            l->level = i;
            l->ref = 0;   /* owned by the first level */
            prev->next = l;
            prev = l;
        }
    }
    if (kind == S_PRIMARY && (caps & DDSCAPS_FLIP) && (d->dwFlags & DDSD_BACKBUFFERCOUNT) && d->dwBackBufferCount) {
        DDSURFACEDESC2 bd = { sizeof bd };
        bd.dwFlags = DDSD_CAPS | DDSD_WIDTH | DDSD_HEIGHT;
        bd.ddsCaps.dwCaps = DDSCAPS_BACKBUFFER | DDSCAPS_3DDEVICE | (caps & DDSCAPS_3DDEVICE);
        DWORD bw = dd->mode_w ? dd->mode_w : w, bh = dd->mode_h ? dd->mode_h : h;
        bd.dwWidth = bw;
        bd.dwHeight = bh;
        Surface *b;
        HRESULT hr = create_surface(dd, &bd, &b);
        if (FAILED(hr)) {
            surface_free(s);
            return hr;
        }
        s->back = b;
    }
    log_debug("dd7: surface %p kind %d %lux%lu format %d caps %08lx", s, kind, w, h, format, caps);
    *out = s;
    return DD_OK;
}

/* ---- IDirectDrawSurface7 ---- */

static HRESULT WINAPI surf_QueryInterface(IDirectDrawSurface7 *This, REFIID riid, LPVOID *obj)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDirectDrawSurface7)) {
        *obj = This;
        IDirectDrawSurface7_AddRef(This);
        return S_OK;
    }
    log_once("dd7: surface QueryInterface %s: not supported", fmt_guid(riid));
    *obj = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI surf_AddRef(IDirectDrawSurface7 *This)
{
    Surface *s = SURF(This);
    if (s->top != s) return InterlockedIncrement(&s->top->ref);
    return InterlockedIncrement(&s->ref);
}

static ULONG WINAPI surf_Release(IDirectDrawSurface7 *This)
{
    Surface *s = SURF(This)->top;
    LONG r = InterlockedDecrement(&s->ref);
    if (r == 0) {
        LOCKED_ENTER();
        surface_free(s);
        LOCKED_LEAVE();
    }
    return r;
}

static HRESULT WINAPI surf_AddAttachedSurface(IDirectDrawSurface7 *This, LPDIRECTDRAWSURFACE7 a)
{
    Surface *s = SURF(This), *z = SURF(a);
    if (!z || z->kind != S_DEPTH) return DDERR_CANNOTATTACHSURFACE;
    LOCKED_ENTER();
    IDirectDrawSurface7_AddRef(a);
    if (s->depth) IDirectDrawSurface7_Release(&s->depth->iface);
    s->depth = z;
    if (s == g_dd7_target) {
        gpu_set_targets(s->target, z->target);
        device_targets_changed();
    }
    LOCKED_LEAVE();
    return DD_OK;
}

static HRESULT WINAPI surf_DeleteAttachedSurface(IDirectDrawSurface7 *This, DWORD flags, LPDIRECTDRAWSURFACE7 a)
{
    Surface *s = SURF(This);
    if (!s->depth || (a && SURF(a) != s->depth)) return DDERR_SURFACENOTATTACHED;
    LOCKED_ENTER();
    IDirectDrawSurface7_Release(&s->depth->iface);
    s->depth = NULL;
    if (s == g_dd7_target) {
        gpu_set_targets(s->target, NULL);
        device_targets_changed();
    }
    LOCKED_LEAVE();
    return DD_OK;
}

static HRESULT WINAPI surf_AddOverlayDirtyRect(IDirectDrawSurface7 *This, LPRECT r) { return DDERR_UNSUPPORTED; }

static void full_rect(const Surface *s, const RECT *r, RECT *out)
{
    if (r) *out = *r;
    else SetRect(out, 0, 0, s->desc.dwWidth, s->desc.dwHeight);
}

/* Copy between surfaces in memory: stretch, source colour key, format conversion. */
static void copy_pixels(Surface *dst, const RECT *dr, Surface *src, const RECT *sr, BOOL key, DWORD klo, DWORD khi)
{
    int dw = dr->right - dr->left, dh = dr->bottom - dr->top, sw = sr->right - sr->left, sh = sr->bottom - sr->top;
    if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
    BOOL same = dst->format == src->format;
    if (same && !key && dw == sw && dh == sh) {
        for (int y = 0; y < dh; y++)
            memmove(dst->mem + (dr->top + y) * dst->desc.lPitch + dr->left * dst->bpp,
                    src->mem + (sr->top + y) * src->desc.lPitch + sr->left * src->bpp, dw * dst->bpp);
        return;
    }
    for (int y = 0; y < dh; y++) {
        int yy = dr->top + y, sy = sr->top + y * sh / dh;
        if (yy < 0 || yy >= (int)dst->desc.dwHeight || sy < 0 || sy >= (int)src->desc.dwHeight) continue;
        BYTE *drow = dst->mem + yy * dst->desc.lPitch;
        const BYTE *srow = src->mem + sy * src->desc.lPitch;
        for (int x = 0; x < dw; x++) {
            int xx = dr->left + x, sx = sr->left + x * sw / dw;
            if (xx < 0 || xx >= (int)dst->desc.dwWidth || sx < 0 || sx >= (int)src->desc.dwWidth) continue;
            DWORD p = get_px(srow + sx * src->bpp, src->bpp);
            if (key && p >= klo && p <= khi) continue;
            if (!same) p = from_argb(&dst->desc.ddpfPixelFormat, to_argb(&src->desc.ddpfPixelFormat, p));
            put_px(drow + xx * dst->bpp, dst->bpp, p);
        }
    }
}

static void fill_pixels(Surface *s, const RECT *r, DWORD v)
{
    for (LONG y = max(r->top, 0); y < min(r->bottom, (LONG)s->desc.dwHeight); y++)
        for (LONG x = max(r->left, 0); x < min(r->right, (LONG)s->desc.dwWidth); x++)
            put_px(s->mem + y * s->desc.lPitch + x * s->bpp, s->bpp, v);
}

void surface_copy(Surface *dst, const RECT *dr, Surface *src, const RECT *sr)
{
    if (!dst->mem || !src->mem) return;
    ensure_cpu(src);
    ensure_cpu(dst);
    copy_pixels(dst, dr, src, sr, FALSE, 0, 0);
    cpu_changed(dst);
}

static HRESULT blt(Surface *dst, LPRECT dr_in, Surface *src, LPRECT sr_in, DWORD flags, LPDDBLTFX fx)
{
    if (dst->kind == S_PRIMARY) {
        if (!src) return DD_OK;
        RECT dr, *pdr = NULL;
        if (dr_in) {   /* screen to client coordinates */
            POINT o = { 0, 0 };
            ClientToScreen(game_window(), &o);
            dr = *dr_in;
            OffsetRect(&dr, -o.x, -o.y);
            pdr = &dr;
        }
        if (src->kind == S_TARGET) {
            surface_to_gpu(src);
            gpu_present(src->target, sr_in, pdr);
            device_frame_shown(src);
        } else if (src->mem && (src->format == GPU_FMT_X8R8G8B8 || src->format == GPU_FMT_A8R8G8B8 ||
                                src->format == GPU_FMT_R5G6B5)) {
            RECT sr;
            full_rect(src, sr_in, &sr);
            gpu_present_pixels(src->mem + sr.top * src->desc.lPitch + sr.left * src->bpp, src->desc.lPitch,
                               sr.right - sr.left, sr.bottom - sr.top,
                               src->format == GPU_FMT_R5G6B5 ? GPU_FMT_R5G6B5 : GPU_FMT_X8R8G8B8, pdr);
        } else log_once("dd7: Blt to the primary from surface kind %d format %d: not supported", src->kind, src->format);
        return DD_OK;
    }
    RECT dr;
    full_rect(dst, dr_in, &dr);
    if (flags & DDBLT_DEPTHFILL) {
        if (g_dd7_target && g_dd7_target->depth == dst) {
            D3DRECT r = { dr.left, dr.top, dr.right, dr.bottom };
            float z = fx ? (float)fx->dwFillDepth / (dst->format == GPU_FMT_D16 ? 65535.0f : 16777215.0f) : 1.0f;
            gpu_clear(1, &r, D3DCLEAR_ZBUFFER, 0, z > 1.0f ? 1.0f : z, 0);
        }
        return DD_OK;
    }
    if (flags & DDBLT_COLORFILL) {
        DWORD v = fx ? fx->dwFillColor : 0;
        if (dst == g_dd7_target) {
            surface_to_gpu(dst);
            D3DRECT r = { dr.left, dr.top, dr.right, dr.bottom };
            gpu_clear(1, &r, D3DCLEAR_TARGET, to_argb(&dst->desc.ddpfPixelFormat, v), 1.0f, 0);
            surface_drawn(dst);
        } else if (dst->mem) {
            ensure_cpu(dst);
            fill_pixels(dst, &dr, v);
            cpu_changed(dst);
        }
        return DD_OK;
    }
    if (!src || !src->mem || !dst->mem) {
        log_once("dd7: Blt flags %08lx between kinds %d and %d: not supported", flags, dst->kind, src ? src->kind : -1);
        return DD_OK;
    }
    RECT sr;
    full_rect(src, sr_in, &sr);
    BOOL key = FALSE;
    DWORD klo = 0, khi = 0;
    if ((flags & DDBLT_KEYSRCOVERRIDE) && fx) {
        key = TRUE; klo = fx->ddckSrcColorkey.dwColorSpaceLowValue; khi = fx->ddckSrcColorkey.dwColorSpaceHighValue;
    } else if ((flags & DDBLT_KEYSRC) && src->has_ckey) {
        key = TRUE; klo = src->ckey.dwColorSpaceLowValue; khi = src->ckey.dwColorSpaceHighValue;
    }
    if (khi < klo) khi = klo;
    ensure_cpu(src);
    ensure_cpu(dst);
    copy_pixels(dst, &dr, src, &sr, key, klo, khi);
    cpu_changed(dst);
    return DD_OK;
}

static HRESULT WINAPI surf_Blt(IDirectDrawSurface7 *This, LPRECT dr, LPDIRECTDRAWSURFACE7 src, LPRECT sr, DWORD flags,
                               LPDDBLTFX fx)
{
    LOCKED_ENTER();
    HRESULT hr = blt(SURF(This), dr, src ? SURF(src) : NULL, sr, flags, fx);
    LOCKED_LEAVE();
    return hr;
}

static HRESULT WINAPI surf_BltBatch(IDirectDrawSurface7 *This, LPDDBLTBATCH b, DWORD n, DWORD f) { return DDERR_UNSUPPORTED; }

static HRESULT WINAPI surf_BltFast(IDirectDrawSurface7 *This, DWORD x, DWORD y, LPDIRECTDRAWSURFACE7 src, LPRECT sr_in,
                                   DWORD flags)
{
    if (!src) return DDERR_INVALIDPARAMS;
    RECT sr, dr;
    full_rect(SURF(src), sr_in, &sr);
    SetRect(&dr, x, y, x + sr.right - sr.left, y + sr.bottom - sr.top);
    LOCKED_ENTER();
    HRESULT hr = blt(SURF(This), &dr, SURF(src), &sr, (flags & DDBLTFAST_SRCCOLORKEY) ? DDBLT_KEYSRC : 0, NULL);
    LOCKED_LEAVE();
    return hr;
}

static HRESULT WINAPI surf_EnumAttachedSurfaces(IDirectDrawSurface7 *This, LPVOID ctx, LPDDENUMSURFACESCALLBACK7 cb)
{
    Surface *s = SURF(This), *list[3] = { s->depth, s->back, s->next };
    for (int i = 0; i < 3; i++) {
        if (!list[i]) continue;
        IDirectDrawSurface7_AddRef(&list[i]->iface);
        DDSURFACEDESC2 d = list[i]->desc;
        if (cb(&list[i]->iface, &d, ctx) == DDENUMRET_CANCEL) break;
    }
    return DD_OK;
}

static HRESULT WINAPI surf_EnumOverlayZOrders(IDirectDrawSurface7 *This, DWORD f, LPVOID c, LPDDENUMSURFACESCALLBACK7 cb) { return DDERR_UNSUPPORTED; }

static HRESULT WINAPI surf_Flip(IDirectDrawSurface7 *This, LPDIRECTDRAWSURFACE7 target, DWORD flags)
{
    Surface *s = SURF(This);
    if (!s->back) return DDERR_NOTFLIPPABLE;
    LOCKED_ENTER();
    surface_to_gpu(s->back);
    gpu_present(s->back->target, NULL, NULL);
    device_frame_shown(s->back);
    LOCKED_LEAVE();
    return DD_OK;
}

static HRESULT WINAPI surf_GetAttachedSurface(IDirectDrawSurface7 *This, LPDDSCAPS2 caps, LPDIRECTDRAWSURFACE7 *out)
{
    Surface *s = SURF(This), *r = NULL;
    DWORD want = caps ? caps->dwCaps : 0;
    if ((want & DDSCAPS_ZBUFFER) && s->depth) r = s->depth;
    else if ((want & (DDSCAPS_BACKBUFFER | DDSCAPS_FLIP)) && s->back) r = s->back;
    else if ((want & (DDSCAPS_MIPMAP | DDSCAPS_TEXTURE)) && s->next) r = s->next;
    if (!r) {
        *out = NULL;
        return DDERR_NOTFOUND;
    }
    IDirectDrawSurface7_AddRef(&r->iface);
    *out = &r->iface;
    return DD_OK;
}

static HRESULT WINAPI surf_GetBltStatus(IDirectDrawSurface7 *This, DWORD f) { return DD_OK; }
static HRESULT WINAPI surf_GetFlipStatus(IDirectDrawSurface7 *This, DWORD f) { return DD_OK; }

static HRESULT WINAPI surf_GetCaps(IDirectDrawSurface7 *This, LPDDSCAPS2 caps)
{
    *caps = SURF(This)->desc.ddsCaps;
    return DD_OK;
}

static HRESULT WINAPI surf_GetClipper(IDirectDrawSurface7 *This, LPDIRECTDRAWCLIPPER *out)
{
    Surface *s = SURF(This);
    if (!s->clipper) return DDERR_NOCLIPPERATTACHED;
    IDirectDrawClipper_AddRef(s->clipper);
    *out = s->clipper;
    return DD_OK;
}

static HRESULT WINAPI surf_GetColorKey(IDirectDrawSurface7 *This, DWORD flags, LPDDCOLORKEY key)
{
    Surface *s = SURF(This);
    if (!s->has_ckey || !(flags & DDCKEY_SRCBLT)) return DDERR_NOCOLORKEY;
    *key = s->ckey;
    return DD_OK;
}

static HRESULT WINAPI surf_SetColorKey(IDirectDrawSurface7 *This, DWORD flags, LPDDCOLORKEY key)
{
    Surface *s = SURF(This);
    if (!(flags & DDCKEY_SRCBLT)) {
        log_once("dd7: SetColorKey flags %lx: only source keys are kept", flags);
        return DD_OK;
    }
    s->has_ckey = key != NULL;
    if (key) s->ckey = *key;
    return DD_OK;
}

/* GetDC: the pixels go to a 32-bit DIB and come back at ReleaseDC. */
static HRESULT WINAPI surf_GetDC(IDirectDrawSurface7 *This, HDC *out)
{
    Surface *s = SURF(This);
    if (!s->mem || s->dc) return DDERR_DCALREADYCREATED;
    LOCKED_ENTER();
    ensure_cpu(s);
    int w = s->desc.dwWidth, h = s->desc.dwHeight;
    BITMAPINFO bi = { { sizeof bi.bmiHeader, w, -h, 1, 32 } };
    s->dib = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, (void **)&s->dib_bits, NULL, 0);
    s->dc = CreateCompatibleDC(NULL);
    s->old_bitmap = SelectObject(s->dc, s->dib);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            s->dib_bits[y * w + x] = to_argb(&s->desc.ddpfPixelFormat, get_px(s->mem + y * s->desc.lPitch + x * s->bpp, s->bpp)) & 0xffffff;
    LOCKED_LEAVE();
    *out = s->dc;
    return DD_OK;
}

static HRESULT WINAPI surf_ReleaseDC(IDirectDrawSurface7 *This, HDC dc)
{
    Surface *s = SURF(This);
    if (!s->dc || dc != s->dc) return DDERR_INVALIDPARAMS;
    LOCKED_ENTER();
    GdiFlush();
    int w = s->desc.dwWidth, h = s->desc.dwHeight;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            put_px(s->mem + y * s->desc.lPitch + x * s->bpp, s->bpp,
                   from_argb(&s->desc.ddpfPixelFormat, s->dib_bits[y * w + x] | 0xff000000));
    SelectObject(s->dc, s->old_bitmap);
    DeleteDC(s->dc);
    DeleteObject(s->dib);
    s->dc = NULL;
    s->dib = NULL;
    cpu_changed(s);
    LOCKED_LEAVE();
    return DD_OK;
}

static HRESULT WINAPI surf_GetOverlayPosition(IDirectDrawSurface7 *This, LPLONG x, LPLONG y) { return DDERR_NOTAOVERLAYSURFACE; }
static HRESULT WINAPI surf_GetPalette(IDirectDrawSurface7 *This, LPDIRECTDRAWPALETTE *p) { return DDERR_NOPALETTEATTACHED; }

static HRESULT WINAPI surf_GetPixelFormat(IDirectDrawSurface7 *This, LPDDPIXELFORMAT pf)
{
    *pf = SURF(This)->desc.ddpfPixelFormat;
    return DD_OK;
}

static HRESULT WINAPI surf_GetSurfaceDesc(IDirectDrawSurface7 *This, LPDDSURFACEDESC2 d)
{
    if (!d) return DDERR_INVALIDPARAMS;
    DWORD size = d->dwSize ? d->dwSize : sizeof *d;
    memcpy(d, &SURF(This)->desc, min(size, sizeof *d));
    d->dwSize = size;
    return DD_OK;
}

static HRESULT WINAPI surf_Initialize(IDirectDrawSurface7 *This, LPDIRECTDRAW dd, LPDDSURFACEDESC2 d) { return DDERR_ALREADYINITIALIZED; }
static HRESULT WINAPI surf_IsLost(IDirectDrawSurface7 *This) { return DD_OK; }
static HRESULT WINAPI surf_Restore(IDirectDrawSurface7 *This) { return DD_OK; }

static HRESULT WINAPI surf_Lock(IDirectDrawSurface7 *This, LPRECT r, LPDDSURFACEDESC2 d, DWORD flags, HANDLE ev)
{
    Surface *s = SURF(This);
    if (!s->mem) {
        log_once("dd7: Lock of a surface of kind %d: not supported", s->kind);
        return DDERR_UNSUPPORTED;
    }
    LOCKED_ENTER();
    ensure_cpu(s);
    s->lock_flags = flags;
    LOCKED_LEAVE();
    DWORD size = d->dwSize ? d->dwSize : sizeof *d;
    memcpy(d, &s->desc, min(size, sizeof *d));
    d->dwSize = size;
    d->dwFlags |= DDSD_LPSURFACE;
    d->lpSurface = s->mem + (r ? r->top * s->desc.lPitch + r->left * s->bpp : 0);
    log_debug("dd7: Lock %p kind %d %lux%lu pitch %ld rect %s flags %lx -> %p (memory %p..%p)", s, s->kind,
              s->desc.dwWidth, s->desc.dwHeight, s->desc.lPitch, r ? fmt_rect(r) : "all", flags, d->lpSurface, s->mem,
              s->mem + s->desc.lPitch * s->desc.dwHeight);
    return DD_OK;
}

static HRESULT WINAPI surf_Unlock(IDirectDrawSurface7 *This, LPRECT r)
{
    Surface *s = SURF(This);
    if (!(s->lock_flags & DDLOCK_READONLY)) cpu_changed(s);
    return DD_OK;
}

static HRESULT WINAPI surf_SetClipper(IDirectDrawSurface7 *This, LPDIRECTDRAWCLIPPER c)
{
    Surface *s = SURF(This);
    if (c) IDirectDrawClipper_AddRef(c);
    if (s->clipper) IDirectDrawClipper_Release(s->clipper);
    s->clipper = c;
    return DD_OK;
}

static HRESULT WINAPI surf_SetOverlayPosition(IDirectDrawSurface7 *This, LONG x, LONG y) { return DDERR_NOTAOVERLAYSURFACE; }
static HRESULT WINAPI surf_SetPalette(IDirectDrawSurface7 *This, LPDIRECTDRAWPALETTE p) { return DDERR_UNSUPPORTED; }
static HRESULT WINAPI surf_UpdateOverlay(IDirectDrawSurface7 *This, LPRECT a, LPDIRECTDRAWSURFACE7 b, LPRECT c, DWORD d, LPDDOVERLAYFX e) { return DDERR_NOTAOVERLAYSURFACE; }
static HRESULT WINAPI surf_UpdateOverlayDisplay(IDirectDrawSurface7 *This, DWORD f) { return DDERR_NOTAOVERLAYSURFACE; }
static HRESULT WINAPI surf_UpdateOverlayZOrder(IDirectDrawSurface7 *This, DWORD f, LPDIRECTDRAWSURFACE7 s) { return DDERR_NOTAOVERLAYSURFACE; }

static HRESULT WINAPI surf_GetDDInterface(IDirectDrawSurface7 *This, LPVOID *out)
{
    DDraw *dd = SURF(This)->dd;
    IDirectDraw7_AddRef(&dd->iface);
    *out = &dd->iface;
    return DD_OK;
}

static HRESULT WINAPI surf_PageLock(IDirectDrawSurface7 *This, DWORD f) { return DD_OK; }
static HRESULT WINAPI surf_PageUnlock(IDirectDrawSurface7 *This, DWORD f) { return DD_OK; }
static HRESULT WINAPI surf_SetSurfaceDesc(IDirectDrawSurface7 *This, LPDDSURFACEDESC2 d, DWORD f) { return DDERR_UNSUPPORTED; }
static HRESULT WINAPI surf_SetPrivateData(IDirectDrawSurface7 *This, REFGUID g, LPVOID p, DWORD n, DWORD f) { return DDERR_UNSUPPORTED; }
static HRESULT WINAPI surf_GetPrivateData(IDirectDrawSurface7 *This, REFGUID g, LPVOID p, LPDWORD n) { return DDERR_NOTFOUND; }
static HRESULT WINAPI surf_FreePrivateData(IDirectDrawSurface7 *This, REFGUID g) { return DDERR_NOTFOUND; }
static HRESULT WINAPI surf_GetUniquenessValue(IDirectDrawSurface7 *This, LPDWORD v) { *v = 1; return DD_OK; }
static HRESULT WINAPI surf_ChangeUniquenessValue(IDirectDrawSurface7 *This) { return DD_OK; }
static HRESULT WINAPI surf_SetPriority(IDirectDrawSurface7 *This, DWORD p) { return DD_OK; }
static HRESULT WINAPI surf_GetPriority(IDirectDrawSurface7 *This, LPDWORD p) { *p = 0; return DD_OK; }
static HRESULT WINAPI surf_SetLOD(IDirectDrawSurface7 *This, DWORD l) { return DD_OK; }
static HRESULT WINAPI surf_GetLOD(IDirectDrawSurface7 *This, LPDWORD l) { *l = 0; return DD_OK; }

static const IDirectDrawSurface7Vtbl surf_vtbl = {
    surf_QueryInterface, surf_AddRef, surf_Release, surf_AddAttachedSurface, surf_AddOverlayDirtyRect, surf_Blt,
    surf_BltBatch, surf_BltFast, surf_DeleteAttachedSurface, surf_EnumAttachedSurfaces, surf_EnumOverlayZOrders,
    surf_Flip, surf_GetAttachedSurface, surf_GetBltStatus, surf_GetCaps, surf_GetClipper, surf_GetColorKey,
    surf_GetDC, surf_GetFlipStatus, surf_GetOverlayPosition, surf_GetPalette, surf_GetPixelFormat,
    surf_GetSurfaceDesc, surf_Initialize, surf_IsLost, surf_Lock, surf_ReleaseDC, surf_Restore, surf_SetClipper,
    surf_SetColorKey, surf_SetOverlayPosition, surf_SetPalette, surf_Unlock, surf_UpdateOverlay,
    surf_UpdateOverlayDisplay, surf_UpdateOverlayZOrder, surf_GetDDInterface, surf_PageLock, surf_PageUnlock,
    surf_SetSurfaceDesc, surf_SetPrivateData, surf_GetPrivateData, surf_FreePrivateData, surf_GetUniquenessValue,
    surf_ChangeUniquenessValue, surf_SetPriority, surf_GetPriority, surf_SetLOD, surf_GetLOD,
};

/* ---- IDirectDrawClipper ---- */

typedef struct { IDirectDrawClipper iface; LONG ref; HWND hwnd; } Clipper;

static HRESULT WINAPI clip_QueryInterface(IDirectDrawClipper *This, REFIID riid, LPVOID *obj)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDirectDrawClipper)) {
        *obj = This;
        IDirectDrawClipper_AddRef(This);
        return S_OK;
    }
    *obj = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI clip_AddRef(IDirectDrawClipper *This) { return InterlockedIncrement(&((Clipper *)This)->ref); }

static ULONG WINAPI clip_Release(IDirectDrawClipper *This)
{
    LONG r = InterlockedDecrement(&((Clipper *)This)->ref);
    if (!r) free(This);
    return r;
}

static HRESULT WINAPI clip_GetClipList(IDirectDrawClipper *This, LPRECT r, LPRGNDATA d, LPDWORD n) { return DDERR_NOCLIPLIST; }

static HRESULT WINAPI clip_GetHWnd(IDirectDrawClipper *This, HWND *out)
{
    *out = ((Clipper *)This)->hwnd;
    return DD_OK;
}

static HRESULT WINAPI clip_Initialize(IDirectDrawClipper *This, LPDIRECTDRAW dd, DWORD f) { return DDERR_ALREADYINITIALIZED; }
static HRESULT WINAPI clip_IsClipListChanged(IDirectDrawClipper *This, BOOL *b) { *b = FALSE; return DD_OK; }
static HRESULT WINAPI clip_SetClipList(IDirectDrawClipper *This, LPRGNDATA d, DWORD f) { return DD_OK; }

static HRESULT WINAPI clip_SetHWnd(IDirectDrawClipper *This, DWORD f, HWND hwnd)
{
    ((Clipper *)This)->hwnd = hwnd;
    return DD_OK;
}

static const IDirectDrawClipperVtbl clip_vtbl = {
    clip_QueryInterface, clip_AddRef, clip_Release, clip_GetClipList, clip_GetHWnd, clip_Initialize,
    clip_IsClipListChanged, clip_SetClipList, clip_SetHWnd,
};

/* ---- IDirectDraw7 ---- */

static HRESULT WINAPI dd_QueryInterface(IDirectDraw7 *This, REFIID riid, LPVOID *obj)
{
    DDraw *dd = DDRAW(This);
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDirectDraw7)) {
        *obj = &dd->iface;
    } else if (IsEqualIID(riid, &IID_IDirect3D7)) {
        *obj = &dd->d3d;
    } else {
        log_once("dd7: DirectDraw QueryInterface %s: not supported", fmt_guid(riid));
        *obj = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&dd->ref);
    return S_OK;
}

static ULONG WINAPI dd_AddRef(IDirectDraw7 *This) { return InterlockedIncrement(&DDRAW(This)->ref); }

static ULONG WINAPI dd_Release(IDirectDraw7 *This)
{
    LONG r = InterlockedDecrement(&DDRAW(This)->ref);
    if (!r) free(This);
    return r;
}

static HRESULT WINAPI dd_Compact(IDirectDraw7 *This) { return DD_OK; }

static HRESULT WINAPI dd_CreateClipper(IDirectDraw7 *This, DWORD f, LPDIRECTDRAWCLIPPER *out, IUnknown *outer)
{
    Clipper *c = calloc(1, sizeof *c);
    c->iface.lpVtbl = (IDirectDrawClipperVtbl *)&clip_vtbl;
    c->ref = 1;
    *out = &c->iface;
    return DD_OK;
}

static HRESULT WINAPI dd_CreatePalette(IDirectDraw7 *This, DWORD f, LPPALETTEENTRY e, LPDIRECTDRAWPALETTE *out, IUnknown *o)
{
    log_once("dd7: CreatePalette: not supported");
    return DDERR_UNSUPPORTED;
}

static HRESULT WINAPI dd_CreateSurface(IDirectDraw7 *This, LPDDSURFACEDESC2 d, LPDIRECTDRAWSURFACE7 *out, IUnknown *o)
{
    if (!d || !out) return DDERR_INVALIDPARAMS;
    Surface *s;
    LOCKED_ENTER();
    HRESULT hr = create_surface(DDRAW(This), d, &s);
    LOCKED_LEAVE();
    *out = SUCCEEDED(hr) ? &s->iface : NULL;
    return hr;
}

static HRESULT WINAPI dd_DuplicateSurface(IDirectDraw7 *This, LPDIRECTDRAWSURFACE7 s, LPDIRECTDRAWSURFACE7 *out) { return DDERR_UNSUPPORTED; }

static void mode_desc(DDSURFACEDESC2 *d, DWORD w, DWORD h, DWORD bpp)
{
    ZeroMemory(d, sizeof *d);
    d->dwSize = sizeof *d;
    d->dwFlags = DDSD_WIDTH | DDSD_HEIGHT | DDSD_PITCH | DDSD_PIXELFORMAT | DDSD_REFRESHRATE;
    d->dwWidth = w;
    d->dwHeight = h;
    d->lPitch = w * bpp / 8;
    d->dwRefreshRate = 60;
    pf_of(bpp == 16 ? GPU_FMT_R5G6B5 : GPU_FMT_X8R8G8B8, &d->ddpfPixelFormat);
}

static HRESULT WINAPI dd_EnumDisplayModes(IDirectDraw7 *This, DWORD flags, LPDDSURFACEDESC2 filter, LPVOID ctx,
                                          LPDDENUMMODESCALLBACK2 cb)
{
    DWORD sizes[64][2], n = 0;
    DEVMODEA dm = { .dmSize = sizeof dm };
    for (DWORD i = 0; EnumDisplaySettingsA(NULL, i, &dm) && n < 64; i++) {
        BOOL seen = FALSE;
        for (DWORD j = 0; j < n; j++) seen |= sizes[j][0] == dm.dmPelsWidth && sizes[j][1] == dm.dmPelsHeight;
        if (!seen && dm.dmPelsWidth >= 640) { sizes[n][0] = dm.dmPelsWidth; sizes[n][1] = dm.dmPelsHeight; n++; }
    }
    for (DWORD i = 0; i < n; i++) {
        for (DWORD bpp = 16; bpp <= 32; bpp += 16) {
            if (filter && (filter->dwFlags & DDSD_WIDTH) && filter->dwWidth != sizes[i][0]) continue;
            if (filter && (filter->dwFlags & DDSD_HEIGHT) && filter->dwHeight != sizes[i][1]) continue;
            if (filter && (filter->dwFlags & DDSD_PIXELFORMAT) && filter->ddpfPixelFormat.dwRGBBitCount != bpp) continue;
            DDSURFACEDESC2 d;
            mode_desc(&d, sizes[i][0], sizes[i][1], bpp);
            if (cb(&d, ctx) == DDENUMRET_CANCEL) return DD_OK;
        }
    }
    return DD_OK;
}

static HRESULT WINAPI dd_EnumSurfaces(IDirectDraw7 *This, DWORD f, LPDDSURFACEDESC2 d, LPVOID c, LPDDENUMSURFACESCALLBACK7 cb)
{
    log_once("dd7: EnumSurfaces: not supported");
    return DDERR_UNSUPPORTED;
}

static HRESULT WINAPI dd_FlipToGDISurface(IDirectDraw7 *This) { return DD_OK; }

static void fill_caps(DDCAPS *c)
{
    DWORD size = c->dwSize ? c->dwSize : sizeof *c;
    ZeroMemory(c, size);
    c->dwSize = size;
    c->dwCaps = DDCAPS_3D | DDCAPS_BLT | DDCAPS_BLTCOLORFILL | DDCAPS_BLTDEPTHFILL | DDCAPS_BLTSTRETCH |
                DDCAPS_COLORKEY | DDCAPS_CANBLTSYSMEM | DDCAPS_CANCLIP | DDCAPS_CANCLIPSTRETCHED;
    c->dwCaps2 = DDCAPS2_CANRENDERWINDOWED | DDCAPS2_WIDESURFACES | DDCAPS2_NOPAGELOCKREQUIRED | DDCAPS2_FLIPNOVSYNC;
    c->dwCKeyCaps = DDCKEYCAPS_SRCBLT;
    c->dwFXCaps = DDFXCAPS_BLTSTRETCHX | DDFXCAPS_BLTSTRETCHY | DDFXCAPS_BLTSHRINKX | DDFXCAPS_BLTSHRINKY;
    c->dwZBufferBitDepths = DDBD_16 | DDBD_24 | DDBD_32;
    c->dwVidMemTotal = c->dwVidMemFree = 0x40000000;
    c->ddsCaps.dwCaps = DDSCAPS_3DDEVICE | DDSCAPS_TEXTURE | DDSCAPS_ZBUFFER | DDSCAPS_MIPMAP | DDSCAPS_VIDEOMEMORY |
                        DDSCAPS_LOCALVIDMEM | DDSCAPS_PRIMARYSURFACE | DDSCAPS_OFFSCREENPLAIN | DDSCAPS_FLIP |
                        DDSCAPS_BACKBUFFER | DDSCAPS_COMPLEX | DDSCAPS_SYSTEMMEMORY;
}

static HRESULT WINAPI dd_GetCaps(IDirectDraw7 *This, LPDDCAPS hw, LPDDCAPS hel)
{
    if (hw) fill_caps(hw);
    if (hel) fill_caps(hel);
    return DD_OK;
}

static HRESULT WINAPI dd_GetDisplayMode(IDirectDraw7 *This, LPDDSURFACEDESC2 d)
{
    DDraw *dd = DDRAW(This);
    DWORD w, h;
    desktop_size(&w, &h);
    mode_desc(d, dd->mode_w ? dd->mode_w : w, dd->mode_h ? dd->mode_h : h, dd->mode_bpp ? dd->mode_bpp : 32);
    return DD_OK;
}

static HRESULT WINAPI dd_GetFourCCCodes(IDirectDraw7 *This, LPDWORD n, LPDWORD codes) { *n = 0; return DD_OK; }
static HRESULT WINAPI dd_GetGDISurface(IDirectDraw7 *This, LPDIRECTDRAWSURFACE7 *s) { return DDERR_NOTFOUND; }
static HRESULT WINAPI dd_GetMonitorFrequency(IDirectDraw7 *This, LPDWORD f) { *f = 60; return DD_OK; }
static HRESULT WINAPI dd_GetScanLine(IDirectDraw7 *This, LPDWORD l) { *l = 0; return DD_OK; }
static HRESULT WINAPI dd_GetVerticalBlankStatus(IDirectDraw7 *This, LPBOOL b) { *b = TRUE; return DD_OK; }
static HRESULT WINAPI dd_Initialize(IDirectDraw7 *This, GUID *g) { return DDERR_ALREADYINITIALIZED; }
static HRESULT WINAPI dd_RestoreDisplayMode(IDirectDraw7 *This) { return DD_OK; }

static HRESULT WINAPI dd_SetCooperativeLevel(IDirectDraw7 *This, HWND hwnd, DWORD flags)
{
    if (hwnd) DDRAW(This)->hwnd = hwnd;
    log_debug("dd7: SetCooperativeLevel %p %lx", hwnd, flags);
    return DD_OK;
}

/* Full screen keeps the desktop's mode: the window covers the monitor and the picture is scaled to it. */
static HRESULT WINAPI dd_SetDisplayMode(IDirectDraw7 *This, DWORD w, DWORD h, DWORD bpp, DWORD rate, DWORD flags)
{
    DDraw *dd = DDRAW(This);
    dd->mode_w = w;
    dd->mode_h = h;
    dd->mode_bpp = bpp;
    log_line("dd7: SetDisplayMode %lux%lux%lu (the desktop mode is kept)", w, h, bpp);
    return DD_OK;
}

static HRESULT WINAPI dd_WaitForVerticalBlank(IDirectDraw7 *This, DWORD f, HANDLE e) { return DD_OK; }

static HRESULT WINAPI dd_GetAvailableVidMem(IDirectDraw7 *This, LPDDSCAPS2 caps, LPDWORD total, LPDWORD free)
{
    if (total) *total = 0x40000000;
    if (free) *free = 0x40000000;
    return DD_OK;
}

static HRESULT WINAPI dd_GetSurfaceFromDC(IDirectDraw7 *This, HDC dc, LPDIRECTDRAWSURFACE7 *s) { return DDERR_NOTFOUND; }
static HRESULT WINAPI dd_RestoreAllSurfaces(IDirectDraw7 *This) { return DD_OK; }
static HRESULT WINAPI dd_TestCooperativeLevel(IDirectDraw7 *This) { return DD_OK; }

static HRESULT WINAPI dd_GetDeviceIdentifier(IDirectDraw7 *This, LPDDDEVICEIDENTIFIER2 id, DWORD flags)
{
    ZeroMemory(id, sizeof *id);
    gpu_adapter_name(id->szDescription, sizeof id->szDescription, id->szDriver, sizeof id->szDriver, &id->dwVendorId,
                     &id->dwDeviceId);
    id->dwWHQLLevel = 1;
    return DD_OK;
}

static HRESULT WINAPI dd_StartModeTest(IDirectDraw7 *This, LPSIZE s, DWORD n, DWORD f) { return DDERR_UNSUPPORTED; }
static HRESULT WINAPI dd_EvaluateMode(IDirectDraw7 *This, DWORD f, DWORD *t) { return DDERR_UNSUPPORTED; }

static const IDirectDraw7Vtbl dd_vtbl = {
    dd_QueryInterface, dd_AddRef, dd_Release, dd_Compact, dd_CreateClipper, dd_CreatePalette, dd_CreateSurface,
    dd_DuplicateSurface, dd_EnumDisplayModes, dd_EnumSurfaces, dd_FlipToGDISurface, dd_GetCaps, dd_GetDisplayMode,
    dd_GetFourCCCodes, dd_GetGDISurface, dd_GetMonitorFrequency, dd_GetScanLine, dd_GetVerticalBlankStatus,
    dd_Initialize, dd_RestoreDisplayMode, dd_SetCooperativeLevel, dd_SetDisplayMode, dd_WaitForVerticalBlank,
    dd_GetAvailableVidMem, dd_GetSurfaceFromDC, dd_RestoreAllSurfaces, dd_TestCooperativeLevel,
    dd_GetDeviceIdentifier, dd_StartModeTest, dd_EvaluateMode,
};

HRESULT WINAPI dd7_DirectDrawCreateEx(GUID *guid, void **out, const GUID *iid, void *outer)
{
    static LONG once;
    if (!InterlockedExchange(&once, 1)) InitializeCriticalSection(&g_dd7_lock);
    if (!IsEqualIID(iid, &IID_IDirectDraw7)) return DDERR_INVALIDPARAMS;
    DDraw *dd = calloc(1, sizeof *dd);
    dd->iface.lpVtbl = (IDirectDraw7Vtbl *)&dd_vtbl;
    dd->d3d.lpVtbl = (IDirect3D7Vtbl *)&d3d7_vtbl;
    dd->ref = 1;
    *out = &dd->iface;
    log_line("dd7: DirectDrawCreateEx: the port's renderer (Direct3D 9)");
    return DD_OK;
}
