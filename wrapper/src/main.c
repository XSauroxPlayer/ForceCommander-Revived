/* Star Wars: Force Commander on Windows 10/11: the port's DLL.

   It is loaded as Resource\dinput.dll, a DLL that Focom.exe imports, so it runs before the game's own code and
   can patch the game's import table. DirectInputCreateA goes on to the system dinput.dll.
   Nothing is changed on disk: settings, log and the emulated registry live in <game>\ForceCommander.ini. */
#include "port.h"
#include "log.h"
#include <stdio.h>
#include <stdlib.h>

char g_game[MAX_PATH];
char g_resource[MAX_PATH];
char g_ini[MAX_PATH];
char g_lang[8] = "en";

int ini_int(const char *section, const char *key, int def)
{
    return GetPrivateProfileIntA(section, key, def, g_ini);
}

void hook_iat(HMODULE mod, const char *dll, const char *fn, void *repl, void **orig)
{
    BYTE *base = (BYTE *)mod;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return;
    for (IMAGE_IMPORT_DESCRIPTOR *d = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir.VirtualAddress); d->Name; d++) {
        if (lstrcmpiA((char *)base + d->Name, dll)) continue;
        IMAGE_THUNK_DATA *names = (IMAGE_THUNK_DATA *)(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
        IMAGE_THUNK_DATA *addrs = (IMAGE_THUNK_DATA *)(base + d->FirstThunk);
        for (; names->u1.AddressOfData; names++, addrs++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            IMAGE_IMPORT_BY_NAME *ibn = (IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData);
            if (lstrcmpA((char *)ibn->Name, fn)) continue;
            DWORD old;
            VirtualProtect(&addrs->u1.Function, sizeof(void *), PAGE_READWRITE, &old);
            if (orig) *orig = (void *)addrs->u1.Function;
            addrs->u1.Function = (ULONG_PTR)repl;
            VirtualProtect(&addrs->u1.Function, sizeof(void *), old, &old);
            return;
        }
    }
    log_line("hook_iat: %s!%s not imported", dll, fn);
}

/* ---- dinput.dll forwarding ---- */

static HRESULT (WINAPI *real_DirectInputCreateA)(HINSTANCE, DWORD, void **, void *);

HRESULT WINAPI DirectInputCreateA(HINSTANCE inst, DWORD version, void **out, void *outer)
{
    if (!real_DirectInputCreateA) {
        char path[MAX_PATH];
        GetSystemDirectoryA(path, MAX_PATH);
        lstrcatA(path, "\\dinput.dll");
        HMODULE dll = LoadLibraryA(path);
        if (dll) real_DirectInputCreateA = (void *)GetProcAddress(dll, "DirectInputCreateA");
        if (!real_DirectInputCreateA) {
            log_line("DirectInputCreateA: cannot load %s", path);
            return E_FAIL;
        }
    }
    HRESULT hr = real_DirectInputCreateA(inst, version, out, outer);
    log_line("DirectInputCreateA(version %lx) = %lx", version, hr);
    if (SUCCEEDED(hr) && *out) input_wrap(*out);
    return hr;
}

/* ---- start-up ---- */

static void init(HMODULE self)
{
    GetModuleFileNameA(self, g_resource, MAX_PATH);
    *strrchr(g_resource, '\\') = 0;
    lstrcpyA(g_game, g_resource);
    char *slash = strrchr(g_game, '\\');
    if (slash) *slash = 0;
    wsprintfA(g_ini, "%s\\ForceCommander.ini", g_game);

    char lang[8];
    GetPrivateProfileStringA("port", "language", "en", lang, sizeof lang, g_ini);
    if (!lstrcmpiA(lang, "it")) lstrcpyA(g_lang, "it");

    g_log_level = ini_int("port", "log", 1);
    char env[16];
    if (GetEnvironmentVariableA("FCR_LOG_LEVEL", env, sizeof env)) g_log_level = atoi(env);
    if (g_log_level > 0) {
        char path[MAX_PATH];
        wsprintfA(path, "%s\\ForceCommander.log", g_game);
        log_open(path);
    }
    log_line("Force Commander port: game %s, language %s", g_game, g_lang);

    HMODULE exe = GetModuleHandleA(NULL);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((BYTE *)exe + ((IMAGE_DOS_HEADER *)exe)->e_lfanew);
    log_line("exe time stamp %08lx", nt->FileHeader.TimeDateStamp);

    if (GetEnvironmentVariableA("FCR_ONECPU", NULL, 0)) {
        SetProcessAffinityMask(GetCurrentProcess(), 1);
        log_line("affinity: one CPU");
    }
    input_init();
    reg_init(exe);
    files_init(exe);
    if (GetEnvironmentVariableA("FCR_MINIMAL", NULL, 0)) {   /* tests: registry, start-up script and disc only */
        log_line("FCR_MINIMAL: no other hooks");
        return;
    }
    game_init(exe);
    game_settings();
    diag_init();
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        init(inst);
    } else if (reason == DLL_PROCESS_DETACH) {
        log_line("exit");
        log_close();
    }
    return TRUE;
}
