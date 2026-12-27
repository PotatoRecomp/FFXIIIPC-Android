/* Shared Android big.LITTLE CPU topology detection for runtime & DXVK workers.
 *
 * Uses a 3-tier strategy so heterogeneous SoCs whose big and LITTLE clusters share the same
 * max frequency (e.g. Unisoc T606: 2x Cortex-A75 @ 1.6 GHz + 6x Cortex-A55 @ 1.6 GHz) or
 * restrict cpufreq sysfs via SELinux still accurately pin T1 to big cores and isolate
 * background shader-compiler threads to LITTLE cores:
 *   1. /sys/devices/system/cpu/cpuN/cpu_capacity       (Linux EAS capacity, 0..1024)
 *   2. /sys/devices/system/cpu/cpuN/cpufreq/{cpuinfo,scaling}_max_freq
 *   3. /sys/devices/system/cpu/cpuN/regs/identification/midr_el1 + /proc/cpuinfo (CPU part)
 */
#ifndef FF13_ANDROID_CPU_TOPOLOGY_H
#define FF13_ANDROID_CPU_TOPOLOGY_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include <sched.h>
#include <unistd.h>
#endif

enum { FF13_TOPO_MAX_CPUS = 32 };

/* Guest workers stay on the big cluster only when it has >= 4 cores and the LITTLE cores are really slow
 * (A55/A510 class, e.g. Dimensity 7300). On all-big SoCs (e.g. Dimensity 8500) pinning made T1,
 * DxvkCsThread and every worker share 4 cores while the other 4 fast cores stayed idle. */
enum { FF13_TOPO_STRONG_LITTLE_PCT = 50 };

static inline int ff13_should_pin_workers_big(int nbig, int little_cap_pct) {
    return (nbig >= 4 && little_cap_pct < FF13_TOPO_STRONG_LITTLE_PCT) ? 1 : 0;
}

typedef struct FF13CpuTopologyInput {
    int      ncpu;
    long     cap[FF13_TOPO_MAX_CPUS];
    long     khz[FF13_TOPO_MAX_CPUS];
    uint32_t part[FF13_TOPO_MAX_CPUS];
} FF13CpuTopologyInput;

typedef struct FF13CpuTopologyResult {
    int         has_split;
    uint32_t    big_mask;
    uint32_t    little_mask;
    int         nbig;
    int         nlittle;
    long        max_cap;
    long        max_khz;
    int         little_cap_pct;  /* weakest LITTLE core in % of the fastest core; 0 = cpu_capacity unavailable */
    const char *method;
} FF13CpuTopologyResult;

static inline int ff13_cpu_part_tier(uint32_t part) {
    switch (part) {
        /* Known ARM / Qualcomm LITTLE efficiency cores */
        case 0xD03u: /* Cortex-A53 */
        case 0xD05u: /* Cortex-A55 */
        case 0xD46u: /* Cortex-A510 */
        case 0xD80u: /* Cortex-A520 */
        case 0x801u: /* Kryo 2xx Silver */
        case 0x803u: /* Kryo 3xx Silver */
        case 0x805u: /* Kryo 4xx Silver */
            return 1;
        /* Known ARM / Qualcomm Mid / Big / Prime performance cores */
        case 0xD07u: /* Cortex-A57 */
        case 0xD08u: /* Cortex-A72 */
        case 0xD09u: /* Cortex-A73 */
        case 0xD0Au: /* Cortex-A75 */
        case 0xD0Bu: /* Cortex-A76 */
        case 0xD0Du: /* Cortex-A77 */
        case 0xD0Eu: /* Cortex-A76AE */
        case 0xD41u: /* Cortex-A78 */
        case 0xD42u: /* Cortex-A78AE */
        case 0xD44u: /* Cortex-X1 */
        case 0xD47u: /* Cortex-A710 */
        case 0xD48u: /* Cortex-X2 */
        case 0xD4Bu: /* Cortex-A78C */
        case 0xD4Du: /* Cortex-A715 */
        case 0xD4Eu: /* Cortex-X3 */
        case 0xD81u: /* Cortex-A720 */
        case 0xD82u: /* Cortex-X4 */
        case 0xD85u: /* Cortex-X925 */
        case 0xD87u: /* Cortex-A725 */
        case 0x800u: /* Kryo 2xx Gold */
        case 0x802u: /* Kryo 3xx Gold */
        case 0x804u: /* Kryo 4xx Gold */
            return 2;
        default:
            return 0;
    }
}

static inline void ff13_parse_proc_cpuinfo_buf(const char *buf, int ncpu, uint32_t *parts_out) {
    if (!buf || !parts_out || ncpu <= 0) return;
    if (ncpu > FF13_TOPO_MAX_CPUS) ncpu = FF13_TOPO_MAX_CPUS;

    int cur_cpu = -1;
    const char *p = buf;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);

        if (len >= 9 && strncmp(p, "processor", 9) == 0) {
            const char *colon = (const char *)memchr(p, ':', len);
            if (colon) {
                int idx = atoi(colon + 1);
                cur_cpu = (idx >= 0 && idx < ncpu) ? idx : -1;
            }
        } else if (cur_cpu >= 0 && len >= 8 && strncmp(p, "CPU part", 8) == 0) {
            const char *colon = (const char *)memchr(p, ':', len);
            if (colon && parts_out[cur_cpu] == 0u) {
                unsigned long v = strtoul(colon + 1, NULL, 0);
                if (v > 0ul && v <= 0xFFFul) {
                    parts_out[cur_cpu] = (uint32_t)v;
                }
            }
        }

        if (!eol) break;
        p = eol + 1;
    }
}

static inline void ff13_classify_cpu_topology(const FF13CpuTopologyInput *in,
                                              FF13CpuTopologyResult *out) {
    memset(out, 0, sizeof(*out));
    out->method = "uniform";
    if (!in || in->ncpu <= 0) return;

    int ncpu = in->ncpu;
    if (ncpu > FF13_TOPO_MAX_CPUS) ncpu = FF13_TOPO_MAX_CPUS;

    uint32_t all_mask = (ncpu == 32) ? 0xFFFFFFFFu : ((1u << ncpu) - 1u);
    out->big_mask = all_mask;
    out->little_mask = all_mask;

    long max_cap = -1, min_cap = -1;
    int valid_cap = 0;
    long max_khz = -1, min_khz = -1;
    int valid_khz = 0;
    int valid_part = 0;

    for (int i = 0; i < ncpu; ++i) {
        if (in->cap[i] > 0) {
            valid_cap++;
            if (max_cap < 0 || in->cap[i] > max_cap) max_cap = in->cap[i];
            if (min_cap < 0 || in->cap[i] < min_cap) min_cap = in->cap[i];
        }
        if (in->khz[i] > 0) {
            valid_khz++;
            if (max_khz < 0 || in->khz[i] > max_khz) max_khz = in->khz[i];
            if (min_khz < 0 || in->khz[i] < min_khz) min_khz = in->khz[i];
        }
        if (in->part[i] != 0u) {
            valid_part++;
        }
    }
    out->max_cap = max_cap > 0 ? max_cap : 0;
    out->max_khz = max_khz > 0 ? max_khz : 0;

    /* Tier 1: Linux EAS cpu_capacity (handles equal-clock big.LITTLE & 1+3+4 tri-clusters). */
    if (valid_cap == ncpu && max_cap > 0 && min_cap < max_cap) {
        uint32_t big_m = 0u, lit_m = 0u;
        int nbig = 0, nlit = 0;
        for (int i = 0; i < ncpu; ++i) {
            if (in->cap[i] * 100 >= max_cap * 75) {
                big_m |= (1u << i);
                nbig++;
            } else {
                lit_m |= (1u << i);
                nlit++;
            }
        }
        if (nbig == ncpu || nlit == 0) {
            big_m = 0u; lit_m = 0u; nbig = 0; nlit = 0;
            for (int i = 0; i < ncpu; ++i) {
                if (in->cap[i] >= max_cap) {
                    big_m |= (1u << i);
                    nbig++;
                } else {
                    lit_m |= (1u << i);
                    nlit++;
                }
            }
        }
        if (nbig > 0 && nlit > 0) {
            out->has_split = 1;
            out->big_mask = big_m;
            out->little_mask = lit_m;
            out->nbig = nbig;
            out->nlittle = nlit;
            out->little_cap_pct = (int)(min_cap * 100 / max_cap);
            out->method = "cpu_capacity";
            return;
        }
    }

    /* Tier 2: cpufreq max_freq (handles frequency-asymmetric clusters when cpu_capacity is absent). */
    if (valid_khz == ncpu && max_khz > 0 && min_khz < max_khz) {
        uint32_t big_m = 0u, lit_m = 0u;
        int nbig = 0, nlit = 0;
        for (int i = 0; i < ncpu; ++i) {
            if (in->khz[i] * 100 >= max_khz * 85) {
                big_m |= (1u << i);
                nbig++;
            } else {
                lit_m |= (1u << i);
                nlit++;
            }
        }
        if (nbig == ncpu || nlit == 0) {
            big_m = 0u; lit_m = 0u; nbig = 0; nlit = 0;
            for (int i = 0; i < ncpu; ++i) {
                if (in->khz[i] >= max_khz) {
                    big_m |= (1u << i);
                    nbig++;
                } else {
                    lit_m |= (1u << i);
                    nlit++;
                }
            }
        }
        if (nbig > 0 && nlit > 0) {
            out->has_split = 1;
            out->big_mask = big_m;
            out->little_mask = lit_m;
            out->nbig = nbig;
            out->nlittle = nlit;
            out->method = "max_freq";
            return;
        }
    }

    /* Tier 3: ARM MIDR / /proc/cpuinfo CPU part (handles equal-clock & SELinux-blocked sysfs). */
    if (valid_part == ncpu) {
        int has_known_little = 0;
        int has_non_little = 0;
        for (int i = 0; i < ncpu; ++i) {
            int tier = ff13_cpu_part_tier(in->part[i]);
            if (tier == 1) has_known_little = 1;
            else if (tier == 2 || in->part[i] != 0u) has_non_little = 1;
        }
        if (has_known_little && has_non_little) {
            uint32_t big_m = 0u, lit_m = 0u;
            int nbig = 0, nlit = 0;
            for (int i = 0; i < ncpu; ++i) {
                if (ff13_cpu_part_tier(in->part[i]) == 1) {
                    lit_m |= (1u << i);
                    nlit++;
                } else {
                    big_m |= (1u << i);
                    nbig++;
                }
            }
            if (nbig > 0 && nlit > 0) {
                out->has_split = 1;
                out->big_mask = big_m;
                out->little_mask = lit_m;
                out->nbig = nbig;
                out->nlittle = nlit;
                out->method = "cpu_part";
                return;
            }
        }
    }
}

/* What [perf-cpu] knows. Clocks in MHz, 0: could not be read. */
typedef struct {
    int  cpu;                       /* core of the main thread */
    long now, lowest, highest;      /* its clock, and the range since the last line */
    long limit;                     /* how far the system lets that core go: lower on a hot phone */
    long max;                       /* how far it can go */
    int  temp_tenths, heat_status;  /* battery, and PowerManager.getCurrentThermalStatus(); -1: not reported */
} FF13CpuClock;

/* Some phones keep the limit from apps (seen on MediaTek). The line then says so, instead of a limit of 0 MHz. */
static inline void ff13_format_cpu_clock(char *out, size_t size, const FF13CpuClock *c) {
    char now[64], limit[64], heat[64];
    if (c->now > 0) snprintf(now, sizeof(now), " at %ld MHz (%ld to %ld)", c->now, c->lowest, c->highest);
    else            snprintf(now, sizeof(now), ", clock not readable");
    if (c->limit > 0 && c->max > 0) snprintf(limit, sizeof(limit), "limit %ld of %ld MHz", c->limit, c->max);
    else if (c->limit > 0)          snprintf(limit, sizeof(limit), "limit %ld MHz", c->limit);
    else if (c->max > 0)            snprintf(limit, sizeof(limit), "limit not readable, maximum %ld MHz", c->max);
    else                            snprintf(limit, sizeof(limit), "limit not readable");
    if (c->heat_status < 0) heat[0] = '\0';
    else snprintf(heat, sizeof(heat), ", battery %.1f C, heat status %d", (double)c->temp_tenths / 10.0, c->heat_status);
    snprintf(out, size, "main thread on cpu%d%s, %s%s", c->cpu, now, limit, heat);
}

#ifdef __ANDROID__
static inline long ff13_read_sysfs_long(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    long v = 0;
    if (fscanf(f, "%ld", &v) != 1) v = 0;
    fclose(f);
    return v;
}

static inline uint32_t ff13_read_sysfs_midr_part(int cpu) {
    char path[128];
    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/regs/identification/midr_el1", cpu);
    FILE *f = fopen(path, "r");
    if (!f) return 0u;
    unsigned long long midr = 0ull;
    if (fscanf(f, "%llx", &midr) != 1) midr = 0ull;
    fclose(f);
    return (uint32_t)((midr >> 4) & 0xFFFull);
}

static inline void ff13_detect_android_cpu_topology(FF13CpuTopologyResult *out) {
    FF13CpuTopologyInput in;
    memset(&in, 0, sizeof(in));

    int ncpu = (int)sysconf(_SC_NPROCESSORS_CONF);
    if (ncpu <= 0) ncpu = 1;
    if (ncpu > FF13_TOPO_MAX_CPUS) ncpu = FF13_TOPO_MAX_CPUS;
    in.ncpu = ncpu;

    int missing_part = 0;
    for (int i = 0; i < ncpu; ++i) {
        char path[128];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", i);
        in.cap[i] = ff13_read_sysfs_long(path);

        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
        in.khz[i] = ff13_read_sysfs_long(path);
        if (in.khz[i] <= 0) {
            snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", i);
            in.khz[i] = ff13_read_sysfs_long(path);
        }

        in.part[i] = ff13_read_sysfs_midr_part(i);
        if (in.part[i] == 0u) missing_part = 1;
    }

    if (missing_part) {
        FILE *f = fopen("/proc/cpuinfo", "r");
        if (f) {
            char buf[16384];
            size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            buf[n] = '\0';
            fclose(f);
            ff13_parse_proc_cpuinfo_buf(buf, ncpu, in.part);
        }
    }

    ff13_classify_cpu_topology(&in, out);
}

static inline void ff13_mask_to_cpuset(uint32_t mask, int ncpu, cpu_set_t *set) {
    CPU_ZERO(set);
    if (ncpu > FF13_TOPO_MAX_CPUS) ncpu = FF13_TOPO_MAX_CPUS;
    for (int i = 0; i < ncpu; ++i) {
        if ((mask & (1u << i)) != 0u) {
            CPU_SET(i, set);
        }
    }
}
#endif

#endif /* FF13_ANDROID_CPU_TOPOLOGY_H */
