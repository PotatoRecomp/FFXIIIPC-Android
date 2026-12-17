/* Host-native overrides for verified MSVC 9.0 static CRT memory routines in ffxiiiimg.exe.
 *
 * Provenance recorded in config/ff13/overrides.json:
 *   - 0x0100DF80: memset  (cdecl: dst, val, count -> eax = dst)
 *   - 0x0100F9D0: memcpy  (cdecl: dst, src, count -> eax = dst; overlap-safe in MSVC 9.0)
 *   - 0x01010CE0: memmove (cdecl: dst, src, count -> eax = dst; negative-index jump table)
 */
#include "rt.h"
#include <string.h>

void f_100DF80(CPU *c) {
    uint32_t dst = ARG(0);
    uint32_t val = ARG(1) & 0xFFu;
    uint32_t n   = ARG(2);
    if (n && dst) {
        memset(MEM + dst, (int)val, n);
    }
    RETC(dst);
}

void f_100F9D0(CPU *c) {
    uint32_t dst = ARG(0);
    uint32_t src = ARG(1);
    uint32_t n   = ARG(2);
    if (n && dst && src) {
        memmove(MEM + dst, MEM + src, n);
    }
    RETC(dst);
}

void f_1010CE0(CPU *c) {
    uint32_t dst = ARG(0);
    uint32_t src = ARG(1);
    uint32_t n   = ARG(2);
    if (n && dst && src) {
        memmove(MEM + dst, MEM + src, n);
    }
    RETC(dst);
}
