/* The game's registry key, kept in ForceCommander.ini instead of the Windows registry.

   Focom.exe keeps its settings under HKLM\Software\LucasArts Entertainment Company LLC\Force Commander\v1.0
   (Settings\Screen: Device, Size, Allow32bpp, ...; Settings\Game: LODLevel, FogLevel, ...). On Windows 10/11 a
   write there needs administrator rights or lands in the VirtualStore. The registry functions Focom.exe imports
   are replaced: keys below "Software\LucasArts Entertainment Company LLC" become sections of the ini,
   [reg:Force Commander\v1.0\Settings\Screen], with one line per value: dword:<decimal>, sz:<text> or hex:<bytes>.
   Every other key goes to the real registry. */
#include "port.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>

#define COMPANY "Software\\LucasArts Entertainment Company LLC"
#define MAX_KEYS 64

typedef struct { char path[256]; BOOL used; } Key;    /* path below HKLM/HKCU, e.g. "Software\\LucasArts..." */
static Key g_keys[MAX_KEYS];
static CRITICAL_SECTION g_lock;

static LSTATUS (WINAPI *real_RegOpenKeyExA)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
static LSTATUS (WINAPI *real_RegCreateKeyExA)(HKEY, LPCSTR, DWORD, LPSTR, DWORD, REGSAM, LPSECURITY_ATTRIBUTES, PHKEY, LPDWORD);
static LSTATUS (WINAPI *real_RegQueryValueExA)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
static LSTATUS (WINAPI *real_RegSetValueExA)(HKEY, LPCSTR, DWORD, DWORD, const BYTE *, DWORD);
static LSTATUS (WINAPI *real_RegCloseKey)(HKEY);

static Key *fake(HKEY h)
{
    ULONG_PTR i = (ULONG_PTR)h - (ULONG_PTR)g_keys;
    if ((ULONG_PTR)h < (ULONG_PTR)g_keys || i >= sizeof g_keys || i % sizeof(Key)) return NULL;
    return g_keys[i / sizeof(Key)].used ? &g_keys[i / sizeof(Key)] : NULL;
}

/* "Software", "Software\LucasArts..." and everything below it are ours. */
static BOOL ours(const char *path)
{
    int n = lstrlenA(path), c = lstrlenA(COMPANY);
    if (n <= c) return CompareStringA(LOCALE_INVARIANT, NORM_IGNORECASE, path, n, COMPANY, n) == CSTR_EQUAL &&
                       (n == c || COMPANY[n] == '\\');
    return CompareStringA(LOCALE_INVARIANT, NORM_IGNORECASE, path, c, COMPANY, c) == CSTR_EQUAL && path[c] == '\\';
}

/* Full path of parent\sub when the parent is a root key or one of ours; FALSE for other real keys. */
static BOOL full_path(HKEY parent, const char *sub, char *out)
{
    Key *k = fake(parent);
    if (k) lstrcpyA(out, k->path);
    else if (parent == HKEY_LOCAL_MACHINE || parent == HKEY_CURRENT_USER) out[0] = 0;
    else return FALSE;
    if (sub && *sub) {
        if (out[0]) lstrcatA(out, "\\");
        lstrcatA(out, sub);
    }
    while (out[0] && out[lstrlenA(out) - 1] == '\\') out[lstrlenA(out) - 1] = 0;
    return TRUE;
}

static void section(const Key *k, char *out)
{
    const char *rest = k->path + lstrlenA(COMPANY);
    wsprintfA(out, "reg:%s", *rest == '\\' ? rest + 1 : rest);
}

static HKEY open_fake(const char *path)
{
    EnterCriticalSection(&g_lock);
    HKEY h = NULL;
    for (int i = 0; i < MAX_KEYS && !h; i++) {
        if (g_keys[i].used) continue;
        g_keys[i].used = TRUE;
        lstrcpynA(g_keys[i].path, path, sizeof g_keys[i].path);
        h = (HKEY)&g_keys[i];
    }
    LeaveCriticalSection(&g_lock);
    if (!h) log_line("registry: too many open keys");
    return h;
}

static LSTATUS WINAPI my_RegOpenKeyExA(HKEY parent, LPCSTR sub, DWORD opt, REGSAM sam, PHKEY out)
{
    char path[512];
    if (!full_path(parent, sub, path) || !ours(path)) {
        if (fake(parent)) return ERROR_FILE_NOT_FOUND;
        return real_RegOpenKeyExA(parent, sub, opt, sam, out);
    }
    *out = open_fake(path);
    log_debug("RegOpenKeyEx %s", path);
    return *out ? ERROR_SUCCESS : ERROR_TOO_MANY_OPEN_FILES;
}

static LSTATUS WINAPI my_RegCreateKeyExA(HKEY parent, LPCSTR sub, DWORD res, LPSTR cls, DWORD opt, REGSAM sam,
                                         LPSECURITY_ATTRIBUTES sa, PHKEY out, LPDWORD disp)
{
    char path[512];
    if (!full_path(parent, sub, path) || !ours(path)) {
        if (fake(parent)) return ERROR_ACCESS_DENIED;
        return real_RegCreateKeyExA(parent, sub, res, cls, opt, sam, sa, out, disp);
    }
    *out = open_fake(path);
    if (disp) *disp = REG_OPENED_EXISTING_KEY;
    log_debug("RegCreateKeyEx %s", path);
    return *out ? ERROR_SUCCESS : ERROR_TOO_MANY_OPEN_FILES;
}

static LSTATUS WINAPI my_RegCloseKey(HKEY h)
{
    Key *k = fake(h);
    if (!k) return real_RegCloseKey(h);
    k->used = FALSE;
    return ERROR_SUCCESS;
}

static LSTATUS WINAPI my_RegQueryValueExA(HKEY h, LPCSTR name, LPDWORD res, LPDWORD type, LPBYTE data, LPDWORD size)
{
    Key *k = fake(h);
    if (!k) return real_RegQueryValueExA(h, name, res, type, data, size);
    char sec[300], text[1024];
    section(k, sec);
    const char *key = name && *name ? name : "@";
    GetPrivateProfileStringA(sec, key, "", text, sizeof text, g_ini);
    /* tests in the background (FCR_INPUT, FCR_FAKE_ACTIVE): the game keeps running when its window is not active */
    if (!lstrcmpiA(key, "WindowKeepActive") &&
        (GetEnvironmentVariableA("FCR_INPUT", NULL, 0) || GetEnvironmentVariableA("FCR_FAKE_ACTIVE", NULL, 0)))
        lstrcpyA(text, "dword:1");

    BYTE buf[512];
    DWORD t, n = 0;
    if (!strncmp(text, "dword:", 6)) {
        t = REG_DWORD;
        *(DWORD *)buf = strtoul(text + 6, NULL, 0);
        n = 4;
    } else if (!strncmp(text, "sz:", 3)) {
        t = REG_SZ;
        n = lstrlenA(text + 3) + 1;
        memcpy(buf, text + 3, n);
    } else if (!strncmp(text, "hex:", 4)) {
        t = REG_BINARY;
        for (char *p = text + 4; *p && n < sizeof buf; ) {
            buf[n++] = (BYTE)strtoul(p, &p, 16);
            while (*p == ',' || *p == ' ') p++;
        }
    } else {
        log_debug("RegQueryValueEx [%s] %s: not set", sec, key);
        return ERROR_FILE_NOT_FOUND;
    }
    log_debug("RegQueryValueEx [%s] %s = %s", sec, key, text);
    if (type) *type = t;
    if (!size) return data ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;
    if (data && *size < n) {
        *size = n;
        return ERROR_MORE_DATA;
    }
    if (data) memcpy(data, buf, n);
    *size = n;
    return ERROR_SUCCESS;
}

static LSTATUS WINAPI my_RegSetValueExA(HKEY h, LPCSTR name, DWORD res, DWORD type, const BYTE *data, DWORD size)
{
    Key *k = fake(h);
    if (!k) return real_RegSetValueExA(h, name, res, type, data, size);
    char sec[300], text[1100];
    section(k, sec);
    if ((type == REG_DWORD) && size >= 4) {
        wsprintfA(text, "dword:%lu", *(const DWORD *)data);
    } else if (type == REG_SZ || type == REG_EXPAND_SZ) {
        wsprintfA(text, "sz:%.1000s", (const char *)data);
    } else {
        int n = lstrlenA(lstrcpyA(text, "hex:"));
        for (DWORD i = 0; i < size && n < (int)sizeof text - 4; i++) n += wsprintfA(text + n, i ? ",%02x" : "%02x", data[i]);
    }
    WritePrivateProfileStringA(sec, name && *name ? name : "@", text, g_ini);
    log_debug("RegSetValueEx [%s] %s = %s", sec, name ? name : "@", text);
    return ERROR_SUCCESS;
}

void reg_init(HMODULE exe)
{
    InitializeCriticalSection(&g_lock);
    hook_iat(exe, "ADVAPI32.dll", "RegOpenKeyExA", my_RegOpenKeyExA, (void **)&real_RegOpenKeyExA);
    hook_iat(exe, "ADVAPI32.dll", "RegCreateKeyExA", my_RegCreateKeyExA, (void **)&real_RegCreateKeyExA);
    hook_iat(exe, "ADVAPI32.dll", "RegQueryValueExA", my_RegQueryValueExA, (void **)&real_RegQueryValueExA);
    hook_iat(exe, "ADVAPI32.dll", "RegSetValueExA", my_RegSetValueExA, (void **)&real_RegSetValueExA);
    hook_iat(exe, "ADVAPI32.dll", "RegCloseKey", my_RegCloseKey, (void **)&real_RegCloseKey);
}
