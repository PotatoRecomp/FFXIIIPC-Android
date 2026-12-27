package com.shiinobu.ff13;

import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;

/** Builds the lines of gate.plan and holds what all kinds of trainers share: addresses, writes and code caves. */
final class TrainerPlan {
    static final long CAVE_START = 0xE8000000L;
    static final long CAVE_END = 0xE9000000L;
    /** Every trainer file gets one slot of the cave area, so the caves of two files can never meet. */
    static final int SLOTS = 64;
    static final int SLOT_SIZE = (int) ((CAVE_END - CAVE_START) / SLOTS);

    static final int MAX_OFFSETS = 16;
    private static final int MAX_WRITE = 1 << 16;

    private static final char[] HEX = "0123456789ABCDEF".toCharArray();

    private TrainerPlan() {
    }

    /** Why a feature cannot be used, in words meant for the player. */
    static final class Unsupported extends Exception {
        private static final long serialVersionUID = 1L;

        Unsupported(String why) {
            super(why, null, false, false);
        }
    }

    /** An address as the plan writes it: a fixed base, then pointer steps in the order of use. */
    static final class Path {
        final long base;
        final long[] offs;
        /** Where in the game's code the address was read from, 0 when it was given in another way. */
        long via;

        Path(long base, long... offs) {
            this.base = base & 0xFFFFFFFFL;
            this.offs = offs;
        }

        boolean fixed() {
            return offs.length == 0;
        }

        Path plus(long n) {
            if (n == 0) return this;
            if (offs.length == 0) return new Path(base + n);
            long[] o = offs.clone();
            o[o.length - 1] += n;
            return new Path(base, o);
        }

        /** The address stored at this address. */
        Path follow() throws Unsupported {
            if (offs.length >= MAX_OFFSETS) throw new Unsupported("The pointer has too many steps.");
            return new Path(base, Arrays.copyOf(offs, offs.length + 1));
        }

        String offsets() {
            if (offs.length == 0) return "-";
            StringBuilder sb = new StringBuilder();
            for (long o : offs) {
                if (sb.length() > 0) sb.append(',');
                sb.append(Long.toHexString(o & 0xFFFFFFFFL).toUpperCase(Locale.ROOT));
            }
            return sb.toString();
        }
    }

    /** Hands out addresses of one slot of the cave area. */
    static final class Caves {
        final long start;
        final long end;
        long next;

        Caves(int slot) {
            start = CAVE_START + (long) (slot & (SLOTS - 1)) * SLOT_SIZE;
            end = start + SLOT_SIZE;
            next = start;
        }

        long take(long size) throws Unsupported {
            if (size < 0 || size > end - next) {
                throw new Unsupported("The trainer needs more memory for its own code than there is.");
            }
            long at = next;
            next = Math.min(end, (at + Math.max(size, 1) + 15) & ~15L);
            return at;
        }

        boolean contains(long at) {
            return at >= start && at < end;
        }
    }

    /** Bytes in the order they were written. Later writes win, as they do in memory. */
    static final class Writes {
        final List<Long> at = new ArrayList<>();
        final List<byte[]> bytes = new ArrayList<>();

        void put(long va, byte[] b) {
            if (b.length == 0) return;
            at.add(va);
            bytes.add(b);
        }

        /** One entry per stretch of memory without gaps, sorted by address. */
        Writes flat() throws Unsupported {
            Integer[] order = new Integer[at.size()];
            for (int i = 0; i < order.length; i++) order[i] = i;
            Arrays.sort(order, new Comparator<Integer>() {
                @Override
                public int compare(Integer a, Integer b) {
                    return Long.compare(at.get(a), at.get(b));
                }
            });
            Writes out = new Writes();
            int i = 0;
            while (i < order.length) {
                long from = at.get(order[i]);
                long to = from;
                List<Integer> part = new ArrayList<>();
                while (i < order.length && at.get(order[i]) <= to) {
                    to = Math.max(to, at.get(order[i]) + bytes.get(order[i]).length);
                    part.add(order[i++]);
                }
                if (to - from > MAX_WRITE) throw new Unsupported("The change is larger than expected.");
                byte[] b = new byte[(int) (to - from)];
                Collections.sort(part);
                for (int k : part) System.arraycopy(bytes.get(k), 0, b, (int) (at.get(k) - from), bytes.get(k).length);
                out.put(from, b);
            }
            return out;
        }
    }

    static String hex(byte[] b) {
        char[] c = new char[b.length * 2];
        for (int i = 0; i < b.length; i++) {
            c[2 * i] = HEX[(b[i] >> 4) & 15];
            c[2 * i + 1] = HEX[b[i] & 15];
        }
        return new String(c);
    }

    static String hex8(long v) {
        return String.format(Locale.ROOT, "%08X", v & 0xFFFFFFFFL);
    }

    static String data(boolean hold, Path p, byte[] value) {
        return "data\t@\t" + (hold ? "hold" : "once") + "\t" + hex8(p.base) + "\t" + p.offsets() + "\t" + hex(value);
    }

    static String cave(long va, byte[] b) {
        return "cave\t@\t" + hex8(va) + "\t" + hex(b);
    }

    /**
     * Adds the line for bytes at a fixed address and picks its kind from where the address lies.
     * Returns false when the game has these bytes already.
     */
    static boolean write(List<String> out, TrainerImage img, long va, byte[] b, boolean hold)
            throws Unsupported, IOException {
        if (va >= CAVE_START && va + b.length <= CAVE_END) {
            out.add(cave(va, b));
            return true;
        }
        byte[] was = img.read(va, b.length);
        if (was == null) throw new Unsupported(outside(va));
        if (img.isCode(va, b.length)) {
            if (Arrays.equals(was, b)) return false;
            out.add("code\t@\t" + hex8(va) + "\t" + hex(was) + "\t" + hex(b));
        } else {
            out.add(data(hold, new Path(va), b));
        }
        return true;
    }

    static String outside(long va) {
        return "Its address " + hex8(va) + " is not part of the game program. Such an address is only right on the PC where "
                + "the trainer was made.";
    }

    static byte[] le(long v, int size) {
        byte[] b = new byte[size];
        for (int i = 0; i < size; i++) b[i] = (byte) (v >> (8 * i));
        return b;
    }

    /** Names come from the trainer. Control characters would break the plan, very long ones the screen. */
    static String clean(String s, int max) {
        if (s == null) return "";
        StringBuilder sb = new StringBuilder();
        boolean gap = false;
        for (int i = 0; i < s.length() && sb.length() < max; i++) {
            char c = s.charAt(i);
            if (c <= ' ' || Character.isISOControl(c) || c == '\u2028' || c == '\u2029' || c == '\uFFFD' || c == '\u00A0') {
                gap = sb.length() > 0;
                continue;
            }
            if (gap) sb.append(' ');
            gap = false;
            sb.append(c);
        }
        /* Half a surrogate pair is not valid UTF-8. */
        int n = sb.length();
        if (n > 0 && Character.isHighSurrogate(sb.charAt(n - 1))) sb.setLength(n - 1);
        return sb.toString();
    }
}
