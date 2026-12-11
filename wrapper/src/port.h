#pragma once
#include <windows.h>

/* Folders, all without a trailing backslash. */
extern char g_game[MAX_PATH];       /* the game folder (parent of Resource) */
extern char g_resource[MAX_PATH];   /* <game>\Resource, where Focom.exe is */
extern char g_ini[MAX_PATH];        /* <game>\ForceCommander.ini: port settings and the emulated registry */
extern char g_lang[8];              /* "en" or "it" */

void hook_iat(HMODULE mod, const char *dll, const char *fn, void *repl, void **orig);
int ini_int(const char *section, const char *key, int def);

void reg_init(HMODULE exe);         /* registry.c: HKLM\Software\LucasArts... kept in the ini */
void files_init(HMODULE exe);       /* files.c: Focom.ini, language folder, file log */
void game_init(HMODULE exe);        /* game.c: screen patches, window */
void game_settings(void);
void diag_init(void);               /* diag.c: FCR_STACKS thread sampler */
void *dd7_wrap_create_ex(void *real);
void *dd7_wrap_enumerate_ex(void *real);   /* ddraw7.c: the system DirectDrawEnumerateExA, GUIDs that stay */   /* ddraw7.c: the system DirectDrawCreateEx with the video memory fix */
HRESULT WINAPI dd7_DirectDrawCreateEx(GUID *guid, void **out, const GUID *iid, void *outer);   /* dd7_ddraw.c: the port's renderer */
void input_init(void);              /* input.c: DirectInput log, FCR_INPUT test input */
void input_wrap(void *dinput);      /* input.c: hooks an IDirectInputA */
