/* File mods: archive overlays and patched file lists. See rt_mods_files.h for the idea.
 *
 * File list format (measured on the Steam release, all four main lists and the 46 zone lists):
 *   u32 offset of the chunk records, u32 offset of the chunk data, u32 entries
 *   entries        { u32 code, u16 chunk, u16 position in the unpacked chunk }, sorted by code
 *   chunk records  { u32 unpacked size, u32 packed size, u32 offset in the chunk data }
 *   chunk data     zlib streams; unpacked: NUL-terminated "POS:USIZE:CSIZE:path", hex, POS in sectors of 0x800
 *
 * What the game does with it (ffxiiiimg.exe, SHA-256 0E48F3F3..., read from the program's code):
 *   0x008281F0  binary search for the code, then unpacks the entry's chunk into one of two buffers of 0x2880 bytes
 *               without a real check; chunk and position are signed 16-bit numbers
 *   0x00827A50  relocates (highest chunk used by an entry + 1) chunk records when a list is registered
 *   0x008298F0  USIZE == CSIZE means stored, everything else is unpacked. A read that returns 0 bytes is an error.
 *               Packed files are read in pieces of up to 64 KiB that run past the end of the file
 * So strings are only ever reached through an entry. A patched list keeps all original chunks as they are, adds the
 * changed strings in new chunks at the end, and points only the replaced entries there. */
#ifndef _WIN32
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include "rt_mods_files.h"
#include "rt.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

#define SECTOR          0x800u
#define GAME_CHUNK_MAX  0x2880u         /* the game's unpack buffer */
#define NEW_CHUNK_MAX   0x2000u         /* like the original chunks, with room to spare in that buffer */
#define LIST_FILE_MAX   (64u << 20)
/* The game seeks with a signed 32-bit offset and reads packed files up to 64 KiB past their end. */
#define VIRTUAL_END_MAX 0x7FFF0000ull
#define STORED_BLOCK    65535u          /* the longest stored block of the deflate format */
#define MOD_FILES_MAX   100000
#define DEPTH_MAX       24
#define PATH_MAX_LEN    2048
#define HASH_SIZE       16384u
#define HANDLES         16
#define LOG_LINES_MAX   200

/* The packed form of an empty file, exactly as the original archives have it. */
static const uint8_t k_empty_zlib[8] = { 0x78, 0xDA, 0x03, 0x00, 0x00, 0x00, 0x00, 0x01 };

/* =========================================================================
 * Small helpers
 * ========================================================================= */
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static uint32_t hash_lower(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; ++s) h = (h ^ (uint8_t)lower(*s)) * 16777619u;
    return h;
}

static int equal_nocase(const char *a, const char *b) {
    while (*a && lower(*a) == lower(*b)) { ++a; ++b; }
    return lower(*a) == lower(*b);
}

static int starts_with(const char *s, const char *prefix) { return strncmp(s, prefix, strlen(prefix)) == 0; }

static char *copy_text(const char *s) {
    size_t n = strlen(s) + 1u;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static char *copy_lower(const char *s) {
    char *p = copy_text(s);
    for (char *c = p; c && *c; ++c) *c = lower(*c);
    return p;
}

/* Allocates "a/b". NULL when it is longer than any path we want to deal with, or without memory. */
static char *join_path(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    if (la + lb + 2u > PATH_MAX_LEN) return NULL;
    char *p = (char *)malloc(la + lb + 2u);
    if (!p) return NULL;
    memcpy(p, a, la);
    if (la && a[la - 1u] != '/' && a[la - 1u] != '\\') p[la++] = '/';
    memcpy(p + la, b, lb + 1u);
    return p;
}

/* Makes room for one more element. Returns 0 without memory; the old array stays valid. */
static int grow(void **array, int count, int *cap, size_t element) {
    if (count < *cap) return 1;
    int n = *cap ? *cap * 2 : 32;
    void *p = realloc(*array, (size_t)n * element);
    if (!p) return 0;
    *array = p;
    *cap = n;
    return 1;
}

/* A mod with thousands of files must not bury the rest of the log. */
typedef struct { int lines; } LogLimit;
static int log_allowed(LogLimit *l) { return l->lines++ < LOG_LINES_MAX; }
static void log_rest(const LogLimit *l, const char *what) {
    if (l->lines > LOG_LINES_MAX) rt_log("[mods] ... and %d more: %s", l->lines - LOG_LINES_MAX, what);
}

/* =========================================================================
 * Files of the host
 * ========================================================================= */
#ifdef _WIN32
typedef HANDLE HostFile;
#define HOST_FILE_NONE INVALID_HANDLE_VALUE

static HostFile host_open(const char *path) {
    return CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}
static void host_close(HostFile f) { CloseHandle(f); }
static int64_t host_size(HostFile f) {
    LARGE_INTEGER n;
    return GetFileSizeEx(f, &n) ? (int64_t)n.QuadPart : -1;
}
/* One read at a position, independent of the handle's own position. Returns the bytes read, <= 0 on error or end. */
static int64_t host_read_at(HostFile f, uint64_t pos, void *buf, uint32_t size) {
    OVERLAPPED at;
    memset(&at, 0, sizeof(at));
    at.Offset = (DWORD)pos;
    at.OffsetHigh = (DWORD)(pos >> 32);
    DWORD got = 0;
    return ReadFile(f, buf, size, &got, &at) ? (int64_t)got : -1;
}
static void host_mkdir(const char *path) { CreateDirectoryA(path, NULL); }
static int host_replace(const char *from, const char *to) {
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) != 0;
}
static uint64_t host_ms(void) { return GetTickCount64(); }
#else
typedef int HostFile;
#define HOST_FILE_NONE (-1)

static HostFile host_open(const char *path) { return open(path, O_RDONLY | O_CLOEXEC); }
static void host_close(HostFile f) { close(f); }
static int64_t host_size(HostFile f) {
    struct stat st;
    return (fstat(f, &st) == 0 && S_ISREG(st.st_mode)) ? (int64_t)st.st_size : -1;
}
static int64_t host_read_at(HostFile f, uint64_t pos, void *buf, uint32_t size) {
    ssize_t r;
    do r = pread(f, buf, size, (off_t)pos); while (r < 0 && errno == EINTR);
    return (int64_t)r;
}
static void host_mkdir(const char *path) { mkdir(path, 0755); }
static int host_replace(const char *from, const char *to) { return rename(from, to) == 0; }
static uint64_t host_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}
#endif

/* Reads until `size` bytes are there or the file ends. Returns the bytes read. */
static uint32_t read_fully(HostFile f, uint64_t pos, uint8_t *buf, uint32_t size) {
    uint32_t done = 0;
    while (done < size) {
        int64_t r = host_read_at(f, pos + done, buf + done, size - done);
        if (r <= 0) break;
        done += (uint32_t)r;
    }
    return done;
}

static int64_t path_size(const char *path) {
    HostFile f = host_open(path);
    if (f == HOST_FILE_NONE) return -1;
    int64_t n = host_size(f);
    host_close(f);
    return n;
}

/* Returns `size` bytes of a file at `pos`, or all of it with size 0. NULL on any problem. */
static uint8_t *load_part(const char *path, uint64_t pos, uint32_t size, uint32_t *out_size) {
    HostFile f = host_open(path);
    if (f == HOST_FILE_NONE) return NULL;
    uint8_t *p = NULL;
    int64_t n = size ? (int64_t)size : host_size(f);
    if (n > 0 && n <= (int64_t)LIST_FILE_MAX && (p = (uint8_t *)malloc((size_t)n)) != NULL) {
        if (read_fully(f, pos, p, (uint32_t)n) != (uint32_t)n) {
            free(p);
            p = NULL;
        }
    }
    host_close(f);
    if (p) *out_size = (uint32_t)n;
    return p;
}

/* Calls `found` for every normal file below `dir`; `rel` is the path below the starting folder. Hidden files and
 * folders are skipped, and links too, so a walk cannot leave the folder or run in circles. */
typedef void (*FoundFn)(void *ctx, const char *path, const char *rel);

static void walk(const char *dir, const char *rel, int depth, const char *skip_top, FoundFn found, void *ctx) {
    if (depth > DEPTH_MAX) return;
#ifdef _WIN32
    char *pattern = join_path(dir, "*");
    if (!pattern) return;
    WIN32_FIND_DATAA e;
    HANDLE h = FindFirstFileA(pattern, &e);
    free(pattern);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const char *name = e.cFileName;
        int is_dir = (e.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        int is_file = !is_dir;
        if (e.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_HIDDEN)) continue;
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *name = e->d_name;
        int is_dir = e->d_type == DT_DIR;
        int is_file = e->d_type == DT_REG;
#endif
        if (name[0] == '.' || (depth == 0 && skip_top && equal_nocase(name, skip_top))) continue;
        char *path = join_path(dir, name);
        char *below = rel[0] ? join_path(rel, name) : copy_text(name);
        if (path && below) {
#ifndef _WIN32
            struct stat st;
            if (e->d_type == DT_UNKNOWN && lstat(path, &st) == 0) {
                is_dir = S_ISDIR(st.st_mode);
                is_file = S_ISREG(st.st_mode);
            }
#endif
            if (is_dir) walk(path, below, depth + 1, skip_top, found, ctx);
            else if (is_file) found(ctx, path, below);
        }
        free(path);
        free(below);
#ifdef _WIN32
    } while (FindNextFileA(h, &e));
    FindClose(h);
#else
    }
    closedir(d);
#endif
}

/* =========================================================================
 * zlib without a library: a bounds-checked inflater for the lists, and the checksum
 * ========================================================================= */
static uint32_t adler32_add(uint32_t sum, const uint8_t *p, size_t n) {
    uint32_t a = sum & 0xFFFFu, b = sum >> 16;
    while (n) {
        size_t k = n > 5552u ? 5552u : n;       /* the most bytes before b can pass 32 bits */
        n -= k;
        while (k--) { a += *p++; b += a; }
        a %= 65521u;
        b %= 65521u;
    }
    return b << 16 | a;
}

typedef struct {
    const uint8_t *src;
    size_t size, pos;
    uint64_t bits;
    int count;
} BitReader;

static void bits_fill(BitReader *b) {
    while (b->count <= 56 && b->pos < b->size) {
        b->bits |= (uint64_t)b->src[b->pos++] << b->count;
        b->count += 8;
    }
}
static int bits_get(BitReader *b, int n, uint32_t *out) {
    bits_fill(b);
    if (b->count < n) return 0;
    *out = (uint32_t)(b->bits & ((1u << n) - 1u));
    b->bits >>= n;
    b->count -= n;
    return 1;
}

#define FAST_BITS 9
typedef struct {
    uint16_t count[16];
    uint16_t symbol[288];
    uint16_t fast[1 << FAST_BITS];      /* length << 9 | symbol, 0 = code is longer than FAST_BITS */
} Huffman;

static int huffman_build(Huffman *h, const uint8_t *length, int n) {
    memset(h, 0, sizeof(*h));
    for (int i = 0; i < n; ++i) h->count[length[i]]++;
    h->count[0] = 0;
    int left = 1;
    for (int l = 1; l < 16; ++l) {
        left = left * 2 - h->count[l];
        if (left < 0) return 0;         /* more codes than bit patterns */
    }
    uint16_t offset[16] = { 0 };
    uint32_t next[16] = { 0 }, code = 0;
    for (int l = 1; l < 16; ++l) {
        offset[l] = (uint16_t)(offset[l - 1] + h->count[l - 1]);
        code = (code + h->count[l - 1]) << 1;
        next[l] = code;
    }
    for (int i = 0; i < n; ++i) {
        int l = length[i];
        if (!l) continue;
        h->symbol[offset[l]++] = (uint16_t)i;
        uint32_t c = next[l]++, reversed = 0;
        if (l > FAST_BITS) continue;
        for (int k = 0; k < l; ++k) reversed = reversed << 1 | (c >> k & 1u);
        for (uint32_t k = reversed; k < (1u << FAST_BITS); k += 1u << l) h->fast[k] = (uint16_t)(l << 9 | i);
    }
    return 1;
}

static int huffman_get(BitReader *b, const Huffman *h) {
    bits_fill(b);
    int e = h->fast[b->bits & ((1u << FAST_BITS) - 1u)];
    if (e && (e >> 9) <= b->count) {
        b->bits >>= e >> 9;
        b->count -= e >> 9;
        return e & 0x1FF;
    }
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16 && l <= b->count; ++l) {
        code |= (int)(b->bits >> (l - 1) & 1u);
        int n = h->count[l];
        if (code - n < first) {
            b->bits >>= l;
            b->count -= l;
            return h->symbol[index + (code - first)];
        }
        index += n;
        first = (first + n) << 1;
        code <<= 1;
    }
    return -1;
}

/* Unpacks one zlib stream that must fill `out` exactly. Returns 1, or 0 for anything unusual. */
static int unpack_zlib(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size) {
    static const uint16_t len_base[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
                                           67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t len_extra[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4,
                                           5, 5, 5, 5, 0 };
    static const uint16_t dist_base[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513,
                                            769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const uint8_t dist_extra[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
                                            11, 11, 12, 12, 13, 13 };
    static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };

    if (in_size < 6u || (in[0] & 15u) != 8u || ((uint32_t)in[0] << 8 | in[1]) % 31u || (in[1] & 0x20u)) return 0;
    BitReader b = { in + 2, in_size - 2u, 0, 0, 0 };
    Huffman lit, dst;
    size_t n = 0;
    uint32_t last = 0, type = 0, v = 0;
    while (!last) {
        if (!bits_get(&b, 1, &last) || !bits_get(&b, 2, &type) || type == 3u) return 0;
        if (type == 0u) {
            uint32_t len, inverse;
            b.bits >>= b.count & 7;
            b.count &= ~7;
            if (!bits_get(&b, 16, &len) || !bits_get(&b, 16, &inverse) || (len ^ inverse) != 0xFFFFu) return 0;
            if (len > out_size - n) return 0;
            while (len--) {
                if (!bits_get(&b, 8, &v)) return 0;
                out[n++] = (uint8_t)v;
            }
            continue;
        }
        uint8_t length[320] = { 0 };
        if (type == 1u) {
            memset(length, 8, 144);
            memset(length + 144, 9, 112);
            memset(length + 256, 7, 24);
            memset(length + 280, 8, 8);
            memset(length + 288, 5, 30);
            if (!huffman_build(&lit, length, 288) || !huffman_build(&dst, length + 288, 30)) return 0;
        } else {
            uint32_t lits, dists, codes, i = 0;
            if (!bits_get(&b, 5, &lits) || !bits_get(&b, 5, &dists) || !bits_get(&b, 4, &codes)) return 0;
            lits += 257u; dists += 1u; codes += 4u;
            if (lits > 286u || dists > 30u) return 0;
            for (uint32_t k = 0; k < codes; ++k) {
                if (!bits_get(&b, 3, &v)) return 0;
                length[order[k]] = (uint8_t)v;
            }
            if (!huffman_build(&lit, length, 19)) return 0;
            memset(length, 0, sizeof(length));
            while (i < lits + dists) {
                int s = huffman_get(&b, &lit);
                if (s < 0) return 0;
                if (s < 16) { length[i++] = (uint8_t)s; continue; }
                uint8_t fill = 0;
                if (s == 16) {
                    if (!i || !bits_get(&b, 2, &v)) return 0;
                    fill = length[i - 1u];
                    v += 3u;
                } else {
                    if (!bits_get(&b, s == 17 ? 3 : 7, &v)) return 0;
                    v += s == 17 ? 3u : 11u;
                }
                if (v > lits + dists - i) return 0;
                while (v--) length[i++] = fill;
            }
            if (!huffman_build(&dst, length + lits, (int)dists) || !huffman_build(&lit, length, (int)lits)) return 0;
        }
        for (;;) {
            int s = huffman_get(&b, &lit);
            if (s < 0) return 0;
            if (s == 256) break;
            if (s < 256) {
                if (n >= out_size) return 0;
                out[n++] = (uint8_t)s;
                continue;
            }
            if (s > 285 || !bits_get(&b, len_extra[s - 257], &v)) return 0;
            uint32_t len = len_base[s - 257] + v;
            int t = huffman_get(&b, &dst);
            if (t < 0 || t > 29 || !bits_get(&b, dist_extra[t], &v)) return 0;
            size_t dist = (size_t)dist_base[t] + v;
            if (dist > n || len > out_size - n) return 0;
            for (; len; --len, ++n) out[n] = out[n - dist];
        }
    }
    b.bits >>= b.count & 7;
    b.count &= ~7;
    uint32_t sum = 0;
    for (int i = 0; i < 4; ++i) {
        if (!bits_get(&b, 8, &v)) return 0;
        sum = sum << 8 | v;
    }
    return n == out_size && sum == adler32_add(1u, out, n);
}

/* =========================================================================
 * State. Everything but the open handles and the checksums is fixed once rt_mods_files_init returns.
 * ========================================================================= */
enum { FORM_STORED, FORM_PACKED, FORMS };

typedef struct ModFile {
    struct ModFile *next;       /* same hash bucket */
    char *path;                 /* on the host, as the folder spells it */
    char *rel;                  /* lower case, below the mod's folder */
    uint32_t hash;
    int mod;
    int used;                   /* the game has this file */
    int failed;                 /* a read went wrong while playing, reported once */
    int whole;                  /* replaces a whole file of white_data */
    int64_t size;               /* -1: not asked yet, -2: unreadable */
    /* Where this file lies in the archive that is being patched right now. The same path can be in a list twice. */
    struct { const struct RtModsOverlay *in; int index; } placed[FORMS];
    /* Checksum for the packed form, carried along while the game reads the file from start to end. */
    uint32_t sum, sum_pos;
} ModFile;

typedef struct {
    uint64_t pos;               /* absolute position in the archive, on a sector */
    uint32_t size;              /* bytes the game reads: CSIZE */
    uint32_t raw;               /* bytes of the content: USIZE */
    ModFile *file;              /* NULL: the bytes are in `mem` */
    const uint8_t *mem;
    int form;
} Placed;

struct RtModsOverlay {
    char *rel;                  /* lower case, below white_data */
    char *path;                 /* the archive really in use, a mod may replace it as a whole */
    uint64_t real_size;
    uint64_t end;               /* end of the virtual part */
    Placed *files;              /* by position */
    int count, cap;
    int full;
    int live;                   /* its patched list is in place, so the game will come here */
};

typedef struct { char *rel, *path; ModFile *mod; } WhiteFile;       /* a whole file of white_data */
typedef struct { char *rel, *path; } PatchedList;

static struct {
    int ready;
    char *white_dir;
    const char *const *mods;            /* only valid during init */
    ModFile **bucket;
    ModFile **file;                     /* all of them in the order they were found */
    int files, files_cap, too_many;
    WhiteFile *white;
    int whites, whites_cap;
    RtModsOverlay **overlay;
    int overlays, overlays_cap;
    PatchedList list[8];
    int lists;
    LogLimit conflicts, left_out, unmatched, broken;
    int replaced;                       /* entries */
} g;

typedef struct { ModFile *file; HostFile handle; int users; uint64_t last; } HandleSlot;
static HandleSlot g_open[HANDLES];
static uint64_t g_open_clock;
static rt_mutex_t g_open_lock;
static rt_mutex_t g_sum_lock;
static uint8_t g_sum_buf[65536];        /* under g_sum_lock */

static ModFile *mod_find(const char *rel) {
    uint32_t h = hash_lower(rel);
    for (ModFile *f = g.bucket[h % HASH_SIZE]; f; f = f->next)
        if (f->hash == h && equal_nocase(f->rel, rel)) return f;
    return NULL;
}

static int64_t mod_size(ModFile *f) {
    if (f->size == -1) {
        f->size = path_size(f->path);
        if (f->size < 0) {
            f->size = -2;
            if (log_allowed(&g.broken)) rt_log("[mods] cannot read %s, the game's own file stays", f->path);
        }
    }
    return f->size;
}

/* =========================================================================
 * Reading the virtual part
 * ========================================================================= */
/* Borrows an open handle. With every slot busy the caller gets one of its own, to be closed after use. */
static HostFile file_acquire(ModFile *file, int *slot) {
    *slot = -1;
    rt_mutex_lock(&g_open_lock);
    int oldest = -1;
    for (int i = 0; i < HANDLES; ++i) {
        HandleSlot *o = &g_open[i];
        if (o->file == file) {
            o->users++;
            o->last = ++g_open_clock;
            *slot = i;
            rt_mutex_unlock(&g_open_lock);
            return o->handle;
        }
        if (!o->users && (oldest < 0 || o->last < g_open[oldest].last)) oldest = i;
    }
    HostFile h = host_open(file->path);
    if (h != HOST_FILE_NONE && oldest >= 0) {
        HandleSlot *o = &g_open[oldest];
        if (o->file) host_close(o->handle);
        o->file = file;
        o->handle = h;
        o->users = 1;
        o->last = ++g_open_clock;
        *slot = oldest;
    }
    rt_mutex_unlock(&g_open_lock);
    return h;
}

static void file_release(HostFile h, int slot) {
    if (slot < 0) {
        host_close(h);
        return;
    }
    rt_mutex_lock(&g_open_lock);
    g_open[slot].users--;
    rt_mutex_unlock(&g_open_lock);
}

/* The checksum at the end of a packed file. The game reads such a file in order, so most of the time it is already
 * complete; otherwise the rest is read here. */
static int packed_sum(HostFile h, const Placed *p, uint32_t *out) {
    ModFile *f = p->file;
    int ok = 1;
    rt_mutex_lock(&g_sum_lock);
    while (f->sum_pos < p->raw) {
        uint32_t n = p->raw - f->sum_pos;
        if (n > sizeof(g_sum_buf)) n = (uint32_t)sizeof(g_sum_buf);
        if (read_fully(h, f->sum_pos, g_sum_buf, n) != n) { ok = 0; break; }
        f->sum = adler32_add(f->sum, g_sum_buf, n);
        f->sum_pos += n;
    }
    *out = f->sum;
    rt_mutex_unlock(&g_sum_lock);
    return ok;
}

/* zlib stream made on the fly: 78 01, then blocks { last, length, ~length, up to 65535 plain bytes }, checksum. */
static uint32_t packed_size(uint32_t raw) {
    return 2u + (raw + STORED_BLOCK - 1u) / STORED_BLOCK * 5u + raw + 4u;
}

static uint32_t read_packed(HostFile h, const Placed *p, uint32_t at, uint8_t *buf, uint32_t size) {
    uint32_t done = 0;
    while (done < size) {
        uint32_t off = at + done, want = size - done;
        if (off < 2u) {
            buf[done++] = off ? 0x01u : 0x78u;
        } else if (off >= p->size - 4u) {
            uint32_t sum;
            if (!packed_sum(h, p, &sum)) break;
            buf[done++] = (uint8_t)(sum >> (24u - 8u * (off - (p->size - 4u))));
        } else {
            uint32_t block = (off - 2u) / (STORED_BLOCK + 5u), in = (off - 2u) % (STORED_BLOCK + 5u);
            uint32_t start = block * STORED_BLOCK;
            uint32_t len = p->raw - start < STORED_BLOCK ? p->raw - start : STORED_BLOCK;
            if (in < 5u) {
                uint8_t head[5];
                head[0] = start + len == p->raw;
                wr16(head + 1, len);
                wr16(head + 3, ~len);
                buf[done++] = head[in];
                continue;
            }
            in -= 5u;
            if (want > len - in) want = len - in;
            uint32_t got = read_fully(h, start + in, buf + done, want);
            rt_mutex_lock(&g_sum_lock);
            if (p->file->sum_pos == start + in) {
                p->file->sum = adler32_add(p->file->sum, buf + done, got);
                p->file->sum_pos += got;
            }
            rt_mutex_unlock(&g_sum_lock);
            done += got;
            if (got < want) break;
        }
    }
    return done;
}

static uint32_t read_placed(const Placed *p, uint32_t at, uint8_t *buf, uint32_t size) {
    if (!p->file) {
        memcpy(buf, p->mem + at, size);
        return size;
    }
    int slot;
    HostFile h = file_acquire(p->file, &slot);
    uint32_t got = 0;
    if (h != HOST_FILE_NONE) {
        got = p->form == FORM_PACKED ? read_packed(h, p, at, buf, size) : read_fully(h, at, buf, size);
        file_release(h, slot);
    }
    if (got < size) {                   /* the game tries again up to 100 times, one line is enough */
        rt_mutex_lock(&g_open_lock);
        int first = !p->file->failed;
        p->file->failed = 1;
        rt_mutex_unlock(&g_open_lock);
        if (first) rt_log("[mods] cannot read %s any more (changed or removed while playing?)", p->file->path);
    }
    return got;
}

int64_t rt_mods_files_read(const RtModsOverlay *o, uint64_t pos, void *buf, uint32_t size) {
    if (!o || pos < o->real_size) return -1;
    if (pos >= o->end || !size || !buf) return 0;
    if (size > o->end - pos) size = (uint32_t)(o->end - pos);

    int lo = 0, hi = o->count;          /* the first file that ends behind pos */
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (o->files[mid].pos + o->files[mid].size <= pos) lo = mid + 1;
        else hi = mid;
    }
    uint8_t *dst = (uint8_t *)buf;
    uint32_t done = 0;
    while (done < size) {
        uint64_t here = pos + done;
        uint32_t want = size - done;
        if (lo < o->count && here >= o->files[lo].pos) {
            const Placed *p = &o->files[lo++];
            uint32_t at = (uint32_t)(here - p->pos);
            if (want > p->size - at) want = p->size - at;
            uint32_t got = read_placed(p, at, dst + done, want);
            done += got;
            if (got < want) break;
        } else {                        /* the rest of a sector */
            uint64_t next = lo < o->count ? o->files[lo].pos : o->end;
            if (want > next - here) want = (uint32_t)(next - here);
            memset(dst + done, 0, want);
            done += want;
        }
    }
    return (int64_t)done;
}

/* =========================================================================
 * Paths the game opens
 * ========================================================================= */
/* Writes the part below white_data, lower case with '/', to `out`. The game builds its paths from the program's own
 * path, so the folder can be spelled differently from white_dir; then the last "white_data" folder in it counts. */
static int white_rel(const char *host_path, char *out, size_t out_size) {
    char p[PATH_MAX_LEN];
    size_t n = 0;
    if (!host_path) return 0;
    for (const char *s = host_path; *s; ++s) {
        char c = *s == '\\' ? '/' : lower(*s);
        if (n + 1u >= sizeof(p)) return 0;
        if (c == '/' && n && p[n - 1u] == '/') continue;
        p[n++] = c;
        if (c != '/') continue;
        if (n >= 3u && !memcmp(p + n - 3u, "/./", 3u)) n -= 2u;
        else if (n >= 4u && !memcmp(p + n - 4u, "/../", 4u)) {
            size_t k = n - 4u;
            while (k && p[k - 1u] != '/') --k;
            if (k && memcmp(p + k, "../", 3u)) n = k;
        }
    }
    p[n] = '\0';
    const char *rel = NULL;
    size_t w = strlen(g.white_dir);
    if (w && !strncmp(p, g.white_dir, w) && p[w] == '/') rel = p + w + 1u;
    else
        for (const char *s = p; (s = strstr(s, "white_data/")) != NULL; s += 11)
            if (s == p || s[-1] == '/') rel = s + 11;
    if (!rel || !*rel || strlen(rel) >= out_size) return 0;
    memcpy(out, rel, strlen(rel) + 1u);
    return 1;
}

int rt_mods_files_redirect(const char *host_path, char *out, size_t out_size) {
    char rel[PATH_MAX_LEN];
    if (!g.ready || !out || !white_rel(host_path, rel, sizeof(rel))) return 0;
    const char *to = NULL;
    for (int i = 0; i < g.lists; ++i)
        if (!strcmp(g.list[i].rel, rel)) to = g.list[i].path;
    if (!to) {
        const ModFile *f = mod_find(rel);
        if (f && f->whole) to = f->path;
    }
    if (!to || strlen(to) >= out_size) return 0;
    memcpy(out, to, strlen(to) + 1u);
    return 1;
}

const RtModsOverlay *rt_mods_files_overlay(const char *host_path) {
    char rel[PATH_MAX_LEN];
    if (!g.ready || !host_path) return NULL;
    int inside = white_rel(host_path, rel, sizeof(rel));
    for (int i = 0; i < g.overlays; ++i) {
        const RtModsOverlay *o = g.overlay[i];
        if (o->live && ((inside && !strcmp(o->rel, rel)) || equal_nocase(o->path, host_path))) return o;
    }
    return NULL;
}

/* =========================================================================
 * File lists
 * ========================================================================= */
typedef struct {
    const uint8_t *raw;
    uint32_t size, info, data, entries, chunks;
    char *text;                 /* all chunks unpacked, one after the other */
    uint32_t *start;            /* where each chunk begins in `text`; one more for the end */
} FileList;

typedef struct { uint32_t sector, raw, size; const char *path; } ListEntry;
typedef struct { uint32_t index, sector, raw, size; } Change;
typedef struct { Change *item; int count, cap; } Changes;

static int parse_hex(const char **s, uint32_t *out) {
    uint32_t v = 0;
    int digits = 0;
    for (;; ++*s, ++digits) {
        char c = lower(**s);
        if (c >= '0' && c <= '9') v = v << 4 | (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v = v << 4 | (uint32_t)(c - 'a' + 10);
        else break;
    }
    if (!digits || digits > 8 || **s != ':') return 0;
    ++*s;
    *out = v;
    return 1;
}

/* Only for lists that passed list_open, which checks every entry. */
static int list_entry(const FileList *l, uint32_t i, ListEntry *e) {
    const uint8_t *p = l->raw + 12u + 8u * (size_t)i;
    const char *s = l->text + l->start[rd16(p + 4)] + rd16(p + 6);
    if (!parse_hex(&s, &e->sector) || !parse_hex(&s, &e->raw) || !parse_hex(&s, &e->size)) return 0;
    e->path = s;
    return 1;
}

static void list_close(FileList *l) {
    free(l->text);
    free(l->start);
    memset(l, 0, sizeof(*l));
}

/* Checks and unpacks a list. Returns NULL, or what is wrong with it. */
static const char *list_open(FileList *l, const uint8_t *raw, uint32_t size) {
    memset(l, 0, sizeof(*l));
    if (size < 12u) return "too short";
    l->raw = raw;
    l->size = size;
    l->info = rd32(raw);
    l->data = rd32(raw + 4);
    l->entries = rd32(raw + 8);
    if (l->entries > (size - 12u) / 8u || l->info < 12u + 8u * l->entries || l->data < l->info || l->data > size)
        return "bad header";
    l->chunks = (l->data - l->info) / 12u;
    if ((l->data - l->info) % 12u || !l->chunks || l->chunks > 0x7FFFu) return "bad chunk table";
    l->start = (uint32_t *)malloc((l->chunks + 1u) * sizeof(uint32_t));
    if (!l->start) return "no memory";
    uint32_t total = 0;
    for (uint32_t i = 0; i < l->chunks; ++i) {
        const uint8_t *c = raw + l->info + 12u * i;
        uint32_t unpacked = rd32(c), packed = rd32(c + 4), at = rd32(c + 8), room = size - l->data;
        l->start[i] = total;
        if (unpacked > GAME_CHUNK_MAX || at > room || packed > room - at) return "bad chunk record";
        total += unpacked;              /* at most 0x7FFF * 0x2880, no overflow */
    }
    l->start[l->chunks] = total;
    l->text = (char *)malloc((size_t)total + 1u);
    if (!l->text) return "no memory";
    for (uint32_t i = 0; i < l->chunks; ++i) {
        const uint8_t *c = raw + l->info + 12u * i;
        if (!unpack_zlib(raw + l->data + rd32(c + 8), rd32(c + 4), (uint8_t *)l->text + l->start[i], rd32(c)))
            return "a chunk cannot be unpacked";
    }
    for (uint32_t i = 0; i < l->entries; ++i) {
        const uint8_t *p = raw + 12u + 8u * (size_t)i;
        uint32_t chunk = rd16(p + 4), at = rd16(p + 6);
        if (chunk >= l->chunks || at >= l->start[chunk + 1u] - l->start[chunk]) return "an entry points nowhere";
        const char *s = l->text + l->start[chunk] + at;
        ListEntry e;
        if (!memchr(s, 0, l->start[chunk + 1u] - l->start[chunk] - at) || !list_entry(l, i, &e))
            return "an entry has another format";
    }
    return NULL;
}

/* Builds the list with the changed entries. Everything else keeps its bytes. NULL when it cannot be done. */
static uint8_t *list_patch(const FileList *l, const Changes *ch, uint32_t *out_size) {
    /* Worst case for the new strings: 3 numbers of 8 digits, 3 colons, the path, NUL; and one chunk per string. */
    size_t text = 0;
    for (int i = 0; i < ch->count; ++i) {
        ListEntry e;
        if (!list_entry(l, ch->item[i].index, &e)) return NULL;
        size_t n = strlen(e.path) + 28u;
        if (n > NEW_CHUNK_MAX) return NULL;
        text += n;
    }
    size_t max_new = text / (NEW_CHUNK_MAX / 2u) + 2u;
    if (l->chunks + max_new > 0x7FFFu) return NULL;
    uint8_t *out = (uint8_t *)malloc(l->size + text + max_new * (12u + 11u));
    char *chunk = (char *)malloc(NEW_CHUNK_MAX);
    uint32_t *info = (uint32_t *)malloc(max_new * 3u * sizeof(uint32_t));
    uint8_t *tail = (uint8_t *)malloc(text + max_new * 11u);
    if (!out || !chunk || !info || !tail) {
        free(out); free(chunk); free(info); free(tail);
        return NULL;
    }
    uint32_t old_data = l->size - l->data, tail_size = 0, added = 0, fill = 0;
    memcpy(out, l->raw, l->data);
    for (int i = 0; i <= ch->count; ++i) {
        char line[NEW_CHUNK_MAX];
        uint32_t len = 0;
        if (i < ch->count) {
            const Change *c = &ch->item[i];
            ListEntry e;
            (void)list_entry(l, c->index, &e);
            len = (uint32_t)snprintf(line, sizeof(line), "%x:%x:%x:%s", c->sector, c->raw, c->size, e.path) + 1u;
        }
        if (fill && (i == ch->count || fill + len > NEW_CHUNK_MAX)) {       /* one stored zlib block per chunk */
            uint8_t *t = tail + tail_size;
            t[0] = 0x78; t[1] = 0x01; t[2] = 1;
            wr16(t + 3, fill);
            wr16(t + 5, ~fill);
            memcpy(t + 7, chunk, fill);
            uint32_t sum = adler32_add(1u, (const uint8_t *)chunk, fill);
            for (int k = 0; k < 4; ++k) t[7u + fill + (uint32_t)k] = (uint8_t)(sum >> (24 - 8 * k));
            info[added * 3u] = fill;
            info[added * 3u + 1u] = fill + 11u;
            info[added * 3u + 2u] = old_data + tail_size;
            tail_size += fill + 11u;
            added++;
            fill = 0;
        }
        if (i < ch->count) {
            uint8_t *p = out + 12u + 8u * (size_t)ch->item[i].index;
            wr16(p + 4, l->chunks + added);
            wr16(p + 6, fill);
            memcpy(chunk + fill, line, len);
            fill += len;
        }
    }
    uint32_t data = l->data + 12u * added;
    wr32(out + 4, data);
    for (uint32_t i = 0; i < added * 3u; ++i) wr32(out + l->data + 4u * i, info[i]);
    memcpy(out + data, l->raw + l->data, old_data);
    memcpy(out + data + old_data, tail, tail_size);
    *out_size = data + old_data + tail_size;
    free(chunk);
    free(info);
    free(tail);
    return out;
}

/* =========================================================================
 * Setting up
 * ========================================================================= */
static const char *mod_name(int mod) { return g.mods[mod]; }

typedef struct { int mod, count; } ScanCtx;

static void on_mod_file(void *ctx, const char *path, const char *rel) {
    ScanCtx *s = (ScanCtx *)ctx;
    if (g.files >= MOD_FILES_MAX || !grow((void **)&g.file, g.files, &g.files_cap, sizeof(*g.file))) {
        if (!g.too_many) rt_log("[mods] more than %d mod files, the rest is ignored", g.files);
        g.too_many = 1;
        return;
    }
    s->count++;
    ModFile *old = mod_find(rel);
    if (old) {                          /* the later mod wins */
        char *p = copy_text(path);
        if (!p) return;
        if (log_allowed(&g.conflicts))
            rt_log("[mods] conflict: %s is in '%s' and '%s', '%s' wins", old->rel, mod_name(old->mod),
                   mod_name(s->mod), mod_name(s->mod));
        free(old->path);
        old->path = p;
        old->mod = s->mod;
        return;
    }
    ModFile *f = (ModFile *)calloc(1, sizeof(ModFile));
    if (!f) return;
    f->path = copy_text(path);
    f->rel = copy_lower(rel);
    if (!f->path || !f->rel) {
        free(f->path); free(f->rel); free(f);
        return;
    }
    f->hash = hash_lower(f->rel);
    f->mod = s->mod;
    f->size = -1;
    f->sum = 1u;
    f->next = g.bucket[f->hash % HASH_SIZE];
    g.bucket[f->hash % HASH_SIZE] = f;
    g.file[g.files++] = f;
}

static void on_white_file(void *ctx, const char *path, const char *rel) {
    (void)ctx;
    if (!grow((void **)&g.white, g.whites, &g.whites_cap, sizeof(WhiteFile))) return;
    WhiteFile *w = &g.white[g.whites];
    w->path = copy_text(path);
    w->rel = copy_lower(rel);
    if (!w->path || !w->rel) {
        free(w->path); free(w->rel);
        return;
    }
    w->mod = mod_find(w->rel);
    if (w->mod && mod_size(w->mod) >= 0) w->mod->whole = w->mod->used = 1;
    g.whites++;
}

/* The file the game gets when it opens a whole file of white_data, or NULL when there is none. */
static const char *white_path(const char *rel) {
    for (int i = 0; i < g.whites; ++i)
        if (!strcmp(g.white[i].rel, rel))
            return g.white[i].mod && g.white[i].mod->whole ? g.white[i].mod->path : g.white[i].path;
    return NULL;
}

static RtModsOverlay *overlay_get(const char *rel) {
    for (int i = 0; i < g.overlays; ++i)
        if (!strcmp(g.overlay[i]->rel, rel)) return g.overlay[i];
    const char *path = white_path(rel);
    int64_t size = path ? path_size(path) : -1;
    if (size < 0 || !grow((void **)&g.overlay, g.overlays, &g.overlays_cap, sizeof(*g.overlay))) return NULL;
    RtModsOverlay *o = (RtModsOverlay *)calloc(1, sizeof(RtModsOverlay));
    if (!o) return NULL;
    o->rel = copy_text(rel);
    o->path = copy_text(path);
    if (!o->rel || !o->path) {
        free(o->rel); free(o->path); free(o);
        return NULL;
    }
    o->real_size = (uint64_t)size;
    o->end = ((uint64_t)size + SECTOR - 1u) / SECTOR * SECTOR;
    g.overlay[g.overlays++] = o;
    return o;
}

/* Gives a file its place behind the archive. Returns its index in o->files, or -1 when it does not fit. */
static int overlay_place(RtModsOverlay *o, ModFile *file, const uint8_t *mem, uint32_t raw, uint32_t size, int form) {
    if (o->full || o->end + size > VIRTUAL_END_MAX ||
        !grow((void **)&o->files, o->count, &o->cap, sizeof(Placed))) {
        o->full = 1;
        return -1;
    }
    Placed *p = &o->files[o->count];
    p->pos = o->end;
    p->size = size;
    p->raw = raw;
    p->file = file;
    p->mem = mem;
    p->form = form;
    o->end = (o->end + size + SECTOR - 1u) / SECTOR * SECTOR;
    return o->count++;
}

static int overlay_place_mod(RtModsOverlay *o, ModFile *f, int form) {
    if (f->placed[form].in == o) return f->placed[form].index;
    int64_t n = mod_size(f);
    int index = -1;
    if (n >= 0) {
        if (n == 0) index = overlay_place(o, NULL, k_empty_zlib, 0u, (uint32_t)sizeof(k_empty_zlib), FORM_PACKED);
        else if ((uint64_t)n < VIRTUAL_END_MAX)
            index = overlay_place(o, f, NULL, (uint32_t)n,
                                  form == FORM_PACKED ? packed_size((uint32_t)n) : (uint32_t)n, form);
        else o->full = 1;
        if (index < 0 && log_allowed(&g.left_out))
            rt_log("[mods] no room behind %s for %s from '%s' (%lld bytes), the game's own file stays", o->rel, f->rel,
                   mod_name(f->mod), (long long)n);
    }
    f->placed[form].in = o;
    f->placed[form].index = index;
    return index;
}

static int change_add(Changes *ch, uint32_t index, const RtModsOverlay *o, int placed) {
    if (!grow((void **)&ch->item, ch->count, &ch->cap, sizeof(Change))) return 0;
    const Placed *p = &o->files[placed];
    Change *c = &ch->item[ch->count++];
    c->index = index;
    c->sector = (uint32_t)(p->pos / SECTOR);
    c->raw = p->raw;
    c->size = p->size;
    return 1;
}

/* Points every entry with a mod file to a place in the overlay. What is in `ch` already are patched zone lists. */
static void collect_changes(const FileList *l, RtModsOverlay *o, Changes *ch) {
    int zones = ch->count;
    for (uint32_t i = 0; i < l->entries; ++i) {
        ListEntry e;
        if (!list_entry(l, i, &e)) continue;
        ModFile *f = mod_find(e.path);
        if (!f || f->whole) continue;
        f->used = 1;
        int known = 0;
        for (int k = 0; k < zones && !known; ++k) known = ch->item[k].index == i;
        if (known) continue;
        int at = overlay_place_mod(o, f, e.raw == e.size ? FORM_STORED : FORM_PACKED);
        if (at >= 0 && change_add(ch, i, o, at)) g.replaced++;
    }
}

/* "zone/filelist_z000u.win32.bin2" describes "zone/white_z000u_img2.win32.bin". */
static int zone_archive(const char *list, char *out, size_t out_size) {
    char p[256];
    size_t n = strlen(list);
    if (n >= sizeof(p)) return 0;
    for (size_t i = 0; i <= n; ++i) p[i] = lower(list[i]);
    if (!starts_with(p, "zone/filelist_")) return 0;
    char *name = p + 14, *platform = strchr(name, '.');
    char *bin = platform ? strstr(platform, ".bin") : NULL;
    if (!bin) return 0;
    *platform++ = '\0';
    if (bin < platform) return 0;
    *bin = '\0';
    int r = snprintf(out, out_size, "zone/white_%s_img%s.%s.bin", name, bin + 4, platform);
    return r > 0 && (size_t)r < out_size;
}

/* A zone list is a file inside the main archive. Patches it and places the result in the main archive's overlay. */
static void patch_zone_list(const ListEntry *e, uint32_t index, RtModsOverlay *main_overlay, Changes *main_changes) {
    char archive[320];
    if (!zone_archive(e->path, archive, sizeof(archive)) || !white_path(archive)) return;
    ModFile *own = mod_find(e->path);   /* a mod may bring its own list; then that one is patched */
    uint32_t size = 0;
    uint8_t *raw = NULL;
    if (own && mod_size(own) > 0) {
        raw = load_part(own->path, 0, 0, &size);
    } else if (e->raw && e->size && e->size <= LIST_FILE_MAX && e->raw <= LIST_FILE_MAX) {
        raw = load_part(main_overlay->path, (uint64_t)e->sector * SECTOR, e->size, &size);
        if (raw && e->raw != e->size) {
            uint8_t *plain = (uint8_t *)malloc(e->raw);
            if (plain && !unpack_zlib(raw, size, plain, e->raw)) { free(plain); plain = NULL; }
            free(raw);
            raw = plain;
            size = e->raw;
        }
    }
    if (!raw) {
        rt_log("[mods] cannot read %s, mods do not reach %s", e->path, archive);
        return;
    }
    FileList l;
    const char *wrong = list_open(&l, raw, size);
    if (wrong) {
        rt_log("[mods] %s: %s, mods do not reach %s", e->path, wrong, archive);
    } else {
        Changes ch = { NULL, 0, 0 };
        int before = g.replaced;
        RtModsOverlay *o = NULL;
        for (uint32_t i = 0; i < l.entries && !o; ++i) {        /* most zones have nothing to replace */
            ListEntry z;
            ModFile *f = list_entry(&l, i, &z) ? mod_find(z.path) : NULL;
            if (f && !f->whole) o = overlay_get(archive);
        }
        if (o) collect_changes(&l, o, &ch);
        if (ch.count) {
            uint32_t patched_size = 0;
            uint8_t *patched = list_patch(&l, &ch, &patched_size);
            int packed = e->raw != e->size, at = -1;
            /* The loader decides by the two sizes alone, so a patched list can always be stored. */
            if (patched)
                at = overlay_place(main_overlay, NULL, patched, patched_size, patched_size, FORM_STORED);
            if (at >= 0 && change_add(main_changes, index, main_overlay, at)) {
                o->live = 1;
                if (own) own->used = 1;
                rt_log("[mods] %s: %d of %u entries replaced%s", archive, ch.count, l.entries,
                       packed ? " (list was packed)" : "");
            } else {
                free(patched);
                g.replaced = before;
                rt_log("[mods] %s could not be patched, mods do not reach %s", e->path, archive);
            }
        }
        free(ch.item);
    }
    list_close(&l);
    free(raw);
}

static int write_file(const char *path, const uint8_t *data, uint32_t size) {
    char *temp = (char *)malloc(strlen(path) + 5u);
    if (!temp) return 0;
    memcpy(temp, path, strlen(path));
    memcpy(temp + strlen(path), ".tmp", 5u);
    FILE *f = fopen(temp, "wb");
    int ok = f != NULL;
    if (f) {
        ok = fwrite(data, 1, size, f) == size;
        ok &= fclose(f) == 0;
        if (ok) ok = host_replace(temp, path);
        if (!ok) remove(temp);
    }
    free(temp);
    return ok;
}

/* One archive in sys/ with its list. The list is opened as a file, so its patched copy goes to the cache folder. */
static void patch_archive(const char *list_rel, const char *archive_rel, const char *cache) {
    const char *list_path = white_path(list_rel);
    if (!list_path || !white_path(archive_rel) || g.lists >= (int)(sizeof(g.list) / sizeof(g.list[0]))) return;
    uint32_t size = 0;
    uint8_t *raw = load_part(list_path, 0, 0, &size);
    FileList l;
    memset(&l, 0, sizeof(l));
    const char *wrong = raw ? list_open(&l, raw, size) : "cannot be read";
    RtModsOverlay *o = wrong ? NULL : overlay_get(archive_rel);
    if (!o) {
        rt_log("[mods] %s: %s, mods do not reach %s", list_rel, wrong ? wrong : "no archive", archive_rel);
        list_close(&l);
        free(raw);
        return;
    }
    Changes ch = { NULL, 0, 0 };
    int before = g.replaced;
    /* Zone lists come first: they are small and everything in their archives depends on them. */
    for (uint32_t i = 0; i < l.entries; ++i) {
        ListEntry e;
        if (list_entry(&l, i, &e) && (e.path[0] == 'z' || e.path[0] == 'Z')) patch_zone_list(&e, i, o, &ch);
    }
    int zones = ch.count;
    collect_changes(&l, o, &ch);
    if (ch.count) {
        uint32_t patched_size = 0;
        uint8_t *patched = list_patch(&l, &ch, &patched_size);
        char *rel = copy_text(list_rel), *path = join_path(cache, strrchr(list_rel, '/') + 1);
        int ok = patched && rel && path && write_file(path, patched, patched_size);
        if (ok) {
            g.list[g.lists].rel = rel;
            g.list[g.lists++].path = path;
            o->live = 1;
            rt_log("[mods] %s: %d of %u entries replaced, %d zone lists patched", archive_rel, ch.count - zones,
                   l.entries, zones);
        } else {
            free(rel);
            free(path);
            g.replaced = before;
            rt_log("[mods] cannot write the patched list to %s, mods do not reach %s", cache, archive_rel);
        }
        free(patched);
    }
    free(ch.item);
    list_close(&l);
    free(raw);
}

void rt_mods_files_init(const char *mods_dir, const char *white_data_dir, const char *cache_dir,
                        const char *const *mods, int count) {
    uint64_t started = host_ms();
    if (g.ready || !mods_dir || !white_data_dir || !cache_dir || !mods || count <= 0) return;
    for (int i = 0; i < HANDLES; ++i) g_open[i].handle = HOST_FILE_NONE;
    rt_mutex_init(&g_open_lock);
    rt_mutex_init(&g_sum_lock);
    g.mods = mods;
    g.bucket = (ModFile **)calloc(HASH_SIZE, sizeof(ModFile *));
    g.white_dir = copy_lower(white_data_dir);       /* in the form white_rel compares with */
    char *cache = join_path(cache_dir, "Mods");
    if (!g.bucket || !g.white_dir || !cache) {
        free(cache);
        return;
    }
    size_t n = 0;
    for (const char *s = g.white_dir; *s; ++s) {
        char c = *s == '\\' ? '/' : *s;
        if (c != '/' || !n || g.white_dir[n - 1u] != '/') g.white_dir[n++] = c;
    }
    while (n && g.white_dir[n - 1u] == '/') --n;
    g.white_dir[n] = '\0';

    for (int i = 0; i < count; ++i) {
        const char *name = mods[i];
        /* The names come from a file: a plain folder name or nothing. Exe holds trainers, not file mods. */
        if (!name || !name[0] || name[0] == '.' || strpbrk(name, "/\\:") || equal_nocase(name, "Exe")) {
            rt_log("[mods] ignored a mod with the name '%s'", name ? name : "");
            continue;
        }
        char *dir = join_path(mods_dir, name);
        ScanCtx s = { i, 0 };
        if (dir) walk(dir, "", 0, NULL, on_mod_file, &s);
        rt_log("[mods] file mod '%s': %d files%s", name, s.count, s.count ? "" : " (missing, empty or unreadable)");
        free(dir);
    }
    if (g.files) {
        /* The program itself is not data; nothing in prog can be replaced. */
        walk(white_data_dir, "", 0, "prog", on_white_file, NULL);
        int whole = 0, others = 0;
        for (int i = 0; i < g.files; ++i) {
            const ModFile *f = g.file[i];
            if (f->whole) { whole++; rt_log("[mods] whole file %s comes from '%s'", f->rel, mod_name(f->mod)); }
            else others++;
        }
        if (others) {
            host_mkdir(cache_dir);
            host_mkdir(cache);
            /* No letter: Japanese release, u: western, c: Chinese. A game has the files of one or two of them. */
            static const char *const version[] = { "u", "c", "" };
            for (int i = 0; i < 3; ++i) {
                static const char *const part[][2] = { { "", "img" }, { "_scr", "scr" } };
                for (int k = 0; k < 2; ++k) {
                    char list[64], archive[64];
                    snprintf(list, sizeof(list), "sys/filelist%s%s.win32.bin", part[k][0], version[i]);
                    snprintf(archive, sizeof(archive), "sys/white_%s%s.win32.bin", part[k][1], version[i]);
                    patch_archive(list, archive, cache);
                }
            }
        }
        for (int i = 0; i < g.files; ++i)
            if (!g.file[i]->used && log_allowed(&g.unmatched))
                rt_log("[mods] the game has no file %s (from '%s'), ignored", g.file[i]->rel, mod_name(g.file[i]->mod));
        log_rest(&g.conflicts, "files that are in several mods");
        log_rest(&g.left_out, "files without room");
        log_rest(&g.unmatched, "files the game does not have");
        log_rest(&g.broken, "files that cannot be read");
        rt_log("[mods] file mods ready: %d files, %d whole files, %d archive entries replaced, %d conflicts, "
               "%d without room, %d unknown to the game, %llu ms", g.files, whole, g.replaced, g.conflicts.lines,
               g.left_out.lines, g.unmatched.lines, (unsigned long long)(host_ms() - started));
    }
    free(cache);
    g.mods = NULL;
    g.ready = 1;
}
