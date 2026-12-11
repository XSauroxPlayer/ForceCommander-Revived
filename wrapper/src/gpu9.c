/* The port's renderer, Direct3D 9 side: one Direct3D 9Ex device on the game window. See gpu9.h.

   - The swap chain has the size of the window's client area (changed when the window changes) and keeps its
     picture between presents (D3DSWAPEFFECT_COPY): the game copies parts of its picture to the screen (a movie
     in a band of the window), each copy is presented at once.
   - Textures are dynamic textures, written whole level by level from the game side's memory copy.
   - Render targets have a system memory twin for the game's reads and writes (Lock). */
#include "gpu9.h"
#include "port.h"
#include "log.h"
#include <d3d9.h>
#include <float.h>
#include <stdio.h>
#include <stdlib.h>

struct GpuTex { IDirect3DTexture9 *tex; int w, h, levels, format; };
struct GpuTarget { IDirect3DSurface9 *surf, *sys; int w, h, format; BOOL depth; };

static IDirect3D9Ex *g_d3d;
static IDirect3DDevice9Ex *g_dev;
static HWND g_hwnd;
static D3DPRESENT_PARAMETERS g_pp;
static BOOL g_in_scene;
static IDirect3DSurface9 *g_pix_sys, *g_pix_vid;    /* gpu_present_pixels */
static int g_pix_w, g_pix_h;
static DWORD g_frame_ms, g_next_frame;   /* frame dump (tests): FCR_FRAMES=<seconds> FCR_FRAMES_DIR=<folder> */
static int g_frame_no;
static char g_frame_dir[MAX_PATH];

static void client_size(int *w, int *h)
{
    RECT r;
    GetClientRect(g_hwnd, &r);
    *w = r.right > 0 ? r.right : 1;
    *h = r.bottom > 0 ? r.bottom : 1;
}

BOOL gpu_init(HWND hwnd)
{
    if (g_dev) return TRUE;
    g_hwnd = hwnd;
    HRESULT hr = Direct3DCreate9Ex(D3D_SDK_VERSION, &g_d3d);
    if (FAILED(hr)) {
        log_line("gpu: Direct3DCreate9Ex failed %08lx", hr);
        return FALSE;
    }
    int w, h;
    client_size(&w, &h);
    ZeroMemory(&g_pp, sizeof g_pp);
    g_pp.BackBufferWidth = w;
    g_pp.BackBufferHeight = h;
    g_pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    g_pp.BackBufferCount = 1;
    g_pp.SwapEffect = D3DSWAPEFFECT_COPY;
    g_pp.hDeviceWindow = hwnd;
    g_pp.Windowed = TRUE;
    g_pp.PresentationInterval = ini_int("display", "vsync", 1) ? D3DPRESENT_INTERVAL_ONE : D3DPRESENT_INTERVAL_IMMEDIATE;
    /* FPU_PRESERVE: else Direct3D 9 switches the game's thread to single precision floats, which the system Direct3D 7
       of today does not do (suspected cause of the music repeating its first moments).
       FCR_NO_FPU_PRESERVE (tests) leaves it out. */
    DWORD flags = D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED;
    if (!GetEnvironmentVariableA("FCR_NO_FPU_PRESERVE", NULL, 0)) flags |= D3DCREATE_FPU_PRESERVE;
    unsigned fpu_before = _controlfp(0, 0);
    hr = IDirect3D9Ex_CreateDeviceEx(g_d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, flags, &g_pp, NULL, &g_dev);
    log_line("gpu: FPU control word %08x before the device, %08x after", fpu_before, _controlfp(0, 0));
    if (FAILED(hr)) {
        log_line("gpu: CreateDeviceEx failed %08lx", hr);
        return FALSE;
    }
    log_line("gpu: Direct3D 9Ex device, window %dx%d", w, h);
    char v[32];
    GetEnvironmentVariableA("FCR_FRAMES_DIR", g_frame_dir, MAX_PATH);
    if (GetEnvironmentVariableA("FCR_FRAMES", v, sizeof v) && g_frame_dir[0]) {
        g_frame_ms = (DWORD)(atof(v) * 1000);
        g_next_frame = GetTickCount() + g_frame_ms;
    }
    return TRUE;
}

BOOL gpu_ready(void) { return g_dev != NULL; }

void gpu_adapter_name(char *desc, int desc_size, char *driver, int driver_size, DWORD *vendor, DWORD *device)
{
    D3DADAPTER_IDENTIFIER9 id = { 0 };
    if (g_d3d) IDirect3D9Ex_GetAdapterIdentifier(g_d3d, D3DADAPTER_DEFAULT, 0, &id);
    lstrcpynA(desc, id.Description[0] ? id.Description : "Direct3D 9", desc_size);
    lstrcpynA(driver, id.Driver[0] ? id.Driver : "d3d9.dll", driver_size);
    *vendor = id.VendorId;
    *device = id.DeviceId;
}

/* ---- textures ---- */

static int bytes_per_pixel(int format)
{
    return format == GPU_FMT_A8R8G8B8 || format == GPU_FMT_X8R8G8B8 || format == GPU_FMT_D24X8 ||
           format == GPU_FMT_D24S8 ? 4 : 2;
}

GpuTex *gpu_tex_create(int w, int h, int levels, int format)
{
    GpuTex *t = calloc(1, sizeof *t);
    HRESULT hr = IDirect3DDevice9Ex_CreateTexture(g_dev, w, h, levels, D3DUSAGE_DYNAMIC, (D3DFORMAT)format,
                                                  D3DPOOL_DEFAULT, &t->tex, NULL);
    if (FAILED(hr)) {
        log_once("gpu: CreateTexture %dx%d levels %d format %d failed %08lx", w, h, levels, format, hr);
        free(t);
        return NULL;
    }
    t->w = w; t->h = h; t->levels = levels; t->format = format;
    return t;
}

void gpu_tex_free(GpuTex *t)
{
    if (!t) return;
    IDirect3DTexture9_Release(t->tex);
    free(t);
}

/* Levels are written in order from the first. Only the first is locked with DISCARD: on a dynamic texture a discard
   may give the whole texture new memory, which loses the levels written before it (the small mip levels came out
   empty: the menus' arrows and the cursor, drawn smaller than their textures, were invisible). */
void gpu_tex_upload(GpuTex *t, int level, const void *pixels, int pitch, int w, int h)
{
    D3DLOCKED_RECT lr;
    if (!t || level >= t->levels ||
        FAILED(IDirect3DTexture9_LockRect(t->tex, level, &lr, NULL, level ? 0 : D3DLOCK_DISCARD))) return;
    int row = w * bytes_per_pixel(t->format);
    for (int y = 0; y < h; y++) memcpy((BYTE *)lr.pBits + y * lr.Pitch, (const BYTE *)pixels + y * pitch, row);
    IDirect3DTexture9_UnlockRect(t->tex, level);
}

/* ---- render targets ---- */

GpuTarget *gpu_target_create(int w, int h, int format, BOOL depth)
{
    GpuTarget *t = calloc(1, sizeof *t);
    HRESULT hr = depth
        ? IDirect3DDevice9Ex_CreateDepthStencilSurface(g_dev, w, h, (D3DFORMAT)format, D3DMULTISAMPLE_NONE, 0, FALSE, &t->surf, NULL)
        : IDirect3DDevice9Ex_CreateRenderTarget(g_dev, w, h, (D3DFORMAT)format, D3DMULTISAMPLE_NONE, 0, FALSE, &t->surf, NULL);
    if (FAILED(hr)) {
        log_line("gpu: create %s %dx%d format %d failed %08lx", depth ? "depth buffer" : "render target", w, h, format, hr);
        free(t);
        return NULL;
    }
    t->w = w; t->h = h; t->format = format; t->depth = depth;
    if (!depth) {
        IDirect3DSurface9 *old = NULL;
        IDirect3DDevice9Ex_GetRenderTarget(g_dev, 0, &old);
        IDirect3DDevice9Ex_SetRenderTarget(g_dev, 0, t->surf);
        IDirect3DDevice9Ex_Clear(g_dev, 0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
        IDirect3DDevice9Ex_SetRenderTarget(g_dev, 0, old);
        if (old) IDirect3DSurface9_Release(old);
    }
    return t;
}

void gpu_target_free(GpuTarget *t)
{
    if (!t) return;
    IDirect3DSurface9_Release(t->surf);
    if (t->sys) IDirect3DSurface9_Release(t->sys);
    free(t);
}

static BOOL target_sys(GpuTarget *t)
{
    return t->sys || SUCCEEDED(IDirect3DDevice9Ex_CreateOffscreenPlainSurface(g_dev, t->w, t->h, (D3DFORMAT)t->format,
                                                                              D3DPOOL_SYSTEMMEM, &t->sys, NULL));
}

static void end_scene_for_copy(void)
{
    if (g_in_scene) {
        IDirect3DDevice9Ex_EndScene(g_dev);
        g_in_scene = FALSE;
    }
}

static DWORD stat_reads, stat_writes;   /* render target copies to and from memory since the last stats line */

BOOL gpu_target_read(GpuTarget *t, void *pixels, int pitch)
{
    if (!t || t->depth || !target_sys(t)) return FALSE;
    stat_reads++;
    end_scene_for_copy();
    if (FAILED(IDirect3DDevice9Ex_GetRenderTargetData(g_dev, t->surf, t->sys))) return FALSE;
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DSurface9_LockRect(t->sys, &lr, NULL, D3DLOCK_READONLY))) return FALSE;
    int row = t->w * bytes_per_pixel(t->format);
    for (int y = 0; y < t->h; y++) memcpy((BYTE *)pixels + y * pitch, (BYTE *)lr.pBits + y * lr.Pitch, row);
    IDirect3DSurface9_UnlockRect(t->sys);
    return TRUE;
}

BOOL gpu_target_write(GpuTarget *t, const void *pixels, int pitch)
{
    if (!t || t->depth || !target_sys(t)) return FALSE;
    stat_writes++;
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DSurface9_LockRect(t->sys, &lr, NULL, 0))) return FALSE;
    int row = t->w * bytes_per_pixel(t->format);
    for (int y = 0; y < t->h; y++) memcpy((BYTE *)lr.pBits + y * lr.Pitch, (const BYTE *)pixels + y * pitch, row);
    IDirect3DSurface9_UnlockRect(t->sys);
    end_scene_for_copy();
    return SUCCEEDED(IDirect3DDevice9Ex_UpdateSurface(g_dev, t->sys, NULL, t->surf, NULL));
}

void gpu_set_targets(GpuTarget *color, GpuTarget *depth)
{
    if (color) IDirect3DDevice9Ex_SetRenderTarget(g_dev, 0, color->surf);
    IDirect3DDevice9Ex_SetDepthStencilSurface(g_dev, depth ? depth->surf : NULL);
}

static void scene(void)
{
    if (!g_in_scene && SUCCEEDED(IDirect3DDevice9Ex_BeginScene(g_dev))) g_in_scene = TRUE;
}

void gpu_begin_scene(void) { scene(); }
void gpu_end_scene(void) { end_scene_for_copy(); }

void gpu_clear(DWORD count, const void *rects, DWORD flags, DWORD color, float z, DWORD stencil)
{
    IDirect3DSurface9 *ds = NULL;
    if (FAILED(IDirect3DDevice9Ex_GetDepthStencilSurface(g_dev, &ds)) || !ds) flags &= ~(D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL);
    if (ds) {
        D3DSURFACE_DESC d;
        IDirect3DSurface9_GetDesc(ds, &d);
        if (d.Format != D3DFMT_D24S8) flags &= ~D3DCLEAR_STENCIL;
        IDirect3DSurface9_Release(ds);
    }
    if (flags) IDirect3DDevice9Ex_Clear(g_dev, count, rects, flags, color, z, stencil);
}

/* ---- state ---- */

void gpu_render_state(DWORD state, DWORD value) { IDirect3DDevice9Ex_SetRenderState(g_dev, state, value); }
void gpu_stage_state(DWORD stage, DWORD type, DWORD value) { IDirect3DDevice9Ex_SetTextureStageState(g_dev, stage, type, value); }
void gpu_sampler_state(DWORD stage, DWORD type, DWORD value) { IDirect3DDevice9Ex_SetSamplerState(g_dev, stage, type, value); }
void gpu_transform(DWORD type, const float *m) { IDirect3DDevice9Ex_SetTransform(g_dev, type, (const D3DMATRIX *)m); }
void gpu_material(const void *m) { IDirect3DDevice9Ex_SetMaterial(g_dev, m); }
void gpu_light(DWORD index, const void *light) { IDirect3DDevice9Ex_SetLight(g_dev, index, light); }
void gpu_light_enable(DWORD index, BOOL on) { IDirect3DDevice9Ex_LightEnable(g_dev, index, on); }
void gpu_clip_plane(DWORD index, const float *plane) { IDirect3DDevice9Ex_SetClipPlane(g_dev, index, plane); }
void gpu_texture(DWORD stage, GpuTex *t) { IDirect3DDevice9Ex_SetTexture(g_dev, stage, t ? (IDirect3DBaseTexture9 *)t->tex : NULL); }

void gpu_viewport(DWORD x, DWORD y, DWORD w, DWORD h, float minz, float maxz)
{
    D3DVIEWPORT9 v = { x, y, w, h, minz, maxz };
    IDirect3DDevice9Ex_SetViewport(g_dev, &v);
}

/* ---- drawing ---- */

static DWORD prim_count(DWORD prim, DWORD n)
{
    switch (prim) {
    case D3DPT_POINTLIST: return n;
    case D3DPT_LINELIST: return n / 2;
    case D3DPT_LINESTRIP: return n > 1 ? n - 1 : 0;
    case D3DPT_TRIANGLELIST: return n / 3;
    case D3DPT_TRIANGLESTRIP:
    case D3DPT_TRIANGLEFAN: return n > 2 ? n - 2 : 0;
    }
    return 0;
}

void gpu_draw(DWORD prim, DWORD fvf, const void *vertices, DWORD stride, DWORD vertex_count, const WORD *indices,
              DWORD index_count)
{
    DWORD n = prim_count(prim, indices ? index_count : vertex_count);
    if (!n || !vertex_count) return;
    scene();
    IDirect3DDevice9Ex_SetFVF(g_dev, fvf);
    if (indices)
        IDirect3DDevice9Ex_DrawIndexedPrimitiveUP(g_dev, prim, 0, vertex_count, n, indices, D3DFMT_INDEX16, vertices, stride);
    else
        IDirect3DDevice9Ex_DrawPrimitiveUP(g_dev, prim, n, vertices, stride);
}

/* ---- the screen ---- */

/* The swap chain follows the client area; then the back buffer, the part `dr` is drawn into. */
static IDirect3DSurface9 *back_buffer(void)
{
    int w, h;
    client_size(&w, &h);
    if ((UINT)w != g_pp.BackBufferWidth || (UINT)h != g_pp.BackBufferHeight) {
        g_pp.BackBufferWidth = w;
        g_pp.BackBufferHeight = h;
        HRESULT hr = IDirect3DDevice9Ex_ResetEx(g_dev, &g_pp, NULL);
        log_line("gpu: window %dx%d, ResetEx %08lx", w, h, hr);
    }
    IDirect3DSurface9 *bb = NULL;
    IDirect3DDevice9Ex_GetBackBuffer(g_dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    return bb;
}

/* Saves the back buffer as <FCR_FRAMES_DIR>\NNN.bmp. */
static void save_frame(IDirect3DSurface9 *bb, const char *name)
{
    int w = g_pp.BackBufferWidth, h = g_pp.BackBufferHeight;
    IDirect3DSurface9 *sys = NULL;
    if (FAILED(IDirect3DDevice9Ex_CreateOffscreenPlainSurface(g_dev, w, h, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL)))
        return;
    D3DLOCKED_RECT lr;
    if (SUCCEEDED(IDirect3DDevice9Ex_GetRenderTargetData(g_dev, bb, sys)) &&
        SUCCEEDED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY))) {
        char path[MAX_PATH];
        if (name) wsprintfA(path, "%s\\%s.bmp", g_frame_dir, name);
        else wsprintfA(path, "%s\\%03d.bmp", g_frame_dir, ++g_frame_no);
        FILE *f = fopen(path, "wb");
        if (f) {
            BITMAPFILEHEADER fh = { 0x4d42, sizeof fh + sizeof(BITMAPINFOHEADER) + w * h * 4, 0, 0,
                                    sizeof fh + sizeof(BITMAPINFOHEADER) };
            BITMAPINFOHEADER ih = { sizeof ih, w, -h, 1, 32 };
            fwrite(&fh, sizeof fh, 1, f);
            fwrite(&ih, sizeof ih, 1, f);
            for (int y = 0; y < h; y++) fwrite((BYTE *)lr.pBits + y * lr.Pitch, w * 4, 1, f);
            fclose(f);
            log_line("frame %s (%dx%d)", path, w, h);
        }
        IDirect3DSurface9_UnlockRect(sys);
    }
    IDirect3DSurface9_Release(sys);
}

/* Set by the menu projection stub (game.c widen_projection): the frame is a menu, its sides outside the 4:3 middle
   are blacked out before it is shown. */
volatile LONG g_menu_frame;

/* Set by the device when it draws a map tile (dd7_device.c): the frame shows the battlefield. g_game_view tells
   whether the last frame shown did; such frames keep their sides (the 3D is widened, the HUD stays in the middle). */
volatile LONG g_terrain_frame, g_game_view;

static void black_sides(IDirect3DSurface9 *bb)
{
    int w = g_pp.BackBufferWidth, h = g_pp.BackBufferHeight, mid = h * 4 / 3;
    static int off = -1;   /* FCR_NOBARS (tests) */
    if (off < 0) off = GetEnvironmentVariableA("FCR_NOBARS", NULL, 0) != 0;
    if (w - mid < 2 || off) return;
    RECT left = { 0, 0, (w - mid) / 2, h }, right = { (w - mid) / 2 + mid, 0, w, h };
    IDirect3DDevice9Ex_ColorFill(g_dev, bb, &left, D3DCOLOR_XRGB(0, 0, 0));
    IDirect3DDevice9Ex_ColorFill(g_dev, bb, &right, D3DCOLOR_XRGB(0, 0, 0));
}

/* FCR_INPUT "shot NAME": the next frame shown is saved as <FCR_FRAMES_DIR>\NAME.bmp */
static char g_shot[64];
static volatile LONG g_shot_wanted;

void gpu_request_shot(const char *name)
{
    lstrcpynA(g_shot, name, sizeof g_shot);
    InterlockedExchange(&g_shot_wanted, 1);
}

/* the system DirectDraw path (ddraw7.c) takes the waiting shot itself */
BOOL gpu_take_shot(char *name, int size)
{
    if (!g_shot_wanted || !InterlockedExchange(&g_shot_wanted, 0)) return FALSE;
    lstrcpynA(name, g_shot, size);
    return TRUE;
}

static int g_pic_w, g_pic_h;

void gpu_set_picture(int w, int h)
{
    g_pic_w = w;
    g_pic_h = h;
}

/* `d` (coordinates in the game's picture, g_pic_w x g_pic_h: the game presents to its own size) to the back buffer:
   the picture fills the back buffer's height in its middle, the sides are filled black. */
static void fit_picture(IDirect3DSurface9 *bb, RECT *d)
{
    int w = g_pp.BackBufferWidth, h = g_pp.BackBufferHeight;
    if (!g_pic_w || !g_pic_h || w * g_pic_h <= h * g_pic_w) return;
    int pw = MulDiv(h, g_pic_w, g_pic_h), x0 = (w - pw) / 2;
    RECT left = { 0, 0, x0, h }, right = { x0 + pw, 0, w, h };
    IDirect3DDevice9Ex_ColorFill(g_dev, bb, &left, D3DCOLOR_XRGB(0, 0, 0));
    IDirect3DDevice9Ex_ColorFill(g_dev, bb, &right, D3DCOLOR_XRGB(0, 0, 0));
    d->left = x0 + MulDiv(d->left, pw, g_pic_w);
    d->right = x0 + MulDiv(d->right, pw, g_pic_w);
    d->top = MulDiv(d->top, h, g_pic_h);
    d->bottom = MulDiv(d->bottom, h, g_pic_h);
}

static void show(IDirect3DSurface9 *src, const RECT *sr, const RECT *dr)
{
    end_scene_for_copy();
    IDirect3DSurface9 *bb = back_buffer();
    if (!bb) return;
    RECT d;
    if (dr) d = *dr;
    else if (g_pic_w) SetRect(&d, 0, 0, g_pic_w, g_pic_h);
    else SetRect(&d, 0, 0, g_pp.BackBufferWidth, g_pp.BackBufferHeight);
    fit_picture(bb, &d);
    log_once("gpu: present from %ld,%ld-%ld,%ld to %ld,%ld-%ld,%ld of %ux%u", sr ? sr->left : -1, sr ? sr->top : -1,
             sr ? sr->right : -1, sr ? sr->bottom : -1, d.left, d.top, d.right, d.bottom, g_pp.BackBufferWidth,
             g_pp.BackBufferHeight);
    IntersectRect(&d, &d, &(RECT){ 0, 0, (LONG)g_pp.BackBufferWidth, (LONG)g_pp.BackBufferHeight });
    if (!IsRectEmpty(&d)) IDirect3DDevice9Ex_StretchRect(g_dev, src, sr, bb, &d, D3DTEXF_LINEAR);
    g_game_view = InterlockedExchange(&g_terrain_frame, 0);
    if (InterlockedExchange(&g_menu_frame, 0) && !g_game_view) black_sides(bb);
    extern volatile LONG g_drawlog_req, g_drawlog_on;   /* dd7_device.c: one frame of draws to the log */
    if (g_drawlog_on) { g_drawlog_on = 0; log_line("drawlog: end of frame"); }
    if (g_drawlog_req && InterlockedExchange(&g_drawlog_req, 0)) g_drawlog_on = 1;
    if (g_frame_ms && (LONG)(GetTickCount() - g_next_frame) >= 0) {
        g_next_frame = GetTickCount() + g_frame_ms;
        save_frame(bb, NULL);
    }
    if (g_shot_wanted && InterlockedExchange(&g_shot_wanted, 0)) save_frame(bb, g_shot);
    IDirect3DSurface9_Release(bb);
    LARGE_INTEGER t0, t1, f;
    QueryPerformanceCounter(&t0);
    IDirect3DDevice9Ex_PresentEx(g_dev, NULL, NULL, NULL, NULL, 0);
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&f);
    /* every 10 s: presents per second and the time spent waiting in them */
    static DWORD stat_start, stat_count;
    static double stat_wait;
    stat_count++;
    stat_wait += (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
    DWORD now = GetTickCount();
    if (!stat_start) stat_start = now;
    if (now - stat_start >= 10000) {
        log_line("gpu: %.1f presents/s, %.1f ms waiting per present, %lu render target reads, %lu writes",
                 stat_count * 1000.0 / (now - stat_start), stat_wait / stat_count, stat_reads, stat_writes);
        stat_reads = stat_writes = 0;
        stat_start = now;
        stat_count = 0;
        stat_wait = 0;
    }
}

void gpu_present(GpuTarget *src, const RECT *sr, const RECT *dr)
{
    if (src && !src->depth) show(src->surf, sr, dr);
}

void gpu_present_pixels(const void *pixels, int pitch, int w, int h, int format, const RECT *dr)
{
    if (w != g_pix_w || h != g_pix_h) {
        if (g_pix_sys) IDirect3DSurface9_Release(g_pix_sys);
        if (g_pix_vid) IDirect3DSurface9_Release(g_pix_vid);
        g_pix_sys = g_pix_vid = NULL;
        IDirect3DDevice9Ex_CreateOffscreenPlainSurface(g_dev, w, h, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &g_pix_sys, NULL);
        IDirect3DDevice9Ex_CreateOffscreenPlainSurface(g_dev, w, h, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT, &g_pix_vid, NULL);
        g_pix_w = w;
        g_pix_h = h;
    }
    D3DLOCKED_RECT lr;
    if (!g_pix_sys || !g_pix_vid || FAILED(IDirect3DSurface9_LockRect(g_pix_sys, &lr, NULL, 0))) return;
    for (int y = 0; y < h; y++) {
        DWORD *out = (DWORD *)((BYTE *)lr.pBits + y * lr.Pitch);
        const BYTE *in = (const BYTE *)pixels + y * pitch;
        if (format == GPU_FMT_R5G6B5) {
            for (int x = 0; x < w; x++) {
                WORD p = ((const WORD *)in)[x];
                out[x] = (p >> 11 & 31) * 255 / 31 << 16 | (p >> 5 & 63) * 255 / 63 << 8 | (p & 31) * 255 / 31;
            }
        } else memcpy(out, in, w * 4);
    }
    IDirect3DSurface9_UnlockRect(g_pix_sys);
    end_scene_for_copy();
    IDirect3DDevice9Ex_UpdateSurface(g_dev, g_pix_sys, NULL, g_pix_vid, NULL);
    show(g_pix_vid, NULL, dr);
}
