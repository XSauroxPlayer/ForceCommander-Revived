/* Files: the start-up script, the language and the file log.

   - Focom.ini, next to Focom.exe, is a start-up script the installer wrote ("RPKDir <folder>", "Movies <folder>",
     "CheckCD", "Run 2 1 6", ...). It is rewritten at every start for the game folder, without CheckCD.
   - The Italian text is the "Focom Translation" folder of the Italian disc. The packs carry the English text, so
     the game is English when that folder is missing. <RPKDir>\Focom Translation\* is looked up in
     <game>\lang\<language>\Focom Translation, which exists for Italian only.
   - The loading panel's strings come from <game>\lang\<language>\appname.ini. */
#include "port.h"
#include "log.h"
#include <stdio.h>
#include <intrin.h>
#include <string.h>

static HANDLE (WINAPI *real_CreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static HANDLE (WINAPI *real_SmushCreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static HANDLE (WINAPI *real_FindFirstFileA)(LPCSTR, LPWIN32_FIND_DATAA);
static BOOL (WINAPI *real_FindNextFileA)(HANDLE, LPWIN32_FIND_DATAA);
static BOOL (WINAPI *real_GetVolumeInformationA)(LPCSTR, LPSTR, DWORD, LPDWORD, LPDWORD, LPDWORD, LPSTR, DWORD);
static HMODULE (WINAPI *real_LoadLibraryA)(LPCSTR);
static FILE *(__cdecl *real_fopen)(const char *, const char *);
static FILE *(__cdecl *real_cpp_fopen)(const char *, const char *);

static char g_trans[MAX_PATH];      /* <game>\Resource\forcecommand\Focom Translation */
static char g_trans_to[MAX_PATH];   /* <game>\lang\<language>\Focom Translation */

static BOOL starts_with(const char *s, const char *prefix)
{
    int n = lstrlenA(prefix);
    return lstrlenA(s) >= n && CompareStringA(LOCALE_INVARIANT, NORM_IGNORECASE, s, n, prefix, n) == CSTR_EQUAL;
}

/* The path the game means: the translation folder moves to the language folder. Returns path or buf. */
static const char *map(const char *path, char *buf)
{
    if (!path) return path;
    char full[MAX_PATH];
    if (!GetFullPathNameA(path, MAX_PATH, full, NULL)) return path;
    int n = lstrlenA(g_trans);
    if (starts_with(full, g_trans) && (full[n] == 0 || full[n] == '\\')) {
        wsprintfA(buf, "%s%s", g_trans_to, full + n);
        return buf;
    }
    return path;
}

static HANDLE WINAPI my_CreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp,
                                    DWORD flags, HANDLE tmpl)
{
    char buf[MAX_PATH];
    const char *path = map(name, buf);
    HANDLE h = real_CreateFileA(path, access, share, sa, disp, flags, tmpl);
    log_trace("CreateFileA %s%s%s %s", name, path != name ? " -> " : "", path != name ? path : "",
              h == INVALID_HANDLE_VALUE ? "FAILED" : "ok");
    return h;
}

static HANDLE WINAPI my_SmushCreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa,
                                         DWORD disp, DWORD flags, HANDLE tmpl)
{
    HANDLE h = real_SmushCreateFileA(name, access, share, sa, disp, flags, tmpl);
    log_trace("Smush CreateFileA %s %s", name, h == INVALID_HANDLE_VALUE ? "FAILED" : "ok");
    return h;
}

static BOOL g_skip_movies;   /* FCR_SKIP_MOVIES (tests): the .znm movies look missing */

static BOOL is_movie(const char *path)
{
    int n = lstrlenA(path);
    return n > 4 && !lstrcmpiA(path + n - 4, ".znm");
}

/* The game finds the translation folder by listing <RPKDir>\*.*: a listing of that folder also returns the language's
   "Focom Translation" folder, last. Without it the translation was never loaded, nor its keyboard.txt, the default key
   assignments: every key then meant action 0, camMoveLeft. */
static HANDLE g_rpk_listing;   /* the open listing of <RPKDir>\*.* that still has to return the translation folder */

static BOOL is_rpk_listing(const char *pattern)
{
    char full[MAX_PATH];
    if (!GetFullPathNameA(pattern, MAX_PATH, full, NULL)) return FALSE;
    char *slash = strrchr(full, '\\');
    if (!slash || (lstrcmpA(slash + 1, "*.*") && lstrcmpA(slash + 1, "*"))) return FALSE;
    *slash = 0;
    int n = (int)(strrchr(g_trans, '\\') - g_trans);
    return lstrlenA(full) == n && starts_with(g_trans, full) &&
           GetFileAttributesA(g_trans_to) != INVALID_FILE_ATTRIBUTES;
}

static BOOL WINAPI my_FindNextFileA(HANDLE h, LPWIN32_FIND_DATAA data)
{
    if (real_FindNextFileA(h, data)) return TRUE;
    if (h != g_rpk_listing || GetLastError() != ERROR_NO_MORE_FILES) return FALSE;
    g_rpk_listing = NULL;
    WIN32_FIND_DATAA d;
    HANDLE f = real_FindFirstFileA(g_trans_to, &d);
    if (f == INVALID_HANDLE_VALUE) {
        SetLastError(ERROR_NO_MORE_FILES);
        return FALSE;
    }
    FindClose(f);
    lstrcpyA(d.cFileName, strrchr(g_trans, '\\') + 1);
    d.cAlternateFileName[0] = 0;
    *data = d;
    log_trace("FindNextFileA: %s added", d.cFileName);
    return TRUE;
}

static HANDLE WINAPI my_FindFirstFileA(LPCSTR name, LPWIN32_FIND_DATAA data)
{
    char buf[MAX_PATH];
    const char *path = map(name, buf);
    if (g_skip_movies && is_movie(path)) {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE h = real_FindFirstFileA(path, data);
    if (h != INVALID_HANDLE_VALUE && is_rpk_listing(path)) g_rpk_listing = h;
    log_trace("FindFirstFileA %s%s%s %s", name, path != name ? " -> " : "", path != name ? path : "",
              h == INVALID_HANDLE_VALUE ? "none" : data->cFileName);
    return h;
}

static FILE *__cdecl my_fopen(const char *name, const char *mode)
{
    char buf[MAX_PATH];
    const char *path = map(name, buf);
    FILE *f = real_fopen(path, mode);
    log_trace("fopen %s %s%s%s %s", mode, name, path != name ? " -> " : "", path != name ? path : "", f ? "ok" : "FAILED");
    return f;
}

static FILE *__cdecl my_cpp_fopen(const char *name, const char *mode)
{
    char buf[MAX_PATH];
    const char *path = map(name, buf);
    FILE *f = real_cpp_fopen(path, mode);
    log_trace("fstream %s %s%s%s %s", mode, name, path != name ? " -> " : "", path != name ? path : "", f ? "ok" : "FAILED");
    return f;
}

/* The game's disc check (0x402410 in 1.1, a script call: -1 no CD, 0 other CD, 1/2 = disc 1/2) reads the label
   of the drive the data comes from and wants "FOCOM_1" or "FOCOM_2". Every movie of both discs is in the game
   folder, so the drive answers as disc 1. */
static BOOL WINAPI my_GetVolumeInformationA(LPCSTR root, LPSTR label, DWORD label_size, LPDWORD serial,
                                            LPDWORD maxlen, LPDWORD flags, LPSTR fs, DWORD fs_size)
{
    BOOL ok = real_GetVolumeInformationA(root, label, label_size, serial, maxlen, flags, fs, fs_size);
    if (label && label_size > 7) lstrcpyA(label, "FOCOM_1");
    log_line("GetVolumeInformationA(%s) = %d: label FOCOM_1, from %p", root ? root : "NULL", ok, _ReturnAddress());
    return TRUE;
}

static HMODULE WINAPI my_LoadLibraryA(LPCSTR name)
{
    HMODULE m = real_LoadLibraryA(name);
    log_line("LoadLibraryA %s = %p", name, m);
    if (m && starts_with(name, "smush") && !real_SmushCreateFileA)
        hook_iat(m, "KERNEL32.dll", "CreateFileA", my_SmushCreateFileA, (void **)&real_SmushCreateFileA);
    return m;
}

/* The start-up script, as the installer wrote it for a full install plus the 1.1 update's line. */
static void write_startup_script(HMODULE exe)
{
    char path[MAX_PATH];
    GetModuleFileNameA(exe, path, MAX_PATH);
    lstrcpyA(strrchr(path, '.'), ".ini");
    FILE *f = fopen(path, "w");
    if (!f) {
        log_line("cannot write %s", path);
        return;
    }
    const char *r = g_resource;
    fprintf(f, "RPKFile\t\t%s\\forcecommand\\fcv1p1.rpk\n", r);
    fprintf(f, "CheckAppMutex     FORCE\n");
    if (GetEnvironmentVariableA("FCR_CHECKCD", NULL, 0)) fprintf(f, "CheckCD           %s\\\n", g_game);
    fprintf(f, "LoadAppFileName   %s\\lang\\%s\\appname.ini\n", g_game, g_lang);
    fprintf(f, "ShowLoadingPanel\n");
    fprintf(f, "InitBase\n");
    fprintf(f, "RPKDir            %s\\forcecommand\n", r);
    fprintf(f, "Workspace         %s\\forcecommand\\forcecommand.gpl\n", r);
    fprintf(f, "Movies            %s\\Movies\n", r);
    fprintf(f, "Music             %s\\Music\n", r);
    fprintf(f, "GameFiles         %s\\GameFiles\n", r);
    fprintf(f, "Players           %s\\Players\n", r);
    fprintf(f, "Run               2 1 6\n");
    fprintf(f, "HideLoadingPanel\n");
    fclose(f);
    log_line("wrote %s", path);
}

void files_init(HMODULE exe)
{
    g_skip_movies = GetEnvironmentVariableA("FCR_SKIP_MOVIES", NULL, 0) != 0;
    wsprintfA(g_trans, "%s\\forcecommand\\Focom Translation", g_resource);
    wsprintfA(g_trans_to, "%s\\lang\\%s\\Focom Translation", g_game, g_lang);
    write_startup_script(exe);

    hook_iat(exe, "KERNEL32.dll", "GetVolumeInformationA", my_GetVolumeInformationA, (void **)&real_GetVolumeInformationA);
    if (GetEnvironmentVariableA("FCR_MINIMAL", NULL, 0)) return;
    hook_iat(exe, "KERNEL32.dll", "CreateFileA", my_CreateFileA, (void **)&real_CreateFileA);
    hook_iat(exe, "KERNEL32.dll", "FindFirstFileA", my_FindFirstFileA, (void **)&real_FindFirstFileA);
    hook_iat(exe, "KERNEL32.dll", "FindNextFileA", my_FindNextFileA, (void **)&real_FindNextFileA);
    hook_iat(exe, "KERNEL32.dll", "LoadLibraryA", my_LoadLibraryA, (void **)&real_LoadLibraryA);
    hook_iat(exe, "MSVCRT.dll", "fopen", my_fopen, (void **)&real_fopen);
    HMODULE cpp = GetModuleHandleA("msvcp60.dll");
    if (cpp) hook_iat(cpp, "MSVCRT.dll", "fopen", my_cpp_fopen, (void **)&real_cpp_fopen);
}
