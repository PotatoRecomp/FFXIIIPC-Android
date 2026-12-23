/* PE32 image loader for ffxiiiimg.exe with mandatory SHA-256 verification,
 * section mapping, static .tls directory parsing, and 271-entry IAT binding.
 */
#include "rt.h"
#include "sha256.h"
#include "ff13_iat.h"
#include "bink2_iat.h"
#include <string.h>

uint32_t g_image_size = 0;
uint32_t g_entry_va = 0;
uint32_t g_tls_raw_start = 0;
uint32_t g_tls_raw_end = 0;
uint32_t g_tls_zero_size = 0;
uint32_t g_tls_index_va = 0;

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p) {
    return rd16(p) | (uint32_t)rd16(p + 2) << 16;
}

void rt_load_ff13_pe(const char *exe_path) {
    FILE *f = fopen(exe_path, "rb");
    if (!f) {
        rt_fatal("cannot open target executable: %s", exe_path);
    }

    fseek(f, 0, SEEK_END);
    long fsize_long = ftell(f);
    if (fsize_long <= 0) {
        fclose(f);
        rt_fatal("invalid file size for %s", exe_path);
    }
    size_t fsize = (size_t)fsize_long;
    fseek(f, 0, SEEK_SET);

    uint8_t *buf = (uint8_t *)malloc(fsize);
    if (!buf) {
        fclose(f);
        rt_fatal("out of host memory reading %s (%zu bytes)", exe_path, fsize);
    }
    if (fread(buf, 1, fsize, f) != fsize) {
        free(buf);
        fclose(f);
        rt_fatal("short read while reading %s", exe_path);
    }
    fclose(f);

    /* Mandatory SHA-256 verification against verified PC build. */
    Sha256Ctx sha;
    uint8_t digest[32];
    char hex[65];
    sha256_init(&sha);
    sha256_update(&sha, buf, fsize);
    sha256_final(&sha, digest);
    sha256_hex_upper(digest, hex);

    if (strcmp(hex, FF13_EXPECTED_SHA256) != 0) {
        free(buf);
        rt_fatal("SHA-256 mismatch for %s:\n  got:      %s\n  expected: %s",
                 exe_path, hex, FF13_EXPECTED_SHA256);
    }
    LOG("[loader] SHA-256 verified: %s (%zu bytes)", hex, fsize);

    if (fsize < 0x100u || buf[0] != 'M' || buf[1] != 'Z') {
        free(buf);
        rt_fatal("not a valid MZ/PE executable: %s", exe_path);
    }
    uint32_t pe_off = rd32(buf + 0x3Cu);
    if (pe_off + 24u + 96u > fsize || rd32(buf + pe_off) != 0x00004550u) {
        free(buf);
        rt_fatal("invalid PE signature in %s", exe_path);
    }

    uint16_t machine = rd16(buf + pe_off + 4u);
    uint16_t nsec = rd16(buf + pe_off + 6u);
    uint16_t optsz = rd16(buf + pe_off + 20u);
    const uint8_t *opt = buf + pe_off + 24u;
    uint16_t magic = rd16(opt + 0u);
    if (machine != 0x014Cu || magic != 0x010Bu) {
        free(buf);
        rt_fatal("expected PE32 x86-32 binary (machine=0x%04X magic=0x%04X)", machine, magic);
    }

    uint32_t entry_rva = rd32(opt + 16u);
    uint32_t image_base = rd32(opt + 28u);
    uint32_t size_of_image = rd32(opt + 56u);
    uint32_t size_of_headers = rd32(opt + 60u);

    if (image_base != FF13_IMAGE_BASE) {
        free(buf);
        rt_fatal("unexpected ImageBase 0x%08X (expected 0x%08X)", image_base, FF13_IMAGE_BASE);
    }
    g_image_size = size_of_image;
    g_entry_va = image_base + entry_rva;

    /* Commit entire PE image range in guest memory and zero-initialize (covers .bss). */
    if (!rt_mem_commit(image_base, size_of_image)) {
        free(buf);
        rt_fatal("failed to commit PE image [0x%08X, +0x%08X)", image_base, size_of_image);
    }
    memset(MEM + image_base, 0, size_of_image);
    memcpy(MEM + image_base, buf, size_of_headers);

    /* Map all PE sections. */
    const uint8_t *sec = opt + optsz;
#ifdef FF13_ABI_CHECK
    uint32_t ro_lo = 0u, ro_hi = 0u;
#endif
    for (uint16_t i = 0; i < nsec; ++i, sec += 40u) {
        char name[9];
        memcpy(name, sec, 8);
        name[8] = '\0';
        uint32_t vsz = rd32(sec + 8u);
        uint32_t rva = rd32(sec + 12u);
        uint32_t rawsz = rd32(sec + 16u);
        uint32_t rawoff = rd32(sec + 20u);
        if (strcmp(name, ".bind") == 0) {
            free(buf);
            rt_fatal("refusing to load SteamStub-packed binary (.bind section found)");
        }
        uint32_t copy_len = rawsz;
        if (vsz > 0 && vsz < copy_len) copy_len = vsz;
        if (copy_len > 0) {
            if ((uint64_t)rawoff + copy_len > fsize || (uint64_t)rva + copy_len > size_of_image) {
                free(buf);
                rt_fatal("section %s out of bounds", name);
            }
            memcpy(MEM + image_base + rva, buf + rawoff, copy_len);
        }
        LOG("[loader] section %-8s VA=0x%08X vsize=0x%08X raw=0x%08X",
            name, image_base + rva, vsz, rawsz);
#ifdef FF13_ABI_CHECK
        uint32_t iat_end = g_ff13_imports[g_ff13_import_count - 1u].iat_va + 4u;
        if (iat_end > image_base + rva && iat_end <= image_base + rva + vsz) {
            ro_lo = (iat_end + 0xFFFu) & ~0xFFFu;
            ro_hi = (image_base + rva + vsz) & ~0xFFFu;
        }
#endif
    }

    /* Parse static TLS directory (DataDirectory[9]) for __declspec(thread) support. */
    uint32_t tls_rva = rd32(opt + 96u + 9u * 8u);
    uint32_t tls_sz = rd32(opt + 96u + 9u * 8u + 4u);
    if (tls_rva && tls_sz >= 24u) {
        uint32_t td = image_base + tls_rva;
        g_tls_raw_start = M32(td + 0u);
        g_tls_raw_end   = M32(td + 4u);
        g_tls_index_va  = M32(td + 8u);
        uint32_t cb_va  = M32(td + 12u);
        g_tls_zero_size = M32(td + 16u);
        if (g_tls_index_va >= image_base && g_tls_index_va < image_base + size_of_image) {
            M32(g_tls_index_va) = 0u; /* Set MSVC _tls_index = 0 */
        }
        uint32_t first_cb = (cb_va >= image_base && cb_va < image_base + size_of_image) ? M32(cb_va) : 0u;
        LOG("[loader] static TLS: raw=[0x%08X..0x%08X) (%u B) zero=%u index_va=0x%08X first_cb=0x%08X",
            g_tls_raw_start, g_tls_raw_end,
            (g_tls_raw_end > g_tls_raw_start) ? (g_tls_raw_end - g_tls_raw_start) : 0u,
            g_tls_zero_size, g_tls_index_va, first_cb);
    }

    free(buf);

    /* Bind all 271 static imports from generated/lifted/ff13_iat.c (ordinals already resolved). */
    for (unsigned i = 0; i < g_ff13_import_count; ++i) {
        const FF13ImportEntry *imp = &g_ff13_imports[i];
        M32(imp->iat_va) = rt_import(imp->dll, imp->name);
    }
    LOG("[loader] bound %u IAT entries; EntryVA=0x%08X (expected 0x%08X)",
        g_ff13_import_count, g_entry_va, FF13_ENTRY_VA);
#ifdef FF13_ABI_CHECK
    /* lift_opt.py turns reads of .rdata after the import table into constants: make any write there fault. */
    LOG("[abi] read-only data 0x%08X..0x%08X write-protected: %d", ro_lo, ro_hi, rt_mem_protect_read(ro_lo, ro_hi - ro_lo));
#endif
}

static int g_bink2_loaded = 0;

int rt_bink2_is_loaded(void) {
    return g_bink2_loaded;
}

int rt_load_bink2_pe(const char *bin_dir, CPU *c) {
    g_bink2_loaded = 0;
    if (!bin_dir || !bin_dir[0] || !c) return 0;

    char dll_path[1200];
#ifdef _WIN32
    snprintf(dll_path, sizeof(dll_path), "%s\\bink2w32.dll", bin_dir);
#else
    snprintf(dll_path, sizeof(dll_path), "%s/bink2w32.dll", bin_dir);
#endif
    FILE *f = fopen(dll_path, "rb");
    if (!f) {
        LOG("[bink2] %s not found; staying in 1-frame skip fallback mode", dll_path);
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long flen = ftell(f);
    if (flen <= 0) { fclose(f); return 0; }
    size_t fsize = (size_t)flen;
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc(fsize);
    if (!buf || fread(buf, 1, fsize, f) != fsize) {
        free(buf);
        fclose(f);
        return 0;
    }
    fclose(f);

    Sha256Ctx sha;
    uint8_t digest[32];
    char hex[65];
    sha256_init(&sha);
    sha256_update(&sha, buf, fsize);
    sha256_final(&sha, digest);
    sha256_hex_upper(digest, hex);
    if (strcmp(hex, BINK2_EXPECTED_SHA256) != 0) {
        LOG("[bink2] SHA-256 mismatch for %s (got %s); using skip fallback", dll_path, hex);
        free(buf);
        return 0;
    }

    uint32_t pe_off = rd32(buf + 0x3Cu);
    uint16_t nsec   = rd16(buf + pe_off + 6u);
    uint16_t optsz  = rd16(buf + pe_off + 20u);
    const uint8_t *opt = buf + pe_off + 24u;
    uint32_t orig_base = rd32(opt + 28u);
    uint32_t img_sz    = rd32(opt + 56u);
    uint32_t hdr_sz    = rd32(opt + 60u);
    if (img_sz != BINK2_IMAGE_SIZE) {
        LOG("[bink2] unexpected SizeOfImage 0x%X; using skip fallback", img_sz);
        free(buf);
        return 0;
    }
    if (!rt_mem_commit(BINK2_IMAGE_BASE, BINK2_IMAGE_SIZE)) {
        LOG("[bink2] failed to commit guest range [0x%08X, +0x%X)", BINK2_IMAGE_BASE, BINK2_IMAGE_SIZE);
        free(buf);
        return 0;
    }
    memset(MEM + BINK2_IMAGE_BASE, 0, BINK2_IMAGE_SIZE);
    memcpy(MEM + BINK2_IMAGE_BASE, buf, hdr_sz);

    const uint8_t *sec = opt + optsz;
    for (uint16_t i = 0; i < nsec; ++i, sec += 40u) {
        uint32_t vsz    = rd32(sec + 8u);
        uint32_t rva    = rd32(sec + 12u);
        uint32_t rawsz  = rd32(sec + 16u);
        uint32_t rawoff = rd32(sec + 20u);
        uint32_t copy_len = (vsz > 0 && vsz < rawsz) ? vsz : rawsz;
        if (copy_len > 0 && (uint64_t)rawoff + copy_len <= fsize && (uint64_t)rva + copy_len <= BINK2_IMAGE_SIZE) {
            memcpy(MEM + BINK2_IMAGE_BASE + rva, buf + rawoff, copy_len);
        }
    }

    /* Apply IMAGE_REL_BASED_HIGHLOW relocations (0x10000000 -> 0x04000000). */
    uint32_t delta   = (uint32_t)(BINK2_IMAGE_BASE - orig_base);
    uint32_t rel_rva = rd32(opt + 96u + 5u * 8u);
    uint32_t rel_sz  = rd32(opt + 96u + 5u * 8u + 4u);
    uint32_t applied = 0;
    uint32_t off = rel_rva, end = rel_rva + rel_sz;
    while (off + 8u <= end && off + 8u <= BINK2_IMAGE_SIZE) {
        uint32_t page_rva = M32(BINK2_IMAGE_BASE + off);
        uint32_t blk_sz   = M32(BINK2_IMAGE_BASE + off + 4u);
        if (blk_sz < 8u) break;
        uint32_t nent = (blk_sz - 8u) / 2u;
        for (uint32_t j = 0; j < nent; ++j) {
            uint16_t ent = M16(BINK2_IMAGE_BASE + off + 8u + j * 2u);
            if ((ent >> 12) == 3u) {
                uint32_t va = BINK2_IMAGE_BASE + page_rva + (ent & 0xFFFu);
                M32(va) = M32(va) + delta;
                applied++;
            }
        }
        off += blk_sz;
    }
    free(buf);

    /* Bind bink2w32.dll's own IAT (silent opt-check for unused GDI/waveOut imports). */
    unsigned bound_ok = 0;
    for (unsigned i = 0; i < g_bink2_import_count; ++i) {
        const FF13ImportEntry *imp = &g_bink2_imports[i];
        uint32_t t = rt_import_opt(imp->dll, imp->name);
        if (t) {
            M32(imp->iat_va) = t;
            bound_ok++;
        } else {
            M32(imp->iat_va) = rt_import(imp->dll, imp->name);
        }
    }

    g_bink2_loaded = 1;
    uint32_t dll_args[3] = { BINK2_IMAGE_BASE, 1u /* DLL_PROCESS_ATTACH */, 0u };
    uint32_t ok = rt_invoke(c, BINK2_ENTRY_VA, 3, dll_args);
    LOG("[bink2] statically recompiled bink2w32.dll loaded @ 0x%08X (%u relocs, %u/%u imports, DllMain=%u)",
        BINK2_IMAGE_BASE, applied, bound_ok, g_bink2_import_count, ok);
    return 1;
}
