/* Windows Vectored Exception Handler (VEH) crash diagnostics for M2+ bring-up.
 *
 * Catches access violations, illegal instructions, and divide-by-zero faults,
 * maps host fault addresses inside the 4 GiB MEM window back to exact guest VAs,
 * dumps guest CPU + stack + ICALL ring buffer, and captures a host symbol backtrace.
 */
#include "rt.h"

#ifdef _WIN32
#include <dbghelp.h>
#include <stdio.h>

static volatile LONG g_in_crash = 0;

static const char *exc_code_name(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:     return "EXCEPTION_ACCESS_VIOLATION";
    case EXCEPTION_ILLEGAL_INSTRUCTION:  return "EXCEPTION_ILLEGAL_INSTRUCTION";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:   return "EXCEPTION_INT_DIVIDE_BY_ZERO";
    case EXCEPTION_PRIV_INSTRUCTION:     return "EXCEPTION_PRIV_INSTRUCTION";
    case EXCEPTION_STACK_OVERFLOW:       return "EXCEPTION_STACK_OVERFLOW";
    default:                             return "EXCEPTION_OTHER";
    }
}

static void dump_host_backtrace(void) {
    void *frames[48];
    USHORT n = CaptureStackBackTrace(1, 48, frames, NULL);
    HANDLE proc = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES);
    BOOL sym_ok = SymInitialize(proc, NULL, TRUE);

    rt_log("[DIAG] Host stack trace (%u frames):", (unsigned)n);
    uint8_t sym_buf[sizeof(SYMBOL_INFO) + 256];
    PSYMBOL_INFO sym = (PSYMBOL_INFO)sym_buf;
    for (USHORT i = 0; i < n; ++i) {
        DWORD64 addr = (DWORD64)(uintptr_t)frames[i];
        DWORD64 disp = 0;
        memset(sym_buf, 0, sizeof(sym_buf));
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;
        if (sym_ok && SymFromAddr(proc, addr, &disp, sym)) {
            rt_log("       #%02u 0x%016llX %s + 0x%llX",
                   (unsigned)i, (unsigned long long)addr, sym->Name, (unsigned long long)disp);
        } else {
            rt_log("       #%02u 0x%016llX", (unsigned)i, (unsigned long long)addr);
        }
    }
}

static LONG CALLBACK ff13_veh_handler(PEXCEPTION_POINTERS ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    /* Ignore debugger/C++ throw/RPC/output notifications that aren't fatal hardware faults. */
    if (code != EXCEPTION_ACCESS_VIOLATION &&
        code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO &&
        code != EXCEPTION_PRIV_INSTRUCTION &&
        code != EXCEPTION_STACK_OVERFLOW) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    if (InterlockedCompareExchange(&g_in_crash, 1, 0) != 0) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    char reason[256];
    uint32_t guest_fault_va = 0;
    int has_guest_va = 0;

    if (code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2) {
        ULONG_PTR rw = ep->ExceptionRecord->ExceptionInformation[0];
        ULONG_PTR host_addr = ep->ExceptionRecord->ExceptionInformation[1];
        const char *op = (rw == 0) ? "READ" : (rw == 1) ? "WRITE" : "EXEC";
        uintptr_t base = (uintptr_t)MEM;
        if (MEM && host_addr >= base && host_addr < base + 0x100010000ULL) {
            guest_fault_va = (uint32_t)(host_addr - base);
            has_guest_va = 1;
            snprintf(reason, sizeof(reason),
                     "%s (%s at guest VA 0x%08X, host RIP=0x%016llX)",
                     exc_code_name(code), op, guest_fault_va,
                     (unsigned long long)ep->ContextRecord->Rip);
        } else {
            snprintf(reason, sizeof(reason),
                     "%s (%s at host 0x%016llX, host RIP=0x%016llX)",
                     exc_code_name(code), op, (unsigned long long)host_addr,
                     (unsigned long long)ep->ContextRecord->Rip);
        }
    } else {
        snprintf(reason, sizeof(reason), "%s (code=0x%08lX, host RIP=0x%016llX)",
                 exc_code_name(code), (unsigned long)code,
                 (unsigned long long)ep->ContextRecord->Rip);
    }

    rt_diag_dump_state(rt_current_thread(), reason, guest_fault_va, has_guest_va);
    dump_host_backtrace();
    rt_diag_flush();

    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_EXECUTE_HANDLER;
}

void rt_diag_install_crash_handler(void) {
    AddVectoredExceptionHandler(1, ff13_veh_handler);
}

typedef struct {
    GuestThread *gt;
    int sec;
} WatchdogArgs;

static DWORD WINAPI watchdog_thread_proc(LPVOID p) {
    WatchdogArgs *wa = (WatchdogArgs *)p;
    Sleep((DWORD)(wa->sec * 1000));
    rt_log("[watchdog] Timeout %ds reached; dumping main thread state and exiting.", wa->sec);
    rt_diag_dump_state(wa->gt, "watchdog timeout", 0u, 0);
    extern void d3d9_dump_usage_summary(void);
    d3d9_dump_usage_summary();
    ExitProcess(124);
    return 0;
}

void rt_start_watchdog_win(GuestThread *gt, int sec) {
    WatchdogArgs *wa = (WatchdogArgs *)malloc(sizeof(WatchdogArgs));
    if (!wa) return;
    wa->gt = gt;
    wa->sec = sec;
    HANDLE h = CreateThread(NULL, 0, watchdog_thread_proc, wa, 0, NULL);
    if (h) CloseHandle(h);
}

#endif /* _WIN32 */
