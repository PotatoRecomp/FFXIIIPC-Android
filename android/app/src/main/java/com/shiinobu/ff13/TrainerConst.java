package com.shiinobu.ff13;

import com.shiinobu.ff13.TrainerImage.Sig;
import com.shiinobu.ff13.TrainerPlan.Unsupported;
import com.shiinobu.ff13.TrainerPlan.Writes;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.TreeMap;

/**
 * Trainers sometimes change a fixed number of the game, such as a walking speed. In this port the numbers that never
 * change are built into the converted code, so writing to their address has no effect. The same result comes from the other
 * side: the instructions that read the number are pointed to a changed copy of it.
 */
final class TrainerConst {
    private static final int MAX_PLACES = 12;

    private TrainerConst() {
    }

    /**
     * Adds the changed instructions to "code" and the copies of the numbers to "copies". A script that takes the address
     * out of one instruction ("only", else 0) means that instruction, not the others that happen to use the same number.
     */
    static void redirect(TrainerImage img, TrainerPlan.Caves caves, long va, byte[] b, long only, Writes code, Writes copies)
            throws Unsupported, IOException {
        byte[] was = img.read(va, b.length);
        if (was == null) throw new Unsupported(TrainerPlan.outside(va));
        long first = -1;
        long last = -1;
        for (int i = 0; i < b.length; i++) {
            if (b[i] == was[i]) continue;
            if (first < 0) first = va + i;
            last = va + i;
        }
        if (first < 0) return;
        if (last - first > 64) throw new Unsupported("It changes a table of the game that is built into the code of this port.");
        /* An instruction reads up to 16 bytes, so it may start in front of the changed ones. */
        List<Sig> sigs = new ArrayList<>();
        List<Long> starts = new ArrayList<>();
        for (long a = first - 15; a <= last; a++) {
            Sig s = new Sig(TrainerPlan.le(a, 4), new byte[] {-1, -1, -1, -1});
            if (only != 0) {
                /* No search needed: the place is known, it only has to hold this address. */
                s.count = Arrays.equals(img.read(only, 4), TrainerPlan.le(a, 4)) ? 1 : 0;
                s.hits[0] = only;
            }
            sigs.add(s);
            starts.add(a);
        }
        img.scan(sigs);
        TreeMap<Long, Long> copyOf = new TreeMap<>();
        TrainerX86 x = new TrainerX86();
        int places = 0;
        for (int i = 0; i < sigs.size(); i++) {
            Sig s = sigs.get(i);
            long a = starts.get(i);
            for (int k = 0; k < Math.min(s.count, TrainerImage.MAX_HITS); k++) {
                long at = s.hits[k];
                if (!img.isCode(at, 4) || only != 0 && at != only) continue;
                long start = TrainerX86.startOf(img, at);
                byte[] c = start < 0 || at - start > 11 ? null : img.read(start, 16);
                if (c == null || !x.decode(c, 0, 16, false)) continue;
                boolean direct = x.memory() && x.base == -1 && x.index == -1 && x.dispSize == 4 && start + x.dispAt == at;
                if (!direct || a + size(x) <= first || x.isCall() || x.map == 0 && x.op == 0xFF) continue;
                if (s.count > TrainerImage.MAX_HITS || ++places > MAX_PLACES) {
                    throw new Unsupported("It changes a fixed number that the game uses in very many places.");
                }
                Long copy = copyOf.get(a);
                if (copy == null) {
                    copy = caves.take(16);
                    byte[] v = img.read(a, 16);
                    if (v == null) continue;
                    for (int j = 0; j < b.length; j++) {
                        long o = va + j - a;
                        if (o >= 0 && o < 16) v[(int) o] = b[j];
                    }
                    copies.put(copy, v);
                    copyOf.put(a, copy);
                }
                byte[] n = Arrays.copyOf(c, x.length);
                System.arraycopy(TrainerPlan.le(copy, 4), 0, n, x.dispAt, 4);
                code.put(start, n);
            }
        }
        if (places == 0) {
            throw new Unsupported("It changes the fixed number at " + TrainerPlan.hex8(first) + ". Such numbers are built into the "
                    + "code of this port, and no place that reads it was found.");
        }
    }

    /** How many bytes the instruction reads. When in doubt the largest size, so nothing is missed. */
    private static int size(TrainerX86 x) {
        if (x.map == 0) {
            if (x.op >= 0xD8 && x.op <= 0xDF) {
                if (x.op == 0xDC || x.op == 0xDD) return 8;
                if (x.op == 0xDE) return 2;
                if (x.op == 0xDB && x.reg >= 5) return 10;
                return x.op == 0xDF ? 8 : 4;
            }
            if (x.op == 0xA0 || x.op == 0x8A || (x.op & 1) == 0 && x.op < 0x40) return 1;
            return x.word ? 2 : 4;
        }
        if (x.map == 1) {
            if (x.op == 0xB6 || x.op == 0xBE) return 1;
            if (x.op == 0xB7 || x.op == 0xBF) return 2;
            if (x.rep == 0xF3 && x.op != 0x6F && x.op != 0x7E && x.op != 0x70 && x.op != 0x5B && x.op != 0xE6) return 4;
            if (x.rep == 0xF2 && x.op != 0x70 && x.op != 0xE6) return 8;
            if (x.op == 0x2E || x.op == 0x2F) return x.word ? 8 : 4;
            if (x.op == 0x6E) return 4;
            if (x.op == 0x12 || x.op == 0x16 || x.op == 0x7E || x.op == 0x5A) return 8;
            if (x.op >= 0x40 && x.op <= 0x4F || x.op == 0xAF) return 4;
        }
        return 16;
    }
}
