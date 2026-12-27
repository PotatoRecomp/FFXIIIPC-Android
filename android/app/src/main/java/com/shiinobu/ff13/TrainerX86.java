package com.shiinobu.ff13;

/**
 * Splits x86 machine code into instructions, 32-bit as in the game and 64-bit as in newer trainers. It only answers how
 * long an instruction is and which operands it has. Bytes that are no instruction end in ok == false, never in a guess.
 */
final class TrainerX86 {
    /** One-byte opcodes: "." nothing, "M" operand byte, "b" and "z" a number of 1 or 4 bytes, "c" and "y" both, "-" none. */
    private static final String ONE =
            "MMMMbz..MMMMbz.-MMMMbz..MMMMbz.." /* 00 */
            + "MMMMbz-.MMMMbz-.MMMMbz-.MMMMbz-." /* 20 */
            + "................................" /* 40 */
            + "..MM----zybc....bbbbbbbbbbbbbbbb" /* 60 */
            + "cyccMMMMMMMMMMMM..........f....." /* 80 */
            + "oooo....bz......bbbbbbbbvvvvvvvv" /* A0 */
            + "ccw.MMcye.w..b..MMMMbb..MMMMMMMM" /* C0 */
            + "bbbbbbbbrrfb....-.--..MM......MM"; /* E0 */

    /** Opcodes after 0F, in the same letters. */
    private static final String TWO =
            "MMMM-........M.c" /* 00 */
            + "MMMMMMMMMMMMMMMM" /* 10 */
            + "MMMM----MMMMMMMM" /* 20 */
            + "......-.--------" /* 30, 38 and 3A are handled apart */
            + "MMMMMMMMMMMMMMMM" /* 40 */
            + "MMMMMMMMMMMMMMMM" /* 50 */
            + "MMMMMMMMMMMMMMMM" /* 60 */
            + "ccccMMM.MM--MMMM" /* 70 */
            + "rrrrrrrrrrrrrrrr" /* 80 */
            + "MMMMMMMMMMMMMMMM" /* 90 */
            + "...McM--...McMMM" /* A0 */
            + "MMMMMMMMMMcMMMMM" /* B0 */
            + "MMcMcccM........" /* C0 */
            + "MMMMMMMMMMMMMMMM" /* D0 */
            + "MMMMMMMMMMMMMMMM" /* E0 */
            + "MMMMMMMMMMMMMMMM"; /* F0 */

    boolean ok;
    int length;
    /** 0: one byte, 1: after 0F, 2: after 0F 38, 3: after 0F 3A. */
    int map;
    int op;
    /** 66, F2 or F3 in front, 0 for none. */
    boolean word;
    int rep;
    int segment;
    /** 64-bit operand. */
    boolean wide;
    int rex;
    boolean vex;
    /** Position of the operand byte, -1 without one. */
    int modrm;
    int mod;
    int reg;
    int rm;
    int base;
    int index;
    int scale;
    long disp;
    int dispAt;
    int dispSize;
    /** The memory operand is relative to the end of the instruction (64-bit code only). */
    boolean rip;
    long imm;
    int immAt;
    int immSize;
    /** The number is the distance of a jump. */
    boolean jump;
    private boolean wideAddresses;

    /** Decodes the instruction at b[at]. "end" is the first position that may not be read. */
    boolean decode(byte[] b, int at, int end, boolean x64) {
        ok = false;
        wideAddresses = x64;
        length = 0;
        map = op = rep = segment = rex = 0;
        word = wide = vex = rip = jump = false;
        modrm = -1;
        mod = reg = rm = 0;
        base = index = -1;
        scale = 1;
        disp = imm = 0;
        dispAt = dispSize = immAt = immSize = 0;
        boolean addr16 = false;
        end = Math.min(end, at + 15);
        int p = at;
        while (true) {
            if (p >= end) return false;
            int c = b[p] & 255;
            if (c == 0x66) word = true;
            else if (c == 0xF2 || c == 0xF3) rep = c;
            else if (c == 0x67) addr16 = !x64;
            else if (c == 0x26 || c == 0x2E || c == 0x36 || c == 0x3E || c == 0x64 || c == 0x65) segment = c;
            else if (c != 0xF0) break;
            p++;
        }
        if (x64 && (b[p] & 0xF0) == 0x40) {
            rex = b[p++] & 255;
            wide = (rex & 8) != 0;
            if (p >= end) return false;
        }
        int c = b[p++] & 255;
        char kind;
        if (c == 0x0F) {
            if (p >= end) return false;
            c = b[p++] & 255;
            map = 1;
            if (c == 0x38 || c == 0x3A) {
                map = c == 0x38 ? 2 : 3;
                if (p >= end) return false;
                kind = c == 0x38 ? 'M' : 'c';
                c = b[p++] & 255;
            } else {
                kind = TWO.charAt(c);
            }
        } else if ((c == 0xC4 || c == 0xC5 || c == 0x62) && p + 1 < end && (x64 || (b[p] & 0xC0) == 0xC0)) {
            vex = true;
            int skip = c == 0xC5 ? 1 : c == 0xC4 ? 2 : 3;
            map = c == 0xC5 ? 1 : b[p] & (c == 0x62 ? 3 : 31);
            p += skip;
            if (map < 1 || map > 3 || p >= end) return false;
            c = b[p++] & 255;
            kind = map == 2 ? 'M' : map == 3 ? 'c' : TWO.charAt(c);
            if (c == 0x77 && map == 1) kind = '.';
        } else {
            kind = ONE.charAt(c);
            if (x64) {
                if ("\u0006\u0007\u000E\u0016\u0017\u001E\u001F'/7?`ab".indexOf(c) >= 0 || c == 0x82 || c == 0x9A || c == 0xEA
                        || c == 0xCE || c >= 0xD4 && c <= 0xD6) return false;
            }
        }
        op = c;
        if (kind == '-') return false;
        if (kind == 'M' || kind == 'c' || kind == 'y') {
            if (p >= end) return false;
            modrm = p;
            int m = b[p++] & 255;
            mod = m >> 6;
            reg = m >> 3 & 7;
            rm = m & 7;
            if (mod != 3) {
                if (addr16) {
                    dispSize = mod == 1 ? 1 : mod == 2 || rm == 6 ? 2 : 0;
                    /* No Windows program for this game computes 16-bit addresses. The length is all that is needed. */
                    base = -2;
                } else {
                    base = rm;
                    if (rm == 4) {
                        if (p >= end) return false;
                        int s = b[p++] & 255;
                        scale = 1 << (s >> 6);
                        index = s >> 3 & 7 | (rex & 2) << 2;
                        if (index == 4) index = -1;
                        base = s & 7;
                    }
                    dispSize = mod == 1 ? 1 : mod == 2 || base == 5 ? 4 : 0;
                    if (mod == 0 && base == 5) {
                        rip = x64 && rm == 5;
                        base = -1;
                    } else {
                        base |= (rex & 1) << 3;
                    }
                }
                if (p + dispSize > end) return false;
                dispAt = p;
                disp = number(b, p, dispSize);
                p += dispSize;
            } else {
                rm |= (rex & 1) << 3;
            }
        }
        int n = 0;
        switch (kind) {
            case 'b': case 'c': n = 1; break;
            case 'z': case 'y': n = word ? 2 : 4; break;
            case 'r': n = word && !x64 ? 2 : 4; break;
            case 'v': n = wide ? 8 : word ? 2 : 4; break;
            case 'w': n = 2; break;
            case 'e': n = 3; break;
            case 'f': n = word ? 4 : 6; break;
            case 'o': n = x64 ? 8 : addr16 ? 2 : 4; break;
            default: break;
        }
        if (map == 0 && !vex && (c == 0xF6 || c == 0xF7) && reg < 2) n = c == 0xF6 ? 1 : word ? 2 : 4;
        if (p + n > end) return false;
        if (kind == 'o') {
            disp = number(b, p, n);
            dispAt = p;
            dispSize = n;
        } else {
            immAt = p;
            immSize = n;
            imm = number(b, p, Math.min(n, 8));
        }
        jump = map == 0 && !vex && (c >= 0x70 && c <= 0x7F || c >= 0xE0 && c <= 0xE3 || c == 0xE8 || c == 0xE9 || c == 0xEB)
                || map == 1 && !vex && c >= 0x80 && c <= 0x8F;
        /* The register numbers of the extension apply to the operand byte only after the "/0" to "/7" groups are known. */
        if (modrm >= 0 && !group()) reg |= (rex & 4) << 1;
        p += n;
        length = p - at;
        ok = true;
        return true;
    }

    private static long number(byte[] b, int p, int n) {
        long v = 0;
        for (int i = 0; i < n; i++) v |= (b[p + i] & 255L) << (8 * i);
        return n == 0 || n >= 8 ? v : v << (64 - 8 * n) >> (64 - 8 * n);
    }

    /** The register field selects the operation instead of a register. */
    private boolean group() {
        if (vex) return false;
        if (map == 1) return op == 0xBA || op >= 0x71 && op <= 0x73 || op == 0xAE || op == 0xC7 || op == 0x18 || op < 2;
        if (map != 0) return false;
        return op >= 0x80 && op <= 0x83 || op == 0x8F || op == 0xC0 || op == 0xC1 || op == 0xC6 || op == 0xC7
                || op >= 0xD0 && op <= 0xD3 || op == 0xF6 || op == 0xF7 || op >= 0xFE;
    }

    boolean memory() {
        return modrm >= 0 && mod != 3 || map == 0 && op >= 0xA0 && op <= 0xA3;
    }

    /**
     * The same text for all encodings of one 32-bit instruction. Assemblers choose freely between some of them, so the
     * bytes of a moved instruction may differ from those in the game.
     */
    String meaning() {
        int o = op;
        int r = reg;
        int m = mod == 3 ? rm : -1;
        if (map == 0 && mod == 3 && modrm >= 0 && (o & 2) != 0 && (o < 0x40 && (o & 4) == 0 || o == 0x8A || o == 0x8B)) {
            o &= ~2;
            m = reg;
            r = rm;
        }
        int b = memory() ? base : -1;
        int i = memory() ? index : -1;
        if (b >= 0 && i >= 0 && scale == 1 && i < b) {
            b = index;
            i = base;
        }
        return map + "." + o + "." + r + "." + m + "." + b + "." + i + "." + (i < 0 ? 1 : scale) + "." + disp + "." + imm + "." + word + "." + rep
                + "." + segment + "." + vex;
    }

    /** Target of a direct jump or call when the instruction lies at "va". */
    long target(long va) {
        long to = va + length + imm;
        /* 32-bit addresses start again at 0, and the caves lie so high that jumps to them do. */
        return wideAddresses ? to : to & 0xFFFFFFFFL;
    }

    boolean isCall() {
        return map == 0 && op == 0xE8;
    }

    boolean conditional() {
        return map == 0 && op >= 0x70 && op <= 0x7F || map == 1 && op >= 0x80 && op <= 0x8F;
    }

    /** Execution never goes on behind this instruction. */
    boolean stops() {
        return map == 1 && op == 0x0B || map == 0 && !vex && (op == 0xC3 || op == 0xC2 || op == 0xCB || op == 0xCA || op == 0xE9 || op == 0xEB || op == 0xCC
                || op == 0xFF && (reg == 4 || reg == 5));
    }

    /** The instruction changes its memory operand. Only what appears in game code is known here. */
    boolean writesMemory() {
        if (!memory()) return false;
        if (map == 0) {
            if (op < 0x40) return (op & 7) < 2 && op < 0x38;
            if (op == 0x80 || op == 0x81 || op == 0x83) return reg != 7;
            if (op == 0x86 || op == 0x87 || op == 0x88 || op == 0x89 || op == 0x8F || op == 0xA2 || op == 0xA3) return true;
            if (op == 0xC0 || op == 0xC1 || op == 0xC6 || op == 0xC7 || op >= 0xD0 && op <= 0xD3) return true;
            if (op == 0xF6 || op == 0xF7) return reg == 2 || reg == 3;
            if (op == 0xFE || op == 0xFF) return reg < 2;
            if (op == 0xD9) return reg == 2 || reg == 3 || reg >= 6;
            if (op == 0xDB || op == 0xDF || op == 0xDD) return reg != 0 && reg != 5 && !(op == 0xDD && reg == 4)
                    && !(op == 0xDF && reg == 4);
            return false;
        }
        if (map != 1) return false;
        return op == 0x11 || op == 0x13 || op == 0x17 || op == 0x29 || op == 0x2B || op == 0x7E && rep != 0xF3 || op == 0x7F
                || op == 0xD6 || op == 0xE7 || op >= 0x90 && op <= 0x9F || op == 0xAB || op == 0xB3 || op == 0xBB || op == 0xC0
                || op == 0xC1 || op == 0xB0 || op == 0xB1;
    }

    /** General register that gets a new value: 0-7, -1 for none, 8 for several or one that is not known here. */
    int writesRegister() {
        if (map == 0) {
            if (op < 0x40) {
                int k = op & 7;
                if (op >= 0x38 || k > 5) return -1;
                if (k > 3) return 0;
                return k > 1 ? narrow(reg, k == 2) : mod == 3 ? narrow(rm, k == 0) : -1;
            }
            if (op < 0x50) return op & 7;
            if (op >= 0x58 && op <= 0x5F) return op & 7;
            if (op == 0x61) return 8;
            if (op == 0x69 || op == 0x6B || op == 0x8B || op == 0x8D) return reg;
            if (op == 0x8A) return narrow(reg, true);
            if (op == 0x80 || op == 0x81 || op == 0x83) return mod == 3 && reg != 7 ? narrow(rm, op == 0x80) : -1;
            if (op == 0x86 || op == 0x87) return 8;
            if (op == 0x88 || op == 0x89 || op == 0xC6 || op == 0xC7) return mod == 3 ? narrow(rm, (op & 1) == 0) : -1;
            if (op > 0x90 && op < 0x98) return 8;
            if (op == 0x98 || op == 0xA0 || op == 0xA1) return 0;
            if (op == 0x99) return 2;
            if (op >= 0xB0 && op <= 0xB7) return narrow(op & 7, true);
            if (op >= 0xB8 && op <= 0xBF) return op & 7;
            if (op == 0xC0 || op == 0xC1 || op >= 0xD0 && op <= 0xD3) return mod == 3 ? narrow(rm, (op & 1) == 0) : -1;
            if (op == 0xF6 || op == 0xF7) return reg < 2 ? -1 : reg < 4 ? mod == 3 ? narrow(rm, op == 0xF6) : -1 : 8;
            if (op == 0xFE || op == 0xFF) return reg < 2 && mod == 3 ? narrow(rm, op == 0xFE) : reg == 2 ? 8 : -1;
            return op == 0xE8 || op >= 0xA4 && op <= 0xA5 || op >= 0xAA && op <= 0xAF ? 8 : -1;
        }
        if (map != 1) return 8;
        if (op >= 0x40 && op <= 0x4F || op == 0xAF || op == 0xB6 || op == 0xB7 || op >= 0xBC && op <= 0xBF || op == 0x2C
                || op == 0x2D || op == 0x50) return reg;
        if (op == 0x7E && rep == 0) return mod == 3 ? rm : -1;
        if (op >= 0x90 && op <= 0x9F) return mod == 3 ? narrow(rm, true) : -1;
        return op == 0xA2 || op == 0x31 || op >= 0xC8 && op <= 0xCF ? 8 : -1;
    }

    private static int narrow(int r, boolean eight) {
        return eight ? r & 3 : r;
    }

    /**
     * Start of the instruction of the game that covers "va". Reading x86 from a wrong start falls into step after a few
     * instructions, so many starts in front of it are tried and the answer most of them agree on wins. -1 when they do not.
     */
    static long startOf(TrainerImage img, long va) throws java.io.IOException {
        int back = 96;
        byte[] b = img.read(va - back, back + 16);
        if (b == null) return -1;
        TrainerX86 x = new TrainerX86();
        int[] votes = new int[back + 1];
        int all = 0;
        for (int from = 0; from < back - 24; from++) {
            int p = from;
            while (p <= back) {
                if (!x.decode(b, p, b.length, false) || p + x.length > back) break;
                p += x.length;
            }
            if (p > back || !x.ok) continue;
            votes[p]++;
            all++;
        }
        for (int i = 0; i <= back; i++) if (votes[i] * 4 > all * 3 && all > 8) return va - back + i;
        return -1;
    }
}
