/* The port's renderer, game side: IDirect3D7, IDirect3DDevice7, IDirect3DVertexBuffer7. See dd7.h.

   The device keeps a copy of every state the game sets (the game reads render states back very often) and sends
   them to gpu9.c translated to Direct3D 9: the texture filter and address states of a stage became sampler states,
   a few old render states are dropped or mapped to their stage 0 equivalents. State blocks are ours: a recorded
   or captured list of states, replayed. */
#include "dd7.h"
#include "port.h"
#include "log.h"
#include <math.h>
#include <stdlib.h>

#define MAX_LIGHTS 32
#define MAX_STAGES 8
#define MAX_BLOCKS 256
#define XF_COUNT 24          /* Direct3D 7 transform types 1..23 */

typedef struct StateBlock {
    BYTE rs_on[256];
    DWORD rs[256];
    BYTE tss_on[MAX_STAGES][32];
    DWORD tss[MAX_STAGES][32];
    BYTE tex_on[MAX_STAGES];
    Surface *tex[MAX_STAGES];
    BYTE xf_on[XF_COUNT];
    D3DMATRIX xf[XF_COUNT];
    BOOL vp_on, mat_on;
    D3DVIEWPORT7 vp;
    D3DMATERIAL7 mat;
    BYTE light_on[MAX_LIGHTS], light_en_on[MAX_LIGHTS];
    D3DLIGHT7 light[MAX_LIGHTS];
    BOOL light_en[MAX_LIGHTS];
    BYTE clip_on[6];
    float clip[6][4];
} StateBlock;

typedef struct Device {
    IDirect3DDevice7 iface;
    LONG ref;
    DDraw *dd;
    DWORD rs[256];
    DWORD tss[MAX_STAGES][32];
    Surface *tex[MAX_STAGES];
    D3DMATRIX xf[XF_COUNT];
    D3DVIEWPORT7 vp;
    D3DMATERIAL7 mat;
    BOOL light_set[MAX_LIGHTS], light_en[MAX_LIGHTS];
    D3DLIGHT7 light[MAX_LIGHTS];
    float clip[6][4];
    StateBlock *rec;
    StateBlock *blocks[MAX_BLOCKS];
    BYTE *scratch;           /* strided vertices, interleaved */
    DWORD scratch_size;
    D3DCLIPSTATUS clip_status;   /* screen extents of what was drawn since the game last set them */
} Device;

Surface *g_dd7_target;
static unsigned g_frame_clears;   /* colour clears since the last present */

/* The main menu draws its 4:3 panel over the whole picture and never clears it: on a wider screen what passes
   through the sides would stay there. A frame the game did not clear is cleared after it is shown. */
void device_frame_shown(Surface *shown)
{
    log_once("dd7: %s colour clear in a frame", g_frame_clears ? "with a" : "without a");
    if (!g_frame_clears && shown == g_dd7_target && shown->target && dd7_gpu()) {
        gpu_clear(0, NULL, D3DCLEAR_TARGET, 0, 1.0f, 0);
        surface_drawn(shown);
    }
    g_frame_clears = 0;
}
static Device *g_device;
static const IDirect3DDevice7Vtbl dev_vtbl;
static const IDirect3DVertexBuffer7Vtbl vb_vtbl;

static inline Device *DEV(IDirect3DDevice7 *p) { return (Device *)p; }
static inline DDraw *D3D_DD(IDirect3D7 *p) { return DD7_CONTAINER(p, DDraw, d3d); }

static const D3DMATRIX identity = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

/* ---- state translation ---- */

static BOOL rs_passes(DWORD s)
{
    return s == 7 || s == 8 || s == 9 || (s >= 14 && s <= 16) || s == 19 || s == 20 || (s >= 22 && s <= 29) ||
           (s >= 34 && s <= 38) || s == 48 || (s >= 52 && s <= 60) || (s >= 128 && s <= 137) ||
           (s >= 139 && s <= 143) || (s >= 145 && s <= 148) || s == 151 || s == 152;
}

static DWORD min_filter(DWORD v) { return v >= 1 && v <= 3 ? v : 1; }
static DWORD mip_filter(DWORD v) { return v >= 1 && v <= 3 ? v - 1 : 0; }

static void tss_send(DWORD stage, DWORD type, DWORD v)
{
    switch (type) {
    case D3DTSS_ADDRESS: gpu_sampler_state(stage, 1, v); gpu_sampler_state(stage, 2, v); return;
    case D3DTSS_ADDRESSU: gpu_sampler_state(stage, 1, v); return;
    case D3DTSS_ADDRESSV: gpu_sampler_state(stage, 2, v); return;
    case D3DTSS_BORDERCOLOR: gpu_sampler_state(stage, 4, v); return;
    case D3DTSS_MAGFILTER: gpu_sampler_state(stage, 5, v == 5 ? 3 : v >= 2 ? 2 : 1); return;
    case D3DTSS_MINFILTER: gpu_sampler_state(stage, 6, min_filter(v)); return;
    case D3DTSS_MIPFILTER: gpu_sampler_state(stage, 7, mip_filter(v)); return;
    case D3DTSS_MIPMAPLODBIAS: gpu_sampler_state(stage, 8, v); return;
    case D3DTSS_MAXMIPLEVEL: gpu_sampler_state(stage, 9, v); return;
    case D3DTSS_MAXANISOTROPY: gpu_sampler_state(stage, 10, v); return;
    }
    if ((type >= 1 && type <= 11) || (type >= 22 && type <= 24)) gpu_stage_state(stage, type, v);
    else log_once("dd7: texture stage state %lu = %lu: not supported", type, v);
}

static void rs_send(DWORD s, DWORD v)
{
    if (s == D3DRENDERSTATE_ZENABLE) {
        gpu_render_state(s, g_dd7_target && g_dd7_target->depth ? v : 0);
        return;
    }
    if (rs_passes(s)) {
        gpu_render_state(s, v);
        return;
    }
    switch (s) {
    case D3DRENDERSTATE_ZBIAS: {
        float bias = -(float)v * 0.00002f;
        gpu_render_state(195 /* D3DRS_DEPTHBIAS */, *(DWORD *)&bias);
        return;
    }
    case D3DRENDERSTATE_TEXTUREMAG: gpu_sampler_state(0, 5, v >= 2 ? 2 : 1); return;
    case D3DRENDERSTATE_TEXTUREMIN:   /* D3DFILTER_NEAREST 1, LINEAR 2, MIPNEAREST 3, MIPLINEAR 4, LINEARMIP* 5, 6 */
        gpu_sampler_state(0, 6, v == 2 || v == 4 || v == 6 ? 2 : 1);
        gpu_sampler_state(0, 7, v >= 5 ? 2 : v >= 3 ? 1 : 0);
        return;
    case D3DRENDERSTATE_TEXTUREADDRESS: gpu_sampler_state(0, 1, v); gpu_sampler_state(0, 2, v); return;
    case D3DRENDERSTATE_TEXTUREADDRESSU: gpu_sampler_state(0, 1, v); return;
    case D3DRENDERSTATE_TEXTUREADDRESSV: gpu_sampler_state(0, 2, v); return;
    case D3DRENDERSTATE_BORDERCOLOR: gpu_sampler_state(0, 4, v); return;
    case D3DRENDERSTATE_MIPMAPLODBIAS: gpu_sampler_state(0, 8, v); return;
    case D3DRENDERSTATE_ANISOTROPY: gpu_sampler_state(0, 10, v); return;
    case D3DRENDERSTATE_ANTIALIAS:
    case D3DRENDERSTATE_TEXTUREPERSPECTIVE:
    case D3DRENDERSTATE_LINEPATTERN:
    case D3DRENDERSTATE_STIPPLEDALPHA:
    case D3DRENDERSTATE_FLUSHBATCH:
    case D3DRENDERSTATE_EXTENTS:
    case 30: case 31: case 32: case 39: case 40: case 51:   /* ZVISIBLE, SUBPIXEL(X), STIPPLEENABLE, EDGEANTIALIAS, TRANSLUCENTSORTINDEPENDENT */
        return;
    case D3DRENDERSTATE_COLORKEYENABLE:
    case D3DRENDERSTATE_COLORKEYBLENDENABLE:
        if (v) log_once("dd7: render state %lu (colour keyed textures) on: not supported yet", s);
        return;
    }
    if (s >= 64 && s <= 95) return;   /* stipple pattern */
    log_once("dd7: render state %lu = %lu: not supported", s, v);
}

void device_targets_changed(void)
{
    if (g_device) rs_send(D3DRENDERSTATE_ZENABLE, g_device->rs[D3DRENDERSTATE_ZENABLE]);
}

static DWORD xf_type(DWORD t)
{
    if (t == D3DTRANSFORMSTATE_WORLD) return 256;
    if (t >= D3DTRANSFORMSTATE_WORLD1 && t <= D3DTRANSFORMSTATE_WORLD3) return 257 + t - D3DTRANSFORMSTATE_WORLD1;
    return t;
}

/* ---- setters: recorded while a state block records, else kept and sent ---- */

static void set_rs(Device *d, DWORD s, DWORD v)
{
    if (s >= 256) return;
    if (d->rec) { d->rec->rs_on[s] = 1; d->rec->rs[s] = v; return; }
    d->rs[s] = v;
    rs_send(s, v);
}

static void set_tss(Device *d, DWORD stage, DWORD type, DWORD v)
{
    if (stage >= MAX_STAGES || type >= 32) return;
    if (d->rec) { d->rec->tss_on[stage][type] = 1; d->rec->tss[stage][type] = v; return; }
    d->tss[stage][type] = v;
    tss_send(stage, type, v);
}

static void set_tex(Device *d, DWORD stage, Surface *t)
{
    if (stage >= MAX_STAGES) return;
    Surface **slot = d->rec ? &d->rec->tex[stage] : &d->tex[stage];
    if (d->rec) d->rec->tex_on[stage] = 1;
    if (t) IDirectDrawSurface7_AddRef(&t->iface);
    if (*slot) IDirectDrawSurface7_Release(&(*slot)->iface);
    *slot = t;
    if (!d->rec && !t) gpu_texture(stage, NULL);
}

static void set_xf(Device *d, DWORD t, const D3DMATRIX *m)
{
    if (t >= XF_COUNT) { gpu_transform(xf_type(t), (const float *)m); return; }
    if (d->rec) { d->rec->xf_on[t] = 1; d->rec->xf[t] = *m; return; }
    d->xf[t] = *m;
    gpu_transform(xf_type(t), (const float *)m);
}

static void set_vp(Device *d, const D3DVIEWPORT7 *v)
{
    if (d->rec) { d->rec->vp_on = TRUE; d->rec->vp = *v; return; }
    d->vp = *v;
    gpu_viewport(v->dwX, v->dwY, v->dwWidth, v->dwHeight, v->dvMinZ, v->dvMaxZ);
}

static void set_mat(Device *d, const D3DMATERIAL7 *m)
{
    if (d->rec) { d->rec->mat_on = TRUE; d->rec->mat = *m; return; }
    d->mat = *m;
    gpu_material(m);
}

static void set_light(Device *d, DWORD i, const D3DLIGHT7 *l)
{
    if (i >= MAX_LIGHTS) { gpu_light(i, l); return; }
    if (d->rec) { d->rec->light_on[i] = 1; d->rec->light[i] = *l; return; }
    d->light[i] = *l;
    d->light_set[i] = TRUE;
    gpu_light(i, l);
}

static void set_light_en(Device *d, DWORD i, BOOL on)
{
    if (i >= MAX_LIGHTS) { gpu_light_enable(i, on); return; }
    if (d->rec) { d->rec->light_en_on[i] = 1; d->rec->light_en[i] = on; return; }
    d->light_en[i] = on;
    gpu_light_enable(i, on);
}

static void set_clip(Device *d, DWORD i, const float *p)
{
    if (i >= 6) return;
    if (d->rec) { d->rec->clip_on[i] = 1; memcpy(d->rec->clip[i], p, 16); return; }
    memcpy(d->clip[i], p, 16);
    gpu_clip_plane(i, p);
}

/* ---- state blocks ---- */

static void block_apply(Device *d, const StateBlock *b)
{
    for (int i = 0; i < 256; i++) if (b->rs_on[i]) set_rs(d, i, b->rs[i]);
    for (int s = 0; s < MAX_STAGES; s++) {
        for (int t = 0; t < 32; t++) if (b->tss_on[s][t]) set_tss(d, s, t, b->tss[s][t]);
        if (b->tex_on[s]) set_tex(d, s, b->tex[s]);
    }
    for (int t = 0; t < XF_COUNT; t++) if (b->xf_on[t]) set_xf(d, t, &b->xf[t]);
    if (b->vp_on) set_vp(d, &b->vp);
    if (b->mat_on) set_mat(d, &b->mat);
    for (int i = 0; i < MAX_LIGHTS; i++) {
        if (b->light_on[i]) set_light(d, i, &b->light[i]);
        if (b->light_en_on[i]) set_light_en(d, i, b->light_en[i]);
    }
    for (int i = 0; i < 6; i++) if (b->clip_on[i]) set_clip(d, i, b->clip[i]);
}

static void block_capture(Device *d, StateBlock *b)
{
    for (int i = 0; i < 256; i++) if (b->rs_on[i]) b->rs[i] = d->rs[i];
    for (int s = 0; s < MAX_STAGES; s++) {
        for (int t = 0; t < 32; t++) if (b->tss_on[s][t]) b->tss[s][t] = d->tss[s][t];
        if (b->tex_on[s] && b->tex[s] != d->tex[s]) {
            if (d->tex[s]) IDirectDrawSurface7_AddRef(&d->tex[s]->iface);
            if (b->tex[s]) IDirectDrawSurface7_Release(&b->tex[s]->iface);
            b->tex[s] = d->tex[s];
        }
    }
    for (int t = 0; t < XF_COUNT; t++) if (b->xf_on[t]) b->xf[t] = d->xf[t];
    if (b->vp_on) b->vp = d->vp;
    if (b->mat_on) b->mat = d->mat;
    for (int i = 0; i < MAX_LIGHTS; i++) {
        if (b->light_on[i]) b->light[i] = d->light[i];
        if (b->light_en_on[i]) b->light_en[i] = d->light_en[i];
    }
    for (int i = 0; i < 6; i++) if (b->clip_on[i]) memcpy(b->clip[i], d->clip[i], 16);
}

static void block_free(StateBlock *b)
{
    for (int s = 0; s < MAX_STAGES; s++) if (b->tex[s]) IDirectDrawSurface7_Release(&b->tex[s]->iface);
    free(b);
}

static HRESULT block_add(Device *d, StateBlock *b, DWORD *handle)
{
    for (DWORD i = 0; i < MAX_BLOCKS; i++) {
        if (!d->blocks[i]) {
            d->blocks[i] = b;
            *handle = i + 1;
            return D3D_OK;
        }
    }
    log_once("dd7: more than %d state blocks", MAX_BLOCKS);
    block_free(b);
    return DDERR_OUTOFMEMORY;
}

static StateBlock *block_get(Device *d, DWORD h)
{
    return h >= 1 && h <= MAX_BLOCKS ? d->blocks[h - 1] : NULL;
}

/* ---- default state ---- */

static void device_defaults(Device *d)
{
    static const struct { DWORD s, v; } rs[] = {
        { D3DRENDERSTATE_ZENABLE, D3DZB_TRUE }, { D3DRENDERSTATE_FILLMODE, D3DFILL_SOLID },
        { D3DRENDERSTATE_SHADEMODE, D3DSHADE_GOURAUD }, { D3DRENDERSTATE_ZWRITEENABLE, TRUE },
        { D3DRENDERSTATE_ALPHATESTENABLE, FALSE }, { D3DRENDERSTATE_LASTPIXEL, TRUE },
        { D3DRENDERSTATE_SRCBLEND, D3DBLEND_ONE }, { D3DRENDERSTATE_DESTBLEND, D3DBLEND_ZERO },
        { D3DRENDERSTATE_CULLMODE, D3DCULL_CCW }, { D3DRENDERSTATE_ZFUNC, D3DCMP_LESSEQUAL },
        { D3DRENDERSTATE_ALPHAREF, 0 }, { D3DRENDERSTATE_ALPHAFUNC, D3DCMP_ALWAYS },
        { D3DRENDERSTATE_DITHERENABLE, FALSE }, { D3DRENDERSTATE_ALPHABLENDENABLE, FALSE },
        { D3DRENDERSTATE_FOGENABLE, FALSE }, { D3DRENDERSTATE_SPECULARENABLE, FALSE },
        { D3DRENDERSTATE_FOGCOLOR, 0 }, { D3DRENDERSTATE_FOGTABLEMODE, D3DFOG_NONE },
        { D3DRENDERSTATE_FOGSTART, 0 }, { D3DRENDERSTATE_FOGEND, 0x3f800000 }, { D3DRENDERSTATE_FOGDENSITY, 0x3f800000 },
        { D3DRENDERSTATE_RANGEFOGENABLE, FALSE }, { D3DRENDERSTATE_STENCILENABLE, FALSE },
        { D3DRENDERSTATE_STENCILFAIL, D3DSTENCILOP_KEEP }, { D3DRENDERSTATE_STENCILZFAIL, D3DSTENCILOP_KEEP },
        { D3DRENDERSTATE_STENCILPASS, D3DSTENCILOP_KEEP }, { D3DRENDERSTATE_STENCILFUNC, D3DCMP_ALWAYS },
        { D3DRENDERSTATE_STENCILREF, 0 }, { D3DRENDERSTATE_STENCILMASK, 0xffffffff },
        { D3DRENDERSTATE_STENCILWRITEMASK, 0xffffffff }, { D3DRENDERSTATE_TEXTUREFACTOR, 0xffffffff },
        { D3DRENDERSTATE_CLIPPING, TRUE }, { D3DRENDERSTATE_LIGHTING, TRUE }, { D3DRENDERSTATE_AMBIENT, 0 },
        { D3DRENDERSTATE_FOGVERTEXMODE, D3DFOG_NONE }, { D3DRENDERSTATE_COLORVERTEX, TRUE },
        { D3DRENDERSTATE_LOCALVIEWER, TRUE }, { D3DRENDERSTATE_NORMALIZENORMALS, FALSE },
        { D3DRENDERSTATE_DIFFUSEMATERIALSOURCE, D3DMCS_COLOR1 }, { D3DRENDERSTATE_SPECULARMATERIALSOURCE, D3DMCS_COLOR2 },
        { D3DRENDERSTATE_AMBIENTMATERIALSOURCE, D3DMCS_MATERIAL }, { D3DRENDERSTATE_EMISSIVEMATERIALSOURCE, D3DMCS_MATERIAL },
        { D3DRENDERSTATE_VERTEXBLEND, 0 }, { D3DRENDERSTATE_CLIPPLANEENABLE, 0 },
        { D3DRENDERSTATE_TEXTUREPERSPECTIVE, TRUE }, { D3DRENDERSTATE_WRAP0, 0 },
    };
    for (size_t i = 0; i < ARRAYSIZE(rs); i++) set_rs(d, rs[i].s, rs[i].v);
    for (DWORD s = 0; s < MAX_STAGES; s++) {
        set_tss(d, s, D3DTSS_COLOROP, s ? D3DTOP_DISABLE : D3DTOP_MODULATE);
        set_tss(d, s, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        set_tss(d, s, D3DTSS_COLORARG2, D3DTA_CURRENT);
        set_tss(d, s, D3DTSS_ALPHAOP, s ? D3DTOP_DISABLE : D3DTOP_SELECTARG1);
        set_tss(d, s, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        set_tss(d, s, D3DTSS_ALPHAARG2, D3DTA_CURRENT);
        set_tss(d, s, D3DTSS_TEXCOORDINDEX, s);
        set_tss(d, s, D3DTSS_ADDRESSU, D3DTADDRESS_WRAP);
        set_tss(d, s, D3DTSS_ADDRESSV, D3DTADDRESS_WRAP);
        set_tss(d, s, D3DTSS_MAGFILTER, D3DTFG_POINT);
        set_tss(d, s, D3DTSS_MINFILTER, D3DTFN_POINT);
        set_tss(d, s, D3DTSS_MIPFILTER, D3DTFP_NONE);
        set_tss(d, s, D3DTSS_MAXANISOTROPY, 1);
        set_tss(d, s, D3DTSS_TEXTURETRANSFORMFLAGS, D3DTTFF_DISABLE);
    }
    for (DWORD t = 1; t < XF_COUNT; t++) set_xf(d, t, &identity);
    D3DVIEWPORT7 vp = { 0, 0, g_dd7_target->desc.dwWidth, g_dd7_target->desc.dwHeight, 0.0f, 1.0f };
    set_vp(d, &vp);
}

/* ---- caps ---- */

static void fill_device_desc(D3DDEVICEDESC7 *c, const GUID *guid, BOOL hw)
{
    ZeroMemory(c, sizeof *c);
    c->dwDevCaps = D3DDEVCAPS_FLOATTLVERTEX | D3DDEVCAPS_EXECUTESYSTEMMEMORY | D3DDEVCAPS_TLVERTEXSYSTEMMEMORY |
                   D3DDEVCAPS_TEXTURESYSTEMMEMORY | D3DDEVCAPS_DRAWPRIMTLVERTEX | D3DDEVCAPS_DRAWPRIMITIVES2 |
                   D3DDEVCAPS_DRAWPRIMITIVES2EX | D3DDEVCAPS_CANRENDERAFTERFLIP;
    if (hw) c->dwDevCaps |= D3DDEVCAPS_HWRASTERIZATION | D3DDEVCAPS_TEXTUREVIDEOMEMORY | D3DDEVCAPS_TLVERTEXVIDEOMEMORY |
                            D3DDEVCAPS_EXECUTEVIDEOMEMORY | D3DDEVCAPS_CANBLTSYSTONONLOCAL;
    if (IsEqualGUID(guid, &IID_IDirect3DTnLHalDevice)) c->dwDevCaps |= D3DDEVCAPS_HWTRANSFORMANDLIGHT;
    D3DPRIMCAPS p = { sizeof p };
    p.dwMiscCaps = D3DPMISCCAPS_MASKZ | D3DPMISCCAPS_CULLNONE | D3DPMISCCAPS_CULLCW | D3DPMISCCAPS_CULLCCW;
    p.dwRasterCaps = D3DPRASTERCAPS_DITHER | D3DPRASTERCAPS_ZTEST | D3DPRASTERCAPS_FOGVERTEX | D3DPRASTERCAPS_FOGTABLE |
                     D3DPRASTERCAPS_MIPMAPLODBIAS | D3DPRASTERCAPS_ZBIAS | D3DPRASTERCAPS_ANISOTROPY |
                     D3DPRASTERCAPS_WFOG | D3DPRASTERCAPS_ZFOG | D3DPRASTERCAPS_FOGRANGE;
    p.dwZCmpCaps = p.dwAlphaCmpCaps = 0xff;
    p.dwSrcBlendCaps = p.dwDestBlendCaps = 0x1fff;
    p.dwShadeCaps = D3DPSHADECAPS_COLORGOURAUDRGB | D3DPSHADECAPS_SPECULARGOURAUDRGB | D3DPSHADECAPS_ALPHAGOURAUDBLEND |
                    D3DPSHADECAPS_FOGGOURAUD;
    p.dwTextureCaps = D3DPTEXTURECAPS_PERSPECTIVE | D3DPTEXTURECAPS_ALPHA | D3DPTEXTURECAPS_TRANSPARENCY |
                      D3DPTEXTURECAPS_BORDER | D3DPTEXTURECAPS_POW2;
    p.dwTextureFilterCaps = D3DPTFILTERCAPS_NEAREST | D3DPTFILTERCAPS_LINEAR | D3DPTFILTERCAPS_MIPNEAREST |
                            D3DPTFILTERCAPS_MIPLINEAR | D3DPTFILTERCAPS_LINEARMIPNEAREST | D3DPTFILTERCAPS_LINEARMIPLINEAR |
                            D3DPTFILTERCAPS_MINFPOINT | D3DPTFILTERCAPS_MINFLINEAR | D3DPTFILTERCAPS_MINFANISOTROPIC |
                            D3DPTFILTERCAPS_MIPFPOINT | D3DPTFILTERCAPS_MIPFLINEAR | D3DPTFILTERCAPS_MAGFPOINT |
                            D3DPTFILTERCAPS_MAGFLINEAR | D3DPTFILTERCAPS_MAGFANISOTROPIC;
    p.dwTextureBlendCaps = D3DPTBLENDCAPS_DECAL | D3DPTBLENDCAPS_MODULATE | D3DPTBLENDCAPS_DECALALPHA |
                           D3DPTBLENDCAPS_MODULATEALPHA | D3DPTBLENDCAPS_COPY | D3DPTBLENDCAPS_ADD;
    p.dwTextureAddressCaps = D3DPTADDRESSCAPS_WRAP | D3DPTADDRESSCAPS_MIRROR | D3DPTADDRESSCAPS_CLAMP |
                             D3DPTADDRESSCAPS_BORDER | D3DPTADDRESSCAPS_INDEPENDENTUV;
    c->dpcLineCaps = c->dpcTriCaps = p;
    c->dwDeviceRenderBitDepth = DDBD_16 | DDBD_32;
    c->dwDeviceZBufferBitDepth = DDBD_16 | DDBD_24 | DDBD_32;
    c->dwMinTextureWidth = c->dwMinTextureHeight = 1;
    c->dwMaxTextureWidth = c->dwMaxTextureHeight = 2048;
    c->dwMaxTextureRepeat = 8192;
    c->dwMaxTextureAspectRatio = 2048;
    c->dwMaxAnisotropy = 16;
    c->dvGuardBandLeft = c->dvGuardBandTop = -16384.0f;
    c->dvGuardBandRight = c->dvGuardBandBottom = 16384.0f;
    c->dwStencilCaps = 0xff;
    c->dwFVFCaps = 8;
    c->dwTextureOpCaps = 0x1fffff | D3DTEXOPCAPS_DOTPRODUCT3;
    c->wMaxTextureBlendStages = 4;
    c->wMaxSimultaneousTextures = 4;
    c->dwMaxActiveLights = 8;
    c->dvMaxVertexW = 1e10f;
    c->deviceGUID = *guid;
    c->wMaxUserClipPlanes = 6;
    c->wMaxVertexBlendMatrices = 4;
    c->dwVertexProcessingCaps = D3DVTXPCAPS_TEXGEN | D3DVTXPCAPS_MATERIALSOURCE7 | D3DVTXPCAPS_VERTEXFOG |
                                D3DVTXPCAPS_DIRECTIONALLIGHTS | D3DVTXPCAPS_POSITIONALLIGHTS | D3DVTXPCAPS_LOCALVIEWER;
}

/* ---- IDirect3D7 ---- */

static HRESULT WINAPI d3d_QueryInterface(IDirect3D7 *This, REFIID riid, LPVOID *obj)
{
    return IDirectDraw7_QueryInterface(&D3D_DD(This)->iface, riid, obj);
}

static ULONG WINAPI d3d_AddRef(IDirect3D7 *This) { return IDirectDraw7_AddRef(&D3D_DD(This)->iface); }
static ULONG WINAPI d3d_Release(IDirect3D7 *This) { return IDirectDraw7_Release(&D3D_DD(This)->iface); }

static HRESULT WINAPI d3d_EnumDevices(IDirect3D7 *This, LPD3DENUMDEVICESCALLBACK7 cb, LPVOID ctx)
{
    static const struct { const GUID *guid; char *desc, *name; BOOL hw; } devs[] = {
        { &IID_IDirect3DRGBDevice, "Microsoft Direct3D RGB Software Emulation", "RGB Emulation", FALSE },
        { &IID_IDirect3DHALDevice, "Microsoft Direct3D Hardware acceleration through Direct3D HAL", "Direct3D HAL", TRUE },
        { &IID_IDirect3DTnLHalDevice, "Microsoft Direct3D Hardware Transform and Lighting acceleration capable device",
          "Direct3D T&L HAL", TRUE },
    };
    for (size_t i = 0; i < ARRAYSIZE(devs); i++) {
        D3DDEVICEDESC7 c;
        fill_device_desc(&c, devs[i].guid, devs[i].hw);
        if (cb(devs[i].desc, devs[i].name, &c, ctx) == D3DENUMRET_CANCEL) break;
    }
    return D3D_OK;
}

static HRESULT WINAPI d3d_CreateDevice(IDirect3D7 *This, REFCLSID cls, LPDIRECTDRAWSURFACE7 target, LPDIRECT3DDEVICE7 *out)
{
    Surface *t = target ? SURF(target) : NULL;
    *out = NULL;
    if (!t || t->kind != S_TARGET) {
        log_line("dd7: CreateDevice on a surface of kind %d: not supported", t ? t->kind : -1);
        return DDERR_INVALIDCAPS;
    }
    if (g_device) {
        log_line("dd7: CreateDevice: a second device is not supported");
        return DDERR_INVALIDPARAMS;
    }
    LOCKED_ENTER();
    Device *d = calloc(1, sizeof *d);
    d->iface.lpVtbl = (IDirect3DDevice7Vtbl *)&dev_vtbl;
    d->ref = 1;
    d->dd = D3D_DD(This);
    IDirectDraw7_AddRef(&d->dd->iface);
    IDirectDrawSurface7_AddRef(target);
    g_dd7_target = t;
    g_device = d;
    gpu_set_targets(t->target, t->depth ? t->depth->target : NULL);
    device_defaults(d);
    LOCKED_LEAVE();
    log_line("dd7: CreateDevice %s on %lux%lu, depth buffer %s", fmt_guid(cls), t->desc.dwWidth, t->desc.dwHeight,
             t->depth ? "yes" : "no");
    *out = &d->iface;
    return D3D_OK;
}

static HRESULT WINAPI d3d_CreateVertexBuffer(IDirect3D7 *This, LPD3DVERTEXBUFFERDESC desc, LPDIRECT3DVERTEXBUFFER7 *out,
                                             DWORD flags)
{
    if (!desc || !out) return DDERR_INVALIDPARAMS;
    VertexBuffer *vb = calloc(1, sizeof *vb);
    vb->iface.lpVtbl = (IDirect3DVertexBuffer7Vtbl *)&vb_vtbl;
    vb->ref = 1;
    vb->desc = *desc;
    vb->desc.dwSize = sizeof vb->desc;
    vb->stride = fvf_stride(desc->dwFVF);
    vb->mem = calloc(desc->dwNumVertices ? desc->dwNumVertices : 1, vb->stride ? vb->stride : 4);
    *out = &vb->iface;
    return D3D_OK;
}

static HRESULT WINAPI d3d_EnumZBufferFormats(IDirect3D7 *This, REFCLSID cls, LPD3DENUMPIXELFORMATSCALLBACK cb, LPVOID ctx)
{
    static const struct { DWORD flags, bits, stencil_bits, z, s; } f[] = {
        { DDPF_ZBUFFER, 16, 0, 0xffff, 0 },
        { DDPF_ZBUFFER, 32, 0, 0xffffff, 0 },
        { DDPF_ZBUFFER | DDPF_STENCILBUFFER, 32, 8, 0xffffff, 0xff000000 },
    };
    for (size_t i = 0; i < ARRAYSIZE(f); i++) {
        DDPIXELFORMAT pf = { sizeof pf, f[i].flags };
        pf.dwZBufferBitDepth = f[i].bits;
        pf.dwStencilBitDepth = f[i].stencil_bits;
        pf.dwZBitMask = f[i].z;
        pf.dwStencilBitMask = f[i].s;
        if (cb(&pf, ctx) == D3DENUMRET_CANCEL) break;
    }
    return D3D_OK;
}

static HRESULT WINAPI d3d_EvictManagedTextures(IDirect3D7 *This) { return D3D_OK; }

const IDirect3D7Vtbl d3d7_vtbl = {
    d3d_QueryInterface, d3d_AddRef, d3d_Release, d3d_EnumDevices, d3d_CreateDevice, d3d_CreateVertexBuffer,
    d3d_EnumZBufferFormats, d3d_EvictManagedTextures,
};

/* ---- IDirect3DDevice7 ---- */

static HRESULT WINAPI dev_QueryInterface(IDirect3DDevice7 *This, REFIID riid, LPVOID *obj)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDirect3DDevice7)) {
        *obj = This;
        IDirect3DDevice7_AddRef(This);
        return S_OK;
    }
    log_once("dd7: device QueryInterface %s: not supported", fmt_guid(riid));
    *obj = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI dev_AddRef(IDirect3DDevice7 *This) { return InterlockedIncrement(&DEV(This)->ref); }

static ULONG WINAPI dev_Release(IDirect3DDevice7 *This)
{
    Device *d = DEV(This);
    LONG r = InterlockedDecrement(&d->ref);
    if (r) return r;
    LOCKED_ENTER();
    for (int s = 0; s < MAX_STAGES; s++) if (d->tex[s]) IDirectDrawSurface7_Release(&d->tex[s]->iface);
    for (int i = 0; i < MAX_BLOCKS; i++) if (d->blocks[i]) block_free(d->blocks[i]);
    if (d->rec) block_free(d->rec);
    if (g_dd7_target) IDirectDrawSurface7_Release(&g_dd7_target->iface);
    g_dd7_target = NULL;
    g_device = NULL;
    IDirectDraw7_Release(&d->dd->iface);
    free(d->scratch);
    free(d);
    LOCKED_LEAVE();
    return 0;
}

static HRESULT WINAPI dev_GetCaps(IDirect3DDevice7 *This, LPD3DDEVICEDESC7 c)
{
    fill_device_desc(c, &IID_IDirect3DHALDevice, TRUE);
    return D3D_OK;
}

static HRESULT WINAPI dev_EnumTextureFormats(IDirect3DDevice7 *This, LPD3DENUMPIXELFORMATSCALLBACK cb, LPVOID ctx)
{
    static const struct { DWORD flags, bits, a, r, g, b; } f[] = {
        { DDPF_RGB | DDPF_ALPHAPIXELS, 32, 0xff000000, 0xff0000, 0xff00, 0xff },
        { DDPF_RGB, 32, 0, 0xff0000, 0xff00, 0xff },
        { DDPF_RGB, 16, 0, 0xf800, 0x7e0, 0x1f },
        { DDPF_RGB | DDPF_ALPHAPIXELS, 16, 0x8000, 0x7c00, 0x3e0, 0x1f },
        { DDPF_RGB, 16, 0, 0x7c00, 0x3e0, 0x1f },
        { DDPF_RGB | DDPF_ALPHAPIXELS, 16, 0xf000, 0xf00, 0xf0, 0xf },
    };
    for (size_t i = 0; i < ARRAYSIZE(f); i++) {
        DDPIXELFORMAT pf = { sizeof pf, f[i].flags };
        pf.dwRGBBitCount = f[i].bits;
        pf.dwRGBAlphaBitMask = f[i].a;
        pf.dwRBitMask = f[i].r;
        pf.dwGBitMask = f[i].g;
        pf.dwBBitMask = f[i].b;
        if (cb(&pf, ctx) == D3DENUMRET_CANCEL) break;
    }
    return D3D_OK;
}

static HRESULT WINAPI dev_BeginScene(IDirect3DDevice7 *This)
{
    LOCKED_ENTER();
    if (dd7_gpu()) gpu_begin_scene();
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_EndScene(IDirect3DDevice7 *This)
{
    LOCKED_ENTER();
    if (gpu_ready()) gpu_end_scene();
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetDirect3D(IDirect3DDevice7 *This, LPDIRECT3D7 *out)
{
    DDraw *dd = DEV(This)->dd;
    IDirectDraw7_AddRef(&dd->iface);
    *out = &dd->d3d;
    return D3D_OK;
}

static HRESULT WINAPI dev_SetRenderTarget(IDirect3DDevice7 *This, LPDIRECTDRAWSURFACE7 target, DWORD flags)
{
    Surface *t = target ? SURF(target) : NULL;
    if (!t || t->kind != S_TARGET) return DDERR_INVALIDPARAMS;
    LOCKED_ENTER();
    IDirectDrawSurface7_AddRef(target);
    if (g_dd7_target) IDirectDrawSurface7_Release(&g_dd7_target->iface);
    g_dd7_target = t;
    gpu_set_targets(t->target, t->depth ? t->depth->target : NULL);
    device_targets_changed();
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetRenderTarget(IDirect3DDevice7 *This, LPDIRECTDRAWSURFACE7 *out)
{
    if (!g_dd7_target) return DDERR_NOTFOUND;
    IDirectDrawSurface7_AddRef(&g_dd7_target->iface);
    *out = &g_dd7_target->iface;
    return D3D_OK;
}

static HRESULT WINAPI dev_Clear(IDirect3DDevice7 *This, DWORD count, LPD3DRECT rects, DWORD flags, D3DCOLOR color,
                                D3DVALUE z, DWORD stencil)
{
    LOCKED_ENTER();
    Device *d = DEV(This);
    log_once("dd7: Clear %lu rects (first %ld,%ld-%ld,%ld) flags %lx, viewport %lu,%lu %lux%lu, target %lux%lu",
             count, rects && count ? rects->x1 : -1, rects && count ? rects->y1 : -1, rects && count ? rects->x2 : -1,
             rects && count ? rects->y2 : -1, flags, d->vp.dwX, d->vp.dwY, d->vp.dwWidth, d->vp.dwHeight,
             g_dd7_target ? g_dd7_target->desc.dwWidth : 0, g_dd7_target ? g_dd7_target->desc.dwHeight : 0);
    if (flags & D3DCLEAR_TARGET) g_frame_clears++;
    extern volatile LONG g_drawlog_on;
    if (g_drawlog_on) log_line("clear %lu rects flags %lx colour %08lx z %g", count, flags, color, z);
    if (g_dd7_target && dd7_gpu()) {
        surface_to_gpu(g_dd7_target);
        gpu_clear(count, rects, flags, color, z, stencil);
        if (flags & D3DCLEAR_TARGET) surface_drawn(g_dd7_target);
    }
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_SetTransform(IDirect3DDevice7 *This, D3DTRANSFORMSTATETYPE t, LPD3DMATRIX m)
{
    if (!m) return DDERR_INVALIDPARAMS;
    static int xform_log = -1;   /* FCR_XFORMLOG=1 (tests): each different projection, once */
    if (xform_log < 0) xform_log = GetEnvironmentVariableA("FCR_XFORMLOG", NULL, 0) != 0;
    if (xform_log && t == D3DTRANSFORMSTATE_PROJECTION)
        log_once("projection 11 %.5g 22 %.5g 31 %.3g 32 %.3g 33 %.5g 34 %.3g 41 %.5g 42 %.5g 43 %.5g 44 %.3g from %p, viewport %lu,%lu %lux%lu",
                 m->_11, m->_22, m->_31, m->_32, m->_33, m->_34, m->_41, m->_42, m->_43, m->_44, _ReturnAddress(), DEV(This)->vp.dwX,
                 DEV(This)->vp.dwY, DEV(This)->vp.dwWidth, DEV(This)->vp.dwHeight);
    LOCKED_ENTER();
    set_xf(DEV(This), t, m);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetTransform(IDirect3DDevice7 *This, D3DTRANSFORMSTATETYPE t, LPD3DMATRIX m)
{
    *m = t < XF_COUNT ? DEV(This)->xf[t] : identity;
    return D3D_OK;
}

static HRESULT WINAPI dev_MultiplyTransform(IDirect3DDevice7 *This, D3DTRANSFORMSTATETYPE t, LPD3DMATRIX m)
{
    if (t >= XF_COUNT || !m) return DDERR_INVALIDPARAMS;
    const float *a = (const float *)m, *c = (const float *)&DEV(This)->xf[t];
    D3DMATRIX r;
    float *o = (float *)&r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a[i * 4 + k] * c[k * 4 + j];
            o[i * 4 + j] = s;
        }
    LOCKED_ENTER();
    set_xf(DEV(This), t, &r);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_SetViewport(IDirect3DDevice7 *This, LPD3DVIEWPORT7 v)
{
    if (!v) return DDERR_INVALIDPARAMS;
    LOCKED_ENTER();
    set_vp(DEV(This), v);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetViewport(IDirect3DDevice7 *This, LPD3DVIEWPORT7 v)
{
    *v = DEV(This)->vp;
    return D3D_OK;
}

static HRESULT WINAPI dev_SetMaterial(IDirect3DDevice7 *This, LPD3DMATERIAL7 m)
{
    if (!m) return DDERR_INVALIDPARAMS;
    LOCKED_ENTER();
    set_mat(DEV(This), m);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetMaterial(IDirect3DDevice7 *This, LPD3DMATERIAL7 m) { *m = DEV(This)->mat; return D3D_OK; }

static HRESULT WINAPI dev_SetLight(IDirect3DDevice7 *This, DWORD i, LPD3DLIGHT7 l)
{
    if (!l) return DDERR_INVALIDPARAMS;
    LOCKED_ENTER();
    set_light(DEV(This), i, l);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetLight(IDirect3DDevice7 *This, DWORD i, LPD3DLIGHT7 l)
{
    Device *d = DEV(This);
    if (i >= MAX_LIGHTS || !d->light_set[i]) return DDERR_INVALIDPARAMS;
    *l = d->light[i];
    return D3D_OK;
}

static HRESULT WINAPI dev_SetRenderState(IDirect3DDevice7 *This, D3DRENDERSTATETYPE s, DWORD v)
{
    LOCKED_ENTER();
    set_rs(DEV(This), s, v);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetRenderState(IDirect3DDevice7 *This, D3DRENDERSTATETYPE s, LPDWORD v)
{
    if ((DWORD)s >= 256 || !v) return DDERR_INVALIDPARAMS;
    *v = DEV(This)->rs[s];
    return D3D_OK;
}

static HRESULT WINAPI dev_BeginStateBlock(IDirect3DDevice7 *This)
{
    Device *d = DEV(This);
    if (d->rec) return D3DERR_INBEGINSTATEBLOCK;
    d->rec = calloc(1, sizeof *d->rec);
    return D3D_OK;
}

static HRESULT WINAPI dev_EndStateBlock(IDirect3DDevice7 *This, LPDWORD handle)
{
    Device *d = DEV(This);
    if (!d->rec) return D3DERR_NOTINBEGINSTATEBLOCK;
    StateBlock *b = d->rec;
    d->rec = NULL;
    return block_add(d, b, handle);
}

static HRESULT WINAPI dev_ApplyStateBlock(IDirect3DDevice7 *This, DWORD h)
{
    Device *d = DEV(This);
    StateBlock *b = block_get(d, h);
    if (!b) return D3DERR_INVALIDSTATEBLOCK;
    LOCKED_ENTER();
    block_apply(d, b);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_CaptureStateBlock(IDirect3DDevice7 *This, DWORD h)
{
    Device *d = DEV(This);
    StateBlock *b = block_get(d, h);
    if (!b) return D3DERR_INVALIDSTATEBLOCK;
    LOCKED_ENTER();
    block_capture(d, b);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_DeleteStateBlock(IDirect3DDevice7 *This, DWORD h)
{
    Device *d = DEV(This);
    StateBlock *b = block_get(d, h);
    if (!b) return D3DERR_INVALIDSTATEBLOCK;
    LOCKED_ENTER();
    block_free(b);
    d->blocks[h - 1] = NULL;
    LOCKED_LEAVE();
    return D3D_OK;
}

/* D3DSBT_ALL 1, PIXELSTATE 2, VERTEXSTATE 3: render and stage states in all three, the rest in "all" and "vertex". */
static HRESULT WINAPI dev_CreateStateBlock(IDirect3DDevice7 *This, D3DSTATEBLOCKTYPE type, LPDWORD handle)
{
    Device *d = DEV(This);
    StateBlock *b = calloc(1, sizeof *b);
    memset(b->rs_on, 1, sizeof b->rs_on);
    memset(b->tss_on, 1, sizeof b->tss_on);
    if (type != D3DSBT_VERTEXSTATE) memset(b->tex_on, 1, sizeof b->tex_on);
    if (type != D3DSBT_PIXELSTATE) {
        memset(b->xf_on + 1, 1, XF_COUNT - 1);
        b->vp_on = b->mat_on = TRUE;
        for (int i = 0; i < MAX_LIGHTS; i++) b->light_on[i] = (BYTE)d->light_set[i];
        memset(b->light_en_on, 1, sizeof b->light_en_on);
        memset(b->clip_on, 1, sizeof b->clip_on);
    }
    LOCKED_ENTER();
    block_capture(d, b);
    LOCKED_LEAVE();
    return block_add(d, b, handle);
}

static HRESULT WINAPI dev_PreLoad(IDirect3DDevice7 *This, LPDIRECTDRAWSURFACE7 s)
{
    LOCKED_ENTER();
    if (s) surface_sync_texture(SURF(s));
    LOCKED_LEAVE();
    return D3D_OK;
}

/* ---- drawing ---- */

static BOOL draw_begin(Device *d)
{
    if (!g_dd7_target || !dd7_gpu()) return FALSE;
    surface_to_gpu(g_dd7_target);
    for (DWORD s = 0; s < MAX_STAGES; s++) {
        Surface *t = d->tex[s];
        if (!t) continue;
        surface_sync_texture(t);
        gpu_texture(s, t->top->tex);
    }
    return TRUE;
}

/* "drawlog" test command (input.c): every draw of the next whole frame goes to the log. */
volatile LONG g_drawlog_req, g_drawlog_on;

static void log_draw(Device *d, D3DPRIMITIVETYPE prim, DWORD fvf, const BYTE *v, DWORD stride, DWORD vcount, DWORD icount)
{
    float lo[4] = { 1e30f, 1e30f, 1e30f, 1e30f }, hi[4] = { -1e30f, -1e30f, -1e30f, -1e30f };
    int n = (fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW ? 4 : 3;
    for (DWORD i = 0; i < vcount; i++)
        for (int k = 0; k < n; k++) {
            float f = ((const float *)(v + i * stride))[k];
            if (f < lo[k]) lo[k] = f;
            if (f > hi[k]) hi[k] = f;
        }
    log_line("draw prim %d fvf %lx v %lu i %lu x %g..%g y %g..%g z %g..%g w %g..%g tex %p z %lu/%lu zw %lu fog %lu cull %lu atest %lu "
             "ablend %lu clip %lu light %lu vp %lu,%lu %lux%lu proj22 %g world %g,%g,%g view43 %g view %g %g %g %g %g %g %g %g world %g %g",
             prim, fvf, vcount, icount,
             lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], n == 4 ? lo[3] : 0, n == 4 ? hi[3] : 0, (void *)d->tex[0],
             d->rs[D3DRENDERSTATE_ZENABLE], d->rs[D3DRENDERSTATE_ZFUNC], d->rs[D3DRENDERSTATE_ZWRITEENABLE],
             d->rs[D3DRENDERSTATE_FOGENABLE], d->rs[D3DRENDERSTATE_CULLMODE],
             d->rs[D3DRENDERSTATE_ALPHATESTENABLE], d->rs[D3DRENDERSTATE_ALPHABLENDENABLE], d->rs[D3DRENDERSTATE_CLIPPING],
             d->rs[D3DRENDERSTATE_LIGHTING], d->vp.dwX, d->vp.dwY, d->vp.dwWidth, d->vp.dwHeight,
             d->xf[D3DTRANSFORMSTATE_PROJECTION]._22, d->xf[D3DTRANSFORMSTATE_WORLD]._41, d->xf[D3DTRANSFORMSTATE_WORLD]._42,
             d->xf[D3DTRANSFORMSTATE_WORLD]._43, d->xf[D3DTRANSFORMSTATE_VIEW]._43,
             d->xf[D3DTRANSFORMSTATE_VIEW]._11, d->xf[D3DTRANSFORMSTATE_VIEW]._12, d->xf[D3DTRANSFORMSTATE_VIEW]._21,
             d->xf[D3DTRANSFORMSTATE_VIEW]._22, d->xf[D3DTRANSFORMSTATE_VIEW]._33, d->xf[D3DTRANSFORMSTATE_VIEW]._41,
             d->xf[D3DTRANSFORMSTATE_VIEW]._42, d->xf[D3DTRANSFORMSTATE_VIEW]._32,
             d->xf[D3DTRANSFORMSTATE_WORLD]._11, d->xf[D3DTRANSFORMSTATE_WORLD]._22);
    if (n == 3) {   /* where it lands on the screen */
        D3DMATRIX *w = &d->xf[D3DTRANSFORMSTATE_WORLD], *vw = &d->xf[D3DTRANSFORMSTATE_VIEW], *pr = &d->xf[D3DTRANSFORMSTATE_PROJECTION];
        float sx0 = 1e30f, sx1 = -1e30f, sy0 = 1e30f, sy1 = -1e30f, vz0 = 1e30f, vz1 = -1e30f, vd1 = 0;
        int behind = 0;
        for (DWORD i = 0; i < vcount; i++) {
            const float *f = (const float *)(v + i * stride);
            float a[4] = { f[0], f[1], f[2], 1 }, b[4], c[4];
            const D3DMATRIX *ms[3] = { w, vw, pr };
            for (int m = 0; m < 3; m++) {
                const float *mm = (const float *)ms[m];
                for (int k = 0; k < 4; k++) b[k] = a[0] * mm[k] + a[1] * mm[4 + k] + a[2] * mm[8 + k] + a[3] * mm[12 + k];
                memcpy(a, b, sizeof a);
                if (m == 1) {
                    if (a[2] < vz0) vz0 = a[2];
                    if (a[2] > vz1) vz1 = a[2];
                    float dist = sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
                    if (dist > vd1) vd1 = dist;
                }
            }
            memcpy(c, a, sizeof c);
            if (c[3] <= 0.0001f) { behind++; continue; }
            float x = d->vp.dwX + (c[0] / c[3] + 1) * 0.5f * d->vp.dwWidth, y = d->vp.dwY + (1 - c[1] / c[3]) * 0.5f * d->vp.dwHeight;
            if (x < sx0) sx0 = x;
            if (x > sx1) sx1 = x;
            if (y < sy0) sy0 = y;
            if (y > sy1) sy1 = y;
        }
        log_line("  camera z %.0f..%.0f, distance up to %.0f", vz0, vz1, vd1);
        log_line("  screen x %.0f..%.0f y %.0f..%.0f, %d behind; material diffuse %.2f %.2f %.2f ambient %.2f %.2f %.2f emissive %.2f %.2f %.2f, ambient light %08lx",
                 sx0, sx1, sy0, sy1, behind, d->mat.diffuse.r, d->mat.diffuse.g, d->mat.diffuse.b, d->mat.ambient.r,
                 d->mat.ambient.g, d->mat.ambient.b, d->mat.emissive.r, d->mat.emissive.g, d->mat.emissive.b,
                 d->rs[D3DRENDERSTATE_AMBIENT]);
    }
    log_line("  fog %lu colour %08lx table %lu vertex %lu start %g end %g density %g range %lu specular %lu",
             d->rs[D3DRENDERSTATE_FOGENABLE], d->rs[D3DRENDERSTATE_FOGCOLOR], d->rs[D3DRENDERSTATE_FOGTABLEMODE],
             d->rs[D3DRENDERSTATE_FOGVERTEXMODE], *(float *)&d->rs[D3DRENDERSTATE_FOGSTART],
             *(float *)&d->rs[D3DRENDERSTATE_FOGEND], *(float *)&d->rs[D3DRENDERSTATE_FOGDENSITY],
             d->rs[D3DRENDERSTATE_RANGEFOGENABLE], d->rs[D3DRENDERSTATE_SPECULARENABLE]);
    if ((fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZ && (fvf & D3DFVF_DIFFUSE) && !(fvf & D3DFVF_NORMAL)) {
        Surface *t = d->tex[0];
        DWORD lit = 0;
        if (t && t->mem && t->bpp == 4)
            for (DWORD y = 0; y < t->desc.dwHeight; y++)
                for (DWORD x = 0; x < t->desc.dwWidth; x++)
                    if (((DWORD *)(t->mem + y * t->desc.lPitch))[x] & 0xffffff) lit++;
        DWORD col_a0 = 0, col_aff = 0, blk_a0 = 0, blk_aff = 0, sample = 0;
        if (t && t->mem && t->bpp == 4)
            for (DWORD y = 0; y < t->desc.dwHeight; y++)
                for (DWORD x = 0; x < t->desc.dwWidth; x++) {
                    DWORD p = ((DWORD *)(t->mem + y * t->desc.lPitch))[x];
                    if (p & 0xffffff) { if (p >> 24) col_aff++; else col_a0++; if (!sample) sample = p; }
                    else { if (p >> 24) blk_aff++; else blk_a0++; }
                }
        log_line("  coloured: %lu with alpha, %lu without (e.g. %08lx); black: %lu with alpha, %lu without", col_aff, col_a0,
                 sample, blk_aff, blk_a0);
        char per[256] = "";
        int levels = 0;
        for (Surface *l = t ? t->top : NULL; l; l = l->next, levels++) {
            DWORD na = 0;
            if (l->mem && l->bpp == 4)
                for (DWORD y = 0; y < l->desc.dwHeight; y++)
                    for (DWORD x = 0; x < l->desc.dwWidth; x++)
                        if (((DWORD *)(l->mem + y * l->desc.lPitch))[x] >> 24) na++;
            wsprintfA(per + lstrlenA(per), " %lux%lu:%lu", l->desc.dwWidth, l->desc.dwHeight, na);
            if (lstrlenA(per) > 200) break;
        }
        log_line("  levels (size:pixels with alpha)%s; min %lu mag %lu mip %lu lodbias %lu maxmip %lu", per,
                 d->tss[0][D3DTSS_MINFILTER], d->tss[0][D3DTSS_MAGFILTER], d->tss[0][D3DTSS_MIPFILTER],
                 d->tss[0][D3DTSS_MIPMAPLODBIAS], d->tss[0][D3DTSS_MAXMIPLEVEL]);
        log_line("  %lu coloured pixels, top %p dirty %d gpu %p", lit, t ? (void *)t->top : NULL, t ? t->top->dirty : -1,
                 t ? (void *)t->top->tex : NULL);
        log_line("  diffuse %08lx %08lx tex %ux%u format %d first pixel %08lx | stage0 color %lu %lu %lu alpha %lu %lu %lu "
                 "aref %lu afunc %lu src %lu dst %lu tfactor %08lx", *(const DWORD *)(v + 12),
                 *(const DWORD *)(v + stride + 12), t ? t->desc.dwWidth : 0, t ? t->desc.dwHeight : 0, t ? t->format : -1,
                 t && t->mem ? *(DWORD *)t->mem : 0, d->tss[0][D3DTSS_COLOROP], d->tss[0][D3DTSS_COLORARG1],
                 d->tss[0][D3DTSS_COLORARG2], d->tss[0][D3DTSS_ALPHAOP], d->tss[0][D3DTSS_ALPHAARG1],
                 d->tss[0][D3DTSS_ALPHAARG2], d->rs[D3DRENDERSTATE_ALPHAREF], d->rs[D3DRENDERSTATE_ALPHAFUNC],
                 d->rs[D3DRENDERSTATE_SRCBLEND], d->rs[D3DRENDERSTATE_DESTBLEND], d->rs[D3DRENDERSTATE_TEXTUREFACTOR]);
    }
}

/* The game finds what is under the cursor from the screen extents of each object (0x752a60, 1.1): it sets the clip
   status to an empty rectangle, draws the object with D3DRENDERSTATE_EXTENTS on and reads back the rectangle its
   vertices covered. The vertices are projected here like the GPU does, clipped to the viewport. */
static void update_extents(Device *d, DWORD fvf, const BYTE *v, DWORD stride, DWORD vcount)
{
    D3DCLIPSTATUS *cs = &d->clip_status;
    float x0 = cs->minx, x1 = cs->maxx, y0 = cs->miny, y1 = cs->maxy;
    const float vx0 = (float)d->vp.dwX, vy0 = (float)d->vp.dwY;
    const float vx1 = vx0 + d->vp.dwWidth, vy1 = vy0 + d->vp.dwHeight;
    BOOL any = FALSE;
    if ((fvf & D3DFVF_POSITION_MASK) == D3DFVF_XYZRHW) {
        for (DWORD i = 0; i < vcount; i++) {
            const float *f = (const float *)(v + i * stride);
            x0 = min(x0, f[0]); x1 = max(x1, f[0]); y0 = min(y0, f[1]); y1 = max(y1, f[1]);
            any = TRUE;
        }
    } else {
        float m[16];   /* world * view * projection */
        const float *w = (const float *)&d->xf[D3DTRANSFORMSTATE_WORLD], *vw = (const float *)&d->xf[D3DTRANSFORMSTATE_VIEW],
                    *pr = (const float *)&d->xf[D3DTRANSFORMSTATE_PROJECTION];
        float wv[16];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) {
                wv[r * 4 + c] = w[r * 4] * vw[c] + w[r * 4 + 1] * vw[4 + c] + w[r * 4 + 2] * vw[8 + c] + w[r * 4 + 3] * vw[12 + c];
            }
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++)
                m[r * 4 + c] = wv[r * 4] * pr[c] + wv[r * 4 + 1] * pr[4 + c] + wv[r * 4 + 2] * pr[8 + c] + wv[r * 4 + 3] * pr[12 + c];
        for (DWORD i = 0; i < vcount; i++) {
            const float *f = (const float *)(v + i * stride);
            float cw = f[0] * m[3] + f[1] * m[7] + f[2] * m[11] + m[15];
            if (cw <= 0.0001f) continue;   /* behind the camera */
            float cx = (f[0] * m[0] + f[1] * m[4] + f[2] * m[8] + m[12]) / cw;
            float cy = (f[0] * m[1] + f[1] * m[5] + f[2] * m[9] + m[13]) / cw;
            float x = vx0 + (cx + 1) * 0.5f * d->vp.dwWidth, y = vy0 + (1 - cy) * 0.5f * d->vp.dwHeight;
            x0 = min(x0, x); x1 = max(x1, x); y0 = min(y0, y); y1 = max(y1, y);
            any = TRUE;
        }
    }
    if (!any) return;
    cs->minx = max(x0, vx0); cs->maxx = min(x1, vx1);
    cs->miny = max(y0, vy0); cs->maxy = min(y1, vy1);
}

static void draw(Device *d, D3DPRIMITIVETYPE prim, DWORD fvf, const void *v, DWORD stride, DWORD vcount,
                 const WORD *idx, DWORD icount, DWORD flags)
{
    LOCKED_ENTER();
    if (g_drawlog_on) log_draw(d, prim, fvf, v, stride, vcount, icount);
    if (fvf == 0x152) { extern volatile LONG g_terrain_frame; g_terrain_frame = 1; }   /* a map tile: see gpu9.c */
    if (d->rs[D3DRENDERSTATE_EXTENTS] && !(flags & D3DDP_DONOTUPDATEEXTENTS)) update_extents(d, fvf, v, stride, vcount);
    if (draw_begin(d)) {
        gpu_draw(prim, fvf, v, stride, vcount, idx, icount);
        surface_drawn(g_dd7_target);
    }
    LOCKED_LEAVE();
}

static HRESULT WINAPI dev_DrawPrimitive(IDirect3DDevice7 *This, D3DPRIMITIVETYPE prim, DWORD fvf, LPVOID v, DWORD n,
                                        DWORD flags)
{
    draw(DEV(This), prim, fvf, v, fvf_stride(fvf), n, NULL, 0, flags);
    return D3D_OK;
}

static HRESULT WINAPI dev_DrawIndexedPrimitive(IDirect3DDevice7 *This, D3DPRIMITIVETYPE prim, DWORD fvf, LPVOID v,
                                               DWORD vcount, LPWORD idx, DWORD icount, DWORD flags)
{
    draw(DEV(This), prim, fvf, v, fvf_stride(fvf), vcount, idx, icount, flags);
    return D3D_OK;
}

static HRESULT WINAPI dev_SetClipStatus(IDirect3DDevice7 *This, LPD3DCLIPSTATUS s)
{
    if (!s) return DDERR_INVALIDPARAMS;
    LOCKED_ENTER();
    D3DCLIPSTATUS *cs = &DEV(This)->clip_status;
    if (s->dwFlags & D3DCLIPSTATUS_STATUS) cs->dwStatus = s->dwStatus;
    if (s->dwFlags & (D3DCLIPSTATUS_EXTENTS2 | D3DCLIPSTATUS_EXTENTS3)) {
        cs->minx = s->minx; cs->maxx = s->maxx; cs->miny = s->miny; cs->maxy = s->maxy;
    }
    if (s->dwFlags & D3DCLIPSTATUS_EXTENTS3) { cs->minz = s->minz; cs->maxz = s->maxz; }
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetClipStatus(IDirect3DDevice7 *This, LPD3DCLIPSTATUS s)
{
    if (!s) return DDERR_INVALIDPARAMS;
    LOCKED_ENTER();
    *s = DEV(This)->clip_status;
    LOCKED_LEAVE();
    s->dwFlags = D3DCLIPSTATUS_STATUS | D3DCLIPSTATUS_EXTENTS2;
    return D3D_OK;
}

/* Strided vertices become interleaved ones, in the FVF's order. */
static const void *interleave(Device *d, DWORD fvf, const D3DDRAWPRIMITIVESTRIDEDDATA *in, DWORD count, DWORD *stride)
{
    DWORD st = fvf_stride(fvf), need = st * count;
    if (need > d->scratch_size) {
        free(d->scratch);
        d->scratch = malloc(need);
        d->scratch_size = need;
    }
    DWORD pos = 0;
    switch (fvf & D3DFVF_POSITION_MASK) {
    case D3DFVF_XYZ: pos = 12; break;
    case D3DFVF_XYZRHW: pos = 16; break;
    default: pos = 12 + 4 * (((fvf & D3DFVF_POSITION_MASK) - D3DFVF_XYZ) / 2); break;
    }
    DWORD ntex = (fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT;
    for (DWORD i = 0; i < count; i++) {
        BYTE *o = d->scratch + i * st;
#define TAKE(p, size) do { memcpy(o, (const BYTE *)(p).lpvData + i * (p).dwStride, size); o += size; } while (0)
        TAKE(in->position, pos);
        if (fvf & D3DFVF_NORMAL) TAKE(in->normal, 12);
        if (fvf & D3DFVF_RESERVED1) { memset(o, 0, 4); o += 4; }
        if (fvf & D3DFVF_DIFFUSE) TAKE(in->diffuse, 4);
        if (fvf & D3DFVF_SPECULAR) TAKE(in->specular, 4);
        for (DWORD t = 0; t < ntex && t < 8; t++) {
            static const DWORD size[4] = { 8, 12, 16, 4 };
            TAKE(in->textureCoords[t], size[fvf >> (16 + t * 2) & 3]);
        }
#undef TAKE
    }
    *stride = st;
    return d->scratch;
}

static HRESULT WINAPI dev_DrawPrimitiveStrided(IDirect3DDevice7 *This, D3DPRIMITIVETYPE prim, DWORD fvf,
                                               LPD3DDRAWPRIMITIVESTRIDEDDATA data, DWORD n, DWORD flags)
{
    Device *d = DEV(This);
    DWORD stride;
    LOCKED_ENTER();
    const void *v = interleave(d, fvf, data, n, &stride);
    draw(d, prim, fvf, v, stride, n, NULL, 0, flags);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_DrawIndexedPrimitiveStrided(IDirect3DDevice7 *This, D3DPRIMITIVETYPE prim, DWORD fvf,
                                                      LPD3DDRAWPRIMITIVESTRIDEDDATA data, DWORD vcount, LPWORD idx,
                                                      DWORD icount, DWORD flags)
{
    Device *d = DEV(This);
    DWORD stride;
    LOCKED_ENTER();
    const void *v = interleave(d, fvf, data, vcount, &stride);
    draw(d, prim, fvf, v, stride, vcount, idx, icount, flags);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_DrawPrimitiveVB(IDirect3DDevice7 *This, D3DPRIMITIVETYPE prim, LPDIRECT3DVERTEXBUFFER7 b,
                                          DWORD start, DWORD n, DWORD flags)
{
    VertexBuffer *vb = (VertexBuffer *)b;
    if (!vb || start + n > vb->desc.dwNumVertices) return DDERR_INVALIDPARAMS;
    draw(DEV(This), prim, vb->desc.dwFVF, vb->mem + start * vb->stride, vb->stride, n, NULL, 0, flags);
    return D3D_OK;
}

static HRESULT WINAPI dev_DrawIndexedPrimitiveVB(IDirect3DDevice7 *This, D3DPRIMITIVETYPE prim, LPDIRECT3DVERTEXBUFFER7 b,
                                                 DWORD start, DWORD n, LPWORD idx, DWORD icount, DWORD flags)
{
    VertexBuffer *vb = (VertexBuffer *)b;
    if (!vb || start + n > vb->desc.dwNumVertices) return DDERR_INVALIDPARAMS;
    draw(DEV(This), prim, vb->desc.dwFVF, vb->mem + start * vb->stride, vb->stride, n, idx, icount, flags);
    return D3D_OK;
}

static HRESULT WINAPI dev_ComputeSphereVisibility(IDirect3DDevice7 *This, LPD3DVECTOR c, LPD3DVALUE r, DWORD n,
                                                  DWORD flags, LPDWORD out)
{
    for (DWORD i = 0; i < n; i++) out[i] = 0;   /* inside every plane: the game draws, the GPU clips */
    return D3D_OK;
}

static HRESULT WINAPI dev_GetTexture(IDirect3DDevice7 *This, DWORD stage, LPDIRECTDRAWSURFACE7 *out)
{
    Surface *t = stage < MAX_STAGES ? DEV(This)->tex[stage] : NULL;
    if (t) IDirectDrawSurface7_AddRef(&t->iface);
    *out = t ? &t->iface : NULL;
    return D3D_OK;
}

static HRESULT WINAPI dev_SetTexture(IDirect3DDevice7 *This, DWORD stage, LPDIRECTDRAWSURFACE7 s)
{
    Surface *t = s ? SURF(s) : NULL;
    if (t && t->kind != S_TEXTURE) {
        log_once("dd7: SetTexture with a surface of kind %d: not supported", t->kind);
        t = NULL;
    }
    LOCKED_ENTER();
    set_tex(DEV(This), stage, t ? t->top : NULL);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetTextureStageState(IDirect3DDevice7 *This, DWORD stage, D3DTEXTURESTAGESTATETYPE type,
                                               LPDWORD v)
{
    if (stage >= MAX_STAGES || (DWORD)type >= 32) return DDERR_INVALIDPARAMS;
    *v = DEV(This)->tss[stage][type];
    return D3D_OK;
}

static HRESULT WINAPI dev_SetTextureStageState(IDirect3DDevice7 *This, DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD v)
{
    LOCKED_ENTER();
    set_tss(DEV(This), stage, type, v);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_ValidateDevice(IDirect3DDevice7 *This, LPDWORD passes) { *passes = 1; return D3D_OK; }

/* Load: copies a texture (with its mip levels) or a part of the first level. */
static HRESULT WINAPI dev_Load(IDirect3DDevice7 *This, LPDIRECTDRAWSURFACE7 dst, LPPOINT pt, LPDIRECTDRAWSURFACE7 src,
                               LPRECT sr, DWORD flags)
{
    if (!dst || !src) return DDERR_INVALIDPARAMS;
    LOCKED_ENTER();
    Surface *d = SURF(dst), *s = SURF(src);
    for (int level = 0; d && s; level++, d = d->next, s = s->next) {
        RECT from, to;
        if (sr) SetRect(&from, sr->left >> level, sr->top >> level, max(sr->right >> level, (sr->left >> level) + 1),
                        max(sr->bottom >> level, (sr->top >> level) + 1));
        else SetRect(&from, 0, 0, s->desc.dwWidth, s->desc.dwHeight);
        POINT p = pt ? (POINT){ pt->x >> level, pt->y >> level } : (POINT){ from.left, from.top };
        if (!sr && !pt) p.x = p.y = 0;
        SetRect(&to, p.x, p.y, p.x + from.right - from.left, p.y + from.bottom - from.top);
        surface_copy(d, &to, s, &from);
    }
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_LightEnable(IDirect3DDevice7 *This, DWORD i, BOOL on)
{
    LOCKED_ENTER();
    set_light_en(DEV(This), i, on);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetLightEnable(IDirect3DDevice7 *This, DWORD i, BOOL *on)
{
    if (i >= MAX_LIGHTS) return DDERR_INVALIDPARAMS;
    *on = DEV(This)->light_en[i];
    return D3D_OK;
}

static HRESULT WINAPI dev_SetClipPlane(IDirect3DDevice7 *This, DWORD i, D3DVALUE *p)
{
    if (i >= 6 || !p) return DDERR_INVALIDPARAMS;
    LOCKED_ENTER();
    set_clip(DEV(This), i, p);
    LOCKED_LEAVE();
    return D3D_OK;
}

static HRESULT WINAPI dev_GetClipPlane(IDirect3DDevice7 *This, DWORD i, D3DVALUE *p)
{
    if (i >= 6 || !p) return DDERR_INVALIDPARAMS;
    memcpy(p, DEV(This)->clip[i], 16);
    return D3D_OK;
}

static HRESULT WINAPI dev_GetInfo(IDirect3DDevice7 *This, DWORD id, LPVOID info, DWORD size) { return S_FALSE; }

static const IDirect3DDevice7Vtbl dev_vtbl = {
    dev_QueryInterface, dev_AddRef, dev_Release, dev_GetCaps, dev_EnumTextureFormats, dev_BeginScene, dev_EndScene,
    dev_GetDirect3D, dev_SetRenderTarget, dev_GetRenderTarget, dev_Clear, dev_SetTransform, dev_GetTransform,
    dev_SetViewport, dev_MultiplyTransform, dev_GetViewport, dev_SetMaterial, dev_GetMaterial, dev_SetLight,
    dev_GetLight, dev_SetRenderState, dev_GetRenderState, dev_BeginStateBlock, dev_EndStateBlock, dev_PreLoad,
    dev_DrawPrimitive, dev_DrawIndexedPrimitive, dev_SetClipStatus, dev_GetClipStatus, dev_DrawPrimitiveStrided,
    dev_DrawIndexedPrimitiveStrided, dev_DrawPrimitiveVB, dev_DrawIndexedPrimitiveVB, dev_ComputeSphereVisibility,
    dev_GetTexture, dev_SetTexture, dev_GetTextureStageState, dev_SetTextureStageState, dev_ValidateDevice,
    dev_ApplyStateBlock, dev_CaptureStateBlock, dev_DeleteStateBlock, dev_CreateStateBlock, dev_Load,
    dev_LightEnable, dev_GetLightEnable, dev_SetClipPlane, dev_GetClipPlane, dev_GetInfo,
};

/* ---- IDirect3DVertexBuffer7 ---- */

static HRESULT WINAPI vb_QueryInterface(IDirect3DVertexBuffer7 *This, REFIID riid, LPVOID *obj)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IDirect3DVertexBuffer7)) {
        *obj = This;
        IDirect3DVertexBuffer7_AddRef(This);
        return S_OK;
    }
    *obj = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI vb_AddRef(IDirect3DVertexBuffer7 *This) { return InterlockedIncrement(&((VertexBuffer *)This)->ref); }

static ULONG WINAPI vb_Release(IDirect3DVertexBuffer7 *This)
{
    VertexBuffer *vb = (VertexBuffer *)This;
    LONG r = InterlockedDecrement(&vb->ref);
    if (!r) {
        free(vb->mem);
        free(vb);
    }
    return r;
}

static HRESULT WINAPI vb_Lock(IDirect3DVertexBuffer7 *This, DWORD flags, LPVOID *ptr, LPDWORD size)
{
    VertexBuffer *vb = (VertexBuffer *)This;
    *ptr = vb->mem;
    if (size) *size = vb->stride * vb->desc.dwNumVertices;
    return D3D_OK;
}

static HRESULT WINAPI vb_Unlock(IDirect3DVertexBuffer7 *This) { return D3D_OK; }

static HRESULT WINAPI vb_ProcessVertices(IDirect3DVertexBuffer7 *This, DWORD op, DWORD dst_index, DWORD count,
                                         LPDIRECT3DVERTEXBUFFER7 src, DWORD src_index, LPDIRECT3DDEVICE7 dev, DWORD flags)
{
    log_once("dd7: ProcessVertices: not supported");
    return DDERR_UNSUPPORTED;
}

static HRESULT WINAPI vb_GetVertexBufferDesc(IDirect3DVertexBuffer7 *This, LPD3DVERTEXBUFFERDESC d)
{
    *d = ((VertexBuffer *)This)->desc;
    return D3D_OK;
}

static HRESULT WINAPI vb_Optimize(IDirect3DVertexBuffer7 *This, LPDIRECT3DDEVICE7 dev, DWORD flags)
{
    ((VertexBuffer *)This)->desc.dwCaps |= D3DVBCAPS_OPTIMIZED;
    return D3D_OK;
}

static HRESULT WINAPI vb_ProcessVerticesStrided(IDirect3DVertexBuffer7 *This, DWORD op, DWORD dst_index, DWORD count,
                                                LPD3DDRAWPRIMITIVESTRIDEDDATA data, DWORD fvf, LPDIRECT3DDEVICE7 dev,
                                                DWORD flags)
{
    log_once("dd7: ProcessVerticesStrided: not supported");
    return DDERR_UNSUPPORTED;
}

static const IDirect3DVertexBuffer7Vtbl vb_vtbl = {
    vb_QueryInterface, vb_AddRef, vb_Release, vb_Lock, vb_Unlock, vb_ProcessVertices, vb_GetVertexBufferDesc,
    vb_Optimize, vb_ProcessVerticesStrided,
};
