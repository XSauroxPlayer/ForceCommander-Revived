/* ForceCommander.exe: picks the language and starts Resource\Focom.exe. The port's dinput.dll reads the language from
   ForceCommander.ini ([port] language = en|it), so the launcher writes it there before the start.

   ForceCommander.exe [--lang en|it] [--ask] [game arguments...]
   The choice can be remembered ([launcher] language = en|it|ask in the same ini); --ask shows the window anyway.
   Arguments it does not know are passed to the game. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>

#define ID_EN 101
#define ID_IT 102
#define ID_REMEMBER 103

static char g_dir[MAX_PATH], g_ini[MAX_PATH], g_exe[MAX_PATH];
static HWND g_hwnd;
static const char *g_choice;
static BOOL g_remember;
static HFONT g_font, g_big;

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_COMMAND:
        if (LOWORD(wp) == ID_EN || LOWORD(wp) == ID_IT) {
            g_choice = LOWORD(wp) == ID_EN ? "en" : "it";
            g_remember = IsDlgButtonChecked(hwnd, ID_REMEMBER) == BST_CHECKED;
            EnableWindow(hwnd, FALSE);
            PostQuitMessage(0);   /* the window stays until the game's shows: see close_when_game_shows */
        }
        return 0;
    case WM_CTLCOLORSTATIC:
        SetBkMode((HDC)wp, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static HWND child(HWND parent, const char *cls, const char *text, DWORD style, int x, int y, int w, int h, int id,
                  HFONT font, UINT dpi)
{
    HWND c = CreateWindowExA(0, cls, text, WS_CHILD | WS_VISIBLE | style, MulDiv(x, dpi, 96), MulDiv(y, dpi, 96),
                             MulDiv(w, dpi, 96), MulDiv(h, dpi, 96), parent, (HMENU)(INT_PTR)id, NULL, NULL);
    SendMessageA(c, WM_SETFONT, (WPARAM)font, FALSE);
    return c;
}

/* The window: title, two buttons, "remember" box. Returns "en", "it" or NULL if closed. */
static const char *ask(HINSTANCE inst, const char *current)
{
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    UINT dpi = GetDpiForSystem();
    NONCLIENTMETRICSW ncm = { sizeof ncm };
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    ncm.lfMessageFont.lfHeight = -MulDiv(10, dpi, 72);
    g_font = CreateFontIndirectW(&ncm.lfMessageFont);
    ncm.lfMessageFont.lfHeight = -MulDiv(13, dpi, 72);
    ncm.lfMessageFont.lfWeight = FW_SEMIBOLD;
    g_big = CreateFontIndirectW(&ncm.lfMessageFont);

    HICON icon = ExtractIconA(inst, g_exe, 0);
    WNDCLASSEXA wc = { sizeof wc, 0, wnd_proc, 0, 0, inst, icon, LoadCursor(NULL, IDC_ARROW),
                       GetSysColorBrush(COLOR_WINDOW), NULL, "ForceCommanderLauncher", icon };
    RegisterClassExA(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, MulDiv(360, dpi, 96), MulDiv(190, dpi, 96) };
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    int w = r.right - r.left, h = r.bottom - r.top;
    HWND hwnd = g_hwnd = CreateWindowExA(0, wc.lpszClassName, "Force Commander", style,
                                (GetSystemMetrics(SM_CXSCREEN) - w) / 2, (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h,
                                NULL, NULL, inst, NULL);
    child(hwnd, "STATIC", "Lingua / Language", SS_CENTER, 20, 18, 320, 28, 0, g_big, dpi);
    HWND en = child(hwnd, "BUTTON", "English", BS_DEFPUSHBUTTON | WS_TABSTOP, 30, 62, 140, 48, ID_EN, g_big, dpi);
    HWND it = child(hwnd, "BUTTON", "Italiano", BS_PUSHBUTTON | WS_TABSTOP, 190, 62, 140, 48, ID_IT, g_big, dpi);
    child(hwnd, "BUTTON", "Ricorda la scelta / Remember my choice", BS_AUTOCHECKBOX | WS_TABSTOP, 30, 130, 300, 24,
          ID_REMEMBER, g_font, dpi);
    SetFocus(!lstrcmpiA(current, "it") ? it : en);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    SetForegroundWindow(hwnd);

    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        if (IsDialogMessageA(hwnd, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    return g_choice;
}

static BOOL CALLBACK find_game_window(HWND hwnd, LPARAM pid)
{
    DWORD owner;
    GetWindowThreadProcessId(hwnd, &owner);
    return !(owner == (DWORD)pid && IsWindowVisible(hwnd) && !GetWindow(hwnd, GW_OWNER));
}

/* Windows gives the front only to a process started by the one in front: so the launcher's window must stay in front
   until the game's window shows, or the game starts behind the other windows. At most 15 s. */
static void close_when_game_shows(HANDLE process, DWORD pid)
{
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    AllowSetForegroundWindow(pid);
    for (int i = 0; i < 300 && EnumWindows(find_game_window, pid); i++) {
        if (MsgWaitForMultipleObjects(1, &process, FALSE, 50, QS_ALLINPUT) == WAIT_OBJECT_0) break;
        MSG m;
        while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
    }
    DestroyWindow(g_hwnd);
}

static const char *lang_code(const char *s)
{
    return !lstrcmpiA(s, "it") ? "it" : !lstrcmpiA(s, "en") ? "en" : NULL;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    GetModuleFileNameA(NULL, g_dir, MAX_PATH);
    char *slash = strrchr(g_dir, '\\');
    if (slash) *slash = 0;
    wsprintfA(g_ini, "%s\\ForceCommander.ini", g_dir);
    wsprintfA(g_exe, "%s\\Resource\\Focom.exe", g_dir);

    /* our options; the rest goes to the game */
    const char *lang = NULL;
    BOOL force_ask = FALSE;
    char game_args[1024] = "";
    int argc;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        char a[256];
        WideCharToMultiByte(CP_ACP, 0, argv[i], -1, a, sizeof a, NULL, NULL);
        if (!lstrcmpiA(a, "--lang") && i + 1 < argc) {
            WideCharToMultiByte(CP_ACP, 0, argv[++i], -1, a, sizeof a, NULL, NULL);
            lang = lang_code(a);
        } else if (!lstrcmpiA(a, "--ask")) {
            force_ask = TRUE;
        } else if (lstrlenA(game_args) + lstrlenA(a) + 2 < (int)sizeof game_args) {
            lstrcatA(game_args, " ");
            lstrcatA(game_args, a);
        }
    }
    LocalFree(argv);

    if (!lang && !force_ask) {
        char saved[8];
        GetPrivateProfileStringA("launcher", "language", "ask", saved, sizeof saved, g_ini);
        lang = lang_code(saved);
    }
    if (!lang) {
        char current[8];
        GetPrivateProfileStringA("port", "language", "en", current, sizeof current, g_ini);
        lang = ask(inst, current);
        if (!lang) return 0;
        if (g_remember) WritePrivateProfileStringA("launcher", "language", lang, g_ini);
    }
    WritePrivateProfileStringA("port", "language", lang, g_ini);

    char line[MAX_PATH + 1100], work[MAX_PATH];
    wsprintfA(line, "\"%s\"%s", g_exe, game_args);
    wsprintfA(work, "%s\\Resource", g_dir);
    STARTUPINFOA si = { sizeof si };
    PROCESS_INFORMATION pi;
    AllowSetForegroundWindow(ASFW_ANY);       /* the game window may take the front */
    if (!CreateProcessA(g_exe, line, NULL, NULL, FALSE, 0, NULL, work, &si, &pi)) {
        char msg[MAX_PATH + 128];
        wsprintfA(msg, "Cannot start %s (error %lu).", g_exe, GetLastError());
        MessageBoxA(NULL, msg, "Force Commander", MB_ICONERROR);
        return 1;
    }
    close_when_game_shows(pi.hProcess, pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
