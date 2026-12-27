package com.shiinobu.ff13;

import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.Collection;

/**
 * The game's own program file. It is the only source of original bytes and the judge of every byte pattern a trainer
 * brings: what does not fit this file is never offered. Nothing is kept in memory but one small window.
 */
final class TrainerImage implements Closeable {
    /** Name the game has on Windows. Trainers address it by this name, whatever the file is called here. */
    static final String MODULE = "ffxiiiimg.exe";

    private static final int CHUNK = 1 << 20;
    private static final int WINDOW = 1 << 14;
    private static final int CODE = 0x20000020;
    static final int MAX_HITS = 16;

    /** A byte pattern. A cleared mask bit is a wildcard, so half bytes ("4?") work as well. */
    static final class Sig {
        final byte[] value;
        final byte[] mask;
        /** Number of places that fit, counted up to MAX_HITS + 1. -1 until scan() has run. */
        int count = -1;
        final long[] hits = new long[MAX_HITS];
        private long last = -1;
        private int anchor;
        private Sig next;

        Sig(byte[] value, byte[] mask) {
            this.value = value;
            this.mask = mask;
            for (int i = 0; i < value.length; i++) value[i] &= mask[i];
        }

        int fixedBytes() {
            int n = 0;
            for (byte b : mask) if (b == -1) n++;
            return n;
        }

        boolean unique() {
            return count == 1;
        }

        String key() {
            return TrainerPlan.hex(value) + "/" + TrainerPlan.hex(mask);
        }

        /** Two known neighbours are the least a fast search needs. */
        private boolean pickAnchor() {
            int best = -1;
            int bestCost = Integer.MAX_VALUE;
            for (int i = 0; i + 1 < value.length; i++) {
                if (mask[i] != -1 || mask[i + 1] != -1) continue;
                int cost = cost(value[i]) * cost(value[i + 1]);
                if (cost < bestCost) {
                    bestCost = cost;
                    best = i;
                }
            }
            anchor = best;
            return best >= 0;
        }

        /** Rough frequency of a byte in this game's code. Rare anchors keep the search to one quick pass. */
        private static int cost(byte b) {
            switch (b & 255) {
                case 0x00: return 90;
                case 0x8B: case 0xFF: return 40;
                case 0x45: case 0x4D: case 0x55: case 0xCC: case 0x89: case 0xE8: case 0x08: case 0x04: case 0x01: return 25;
                case 0x83: case 0x0F: case 0x10: case 0xC4: case 0x8D: case 0x50: case 0x51: case 0x52: case 0x5D: return 12;
                default: return 4;
            }
        }
    }

    private final RandomAccessFile file;
    final long base;
    final long end;
    private final int count;
    private final long[] va;
    private final long[] vsize;
    private final long[] raw;
    private final long[] rsize;
    private final int[] flags;
    private final long slots;
    private final long slotsEnd;
    private final byte[] window = new byte[WINDOW];
    private long windowAt = -1;
    private int windowLen;

    TrainerImage(File exe) throws IOException {
        file = new RandomAccessFile(exe, "r");
        boolean ok = false;
        try {
            long size = file.length();
            byte[] h = new byte[(int) Math.min(size, 4096)];
            file.readFully(h);
            int pe = h.length >= 64 ? TrainerPe.i32(h, 60) : -1;
            if (pe < 64 || pe > h.length - 256 || h[0] != 'M' || h[1] != 'Z' || TrainerPe.i32(h, pe) != 0x4550) {
                throw new IOException("the game program is not a Windows program");
            }
            if (TrainerPe.u16(h, pe + 4) != 0x14C) throw new IOException("the game program is not 32-bit");
            count = TrainerPe.u16(h, pe + 6);
            int table = pe + 24 + TrainerPe.u16(h, pe + 20);
            if (count < 1 || count > 64 || table + count * 40 > h.length) throw new IOException("the game program is damaged");
            base = TrainerPe.u32(h, pe + 52);
            end = base + TrainerPe.u32(h, pe + 80);
            /* The table of Windows functions is filled in when the program starts, the file has something else there. */
            slots = base + TrainerPe.u32(h, pe + 24 + 96 + 12 * 8);
            slotsEnd = slots + TrainerPe.u32(h, pe + 24 + 96 + 12 * 8 + 4);
            va = new long[count];
            vsize = new long[count];
            raw = new long[count];
            rsize = new long[count];
            flags = new int[count];
            for (int i = 0; i < count; i++) {
                int o = table + i * 40;
                vsize[i] = TrainerPe.u32(h, o + 8);
                va[i] = base + TrainerPe.u32(h, o + 12);
                raw[i] = TrainerPe.u32(h, o + 20);
                rsize[i] = Math.max(0, Math.min(TrainerPe.u32(h, o + 16), size - raw[i]));
                flags[i] = TrainerPe.i32(h, o + 36);
                if (vsize[i] == 0) vsize[i] = rsize[i];
            }
            ok = true;
        } finally {
            if (!ok) file.close();
        }
    }

    @Override
    public void close() throws IOException {
        file.close();
    }

    private int section(long at, long len) {
        for (int i = 0; i < count; i++) {
            if (at >= va[i] && len >= 0 && at + len <= va[i] + vsize[i]) return i;
        }
        return -1;
    }

    boolean contains(long at, long len) {
        return section(at, len) >= 0;
    }

    boolean isCode(long at, long len) {
        int s = section(at, len);
        return s >= 0 && (flags[s] & CODE) != 0;
    }

    /** Memory that never changes while the game runs, so its value can be taken from the file. */
    boolean isConstant(long at, long len) {
        int s = section(at, len);
        return s >= 0 && (flags[s] & 0x80000000) == 0 && at - va[s] + len <= rsize[s] && (at + len <= slots || at >= slotsEnd);
    }

    /** Original bytes, zeros where the file has none (memory that starts empty), null outside of the program. */
    byte[] read(long at, int len) throws IOException {
        int s = section(at, len);
        if (s < 0) return null;
        byte[] out = new byte[len];
        long off = at - va[s];
        int have = (int) Math.max(0, Math.min(len, rsize[s] - off));
        if (have == 0) return out;
        long pos = raw[s] + off;
        if (have > WINDOW) {
            file.seek(pos);
            file.readFully(out, 0, have);
            return out;
        }
        if (windowAt < 0 || pos < windowAt || pos + have > windowAt + windowLen) {
            windowAt = -1;
            file.seek(pos);
            int n = 0;
            while (n < WINDOW) {
                int k = file.read(window, n, WINDOW - n);
                if (k <= 0) break;
                n += k;
            }
            if (n < have) throw new IOException("the game program is shorter than its header says");
            windowLen = n;
            windowAt = pos;
        }
        System.arraycopy(window, (int) (pos - windowAt), out, 0, have);
        return out;
    }

    /** Looks for all patterns in one pass over the file. */
    void scan(Collection<Sig> sigs) throws IOException {
        Sig[] head = new Sig[65536];
        int longest = 0;
        int open = 0;
        for (Sig s : sigs) {
            if (s.count >= 0) continue;
            s.count = 0;
            if (!s.pickAnchor()) continue;
            int key = (s.value[s.anchor] & 255) | (s.value[s.anchor + 1] & 255) << 8;
            s.next = head[key];
            head[key] = s;
            longest = Math.max(longest, s.value.length);
            open++;
        }
        if (open == 0) return;
        byte[] buf = new byte[CHUNK + 2 * longest];
        for (int i = 0; i < count; i++) {
            long left = rsize[i];
            long at = va[i];
            int keep = 0;
            file.seek(raw[i]);
            while (left > 0) {
                int n = (int) Math.min(left, buf.length - keep);
                file.readFully(buf, keep, n);
                left -= n;
                int have = keep + n;
                /* Anchors close to the end wait for the next chunk, otherwise a pattern across the border is lost. */
                int stop = left > 0 ? have - longest : have - 1;
                for (int p = 0; p < stop; p++) {
                    Sig s = head[(buf[p] & 255) | (buf[p + 1] & 255) << 8];
                    while (s != null) {
                        int from = p - s.anchor;
                        if (from >= 0 && from + s.value.length <= have && s.count <= MAX_HITS && fits(s, buf, from)) {
                            long hit = at + from;
                            /* The part kept from the last chunk was searched before. */
                            if (hit > s.last) {
                                s.last = hit;
                                if (s.count < MAX_HITS) s.hits[s.count] = hit;
                                s.count++;
                            }
                        }
                        s = s.next;
                    }
                }
                if (left <= 0) break;
                /* Two pattern lengths stay: a match may begin before its anchor and end after it. */
                int tail = Math.min(have, 2 * longest);
                System.arraycopy(buf, have - tail, buf, 0, tail);
                at += have - tail;
                keep = tail;
            }
        }
    }

    private static boolean fits(Sig s, byte[] buf, int from) {
        byte[] v = s.value;
        byte[] m = s.mask;
        for (int i = 0; i < v.length; i++) {
            if ((buf[from + i] & m[i]) != v[i]) return false;
        }
        return true;
    }
}
