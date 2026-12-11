/* DirectInput: what the game reads, and (tests) input that only the game sees.

   The game creates DirectInput 5 through this DLL (DirectInputCreateA in main.c). The interface and device vtables are
   hooked to log which devices, data formats and reads the game uses (log level 2).

   FCR_INPUT=<file> (tests): the keyboard and mouse the game reads are driven by commands appended to that file, not by
   the real ones, so the game can be played in the background while the user works in other windows. A thread reads
   new lines as they come; one command per line:
     key NAME [ms]       press and release a key (ESC ENTER SPACE UP DOWN LEFT RIGHT F1..F12 A..Z 0..9 TAB ...)
     down NAME / up NAME hold or release a key
     move DX DY          move the mouse by DX, DY (DirectInput units, in steps of at most 4)
     home                move the mouse far up and left (the game's cursor stops at the corner)
     at X Y              home, then move to X, Y (screen pixels as the game counts its cursor; see `scale`)
     scale S             DirectInput units per screen pixel for `at` (default 1)
     click [right] [ms]  press and release a mouse button
     wheel N             mouse wheel
     wait MS             pause the commands
     shot NAME           save the next frame shown as <FCR_FRAMES_DIR>\NAME.bmp
     drawlog             log every draw of the next frame (the port's renderer)
   The window gets the matching WM_KEYDOWN/WM_KEYUP/WM_CHAR too (the game's window procedure handles keys). */
#define CINTERFACE
#define DIRECTINPUT_VERSION 0x0500
#include <windows.h>
#include <dinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "port.h"
#include "log.h"

HWND game_window(void);
void gpu_request_shot(const char *name);

enum { DEV_OTHER, DEV_KEYBOARD, DEV_MOUSE };

typedef struct { void *dev; int kind; DWORD data_size; } Dev;
static Dev g_devs[16];
static int g_dev_count;
static CRITICAL_SECTION g_lock;
static BOOL g_inject;

/* injected state */
#define QUEUE 512
typedef struct { DWORD ofs, data, time, seq; } Event;
typedef struct { Event ev[QUEUE]; int head, tail; } Queue;
static Queue g_queue[3];
static BYTE g_keys[256];
static LONG g_mx, g_my, g_mz;     /* deltas not yet read by GetDeviceState */
static BYTE g_buttons[4];
static DWORD g_seq;

static Dev *find_dev(void *dev)
{
    for (int i = 0; i < g_dev_count; i++)
        if (g_devs[i].dev == dev) return &g_devs[i];
    return NULL;
}

static void add_dev(void *dev, int kind)
{
    EnterCriticalSection(&g_lock);
    if (!find_dev(dev) && g_dev_count < ARRAYSIZE(g_devs)) g_devs[g_dev_count++] = (Dev){ dev, kind, 0 };
    LeaveCriticalSection(&g_lock);
}

static int dev_kind(void *dev)
{
    Dev *d = find_dev(dev);
    return d ? d->kind : DEV_OTHER;
}

static const char *kind_name(int k) { return k == DEV_KEYBOARD ? "keyboard" : k == DEV_MOUSE ? "mouse" : "other"; }

static void push(int kind, DWORD ofs, DWORD data)
{
    Queue *q = &g_queue[kind];
    int next = (q->tail + 1) % QUEUE;
    if (next == q->head) return;   /* full: the game does not read this device */
    q->ev[q->tail] = (Event){ ofs, data, GetTickCount(), ++g_seq };
    q->tail = next;
}

/* ---- device hooks ---- */

typedef HRESULT (WINAPI *QueryInterfaceFn)(void *, REFIID, void **);
typedef HRESULT (WINAPI *AcquireFn)(void *);
typedef HRESULT (WINAPI *GetDeviceStateFn)(void *, DWORD, void *);
typedef HRESULT (WINAPI *GetDeviceDataFn)(void *, DWORD, DIDEVICEOBJECTDATA *, DWORD *, DWORD);
typedef HRESULT (WINAPI *SetDataFormatFn)(void *, const DIDATAFORMAT *);
typedef HRESULT (WINAPI *SetCooperativeLevelFn)(void *, HWND, DWORD);
typedef HRESULT (WINAPI *CreateDeviceFn)(void *, REFGUID, void **, void *);

static QueryInterfaceFn real_dev_qi;
static AcquireFn real_acquire, real_unacquire;
static GetDeviceStateFn real_get_state;
static GetDeviceDataFn real_get_data;
static SetDataFormatFn real_set_format;
static SetCooperativeLevelFn real_set_coop;
static CreateDeviceFn real_create_device;

static void hook_device_vtable(void *dev);

static HRESULT WINAPI my_dev_qi(void *self, REFIID iid, void **out)
{
    HRESULT hr = real_dev_qi(self, iid, out);
    log_debug("dinput: %s QueryInterface %s = %08lx -> %p", kind_name(dev_kind(self)), fmt_guid(iid), hr,
              SUCCEEDED(hr) ? *out : NULL);
    if (SUCCEEDED(hr) && *out != self) {
        add_dev(*out, dev_kind(self));
        hook_device_vtable(*out);
    }
    return hr;
}

static HRESULT WINAPI my_acquire(void *self)
{
    HRESULT hr = real_acquire(self);
    log_once("dinput: %s Acquire = %08lx", kind_name(dev_kind(self)), hr);
    return g_inject ? DI_OK : hr;
}

static HRESULT WINAPI my_unacquire(void *self)
{
    HRESULT hr = real_unacquire(self);
    log_once("dinput: %s Unacquire = %08lx", kind_name(dev_kind(self)), hr);
    return g_inject ? DI_OK : hr;
}

static HRESULT WINAPI my_set_format(void *self, const DIDATAFORMAT *f)
{
    HRESULT hr = real_set_format(self, f);
    Dev *d = find_dev(self);
    if (d && f) d->data_size = f->dwDataSize;
    log_line("dinput: %s SetDataFormat size %lu, %lu objects, flags %lx = %08lx", kind_name(dev_kind(self)),
             f ? f->dwDataSize : 0, f ? f->dwNumObjs : 0, f ? f->dwFlags : 0, hr);
    return hr;
}

static HRESULT WINAPI my_set_coop(void *self, HWND hwnd, DWORD flags)
{
    HRESULT hr = real_set_coop(self, hwnd, flags);
    log_line("dinput: %s SetCooperativeLevel hwnd %p flags %lx = %08lx", kind_name(dev_kind(self)), hwnd, flags, hr);
    return g_inject ? DI_OK : hr;
}

/* FCR_INPUTLOG=1: every 5 s, what the game got from the real mouse: reads, failed reads, motion, button presses. */
static void mouse_stats(HRESULT hr, const DIMOUSESTATE *m)
{
    static int on = -1;
    static DWORD from, reads, failed, presses, last_hr;
    static LONG dx, dy, adx, ady;
    static BYTE held[4];
    if (on < 0) on = GetEnvironmentVariableA("FCR_INPUTLOG", NULL, 0) != 0;
    if (!on) return;
    reads++;
    if (FAILED(hr)) { failed++; last_hr = hr; }
    else {
        dx += m->lX; dy += m->lY; adx += labs(m->lX); ady += labs(m->lY);
        for (int i = 0; i < 4; i++) {
            if ((m->rgbButtons[i] & 0x80) && !held[i]) presses++;
            held[i] = m->rgbButtons[i] & 0x80;
        }
    }
    DWORD now = GetTickCount();
    if (!from) from = now;
    if (now - from < 5000) return;
    log_line("dinput: mouse in %lu ms: %lu reads, %lu failed (last %08lx), moved %ld,%ld (total %ld,%ld), %lu presses",
             now - from, reads, failed, last_hr, dx, dy, adx, ady, presses);
    from = now; reads = failed = presses = last_hr = 0; dx = dy = adx = ady = 0;
}

static HRESULT WINAPI my_get_state(void *self, DWORD size, void *data)
{
    int kind = dev_kind(self);
    if (!g_inject || kind == DEV_OTHER) {
        HRESULT hr = real_get_state(self, size, data);
        log_once("dinput: %s GetDeviceState size %lu = %08lx", kind_name(kind), size, hr);
        if (kind == DEV_MOUSE && size >= sizeof(DIMOUSESTATE)) mouse_stats(hr, data);
        return hr;
    }
    log_once("dinput: %s GetDeviceState size %lu (injected)", kind_name(kind), size);
    memset(data, 0, size);
    EnterCriticalSection(&g_lock);
    if (kind == DEV_KEYBOARD) memcpy(data, g_keys, min(size, sizeof g_keys));
    else if (size >= sizeof(DIMOUSESTATE)) {
        DIMOUSESTATE *m = data;
        m->lX = g_mx; m->lY = g_my; m->lZ = g_mz;
        memcpy(m->rgbButtons, g_buttons, 4);
        g_mx = g_my = g_mz = 0;
    }
    LeaveCriticalSection(&g_lock);
    return DI_OK;
}

static HRESULT WINAPI my_get_data(void *self, DWORD size, DIDEVICEOBJECTDATA *out, DWORD *count, DWORD flags)
{
    int kind = dev_kind(self);
    if (!g_inject || kind == DEV_OTHER) {
        DWORD want = count ? *count : 0;
        HRESULT hr = real_get_data(self, size, out, count, flags);
        log_once("dinput: %s GetDeviceData record %lu, asked %lu, flags %lx = %08lx", kind_name(kind), size, want, flags, hr);
        return hr;
    }
    log_once("dinput: %s GetDeviceData record %lu flags %lx (injected)", kind_name(kind), size, flags);
    EnterCriticalSection(&g_lock);
    Queue *q = &g_queue[kind];
    DWORD n = 0, max = *count;
    int at = q->head;
    while (at != q->tail && n < max) {
        if (out) {
            DIDEVICEOBJECTDATA *o = (DIDEVICEOBJECTDATA *)((BYTE *)out + n * size);
            memset(o, 0, size);
            o->dwOfs = q->ev[at].ofs;
            o->dwData = q->ev[at].data;
            o->dwTimeStamp = q->ev[at].time;
            o->dwSequence = q->ev[at].seq;
        }
        at = (at + 1) % QUEUE;
        n++;
    }
    if (!(flags & DIGDD_PEEK)) q->head = at;
    LeaveCriticalSection(&g_lock);
    *count = n;
    return DI_OK;
}

static void hook_slot(void **vt, int slot, void *fn, void **orig)
{
    if (vt[slot] == fn) return;
    DWORD old;
    VirtualProtect(&vt[slot], sizeof(void *), PAGE_READWRITE, &old);
    if (!*orig) *orig = vt[slot];
    if (*orig == vt[slot]) vt[slot] = fn;   /* a second vtable with other functions is left alone (logged) */
    else log_line("dinput: another device vtable %p, not hooked", vt);
    VirtualProtect(&vt[slot], sizeof(void *), old, &old);
}

static void hook_device_vtable(void *dev)
{
    void **vt = *(void ***)dev;
    hook_slot(vt, 0, my_dev_qi, (void **)&real_dev_qi);
    hook_slot(vt, 7, my_acquire, (void **)&real_acquire);
    hook_slot(vt, 8, my_unacquire, (void **)&real_unacquire);
    hook_slot(vt, 9, my_get_state, (void **)&real_get_state);
    hook_slot(vt, 10, my_get_data, (void **)&real_get_data);
    hook_slot(vt, 11, my_set_format, (void **)&real_set_format);
    hook_slot(vt, 13, my_set_coop, (void **)&real_set_coop);
}

static HRESULT WINAPI my_create_device(void *self, REFGUID guid, void **out, void *outer)
{
    HRESULT hr = real_create_device(self, guid, out, outer);
    int kind = IsEqualGUID(guid, &GUID_SysKeyboard) ? DEV_KEYBOARD : IsEqualGUID(guid, &GUID_SysMouse) ? DEV_MOUSE : DEV_OTHER;
    log_line("dinput: CreateDevice %s (%s) = %08lx -> %p", fmt_guid(guid), kind_name(kind), hr, SUCCEEDED(hr) ? *out : NULL);
    if (SUCCEEDED(hr)) {
        add_dev(*out, kind);
        hook_device_vtable(*out);
    }
    return hr;
}

void input_wrap(void *dinput)
{
    void **vt = *(void ***)dinput;
    hook_slot(vt, 3, my_create_device, (void **)&real_create_device);
}

/* ---- FCR_INPUT commands ---- */

static const struct { const char *name; BYTE scan; BYTE vk; } KEYS[] = {
    { "ESC", 0x01, VK_ESCAPE }, { "ENTER", 0x1c, VK_RETURN }, { "SPACE", 0x39, VK_SPACE }, { "TAB", 0x0f, VK_TAB },
    { "BACK", 0x0e, VK_BACK }, { "SHIFT", 0x2a, VK_SHIFT }, { "CTRL", 0x1d, VK_CONTROL }, { "ALT", 0x38, VK_MENU },
    { "UP", 0xc8, VK_UP }, { "DOWN", 0xd0, VK_DOWN }, { "LEFT", 0xcb, VK_LEFT }, { "RIGHT", 0xcd, VK_RIGHT },
    { "HOME", 0xc7, VK_HOME }, { "END", 0xcf, VK_END }, { "PGUP", 0xc9, VK_PRIOR }, { "PGDN", 0xd1, VK_NEXT },
    { "INSERT", 0xd2, VK_INSERT }, { "DELETE", 0xd3, VK_DELETE }, { "PAUSE", 0xc5, VK_PAUSE },
    { "F1", 0x3b, VK_F1 }, { "F2", 0x3c, VK_F2 }, { "F3", 0x3d, VK_F3 }, { "F4", 0x3e, VK_F4 }, { "F5", 0x3f, VK_F5 },
    { "F6", 0x40, VK_F6 }, { "F7", 0x41, VK_F7 }, { "F8", 0x42, VK_F8 }, { "F9", 0x43, VK_F9 }, { "F10", 0x44, VK_F10 },
    { "F11", 0x57, VK_F11 }, { "F12", 0x58, VK_F12 }, { "MINUS", 0x0c, VK_OEM_MINUS }, { "PLUS", 0x0d, VK_OEM_PLUS },
};

static BOOL key_codes(const char *name, BYTE *scan, BYTE *vk)
{
    for (int i = 0; i < ARRAYSIZE(KEYS); i++)
        if (!lstrcmpiA(name, KEYS[i].name)) { *scan = KEYS[i].scan; *vk = KEYS[i].vk; return TRUE; }
    if (name[0] && !name[1]) {
        char c = (char)toupper((unsigned char)name[0]);
        static const char *rows[] = { "1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" };
        static const BYTE first[] = { 0x02, 0x10, 0x1e, 0x2c };
        for (int r = 0; r < 4; r++) {
            const char *p = strchr(rows[r], c);
            if (p) { *scan = (BYTE)(first[r] + (p - rows[r])); *vk = (BYTE)c; return TRUE; }
        }
    }
    return FALSE;
}

static void key_event(BYTE scan, BYTE vk, BOOL down)
{
    EnterCriticalSection(&g_lock);
    g_keys[scan] = down ? 0x80 : 0;
    push(DEV_KEYBOARD, scan, down ? 0x80 : 0);
    LeaveCriticalSection(&g_lock);
    HWND hwnd = game_window();
    if (!hwnd) return;
    LPARAM lp = 1 | (LPARAM)(scan & 0x7f) << 16 | (scan & 0x80 ? 1 << 24 : 0);
    BOOL sys = vk == VK_MENU || vk == VK_F10;
    if (down) {
        PostMessageA(hwnd, sys ? WM_SYSKEYDOWN : WM_KEYDOWN, vk, lp);
        BYTE state[256] = { 0 };
        WORD ch = 0;
        if (ToAscii(vk, scan & 0x7f, state, &ch, 0) == 1) PostMessageA(hwnd, WM_CHAR, ch & 0xff, lp);
    } else PostMessageA(hwnd, sys ? WM_SYSKEYUP : WM_KEYUP, vk, lp | 0xc0000000);
}

/* Small steps: the game accelerates fast mouse motion, so large steps land the cursor off target. */
static void mouse_move(LONG dx, LONG dy, LONG step)
{
    while (dx || dy) {
        LONG sx = max(-step, min(step, dx)), sy = max(-step, min(step, dy));
        EnterCriticalSection(&g_lock);
        g_mx += sx; g_my += sy;
        if (sx) push(DEV_MOUSE, DIMOFS_X, (DWORD)sx);
        if (sy) push(DEV_MOUSE, DIMOFS_Y, (DWORD)sy);
        LeaveCriticalSection(&g_lock);
        dx -= sx; dy -= sy;
        Sleep(5);
    }
}

static void mouse_button(int b, BOOL down)
{
    EnterCriticalSection(&g_lock);
    g_buttons[b] = down ? 0x80 : 0;
    push(DEV_MOUSE, DIMOFS_BUTTON0 + b, down ? 0x80 : 0);
    LeaveCriticalSection(&g_lock);
}

static void run_command(char *line)
{
    static double scale = 1;
    char cmd[16] = "", a[64] = "", b[64] = "";
    if (sscanf(line, "%15s %63s %63s", cmd, a, b) < 1) return;
    log_line("input: %s", line);
    BYTE scan, vk;
    if (!lstrcmpiA(cmd, "key") || !lstrcmpiA(cmd, "down") || !lstrcmpiA(cmd, "up")) {
        if (!key_codes(a, &scan, &vk)) { log_line("input: unknown key %s", a); return; }
        if (lstrcmpiA(cmd, "up")) key_event(scan, vk, TRUE);
        if (!lstrcmpiA(cmd, "key")) { Sleep(b[0] ? atoi(b) : 100); }
        if (lstrcmpiA(cmd, "down")) key_event(scan, vk, FALSE);
    } else if (!lstrcmpiA(cmd, "move")) mouse_move(atol(a), atol(b), 4);
    else if (!lstrcmpiA(cmd, "home")) mouse_move(-8000, -8000, 40);
    else if (!lstrcmpiA(cmd, "at")) {
        mouse_move(-8000, -8000, 40);
        mouse_move((LONG)(atol(a) * scale), (LONG)(atol(b) * scale), 4);
    } else if (!lstrcmpiA(cmd, "scale")) scale = atof(a);
    else if (!lstrcmpiA(cmd, "click")) {
        int btn = !lstrcmpiA(a, "right") ? 1 : 0;
        const char *ms = btn || !lstrcmpiA(a, "left") ? b : a;
        mouse_button(btn, TRUE);
        Sleep(ms[0] ? atoi(ms) : 100);
        mouse_button(btn, FALSE);
    } else if (!lstrcmpiA(cmd, "wheel")) {
        EnterCriticalSection(&g_lock);
        g_mz += atol(a);
        push(DEV_MOUSE, DIMOFS_Z, (DWORD)atol(a));
        LeaveCriticalSection(&g_lock);
    } else if (!lstrcmpiA(cmd, "wait")) Sleep(atoi(a));
    else if (!lstrcmpiA(cmd, "shot")) gpu_request_shot(a);
    else if (!lstrcmpiA(cmd, "drawlog")) { extern volatile LONG g_drawlog_req; g_drawlog_req = 1; }
    else log_line("input: unknown command");
}

static DWORD WINAPI command_thread(void *path)
{
    long pos = 0;
    char line[256];
    for (;;) {
        FILE *f = fopen(path, "rb");
        if (f) {
            fseek(f, pos, SEEK_SET);
            while (fgets(line, sizeof line, f)) {
                size_t n = strlen(line);
                if (!n || line[n - 1] != '\n') break;   /* a line still being written */
                pos = ftell(f);
                line[--n] = 0;
                if (n && line[n - 1] == '\r') line[--n] = 0;
                fclose(f);
                f = NULL;
                run_command(line);
                break;
            }
            if (f) fclose(f);
            else continue;   /* look for the next line at once */
        }
        Sleep(50);
    }
}

BOOL input_injected(void) { return g_inject; }

void input_init(void)
{
    InitializeCriticalSection(&g_lock);
    static char path[MAX_PATH];
    if (!GetEnvironmentVariableA("FCR_INPUT", path, MAX_PATH)) return;
    g_inject = TRUE;
    log_line("input: commands from %s (the real keyboard and mouse are not read)", path);
    CloseHandle(CreateThread(NULL, 0, command_thread, path, 0, NULL));
}
