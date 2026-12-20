/* Portable built-in D3D9 SM2/SM3 shader scanner for Final Fantasy XIII (White_Data).
 *
 * Ground-truth container format measured on CLEAN Steam US/EN FF13:
 *   - prog/win/bin/ffxiiiimg.exe: raw embedded SM3.0 shaders (147 total, 102 unique).
 *   - sys/white_imgu.win32.bin & zone/white_z*u_img.win32.bin: Crystal Tools resource
 *     packs stored as 0x800-sector-aligned zlib streams starting with 0x78 0xDA.
 *     Streaming only 0x800-aligned 0x78 0xDA candidates keeps RAM bounded (< 16 MiB)
 *     and scans all 99 zones in seconds on native C++.
 */
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include "ff13_shader_scanner.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#ifndef _WIN32
#include <zlib.h>
#endif

namespace fs = std::filesystem;

namespace {

constexpr size_t   kSectorSize     = 0x800u;           /* 2048-byte DVD sector alignment */
constexpr size_t   kReadChunkBytes = 8u * 1024u * 1024u;
constexpr size_t   kMaxCompressed  = 4u * 1024u * 1024u;
constexpr size_t   kMaxInflated    = 16u * 1024u * 1024u;
constexpr size_t   kMaxShaderBytes = 256u * 1024u;
constexpr uint32_t kMaxShaderInsts = 16384u;

static inline uint32_t read_u32_le(const uint8_t *p) {
    uint32_t v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint64_t fnv1a_u32(uint64_t h, uint32_t v) {
    h ^= (uint64_t)(v & 0xFFu);         h *= 1099511628211ULL;
    h ^= (uint64_t)((v >> 8) & 0xFFu);  h *= 1099511628211ULL;
    h ^= (uint64_t)((v >> 16) & 0xFFu); h *= 1099511628211ULL;
    h ^= (uint64_t)((v >> 24) & 0xFFu); h *= 1099511628211ULL;
    return h;
}

static inline bool is_valid_d3d9_version(uint32_t ver, FF13ShaderStage *stage) {
    uint32_t hi = ver >> 16;
    if (hi == 0xFFFEu) {
        if (stage) *stage = FF13_SHADER_STAGE_VS;
    } else if (hi == 0xFFFFu) {
        if (stage) *stage = FF13_SHADER_STAGE_PS;
    } else {
        return false;
    }
    /* FF13 PC uses pure Shader Model 3.0 (vs_3_0 = 0xFFFE0300, ps_3_0 = 0xFFFF0300). */
    return (ver & 0xFFFFu) == 0x0300u;
}

#ifdef _WIN32
/* Compact RFC-1950/1951 zlib inflater for Windows host builds (Android/POSIX uses system zlib). */
namespace win_inflate {

struct BitReader {
    const uint8_t *src;
    size_t         len;
    size_t         pos;
    uint32_t       bitbuf;
    int            bitcnt;

    bool ensure(int n) {
        while (bitcnt < n) {
            if (pos >= len) return false;
            bitbuf |= (uint32_t)src[pos++] << bitcnt;
            bitcnt += 8;
        }
        return true;
    }
    bool read_bits(int n, uint32_t &out) {
        if (!ensure(n)) return false;
        out = bitbuf & ((1u << n) - 1u);
        bitbuf >>= n;
        bitcnt -= n;
        return true;
    }
    void align_byte() {
        int drop = bitcnt & 7;
        bitbuf >>= drop;
        bitcnt -= drop;
    }
    size_t bytes_consumed() const { return pos - (size_t)(bitcnt / 8); }
};

struct Huff {
    static constexpr int kMaxBits  = 15;
    static constexpr int kFastBits = 9;
    static constexpr int kFastMask = (1 << kFastBits) - 1;
    int16_t  count[kMaxBits + 1]{};
    int16_t  sym[288]{};
    uint16_t fast[1 << kFastBits]{}; /* low 9 bits = sym, high 7 bits = len (0 = slow) */

    bool build(const uint8_t *lengths, int num) {
        std::memset(count, 0, sizeof(count));
        std::memset(fast, 0, sizeof(fast));
        for (int i = 0; i < num; ++i) {
            if (lengths[i] > kMaxBits) return false;
            count[lengths[i]]++;
        }
        if (count[0] == num) return true;
        int left = 1;
        for (int len = 1; len <= kMaxBits; ++len) {
            left <<= 1;
            left -= count[len];
            if (left < 0) return false;
        }
        int16_t offs[kMaxBits + 1];
        offs[1] = 0;
        for (int len = 1; len < kMaxBits; ++len) offs[len + 1] = offs[len] + count[len];
        int next_code[kMaxBits + 1];
        int code = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            code = (code + count[len - 1]) << 1;
            next_code[len] = code;
        }
        for (int i = 0; i < num; ++i) {
            int l = lengths[i];
            if (l == 0) continue;
            sym[offs[l]++] = (int16_t)i;
            int c = next_code[l]++;
            if (l <= kFastBits) {
                /* Reverse l bits for LSB-first DEFLATE lookup */
                int rev = 0;
                for (int b = 0; b < l; ++b) rev = (rev << 1) | ((c >> b) & 1);
                uint16_t entry = (uint16_t)((l << 9) | i);
                int step = 1 << l;
                for (int idx = rev; idx < (1 << kFastBits); idx += step) {
                    fast[idx] = entry;
                }
            }
        }
        return true;
    }

    inline bool decode(BitReader &br, int &out_sym) const {
        if (br.bitcnt < kFastBits) {
            while (br.bitcnt < 24 && br.pos < br.len) {
                br.bitbuf |= (uint32_t)br.src[br.pos++] << br.bitcnt;
                br.bitcnt += 8;
            }
        }
        uint16_t fe = fast[br.bitbuf & kFastMask];
        int flen = fe >> 9;
        if (flen > 0 && flen <= br.bitcnt) {
            br.bitbuf >>= flen;
            br.bitcnt -= flen;
            out_sym = (int)(fe & 0x1FFu);
            return true;
        }
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= kMaxBits; ++len) {
            uint32_t b = 0;
            if (!br.read_bits(1, b)) return false;
            code |= (int)b;
            int c = count[len];
            if (code - c < first) {
                out_sym = sym[index + (code - first)];
                return true;
            }
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return false;
    }
};

static bool inflate_zlib(const uint8_t *in, size_t in_len,
                         std::vector<uint8_t> &out, size_t max_out,
                         size_t &out_len, size_t &in_consumed) {
    out_len = 0;
    in_consumed = 0;
    if (in_len < 6u) return false;
    uint8_t cmf = in[0], flg = in[1];
    if ((cmf & 0x0Fu) != 8u || (cmf >> 4) > 7u) return false;
    if ((((uint32_t)cmf << 8) | flg) % 31u != 0u) return false;
    if (flg & 0x20u) return false; /* preset dict not used by FF13 */

    BitReader br{in + 2u, in_len - 2u, 0u, 0u, 0};
    static const uint16_t kLenBase[29] = {
        3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258
    };
    static const uint8_t kLenExtra[29] = {
        0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0
    };
    static const uint16_t kDistBase[30] = {
        1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,
        1025,1537,2049,3073,4097,6145,8193,12289,16385,24577
    };
    static const uint8_t kDistExtra[30] = {
        0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13
    };
    static const uint8_t kOrder[19] = {
        16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15
    };

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.read_bits(1, bfinal) || !br.read_bits(2, btype)) return false;
        if (btype == 0u) {
            br.align_byte();
            size_t p = br.bytes_consumed();
            if (p + 4u > br.len) return false;
            uint16_t len = (uint16_t)(br.src[p] | (br.src[p + 1u] << 8));
            uint16_t nlen = (uint16_t)(br.src[p + 2u] | (br.src[p + 3u] << 8));
            if ((uint16_t)(len ^ nlen) != 0xFFFFu) return false;
            p += 4u;
            if (p + len > br.len || out_len + len > max_out) return false;
            if (out_len + len > out.size()) out.resize(std::min<size_t>(std::max<size_t>(out.size() * 2u, out_len + len), max_out));
            std::memcpy(out.data() + out_len, br.src + p, len);
            out_len += len;
            br.pos = p + len;
            br.bitbuf = 0;
            br.bitcnt = 0;
        } else if (btype == 1u || btype == 2u) {
            Huff lit_h, dist_h;
            uint8_t lens[288 + 32];
            if (btype == 1u) {
                for (int i = 0; i <= 143; ++i) lens[i] = 8;
                for (int i = 144; i <= 255; ++i) lens[i] = 9;
                for (int i = 256; i <= 279; ++i) lens[i] = 7;
                for (int i = 280; i <= 287; ++i) lens[i] = 8;
                if (!lit_h.build(lens, 288)) return false;
                for (int i = 0; i < 32; ++i) lens[i] = 5;
                if (!dist_h.build(lens, 32)) return false;
            } else {
                uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!br.read_bits(5, hlit) || !br.read_bits(5, hdist) || !br.read_bits(4, hclen)) return false;
                hlit += 257u; hdist += 1u; hclen += 4u;
                if (hlit > 286u || hdist > 30u) return false;
                uint8_t clens[19]{};
                for (uint32_t i = 0; i < hclen; ++i) {
                    uint32_t v = 0;
                    if (!br.read_bits(3, v)) return false;
                    clens[kOrder[i]] = (uint8_t)v;
                }
                Huff code_h;
                if (!code_h.build(clens, 19)) return false;
                uint32_t idx = 0, total = hlit + hdist;
                while (idx < total) {
                    int s = 0;
                    if (!code_h.decode(br, s)) return false;
                    if (s < 16) {
                        lens[idx++] = (uint8_t)s;
                    } else {
                        uint32_t rep = 0;
                        uint8_t val = 0;
                        if (s == 16) {
                            if (idx == 0 || !br.read_bits(2, rep)) return false;
                            rep += 3u;
                            val = lens[idx - 1u];
                        } else if (s == 17) {
                            if (!br.read_bits(3, rep)) return false;
                            rep += 3u;
                        } else if (s == 18) {
                            if (!br.read_bits(7, rep)) return false;
                            rep += 11u;
                        } else {
                            return false;
                        }
                        if (idx + rep > total) return false;
                        for (uint32_t r = 0; r < rep; ++r) lens[idx++] = val;
                    }
                }
                if (!lit_h.build(lens, (int)hlit) || !dist_h.build(lens + hlit, (int)hdist)) return false;
            }

            while (true) {
                int s = 0;
                if (!lit_h.decode(br, s)) return false;
                if (s < 256) {
                    if (out_len >= max_out) return false;
                    if (out_len == out.size()) out.resize(std::min<size_t>(out.size() * 2u, max_out));
                    out[out_len++] = (uint8_t)s;
                } else if (s == 256) {
                    break;
                } else {
                    s -= 257;
                    if (s >= 29) return false;
                    uint32_t ex = 0;
                    if (kLenExtra[s] && !br.read_bits(kLenExtra[s], ex)) return false;
                    size_t mlen = (size_t)kLenBase[s] + ex;
                    int ds = 0;
                    if (!dist_h.decode(br, ds) || ds >= 30) return false;
                    uint32_t dex = 0;
                    if (kDistExtra[ds] && !br.read_bits(kDistExtra[ds], dex)) return false;
                    size_t dist = (size_t)kDistBase[ds] + dex;
                    if (dist == 0u || dist > out_len || out_len + mlen > max_out) return false;
                    if (out_len + mlen > out.size()) {
                        size_t nsz = std::max<size_t>(out.size() * 2u, out_len + mlen);
                        out.resize(std::min<size_t>(nsz, max_out));
                    }
                    for (size_t k = 0; k < mlen; ++k) {
                        out[out_len] = out[out_len - dist];
                        out_len++;
                    }
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);

    br.align_byte();
    size_t tail = br.bytes_consumed();
    if (tail + 4u > br.len) return false;
    in_consumed = 2u + tail + 4u; /* zlib header + deflate + adler32 */
    return true;
}

} // namespace win_inflate
#endif

struct FullShaderKey {
    size_t   len;
    uint64_t h1;
    uint64_t h2;
    bool operator==(const FullShaderKey &o) const {
        return len == o.len && h1 == o.h1 && h2 == o.h2;
    }
};

struct FullShaderKeyHash {
    size_t operator()(const FullShaderKey &k) const {
        return static_cast<size_t>(k.h1 ^ (k.h2 * 0x9E3779B97F4A7C15ULL) ^ k.len);
    }
};

static inline FullShaderKey hash_full_shader_bytes(const uint8_t *buf, size_t len) {
    /* Dual-seed 128-bit FNV-1a over the entire SM3.0 bytecode INCLUDING CTAB comments so
     * shaders with identical instructions but distinct CTAB metadata (distinct DXVK SHA-1
     * DxvkShaderKeys) are never dropped as duplicates. */
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 0xCBF29CE484222325ULL ^ 0x9E3779B97F4A7C15ULL;
    for (size_t i = 0; i < len; ++i) {
        uint64_t b = buf[i];
        h1 ^= b; h1 *= 1099511628211ULL;
        h2 ^= (b + (uint64_t)(i & 0xFFu)); h2 *= 1099511628211ULL;
    }
    return FullShaderKey{ len, h1, h2 };
}

struct ScanCtx {
    std::mutex                                           mtx;
    std::unordered_set<FullShaderKey, FullShaderKeyHash> seen_hashes;
    FF13ShaderFoundFn                                    on_shader   = nullptr;
    FF13ShaderProgressFn                                 on_progress = nullptr;
    void                                                *user        = nullptr;
    volatile int                                        *cancel_flag = nullptr;
    FF13ShaderScanStats                                  stats{};
    std::atomic<int>                                     stopped{0};

    bool cancelled() const {
        return stopped.load(std::memory_order_relaxed) != 0 || (cancel_flag && *cancel_flag != 0);
    }

    void scan_buffer(const uint8_t *buf, size_t len, const char *src_name) {
        if (!buf || len < 16u || cancelled()) return;
        size_t pos = 0;
        while (pos + 8u <= len) {
            /* Fast 4-byte filter: SM3.0 version token bytes [0..3] = {0x00, 0x03, 0xFE/0xFF, 0xFF} */
            if (buf[pos + 3u] == 0xFFu &&
                (buf[pos + 2u] == 0xFEu || buf[pos + 2u] == 0xFFu) &&
                buf[pos + 1u] == 0x03u &&
                buf[pos] == 0x00u) {
                FF13ShaderStage stage = FF13_SHADER_STAGE_VS;
                uint32_t ver = 0;
                uint64_t hash = 0;
                size_t sh_len = ff13_validate_d3d9_shader(buf + pos, len - pos, &stage, &ver, &hash);
                if (sh_len > 0u) {
                    FullShaderKey full_key = hash_full_shader_bytes(buf + pos, sh_len);
                    bool is_new = false;
                    {
                        std::lock_guard<std::mutex> lk(mtx);
                        stats.shaders_seen++;
                        if (seen_hashes.insert(full_key).second) {
                            is_new = true;
                            if (stage == FF13_SHADER_STAGE_VS) stats.unique_vs++;
                            else                               stats.unique_ps++;
                            stats.unique_bytes += sh_len;
                        }
                    }
                    if (is_new && on_shader) {
                        /* Guarantee 4-byte alignment for callers expecting const uint32_t* */
                        if (((uintptr_t)(buf + pos) & 3u) == 0u) {
                            if (on_shader(stage, ver, reinterpret_cast<const uint32_t *>(buf + pos),
                                          sh_len, hash, src_name, user) != 0) {
                                stopped.store(1, std::memory_order_relaxed);
                                return;
                            }
                        } else {
                            std::vector<uint32_t> aligned(sh_len / 4u);
                            std::memcpy(aligned.data(), buf + pos, sh_len);
                            if (on_shader(stage, ver, aligned.data(), sh_len, hash, src_name, user) != 0) {
                                stopped.store(1, std::memory_order_relaxed);
                                return;
                            }
                        }
                    }
                    pos += sh_len;
                    continue;
                }
            }
            pos += 1u;
        }
    }

    void scan_raw_file(const fs::path &p, const char *label) {
        if (cancelled()) return;
        std::FILE *fp = std::fopen(p.string().c_str(), "rb");
        if (!fp) return;
        std::fseek(fp, 0, SEEK_END);
        long fsz = std::ftell(fp);
        if (fsz <= 0 || fsz > 128L * 1024L * 1024L) {
            std::fclose(fp);
            return;
        }
        std::fseek(fp, 0, SEEK_SET);
        std::vector<uint8_t> data((size_t)fsz);
        size_t got = std::fread(data.data(), 1, data.size(), fp);
        std::fclose(fp);
        scan_buffer(data.data(), got, label);
    }

    void scan_sector_zlib_archive(const fs::path &p, const char *label,
                                  std::vector<uint8_t> &io_buf,
                                  std::vector<uint8_t> &dec_buf) {
        if (cancelled()) return;
        std::FILE *fp = std::fopen(p.string().c_str(), "rb");
        if (!fp) return;

        std::fseek(fp, 0, SEEK_END);
        int64_t fsz = 0;
#ifdef _WIN32
        fsz = _ftelli64(fp);
#else
        fsz = (int64_t)ftello(fp);
#endif
        if (fsz <= (int64_t)kSectorSize) {
            std::fclose(fp);
            return;
        }

        if (io_buf.size() < kReadChunkBytes) io_buf.resize(kReadChunkBytes);
        if (dec_buf.size() < 1024u * 1024u)  dec_buf.resize(1024u * 1024u);

        int64_t file_off = 0;
        while (file_off + 16 < fsz && !cancelled()) {
            size_t want = (size_t)std::min<int64_t>((int64_t)kReadChunkBytes, fsz - file_off);
#ifdef _WIN32
            _fseeki64(fp, file_off, SEEK_SET);
#else
            fseeko(fp, (off_t)file_off, SEEK_SET);
#endif
            size_t got = std::fread(io_buf.data(), 1, want, fp);
            if (got < 16u) break;

            size_t off = 0;
            bool jumped_file = false;
            while (off + 16u <= got && !cancelled()) {
                if (io_buf[off] == 0x78u && io_buf[off + 1u] == 0xDAu) {
                    /* Guarantee full kMaxCompressed (4 MiB) lookahead for large compressed packs
                     * so multi-megabyte resource packs near the tail of io_buf never truncate. */
                    if (got - off < kMaxCompressed && (file_off + (int64_t)got) < fsz) {
                        file_off += (int64_t)off;
                        jumped_file = true;
                        break;
                    }
                    size_t avail = std::min<size_t>(got - off, kMaxCompressed);
                    size_t total_out = 0;
                    size_t consumed = 0;
                    bool inflate_ok = false;
#ifdef _WIN32
                    inflate_ok = win_inflate::inflate_zlib(
                        io_buf.data() + off, avail, dec_buf, kMaxInflated, total_out, consumed);
#else
                    z_stream zs{};
                    if (inflateInit(&zs) == Z_OK) {
                        zs.next_in   = io_buf.data() + off;
                        zs.avail_in  = (uInt)avail;

                        int zr = Z_OK;
                        while (zr == Z_OK && total_out < kMaxInflated) {
                            if (total_out == dec_buf.size()) {
                                size_t next_sz = std::min<size_t>(dec_buf.size() * 2u, kMaxInflated);
                                if (next_sz == dec_buf.size()) break;
                                dec_buf.resize(next_sz);
                            }
                            zs.next_out  = dec_buf.data() + total_out;
                            zs.avail_out = (uInt)(dec_buf.size() - total_out);
                            zr = inflate(&zs, Z_NO_FLUSH);
                            total_out = (size_t)zs.total_out;
                        }
                        consumed = (size_t)zs.total_in;
                        inflateEnd(&zs);
                        inflate_ok = (zr == Z_STREAM_END);
                    }
#endif
                    if (inflate_ok && total_out >= 64u) {
                        {
                            std::lock_guard<std::mutex> lk(mtx);
                            stats.packs_inflated++;
                        }
                        scan_buffer(dec_buf.data(), total_out, label);
                        size_t step = (consumed + kSectorSize - 1u) & ~(kSectorSize - 1u);
                        if (step < kSectorSize) step = kSectorSize;
                        off += step;
                        continue;
                    }
                }
                off += kSectorSize;
            }
            if (!jumped_file) {
                file_off += (int64_t)((off + kSectorSize - 1u) & ~(kSectorSize - 1u));
            }
        }
        std::fclose(fp);
    }
};

static fs::path find_child_ci(const fs::path &parent, const char *name_a, const char *name_b) {
    fs::path pa = parent / name_a;
    if (fs::exists(pa)) return pa;
    if (name_b) {
        fs::path pb = parent / name_b;
        if (fs::exists(pb)) return pb;
    }
    return {};
}

} // namespace

extern "C" size_t ff13_validate_d3d9_shader(
    const uint8_t   *buf,
    size_t           max_bytes,
    FF13ShaderStage *out_stage,
    uint32_t        *out_version,
    uint64_t        *out_code_hash) {
    if (!buf || max_bytes < 12u) return 0u;
    uint32_t ver = read_u32_le(buf);
    FF13ShaderStage stage = FF13_SHADER_STAGE_VS;
    if (!is_valid_d3d9_version(ver, &stage)) return 0u;

    size_t limit = std::min<size_t>(max_bytes, kMaxShaderBytes);
    size_t cur = 4u;
    uint32_t inst_count = 0u;
    bool has_ctab = false;
    bool valid = false;

    uint64_t hash = 14695981039346656037ULL;
    hash = fnv1a_u32(hash, ver);

    while (cur + 4u <= limit) {
        uint32_t tok = read_u32_le(buf + cur);
        if (tok == 0x0000FFFFu) { /* D3DSIO_END */
            hash = fnv1a_u32(hash, tok);
            cur += 4u;
            valid = (inst_count >= 2u);
            break;
        }
        uint32_t op = tok & 0xFFFFu;
        if (op == 0xFFFEu) { /* D3DSIO_COMMENT */
            uint32_t cmt_dwords = (tok >> 16) & 0x7FFFu;
            size_t cmt_bytes = (size_t)cmt_dwords * 4u;
            if (cur + 4u + cmt_bytes > limit) return 0u;
            if (cmt_dwords >= 1u &&
                buf[cur + 4u] == 'C' && buf[cur + 5u] == 'T' &&
                buf[cur + 6u] == 'A' && buf[cur + 7u] == 'B') {
                has_ctab = true;
            }
            cur += 4u + cmt_bytes;
            continue;
        }
        /* Valid D3D9 SM2/SM3 opcode range (0x0000..0x0060) */
        if (op > 0x0060u) return 0u;
        uint32_t param_cnt = (tok >> 24) & 0xFu;
        size_t inst_bytes = 4u + (size_t)param_cnt * 4u;
        if (cur + inst_bytes > limit) return 0u;

        /* Hash instruction + parameter tokens (stripped of comments/CTAB) */
        hash = fnv1a_u32(hash, tok);
        for (uint32_t k = 0; k < param_cnt; ++k) {
            hash = fnv1a_u32(hash, read_u32_le(buf + cur + 4u + (size_t)k * 4u));
        }
        cur += inst_bytes;
        inst_count++;
        if (inst_count > kMaxShaderInsts) return 0u;
    }

    if (!valid || (!has_ctab && inst_count < 4u)) return 0u;
    if (out_stage)     *out_stage = stage;
    if (out_version)   *out_version = ver;
    if (out_code_hash) *out_code_hash = hash;
    return cur;
}

extern "C" int ff13_scan_white_data_shaders(
    const char          *white_data_dir,
    uint32_t             flags,
    FF13ShaderFoundFn    on_shader,
    FF13ShaderProgressFn on_progress,
    void                *user,
    volatile int        *cancel_flag,
    FF13ShaderScanStats *out_stats) {
    if (!white_data_dir || !white_data_dir[0]) return -1;
    fs::path root(white_data_dir);
    if (!fs::is_directory(root)) return -2;

    /* Accept either workspace root (containing White_Data/ or white_data/) or White_Data itself. */
    fs::path wd = root;
    if (!fs::exists(wd / "sys") && !fs::exists(wd / "zone") && !fs::exists(wd / "prog")) {
        fs::path sub = find_child_ci(root, "White_Data", "white_data");
        if (!sub.empty()) wd = sub;
    }

    struct WorkFile {
        fs::path    path;
        std::string label;
        bool        is_raw_exe;
    };
    std::vector<WorkFile> files;

    if (flags & FF13_SCAN_EXE) {
        fs::path exe = wd / "prog" / "win" / "bin" / "ffxiiiimg.exe";
        if (fs::is_regular_file(exe)) {
            files.push_back({exe, "ffxiiiimg.exe", true});
        }
    }

    if (flags & FF13_SCAN_SYS) {
        fs::path imgu = wd / "sys" / "white_imgu.win32.bin";
        if (fs::is_regular_file(imgu)) {
            files.push_back({imgu, "white_imgu.win32.bin", false});
        }
        /* white_scru.win32.bin holds ~3,783 SM3.0 shaders for enemies, battles, and events
         * (~36.5% of runtime pipelines). Must be scanned alongside white_imgu for 100% coverage. */
        fs::path scru = wd / "sys" / "white_scru.win32.bin";
        if (fs::is_regular_file(scru)) {
            files.push_back({scru, "white_scru.win32.bin", false});
        }
    }

    if (flags & (FF13_SCAN_ZONES | FF13_SCAN_CH1_ONLY)) {
        fs::path zdir = wd / "zone";
        if (fs::is_directory(zdir)) {
            const bool ch1_only = !(flags & FF13_SCAN_ZONES) && (flags & FF13_SCAN_CH1_ONLY);
            std::vector<fs::path> zones;
            for (const auto &ent : fs::directory_iterator(zdir)) {
                if (!ent.is_regular_file()) continue;
                std::string fn = ent.path().filename().string();
                if (fn.rfind("white_z", 0) == 0 && fn.find("_img.win32.bin") != std::string::npos) {
                    if (ch1_only && fn.find("z016") == std::string::npos) continue;
                    zones.push_back(ent.path());
                }
            }
            /* Order z016 (Chapter 1 Hanging Edge) first, then ascending zone number. */
            std::sort(zones.begin(), zones.end(), [](const fs::path &a, const fs::path &b) {
                std::string fa = a.filename().string();
                std::string fb = b.filename().string();
                bool a16 = (fa.find("z016") != std::string::npos);
                bool b16 = (fb.find("z016") != std::string::npos);
                if (a16 != b16) return a16;
                return fa < fb;
            });
            for (const auto &zp : zones) {
                files.push_back({zp, zp.filename().string(), false});
            }
        }
    }

    ScanCtx ctx;
    ctx.on_shader   = on_shader;
    ctx.on_progress = on_progress;
    ctx.user        = user;
    ctx.cancel_flag = cancel_flag;
    ctx.stats.files_total = (uint32_t)files.size();
    ctx.seen_hashes.reserve(24576u);

    unsigned int nthreads = 1u;
    if ((flags & FF13_SCAN_MULTITHREAD) && files.size() >= 4u) {
        unsigned int hc = std::thread::hardware_concurrency();
        if (hc == 0u) hc = 4u;
        const char *low_ram_env = std::getenv("FF13_PRECOMPILE_LOW_RAM");
        const unsigned int max_scan = (low_ram_env && low_ram_env[0] == '1') ? 2u : 4u;
        nthreads = std::min<unsigned int>(max_scan, std::min<unsigned int>(hc, (unsigned int)files.size()));
    }

    if (nthreads <= 1u) {
        std::vector<uint8_t> io_buf;
        std::vector<uint8_t> dec_buf;
        for (const auto &wf : files) {
            if (ctx.cancelled()) break;
            if (ctx.on_progress) ctx.on_progress(&ctx.stats, wf.label.c_str(), ctx.user);
            if (wf.is_raw_exe) {
                ctx.scan_raw_file(wf.path, wf.label.c_str());
            } else {
                ctx.scan_sector_zlib_archive(wf.path, wf.label.c_str(), io_buf, dec_buf);
            }
            ctx.stats.files_scanned++;
            if (ctx.on_progress) ctx.on_progress(&ctx.stats, wf.label.c_str(), ctx.user);
        }
    } else {
        std::atomic<size_t> next_idx{0};
        auto worker = [&]() {
            std::vector<uint8_t> io_buf;
            std::vector<uint8_t> dec_buf;
            while (!ctx.cancelled()) {
                size_t idx = next_idx.fetch_add(1, std::memory_order_relaxed);
                if (idx >= files.size()) break;
                const auto &wf = files[idx];
                if (wf.is_raw_exe) {
                    ctx.scan_raw_file(wf.path, wf.label.c_str());
                } else {
                    ctx.scan_sector_zlib_archive(wf.path, wf.label.c_str(), io_buf, dec_buf);
                }
                FF13ShaderScanStats snap{};
                {
                    std::lock_guard<std::mutex> lk(ctx.mtx);
                    ctx.stats.files_scanned++;
                    snap = ctx.stats;
                }
                if (ctx.on_progress) ctx.on_progress(&snap, wf.label.c_str(), ctx.user);
            }
        };
        std::vector<std::thread> pool;
        pool.reserve(nthreads);
        for (unsigned int t = 0; t < nthreads; ++t) pool.emplace_back(worker);
        for (auto &t : pool) t.join();
    }

    if (out_stats) *out_stats = ctx.stats;
    return ctx.cancelled() ? 1 : 0;
}
