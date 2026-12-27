/* See rt_mods_gate.h. */
#include "rt_mods_gate.h"
#include "rt_mods_code.h"
#include "rt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Sections of ffxiiiimg.exe. */
enum { TEXT_START = 0x00401000, RDATA_START = 0x01094000, DATA_START = 0x0269E000 };
enum { MAX_PLAN = 32 << 20, MAX_FILE_MODS = 256, MAX_FEATURES = 4096, MAX_OFFSETS = 16, MAX_VALUE = 4096 };

typedef struct {
    int      hold;
    uint32_t base, offset[MAX_OFFSETS];
    int      offsets;
    uint8_t *value, *before; /* before: the bytes that were there, for a write that is done once */
    uint32_t size;
    uint32_t written_at;     /* 0: not written yet */
} Data;

typedef struct Feature {
    uint32_t    plan_id;     /* id in the plan, new with every plan */
    uint32_t    id;          /* id for rt_mods_code.c, never used twice */
    int         on, broken, active, code_on;
    int         wanted;      /* on, or needed by one that is */
    int         visited;     /* against features that need each other in a circle */
    uint32_t    order;       /* of switching on: what others need comes first and goes last */
    struct Feature *kept_as; /* the same feature in the next plan */
    char        problem[160]; /* why it is not used */
    char       *trainer, *name;
    uint64_t    hash;        /* of its lines, to find it again in the next plan */
    Data       *data;
    RtModsCode *code;
    RtModsCave *cave;
    uint32_t   *needs;       /* plan ids */
    int         datas, codes, caves, needed;
} Feature;

typedef struct {
    int      gate;
    char    *file[MAX_FILE_MODS];
    int      files;
    Feature *feature;
    int      features;
} Plan;

int g_rt_mods_files = 0;
int g_rt_mods_frame_work = 0;

static Plan  *g_plan;              /* in use, main guest thread only */
static Plan  *g_next;              /* read by another thread, waits for the next logic frame */
static uint32_t g_last_id, g_last_order;
static int      g_plan_has_code;
static rt_mutex_t g_problems_lock;
static char   *g_problems;         /* for the menu */

/* ---- Reading the plan ------------------------------------------------------------------------------------------- */

static void free_feature(Feature *f) {
    for (int i = 0; i < f->datas; ++i) { free(f->data[i].value); free(f->data[i].before); }
    for (int i = 0; i < f->codes; ++i) { free((void *)f->code[i].orig); free((void *)f->code[i].bytes); }
    for (int i = 0; i < f->caves; ++i) free((void *)f->cave[i].bytes);
    free(f->data); free(f->code); free(f->cave); free(f->needs); free(f->trainer); free(f->name);
}

static void free_plan(Plan *p) {
    if (!p) return;
    for (int i = 0; i < p->files; ++i) free(p->file[i]);
    for (int i = 0; i < p->features; ++i) free_feature(&p->feature[i]);
    free(p->feature);
    free(p);
}

static char *copy_text(const char *s) {
    const size_t n = strlen(s) + 1u;
    char *r = (char *)malloc(n);
    if (r) memcpy(r, s, n);
    return r;
}

/* One more element at the end of an array that grows by doubling. NULL when memory runs out. */
static void *add_element(void **array, int *count, size_t size) {
    if ((*count & (*count - 1)) == 0) {
        void *bigger = realloc(*array, size * (size_t)(*count ? *count * 2 : 1));
        if (!bigger) return NULL;
        *array = bigger;
    }
    void *e = (char *)*array + size * (size_t)*count;
    memset(e, 0, size);
    ++*count;
    return e;
}

static int parse_hex(const char *s, uint32_t *out) {
    char *end;
    if (!*s || strlen(s) > 8u || strspn(s, "0123456789abcdefABCDEF") != strlen(s)) return 0;
    *out = (uint32_t)strtoul(s, &end, 16);
    return *end == '\0';
}

static int parse_id(const char *s, uint32_t *out) {
    if (!*s || strlen(s) > 9u || strspn(s, "0123456789") != strlen(s)) return 0;
    *out = (uint32_t)strtoul(s, NULL, 10);
    return 1;
}

static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static uint8_t *parse_bytes(const char *s, uint32_t *size) {
    const size_t n = strlen(s);
    if (n == 0u || (n & 1u) || n > 2u * (size_t)(16u << 20)) return NULL;
    uint8_t *b = (uint8_t *)malloc(n / 2u);
    for (size_t i = 0; b && i < n; i += 2u) {
        const int hi = hex_digit(s[i]), lo = hex_digit(s[i + 1u]);
        if (hi < 0 || lo < 0) { free(b); return NULL; }
        b[i / 2u] = (uint8_t)(hi << 4 | lo);
    }
    if (b) *size = (uint32_t)(n / 2u);
    return b;
}

static int parse_offsets(char *s, Data *d) {
    if (strcmp(s, "-") == 0) return 1;
    for (char *at = s;;) {
        char *comma = strchr(at, ',');
        if (comma) *comma = '\0';
        if (d->offsets == MAX_OFFSETS || !parse_hex(at, &d->offset[d->offsets])) return 0;
        d->offsets++;
        if (!comma) return 1;
        at = comma + 1;
    }
}

static int parse_data(Feature *f, char **field, int fields) {
    if (fields != 6) return 0;
    Data *d = (Data *)add_element((void **)&f->data, &f->datas, sizeof(Data));
    if (!d) return 0;
    d->hold = strcmp(field[2], "hold") == 0;
    if (!d->hold && strcmp(field[2], "once") != 0) return 0;
    if (!parse_hex(field[3], &d->base) || !parse_offsets(field[4], d)) return 0;
    d->value = parse_bytes(field[5], &d->size);
    if (!d->value || d->size > MAX_VALUE) return 0;
    d->before = (uint8_t *)malloc(d->size);
    return d->before != NULL;
}

static int parse_code(Feature *f, char **field, int fields) {
    if (fields != 5) return 0;
    RtModsCode *k = (RtModsCode *)add_element((void **)&f->code, &f->codes, sizeof(RtModsCode));
    if (!k || !parse_hex(field[2], &k->va)) return 0;
    uint32_t before = 0;
    k->orig  = parse_bytes(field[3], &before);
    k->bytes = parse_bytes(field[4], &k->size);
    return k->orig && k->bytes && before == k->size;
}

static int parse_cave(Feature *f, char **field, int fields) {
    if (fields != 4) return 0;
    RtModsCave *k = (RtModsCave *)add_element((void **)&f->cave, &f->caves, sizeof(RtModsCave));
    if (!k || !parse_hex(field[2], &k->va)) return 0;
    k->bytes = parse_bytes(field[3], &k->size);
    return k->bytes != NULL;
}

static int parse_needs(Feature *f, char **field, int fields) {
    uint32_t *id = fields == 3 ? (uint32_t *)add_element((void **)&f->needs, &f->needed, sizeof(uint32_t)) : NULL;
    return id && parse_id(field[2], id) && *id != f->plan_id;
}

static uint64_t hash_text(uint64_t h, const char *s) {
    if (h == 0u) h = 14695981039346656037ull;
    for (; *s; ++s) h = (h ^ (uint8_t)*s) * 1099511628211ull;
    return (h ^ 0x0Au) * 1099511628211ull;
}

static Feature *find_feature(Plan *p, uint32_t plan_id) {
    /* The lines of a feature follow each other. */
    for (int i = p->features - 1; i >= 0; --i)
        if (p->feature[i].plan_id == plan_id) return &p->feature[i];
    return NULL;
}

static void parse_line(Plan *p, char *line) {
    char *field[6];
    int fields = 0;
    for (char *at = line; at && fields < 6; ) {
        field[fields++] = at;
        at = strchr(at, '\t');
        if (at) *at++ = '\0';
        if (at && fields == 6) return; /* more fields than any line has */
    }
    if (strcmp(field[0], "file") == 0) {
        if (fields == 2 && field[1][0] && p->files < MAX_FILE_MODS && (p->file[p->files] = copy_text(field[1])) != NULL) p->files++;
        return;
    }
    uint32_t id;
    if (fields < 3 || !parse_id(field[1], &id)) return;
    if (strcmp(field[0], "feature") == 0) {
        if (fields != 5 || p->features == MAX_FEATURES || find_feature(p, id)) return;
        Feature *f = (Feature *)add_element((void **)&p->feature, &p->features, sizeof(Feature));
        if (!f) return;
        f->plan_id = id;
        f->on      = strcmp(field[2], "1") == 0;
        f->trainer = copy_text(field[3]);
        f->name    = copy_text(field[4]);
        if (!f->trainer || !f->name) f->broken = 1;
        f->hash    = hash_text(hash_text(0, field[3]), field[4]);
        return;
    }
    Feature *f = find_feature(p, id);
    if (!f) return;
    int ok = 1;
    if (strcmp(field[0], "needs") == 0) {
        if (!parse_needs(f, field, fields)) f->broken = 1;
        return; /* not part of the hash: ids change with every plan */
    }
    for (int i = 2; i < fields; ++i) f->hash = hash_text(f->hash, field[i]);
    if (strcmp(field[0], "data") == 0)      ok = parse_data(f, field, fields);
    else if (strcmp(field[0], "code") == 0) ok = parse_code(f, field, fields);
    else if (strcmp(field[0], "cave") == 0) ok = parse_cave(f, field, fields);
    if (!ok) f->broken = 1;
}

static Plan *read_plan(int gate_on, const char *path) {
    Plan *p = (Plan *)calloc(1, sizeof(Plan));
    if (!p || !gate_on || !path || !path[0]) return p;

    FILE *f = fopen(path, "rb");
    if (!f) { rt_log("[mods] the gate is on, but there is no plan: %s", path); return p; }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    rewind(f);
    char *text = size > 0 && size <= MAX_PLAN ? (char *)malloc((size_t)size + 1u) : NULL;
    const size_t got = text ? fread(text, 1, (size_t)size, f) : 0u;
    fclose(f);
    if (text) text[got] = '\0';
    if (!text || strncmp(text, "ff13mods\t1\n", 11) != 0) {
        rt_log("[mods] the plan cannot be read, nothing is changed: %s", path);
        free(text);
        return p;
    }
    p->gate = 1;
    for (char *line = text + 11; line; ) {
        char *end = strchr(line, '\n');
        if (end) *end++ = '\0';
        const size_t n = strlen(line);
        if (n && line[n - 1u] == '\r') line[n - 1u] = '\0';
        if (line[0]) parse_line(p, line);
        line = end;
    }
    free(text);
    return p;
}

/* ---- Files ------------------------------------------------------------------------------------------------------- */

static void start_file_mods(const Plan *p, const char *plan_path, const char *mods_dir, const char *white_data_dir) {
    /* The plan lies in <cache>/Mods/gate.plan. */
    char cache[1024];
    snprintf(cache, sizeof(cache), "%s", plan_path);
    for (int up = 0; up < 2; ++up) {
        char *slash = strrchr(cache, '/'), *back = strrchr(cache, '\\');
        if (back && (!slash || back > slash)) slash = back;
        if (!slash) return;
        *slash = '\0';
    }
    for (int i = 0; i < p->files; ++i) rt_log("[mods] file mod %d of %d: %s", i + 1, p->files, p->file[i]);
    rt_mods_files_init(mods_dir, white_data_dir, cache, (const char *const *)p->file, p->files);
    g_rt_mods_files = 1;
}

const RtModsOverlay *rt_mods_open(char *path, size_t path_size) {
    if (!g_rt_mods_files) return NULL;
    const RtModsOverlay *overlay = rt_mods_files_overlay(path);
    char other[1024];
    if (rt_mods_files_redirect(path, other, sizeof(other))) snprintf(path, path_size, "%s", other);
    return overlay;
}

/* ---- Values ------------------------------------------------------------------------------------------------------ */

/* The upper end keeps clear of the thunks at 0xFF000000. The pointers of a trainer are often not set yet (title screen) or
 * no longer valid, so every step is checked. */
static int readable(uint32_t va, uint32_t size) {
    return va >= 0x10000u && va < 0xFF000000u && size <= 0xFF000000u - va && rt_mem_is_valid_ptr(va, size);
}

static uint32_t find_address(const Data *d) {
    uint32_t at = d->base;
    if (d->offsets) {
        if (!readable(at, 4u)) return 0;
        at = M32(at);
        if (!at) return 0;
        for (int i = 0; i + 1 < d->offsets; ++i) {
            at += d->offset[i];
            if (!readable(at, 4u)) return 0;
            at = M32(at);
            if (!at) return 0;
        }
        at += d->offset[d->offsets - 1];
    }
    return readable(at, d->size) ? at : 0u;
}

static void write_value(Data *d) {
    if (!d->hold && d->written_at) return;
    const uint32_t at = find_address(d);
    if (!at) return;
    if (!d->hold) memcpy(d->before, MEM + at, d->size);
    if (memcmp(MEM + at, d->value, d->size) != 0) memcpy(MEM + at, d->value, d->size);
    d->written_at = at;
}

/* Only when the game still has our value at the same place: otherwise it went on with its own and would lose that. */
static void restore_value(Data *d) {
    if (d->hold || !d->written_at || find_address(d) != d->written_at) return;
    if (memcmp(MEM + d->written_at, d->value, d->size) == 0) memcpy(MEM + d->written_at, d->before, d->size);
    d->written_at = 0;
}

/* ---- Features ---------------------------------------------------------------------------------------------------- */

static void switch_off(Feature *f) {
    if (!f->active) return;
    for (int i = f->datas - 1; i >= 0; --i) restore_value(&f->data[i]);
    if (f->code_on) rt_mods_code_disable(f->id);
    f->code_on = f->active = 0;
    rt_log("[mods] off: %s (%s)", f->name, f->trainer);
}

/* Values the converted code has built in: writing them into guest memory would look right and change nothing. */
static const char *no_effect_there(const Feature *f) {
    for (int i = 0; i < f->datas; ++i) {
        const uint32_t va = f->data[i].base;
        if (f->data[i].offsets || va < TEXT_START || va >= DATA_START) continue;
        return va < RDATA_START ? "it writes into the game's code as if it were data" : "it changes a constant that is built into the converted code";
    }
    return NULL;
}

static int not_used(Feature *f, const char *why) {
    if (why != f->problem) snprintf(f->problem, sizeof(f->problem), "%s", why);
    rt_log("[mods] cannot be used: %s (%s): %s", f->name ? f->name : "?", f->trainer ? f->trainer : "?", why);
    return 0;
}

/* Marks the feature and everything it needs. 0: something is missing or damaged. */
static int want(Plan *p, Feature *f) {
    if (f->wanted) return 1;
    if (f->broken) return not_used(f, "its plan is damaged");
    const char *useless = no_effect_there(f);
    if (useless) return not_used(f, useless);
    if (f->visited) return not_used(f, "features need each other in a circle");
    f->visited = 1;
    const char *why = NULL;
    for (int i = 0; !why && i < f->needed; ++i) {
        Feature *other = find_feature(p, f->needs[i]);
        if (!other) why = "something it needs is missing";
        else if (!want(p, other)) why = other->problem;
    }
    f->visited = 0;
    if (why) return not_used(f, why);
    return f->wanted = 1;
}

static int switch_on(Plan *p, Feature *f) {
    if (f->active) return 1;
    if (!f->wanted) return 0;
    f->wanted = 0; /* one attempt */
    for (int i = 0; i < f->needed; ++i) {
        Feature *other = find_feature(p, f->needs[i]);
        if (!other || !switch_on(p, other)) return not_used(f, other ? other->problem : "something it needs is missing");
    }
    if (f->codes || f->caves) {
        char why[160] = "";
        f->id = ++g_last_id;
        if (!rt_mods_code_enable(f->id, f->code, f->codes, f->cave, f->caves, why, sizeof(why))) return not_used(f, why);
        f->code_on = 1;
    }
    f->active = 1;
    f->order  = ++g_last_order;
    rt_log("[mods] on: %s (%s), %d code changes, %d values", f->name, f->trainer, f->codes, f->datas);
    return 1;
}

/* Finds the features that stay on. Such a feature keeps what it remembers about the game's memory, so what it needs has to
 * stay as well: a script that is loaded again starts with fresh memory. */
static void find_kept(Plan *old, Plan *next) {
    for (int i = 0; i < old->features; ++i) {
        Feature *f = &old->feature[i];
        f->kept_as = NULL;
        for (int k = 0; f->active && !f->kept_as && k < next->features; ++k) {
            Feature *n = &next->feature[k];
            if (n->wanted && !n->visited && n->hash == f->hash) { f->kept_as = n; n->visited = 1; }
        }
    }
    for (int k = 0; k < next->features; ++k) next->feature[k].visited = 0;
    for (int again = 1; again; ) {
        again = 0;
        for (int i = 0; i < old->features; ++i) {
            Feature *f = &old->feature[i];
            for (int k = 0; f->kept_as && k < f->needed; ++k) {
                const Feature *other = find_feature(old, f->needs[k]);
                if (!other || !other->kept_as) { f->kept_as = NULL; again = 1; }
            }
        }
    }
}

static void publish_problems(const Plan *p) {
    size_t size = 1u;
    for (int i = 0; i < p->features; ++i) {
        const Feature *f = &p->feature[i];
        if (f->on && !f->active && f->trainer && f->name) size += strlen(f->trainer) + strlen(f->name) + strlen(f->problem) + 3u;
    }
    char *text = (char *)malloc(size);
    if (!text) return;
    size_t at = 0;
    text[0] = '\0';
    for (int i = 0; i < p->features; ++i) {
        const Feature *f = &p->feature[i];
        if (f->on && !f->active && f->trainer && f->name)
            at += (size_t)snprintf(text + at, size - at, "%s\t%s\t%s\n", f->trainer, f->name, f->problem);
    }
    rt_mutex_lock(&g_problems_lock);
    free(g_problems);
    g_problems = text;
    rt_mutex_unlock(&g_problems_lock);
}

void rt_mods_get_problems(char *out, size_t out_size) {
    rt_mutex_lock(&g_problems_lock);
    snprintf(out, out_size, "%s", g_problems ? g_problems : "");
    rt_mutex_unlock(&g_problems_lock);
}

static void change_plan(Plan *next) {
    Plan *old = g_plan;
    for (int i = 0; i < next->features; ++i)
        if (next->feature[i].on) want(next, &next->feature[i]);
    if (old) {
        find_kept(old, next);
        for (;;) {
            Feature *last = NULL;
            for (int i = 0; i < old->features; ++i) {
                Feature *f = &old->feature[i];
                if (f->active && !f->kept_as && (!last || f->order > last->order)) last = f;
            }
            if (!last) break;
            switch_off(last);
        }
        for (int i = 0; i < old->features; ++i) {
            Feature *f = &old->feature[i];
            if (!f->active) continue;
            Feature *same = f->kept_as;
            const Feature kept = *f, fresh = *same;
            *same = kept;
            same->plan_id = fresh.plan_id;
            same->on      = fresh.on;
            same->needs   = fresh.needs; /* ids of the new plan */
            same->needed  = fresh.needed;
            same->wanted  = 0;
            same->kept_as = NULL;
            *f = fresh;
            f->needs  = kept.needs;
            f->needed = kept.needed;
            f->active = f->code_on = 0;
        }
    }
    int work = 0;
    for (int i = 0; i < next->features; ++i)
        if (next->feature[i].on) switch_on(next, &next->feature[i]);
    for (int i = 0; i < next->features; ++i) work |= next->feature[i].active && next->feature[i].datas;
    g_plan = next;
    free_plan(old);
    publish_problems(next);
    __atomic_store_n(&g_rt_mods_frame_work, work, __ATOMIC_RELEASE);
}

void rt_mods_logic_frame(void) {
    if (__atomic_load_n(&g_next, __ATOMIC_ACQUIRE)) {
        /* The flag goes down first: a plan that arrives now raises it again. */
        __atomic_store_n(&g_rt_mods_frame_work, 0, __ATOMIC_SEQ_CST);
        Plan *next = __atomic_exchange_n(&g_next, NULL, __ATOMIC_ACQ_REL);
        if (next) change_plan(next);
        if (__atomic_load_n(&g_next, __ATOMIC_ACQUIRE)) __atomic_store_n(&g_rt_mods_frame_work, 1, __ATOMIC_RELEASE);
    }
    for (int i = 0; g_plan && i < g_plan->features; ++i) {
        Feature *f = &g_plan->feature[i];
        for (int k = 0; f->active && k < f->datas; ++k) write_value(&f->data[k]);
    }
}

static void hand_over(Plan *p) {
    free_plan(__atomic_exchange_n(&g_next, p, __ATOMIC_ACQ_REL));
    __atomic_store_n(&g_rt_mods_frame_work, 1, __ATOMIC_SEQ_CST);
}

void rt_mods_request_reload(int gate_on, const char *plan_path) {
    Plan *p = read_plan(gate_on, plan_path);
    if (p) hand_over(p);
}

void rt_mods_init(const char *mods_dir, const char *white_data_dir) {
    const char *gate = getenv("FF13_MODS_GATE"), *path = getenv("FF13_MODS_PLAN");
    rt_mutex_init(&g_problems_lock);
    Plan *p = read_plan(gate && strcmp(gate, "1") == 0, path);
    if (!p || !p->gate) { free_plan(p); return; }
    int on = 0;
    for (int i = 0; i < p->features; ++i) {
        on += p->feature[i].on;
        g_plan_has_code |= p->feature[i].codes > 0 || p->feature[i].caves > 0;
    }
    rt_log("[mods] gate on: %d file mods, %d of %d trainer features", p->files, on, p->features);
    if (p->files) start_file_mods(p, path, mods_dir, white_data_dir);
    if (on) hand_over(p);
    else free_plan(p);
}

void rt_mods_program_loaded(void) {
    if (g_plan_has_code && !rt_mods_code_prepare()) rt_log("[mods] code changes are not possible here");
}
