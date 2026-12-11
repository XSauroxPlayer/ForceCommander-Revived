/* Diagnostics. A crash of the game is logged (exception, registers, top of the stack).
   With FCR_STACKS=<seconds>, every that many seconds each thread of the game is stopped for a moment
   and its instruction pointer and the code addresses found on its stack are logged (module+offset). */
#include "port.h"
#include "log.h"
#include <tlhelp32.h>
#include <stdlib.h>

static const char *where(DWORD addr)
{
    HMODULE m;
    char name[MAX_PATH];
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)(ULONG_PTR)addr, &m))
        return NULL;
    GetModuleFileNameA(m, name, MAX_PATH);
    char *base = strrchr(name, '\\');
    if (m == GetModuleHandleA(NULL)) return fmt("%08lx", addr);
    return fmt("%s+%lx", base ? base + 1 : name, addr - (DWORD)(ULONG_PTR)m);
}

static BOOL is_code(DWORD addr)
{
    MEMORY_BASIC_INFORMATION mi;
    if (addr < 0x10000 || !VirtualQuery((void *)(ULONG_PTR)addr, &mi, sizeof mi)) return FALSE;
    return mi.State == MEM_COMMIT && mi.Type == MEM_IMAGE &&
           (mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE));
}

static void sample(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te = { sizeof te };
    DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == me) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
        if (!t) continue;
        SuspendThread(t);
        CONTEXT c = { .ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER };
        char line[1024];
        int n = 0;
        if (GetThreadContext(t, &c)) {
            const char *w = where(c.Eip);
            n = wsprintfA(line, "thread %lu eip %s:", te.th32ThreadID, w ? w : fmt("%08lx", c.Eip));
            MEMORY_BASIC_INFORMATION mi;
            DWORD *sp = (DWORD *)(ULONG_PTR)c.Esp;
            if (VirtualQuery(sp, &mi, sizeof mi)) {
                DWORD *end = (DWORD *)((BYTE *)mi.BaseAddress + mi.RegionSize);
                for (int found = 0; sp < end && found < 14 && n < (int)sizeof line - 64; sp++) {
                    if (!is_code(*sp)) continue;
                    n += wsprintfA(line + n, " %s", where(*sp));
                    found++;
                }
            }
        }
        ResumeThread(t);
        CloseHandle(t);
        if (n) log_line("%s", line);
    }
    CloseHandle(snap);
}

static DWORD WINAPI sampler(void *p)
{
    DWORD ms = (DWORD)(ULONG_PTR)p;
    for (;;) {
        Sleep(ms);
        log_line("---- thread sample ----");
        sample();
    }
}

void diag_queue_init(void);
void diag_trace_init(void);

static LONG WINAPI crash_filter(EXCEPTION_POINTERS *e)
{
    const CONTEXT *c = e->ContextRecord;
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    const char *at = where((DWORD)(ULONG_PTR)r->ExceptionAddress);
    log_line("crash: exception %08lx at %s (%p), access %lu to %08lx", r->ExceptionCode, at ? at : "?",
             r->ExceptionAddress, r->NumberParameters > 0 ? (DWORD)r->ExceptionInformation[0] : 0,
             r->NumberParameters > 1 ? (DWORD)r->ExceptionInformation[1] : 0);
    log_line("crash: eax %08lx ebx %08lx ecx %08lx edx %08lx esi %08lx edi %08lx ebp %08lx esp %08lx",
             c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
    const DWORD *sp = (const DWORD *)c->Esp;
    for (int i = 0; i < 32 && !IsBadReadPtr(sp + i, 4); i += 8)
        log_line("crash: [esp+%02x] %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx", i * 4, sp[i], sp[i + 1],
                 sp[i + 2], sp[i + 3], sp[i + 4], sp[i + 5], sp[i + 6], sp[i + 7]);
    return EXCEPTION_CONTINUE_SEARCH;
}

void diag_init(void)
{
    SetUnhandledExceptionFilter(crash_filter);
    diag_queue_init();
    diag_trace_init();
    char v[16];
    if (!GetEnvironmentVariableA("FCR_STACKS", v, sizeof v)) return;
    DWORD ms = atoi(v) * 1000;
    if (GetEnvironmentVariableA("FCR_STACKS_MS", v, sizeof v)) ms = atoi(v);   /* finer interval */
    if (ms) CloseHandle(CreateThread(NULL, 0, sampler, (void *)(ULONG_PTR)ms, 0, NULL));
}

/* FCR_QUEUELOG=1 (1.1 only): log, once per combination, who posts calls to which engine thread queue
   (0x552020, queue in ecx) and which queue each thread waits on (0x552260). */
static void __stdcall on_post(void *queue, void *fn, void *ret)
{
    log_once("queue post: queue %p fn %p from %p thread %lu", queue, fn, ret, GetCurrentThreadId());
}

static void __stdcall on_wait(void *queue, void *ret)
{
    log_once("queue wait: queue %p from %p thread %lu", queue, ret, GetCurrentThreadId());
}

static BYTE *make_stub(DWORD at, int len, void *logger, int nargs)
{
    BYTE *s = VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE), *p = s;
    *p++ = 0x60;                                                      /* pushad */
    *p++ = 0xff; *p++ = 0x74; *p++ = 0x24; *p++ = 0x20;              /* push [esp+20h] (return address) */
    if (nargs == 3) { *p++ = 0xff; *p++ = 0x74; *p++ = 0x24; *p++ = 0x28; }  /* push [esp+28h] (arg1) */
    *p++ = 0x51;                                                      /* push ecx */
    *p++ = 0xe8; *(DWORD *)p = (DWORD)logger - (DWORD)(p + 4); p += 4; /* call logger */
    *p++ = 0x61;                                                      /* popad */
    memcpy(p, (void *)at, len); p += len;                             /* original instructions */
    *p++ = 0xe9; *(DWORD *)p = at + len - (DWORD)(p + 4); p += 4;
    BYTE j[8] = { 0xe9 };
    *(DWORD *)(j + 1) = (DWORD)s - (at + 5);
    memset(j + 5, 0x90, len - 5);
    DWORD old;
    VirtualProtect((void *)at, len, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void *)at, j, len);
    VirtualProtect((void *)at, len, old, &old);
    return s;
}

void diag_queue_init(void)
{
    if (!GetEnvironmentVariableA("FCR_QUEUELOG", NULL, 0)) return;
    static const BYTE post[] = { 0x6a, 0xff, 0x68, 0x18, 0xb5, 0x79, 0x00 };
    static const BYTE wait[] = { 0x83, 0xec, 0x14, 0x53, 0x55, 0x56 };
    if (memcmp((void *)0x552020, post, sizeof post) || memcmp((void *)0x552260, wait, sizeof wait)) {
        log_line("queue log: unexpected code");
        return;
    }
    make_stub(0x552020, 7, on_post, 3);
    make_stub(0x552260, 6, on_wait, 2);
}

/* FCR_TRACE=<hex>,<hex>,... : logs, once per caller, when one of these code addresses of Focom.exe is reached.
   Each address gets an int3; the exception handler logs, puts the byte back, single-steps it and re-arms it. */
#define MAX_TRACE 32
static DWORD g_trace[MAX_TRACE];
static BYTE g_trace_byte[MAX_TRACE];
static int g_ntrace;
static DWORD g_rearm[64];   /* per thread slot: index + 1 of the address to re-arm after the single step */

static void poke(DWORD at, BYTE b)
{
    DWORD old;
    VirtualProtect((void *)at, 1, PAGE_EXECUTE_READWRITE, &old);
    *(BYTE *)at = b;
    VirtualProtect((void *)at, 1, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void *)at, 1);
}

static LONG CALLBACK trace_handler(EXCEPTION_POINTERS *e)
{
    DWORD code = e->ExceptionRecord->ExceptionCode, slot = GetCurrentThreadId() % 64;
    CONTEXT *c = e->ContextRecord;
    if (code == EXCEPTION_BREAKPOINT) {
        for (int i = 0; i < g_ntrace; i++) {
            if ((DWORD)(ULONG_PTR)e->ExceptionRecord->ExceptionAddress != g_trace[i]) continue;
            const DWORD *sp = (const DWORD *)(ULONG_PTR)c->Esp;
            log_once("trace %08lx from %08lx thread %lu eax %08lx ecx %08lx edx %08lx [ecx] %08lx args %08lx %08lx %08lx "
                     "%08lx %08lx %08lx %08lx (%g %g %g %g %g %g)", g_trace[i], sp[0], GetCurrentThreadId(), c->Eax, c->Ecx,
                     c->Edx, IsBadReadPtr((void *)(ULONG_PTR)c->Ecx, 4) ? 0 : *(DWORD *)(ULONG_PTR)c->Ecx,
                     sp[1], sp[2], sp[3], sp[4], sp[5], sp[6], sp[7], *(float *)&sp[2], *(float *)&sp[3],
                     *(float *)&sp[4], *(float *)&sp[5], *(float *)&sp[6], *(float *)&sp[7]);
            poke(g_trace[i], g_trace_byte[i]);
            c->Eip = g_trace[i];
            c->EFlags |= 0x100;
            g_rearm[slot] = i + 1;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    } else if (code == EXCEPTION_SINGLE_STEP && g_rearm[slot]) {
        poke(g_trace[g_rearm[slot] - 1], 0xcc);
        g_rearm[slot] = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void diag_trace_init(void)
{
    char v[512];
    if (!GetEnvironmentVariableA("FCR_TRACE", v, sizeof v)) return;
    for (char *p = v; *p && g_ntrace < MAX_TRACE; ) {
        DWORD a = strtoul(p, &p, 16);
        if (a) {
            g_trace[g_ntrace] = a;
            g_trace_byte[g_ntrace++] = *(BYTE *)a;
        }
        while (*p == ',' || *p == ' ') p++;
    }
    AddVectoredExceptionHandler(1, trace_handler);
    for (int i = 0; i < g_ntrace; i++) poke(g_trace[i], 0xcc);
    log_line("trace: %d addresses", g_ntrace);
}
