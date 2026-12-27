/* An x86-32 interpreter for the few functions a mod changes.
 *
 * The game's code runs as compiled C, so bytes a trainer writes over x86 code change nothing. rt_mods_code.c therefore
 * runs the functions it changes through this interpreter. It works on the CPU struct and the guest memory of the
 * compiled code and keeps the same conventions at entry and exit (tools/recomp/lift_core.py), so a function does not
 * notice whether its caller or a function it calls is compiled or interpreted.
 *
 * Code is decoded once, before a mod is switched on. An instruction this file does not know is found there and not
 * while the game runs. What runs later is the decoded form: another thread never sees a half written instruction. */
#pragma once

#include "x86.h"

/* Registers an instruction uses, one bit per part: 0..7 the low byte of eax ecx edx ebx esp ebp esi edi, 8..15 their
 * second byte, 16..23 their upper half, 24..31 xmm0..7. */
#define X86_GPR_BITS(k) (0x010101u << (k))
#define X86_XMM_BIT(k)  (0x1000000u << (k))

typedef struct {
    uint16_t op;                       /* handler, see OPS in rt_mods_x86.c */
    uint8_t  a, b;                     /* registers: byte offset into r[] for integers, number for xmm and mmx */
    uint8_t  base, index, shift, seg;  /* address: r[base] + (r[index] << shift) + r[seg] + disp */
    uint32_t disp;
    uint32_t imm;
    uint32_t va;                       /* of the instruction */
    uint32_t next;                     /* of the instruction behind it */
    union {
        uint32_t target;               /* inside the program: guest address while building, then index into ops */
        GuestFn  fn;                   /* a compiled function */
    } to;
} X86Op;

/* Where execution goes after an instruction. */
enum { X86_NEXT, X86_JUMP, X86_BRANCH, X86_CALL, X86_RETURN, X86_JUMP_PTR, X86_CALL_PTR, X86_STOP };

typedef struct {
    X86Op    op;
    uint8_t  size;
    uint8_t  flow;           /* X86_NEXT ... */
    uint8_t  stores;         /* writes guest memory other than by push and call */
    uint8_t  loads;          /* reads guest memory other than by pop and ret */
    uint8_t  table;          /* X86_JUMP_PTR through [index * 4 + op.disp], as compilers write switch */
    uint8_t  original;       /* decoded from X86Env.original */
    uint32_t reads, writes;  /* register parts whose value it uses, and parts it replaces. Saving with push does not count */
    uint32_t target;         /* X86_JUMP, X86_BRANCH, X86_CALL */
} X86Insn;

enum {
    X86_OK,
    X86_JUNK,     /* no compiler and no trainer writes this into a 32-bit program: not code */
    X86_UNKNOWN   /* an instruction, but this file cannot run it */
};
/* Decodes the instruction at `va`, of which `room` bytes may be read. */
int x86_decode(uint32_t va, uint32_t room, X86Insn *out);

typedef struct X86Prog X86Prog;
enum { X86_ORIGINAL = 32 };

/* What the builder and the running program ask about the rest of the game. `owner` is the start of the function a
 * program belongs to. */
typedef struct {
    /* Bytes of code that may be read from `va` on, 0 when there is no code. */
    uint32_t (*room)(uint32_t va);
    /* The compiled function that starts at `va`, or NULL. */
    GuestFn (*compiled)(uint32_t va);
    /* 1 when `va` belongs to the function `owner`: a jump there stays inside the program. */
    int (*inside)(uint32_t owner, uint32_t va);
    /* Targets of the switch jump at `va`, or NULL. */
    const uint32_t *(*switch_targets)(uint32_t va, uint32_t *count);
    /* 1 when a mod wrote any of these bytes. */
    int (*changed)(uint32_t va, uint32_t size);
    /* The bytes at `va` as the game had them. */
    void (*original)(uint32_t va, uint8_t bytes[X86_ORIGINAL]);
    /* At run time: a program that contains `va`, for a jump the builder could not follow. NULL when there is none. */
    const X86Prog *(*program_at)(uint32_t owner, uint32_t va);
} X86Env;

struct X86Prog {
    X86Op    *ops;
    uint32_t  count;
    uint32_t  start;        /* index of the first instruction to run */
    uint32_t  entry;        /* its guest address */
    uint32_t  owner;
    uint32_t *slots;        /* hash table guest address -> index + 1 */
    uint32_t  slot_mask;
    const X86Env *env;
    X86Insn  *insns;        /* one per op, until x86_prog_seal() */
    X86Prog  *next;         /* list of the owner */
};

/* Decodes everything reachable from `entry`. NULL with the reason in `why` when something there cannot run. */
X86Prog *x86_prog_build(uint32_t owner, uint32_t entry, const X86Env *env, char *why, size_t why_size);
void x86_prog_seal(X86Prog *p);
void x86_prog_free(X86Prog *p);
/* Index of the instruction at `va`, or -1. */
int32_t x86_prog_find(const X86Prog *p, uint32_t va);
/* Instructions that may run after the one at `index`, as far as the program knows. Returns how many, at most `room`. */
uint32_t x86_prog_next(const X86Prog *p, uint32_t index, uint32_t *next, uint32_t room);

/* Runs the function until it returns. c->r[4] points at the return address, as at the start of a compiled function. */
void x86_run(const X86Prog *p, CPU *c);
