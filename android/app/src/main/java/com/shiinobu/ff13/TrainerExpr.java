package com.shiinobu.ff13;

import com.shiinobu.ff13.TrainerPlan.Path;
import com.shiinobu.ff13.TrainerPlan.Unsupported;
import java.io.IOException;
import java.util.Locale;

/**
 * Address expressions of Cheat Engine: "ffxiiiimg.exe"+1234, [name+10]+4, (long)[ffxiiiimg.exe+1234]. Square brackets
 * read a pointer. Where the game program holds the pointer in memory that never changes, its value is known at once;
 * everywhere else it becomes one more step of the pointer path.
 */
final class TrainerExpr {
    /** A name that only another script may know. */
    static final class Missing extends Exception {
        private static final long serialVersionUID = 1L;
        final String name;

        Missing(String name) {
            super(name, null, false, false);
            this.name = name;
        }
    }

    interface Names {
        /** Address of a name of the table, null when it has none. */
        Long find(String name) throws Unsupported;
    }

    private static final int MAX_DEPTH = 16;

    private final String s;
    private final TrainerImage img;
    private final Names names;
    private int p;
    private int depth;

    private TrainerExpr(String s, TrainerImage img, Names names) {
        this.s = s;
        this.img = img;
        this.names = names;
    }

    static Path parse(String text, TrainerImage img, Names names) throws Unsupported, Missing, IOException {
        TrainerExpr e = new TrainerExpr(text.trim(), img, names);
        if (e.s.isEmpty() || e.s.length() > 1000) throw e.bad();
        Path r = e.sum();
        if (e.p < e.s.length()) throw e.bad();
        return r;
    }

    private Unsupported bad() {
        return new Unsupported("Its address cannot be understood: \"" + TrainerPlan.clean(s, 60).replace('"', '\'') + "\".");
    }

    private void blanks() {
        while (p < s.length() && s.charAt(p) <= ' ') p++;
    }

    private Path sum() throws Unsupported, Missing, IOException {
        Path left = null;
        boolean minus = false;
        while (true) {
            blanks();
            while (p < s.length() && (s.charAt(p) == '+' || s.charAt(p) == '-')) {
                minus ^= s.charAt(p++) == '-';
                blanks();
            }
            Path t = product();
            if (left == null) {
                if (minus && !t.fixed()) throw bad();
                left = minus ? new Path(-t.base) : t;
            } else if (t.fixed()) {
                left = left.plus(minus ? -signed(t.base) : signed(t.base));
            } else if (left.fixed() && !minus) {
                left = t.plus(signed(left.base));
            } else {
                throw bad();
            }
            minus = false;
            blanks();
            if (p >= s.length() || s.charAt(p) == ']') return left;
            if (s.charAt(p) != '+' && s.charAt(p) != '-') throw bad();
        }
    }

    private static long signed(long v) {
        return (int) v;
    }

    private Path product() throws Unsupported, Missing, IOException {
        Path a = term();
        while (true) {
            blanks();
            if (p >= s.length() || s.charAt(p) != '*') return a;
            p++;
            blanks();
            Path b = term();
            if (!a.fixed() || !b.fixed()) throw bad();
            a = new Path(a.base * b.base);
        }
    }

    private Path term() throws Unsupported, Missing, IOException {
        if (p >= s.length()) throw bad();
        int size = 4;
        boolean sign = false;
        if (s.charAt(p) == '(') {
            int e = s.indexOf(')', p);
            if (e < 0) throw bad();
            switch (s.substring(p + 1, e).trim().toLowerCase(Locale.ROOT)) {
                case "byte": size = 1; break;
                case "char": size = 1; sign = true; break;
                case "word": size = 2; break;
                case "short": size = 2; sign = true; break;
                case "dword": case "long": case "int": case "pointer": break;
                default: throw bad();
            }
            p = e + 1;
            blanks();
            if (p >= s.length() || s.charAt(p) != '[') throw bad();
        }
        char c = s.charAt(p);
        if (c == '[') {
            if (++depth > MAX_DEPTH) throw bad();
            p++;
            Path in = sum();
            if (p >= s.length() || s.charAt(p) != ']') throw bad();
            p++;
            depth--;
            if (in.fixed() && img.isConstant(in.base, size)) {
                long v = 0;
                byte[] b = img.read(in.base, size);
                for (int i = 0; i < size; i++) v |= (b[i] & 255L) << (8 * i);
                if (sign) v = size == 1 ? (byte) v : (short) v;
                Path r = new Path(v);
                if (img.isCode(in.base, size)) r.via = in.base;
                return r;
            }
            if (size != 4) throw bad();
            return in.follow();
        }
        if (c == '"') {
            int e = s.indexOf('"', p + 1);
            if (e < 0) throw bad();
            String n = s.substring(p + 1, e);
            p = e + 1;
            return name(n);
        }
        int from = p;
        while (p < s.length() && "+-*[]()\" ,".indexOf(s.charAt(p)) < 0) p++;
        String n = s.substring(from, p);
        if (n.isEmpty()) throw bad();
        if (n.startsWith("#")) {
            try {
                return new Path(Long.parseLong(n.substring(1)));
            } catch (NumberFormatException x) {
                throw bad();
            }
        }
        return name(n);
    }

    private Path name(String n) throws Unsupported, Missing {
        Long a = names == null ? null : names.find(n);
        if (a != null) return new Path(a);
        a = module(n);
        if (a != null) return new Path(a);
        long v = TrainerAsm.hexNumber(n);
        if (v >= 0 && v <= 0xFFFFFFFFL) return new Path(v);
        if (v >= 0) throw bad();
        throw new Missing(n);
    }

    /** Start of the program when the name means the game. Another program or library is a clear no. */
    static Long module(String n) throws Unsupported {
        String low = n.toLowerCase(Locale.ROOT);
        if (low.equals(TrainerImage.MODULE) || low.equals("$process") || low.equals("ffxiiiimg")) return 0x400000L;
        if (low.endsWith(".exe") || low.endsWith(".dll")) {
            throw new Unsupported("It changes another program: \"" + TrainerPlan.clean(n, 40) + "\".");
        }
        return null;
    }
}
