#pragma once
#include "x86.h"

typedef struct {
    uint32_t addr;
    GuestFn fn;
} FnEntry;

typedef struct {
    const char *name;
    const FnEntry *table;
    unsigned count;
} FnModule;

extern const FnEntry g_fn_table_ff13[];
extern const unsigned g_fn_count_ff13;
