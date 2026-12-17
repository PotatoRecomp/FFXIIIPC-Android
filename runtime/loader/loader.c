/* PE32 image loader for ffxiiiimg.exe with mandatory SHA-256 verification,
 * section mapping, static .tls directory parsing, and 271-entry IAT binding.
 */
#include "rt.h"
#include "sha256.h"
#include "ff13_iat.h"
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

/* Removed from the history: rd32(). Taken over from another project, rewritten later. */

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
}
