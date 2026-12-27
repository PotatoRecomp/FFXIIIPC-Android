package com.shiinobu.ff13;

import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.Charset;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Reads a trainer program as data. Nothing of it is ever loaded or started. The file is untrusted, so every length and
 * offset is checked against the real file size, and only the parts that are asked for are read.
 */
final class TrainerPe implements Closeable {
    private static final Charset LATIN1 = Charset.forName("ISO-8859-1");
    private static final Charset UTF16 = Charset.forName("UTF-16LE");
    private static final int MAX_IMPORTS = 20000;
    private static final int MAX_RESOURCES = 4096;

    static final class Section {
        String name;
        long va;
        long vsize;
        long raw;
        long rsize;
        int flags;
        private byte[] data;

        boolean executable() {
            return (flags & 0x20000020) != 0;
        }

        boolean writable() {
            return (flags & 0x80000000) != 0;
        }
    }

    static final class Resource {
        String type;
        String name;
        long offset;
        int size;
    }

    private final RandomAccessFile file;
    final long size;
    boolean x64;
    long base;
    long entry;
    /** End of the last section in the file. What follows is an attachment. */
    long overlay;
    final List<Section> sections = new ArrayList<>();
    private final long[] dirAt = new long[16];
    private final long[] dirSize = new long[16];
    /** Address of the import slot to the name of the function. */
    final Map<Long, String> imports = new HashMap<>();
    int importDlls;
    final List<Resource> resources = new ArrayList<>();

    static int u16(byte[] b, int o) {
        return (b[o] & 255) | (b[o + 1] & 255) << 8;
    }

    static int i32(byte[] b, int o) {
        return u16(b, o) | u16(b, o + 2) << 16;
    }

    static long u32(byte[] b, int o) {
        return i32(b, o) & 0xFFFFFFFFL;
    }

    static long i64(byte[] b, int o) {
        return u32(b, o) | (long) i32(b, o + 4) << 32;
    }

    TrainerPe(File f) throws IOException {
        file = new RandomAccessFile(f, "r");
        boolean ok = false;
        try {
            size = file.length();
            headers();
            readImports();
            readResources();
            ok = true;
        } finally {
            if (!ok) file.close();
        }
    }

    @Override
    public void close() throws IOException {
        file.close();
    }

    /** Bytes at a file position, null when the file has less. */
    byte[] at(long pos, int len) throws IOException {
        if (pos < 0 || len < 0 || pos > size - len) return null;
        byte[] b = new byte[len];
        file.seek(pos);
        file.readFully(b);
        return b;
    }

    /** Bytes at an address, null when they are not in the file. */
    byte[] atVa(long va, int len) throws IOException {
        long p = offset(va);
        return p < 0 ? null : at(p, len);
    }

    private void headers() throws IOException {
        byte[] dos = at(0, 64);
        if (dos == null || dos[0] != 'M' || dos[1] != 'Z') throw new IOException("not a Windows program");
        long pe = u32(dos, 60);
        byte[] h = at(pe, 24);
        if (h == null || i32(h, 0) != 0x4550) throw new IOException("not a Windows program");
        int machine = u16(h, 4);
        if (machine != 0x14C && machine != 0x8664) throw new IOException("a program for another kind of processor");
        int n = u16(h, 6);
        int optSize = u16(h, 20);
        byte[] o = at(pe + 24, optSize);
        if (o == null || optSize < 96) throw new IOException("a damaged program");
        x64 = u16(o, 0) == 0x20B;
        int dirs = x64 ? 112 : 96;
        if (!x64 && u16(o, 0) != 0x10B || optSize < dirs) throw new IOException("a damaged program");
        base = x64 ? i64(o, 24) : u32(o, 28);
        /* An address near the end of the number range would wrap around in later sums. */
        if (base < 0 || base > 1L << 47) throw new IOException("a damaged program");
        entry = base + u32(o, 16);
        for (int i = 0; i < 16 && dirs + i * 8 + 8 <= optSize; i++) {
            dirAt[i] = u32(o, dirs + i * 8);
            dirSize[i] = u32(o, dirs + i * 8 + 4);
        }
        if (n > 96) throw new IOException("a damaged program");
        for (int i = 0; i < n; i++) {
            byte[] s = at(pe + 24 + optSize + i * 40L, 40);
            if (s == null) throw new IOException("a damaged program");
            Section x = new Section();
            int e = 0;
            while (e < 8 && s[e] != 0) e++;
            x.name = new String(s, 0, e, LATIN1).trim();
            x.vsize = u32(s, 8);
            x.va = base + u32(s, 12);
            x.rsize = u32(s, 16);
            x.raw = u32(s, 20);
            x.flags = i32(s, 36);
            x.rsize = Math.max(0, Math.min(x.rsize, size - x.raw));
            if (x.vsize == 0) x.vsize = x.rsize;
            overlay = Math.max(overlay, x.raw + x.rsize);
            sections.add(x);
        }
    }

    /** Bytes behind the last section. The signature of the publisher lies there too and does not count. */
    long attachment() {
        long sign = dirAt[4] >= overlay && dirAt[4] < size ? Math.min(dirSize[4], size - dirAt[4]) : 0;
        return Math.max(0, size - overlay - sign);
    }

    boolean hasDirectory(int i) {
        return dirAt[i] != 0 && dirSize[i] != 0;
    }

    long directory(int i) {
        return base + dirAt[i];
    }

    long directorySize(int i) {
        return dirSize[i];
    }

    Section section(long va) {
        for (Section s : sections) if (va >= s.va && va < s.va + Math.max(s.vsize, s.rsize)) return s;
        return null;
    }

    long offset(long va) {
        Section s = section(va);
        if (s == null || va - s.va >= s.rsize) return -1;
        return s.raw + (va - s.va);
    }

    /** The bytes of a section, cut at a limit that keeps the memory use small. */
    byte[] load(Section s, int limit) throws IOException {
        if (s.data == null) s.data = at(s.raw, (int) Math.min(limit, s.rsize));
        return s.data == null ? new byte[0] : s.data;
    }

    private String text(long va, int max) throws IOException {
        long p = offset(va);
        if (p < 0) return "";
        byte[] b = at(p, (int) Math.min(max, size - p));
        if (b == null) return "";
        int n = 0;
        while (n < b.length && b[n] != 0) n++;
        return new String(b, 0, n, LATIN1);
    }

    private void readImports() throws IOException {
        if (!hasDirectory(1)) return;
        int step = x64 ? 8 : 4;
        for (int i = 0; i < 512; i++) {
            byte[] d = atVa(directory(1) + i * 20L, 20);
            if (d == null || i32(d, 12) == 0) return;
            String dll = text(base + u32(d, 12), 128).toLowerCase(Locale.ROOT);
            long names = u32(d, 0) != 0 ? u32(d, 0) : u32(d, 16);
            long slots = base + u32(d, 16);
            importDlls++;
            for (int k = 0; imports.size() < MAX_IMPORTS; k++) {
                byte[] t = atVa(base + names + (long) k * step, step);
                if (t == null) break;
                long v = x64 ? i64(t, 0) : u32(t, 0);
                if (v == 0) break;
                boolean ordinal = x64 ? v < 0 : (v & 0x80000000L) != 0;
                String fn = ordinal ? dll + "#" + (v & 0xFFFF) : text(base + (v & 0x7FFFFFFF) + 2, 256);
                imports.put(slots + (long) k * step, fn);
            }
        }
    }

    private void readResources() throws IOException {
        if (!hasDirectory(2)) return;
        walk(directory(2), 0, 0, null, null);
    }

    private void walk(long root, long at, int level, String type, String name) throws IOException {
        if (level > 2 || resources.size() >= MAX_RESOURCES) return;
        byte[] h = atVa(root + at, 16);
        if (h == null) return;
        int n = Math.min(u16(h, 12) + u16(h, 14), MAX_RESOURCES);
        for (int i = 0; i < n && resources.size() < MAX_RESOURCES; i++) {
            byte[] e = atVa(root + at + 16 + i * 8L, 8);
            if (e == null) return;
            long id = u32(e, 0);
            String label = "#" + id;
            if ((id & 0x80000000L) != 0) {
                long p = root + (id & 0x7FFFFFFF);
                byte[] l = atVa(p, 2);
                byte[] s = l == null || u16(l, 0) > 256 ? null : atVa(p + 2, u16(l, 0) * 2);
                label = s == null ? "?" : new String(s, UTF16);
            }
            long to = u32(e, 4);
            boolean dir = (to & 0x80000000L) != 0;
            to &= 0x7FFFFFFF;
            if (dir) {
                /* The level limit alone stops a directory that points back at itself. */
                walk(root, to, level + 1, level == 0 ? label : type, level == 1 ? label : name);
                continue;
            }
            byte[] d = atVa(root + to, 16);
            if (d == null) continue;
            Resource r = new Resource();
            r.type = type == null ? label : type;
            r.name = name == null ? label : name;
            r.offset = offset(base + u32(d, 0));
            long len = u32(d, 4);
            if (r.offset < 0 || len > size - r.offset) continue;
            r.size = (int) len;
            resources.add(r);
        }
    }

    Resource resource(String type, String name) {
        for (Resource r : resources) {
            if (r.type.equalsIgnoreCase(type) && (name == null || r.name.equalsIgnoreCase(name))) return r;
        }
        return null;
    }

    byte[] bytes(Resource r, int limit) throws IOException {
        return r.size > limit ? null : at(r.offset, r.size);
    }

    /** The texts of the version information, such as ProductName and CompanyName. */
    Map<String, String> version() throws IOException {
        Map<String, String> out = new LinkedHashMap<>();
        Resource r = resource("#16", null);
        byte[] b = r == null ? null : bytes(r, 1 << 16);
        if (b != null) block(b, 0, b.length, 0, out);
        return out;
    }

    /** Blocks nest three deep: root, StringFileInfo, language, text. */
    private static void block(byte[] b, int from, int to, int level, Map<String, String> out) {
        int p = from;
        while (p + 6 <= to && out.size() < 64) {
            int len = u16(b, p);
            int valueLen = u16(b, p + 2);
            if (len < 6 || p + len > to) return;
            int e = p + len;
            int k = p + 6;
            StringBuilder key = new StringBuilder();
            while (k + 2 <= e && u16(b, k) != 0 && key.length() < 64) {
                key.append((char) u16(b, k));
                k += 2;
            }
            k = (k + 2 + 3) & ~3;
            if (level == 3) {
                StringBuilder v = new StringBuilder();
                while (k + 2 <= e && u16(b, k) != 0 && v.length() < 256) {
                    v.append((char) u16(b, k));
                    k += 2;
                }
                out.put(key.toString(), v.toString().trim());
            } else {
                int skip = level == 0 ? valueLen : 0;
                int child = (k + skip + 3) & ~3;
                if (child < e) block(b, child, e, level + 1, out);
            }
            p = (e + 3) & ~3;
        }
    }

    /** 0 for equal bytes, 8 for noise. Real code stays below 7, packed or encrypted data is close to 8. */
    double entropy(Section s) throws IOException {
        int[] n = new int[256];
        byte[] b = new byte[1 << 16];
        long left = Math.min(s.rsize, 16L << 20);
        long all = left;
        if (all < 256) return 0;
        file.seek(s.raw);
        while (left > 0) {
            int k = file.read(b, 0, (int) Math.min(left, b.length));
            if (k <= 0) break;
            for (int i = 0; i < k; i++) n[b[i] & 255]++;
            left -= k;
        }
        double e = 0;
        for (int c : n) {
            if (c == 0) continue;
            double p = (double) c / all;
            e -= p * Math.log(p) / Math.log(2);
        }
        return e;
    }

    /** How often the texts occur in the file, attachment included, counted up to 2. One pass, one small buffer. */
    int[] find(byte[][] texts, long limit) throws IOException {
        int[] out = new int[texts.length];
        int longest = 1;
        int[][] first = new int[256][];
        for (int i = 0; i < texts.length; i++) {
            int c = texts[i][0] & 255;
            int[] old = first[c] == null ? new int[0] : first[c];
            first[c] = java.util.Arrays.copyOf(old, old.length + 1);
            first[c][old.length] = i;
            longest = Math.max(longest, texts[i].length);
        }
        byte[] b = new byte[1 << 16];
        int keep = 0;
        long left = Math.min(size, limit);
        file.seek(0);
        while (left > 0) {
            int k = file.read(b, keep, (int) Math.min(left, b.length - keep));
            if (k <= 0) break;
            left -= k;
            int have = keep + k;
            for (int p = 0; p < have; p++) {
                int[] list = first[b[p] & 255];
                if (list == null) continue;
                for (int i : list) {
                    /* Shorter texts near the end were already seen when they began in the part that is kept. */
                    if (out[i] > 1 || p + texts[i].length > have || p + texts[i].length <= keep) continue;
                    int j = 1;
                    while (j < texts[i].length && b[p + j] == texts[i][j]) j++;
                    if (j == texts[i].length) out[i]++;
                }
            }
            keep = Math.min(longest - 1, have);
            System.arraycopy(b, have - keep, b, 0, keep);
        }
        return out;
    }
}
