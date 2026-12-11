/* Force Commander: what the port changes in Focom.exe, in memory only.

   Build: Focom.exe 1.1 (PE time stamp 38d928bc, the same for every language) from the official update.

   Screen (RE3D screen set-up at 0x667e80, settings from [reg:...\Settings\Screen]):
   - Force = 1: full screen, mode from a table on the stack, Size = 0..4 -> 640x480, 800x600, 1024x768,
     1280x1024, 1600x1200. Entry 4 is written with two immediates (0x667f16, 0x667f1e): they become the chosen size.
   - Force = 0: a window, 800x600 written at 0x667f6a (mov [esp+34h], edi / mov [esp+38h], 258h). That code jumps
     to a stub that writes the chosen size.
   - Another 800x600 (0x667fbc, mov [esp+3Ch], edi / mov [esp+40h], 258h) is the size of the picture the screen
     draws (the back buffer, stretched to the window): in a window or borderless it becomes the chosen size too.
   - The window's place is kept in Settings\Screen\WindowPlacement ("44 0 1 -1 -1 -1 -1 left top right bottom")
     and restored at start: it is rewritten for the chosen size at every start.
   The window: [display] mode = window (framed, centred), borderless (covers the monitor) or fullscreen.
   A window wider than 4:3 shows a 4:3 picture as tall as the window in its middle (my_GetClientRect), unless
   [display] widescreen = 1: then the battlefield fills the width, the HUD and menus stay 4:3 in the middle
   (patch_aspect). */
#include "port.h"
#include "log.h"
#include <objbase.h>
#include <stdlib.h>
#include <string.h>
#include <intrin.h>
#include <mmsystem.h>
#include "ddlog.h"
#include "gpu9.h"

typedef struct {
    DWORD stamp;
    DWORD fs_width_imm, fs_height_imm;  /* immediates of Size entry 4 */
    DWORD win_size_at, win_size_back;   /* mov [esp+34h], edi ... the instruction after the 600 */
    DWORD buf_size_at, buf_size_back;   /* mov [esp+3Ch], edi ... */
    DWORD aspect_const;                 /* float 4/3, read only by the camera (fmul at 0x756f47) */
    DWORD inv_aspect_const;             /* float 0.75: pixel aspect (0x73b626, 0x749be6) and camera (0x756f3f) */
    DWORD proj_call[2], proj_fn[2];     /* calls of the perspective / flat projection builders (flag, size, ...) */
    DWORD movie_jle[2], movie_src[2];   /* movie scaler: line buffer choice (jle +4), line copy source (lea esi,[esp+54h]) */
    DWORD check_cd_call, check_cd_fn;   /* the script call "Check CD": call of the disc check */
    DWORD music_lock, music_unlock, music_count;   /* iMUSE: service lock / unlock and their counter */
} Build;

static const Build BUILDS[] = {
    { 0x38d928bc, 0x667f1a, 0x667f22, 0x667f6a, 0x667f76, 0x667fbc, 0x667fc8, 0x7db7e8, 0x7d9154, { 0x74ed7d, 0x74edef }, { 0x7714d0, 0x771640 },
      { 0x68d2b0, 0x68d44c }, { 0x68d342, 0x68d4de }, 0x578385, 0x402410, 0x6ae4e0, 0x6ae4f0, 0x858df0 },
};

static int g_mode;                       /* 0 window, 1 borderless, 2 fullscreen */
static int g_width, g_height;            /* window client size (window mode) or full screen size */
static int g_rw, g_rh;                  /* size the game draws at, stretched to the window */
static BOOL g_pillar;                    /* the game draws a 4:3 picture shown in the middle of a wider window */

/* The system Direct3D 7 HAL device of today's drivers refuses render targets wider or taller than 2048 pixels
   (CreateDevice fails with DDERR_INVALIDOBJECT at 2560x1080): bigger sizes are drawn at the largest size of the
   same shape and stretched. The port's renderer (dd7_*.c on Direct3D 9, [display] renderer=d3d9, the default) has no
   such limit and is used instead of the system DirectDraw. */
#define MAX_RENDER 2048
static BOOL g_own_renderer;
static HWND g_hwnd;

HWND game_window(void) { return g_hwnd; }

static HWND (WINAPI *real_CreateWindowExA)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
static BOOL (WINAPI *real_SetWindowPos)(HWND, HWND, int, int, int, int, UINT);
static LONG (WINAPI *real_SetWindowLongA)(HWND, int, LONG);
static HRESULT (WINAPI *real_CoCreateInstance)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *);

static BOOL write_code(DWORD at, const void *bytes, DWORD n)
{
    DWORD old;
    if (!VirtualProtect((void *)at, n, PAGE_EXECUTE_READWRITE, &old)) return FALSE;
    memcpy((void *)at, bytes, n);
    VirtualProtect((void *)at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void *)at, n);
    return TRUE;
}

static BOOL check_code(DWORD at, const char *hex)
{
    BYTE want[32];
    int n = 0;
    for (const char *p = hex; p[0] && p[1] && n < (int)sizeof want; p += 2) {
        int hi = p[0] <= '9' ? p[0] - '0' : (p[0] | 0x20) - 'a' + 10;
        int lo = p[1] <= '9' ? p[1] - '0' : (p[1] | 0x20) - 'a' + 10;
        want[n++] = (BYTE)(hi << 4 | lo);
    }
    if (!memcmp((void *)at, want, n)) return TRUE;
    log_line("code at %08lx is not the expected one: patch skipped", at);
    return FALSE;
}

/* Replaces "mov [esp+off], edi / mov [esp+off+4], 258h" (12 bytes at `at`) with a jmp to a stub that stores
   width/height there and jumps back. */
static void patch_size_pair(DWORD at, DWORD back, BYTE off)
{
    char want[32];
    wsprintfA(want, "897c24%02xc74424%02x58020000", off, off + 4);
    if (!check_code(at, want)) return;
    BYTE *stub = VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    BYTE *p = stub;
    *p++ = 0xc7; *p++ = 0x44; *p++ = 0x24; *p++ = off; *(DWORD *)p = g_rw; p += 4;
    *p++ = 0xc7; *p++ = 0x44; *p++ = 0x24; *p++ = off + 4; *(DWORD *)p = g_rh; p += 4;
    *p++ = 0xe9; *(DWORD *)p = back - (DWORD)(p + 4); p += 4;
    BYTE jmp[12] = { 0xe9 };
    *(DWORD *)(jmp + 1) = (DWORD)stub - (at + 5);
    memset(jmp + 5, 0x90, 7);
    write_code(at, jmp, sizeof jmp);
}

static void patch_window_size(const Build *b)
{
    patch_size_pair(b->win_size_at, b->win_size_back, 0x34);
    if (g_mode != 2) patch_size_pair(b->buf_size_at, b->buf_size_back, 0x3c);
}

static void widen_projection(DWORD call, DWORD fn, const float *widen);
extern volatile LONG g_menu_frame;   /* gpu9.c: a menu projection was set since the last frame shown */

/* The engine takes every screen for a 4:3 one: the pixel aspect is width * 0.75 / height (0x73b626, 0x749be6),
   so on a wide screen the pixels count as wide ones and the picture is stretched, and the camera (0x756f35) makes
   its view 4/3 (or 0.75) as wide as tall. Both constants become the shape of the picture: square pixels, and a
   wide screen shows more at the sides. Only those places read them. With the port's renderer a wide screen gets a
   4:3 picture (g_pillar) unless [display] widescreen = 1, so they keep their values there. */
/* Movies are scaled to the screen by 0x68ccb0 (1.1). A line that is repeated (scaled up vertically) is first written to
   a buffer on the stack of about 2040 pixels, then copied to the screen lines: wider screens overrun it and the game
   crashes when the first movie starts. The line now goes straight to the first screen line, which the copy then
   repeats (mov esi,[esp+28h]: the start of that line, kept until the next source line). */
static void patch_movie_scaler(const Build *b)
{
    for (int i = 0; i < 2; i++) {
        if (!check_code(b->movie_jle[i], "7e048d7c2454") || !check_code(b->movie_src[i], "8d742454")) return;
    }
    for (int i = 0; i < 2; i++) {
        write_code(b->movie_jle[i], "\xeb", 1);
        write_code(b->movie_src[i], "\x8b\x74\x24\x28", 4);
    }
    log_line("movie scaler: no line buffer");
}

/* "Check CD" (script call, 1.1 0x578380) returns the disc in the drive: -1 none, 0 another, 1 or 2; the script
   compares it with the disc it needs and asks for that one until it is there. Both discs are in the game folder,
   so the answer is the disc that satisfies the script: disc 2 first (the first check comes from Single Player, which
   wants disc 2); when the script asks again within a few seconds (it did not get what it wanted and is waiting for
   the other disc), the other one, and it stays. Every change of disc reopens the music from the start, as a real
   disc swap did: answering disc 1 first made the menu music jump back at the Single Player click. */
static int __fastcall check_cd(void *app)
{
    static int disc = 2;
    static DWORD last;
    DWORD now = GetTickCount();
    if (last && now - last < 5000) disc = 3 - disc;
    log_line("Check CD: %lu ms after the last, answer disc %d", last ? now - last : 0, disc);
    last = now;
    return disc;
}

static void patch_check_cd(const Build *b)
{
    char want[16];
    DWORD rel = b->check_cd_fn - (b->check_cd_call + 5);
    wsprintfA(want, "e8%02x%02x%02x%02x", rel & 0xff, rel >> 8 & 0xff, rel >> 16 & 0xff, rel >> 24);
    if (!check_code(b->check_cd_call, want)) return;
    rel = (DWORD)check_cd - (b->check_cd_call + 5);
    write_code(b->check_cd_call + 1, &rel, 4);
    log_line("Check CD: answered by the port");
}

/* The iMUSE music service (timer thread, every 20 ms) is skipped while a counter is not 0. The main thread raises
   and lowers it around its music calls, the service itself too (0x6b1540), with plain inc and read/dec/write: on
   more than one core an update gets lost, the counter stays at 1, the service never runs again and DirectSound
   repeats the last part of its buffer for ever (the music stuck in a loop when a skirmish starts). Both now change it
   atomically. */
static volatile LONG *music_count;

static void music_lock(void) { InterlockedIncrement(music_count); }

static void music_unlock(void)
{
    for (LONG n = *music_count; n && InterlockedCompareExchange(music_count, n - 1, n) != n; n = *music_count) ;
}

static void patch_music_lock(const Build *b)
{
    char lock[16], unlock[16];   /* inc dword [count] / ret; mov eax, [count] */
    wsprintfA(lock, "ff05%02x%02x%02x%02xc3", b->music_count & 0xff, b->music_count >> 8 & 0xff,
              b->music_count >> 16 & 0xff, b->music_count >> 24);
    wsprintfA(unlock, "a1%.8s", lock + 4);
    if (!check_code(b->music_lock, lock) || !check_code(b->music_unlock, unlock)) return;
    music_count = (volatile LONG *)b->music_count;
    BYTE jmp[5] = { 0xe9 };
    *(DWORD *)(jmp + 1) = (DWORD)music_lock - (b->music_lock + 5);
    write_code(b->music_lock, jmp, 5);
    *(DWORD *)(jmp + 1) = (DWORD)music_unlock - (b->music_unlock + 5);
    write_code(b->music_unlock, jmp, 5);
    log_line("music: atomic service lock");
}

/* The cursor's range (mouse object +0x28..+0x34: 800 x 600 units, drawn on the 4:3 middle of the screen) gets wider on
   x by the extra width while the battlefield is shown, so the cursor reaches the screen's sides; menus keep 0..800.
   The game scrolls the view when the cursor is within 8 units of the 4:3 part's left or right edge (its scripts; the
   cursor turns into an arrow), which on a wide screen are the HUD's sides: the cursor skips those bands. At the screen's
   sides the scroll keys do it instead (A, D sideways; W, S at the top and bottom where the 4:3 part does not reach),
   held for as long as the cursor stays against the edge. */
static LONG g_cursor_extra;
extern volatile LONG g_game_view;   /* gpu9.c */

static void scroll_key(int i, BOOL down)
{
    static const BYTE vk[4] = { 'A', 'D', 'W', 'S' }, scan[4] = { 0x1e, 0x20, 0x11, 0x1f };
    static BOOL held[4];
    if (held[i] == down) return;
    held[i] = down;
    LPARAM lp = 1 | (LPARAM)scan[i] << 16;
    PostMessageA(g_hwnd, down ? WM_KEYDOWN : WM_KEYUP, vk[i], down ? lp : lp | 0xc0000000);
}

static void __stdcall cursor_update(LONG *x, LONG y, LONG dx)
{
    BOOL game = g_game_view != 0;
    LONG v = *x;
    if (game) {
        if (v >= 0 && v < 8) v = dx > 0 ? 8 : -1;
        else if (v > 792 && v <= 800) v = dx < 0 ? 792 : 801;
        *x = v;
    }
    BOOL side = game && (v < 0 || v > 800);
    scroll_key(0, game && v <= -g_cursor_extra);
    scroll_key(1, game && v >= 800 + g_cursor_extra);
    scroll_key(2, side && y <= 0);
    scroll_key(3, side && y >= 600);
}

static __declspec(naked) void cursor_range_stub(void)
{
    __asm {
        pushad
        push dword ptr [esp + 32 + 24h]   ; x motion
        push ebp                          ; y
        lea ecx, [esp + 8 + 28]           ; x: the eax pushad saved
        push ecx
        call cursor_update
        popad
        mov [esi + 38h], eax
        push eax
        xor eax, eax
        cmp g_game_view, 0
        je set
        mov eax, g_cursor_extra
    set:
        neg eax
        mov [esi + 28h], eax
        neg eax
        add eax, 800
        mov [esi + 30h], eax
        pop eax
        mov ecx, [esi + 28h]
        shr dl, 7
        mov [esi + 55h], dl
        push 67a31ch
        ret
    }
}

static void patch_cursor_range(float widen)
{
    const DWORD at = 0x67a313;
    if (!check_code(at, "8b4e28c0ea07885655")) return;
    g_cursor_extra = (LONG)(400 * (widen - 1));
    BYTE jmp[9] = { 0xe9 };
    *(DWORD *)(jmp + 1) = (DWORD)cursor_range_stub - (at + 5);
    memset(jmp + 5, 0x90, 4);
    write_code(at, jmp, 9);
    log_line("cursor range on the battlefield x %ld..%ld", -g_cursor_extra, 800 + g_cursor_extra);
}

/* The camera's culling frustum (1.1 0x7433b5, built from the camera's size like the projection): with the flag set its
   half width is the size and its half height size * pixel aspect * height / width. The projection gets a size made
   bigger by the extra width (widen_projection), so the frustum does too, or the game would leave out what the sides of
   the screen show (e.g. the edges of the terrain copies beyond the map). The camera's own size is not changed: the game
   copies it in again from its view settings, and its level of detail goes by it (0x7437a3). */
static float g_widen = 1;

static __declspec(naked) void cull_frustum_stub(void)
{
    __asm {
        cmp byte ptr [ebx + edi + 57h], 0
        je done
        fld dword ptr [esp + 1ch]
        fmul g_widen
        fstp dword ptr [esp + 1ch]
        fld dword ptr [esp + 40h]
        fmul g_widen
        fstp dword ptr [esp + 40h]
    done:
        mov ecx, [esp + 18h]
        lea eax, [ebx + ecx + 4]
        push 7433fbh
        ret
    }
}

static void patch_cull_frustum(void)
{
    const DWORD at = 0x7433f3;
    if (!check_code(at, "8b4c24188d440b04")) return;
    BYTE jmp[8] = { 0xe9 };
    *(DWORD *)(jmp + 1) = (DWORD)cull_frustum_stub - (at + 5);
    memset(jmp + 5, 0x90, 3);
    write_code(at, jmp, sizeof jmp);
}

static void patch_aspect(const Build *b)
{
    if (!check_code(b->aspect_const, "abaaaa3f") || !check_code(b->inv_aspect_const, "0000403f")) return;
    float aspect = (float)g_rw / g_rh, inv = (float)g_rh / g_rw;
    write_code(b->aspect_const, &aspect, 4);
    write_code(b->inv_aspect_const, &inv, 4);
    log_line("screen shape %.3f", aspect);

    /* The projection builders (0x7714d0 perspective: flag, size, near, far, x, y, width, height; 0x771640 flat: flag,
       size, near, far) keep the size across when the flag is set (the menus): the matrix gets x = 1/size and
       y = [this+0x3c] * width / height / size, [this+0x3c] being the pixel aspect the patch above makes 1 on every
       screen. So on a wide screen the menus come out as tall as on 4:3 but wider by the extra width (21:9: 1.79),
       showing more at the sides. Their calls go to a stub that, with the flag set, makes the size bigger by the extra
       width: x shrinks to the 4:3 picture's width and y keeps its 4:3 value, so the menu is the 4:3 picture, the same
       size, in the middle of the screen.
       What the wider view shows at the sides of a menu (pieces the menus keep out of the 4:3 picture, e.g. a blue
       panel on the left of the main menu) is hidden: the stub marks the frame (g_menu_frame) and the renderer blacks
       the sides out of it, unless the frame shows the battlefield (gpu9.c g_game_view). On the battlefield the 3D
       view gets wider (the camera's culling frustum with it, patch_cull_frustum) and so does the cursor's range
       (patch_cursor_range); the HUD stays in the middle. */
    if (aspect * 0.75f <= 1.0f) return;
    g_widen = aspect * 0.75f;
    widen_projection(b->proj_call[0], b->proj_fn[0], &g_widen);
    widen_projection(b->proj_call[1], b->proj_fn[1], &g_widen);
    patch_cull_frustum();
    patch_cursor_range(g_widen);
}

static void widen_projection(DWORD call, DWORD fn, const float *widen)
{
    char want[16];
    DWORD rel = fn - (call + 5);
    wsprintfA(want, "e8%02x%02x%02x%02x", rel & 0xff, rel >> 8 & 0xff, rel >> 16 & 0xff, rel >> 24);
    if (!check_code(call, want)) return;
    BYTE *stub = VirtualAlloc(NULL, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE), *p = stub;
    static const BYTE head[] = { 0x80, 0x7c, 0x24, 0x04, 0x00,   /* cmp byte ptr [esp+4], 0 (flag) */
                                 0x75, 0x05 };                   /* jne flagged */
    memcpy(p, head, sizeof head); p += sizeof head;
    *p++ = 0xe9; *(DWORD *)p = fn - (DWORD)(p + 4); p += 4;      /* jmp fn */
    *p++ = 0xc7; *p++ = 0x05; *(DWORD *)p = (DWORD)&g_menu_frame; p += 4; *(DWORD *)p = 1; p += 4;   /* mov [g_menu_frame], 1 */
    *p++ = 0xd9; *p++ = 0x44; *p++ = 0x24; *p++ = 0x08;          /* fld dword ptr [esp+8] (size) */
    *p++ = 0xd8; *p++ = 0x0d; *(DWORD *)p = (DWORD)widen; p += 4; /* fmul dword ptr [widen] */
    *p++ = 0xd9; *p++ = 0x5c; *p++ = 0x24; *p++ = 0x08;          /* fstp dword ptr [esp+8] */
    *p++ = 0xe9; *(DWORD *)p = fn - (DWORD)(p + 4); p += 4;      /* jmp fn */
    rel = (DWORD)stub - (call + 5);
    write_code(call + 1, &rel, 4);
}

static void patch_fullscreen_size(const Build *b)
{
    if (!check_code(b->fs_width_imm, "40060000") || !check_code(b->fs_height_imm, "b0040000")) return;
    write_code(b->fs_width_imm, &g_rw, 4);
    write_code(b->fs_height_imm, &g_rh, 4);
}

/* ---- window ---- */

static void monitor_rect(HWND hwnd, RECT *r)
{
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
    *r = mi.rcMonitor;
}

/* The game window's procedure, subclassed for tests:
   - FCR_MSGLOG=1: its messages (except the frequent ones) go to the log;
   - FCR_FAKE_ACTIVE=1 (also with FCR_INPUT): it is told it is active and never hears that it lost the focus, so it
     keeps running behind other windows; with FCR_INPUT the real mouse messages are dropped too. */
static WNDPROC g_game_wndproc;
static BOOL g_msglog, g_fake_active;
BOOL input_injected(void);

static LRESULT CALLBACK test_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_fake_active) {
        if ((msg == WM_ACTIVATEAPP && !wp) || (msg == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE) || msg == WM_KILLFOCUS ||
            msg == WM_NCACTIVATE && !wp)
            return msg == WM_NCACTIVATE;
        if (input_injected() && msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) return 0;
    }
    WINDOWPOS before = { 0 };
    if (msg == WM_WINDOWPOSCHANGING && g_msglog) before = *(WINDOWPOS *)lp;
    LRESULT r = CallWindowProcA(g_game_wndproc, hwnd, msg, wp, lp);
    if (msg == WM_WINDOWPOSCHANGING && g_msglog)
        log_line("WM_WINDOWPOSCHANGING %d,%d %dx%d flags %x -> %d,%d %dx%d (wndproc %p)", before.x, before.y, before.cx,
                 before.cy, before.flags, ((WINDOWPOS *)lp)->x, ((WINDOWPOS *)lp)->y, ((WINDOWPOS *)lp)->cx,
                 ((WINDOWPOS *)lp)->cy, (void *)g_game_wndproc);
    if (g_msglog && msg != WM_MOUSEMOVE && msg != WM_NCHITTEST && msg != WM_SETCURSOR && msg != WM_TIMER &&
        msg != WM_NCMOUSEMOVE && msg != 0x02a2 && msg != 0x02a3)
        log_line("wndproc msg %04x wp %lx lp %lx -> %lx", msg, (DWORD)wp, (DWORD)lp, (DWORD)r);
    return r;
}

/* FCR_BACKGROUND=1 (tests): the game window never takes the focus from the user's windows. */
static BOOL g_background;

static HWND WINAPI my_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    log_line("CreateWindowExA class %s title \"%s\" style %08lx ex %08lx at %d,%d %dx%d",
             HIWORD(cls) ? cls : "#atom", title ? title : "", style, ex, x, y, w, h);
    if (!parent && !g_hwnd && g_mode == 1) {   /* borderless: a popup window covering the monitor */
        RECT r;
        monitor_rect(NULL, &r);
        style = (style & ~WS_OVERLAPPEDWINDOW) | WS_POPUP;
        x = r.left;
        y = r.top;
        w = r.right - r.left;
        h = r.bottom - r.top;
    }
    if (!parent && !g_hwnd && g_background) ex = (ex & ~WS_EX_TOPMOST) | WS_EX_NOACTIVATE;
    HWND hwnd = real_CreateWindowExA(ex, cls, title, style, x, y, w, h, parent, menu, inst, param);
    if (!parent && !g_hwnd) {
        g_hwnd = hwnd;
        g_msglog = GetEnvironmentVariableA("FCR_MSGLOG", NULL, 0) != 0;
        g_fake_active = GetEnvironmentVariableA("FCR_FAKE_ACTIVE", NULL, 0) || input_injected();
        if (g_msglog || g_fake_active) g_game_wndproc = (WNDPROC)SetWindowLongA(hwnd, GWL_WNDPROC, (LONG)test_wndproc);
        if (g_fake_active) {
            PostMessageA(hwnd, WM_ACTIVATEAPP, TRUE, 0);
            PostMessageA(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
            PostMessageA(hwnd, WM_SETFOCUS, 0, 0);
        }
    }
    return hwnd;
}

static BOOL (WINAPI *real_ShowWindow)(HWND, int);

static BOOL WINAPI my_ShowWindow(HWND hwnd, int cmd)
{
    if (hwnd == g_hwnd && g_background && cmd != SW_HIDE && cmd != SW_MINIMIZE && cmd != SW_SHOWMINIMIZED)
        cmd = SW_SHOWNOACTIVATE;
    BOOL r = real_ShowWindow(hwnd, cmd);
    if (hwnd == g_hwnd && g_background)   /* behind the user's windows */
        real_SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    return r;
}

static BOOL WINAPI my_SetForegroundWindow(HWND hwnd)
{
    return TRUE;
}

static HWND WINAPI my_SetFocus(HWND hwnd)
{
    return g_hwnd;
}

static LONG WINAPI my_SetWindowLongA(HWND hwnd, int index, LONG value)
{
    if (hwnd == g_hwnd && (index == GWL_STYLE || index == GWL_EXSTYLE)) {
        log_debug("SetWindowLongA %s %08lx", index == GWL_STYLE ? "style" : "exstyle", value);
        if (g_mode == 1 && index == GWL_STYLE) value = (value & ~(WS_OVERLAPPEDWINDOW)) | WS_POPUP;
    }
    return real_SetWindowLongA(hwnd, index, value);
}

static BOOL WINAPI my_SetWindowPos(HWND hwnd, HWND after, int x, int y, int w, int h, UINT flags)
{
    if (hwnd == g_hwnd && g_background) {
        flags |= SWP_NOACTIVATE;
        if (after == HWND_TOPMOST || after == HWND_TOP) flags |= SWP_NOZORDER;
    }
    if (hwnd == g_hwnd) {
        log_debug("SetWindowPos %d,%d %dx%d flags %x", x, y, w, h, flags);
        if (g_mode == 1) {
            RECT r;
            monitor_rect(hwnd, &r);
            real_SetWindowLongA(hwnd, GWL_STYLE, (GetWindowLongA(hwnd, GWL_STYLE) & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
            return real_SetWindowPos(hwnd, after, r.left, r.top, r.right - r.left, r.bottom - r.top,
                                     (flags & ~(SWP_NOMOVE | SWP_NOSIZE)) | SWP_FRAMECHANGED);
        }
    }
    return real_SetWindowPos(hwnd, after, x, y, w, h, flags);
}

static BOOL (WINAPI *real_SetWindowPlacement)(HWND, const WINDOWPLACEMENT *);

/* The game restores the window placement it saved (Settings\Screen\WindowPlacement): borderless keeps the monitor. */
static BOOL WINAPI my_SetWindowPlacement(HWND hwnd, const WINDOWPLACEMENT *wp)
{
    if (wp) log_debug("SetWindowPlacement show %u %s", wp->showCmd, fmt_rect(&wp->rcNormalPosition));
    if (hwnd == g_hwnd && wp && g_mode == 1) {
        WINDOWPLACEMENT p = *wp;
        monitor_rect(hwnd, &p.rcNormalPosition);
        if (p.showCmd != SW_HIDE && p.showCmd != SW_MINIMIZE && p.showCmd != SW_SHOWMINIMIZED) p.showCmd = SW_SHOWNORMAL;
        log_debug("SetWindowPlacement show %u: borderless on %s", wp->showCmd, fmt_rect(&p.rcNormalPosition));
        if (g_background && p.showCmd == SW_SHOWNORMAL) p.showCmd = SW_SHOWNOACTIVATE;
        return real_SetWindowPlacement(hwnd, &p);
    }
    if (hwnd == g_hwnd && wp && g_background) {
        WINDOWPLACEMENT p = *wp;
        if (p.showCmd != SW_HIDE && p.showCmd != SW_MINIMIZE && p.showCmd != SW_SHOWMINIMIZED) p.showCmd = SW_SHOWNOACTIVATE;
        return real_SetWindowPlacement(hwnd, &p);
    }
    return real_SetWindowPlacement(hwnd, wp);
}

/* In a window the game keeps the client area the shape of the screen: its window procedure (1.1 0x666a10) handles
   WM_WINDOWPOSCHANGING with GetSystemMetrics(SM_CXSCREEN / SM_CYSCREEN). Those two calls get the chosen size, so a
   window of another shape than the monitor keeps its size. The mouse code (1.1 0x749b80) takes the pixel shape from
   the same calls (screen width * 0.75 / screen height): with the monitor's size, a window of another shape left the
   cursor a band of the height (a 4:3 window on a 21:9 monitor: the middle 56%). */
static int (WINAPI *real_GetSystemMetrics)(int);

static int WINAPI my_GetSystemMetrics(int index)
{
    DWORD from = (DWORD)_ReturnAddress();
    if (index == SM_CXSCREEN || index == SM_CYSCREEN) {
        if (from > 0x749b80 && from < 0x749c25) return index == SM_CXSCREEN ? g_rw : g_rh;
        if (g_mode == 0 && from > 0x666a10 && from < 0x666b8a) return index == SM_CXSCREEN ? g_width : g_height;
    }
    return real_GetSystemMetrics(index);
}

/* The game's window object reads its size with GetClientRect (1.1 0x749bb1, 0x749cb1): that is the size of the
   game's screen, its 2D layer and its 3D view. On a screen wider than 4:3 the game draws a 4:3 picture (g_rw x g_rh,
   as tall as the window) that the renderer shows in the middle with black sides, and those two calls get that size.
   The engine was made for 4:3 only: with the wide size its 2D layer and cursor stayed in the 4:3 middle while the 3D
   view covered the whole width, so the terrain broke up at the horizon (sky through holes, black shards) and picking
   did not match the cursor. Other callers (the window procedure, the cursor centring) get the real size. */
static BOOL (WINAPI *real_GetClientRect)(HWND, LPRECT);

static BOOL WINAPI my_GetClientRect(HWND hwnd, LPRECT r)
{
    DWORD from = (DWORD)_ReturnAddress();
    if (hwnd == g_hwnd && r && (from == 0x749bb7 || from == 0x749cb7)) {
        SetRect(r, 0, 0, g_rw, g_rh);
        return TRUE;
    }
    return real_GetClientRect(hwnd, r);
}

static int (WINAPI *real_MessageBoxA)(HWND, LPCSTR, LPCSTR, UINT);

static int WINAPI my_MessageBoxA(HWND hwnd, LPCSTR text, LPCSTR title, UINT type)
{
    log_line("MessageBoxA \"%s\": %s", title ? title : "", text ? text : "");
    return real_MessageBoxA(hwnd, text, title, type);
}

/* The game's own debug output goes to the log. */
static void WINAPI my_OutputDebugStringA(LPCSTR text)
{
    if (!text) return;
    char buf[512];
    lstrcpynA(buf, text, sizeof buf);
    for (int n = lstrlenA(buf); n && (buf[n - 1] == 10 || buf[n - 1] == 13); ) buf[--n] = 0;
    log_line("game: %s", buf);
}

static MMRESULT (WINAPI *real_timeSetEvent)(UINT, UINT, LPTIMECALLBACK, DWORD_PTR, UINT);

/* FCR_MUSICLOG=1 (1.1): the iMUSE timer (0x6b5560, every 20 ms) fills the music's DirectSound buffer; when it stops
   filling, the buffer repeats its last blocks. Every 2 s the log gets the timer calls, the longest one and the iMUSE
   state: stopped [0x88caec], paused [0x90f088], service lock count [0x858df0], service busy [0x871080], the timer's
   critical section owner. */
static LPTIMECALLBACK music_cb;
static volatile LONG music_calls;
static volatile DWORD music_longest, music_since;

static volatile DWORD music_skip_from, music_skip_longest;   /* service held off by the lock: since, longest (ms) */

static void CALLBACK music_timer(UINT id, UINT msg, DWORD_PTR user, DWORD_PTR a, DWORD_PTR b)
{
    DWORD t = timeGetTime();
    if (*(LONG *)0x858df0) { if (!music_skip_from) music_skip_from = t; }
    else if (music_skip_from) {
        if (t - music_skip_from > music_skip_longest) music_skip_longest = t - music_skip_from;
        music_skip_from = 0;
    }
    music_since = t;
    music_cb(id, msg, user, a, b);
    music_since = 0;
    if (timeGetTime() - t > music_longest) music_longest = timeGetTime() - t;
    InterlockedIncrement(&music_calls);
}

static DWORD WINAPI music_watch(void *unused)
{
    for (;;) {
        Sleep(2000);
        const CRITICAL_SECTION *cs = (const CRITICAL_SECTION *)0x88cac0;
        DWORD since = music_since;
        log_line("music: %ld timer calls, longest %lu ms, in one for %lu ms, held off up to %lu ms; stopped %lu paused %lu "
                 "lock %ld busy %lu, section owner %lu", InterlockedExchange(&music_calls, 0), music_longest,
                 since ? timeGetTime() - since : 0, music_skip_longest, *(DWORD *)0x88caec, *(DWORD *)0x90f088, *(LONG *)0x858df0,
                 *(DWORD *)0x871080, (DWORD)(DWORD_PTR)cs->OwningThread);
        music_longest = music_skip_longest = 0;
    }
    return 0;
}

static MMRESULT WINAPI my_timeSetEvent(UINT delay, UINT res, LPTIMECALLBACK cb, DWORD_PTR user, UINT flags)
{
    if ((DWORD_PTR)cb == 0x6b5560 && GetEnvironmentVariableA("FCR_MUSICLOG", NULL, 0)) {
        if (!music_cb) CloseHandle(CreateThread(NULL, 0, music_watch, NULL, 0, NULL));
        music_cb = cb;
        cb = music_timer;
    }
    MMRESULT r = real_timeSetEvent(delay, res, cb, user, flags);
    log_line("timeSetEvent(%u ms, res %u, cb %p, flags %x) = %u", delay, res, (void *)cb, flags, r);
    return r;
}

static FARPROC (WINAPI *real_GetProcAddress)(HMODULE, LPCSTR);

/* DirectDrawCreateEx is the port's renderer, or the system one through ddraw7.c (video memory fix, frame dump); FCR_DDLOG=1
   also logs what the game does with the system DirectDraw / Direct3D 7. */
static FARPROC WINAPI my_GetProcAddress(HMODULE mod, LPCSTR name)
{
    FARPROC p = real_GetProcAddress(mod, name);
    if (p && mod == GetModuleHandleA("ddraw.dll") && HIWORD(name)) {
        log_line("GetProcAddress(ddraw, %s)", name);
        if (GetEnvironmentVariableA("FCR_DDLOG", NULL, 0)) p = (FARPROC)ddlog_wrap_proc(name, (void *)p);
        if (!strcmp(name, "DirectDrawCreateEx"))
            p = g_own_renderer ? (FARPROC)dd7_DirectDrawCreateEx : (FARPROC)dd7_wrap_create_ex((void *)p);
        else if (!strcmp(name, "DirectDrawEnumerateExA") && !g_own_renderer)
            p = (FARPROC)dd7_wrap_enumerate_ex((void *)p);
    }
    return p;
}

static HRESULT WINAPI my_CoCreateInstance(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID *out)
{
    HRESULT hr = real_CoCreateInstance(clsid, outer, ctx, iid, out);
    log_line("CoCreateInstance %s iid %s = %08lx", fmt_guid(clsid), fmt_guid(iid), hr);
    return hr;
}

void game_init(HMODULE exe)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((BYTE *)exe + ((IMAGE_DOS_HEADER *)exe)->e_lfanew);
    const Build *b = NULL;
    for (int i = 0; i < ARRAYSIZE(BUILDS); i++)
        if (BUILDS[i].stamp == nt->FileHeader.TimeDateStamp) b = &BUILDS[i];

    /* FCR_MODE, FCR_WIDTH, FCR_HEIGHT, FCR_RENDERER (tests) replace the [display] settings */
    char mode[16], v[16];
    GetPrivateProfileStringA("display", "mode", "borderless", mode, sizeof mode, g_ini);
    if (GetEnvironmentVariableA("FCR_MODE", v, sizeof v)) lstrcpyA(mode, v);
    g_mode = !lstrcmpiA(mode, "window") ? 0 : !lstrcmpiA(mode, "fullscreen") ? 2 : 1;
    RECT r;
    monitor_rect(NULL, &r);
    g_width = ini_int("display", "width", 0);
    g_height = ini_int("display", "height", 0);
    if (GetEnvironmentVariableA("FCR_WIDTH", v, sizeof v)) g_width = atoi(v);
    if (GetEnvironmentVariableA("FCR_HEIGHT", v, sizeof v)) g_height = atoi(v);
    g_background = GetEnvironmentVariableA("FCR_BACKGROUND", NULL, 0) != 0;
    if (g_width <= 0 || g_height <= 0) {
        g_width = r.right - r.left;
        g_height = r.bottom - r.top;
        if (g_mode == 0) { g_width = g_width * 3 / 4; g_height = g_height * 3 / 4; }
    }
    char renderer[16];
    GetPrivateProfileStringA("display", "renderer", "d3d9", renderer, sizeof renderer, g_ini);
    if (GetEnvironmentVariableA("FCR_RENDERER", v, sizeof v)) lstrcpyA(renderer, v);
    g_own_renderer = lstrcmpiA(renderer, "system") != 0;
    if (g_own_renderer && g_mode == 2) {   /* the port's renderer keeps the desktop's display mode */
        g_mode = 1;
        lstrcpyA(mode, "borderless");
    }
    g_rw = g_width;
    g_rh = g_height;
    if (!g_own_renderer && (g_rw > MAX_RENDER || g_rh > MAX_RENDER)) {
        if (g_rw >= g_rh) { g_rh = MulDiv(g_rh, MAX_RENDER, g_rw); g_rw = MAX_RENDER; }
        else { g_rw = MulDiv(g_rw, MAX_RENDER, g_rh); g_rh = MAX_RENDER; }
        if (g_mode == 2) {   /* a display mode of that size does not exist */
            g_mode = 1;
            lstrcpyA(mode, "borderless");
        }
    }
    /* Wider than 4:3: the game gets a 4:3 screen as tall as the window, shown in its middle (see my_GetClientRect) */
    BOOL wide = ini_int("display", "widescreen", 0) || GetEnvironmentVariableA("FCR_WIDESCREEN", NULL, 0);
    if (g_own_renderer && g_rw * 3 > g_rh * 4 && !wide) {
        g_rw = g_rh * 4 / 3 & ~1;
        g_pillar = TRUE;
        gpu_set_picture(g_rw, g_rh);
    }
    log_line("display: %s %dx%d, drawn at %dx%d, renderer %s", mode, g_width, g_height, g_rw, g_rh,
             g_own_renderer ? "Direct3D 9" : "system DirectDraw");

    hook_iat(exe, "USER32.dll", "CreateWindowExA", my_CreateWindowExA, (void **)&real_CreateWindowExA);
    hook_iat(exe, "USER32.dll", "SetWindowLongA", my_SetWindowLongA, (void **)&real_SetWindowLongA);
    hook_iat(exe, "USER32.dll", "SetWindowPos", my_SetWindowPos, (void **)&real_SetWindowPos);
    if (g_background) {
        hook_iat(exe, "USER32.dll", "ShowWindow", my_ShowWindow, (void **)&real_ShowWindow);
        hook_iat(exe, "USER32.dll", "SetForegroundWindow", my_SetForegroundWindow, NULL);
        hook_iat(exe, "USER32.dll", "SetFocus", my_SetFocus, NULL);
    }
    hook_iat(exe, "USER32.dll", "SetWindowPlacement", my_SetWindowPlacement, (void **)&real_SetWindowPlacement);
    hook_iat(exe, "KERNEL32.dll", "OutputDebugStringA", my_OutputDebugStringA, NULL);
    hook_iat(exe, "WINMM.dll", "timeSetEvent", my_timeSetEvent, (void **)&real_timeSetEvent);
    if (b) hook_iat(exe, "USER32.dll", "GetSystemMetrics", my_GetSystemMetrics, (void **)&real_GetSystemMetrics);
    if (b && g_pillar) hook_iat(exe, "USER32.dll", "GetClientRect", my_GetClientRect, (void **)&real_GetClientRect);
    hook_iat(exe, "USER32.dll", "MessageBoxA", my_MessageBoxA, (void **)&real_MessageBoxA);
    hook_iat(exe, "ole32.dll", "CoCreateInstance", my_CoCreateInstance, (void **)&real_CoCreateInstance);
    hook_iat(exe, "KERNEL32.dll", "GetProcAddress", my_GetProcAddress, (void **)&real_GetProcAddress);

    if (!b) {
        log_line("unknown Focom.exe build: no patches (the port supports the 1.1 executable)");
        return;
    }
    patch_check_cd(b);
    patch_music_lock(b);
    if (GetEnvironmentVariableA("FCR_NOPATCH", NULL, 0)) {   /* tests: the game's own screen code */
        log_line("FCR_NOPATCH: screen patches skipped");
        return;
    }
    patch_fullscreen_size(b);
    patch_window_size(b);
    patch_aspect(b);
    if (g_own_renderer) patch_movie_scaler(b);   /* it writes past the surface end: only the port's surfaces have room */
}

/* The screen settings the patches rely on, written before the game reads them. */
void game_settings(void)
{
    const char *sec = "reg:Force Commander\\v1.0\\Settings\\Screen";
    WritePrivateProfileStringA(sec, "Force", g_mode == 2 ? "dword:1" : "dword:0", g_ini);
    WritePrivateProfileStringA(sec, "Size", "dword:4", g_ini);
    WritePrivateProfileStringA(sec, "UseSoftwareCursor", "dword:1", g_ini);
    /* the window: borderless covers the monitor; a window is centred on the work area, client area of the chosen size */
    RECT work, r = { 0, 0, g_width, g_height };
    int x, y, w, h;
    if (g_mode == 1) {
        monitor_rect(NULL, &work);
        x = work.left; y = work.top; w = work.right - work.left; h = work.bottom - work.top;
    } else {
        SystemParametersInfoA(SPI_GETWORKAREA, 0, &work, 0);
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        w = r.right - r.left;
        h = r.bottom - r.top;
        x = max(work.left + (work.right - work.left - w) / 2, work.left);
        y = max(work.top + (work.bottom - work.top - h) / 2, work.top);
    }
    char place[96];
    wsprintfA(place, "sz:44 0 1 -1 -1 -1 -1 %d %d %d %d", x, y, x + w, y + h);
    WritePrivateProfileStringA(sec, "WindowPlacement", place, g_ini);
    /* 32-bit colour and textures unless the player chose otherwise */
    const char *defaults[] = { "Allow32bpp", "Allow32zbuf", "Use32BitTextures" };
    for (int i = 0; i < ARRAYSIZE(defaults); i++) {
        char v[32];
        if (!GetPrivateProfileStringA(sec, defaults[i], "", v, sizeof v, g_ini))
            WritePrivateProfileStringA(sec, defaults[i], "dword:1", g_ini);
    }
}
