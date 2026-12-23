/* Guest 4 GiB contiguous virtual memory window, heap allocator, and VirtualAlloc manager.
 *
 * On Windows x64: reserves a contiguous 4 GiB range via VirtualAlloc(MEM_RESERVE, PAGE_NOACCESS)
 * and commits sub-regions on demand. Uncommitted pages (including the low 64 KiB null guard)
 * trigger our VEH crash handler immediately with the exact guest VA.
 *
 * On POSIX/Android ARM64: reserves 4 GiB via mmap(PROT_NONE, MAP_NORESERVE) and enables pages
 * via mprotect(PROT_READ | PROT_WRITE).
 */
#include "rt.h"
#include <string.h>

#ifndef _WIN32
#include <sys/mman.h>
#endif

uint8_t *MEM = NULL;

/* ---- Low-level OS page reservation & commit ---- */
void rt_mem_init(void) {
    if (MEM) return;
#ifdef _WIN32
    /* Reserve 4 GiB + 64 KiB guard tail so unaligned 8-byte accesses near 0xFFFFFFFF never escape. */
    SIZE_T total = (SIZE_T)0x100010000ULL;
    MEM = (uint8_t *)VirtualAlloc(NULL, total, MEM_RESERVE, PAGE_NOACCESS);
    if (!MEM) {
        rt_fatal("VirtualAlloc failed to reserve 4 GiB guest window (err=%lu)",
                 (unsigned long)GetLastError());
    }
#else
    size_t total = (size_t)0x100010000ULL;
    MEM = (uint8_t *)mmap(NULL, total, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (MEM == MAP_FAILED) {
        MEM = NULL;
        rt_fatal("mmap failed to reserve 4 GiB guest window");
    }
#endif
    /* Commit misc arena upfront (PEB, env, cmdline, COM stubs). */
    if (!rt_mem_commit(GUEST_MISC_BASE, GUEST_MISC_SIZE)) {
        rt_fatal("failed to commit GUEST_MISC_BASE");
    }
    LOG("[mem] reserved 4 GiB guest window at host %p", (void *)MEM);
}

/* 128 KiB committed-page bitmap covering all 1,048,576 4 KiB pages of the 4 GiB guest space.
 * Makes rt_mem_is_valid_ptr() O(1) (~2 ns) instead of invoking VirtualQuery() syscalls. */
static uint32_t g_page_bitmap[32768];

static inline void page_bitmap_set_range(uint32_t aligned_va, uint32_t aligned_sz) {
    uint32_t p0 = aligned_va >> 12;
    uint32_t p1 = p0 + (aligned_sz >> 12);
    for (uint32_t p = p0; p < p1; ++p) {
        __atomic_fetch_or(&g_page_bitmap[p >> 5], 1u << (p & 31u), __ATOMIC_RELEASE);
    }
}

static inline void page_bitmap_clear_range(uint32_t aligned_va, uint32_t aligned_sz) {
    uint32_t p0 = aligned_va >> 12;
    uint32_t p1 = p0 + (aligned_sz >> 12);
    for (uint32_t p = p0; p < p1; ++p) {
        __atomic_fetch_and(&g_page_bitmap[p >> 5], ~(1u << (p & 31u)), __ATOMIC_RELEASE);
    }
}

int rt_mem_commit(uint32_t guest_va, uint32_t size) {
    if (!MEM || !size) return 0;
    uint64_t end = (uint64_t)guest_va + (uint64_t)size;
    if (end > 0x100000000ULL) return 0;
    uint32_t aligned_va = guest_va & ~0xFFFu;
    uint32_t aligned_sz = (uint32_t)(((end + 0xFFFu) & ~0xFFFULL) - aligned_va);
#ifdef _WIN32
    void *p = VirtualAlloc(MEM + aligned_va, (SIZE_T)aligned_sz, MEM_COMMIT, PAGE_READWRITE);
    if (!p) return 0;
#else
    if (mprotect(MEM + aligned_va, (size_t)aligned_sz, PROT_READ | PROT_WRITE) != 0) return 0;
#ifdef MADV_HUGEPAGE
    /* Promote large contiguous guest regions (>= 2 MiB: PE image, main heap arenas) to THP
     * when the Android kernel supports it, cutting ARM64 dTLB page-table walks. */
    if (aligned_sz >= (2u << 20)) {
        (void)madvise(MEM + aligned_va, (size_t)aligned_sz, MADV_HUGEPAGE);
    }
#endif
#endif
    page_bitmap_set_range(aligned_va, aligned_sz);
    return 1;
}

#ifdef FF13_ABI_CHECK
int rt_mem_protect_read(uint32_t guest_va, uint32_t size) {
    if (!MEM || !size) return 0;
#ifdef _WIN32
    DWORD old;
    return VirtualProtect(MEM + guest_va, (SIZE_T)size, PAGE_READONLY, &old) != 0;
#else
    return mprotect(MEM + guest_va, (size_t)size, PROT_READ) == 0;
#endif
}
#endif

void rt_mem_decommit(uint32_t guest_va, uint32_t size) {
    if (!MEM || !size) return;
    uint64_t end = (uint64_t)guest_va + (uint64_t)size;
    if (end > 0x100000000ULL) return;
    uint32_t aligned_va = guest_va & ~0xFFFu;
    uint32_t aligned_sz = (uint32_t)(((end + 0xFFFu) & ~0xFFFULL) - aligned_va);
    page_bitmap_clear_range(aligned_va, aligned_sz);
#ifdef _WIN32
    VirtualFree(MEM + aligned_va, (SIZE_T)aligned_sz, MEM_DECOMMIT);
#else
    madvise(MEM + aligned_va, (size_t)aligned_sz, MADV_DONTNEED);
    mprotect(MEM + aligned_va, (size_t)aligned_sz, PROT_NONE);
#endif
}

int rt_mem_is_valid_ptr(uint32_t guest_va, uint32_t size) {
    if (guest_va < 0x10000u) return 0;
    uint64_t end = (uint64_t)guest_va + (uint64_t)(size ? size : 1u);
    if (end > 0xFFFF0000ULL) return 0;
    uint32_t p0 = guest_va >> 12;
    uint32_t p1 = (uint32_t)((end - 1ULL) >> 12);
    if ((__atomic_load_n(&g_page_bitmap[p0 >> 5], __ATOMIC_ACQUIRE) & (1u << (p0 & 31u))) == 0u) return 0;
    if (p1 != p0 && (__atomic_load_n(&g_page_bitmap[p1 >> 5], __ATOMIC_ACQUIRE) & (1u << (p1 & 31u))) == 0u) return 0;
    return 1;
}

/* ---- Misc static bump arena (PEB, strings, COM objects) ---- */
static rt_mutex_t g_misc_lock;
static int g_locks_inited = 0;
static uint32_t g_misc_cur = GUEST_MISC_BASE;

static rt_mutex_t g_heap_lock;
static rt_mutex_t g_va_lock;

static void ensure_locks(void) {
    if (!g_locks_inited) {
        rt_mutex_init(&g_misc_lock);
        rt_mutex_init(&g_heap_lock);
        rt_mutex_init(&g_va_lock);
        g_locks_inited = 1;
    }
}

uint32_t gmisc_alloc(uint32_t size, uint32_t align) {
    ensure_locks();
    if (align < 4u) align = 4u;
    rt_mutex_lock(&g_misc_lock);
    uint32_t p = (g_misc_cur + (align - 1u)) & ~(align - 1u);
    if (p + size > GUEST_MISC_BASE + GUEST_MISC_SIZE) {
        rt_mutex_unlock(&g_misc_lock);
        rt_fatal("GUEST_MISC arena exhausted (requested %u bytes)", size);
    }
    g_misc_cur = p + size;
    memset(MEM + p, 0, size);
    rt_mutex_unlock(&g_misc_lock);
    return p;
}

uint32_t gmisc_strdup(const char *s) {
    const uint32_t copy = s ? gmisc_alloc((uint32_t)strlen(s) + 1u, 4u) : 0u;
    if (copy) strcpy((char *)MEM + copy, s);
    return copy;
}

uint32_t gmisc_strdup_w(const char *s) {
    if (!s) return 0;
    uint32_t len = (uint32_t)strlen(s);
    uint32_t p = gmisc_alloc((len + 1u) * 2u, 4u);
    uint16_t *dst = (uint16_t *)(MEM + p);
    for (uint32_t i = 0; i <= len; ++i) {
        dst[i] = (uint16_t)(unsigned char)s[i];
    }
    return p;
}

/* ---- Guest heap [GUEST_HEAP_BASE, GUEST_HEAP_END) ----
 *
 * The heap is a row of chunks without holes. A chunk starts with its own size and the size of the chunk below it, so
 * a freed chunk finds both neighbours and merges with them. Free chunks are kept in lists by size class, newest first.
 * Pointers handed to the game are chunk + 8 and therefore 16-byte aligned. */
typedef struct {
    uint32_t below;  /* size of the chunk below, 0 for the lowest one */
    uint32_t size;   /* multiple of 16; bit 0 = in use */
    uint32_t next, prev;  /* list links, guest addresses. Only free chunks have them: they overlap the user data */
} HeapChunk;

enum { CHUNK_HEADER = 8, CHUNK_MIN = 32, CHUNK_USED = 1, SIZE_CLASSES = 48 };
#define HEAP_COMMIT_STEP (16u * 1024u * 1024u)
#define HEAP_MAX_REQUEST 0x3FFF0000u

static uint32_t g_heap_top = GUEST_HEAP_BASE + 8u;  /* end of the highest chunk */
static uint32_t g_heap_committed_end = GUEST_HEAP_BASE;
static uint32_t g_heap_highest = 0;                 /* the highest chunk */
static uint32_t g_free_lists[SIZE_CLASSES];

static HeapChunk *chunk_at(uint32_t va) { return (HeapChunk *)(MEM + va); }
static uint32_t chunk_size(uint32_t va) { return chunk_at(va)->size & ~15u; }
static int chunk_is_free(uint32_t va) { return !(chunk_at(va)->size & CHUNK_USED); }

/* Up to 512 bytes every size has its own class, above that every power of two. */
static uint32_t size_class(uint32_t size) {
    if (size <= 512u) return size / 16u;
    uint32_t k = 24u + (31u - (uint32_t)__builtin_clz(size));
    return k < SIZE_CLASSES ? k : SIZE_CLASSES - 1u;
}

/* Sets the size of a chunk in its header and in the chunk above it. */
static void chunk_resize(uint32_t va, uint32_t size, uint32_t used) {
    chunk_at(va)->size = size | used;
    if (va + size < g_heap_top) chunk_at(va + size)->below = size;
    else g_heap_highest = va;
}

static void free_list_add(uint32_t va) {
    uint32_t *head = &g_free_lists[size_class(chunk_size(va))];
    chunk_at(va)->prev = 0;
    chunk_at(va)->next = *head;
    if (*head) chunk_at(*head)->prev = va;
    *head = va;
}

static void free_list_remove(uint32_t va) {
    const HeapChunk *ch = chunk_at(va);
    if (ch->next) chunk_at(ch->next)->prev = ch->prev;
    if (ch->prev) chunk_at(ch->prev)->next = ch->next;
    else g_free_lists[size_class(chunk_size(va))] = ch->next;
}

/* The newest free chunk of the smallest class that holds one large enough, or 0. */
static uint32_t free_list_find(uint32_t size) {
    for (uint32_t k = size_class(size); k < SIZE_CLASSES; ++k) {
        uint32_t va = g_free_lists[k];
        while (va && chunk_size(va) < size) va = chunk_at(va)->next;
        if (va) return va;
    }
    return 0;
}

/* A new chunk on top of the heap, or 0 when the address range or the memory is used up. */
static uint32_t heap_grow(uint32_t size) {
    if (size > GUEST_HEAP_END - g_heap_top) return 0;
    const uint32_t va = g_heap_top, end = va + size;
    if (end > g_heap_committed_end) {
        uint32_t commit_end = GUEST_HEAP_END;
        if (GUEST_HEAP_END - end >= HEAP_COMMIT_STEP) commit_end = (end + HEAP_COMMIT_STEP - 1u) & ~(HEAP_COMMIT_STEP - 1u);
        if (!rt_mem_commit(g_heap_committed_end, commit_end - g_heap_committed_end)) return 0;
        g_heap_committed_end = commit_end;
    }
    chunk_at(va)->below = g_heap_highest ? chunk_size(g_heap_highest) : 0u;
    g_heap_top = end;
    chunk_resize(va, size, CHUNK_USED);
    return va;
}

uint32_t gmalloc(uint32_t n) {
    ensure_locks();
    if (n > HEAP_MAX_REQUEST) return 0;
    uint32_t size = (n + CHUNK_HEADER + 15u) & ~15u;
    if (size < CHUNK_MIN) size = CHUNK_MIN;

    rt_mutex_lock(&g_heap_lock);
    uint32_t va = free_list_find(size);
    if (va) {
        const uint32_t have = chunk_size(va);
        free_list_remove(va);
        if (have - size < CHUNK_MIN) {
            chunk_resize(va, have, CHUNK_USED);  /* the rest is too small to stand alone */
        } else {
            chunk_resize(va, size, CHUNK_USED);
            chunk_resize(va + size, have - size, 0);
            free_list_add(va + size);
        }
    } else {
        va = heap_grow(size);
    }
    rt_mutex_unlock(&g_heap_lock);

    if (!va) {
        LOG("[mem] guest heap exhausted (requested %u bytes)", n);
        return 0;
    }
    return va + CHUNK_HEADER;
}

void gfree(uint32_t p) {
    if (!p) return;
    if (p < GUEST_HEAP_BASE + CHUNK_HEADER || p >= g_heap_top) {
        LOG("[mem] gfree ignored non-heap pointer 0x%08X", p);
        return;
    }
    ensure_locks();
    rt_mutex_lock(&g_heap_lock);
    uint32_t va = p - CHUNK_HEADER;
    if (chunk_is_free(va)) {
        rt_mutex_unlock(&g_heap_lock);
        LOG("[mem] double free ignored at 0x%08X", p);
        return;
    }
    uint32_t size = chunk_size(va);
    const uint32_t above = va + size, below = chunk_at(va)->below;
    chunk_at(va)->size = size;  /* also when the chunk disappears into the one below: a second gfree() sees it */
    if (above < g_heap_top && chunk_is_free(above)) {
        free_list_remove(above);
        size += chunk_size(above);
    }
    if (below && chunk_is_free(va - below)) {
        va -= below;
        free_list_remove(va);
        size += below;
    }
    chunk_resize(va, size, 0);
    free_list_add(va);
    rt_mutex_unlock(&g_heap_lock);
}

uint32_t gsize(uint32_t p) {
    if (p < GUEST_HEAP_BASE + CHUNK_HEADER || p >= g_heap_top) return 0;
    return chunk_size(p - CHUNK_HEADER) - CHUNK_HEADER;
}

uint32_t grealloc(uint32_t p, uint32_t size) {
    if (!p) return gmalloc(size);
    if (!size) {
        gfree(p);
        return 0;
    }
    uint32_t old_sz = gsize(p);
    if (old_sz >= size) return p;
    uint32_t np = gmalloc(size);
    if (!np) return 0;
    memcpy(MEM + np, MEM + p, old_sz);
    gfree(p);
    return np;
}

uint32_t gstrdup(const char *s) {
    const uint32_t copy = s ? gmalloc((uint32_t)strlen(s) + 1u) : 0u;
    if (copy) strcpy((char *)MEM + copy, s);
    return copy;
}

/* ---- Guest VirtualAlloc / FileMapping region table [GUEST_VA_BASE, GUEST_VA_END) ---- */
#define MAX_VA_REGIONS 4096
#define VA_GRANULARITY 0x10000u  /* 64 KiB Win32 allocation granularity */

typedef struct {
    uint32_t base;
    uint32_t size;  /* rounded to 64 KiB */
    int used;
} VaRegion;

static VaRegion g_va_regions[MAX_VA_REGIONS];

static uint32_t va_find_free(uint32_t size) {
    uint32_t cursor = GUEST_VA_BASE;
    for (;;) {
        if ((uint64_t)cursor + (uint64_t)size > GUEST_VA_END) return 0;
        uint32_t conflict_end = 0;
        for (int i = 0; i < MAX_VA_REGIONS; ++i) {
            if (!g_va_regions[i].used) continue;
            uint32_t rb = g_va_regions[i].base;
            uint32_t re = rb + g_va_regions[i].size;
            if (cursor < re && cursor + size > rb) {
                if (re > conflict_end) conflict_end = re;
            }
        }
        if (!conflict_end) return cursor;
        cursor = (conflict_end + (VA_GRANULARITY - 1u)) & ~(VA_GRANULARITY - 1u);
    }
}

uint32_t gvalloc(uint32_t addr, uint32_t size, uint32_t alloc_type) {
    ensure_locks();
    if (!size) return 0;
    uint32_t page_sz = (size + 0xFFFu) & ~0xFFFu;
    uint32_t gran_sz = (size + (VA_GRANULARITY - 1u)) & ~(VA_GRANULARITY - 1u);

    const uint32_t MEM_COMMIT_F  = 0x1000u;
    const uint32_t MEM_RESERVE_F = 0x2000u;

    rt_mutex_lock(&g_va_lock);

    /* Commit inside an already-reserved region (addr != 0, MEM_COMMIT without MEM_RESERVE). */
    if (addr != 0 && (alloc_type & MEM_COMMIT_F) && !(alloc_type & MEM_RESERVE_F)) {
        uint32_t page_addr = addr & ~0xFFFu;
        int ok = rt_mem_commit(page_addr, page_sz);
        rt_mutex_unlock(&g_va_lock);
        return ok ? page_addr : 0;
    }

    uint32_t base = 0;
    if (addr != 0) {
        uint32_t req = addr & ~(VA_GRANULARITY - 1u);
        int overlap = 0;
        if (req < GUEST_VA_BASE || (uint64_t)req + gran_sz > GUEST_VA_END) {
            overlap = 1;
        } else {
            for (int i = 0; i < MAX_VA_REGIONS; ++i) {
                if (!g_va_regions[i].used) continue;
                uint32_t rb = g_va_regions[i].base;
                uint32_t re = rb + g_va_regions[i].size;
                if (req < re && req + gran_sz > rb) {
                    overlap = 1;
                    break;
                }
            }
        }
        if (!overlap) base = req;
    }
    if (!base) base = va_find_free(gran_sz);
    if (!base) {
        rt_mutex_unlock(&g_va_lock);
        LOG("[mem] VirtualAlloc out of 2 GiB VA space (size=%u)", size);
        return 0;
    }

    int slot = -1;
    for (int i = 0; i < MAX_VA_REGIONS; ++i) {
        if (!g_va_regions[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        rt_mutex_unlock(&g_va_lock);
        LOG("[mem] VirtualAlloc region table full");
        return 0;
    }

    if (alloc_type & MEM_COMMIT_F) {
        if (!rt_mem_commit(base, page_sz)) {
            rt_mutex_unlock(&g_va_lock);
            return 0;
        }
        memset(MEM + base, 0, page_sz);
    }

    g_va_regions[slot].base = base;
    g_va_regions[slot].size = gran_sz;
    g_va_regions[slot].used = 1;
    rt_mutex_unlock(&g_va_lock);
    return base;
}

int gvfree(uint32_t addr, uint32_t size, uint32_t free_type) {
    ensure_locks();
    if (!addr) return 0;
    const uint32_t MEM_DECOMMIT_F = 0x4000u;
    const uint32_t MEM_RELEASE_F  = 0x8000u;

    rt_mutex_lock(&g_va_lock);
    if (free_type & MEM_DECOMMIT_F) {
        if (size) rt_mem_decommit(addr, size);
        rt_mutex_unlock(&g_va_lock);
        return 1;
    }
    if (free_type & MEM_RELEASE_F) {
        for (int i = 0; i < MAX_VA_REGIONS; ++i) {
            if (g_va_regions[i].used && g_va_regions[i].base == addr) {
                rt_mem_decommit(g_va_regions[i].base, g_va_regions[i].size);
                g_va_regions[i].used = 0;
                rt_mutex_unlock(&g_va_lock);
                return 1;
            }
        }
    }
    rt_mutex_unlock(&g_va_lock);
    return 1;
}

uint32_t gmap_reserve_and_commit(uint32_t size) {
    return gvalloc(0, size, 0x3000u /* MEM_RESERVE | MEM_COMMIT */);
}

void gmap_release(uint32_t addr) {
    gvfree(addr, 0, 0x8000u /* MEM_RELEASE */);
}

void rt_mem_get_stats(RtMemStats *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    ensure_locks();

    rt_mutex_lock(&g_heap_lock);
    uint32_t htop = (g_heap_top > GUEST_HEAP_BASE) ? (g_heap_top - GUEST_HEAP_BASE) : 0u;
    uint32_t hcom = (g_heap_committed_end > GUEST_HEAP_BASE) ? (g_heap_committed_end - GUEST_HEAP_BASE) : 0u;
    rt_mutex_unlock(&g_heap_lock);

    rt_mutex_lock(&g_misc_lock);
    uint32_t mused = (g_misc_cur > GUEST_MISC_BASE) ? (g_misc_cur - GUEST_MISC_BASE) : 0u;
    rt_mutex_unlock(&g_misc_lock);

    uint32_t va_cnt = 0u;
    uint64_t va_bytes = 0ull;
    rt_mutex_lock(&g_va_lock);
    for (int i = 0; i < MAX_VA_REGIONS; ++i) {
        if (g_va_regions[i].used) {
            va_cnt++;
            va_bytes += (uint64_t)g_va_regions[i].size;
        }
    }
    rt_mutex_unlock(&g_va_lock);

    out->heap_top_kb       = htop >> 10;
    out->heap_committed_kb = hcom >> 10;
    out->misc_used_kb      = mused >> 10;
    out->misc_cap_kb       = GUEST_MISC_SIZE >> 10;
    out->va_regions_used   = va_cnt;
    out->va_reserved_kb    = (uint32_t)(va_bytes >> 10);
}
