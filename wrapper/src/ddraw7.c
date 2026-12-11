/* What the port changes in the system DirectDraw 7 the renderer uses (created through DirectDrawCreateEx).

   - Video memory: the renderer keeps a display mode only if it fits in the free video memory (0x732860 in 1.1),
     compared as a signed int. With 2 GB or more free the amount is negative, no mode fits, the screen is never
     opened and the game stays on a black window. IDirectDraw7::GetAvailableVidMem answers at most 1 GB.
   - Frame dump (tests): FCR_FRAMES=<seconds> FCR_FRAMES_DIR=<folder> saves the picture shown every that many seconds
     as <folder>\NNN.bmp, read from the back buffer when it is copied (Blt) or flipped to the primary surface.
   The hooks patch the shared vtables of IDirectDraw7 and IDirectDrawSurface7. */
#include "port.h"
#include "log.h"
#include <ddraw.h>
#include <d3d.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>

#define VIDMEM_MAX 0x40000000u

typedef HRESULT (WINAPI *CreateEx)(GUID *, void **, REFIID, IUnknown *);
static CreateEx real_DirectDrawCreateEx;
static HRESULT (WINAPI *real_GetAvailableVidMem)(IDirectDraw7 *, DDSCAPS2 *, DWORD *, DWORD *);
static HRESULT (WINAPI *real_CreateSurface)(IDirectDraw7 *, DDSURFACEDESC2 *, IDirectDrawSurface7 **, IUnknown *);
static HRESULT (WINAPI *real_Blt)(IDirectDrawSurface7 *, RECT *, IDirectDrawSurface7 *, RECT *, DWORD, DDBLTFX *);
static HRESULT (WINAPI *real_Flip)(IDirectDrawSurface7 *, IDirectDrawSurface7 *, DWORD);

static HRESULT (WINAPI *real_DDQueryInterface)(IDirectDraw7 *, REFIID, void **);
static HRESULT (WINAPI *real_D3DCreateDevice)(IDirect3D7 *, REFCLSID, IDirectDrawSurface7 *, IDirect3DDevice7 **);
static HRESULT (WINAPI *real_SetTransform)(IDirect3DDevice7 *, D3DTRANSFORMSTATETYPE, D3DMATRIX *);
static BOOL g_xform_log;

static IDirectDrawSurface7 *g_primary;
static DWORD g_frame_ms, g_next_frame;
static int g_frame_no;
static char g_frame_dir[MAX_PATH];

static void patch_slot(void **vt, int slot, void *repl, void **orig)
{
    if (vt[slot] == repl) return;
    DWORD old;
    VirtualProtect(&vt[slot], sizeof(void *), PAGE_READWRITE, &old);
    if (orig) *orig = vt[slot];
    vt[slot] = repl;
    VirtualProtect(&vt[slot], sizeof(void *), old, &old);
}

static HRESULT WINAPI my_GetAvailableVidMem(IDirectDraw7 *dd, DDSCAPS2 *caps, DWORD *total, DWORD *free)
{
    HRESULT hr = real_GetAvailableVidMem(dd, caps, total, free);
    if (SUCCEEDED(hr)) {
        log_once("GetAvailableVidMem: total %lu MB, free %lu MB", total ? *total >> 20 : 0, free ? *free >> 20 : 0);
        if (total && *total > VIDMEM_MAX) *total = VIDMEM_MAX;
        if (free && *free > VIDMEM_MAX) *free = VIDMEM_MAX;
    }
    return hr;
}

/* ---- frame dump ---- */

static int mask_shift(DWORD m) { int s = 0; while (m && !(m & 1)) { m >>= 1; s++; } return s; }
static int mask_bits(DWORD m) { int n = 0; while (m) { n += m & 1; m >>= 1; } return n; }

BOOL gpu_take_shot(char *name, int size);   /* gpu9.c: a "shot NAME" command is waiting */
static char g_shot_name[64];

static void save_surface(IDirectDrawSurface7 *s, const RECT *src)
{
    DDSURFACEDESC2 d = { sizeof d };
    if (FAILED(s->lpVtbl->Lock(s, NULL, &d, DDLOCK_WAIT | DDLOCK_READONLY, NULL))) return;
    RECT r = { 0, 0, (LONG)d.dwWidth, (LONG)d.dwHeight };
    if (src) r = *src;
    int w = r.right - r.left, h = r.bottom - r.top, bpp = d.ddpfPixelFormat.dwRGBBitCount;
    if (w > 0 && h > 0 && (bpp == 16 || bpp == 32)) {
        char path[MAX_PATH];
        if (g_shot_name[0]) wsprintfA(path, "%s\\%s.bmp", g_frame_dir, g_shot_name);
        else wsprintfA(path, "%s\\%03d.bmp", g_frame_dir, ++g_frame_no);
        g_shot_name[0] = 0;
        FILE *f = fopen(path, "wb");
        if (f) {
            int stride = (w * 3 + 3) & ~3;
            BITMAPFILEHEADER fh = { 0x4d42, sizeof fh + sizeof(BITMAPINFOHEADER) + stride * h, 0, 0,
                                    sizeof fh + sizeof(BITMAPINFOHEADER) };
            BITMAPINFOHEADER ih = { sizeof ih, w, h, 1, 24 };
            fwrite(&fh, sizeof fh, 1, f);
            fwrite(&ih, sizeof ih, 1, f);
            DWORD rm = d.ddpfPixelFormat.dwRBitMask, gm = d.ddpfPixelFormat.dwGBitMask, bm = d.ddpfPixelFormat.dwBBitMask;
            int rs = mask_shift(rm), gs = mask_shift(gm), bs = mask_shift(bm);
            int rb = mask_bits(rm), gb = mask_bits(gm), bb = mask_bits(bm);
            BYTE *line = malloc(stride);
            memset(line, 0, stride);
            for (int y = h - 1; y >= 0; y--) {
                BYTE *row = (BYTE *)d.lpSurface + (r.top + y) * d.lPitch;
                for (int x = 0; x < w; x++) {
                    DWORD p = bpp == 32 ? ((DWORD *)row)[r.left + x] : ((WORD *)row)[r.left + x];
                    line[x * 3 + 2] = (BYTE)(((p & rm) >> rs) * 255 / ((1u << rb) - 1));
                    line[x * 3 + 1] = (BYTE)(((p & gm) >> gs) * 255 / ((1u << gb) - 1));
                    line[x * 3 + 0] = (BYTE)(((p & bm) >> bs) * 255 / ((1u << bb) - 1));
                }
                fwrite(line, stride, 1, f);
            }
            free(line);
            fclose(f);
            log_line("frame %s (%dx%d, %d bpp)", path, w, h, bpp);
        }
    }
    s->lpVtbl->Unlock(s, NULL);
}

static BOOL frame_due(void)
{
    if (g_frame_dir[0] && gpu_take_shot(g_shot_name, sizeof g_shot_name)) return TRUE;
    if (!g_frame_ms) return FALSE;
    DWORD now = GetTickCount();
    if ((LONG)(now - g_next_frame) < 0) return FALSE;
    g_next_frame = now + g_frame_ms;
    return TRUE;
}

static HRESULT WINAPI my_Blt(IDirectDrawSurface7 *dst, RECT *dr, IDirectDrawSurface7 *src, RECT *sr, DWORD flags,
                             DDBLTFX *fx)
{
    if (dst == g_primary && src && frame_due()) save_surface(src, sr);
    return real_Blt(dst, dr, src, sr, flags, fx);
}

static HRESULT WINAPI my_Flip(IDirectDrawSurface7 *s, IDirectDrawSurface7 *target, DWORD flags)
{
    if (s == g_primary && frame_due()) {
        DDSCAPS2 caps = { DDSCAPS_BACKBUFFER };
        IDirectDrawSurface7 *back;
        if (SUCCEEDED(s->lpVtbl->GetAttachedSurface(s, &caps, &back))) {
            save_surface(back, NULL);
            back->lpVtbl->Release(back);
        }
    }
    return real_Flip(s, target, flags);
}

static HRESULT WINAPI my_CreateSurface(IDirectDraw7 *dd, DDSURFACEDESC2 *desc, IDirectDrawSurface7 **out, IUnknown *outer)
{
    HRESULT hr = real_CreateSurface(dd, desc, out, outer);
    if (SUCCEEDED(hr) && out && *out && desc && (desc->ddsCaps.dwCaps & DDSCAPS_PRIMARYSURFACE)) {
        g_primary = *out;
        void **vt = *(void ***)*out;
        patch_slot(vt, 5, (void *)my_Blt, (void **)&real_Blt);     /* IDirectDrawSurface7::Blt */
        patch_slot(vt, 11, (void *)my_Flip, (void **)&real_Flip);  /* IDirectDrawSurface7::Flip */
    }
    return hr;
}

/* ---- FCR_XFORMLOG=1 (tests): who sets which projection ---- */

static HRESULT WINAPI my_SetTransform(IDirect3DDevice7 *dev, D3DTRANSFORMSTATETYPE type, D3DMATRIX *m)
{
    if (type == D3DTRANSFORMSTATE_PROJECTION && m)
        log_once("projection %.3f %.3f %.3f %.3f from %p", m->_11, m->_22, m->_33, m->_34, _ReturnAddress());
    return real_SetTransform(dev, type, m);
}

static HRESULT WINAPI my_D3DCreateDevice(IDirect3D7 *d3d, REFCLSID cls, IDirectDrawSurface7 *s, IDirect3DDevice7 **out)
{
    HRESULT hr = real_D3DCreateDevice(d3d, cls, s, out);
    if (SUCCEEDED(hr) && out && *out) patch_slot(*(void ***)*out, 11, (void *)my_SetTransform, (void **)&real_SetTransform);
    return hr;
}

static HRESULT WINAPI my_DDQueryInterface(IDirectDraw7 *dd, REFIID iid, void **out)
{
    HRESULT hr = real_DDQueryInterface(dd, iid, out);
    if (SUCCEEDED(hr) && out && *out && IsEqualIID(iid, &IID_IDirect3D7))
        patch_slot(*(void ***)*out, 4, (void *)my_D3DCreateDevice, (void **)&real_D3DCreateDevice);
    return hr;
}

static GUID *known_guid(GUID *guid);

static HRESULT WINAPI my_DirectDrawCreateEx(GUID *guid, void **out, REFIID iid, IUnknown *outer)
{
    guid = known_guid(guid);
    HRESULT hr = real_DirectDrawCreateEx(guid, out, iid, outer);
    log_debug("DirectDrawCreateEx guid %p %s from %p = %08lx", (void *)guid,
              (DWORD_PTR)guid > 0x10000 ? fmt_guid(guid) : "-", _ReturnAddress(), hr);
    if (SUCCEEDED(hr) && out && *out) {
        void **vt = *(void ***)*out;
        patch_slot(vt, 23, (void *)my_GetAvailableVidMem, (void **)&real_GetAvailableVidMem);
        if (g_frame_dir[0]) patch_slot(vt, 6, (void *)my_CreateSurface, (void **)&real_CreateSurface);
        if (g_xform_log) patch_slot(vt, 0, (void *)my_DDQueryInterface, (void **)&real_DDQueryInterface);
    }
    return hr;
}

/* Device GUIDs. The game keeps the GUID pointers DirectDrawEnumerateExA hands to its callback (1.1 0x72fee0), and its
   own list of the GUIDs (0x731d10) is a vector that grows while it still points into its old buffer: DirectDrawCreateEx
   from 0x731c42 gets freed memory. Windows 9x left freed memory alone; today's heap does not, the GUID is garbage
   (DDERR_INVALIDDIRECTDRAWGUID, then a crash at 0x667f80). So the callback gets copies that stay, and a GUID the
   enumeration never gave becomes the one of the monitor the game window is on. */
typedef HRESULT (WINAPI *EnumerateExA)(LPDDENUMCALLBACKEXA, void *, DWORD);
static EnumerateExA real_EnumerateExA;
static LPDDENUMCALLBACKEXA g_game_enum_cb;
static GUID g_kept[32];
static HMONITOR g_kept_mon[32];
static int g_kept_count;
HWND game_window(void);

static BOOL WINAPI enum_cb(GUID *guid, char *desc, char *name, void *ctx, HMONITOR mon)
{
    if (guid) {
        int i = 0;
        while (i < g_kept_count && !IsEqualGUID(&g_kept[i], guid)) i++;
        if (i == g_kept_count && g_kept_count < ARRAYSIZE(g_kept)) {
            g_kept[i] = *guid;
            g_kept_mon[g_kept_count++] = mon;
        }
        if (i < g_kept_count) guid = &g_kept[i];
    }
    log_debug("DirectDrawEnumerateExA: %s \"%s\" %s monitor %p", guid ? fmt_guid(guid) : "primary", desc, name, (void *)mon);
    return g_game_enum_cb(guid, desc, name, ctx, mon);
}

static GUID *known_guid(GUID *guid)
{
    if (!guid || (DWORD_PTR)guid < 0x10000 || !g_kept_count) return guid;
    for (int i = 0; i < g_kept_count; i++)
        if (IsEqualGUID(&g_kept[i], guid)) return guid;
    HMONITOR mon = MonitorFromWindow(game_window(), MONITOR_DEFAULTTOPRIMARY);
    int pick = 0;
    for (int i = 0; i < g_kept_count; i++)
        if (g_kept_mon[i] == mon) pick = i;
    log_line("DirectDrawCreateEx: unknown device GUID %s (freed memory), using %s", fmt_guid(guid), fmt_guid(&g_kept[pick]));
    return &g_kept[pick];
}

static HRESULT WINAPI my_EnumerateExA(LPDDENUMCALLBACKEXA cb, void *ctx, DWORD flags)
{
    g_game_enum_cb = cb;
    return real_EnumerateExA(enum_cb, ctx, flags);
}

void *dd7_wrap_enumerate_ex(void *real)
{
    real_EnumerateExA = (EnumerateExA)real;
    return (void *)my_EnumerateExA;
}

void *dd7_wrap_create_ex(void *real)
{
    if (!real_DirectDrawCreateEx) {
        char v[MAX_PATH];
        if (GetEnvironmentVariableA("FCR_FRAMES_DIR", g_frame_dir, MAX_PATH) &&
            GetEnvironmentVariableA("FCR_FRAMES", v, sizeof v)) {
            g_frame_ms = (DWORD)(atof(v) * 1000);
            g_next_frame = GetTickCount() + g_frame_ms;
        }
    }
    g_xform_log = GetEnvironmentVariableA("FCR_XFORMLOG", NULL, 0) != 0;
    real_DirectDrawCreateEx = (CreateEx)real;
    return (void *)my_DirectDrawCreateEx;
}
