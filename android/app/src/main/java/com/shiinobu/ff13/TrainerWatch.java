package com.shiinobu.ff13;

import com.shiinobu.ff13.TrainerPlan.Writes;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;

/**
 * Follows new code from the place where the game enters it, with all switches in their first position. This tells what a
 * patch changes by itself, and which bytes of its memory work as switches. Many tables and trainers put one hook into the
 * game that does nothing until a byte is set to 1: the hook is no cheat for a player, the byte is.
 */
final class TrainerWatch {
    /** What the caves hold before anything is switched on. */
    interface Memory {
        long value(long va, int size);
    }

    /** It changes the game even with all its switches off. */
    boolean effect;
    /** Address of a switch and the value that turns it on. */
    final Map<Long, Long> switches = new LinkedHashMap<>();

    TrainerWatch(TrainerImage img, Writes code, TreeMap<Long, byte[]> caves, Memory memory) throws IOException {
        TrainerX86 x = new TrainerX86();
        Set<String> known = new HashSet<>();
        /* What the game loads into its registers just before. Loading it again puts a borrowed register back. */
        Set<String> before = new HashSet<>();
        List<Long> todo = new ArrayList<>();
        for (int i = 0; i < code.at.size(); i++) {
            long va = code.at.get(i);
            byte[] was = img.read(va, code.bytes.get(i).length);
            for (int p = 0; p < was.length && x.decode(was, p, was.length, false); p += x.length) {
                known.add(x.meaning());
            }
            byte[] near = img.read(va - 64, 64);
            for (int from = 0; near != null && from < 32; from++) {
                for (int p = from; p < near.length && x.decode(near, p, near.length, false); p += x.length) {
                    if (x.map == 0 && x.op == 0x8B) before.add(x.meaning());
                }
            }
            byte[] b = code.bytes.get(i);
            boolean hook = false;
            for (int p = 0; p < b.length && x.decode(b, p, b.length, false); p += x.length) {
                long to = x.jump ? x.target(va + p) : 0;
                if (inCaves(to)) {
                    todo.add(to);
                    hook = true;
                    if (x.stops()) break;
                } else if (!known.contains(x.meaning())
                        && !(x.map == 0 && x.op == 0x90 && hook)) {
                    effect = true;
                }
            }
        }
        Set<Long> seen = new HashSet<>();
        int changed = 0;
        while (!todo.isEmpty() && seen.size() < 20000) {
            long va = todo.remove(todo.size() - 1);
            byte[] b = at(caves, va, 16);
            if (b == null || !seen.add(va) || !x.decode(b, 0, b.length, false)) continue;
            String text = x.meaning();
            long cell = x.disp & 0xFFFFFFFFL;
            /* Tables in the patch's own memory are its own business, too. */
            boolean inCave = x.memory() && x.dispSize == 4 && inCaves(cell);
            if (inCave && x.base == -1 && x.index == -1 && x.map == 0 && (x.op == 0x83 || x.op == 0x81 || x.op == 0x80) && x.reg == 7) {
                TrainerX86 j = new TrainerX86();
                byte[] n = at(caves, va + x.length, 16);
                if (n != null && j.decode(n, 0, n.length, false) && j.conditional() && (j.op & 14) == 4) {
                    int size = x.op == 0x80 ? 1 : 4;
                    long mask = size == 1 ? 0xFF : 0xFFFFFFFFL;
                    long value = memory.value(cell, size) & mask;
                    boolean equal = value == (x.imm & mask);
                    boolean taken = equal == ((j.op & 1) == 0);
                    if (!switches.containsKey(cell)) switches.put(cell, !equal ? x.imm & mask : value == 0 ? 1L : 0L);
                    seen.add(va + x.length);
                    todo.add(taken ? j.target(va + x.length) : va + x.length + j.length);
                    continue;
                }
            }
            if (!known.contains(text)) {
                if (x.writesMemory() && !inCave) effect = true;
                int r = x.writesRegister();
                /* Registers that come back from the patch's own memory or from the stack were only borrowed. */
                boolean back = inCave && !x.writesMemory() || x.map == 0 && x.op >= 0x58 && x.op <= 0x5F || before.contains(text);
                if (x.map == 0 && x.op == 0x61) changed = 0;
                else if (r == 8) effect = true;
                else if (r >= 0 && r != 4) changed = back ? changed & ~(1 << r) : changed | 1 << r;
                if (x.map == 1 && x.op >= 0x10 && x.op != 0x18 && x.op != 0x1F && !x.conditional() && r < 0 && !x.writesMemory()) effect = true;
                if (x.map == 0 && x.op >= 0xD8 && x.op <= 0xDF) effect = true;
            }
            if (x.isCall()) effect = true;
            if (x.jump && !x.isCall()) todo.add(x.target(va));
            if (!x.stops()) todo.add(va + x.length);
        }
        if (changed != 0) effect = true;
    }

    private static boolean inCaves(long va) {
        return va >= TrainerPlan.CAVE_START && va < TrainerPlan.CAVE_END;
    }

    /** Up to "max" bytes at an address of the caves, null when nothing is there. */
    static byte[] at(TreeMap<Long, byte[]> caves, long va, int max) {
        Map.Entry<Long, byte[]> e = caves.floorEntry(va);
        if (e == null || va >= e.getKey() + e.getValue().length) return null;
        int from = (int) (va - e.getKey());
        return Arrays.copyOfRange(e.getValue(), from, Math.min(from + max, e.getValue().length));
    }

    /** All cave addresses in some bytes: they show which memory the code uses. */
    static void touched(byte[] b, Set<Long> out) {
        for (int i = 0; i + 4 <= b.length; i++) {
            if ((b[i + 3] & 255) == TrainerPlan.CAVE_START >> 24) out.add(TrainerPe.u32(b, i));
        }
    }
}
