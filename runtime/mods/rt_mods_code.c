/* How a change to x86 bytes takes effect in compiled code. See rt_mods_code.h.
 *
 * 1. The map: which function holds which bytes and which function calls which. Worked out from the game's own code with
 *    the rules of tools/recomp/discover.py, so that it agrees with what was compiled.
 * 2. Copies: clang compiles a call as a copy of the called function when it likes. A copy would keep the old behaviour.
 *    So for every caller the machine code is searched: only when it holds as many real calls as the game's code does,
 *    the caller is left alone. Otherwise it runs through the interpreter too, where every call is a real one.
 * 3. The switch: the first instruction of the compiled function becomes a jump to the interpreter.
 * 4. Registers: compiled callers hand over only the registers the original function reads (tools/recomp/abi_plan.py).
 *    A change that reads another one would see an old value, so it is refused. */
#include "rt_mods_code.h"
#include "../graphics/widescreen.h"
#include "ff13_iat.h"
#include "rt.h"
#include "rt_mods_x86.h"

#include <stdarg.h>

#ifndef _WIN32
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#define TEXT_START  0x00401000u
#define TEXT_END    0x01094000u
#define CONST_START 0x01094474u  /* .rdata behind the import table: what lift_opt.py builds into the code */
#define CONST_END   0x0269E000u

enum {
    MAX_SETS = 256,
    MAX_SET_FUNCTIONS = 256,  /* of one set: more would be slow, and means the function is a basic tool of the game */
    MAX_CANDIDATES = 4096,
    MAX_STEPS = 200000,       /* while counting possible copies */
    CAVE_MAX = 0x100000
};

/* ==== What the port itself does with some functions ============================================================== */

/* config/ff13/overrides.json, wrap_overrides: these enter through a wrapper of the port, which calls the game's
 * version. The wrapper stays, the interpreter takes the place of the game's version. */
#define WRAPPED(X) \
    X(E51460) X(CC37A0) X(ECC280) X(ECD120) X(ED73A0) X(F82DB0) X(F85B20) X(C5CEC0) X(F82610) X(BED460) X(E8D220) \
    X(E8D460) X(822690) X(EAC1C0) X(EAC1F0) X(F32F40) X(F061E0) X(E8B910) X(46E6B0) X(4B8270) X(B6C620) X(B6C5C0) \
    X(B6FFD0) X(B694E0) X(B6A170) X(B6E600) X(B40E90) X(4F9E80) X(B34E90) X(636090) X(B6BF60) X(B6BE30) X(B6BDB0) \
    X(B4E410) X(9A9840) X(9AABB0) X(9B5720)
typedef void (*Wrapper)(CPU *c, GuestFn original);
#define DECLARE_WRAPPER(va) void rt_wrap_##va(CPU *c, GuestFn original);
WRAPPED(DECLARE_WRAPPER)
#define WRAPPER_ROW(va) { 0x##va##u, rt_wrap_##va },
static const struct { uint32_t va; Wrapper fn; } k_wrapped[] = { WRAPPED(WRAPPER_ROW) };

/* The port has a version of its own that does something else than the game's: zlib and the Steam library. */
static const uint32_t k_replaced[] = { 0x00C70810u, 0x00C709A0u, 0x00C707A0u, 0x00C6E360u, 0x00C6EA00u, 0x00C6EEB0u, 0x00C1BC10u };

/* Called by name from the port's C code, where a copy cannot be found (crt_overrides.c). */
static const uint32_t k_called_by_port[] = { 0x0043D500u, 0x00EAD090u, 0x00EAC170u, 0x00F14110u, 0x0100EA7Cu };

/* overrides.json, site_patches: instructions the compiled code has in another form for wide screens. */
static const uint32_t k_wide_sites[] = {
    0x00629E1Du, 0x006B865Bu, 0x007BEC5Bu, 0x00844C75u, 0x008FAC7Fu, 0x00905B93u, 0x009461AFu, 0x0094C926u, 0x00A054EFu,
    0x00A0567Cu, 0x00A68E47u, 0x00CE2C83u, 0x00CE3663u, 0x00E85212u, 0x00EC1E70u, 0x00FEE4F8u, 0x01008E9Du
};

/* ==== The map ==================================================================================================== */

typedef struct { uint32_t lo, hi; } Range;
typedef struct {
    uint32_t from, to;  /* function numbers: positions in g_fn_table_ff13 */
    uint16_t sites;     /* calls and tail jumps in the game's code */
    uint16_t real;      /* the same in the machine code. UNKNOWN until somebody asks */
} Edge;
enum { UNKNOWN = 0xFFFF };
typedef struct { uint32_t at, first, count; } Switch;
typedef struct { uintptr_t at; uint32_t function; } HostEntry;

typedef struct { void *items; uint32_t count, capacity; } List;

static struct {
    int ready;
    uint32_t count;
    List ranges, edges, switches, targets;  /* Range by function; Edge by `from`; Switch by `at`; uint32_t */
    uint32_t *first_range, *first_edge;     /* count + 1 entries */
    uint32_t *callers, *first_caller;       /* edge numbers by `to` */
    HostEntry *host;                        /* compiled functions by address */
    uint8_t *data;                          /* what is_data() found out: 0 nothing yet, 1 a function, 2 data */
} g_map;

#define RANGES   ((const Range *)g_map.ranges.items)
#define EDGES    ((Edge *)g_map.edges.items)
#define SWITCHES ((const Switch *)g_map.switches.items)
#define TARGETS  ((const uint32_t *)g_map.targets.items)

static void *list_add(List *l, size_t size) {
    if (l->count == l->capacity) {
        const uint32_t n = l->capacity ? l->capacity * 2u : 1024u;
        void *items = realloc(l->items, n * size);
        if (!items) return NULL;
        l->items = items;
        l->capacity = n;
    }
    return (uint8_t *)l->items + size * l->count++;
}

/* The function that starts at `va`, or -1. */
static int32_t function_at(uint32_t va) {
    uint32_t lo = 0, hi = g_fn_count_ff13;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (g_fn_table_ff13[mid].addr < va) lo = mid + 1u;
        else hi = mid;
    }
    return lo < g_fn_count_ff13 && g_fn_table_ff13[lo].addr == va ? (int32_t)lo : -1;
}
static uint32_t va_of(uint32_t function) { return g_fn_table_ff13[function].addr; }

static int holds(uint32_t function, uint32_t va, uint32_t size) {
    for (uint32_t k = g_map.first_range[function]; k < g_map.first_range[function + 1u]; ++k)
        if (va < RANGES[k].hi && va + size > RANGES[k].lo) return 1;
    return 0;
}

static int in_text(uint32_t va) { return va >= TEXT_START && va < TEXT_END; }

typedef struct { uint32_t *bits; } BitSet;  /* one bit per byte of .text */
static int bits_new(BitSet *s) { return (s->bits = calloc((TEXT_END - TEXT_START) / 32u + 1u, 4)) != NULL; }
static int bit_get(const BitSet *s, uint32_t va) { return s->bits[(va - TEXT_START) >> 5] >> ((va - TEXT_START) & 31u) & 1u; }
static void bit_set(BitSet *s, uint32_t va) { s->bits[(va - TEXT_START) >> 5] |= 1u << ((va - TEXT_START) & 31u); }
static void bit_clear(BitSet *s, uint32_t va) { s->bits[(va - TEXT_START) >> 5] &= ~(1u << ((va - TEXT_START) & 31u)); }

/* What the search for the size of a switch table has to know about an instruction. */
enum { NOTE_OTHER, NOTE_CALL, NOTE_BOUND, NOTE_LOAD, NOTE_BYTE };
typedef struct {
    uint8_t kind;
    uint64_t to, from;  /* registers, or a memory operand [register + number] */
    uint32_t value;
} Note;
enum { NOTES = 8 };
typedef struct { Note note[NOTES]; int count; } Recent;  /* the last instructions on the way here */

static uint64_t memory_key(const X86Op *op) { return 1ull << 40 | (uint64_t)op->base << 32 | op->disp; }

static Note take_note(uint32_t va, const X86Insn *in) {
    Note n = { NOTE_OTHER, 0, 0, 0 };
    if (in->flow == X86_CALL || in->flow == X86_CALL_PTR) n.kind = NOTE_CALL;
    if (in->flow != X86_NEXT) return n;
    const uint8_t *p = MEM + va;
    const int op16 = p[0] == 0x66;
    p += op16;
    const int two = p[0] == 0x0F, opcode = two ? p[1] : p[0], modrm = p[two + 1], reg = modrm >> 3 & 7;
    const int is_register = modrm >= 0xC0, plain_memory = !is_register && in->op.base < 8 && in->op.index >= 8;
    if (!two && !op16 && (opcode == 0x3D || opcode == 0x25)) return (Note){ NOTE_BOUND, 0, 0, in->op.imm };  /* cmp eax, and eax */
    if (!two && opcode >= 0x80 && opcode <= 0x83 && (reg == 7 || (reg == 4 && is_register))) {
        if (plain_memory) return (Note){ NOTE_BOUND, memory_key(&in->op), 0, in->op.imm };
        if (is_register && !op16 && (opcode & 1)) return (Note){ NOTE_BOUND, (uint64_t)(modrm & 7), 0, in->op.imm };
    }
    if (!two && opcode == 0x8B && plain_memory && !op16) return (Note){ NOTE_LOAD, (uint64_t)reg, memory_key(&in->op), 0 };
    if (two && opcode == 0xB6 && plain_memory && !op16) return (Note){ NOTE_BYTE, (uint64_t)reg, in->op.base, in->op.disp };
    return n;
}

/* How many values the register or memory operand `key` can have after these instructions, 0 when nothing says so. */
static uint32_t table_bound(const Recent *r, int count, uint64_t key) {
    for (int k = count - 1; k >= 0; --k) {
        const Note *n = &r->note[k];
        if (n->to != key) continue;
        if (n->kind == NOTE_BOUND) return n->value + 1u;
        if (n->kind == NOTE_LOAD) return table_bound(r, k, n->from);
        if (n->kind != NOTE_BYTE) continue;
        const uint32_t entries = table_bound(r, k, n->from);
        if (!entries || entries > 4096u || !rt_mem_is_valid_ptr(n->value, entries)) return 0;
        uint32_t most = 0;
        for (uint32_t j = 0; j < entries; ++j)
            if (M8(n->value + j) > most) most = M8(n->value + j);
        return most + 1u;
    }
    return 0;
}

typedef struct { uint32_t va; Recent recent; } Pending;
typedef struct {
    BitSet seen, leader, tail_start;
    List pending;           /* Pending, handled in order */
    List visited, leaders;  /* uint32_t, to clean the bit sets again */
    List runs;              /* Range */
    List calls;             /* uint32_t: called functions */
    uint32_t start;
    int failed;
} Explorer;

/* The rule of discover.py for a `jmp` that leaves the function: its target is called somewhere, too. */
static void find_tail_starts(BitSet *s) {
    for (uint32_t at = TEXT_START; at + 5u <= TEXT_END; ++at) {
        if (M8(at) != 0xE8) continue;
        const uint32_t to = at + 5u + M32(at + 1u);
        if (!in_text(to) || to == TEXT_START) continue;
        const uint8_t before = M8(to - 1u);
        if (to % 16u == 0 || before == 0xCC || before == 0x90 || before == 0xC3) bit_set(s, to);
    }
}

static void branch_to(Explorer *x, uint32_t va, const Recent *recent) {
    if (!in_text(va)) return;
    if (bit_get(&x->leader, va)) {
        /* Behind a conditional jump the first way there decides what is known, also when the address was found before. */
        if (!recent) return;
        for (uint32_t k = 0; k < x->pending.count; ++k) {
            Pending *p = (Pending *)x->pending.items + k;
            if (p->va == va && !p->recent.count) p->recent = *recent;
        }
        return;
    }
    uint32_t *known = list_add(&x->leaders, sizeof *known);
    Pending *p = list_add(&x->pending, sizeof *p);
    if (!known || !p) {
        x->failed = 1;
        return;
    }
    *known = va;
    bit_set(&x->leader, va);
    p->va = va;
    p->recent.count = 0;
    if (recent) p->recent = *recent;
}

static void note_call(Explorer *x, uint32_t va) {
    uint32_t *to = list_add(&x->calls, sizeof *to);
    if (to) *to = va;
    else x->failed = 1;
}

static int is_noreturn_import(uint32_t slot) {
    static const char *const k_names[] = { "_CxxThrowException", "abort", "exit", "_exit", "_amsg_exit", "ExitProcess", "_invoke_watson", "TerminateProcess" };
    for (unsigned k = 0; k < g_ff13_import_count; ++k) {
        if (g_ff13_imports[k].iat_va != slot) continue;
        for (size_t j = 0; j < sizeof k_names / sizeof k_names[0]; ++j)
            if (!strcmp(k_names[j], g_ff13_imports[k].name)) return 1;
    }
    return 0;
}
static int never_returns(const X86Insn *in) {
    if (in->flow == X86_CALL_PTR) return M8(in->op.va) == 0xFF && M8(in->op.va + 1u) == 0x15 && is_noreturn_import(in->op.disp);
    return in_text(in->target) && M8(in->target) == 0xFF && M8(in->target + 1u) == 0x25 && is_noreturn_import(M32(in->target + 2u));
}

static void explore_switch(Explorer *x, const X86Insn *in, const Recent *recent) {
    const uint64_t index = in->op.index;
    const uint32_t table = in->op.disp;
    uint32_t bound = table_bound(recent, recent->count, index), byte_table = 0;
    const int bounded = bound != 0;
    for (int k = recent->count - 1; k >= 0 && !byte_table; --k)
        if (recent->note[k].kind == NOTE_BYTE && recent->note[k].to == index) byte_table = recent->note[k].value;
    if (byte_table > table && byte_table < table + 4096u && (!bounded || bound > (byte_table - table) / 4u)) bound = (byte_table - table) / 4u;
    if (!bound || bound > 1024u) bound = 1024u;
    Switch *s = list_add(&g_map.switches, sizeof *s);
    if (!s) {
        x->failed = 1;
        return;
    }
    s->at = in->op.va;
    s->first = g_map.targets.count;
    for (uint32_t k = 0; k < bound; ++k) {
        const uint32_t entry = table + 4u * k;
        if (entry == byte_table || !rt_mem_is_valid_ptr(entry, 4)) break;
        const uint32_t to = M32(entry), apart = to > in->op.va ? to - in->op.va : in->op.va - to;
        if (!bounded && (!in_text(to) || apart > 0x40000u)) break;
        if (!in_text(to)) continue;
        uint32_t *kept = list_add(&g_map.targets, sizeof *kept);
        if (!kept) {
            x->failed = 1;
            return;
        }
        *kept = to;
        branch_to(x, to, NULL);
    }
    s->count = g_map.targets.count - s->first;
}

/* One straight run of instructions. */
static void explore_run(Explorer *x, uint32_t va, Recent recent) {
    const uint32_t from = va;
    while (in_text(va) && !bit_get(&x->seen, va)) {
        X86Insn in;
        if (x86_decode(va, TEXT_END - va, &in) != X86_OK) break;
        uint32_t *visited = list_add(&x->visited, sizeof *visited);
        if (!visited) {
            x->failed = 1;
            return;
        }
        *visited = va;
        bit_set(&x->seen, va);
        if (recent.count == NOTES) memmove(&recent.note[0], &recent.note[1], (NOTES - 1) * sizeof(Note));
        else ++recent.count;
        recent.note[recent.count - 1] = take_note(va, &in);
        va = in.op.next;
        if (in.flow == X86_CALL) note_call(x, in.target);
        if ((in.flow == X86_CALL || in.flow == X86_CALL_PTR) && never_returns(&in)) break;
        if (in.flow == X86_JUMP) {
            if (in.target != x->start && in_text(in.target) && bit_get(&x->tail_start, in.target)) note_call(x, in.target);
            else branch_to(x, in.target, NULL);
        }
        if (in.flow == X86_BRANCH) {
            branch_to(x, in.target, NULL);
            branch_to(x, va, &recent);
        }
        if (in.flow == X86_JUMP_PTR && in.table) explore_switch(x, &in, &recent);
        if (in.flow == X86_JUMP || in.flow == X86_BRANCH || in.flow == X86_JUMP_PTR || in.flow == X86_RETURN || in.flow == X86_STOP) break;
        if (bit_get(&x->leader, va)) break;
    }
    Range *run = va > from ? list_add(&x->runs, sizeof *run) : NULL;
    if (run) *run = (Range){ from, va };
}

static int by_lo(const void *a, const void *b) {
    const Range *x = a, *y = b;
    return (x->lo > y->lo) - (x->lo < y->lo);
}
static int by_value(const void *a, const void *b) {
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

/* Follows every path of one function and adds its ranges and calls to the map. */
static int explore(Explorer *x, uint32_t function) {
    x->pending.count = x->visited.count = x->leaders.count = x->runs.count = x->calls.count = 0;
    x->start = va_of(function);
    branch_to(x, x->start, NULL);
    for (uint32_t k = 0; k < x->pending.count && !x->failed; ++k) {
        const Pending p = ((const Pending *)x->pending.items)[k];
        ((Pending *)x->pending.items)[k].va = 0;  /* done: a later way there changes nothing */
        explore_run(x, p.va, p.recent);
    }
    Range *run = x->runs.items;
    qsort(run, x->runs.count, sizeof *run, by_lo);
    for (uint32_t k = 0; k < x->runs.count && !x->failed;) {
        Range all = run[k++];
        while (k < x->runs.count && run[k].lo <= all.hi) {
            if (run[k].hi > all.hi) all.hi = run[k].hi;
            ++k;
        }
        Range *r = list_add(&g_map.ranges, sizeof *r);
        if (r) *r = all;
        else x->failed = 1;
    }
    uint32_t *to = x->calls.items;
    qsort(to, x->calls.count, sizeof *to, by_value);
    for (uint32_t k = 0; k < x->calls.count && !x->failed;) {
        const uint32_t target = to[k];
        uint32_t sites = 0;
        for (; k < x->calls.count && to[k] == target; ++k) ++sites;
        const int32_t callee = function_at(target);
        if (callee < 0) continue;
        Edge *e = list_add(&g_map.edges, sizeof *e);
        if (e) *e = (Edge){ function, (uint32_t)callee, (uint16_t)(sites < 0xFFF0u ? sites : 0xFFF0u), UNKNOWN };
        else x->failed = 1;
    }
    for (uint32_t k = 0; k < x->visited.count; ++k) bit_clear(&x->seen, ((const uint32_t *)x->visited.items)[k]);
    for (uint32_t k = 0; k < x->leaders.count; ++k) bit_clear(&x->leader, ((const uint32_t *)x->leaders.items)[k]);
    return !x->failed;
}

static int by_at(const void *a, const void *b) {
    const Switch *x = a, *y = b;
    return (x->at > y->at) - (x->at < y->at);
}
static int by_host(const void *a, const void *b) {
    const HostEntry *x = a, *y = b;
    return (x->at > y->at) - (x->at < y->at);
}

/* A set of functions, and for each function its position in the list + 1. */
typedef struct { uint32_t function[MAX_CANDIDATES]; uint32_t count; uint16_t *position; } Group;
static int group_has(const Group *g, uint32_t function) { return g->position[function] != 0; }
static int group_add(Group *g, uint32_t function) {
    if (group_has(g, function)) return 1;
    if (g->count == MAX_CANDIDATES) return 0;
    g->function[g->count++] = function;
    g->position[function] = (uint16_t)g->count;
    return 1;
}
static void group_clear(Group *g) {
    while (g->count) g->position[g->function[--g->count]] = 0;
}
static Group g_run, g_holders;  /* too large for the stack */

static int index_map(void) {
    g_map.callers = malloc((g_map.edges.count + 1u) * sizeof *g_map.callers);
    g_map.first_caller = calloc(g_map.count + 2u, sizeof *g_map.first_caller);
    g_map.host = malloc((g_map.count + 1u) * sizeof *g_map.host);
    g_map.data = calloc(g_map.count + 1u, 1);
    g_run.position = calloc(g_map.count + 1u, sizeof *g_run.position);
    g_holders.position = calloc(g_map.count + 1u, sizeof *g_holders.position);
    if (!g_map.callers || !g_map.first_caller || !g_map.host || !g_map.data || !g_run.position || !g_holders.position) return 0;
    /* Counting sort. While it runs, first_caller[f + 1] walks from the first to behind the last caller of f. */
    uint32_t *next = g_map.first_caller + 1;
    for (uint32_t k = 0; k < g_map.edges.count; ++k) ++next[EDGES[k].to + 1u];
    for (uint32_t f = 1; f <= g_map.count; ++f) next[f] += next[f - 1u];
    for (uint32_t k = 0; k < g_map.edges.count; ++k) g_map.callers[next[EDGES[k].to]++] = k;
    for (uint32_t f = 0; f < g_map.count; ++f) g_map.host[f] = (HostEntry){ (uintptr_t)g_fn_table_ff13[f].fn, f };
    qsort(g_map.host, g_map.count, sizeof *g_map.host, by_host);
    /* The same switch can belong to several functions; one copy is enough. */
    Switch *s = g_map.switches.items;
    qsort(s, g_map.switches.count, sizeof *s, by_at);
    uint32_t kept = 0;
    for (uint32_t k = 0; k < g_map.switches.count; ++k) {
        if (kept && s[kept - 1u].at == s[k].at) {
            if (s[k].count > s[kept - 1u].count) s[kept - 1u] = s[k];
        } else {
            s[kept++] = s[k];
        }
    }
    g_map.switches.count = kept;
    return 1;
}

static void new_lock(void);
int rt_mods_code_prepare(void) {
    if (g_map.ready) return g_map.ready > 0;
    new_lock();
    g_map.ready = -1;
    if (!MEM || !rt_mem_is_valid_ptr(TEXT_START, 4) || !rt_mem_is_valid_ptr(TEXT_END - 4u, 4)) {
        g_map.ready = 0;  /* the game is not loaded yet */
        return 0;
    }
    Explorer x;
    memset(&x, 0, sizeof x);
    g_map.count = g_fn_count_ff13;
    g_map.first_range = malloc((g_map.count + 1u) * sizeof *g_map.first_range);
    g_map.first_edge = malloc((g_map.count + 1u) * sizeof *g_map.first_edge);
    int ok = g_map.first_range && g_map.first_edge && bits_new(&x.seen) && bits_new(&x.leader) && bits_new(&x.tail_start);
    if (ok) find_tail_starts(&x.tail_start);
    for (uint32_t f = 0; ok && f < g_map.count; ++f) {
        g_map.first_range[f] = g_map.ranges.count;
        g_map.first_edge[f] = g_map.edges.count;
        ok = explore(&x, f);
    }
    if (ok) {
        g_map.first_range[g_map.count] = g_map.ranges.count;
        g_map.first_edge[g_map.count] = g_map.edges.count;
        ok = index_map();
    }
    free(x.seen.bits);
    free(x.leader.bits);
    free(x.tail_start.bits);
    free(x.pending.items);
    free(x.visited.items);
    free(x.leaders.items);
    free(x.runs.items);
    free(x.calls.items);
    if (ok) g_map.ready = 1;
    LOG("[mods] code map: %u functions, %u calls, %u switches%s", g_map.count, g_map.edges.count, g_map.switches.count, ok ? "" : ", out of memory");
    return ok;
}

/* ==== Compiled code of this program ============================================================================== */

/* Everything that depends on the CPU and the operating system: the size of a compiled function, its direct calls, the
 * entry that jumps to the interpreter, and writing that jump. */

#if !defined(__aarch64__) && !defined(__x86_64__) && !defined(_M_X64)
#error "rt_mods_code.c knows ARM64 and, for tests, x86-64"
#endif

enum { STUBS = 4096 };  /* two per slot */
static void enter(CPU *c, uint32_t stub);

#if defined(__aarch64__)
enum { STUB_SIZE = 8, ENTRY_BYTES = 4 };
/* Entry number n: enter(c, n). c arrives in x0. */
__attribute__((naked, noinline, used)) static void stubs(void) {
    __asm__(".set mods_stub, 0\n .rept %c1\n movz w1, #mods_stub\n b %c0\n .set mods_stub, mods_stub + 1\n .endr" :: "S"(enter), "i"(STUBS));
}
#else
enum { STUB_SIZE = 16, ENTRY_BYTES = 5 };
#ifdef _WIN32
#define SECOND_ARGUMENT "%%edx"
#else
#define SECOND_ARGUMENT "%%esi"
#endif
__attribute__((naked, noinline, used)) static void stubs(void) {
    __asm__(".set mods_stub, 0\n .rept %c1\n .balign 16, 0xCC\n movl $mods_stub, " SECOND_ARGUMENT "\n jmp %P0\n"
            " .set mods_stub, mods_stub + 1\n .endr\n .balign 16, 0xCC"
            :: "i"(enter), "i"(STUBS));
}
#endif
static GuestFn stub_at(uint32_t n) { return (GuestFn)((uintptr_t)stubs + (uintptr_t)n * STUB_SIZE); }

/* Position in g_map.host of the first function compiled at `at`, or -1. */
static int32_t host_position(uintptr_t at) {
    uint32_t lo = 0, hi = g_map.count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (g_map.host[mid].at < at) lo = mid + 1u;
        else hi = mid;
    }
    return lo < g_map.count && g_map.host[lo].at == at ? (int32_t)lo : -1;
}
static int32_t host_function_at(uintptr_t at) {
    const int32_t k = host_position(at);
    return k < 0 ? -1 : (int32_t)g_map.host[k].function;
}

#ifdef _WIN32
/* Bytes of the function that starts at `at`, 0 when nothing says so. */
static uint32_t compiled_size(uintptr_t at) {
    DWORD64 base = 0;
    const RUNTIME_FUNCTION *f = RtlLookupFunctionEntry(at, &base, NULL);
    if (f) return base + f->BeginAddress == at ? f->EndAddress - f->BeginAddress : 0;
    /* A function without a stack frame has no entry. It ends where something else begins. */
    for (uint32_t size = 16; size < 4096u; size += 16)
        if (RtlLookupFunctionEntry(at + size, &base, NULL) || host_function_at(at + size) >= 0) return size;
    return 0;
}
static int set_writable(uintptr_t page, size_t size, int on) {
    DWORD old;
    return VirtualProtect((void *)page, size, on ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ, &old) != 0;
}
static uintptr_t page_size(void) { return 4096; }
static void new_code(uintptr_t at) { FlushInstructionCache(GetCurrentProcess(), (void *)at, 8); }
#else
/* The table the unwinder uses (.eh_frame_hdr) knows where every function of the library ends. */
typedef struct { uintptr_t code; const uint8_t *table; } Module;
static int find_module(struct dl_phdr_info *info, size_t size, void *user) {
    Module *m = user;
    int mine = 0;
    (void)size;
    for (int k = 0; k < info->dlpi_phnum; ++k) {
        const ElfW(Phdr) *p = &info->dlpi_phdr[k];
        const uintptr_t start = info->dlpi_addr + p->p_vaddr;
        if (p->p_type == PT_LOAD && m->code >= start && m->code < start + p->p_memsz) mine = 1;
    }
    for (int k = 0; mine && k < info->dlpi_phnum; ++k)
        if (info->dlpi_phdr[k].p_type == PT_GNU_EH_FRAME) m->table = (const uint8_t *)(info->dlpi_addr + info->dlpi_phdr[k].p_vaddr);
    return mine;
}
static int32_t read_s32(const uint8_t *p) {
    int32_t v;
    memcpy(&v, p, sizeof v);
    return v;
}
static uint32_t compiled_size(uintptr_t at) {
    static Module m;
    if (!m.code) {
        m.code = (uintptr_t)stubs;
        dl_iterate_phdr(find_module, &m);
    }
    /* version 1, addresses relative to their place (1B), 32-bit count (03), table relative to its start (3B) */
    const uint8_t *t = m.table;
    if (!t || t[0] != 1 || t[1] != 0x1B || t[2] != 0x03 || t[3] != 0x3B) return 0;
    uint32_t lo = 0, hi = (uint32_t)read_s32(t + 8);
    const uint32_t count = hi;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if ((uintptr_t)t + (uintptr_t)(intptr_t)read_s32(t + 12 + 8u * mid) < at) lo = mid + 1u;
        else hi = mid;
    }
    if (lo == count || (uintptr_t)t + (uintptr_t)(intptr_t)read_s32(t + 12 + 8u * lo) != at) return 0;
    /* The frame description: length, distance to its CIE, start and size of the function. */
    const uint8_t *fde = (const uint8_t *)((uintptr_t)t + (uintptr_t)(intptr_t)read_s32(t + 16 + 8u * lo));
    if ((uintptr_t)(fde + 8) + (uintptr_t)(intptr_t)read_s32(fde + 8) != at) return 0;
    return (uint32_t)read_s32(fde + 12);
}
/* One step from read + execute to read + write + execute. Taking the right to execute away in between would need
 * another permission to get it back (SELinux execmod), which apps do not have. */
static int set_writable(uintptr_t page, size_t size, int on) {
    return mprotect((void *)page, size, PROT_READ | PROT_EXEC | (on ? PROT_WRITE : 0)) == 0;
}
static uintptr_t page_size(void) { return (uintptr_t)sysconf(_SC_PAGESIZE); }
static void new_code(uintptr_t at) { __builtin___clear_cache((char *)at, (char *)at + 8); }
#endif

/* Writes the first bytes of a compiled function in one piece, so that other threads see the old or the new ones. ARM64
 * needs one instruction for the jump, so a thread is before it or behind it. The five bytes of x86-64 can replace
 * several, and a thread between those would continue inside the jump: rare, and only in the Windows build for tests. */
static int write_entry(GuestFn fn, uint64_t bytes) {
    const uintptr_t at = (uintptr_t)fn, mask = page_size() - 1u, page = at & ~mask, end = (at + 8u + mask) & ~mask;
    if (!set_writable(page, end - page, 1)) return 0;
#if defined(__aarch64__)
    __atomic_store_n((uint32_t *)at, (uint32_t)bytes, __ATOMIC_SEQ_CST);
#else
    __atomic_store_n((uint64_t *)at, bytes, __ATOMIC_SEQ_CST);
#endif
    new_code(at);
    set_writable(page, end - page, 0);
    return 1;
}
static uint64_t read_entry(GuestFn fn) {
    uint64_t v = 0;
    memcpy(&v, (const void *)(uintptr_t)fn, ENTRY_BYTES == 4 ? 4 : 8);
    return v;
}
/* The bytes that make `fn` jump to a stub, or 0 when that is out of reach. `old` are its bytes now. */
static uint64_t entry_jump(GuestFn fn, GuestFn to, uint64_t old) {
    const int64_t distance = (int64_t)((intptr_t)(uintptr_t)to - (intptr_t)(uintptr_t)fn);
#if defined(__aarch64__)
    (void)old;
    if (distance < -0x8000000 || distance >= 0x8000000) return 0;
    return 0x14000000u | ((uint32_t)(distance >> 2) & 0x3FFFFFFu);
#else
    if (distance != (int32_t)distance || ((uintptr_t)fn & 7u)) return 0;
    return (old & 0xFFFFFF0000000000ull) | (uint64_t)(uint32_t)(int32_t)(distance - 5) << 8 | 0xE9u;
#endif
}

static void count_real_call(uint32_t from, uint32_t to) {
    for (uint32_t k = g_map.first_edge[from]; k < g_map.first_edge[from + 1u]; ++k)
        if (EDGES[k].to == to && EDGES[k].real < 0xFFF0u) ++EDGES[k].real;
}

/* The direct calls and jumps in the machine code at `at`, which belongs to `function`. Counts those to `only`, or with
 * only = -1 all of them in the map. Common sequences live in small functions of their own (LLVM's outliner); their
 * calls count for whoever jumps there. */
static uint32_t scan_calls(uint32_t function, int32_t only, uintptr_t at, uint32_t size, int depth) {
    uint32_t found = 0;
#if defined(__aarch64__)
    for (uint32_t k = 0; k + 4u <= size; k += 4) {
        const uint32_t w = *(const uint32_t *)(at + k);
        if ((w & 0x7C000000u) != 0x14000000u) continue;  /* b, bl */
        const uintptr_t to = at + k + (uintptr_t)(intptr_t)((int64_t)((uint64_t)w << 38) >> 36);
        if (to > at && to < at + size) continue;
        const int32_t callee = host_function_at(to);
        if (callee < 0 && !depth) {
            const uint32_t part = compiled_size(to);
            if (part && part <= 4096u) found += scan_calls(function, only, to, part, 1);
        }
#else
    (void)depth;
    for (uint32_t k = 0; k + 5u <= size; ++k) {  /* four bytes that hit the start of a function by chance do not occur */
        const uint8_t *p = (const uint8_t *)(at + k);
        int32_t distance;
        if (p[0] != 0xE8 && p[0] != 0xE9) continue;
        memcpy(&distance, p + 1, sizeof distance);
        const int32_t callee = host_function_at((uintptr_t)(p + 5) + (uintptr_t)(intptr_t)distance);
#endif
        if (callee < 0) continue;
        if (only < 0) count_real_call(function, (uint32_t)callee);
        else if (callee == only) ++found;
    }
    return found;
}

/* ==== Functions that may hold a copy ============================================================================= */

static Wrapper wrapper_of(uint32_t va) {
    for (size_t k = 0; k < sizeof k_wrapped / sizeof k_wrapped[0]; ++k)
        if (k_wrapped[k].va == va) return k_wrapped[k].fn;
    return NULL;
}

static int is_replaced(uint32_t va) {
    for (size_t k = 0; k < sizeof k_replaced / sizeof k_replaced[0]; ++k)
        if (k_replaced[k] == va) return 1;
    return 0;
}

/* Fills `real` in the edges of a function. Behind a wrapper the game's version cannot be found, so nothing is proved. */
static void count_calls(uint32_t function) {
    const uint32_t first = g_map.first_edge[function], end = g_map.first_edge[function + 1u];
    if (first == end || EDGES[first].real != UNKNOWN) return;
    for (uint32_t k = first; k < end; ++k) EDGES[k].real = 0;
    if (wrapper_of(va_of(function))) return;
    const uintptr_t at = (uintptr_t)g_fn_table_ff13[function].fn;
    scan_calls(function, -1, at, compiled_size(at), 0);
}

static int looks_like_function(uint32_t function) {
    const uint32_t va = va_of(function);
    if (va % 16u) return 0;
    return M32(va) << 8 == 0xEC8B5500u || g_map.first_caller[function] < g_map.first_caller[function + 1u];  /* push ebp; mov ebp, esp */
}

/* discover.py also took numbers for functions that only look like an address in .text, for example "ace" = 00656361.
 * Nothing calls those. They show when they start in the middle of an instruction of a proper function. */
static int is_data(uint32_t function) {
    const uint32_t va = va_of(function);
    if (g_map.data[function]) return g_map.data[function] == 2;
    g_map.data[function] = 1;
    if (va % 16u == 0) return 0;
    for (uint32_t f = function, tries = 0; f-- > 0 && tries < 512u; ++tries) {
        if (!looks_like_function(f)) continue;
        for (uint32_t k = g_map.first_range[f]; k < g_map.first_range[f + 1u]; ++k) {
            if (va < RANGES[k].lo || va >= RANGES[k].hi) continue;
            uint32_t at = RANGES[k].lo;
            X86Insn in;
            while (at < va && x86_decode(at, TEXT_END - at, &in) == X86_OK) at = in.op.next;
            if (at > va) g_map.data[function] = 2;
            return at > va;
        }
        if (va_of(f) + 0x10000u < va) break;
    }
    return 0;
}

/* How many calls the compiler may have replaced by a copy. */
static uint32_t possible_copies(const Edge *e) {
    count_calls(e->from);
    return e->real < e->sites ? (uint32_t)(e->sites - e->real) : 0u;
}

/* Functions whose machine code may hold a call of `target` or a copy of it: its callers, and everything that may hold a
 * copy of one of those. */
static int find_holders(uint32_t target, Group *g) {
    group_clear(g);
    for (uint32_t k = g_map.first_caller[target]; k < g_map.first_caller[target + 1u]; ++k) {
        const uint32_t from = EDGES[g_map.callers[k]].from;
        if (!is_data(from) && !is_replaced(va_of(from)) && !group_add(g, from)) return 0;
    }
    for (uint32_t j = 0; j < g->count; ++j) {
        const uint32_t f = g->function[j];
        for (uint32_t k = g_map.first_caller[f]; k < g_map.first_caller[f + 1u]; ++k) {
            const Edge *e = &EDGES[g_map.callers[k]];
            if (!group_has(g, e->from) && !is_data(e->from) && !is_replaced(va_of(e->from)) && possible_copies(e) && !group_add(g, e->from)) return 0;
        }
    }
    return 1;
}

typedef struct { const Group *holders; uint32_t target, steps, depth; uint32_t path[64]; } Count;

/* Calls of the target that `function` would hold if every possible copy in it was one. */
static uint64_t most_calls(Count *n, uint32_t function) {
    uint64_t calls = 0;
    if (++n->steps > MAX_STEPS || n->depth == 64u) return 1u << 30;
    n->path[n->depth++] = function;
    for (uint32_t k = g_map.first_edge[function]; k < g_map.first_edge[function + 1u] && calls < 1u << 30; ++k) {
        const Edge *e = &EDGES[k];
        if (e->to == n->target) {
            calls += e->sites;
            continue;
        }
        const uint32_t copies = possible_copies(e);
        if (!copies || !group_has(n->holders, e->to)) continue;
        int open = 0;
        for (uint32_t j = 0; j < n->depth; ++j) open |= n->path[j] == e->to;
        if (!open) calls += copies * most_calls(n, e->to);
    }
    --n->depth;
    return calls;
}
static uint32_t real_calls(uint32_t from, uint32_t to) {
    const uintptr_t at = (uintptr_t)g_fn_table_ff13[from].fn;
    return wrapper_of(va_of(from)) ? 0 : scan_calls(from, (int32_t)to, at, compiled_size(at), 0);
}

/* ==== Entries and their programs ================================================================================= */

/* A function that runs, or once ran, through the interpreter. A slot is never given back: a thread may be on its way. */
typedef struct {
    uint32_t function;
    Wrapper wrap;
    uint64_t entry;          /* first bytes of the compiled function */
    const X86Prog *program;  /* what runs now */
    X86Prog *plain;          /* the original code */
    X86Prog *old;            /* replaced programs somebody may still be running */
    uint32_t users;          /* activations right now, of all threads */
    uint32_t sets;           /* sets that need the slot. The entry jumps here while there is one */
} Slot;

static Slot g_slots[STUBS / 2];
static uint32_t g_slot_count;

/* Every changed function starts here. Stub 2n is the entry of slot n, stub 2n + 1 what its wrapper gets as `original`. */
static void enter(CPU *c, uint32_t stub) {
    Slot *s = &g_slots[stub >> 1];
    if (s->wrap && !(stub & 1u)) {
        s->wrap(c, stub_at(stub | 1u));
        return;
    }
    __atomic_add_fetch(&s->users, 1u, __ATOMIC_SEQ_CST);
    x86_run(__atomic_load_n(&s->program, __ATOMIC_SEQ_CST), c);
    __atomic_sub_fetch(&s->users, 1u, __ATOMIC_SEQ_CST);
}

static Slot *slot_of(uint32_t function) {
    for (uint32_t k = 0; k < g_slot_count; ++k)
        if (g_slots[k].function == function) return &g_slots[k];
    return NULL;
}

static void set_old(Slot *s, const X86Prog *p) {
    X86Prog *was = (X86Prog *)(uintptr_t)p;  /* the slot owns it, `program` only looks at it */
    was->next = s->old;
    s->old = was;
}

static void set_program(Slot *s, const X86Prog *p) {
    const X86Prog *was = s->program;
    if (was == p) return;
    __atomic_store_n(&s->program, p, __ATOMIC_SEQ_CST);
    if (was && was != s->plain) set_old(s, was);
    if (__atomic_load_n(&s->users, __ATOMIC_SEQ_CST)) return;  /* freed at a later change */
    while (s->old) {
        X86Prog *next = s->old->next;
        x86_prog_free(s->old);
        s->old = next;
    }
}

/* ==== Sets of changes ============================================================================================ */

typedef struct {
    uint32_t id;
    RtModsCode *code;
    RtModsCave *cave;
    int codes, caves;
    uint32_t *functions;  /* that run through the interpreter because of this set */
    uint32_t count;
} Set;

static Set g_sets[MAX_SETS];
static uint32_t g_set_count;
static uint32_t g_generation;  /* of the bytes in guest memory */
static rt_mutex_t g_lock;      /* the sets and g_extra */
static int g_lock_ready;

static void new_lock(void) {
    if (g_lock_ready) return;
    rt_mutex_init(&g_lock);
    g_lock_ready = 1;
}

static int overlap(uint32_t a, uint32_t a_size, uint32_t b, uint32_t b_size) { return a < b + b_size && b < a + a_size; }

static int refuse(char *why, size_t why_size, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static int refuse(char *why, size_t why_size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(why, why_size, fmt, ap);
    va_end(ap);
    return 0;
}

static uint32_t env_room(uint32_t va) {
    if (in_text(va)) return TEXT_END - va;
    for (uint32_t k = 0; k < g_set_count; ++k)
        for (int j = 0; j < g_sets[k].caves; ++j) {
            const RtModsCave *v = &g_sets[k].cave[j];
            if (va >= v->va && va < v->va + v->size) return v->va + v->size - va;
        }
    return 0;
}
static GuestFn env_compiled(uint32_t va) {
    const int32_t f = in_text(va) ? function_at(va) : -1;
    return f < 0 ? NULL : g_fn_table_ff13[f].fn;
}
static int env_inside(uint32_t owner, uint32_t va) {
    const int32_t f = function_at(owner);
    return f >= 0 && holds((uint32_t)f, va, 1);
}
static const uint32_t *env_switch_targets(uint32_t va, uint32_t *count) {
    uint32_t lo = 0, hi = g_map.switches.count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        if (SWITCHES[mid].at < va) lo = mid + 1u;
        else hi = mid;
    }
    if (lo == g_map.switches.count || SWITCHES[lo].at != va) {
        *count = 0;
        return NULL;
    }
    *count = SWITCHES[lo].count;
    return TARGETS + SWITCHES[lo].first;
}
static int env_changed(uint32_t va, uint32_t size) {
    for (uint32_t k = 0; k < g_set_count; ++k) {
        const Set *s = &g_sets[k];
        for (int j = 0; j < s->codes; ++j)
            if (overlap(va, size, s->code[j].va, s->code[j].size)) return 1;
        for (int j = 0; j < s->caves; ++j)
            if (overlap(va, size, s->cave[j].va, s->cave[j].size)) return 1;
    }
    return 0;
}
static void env_original(uint32_t va, uint8_t bytes[X86_ORIGINAL]) {
    memcpy(bytes, MEM + va, X86_ORIGINAL);
    for (uint32_t k = 0; k < g_set_count; ++k)
        for (int j = 0; j < g_sets[k].codes; ++j) {
            const RtModsCode *line = &g_sets[k].code[j];
            for (uint32_t i = 0; i < X86_ORIGINAL; ++i)
                if (va + i - line->va < line->size) bytes[i] = line->orig[va + i - line->va];
        }
}
static const X86Prog *env_program_at(uint32_t owner, uint32_t va);
static const X86Env k_env = { env_room, env_compiled, env_inside, env_switch_targets, env_changed, env_original, env_program_at };

/* Programs for jumps nobody could foresee, such as a switch in a cave. Few, and never freed. */
typedef struct Extra {
    struct Extra *next;
    uint32_t generation;
    X86Prog *program;
} Extra;
static Extra *g_extra;

static const X86Prog *env_program_at(uint32_t owner, uint32_t va) {
    char why[200];
    X86Prog *p = NULL;
    rt_mutex_lock(&g_lock);
    for (const Extra *e = g_extra; e && !p; e = e->next)
        if (e->generation == g_generation && e->program->owner == owner && x86_prog_find(e->program, va) >= 0) p = e->program;
    if (!p && env_room(va)) {
        Extra *e = malloc(sizeof *e);
        p = e ? x86_prog_build(owner, va, &k_env, why, sizeof why) : NULL;
        if (p) {
            x86_prog_seal(p);
            *e = (Extra){ g_extra, g_generation, p };
            g_extra = e;
        } else {
            free(e);
            rt_log("[mods] cannot go on at 0x%08X: %s", va, e ? why : "out of memory");
        }
    }
    rt_mutex_unlock(&g_lock);
    return p;
}

int rt_mods_code_call(CPU *c, uint32_t va) {
    if (va < RT_MODS_CAVE_BASE || va >= RT_MODS_CAVE_END || !g_lock_ready) return 0;
    const X86Prog *p = env_program_at(0, va);
    if (!p) return 0;
    if (p->entry != va) {  /* found inside a program that starts elsewhere */
        X86Prog here = *p;
        here.start = (uint32_t)x86_prog_find(p, va);
        x86_run(&here, c);
    } else {
        x86_run(p, c);
    }
    return 1;
}

/* ==== Registers the compiled code does not hand over ============================================================= */

#define VOLATILE_GPR (X86_GPR_BITS(0) | X86_GPR_BITS(1) | X86_GPR_BITS(2))
#define VOLATILE     (VOLATILE_GPR | 0xFF000000u)

/* The plan of the compiled code knows whole registers: when a part counts, all of it is there. */
static uint32_t whole(uint32_t mask) {
    for (int k = 0; k < 3; ++k)
        if (mask & X86_GPR_BITS(k)) mask |= X86_GPR_BITS(k);
    return mask;
}

enum { MAX_NEXT = 1100 };
static int is_call(const X86Insn *in) { return in->flow == X86_CALL || in->flow == X86_CALL_PTR; }
/* A call that stays inside the program: its successor is its target. */
static int is_inner_call(const X86Prog *p, uint32_t k) {
    uint32_t next[2];
    return p->insns[k].flow == X86_CALL && x86_prog_next(p, k, next, 2) == 1 && next[0] != k + 1u;
}

/* What the original code reads from here on before writing it. A compiled caller stores these before a call, and a
 * compiled function before it returns. Values that only pass through to another function are left out. */
static uint32_t *find_live(const X86Prog *p) {
    uint32_t *live = calloc(p->count, sizeof *live), *next = malloc(MAX_NEXT * sizeof *next);
    int more = live && next;
    if (!more) {
        free(live);
        live = NULL;
    }
    while (more) {
        more = 0;
        for (uint32_t k = p->count; k-- > 0;) {
            const uint32_t n = x86_prog_next(p, k, next, MAX_NEXT);
            uint32_t out = 0;
            for (uint32_t j = 0; j < n; ++j) out |= live[next[j]];
            if (is_call(&p->insns[k])) out &= ~VOLATILE;
            const uint32_t in = p->insns[k].reads | (out & ~p->insns[k].writes);
            more |= in != live[k];
            live[k] = in;
        }
    }
    free(next);
    return live;
}

/* Refuses a program that uses a register nobody gave a value. `plain` is the original code. */
static int check_registers(const X86Prog *plain, const X86Prog *now, char *why, size_t why_size) {
    static const char *const k_names[4] = { "eax", "ecx", "edx", "an xmm register" };
    uint32_t *live = find_live(plain), *valid = malloc(now->count * sizeof *valid), *next = malloc(MAX_NEXT * sizeof *next);
    uint8_t *reached = calloc(now->count, 1);
    int ok = live && valid && next && reached, more = ok;
    if (!ok) refuse(why, why_size, "out of memory");
    for (uint32_t k = 0; ok && k < now->count; ++k) valid[k] = ~0u;
    if (ok) {
        reached[now->start] = 1;
        valid[now->start] = ~VOLATILE | whole(live[plain->start]);
    }
    while (more) {
        more = 0;
        for (uint32_t k = 0; k < now->count; ++k) {
            const X86Insn *in = &now->insns[k];
            if (!reached[k]) continue;
            uint32_t out = valid[k] | in->writes, n = x86_prog_next(now, k, next, MAX_NEXT);
            if (is_call(in) && !is_inner_call(now, k)) {
                const int32_t back = env_changed(in->op.va, in->size) ? -1 : x86_prog_find(plain, in->op.next);
                out = ~VOLATILE | (back < 0 ? 0u : whole(live[back]));
            }
            if (in->flow == X86_RETURN)  /* perhaps from a subroutine of the mod */
                for (uint32_t j = 0; j < now->count && n < MAX_NEXT; ++j)
                    if (is_inner_call(now, j)) next[n++] = j + 1u;
            for (uint32_t j = 0; j < n; ++j) {
                const uint32_t both = valid[next[j]] & out;
                if (reached[next[j]] && both == valid[next[j]]) continue;
                valid[next[j]] = both;
                reached[next[j]] = 1;
                more = 1;
            }
        }
    }
    for (uint32_t k = 0; ok && k < now->count; ++k) {
        const uint32_t bad = reached[k] ? now->insns[k].reads & ~valid[k] & VOLATILE : 0;
        if (!bad) continue;
        const int which = bad & X86_GPR_BITS(0) ? 0 : bad & X86_GPR_BITS(1) ? 1 : bad & X86_GPR_BITS(2) ? 2 : 3;
        ok = refuse(why, why_size, "0x%08X uses %s, which the converted code does not keep there", now->ops[k].va, k_names[which]);
    }
    free(live);
    free(valid);
    free(next);
    free(reached);
    return ok;
}

/* The compiler also learned from the original that a function never writes memory, or never touches it, and lets its
 * callers keep values across the call. 1 when the change breaks such a promise. */
static int breaks_promise(const X86Prog *plain, const X86Prog *now) {
    int wrote = 0, read = 0, writes = 0, reads = 0;
    for (uint32_t k = 0; k < plain->count; ++k) {
        wrote |= plain->insns[k].stores || is_call(&plain->insns[k]);
        read |= plain->insns[k].loads;
    }
    for (uint32_t k = 0; k < now->count; ++k) {
        writes |= now->insns[k].stores || is_call(&now->insns[k]);
        reads |= now->insns[k].loads;
    }
    return !wrote && (writes || (reads && !read));
}

/* ==== Switching ================================================================================================== */

/* `function` and everything that may hold a copy of it. `all`: also those that hold real calls only. */
static int run_with_copies(uint32_t function, int all, char *why, size_t why_size) {
    const uint32_t va = va_of(function);
    if (!group_add(&g_run, function) || !find_holders(function, &g_holders))
        return refuse(why, why_size, "0x%08X is used in too many places", va);
    for (uint32_t k = 0; k < g_holders.count; ++k) {
        const uint32_t holder = g_holders.function[k];
        Count n = { .holders = &g_holders, .target = function };
        if (holder != function && (all || real_calls(holder, function) < most_calls(&n, holder)) && !group_add(&g_run, holder))
            return refuse(why, why_size, "0x%08X is used in too many places", va);
    }
    for (size_t k = 0; k < sizeof k_called_by_port / sizeof k_called_by_port[0]; ++k) {
        const int32_t f = function_at(k_called_by_port[k]);
        if (f >= 0 && ((uint32_t)f == function || group_has(&g_holders, (uint32_t)f)))
            return refuse(why, why_size, "0x%08X is part of 0x%08X, which the port calls itself", va, k_called_by_port[k]);
    }
    if (g_run.count > MAX_SET_FUNCTIONS) return refuse(why, why_size, "0x%08X is used in too many places", va);
    return 1;
}

/* Functions whose code uses the constant at `va`. */
static int run_readers(uint32_t va, uint32_t size, char *why, size_t why_size) {
    int found = 0;
    for (uint32_t at = TEXT_START; at + 4u <= TEXT_END; ++at) {
        if (M32(at) - (va - 15u) >= size + 15u) continue;  /* a read of up to 16 bytes that touches the constant */
        for (uint32_t f = 0; f < g_map.count; ++f) {
            if (!holds(f, at, 4) || is_data(f)) continue;
            found = 1;
            if (!run_with_copies(f, 0, why, why_size)) return refuse(why, why_size, "the constant at 0x%08X is used in too many places", va);
        }
    }
    return found || refuse(why, why_size, "no code uses the constant at 0x%08X directly", va);
}

/* Whether the current thread is inside `function`: then the function would go on with its compiled code, forever when it
 * is a main loop. Follows the frame pointers, which nearly all of the game's functions keep. */
static int is_running(uint32_t function) {
    const GuestThread *gt = rt_current_thread();
    if (!gt || !rt_mem_is_valid_ptr(gt->cpu.r[4], 4)) return 0;
    if (holds(function, M32(gt->cpu.r[4]) - 1u, 1)) return 1;
    uint32_t frame = gt->cpu.r[5];
    for (int depth = 0; depth < 1024 && frame >= gt->cpu.r[4] && frame < gt->stack_top && rt_mem_is_valid_ptr(frame, 8); ++depth) {
        if (holds(function, M32(frame + 4u) - 1u, 1)) return 1;
        if (M32(frame) <= frame) break;
        frame = M32(frame);
    }
    return 0;
}

static int check_function(uint32_t function, char *why, size_t why_size) {
    const uint32_t va = va_of(function);
    if (is_replaced(va)) return refuse(why, why_size, "0x%08X is replaced by code of the port", va);
    for (size_t k = 0; g_rt_wide.on && k < sizeof k_wide_sites / sizeof k_wide_sites[0]; ++k)
        if (holds(function, k_wide_sites[k], 1)) return refuse(why, why_size, "0x%08X is adapted to the wide screen; it works with 16:9 only", va);
    if (is_running(function)) return refuse(why, why_size, "0x%08X is running all the time; it can only change before the game starts", va);
    return 1;
}

/* A slot with the original code decoded. `analysed`: the details stay, for check_registers(). */
static Slot *need_slot(uint32_t function, int analysed, char *why, size_t why_size) {
    const uint32_t va = va_of(function);
    Slot *s = slot_of(function);
    if (s && (!analysed || s->plain->insns)) return s;
    X86Prog *plain = x86_prog_build(va, va, &k_env, why, why_size);
    if (!plain) return NULL;
    if (!analysed) x86_prog_seal(plain);
    if (s) {
        if (s->program == s->plain) __atomic_store_n(&s->program, plain, __ATOMIC_SEQ_CST);
        set_old(s, s->plain);
        s->plain = plain;
        return s;
    }
    const GuestFn fn = g_fn_table_ff13[function].fn;
    const uint64_t entry = read_entry(fn);
    const int32_t first = host_position((uintptr_t)fn);
    const char *reason = NULL;
    if (g_slot_count == STUBS / 2) reason = "no room for more changed functions";
    else if (first < 0 || ((uint32_t)first + 1u < g_map.count && g_map.host[first + 1].at == (uintptr_t)fn))
        reason = "the compiler merged it with another function";
    else if (!entry_jump(fn, stub_at(g_slot_count * 2u), entry)) reason = "its compiled code is out of reach";
    if (reason) {
        x86_prog_free(plain);
        refuse(why, why_size, "0x%08X cannot be changed: %s", va, reason);
        return NULL;
    }
    s = &g_slots[g_slot_count++];
    *s = (Slot){ .function = function, .wrap = wrapper_of(va), .entry = entry, .program = plain, .plain = plain };
    return s;
}

static int has_changes(uint32_t function) {
    for (uint32_t k = g_map.first_range[function]; k < g_map.first_range[function + 1u]; ++k)
        if (env_changed(RANGES[k].lo, RANGES[k].hi - RANGES[k].lo)) return 1;
    return 0;
}

static int check_lines(const RtModsCode *code, int codes, const RtModsCave *cave, int caves, char *why, size_t why_size) {
    if (codes < 0 || caves < 0 || (codes && !code) || (caves && !cave)) return refuse(why, why_size, "nothing to change");
    for (int k = 0; k < codes; ++k) {
        const uint32_t va = code[k].va, size = code[k].size;
        if (!size || size > 0x10000u || !code[k].orig || !code[k].bytes) return refuse(why, why_size, "a change without bytes");
        const int text = in_text(va) && size <= TEXT_END - va, constant = va >= CONST_START && va < CONST_END && size <= CONST_END - va;
        if (!text && !constant) return refuse(why, why_size, "0x%08X is no code of the game", va);
        if (env_changed(va, size)) return refuse(why, why_size, "0x%08X is already changed by another feature", va);
        for (int j = 0; j < k; ++j)
            if (overlap(va, size, code[j].va, code[j].size)) return refuse(why, why_size, "0x%08X is changed twice", va);
        if (memcmp(MEM + va, code[k].orig, size)) return refuse(why, why_size, "the game has other bytes at 0x%08X", va);
    }
    for (int k = 0; k < caves; ++k) {
        const uint32_t va = cave[k].va, size = cave[k].size;
        if (!size || size > CAVE_MAX || !cave[k].bytes || va < RT_MODS_CAVE_BASE || va >= RT_MODS_CAVE_END || size > RT_MODS_CAVE_END - va)
            return refuse(why, why_size, "new code at 0x%08X does not fit", va);
        if (env_changed(va, size)) return refuse(why, why_size, "the new code at 0x%08X overlaps that of another feature", va);
        for (int j = 0; j < k; ++j)
            if (overlap(va, size, cave[j].va, cave[j].size)) return refuse(why, why_size, "the new code at 0x%08X overlaps itself", va);
    }
    return 1;
}

static uint8_t *copy_bytes(const uint8_t *bytes, uint32_t size) {
    uint8_t *copy = malloc(size);
    if (copy) memcpy(copy, bytes, size);
    return copy;
}

static void free_set(Set *s) {
    for (int k = 0; k < s->codes; ++k) {
        free((void *)(uintptr_t)s->code[k].orig);
        free((void *)(uintptr_t)s->code[k].bytes);
    }
    for (int k = 0; k < s->caves; ++k) free((void *)(uintptr_t)s->cave[k].bytes);
    free(s->code);
    free(s->cave);
    free(s->functions);
    memset(s, 0, sizeof *s);
}

static int copy_set(Set *s, uint32_t id, const RtModsCode *code, int codes, const RtModsCave *cave, int caves) {
    memset(s, 0, sizeof *s);
    s->id = id;
    s->code = calloc((size_t)codes + 1u, sizeof *s->code);
    s->cave = calloc((size_t)caves + 1u, sizeof *s->cave);
    s->functions = calloc(MAX_SET_FUNCTIONS, sizeof *s->functions);
    int ok = s->code && s->cave && s->functions;
    for (; ok && s->codes < codes; ++s->codes) {
        RtModsCode *to = &s->code[s->codes];
        const RtModsCode *from = &code[s->codes];
        *to = (RtModsCode){ from->va, copy_bytes(from->orig, from->size), copy_bytes(from->bytes, from->size), from->size };
        ok = to->orig && to->bytes;
    }
    for (; ok && s->caves < caves; ++s->caves) {
        RtModsCave *to = &s->cave[s->caves];
        *to = (RtModsCave){ cave[s->caves].va, copy_bytes(cave[s->caves].bytes, cave[s->caves].size), cave[s->caves].size };
        ok = to->bytes != NULL;
    }
    if (!ok) free_set(s);
    return ok;
}

static void write_code(const Set *s, int original) {
    for (int k = 0; k < s->codes; ++k) memcpy(MEM + s->code[k].va, original ? s->code[k].orig : s->code[k].bytes, s->code[k].size);
    ++g_generation;
}

/* Takes a set out of the list. The guest memory and the entries are the caller's business. */
static void drop_set(uint32_t at) {
    free_set(&g_sets[at]);
    g_sets[at] = g_sets[--g_set_count];
    memset(&g_sets[g_set_count], 0, sizeof g_sets[0]);
}

/* A start nothing calls, behind the first byte of the change: whoever wrote the change knew nothing of it, and new code
 * would begin in the middle of an instruction there. */
static int starts_inside(uint32_t function, const RtModsCode *line) {
    const uint32_t behind = va_of(function) - line->va;
    return behind && behind < line->size && g_map.first_caller[function] == g_map.first_caller[function + 1u];
}

/* Which functions have to run through the interpreter, before any byte is changed. */
static int collect_functions(const RtModsCode *code, int codes, char *why, size_t why_size) {
    group_clear(&g_run);
    for (int k = 0; k < codes; ++k) {
        int found = 0;
        if (!in_text(code[k].va)) {
            if (!run_readers(code[k].va, code[k].size, why, why_size)) return 0;
            continue;
        }
        for (uint32_t f = 0; f < g_map.count; ++f) {
            if (!holds(f, code[k].va, code[k].size) || is_data(f) || starts_inside(f, &code[k])) continue;
            found = 1;
            if (!run_with_copies(f, 0, why, why_size) || !need_slot(f, 1, why, why_size)) return 0;
        }
        if (!found) return refuse(why, why_size, "0x%08X belongs to no function of the game", code[k].va);
    }
    return 1;
}

/* Decodes the changed functions. `built` gets one program for each function in g_run, NULL for those that keep theirs. */
static int build_programs(X86Prog **built, char *why, size_t why_size) {
    const uint32_t changed = g_run.count;
    for (uint32_t k = 0; k < changed; ++k) {
        const uint32_t f = g_run.function[k];
        if (!has_changes(f)) continue;
        const Slot *s = need_slot(f, 1, why, why_size);
        if (!s) return 0;
        built[k] = x86_prog_build(va_of(f), va_of(f), &k_env, why, why_size);
        if (!built[k] || !check_registers(s->plain, built[k], why, why_size)) return 0;
        if (breaks_promise(s->plain, built[k]) && !run_with_copies(f, 1, why, why_size)) return 0;
    }
    for (uint32_t k = 0; k < g_run.count; ++k)
        if (!need_slot(g_run.function[k], 0, why, why_size) || !check_function(g_run.function[k], why, why_size)) return 0;
    return 1;
}

static void release_function(uint32_t function) {
    Slot *s = slot_of(function);
    if (!s || !s->sets) return;
    if (--s->sets) return;
    write_entry(g_fn_table_ff13[function].fn, s->entry);
    set_program(s, s->plain);
}

/* Points the entries at the interpreter. The programs are in place before the first entry changes. */
static int publish(Set *set, X86Prog **built) {
    for (uint32_t k = 0; k < g_run.count; ++k) {
        Slot *s = slot_of(g_run.function[k]);
        if (built[k]) x86_prog_seal(built[k]);
        if (built[k]) set_program(s, built[k]);
        else if (!s->sets) set_program(s, s->plain);
        built[k] = NULL;
    }
    for (uint32_t k = 0; k < g_run.count; ++k) {
        Slot *s = slot_of(g_run.function[k]);
        const GuestFn fn = g_fn_table_ff13[s->function].fn;
        if (!s->sets && !write_entry(fn, entry_jump(fn, stub_at((uint32_t)(s - g_slots) * 2u), s->entry))) return 0;
        ++s->sets;
        set->functions[set->count++] = s->function;
    }
    return 1;
}

static void disable_at(uint32_t at) {
    Set *set = &g_sets[at];
    const uint32_t count = set->count;
    uint32_t functions[MAX_SET_FUNCTIONS];
    memcpy(functions, set->functions, count * sizeof functions[0]);
    write_code(set, 1);
    drop_set(at);
    for (uint32_t k = 0; k < count; ++k) {
        release_function(functions[k]);
        Slot *s = slot_of(functions[k]);
        if (!s->sets || s->program == s->plain) continue;
        /* Another set still changes something here. */
        char why[200] = "";
        X86Prog *p = has_changes(functions[k]) ? x86_prog_build(va_of(functions[k]), va_of(functions[k]), &k_env, why, sizeof why) : NULL;
        if (p) x86_prog_seal(p);
        if (why[0]) rt_log("[mods] 0x%08X keeps a change that was switched off: %s", va_of(functions[k]), why);
        else set_program(s, p ? p : s->plain);
    }
}

int rt_mods_code_enable(uint32_t id, const RtModsCode *code, int codes, const RtModsCave *cave, int caves, char *why, size_t why_size) {
    char spare[4];
    X86Prog *built[MAX_SET_FUNCTIONS] = { NULL };
    if (!why || !why_size) {
        why = spare;
        why_size = sizeof spare;
    }
    why[0] = '\0';
    if (!rt_mods_code_prepare()) return refuse(why, why_size, "the game's code is not there yet, or memory is short");
    for (uint32_t k = 0; k < g_set_count; ++k)
        if (g_sets[k].id == id) return refuse(why, why_size, "it is on already");
    if (g_set_count == MAX_SETS) return refuse(why, why_size, "too many features are on");
    rt_mutex_lock(&g_lock);
    const uint32_t slots = g_slot_count;
    int published = 0;
    int ok = check_lines(code, codes, cave, caves, why, why_size) && collect_functions(code, codes, why, why_size);
    for (int k = 0; ok && k < caves; ++k)
        if (!rt_mem_commit(cave[k].va, cave[k].size)) ok = refuse(why, why_size, "no memory for the new code");
    if (ok && !copy_set(&g_sets[g_set_count], id, code, codes, cave, caves)) ok = refuse(why, why_size, "out of memory");
    if (ok) {
        const uint32_t at = g_set_count++;
        for (int k = 0; k < caves; ++k) memcpy(MEM + cave[k].va, cave[k].bytes, cave[k].size);
        write_code(&g_sets[at], 0);
        ok = build_programs(built, why, why_size);
        if (!ok) {
            write_code(&g_sets[at], 1);
            drop_set(at);
        } else if (published = 1, !publish(&g_sets[at], built)) {
            disable_at(at);
            ok = refuse(why, why_size, "the system does not let the app change its own code");
        }
    }
    if (!ok && !published)
        while (g_slot_count > slots) x86_prog_free(g_slots[--g_slot_count].plain);  /* nobody was sent there yet */
    rt_mutex_unlock(&g_lock);
    for (uint32_t k = 0; k < MAX_SET_FUNCTIONS; ++k) x86_prog_free(built[k]);
    if (ok && codes) LOG("[mods] change %u: %u function(s) run through the interpreter, the first is 0x%08X", id, g_run.count, va_of(g_run.function[0]));
    return ok;
}

void rt_mods_code_disable(uint32_t id) {
    if (!g_lock_ready) return;
    rt_mutex_lock(&g_lock);
    for (uint32_t k = 0; k < g_set_count; ++k) {
        if (g_sets[k].id != id) continue;
        disable_at(k);
        break;
    }
    rt_mutex_unlock(&g_lock);
}
