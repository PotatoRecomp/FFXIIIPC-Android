package com.shiinobu.ff13;

import com.shiinobu.ff13.TrainerImage.Sig;
import com.shiinobu.ff13.TrainerPlan.Path;
import com.shiinobu.ff13.TrainerPlan.Unsupported;
import java.io.IOException;
import java.nio.charset.Charset;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * Finds out what a trainer written in C# or Visual Basic would write into the game. Nothing of it is run: the tables of
 * the program are read, and its methods are followed on paper with every value either known or unknown. Where a
 * decision is unknown, both ways are looked at. Calls of WriteProcessMemory count, and those of the libraries most .NET
 * trainers use for it. The proof is the same as for all programs, see TrainerFinds.
 */
final class TrainerNet {
    private static final Charset UTF8 = Charset.forName("UTF-8");
    private static final Charset UTF16 = Charset.forName("UTF-16LE");
    private static final long GAME = 0x400000L;
    private static final long GAME_PTR = 0x90000000L;
    private static final int MAX_FILE = 32 << 20;
    private static final long STEPS_ROUND = 2500000;
    private static final int STEPS_ROOT = 200000;
    private static final int MAX_DEPTH = 14;
    /** How often an unknown decision is followed both ways. Later arrivals leave the loop. */
    private static final int FORKS = 3;
    private static final int MAX_ARRAY = 1 << 16;

    /** Columns of the metadata tables: "2" and "4" bytes, "S"tring, "G"uid, "B"lob, "t" + table, "c" + coded index. */
    private static final String[] TABLES = {
        "2 S G G G", "cR S S", "4 S S cT t04 t06", "t04", "2 S B", "t06", "4 2 2 S B t08", "t08", "2 2 S", "t02 cT", "cM S B",
        "2 cC B", "cA cY B", "cF B", "2 cD B", "2 4 t02", "4 t04", "B", "t02 t14", "t14", "2 S cT", "t02 t17", "t17", "2 S B",
        "2 t06 cS", "t02 cO cO", "S", "B", "2 cW S t1A", "4 t04", "4 4", "4", "4 2 2 2 2 4 B S S", "4", "4 4 4",
        "2 2 2 2 4 B S S B", "4 t23", "4 4 4 t23", "4 S B", "4 4 S S cI", "4 4 S cI", "t02 t02", "2 2 cG S", "cO B", "t2A cT",
    };
    /** Coded index: letter, bits for the table, the tables. */
    private static final String[] CODED = {
        "T 2 02 01 1B", "C 2 04 08 17", "A 5 06 04 01 02 08 09 0A 00 0E 17 14 11 1A 1B 20 23 26 27 28 2A 2C 2B", "F 1 04 08",
        "D 2 02 06 20", "M 3 02 01 1A 06 1B", "S 1 14 17", "O 1 06 0A", "W 1 04 06", "I 2 26 23 27", "Y 3 06 0A", "R 2 00 1A 23 01",
        "G 1 02 06",
    };

    private static final class Method {
        String name;
        String type;
        long rva;
        int params;
        boolean self;
        boolean returns;
        int[] kinds;
        /** Name of the Windows function behind it. */
        String windows;
    }

    /** A value on paper. Null stands for "unknown". */
    private static final class V {
        /**
         * 'i' number, 'd' floating point, 's' text, 'a' array of numbers, 'o' array of anything, 'r' reference to a
         * variable, 'c' variable of a class with unknown contents, 'm' method, 't' data of the program, '0' null, 'n' any
         * other object.
         */
        final char kind;
        long n;
        double d;
        String s;
        byte[] b;
        V[] items;
        /** Bytes of a number or of the elements of an array. */
        int size = 4;
        boolean single;
        /** Address that a byte pattern led to. It survives all kinds of wrapping. */
        boolean found;
        /** Something unknown was stored into the array. */
        boolean vague;
        /** References: the frame, -1 for a variable of a class; "n" is the number of the variable or its token. */
        int frame;

        V(char kind, long n) {
            this.kind = kind;
            this.n = n;
        }

        static V num(long n, int size) {
            V v = new V('i', n);
            v.size = size;
            return v;
        }

        static V text(String s) {
            V v = new V('s', 0);
            v.s = s;
            return v;
        }

        static V bytes(byte[] b) {
            V v = new V('a', 0);
            v.size = 1;
            v.b = b;
            return v;
        }

        static V real(double d, boolean single) {
            V v = new V('d', 0);
            v.d = d;
            v.single = single;
            return v;
        }

        /** Arrays are shared, so a copy of a whole condition has to keep shared ones shared. */
        V copy(Map<V, V> done) {
            if (kind != 'a' && kind != 'o') return this;
            V c = done.get(this);
            if (c != null) return c;
            c = new V(kind, n);
            c.size = size;
            c.vague = vague;
            c.b = b == null ? null : b.clone();
            done.put(this, c);
            if (items != null) {
                c.items = new V[items.length];
                for (int i = 0; i < items.length; i++) c.items[i] = items[i] == null ? null : items[i].copy(done);
            }
            return c;
        }

        boolean same(V o) {
            if (o == null || kind != o.kind || vague || o.vague) return false;
            if (kind == 'a') return Arrays.equals(b, o.b);
            if (kind == 'o') {
                if (items.length != o.items.length) return false;
                for (int i = 0; i < items.length; i++) if (items[i] == null || !items[i].same(o.items[i])) return false;
                return true;
            }
            return n == o.n && d == o.d && (s == null ? o.s == null : s.equals(o.s));
        }
    }

    private static final class Frame {
        Method method;
        int token;
        byte[] c;
        int pc;
        V[] args;
        V[] locals = new V[64];
        List<V> stack = new ArrayList<>();
    }

    private static final class State {
        List<Frame> frames = new ArrayList<>();
        Map<Integer, V> fields = new HashMap<>();
        long group;

        State copy() {
            State s = new State();
            Map<V, V> done = new IdentityHashMap<>();
            for (Frame f : frames) {
                Frame g = new Frame();
                g.method = f.method;
                g.token = f.token;
                g.c = f.c;
                g.pc = f.pc;
                g.args = f.args.clone();
                g.locals = f.locals.clone();
                for (int i = 0; i < g.args.length; i++) if (g.args[i] != null) g.args[i] = g.args[i].copy(done);
                for (int i = 0; i < g.locals.length; i++) if (g.locals[i] != null) g.locals[i] = g.locals[i].copy(done);
                for (V v : f.stack) g.stack.add(v == null ? null : v.copy(done));
                s.frames.add(g);
            }
            for (Map.Entry<Integer, V> e : fields.entrySet()) s.fields.put(e.getKey(), e.getValue() == null ? null : e.getValue().copy(done));
            s.group = group;
            return s;
        }
    }

    private static final class Field {
        V value;
        boolean open;
    }

    private final TrainerReader.Job job;
    private final TrainerFinds finds;
    private Map<Integer, Field> fields = new HashMap<>();
    private Map<Integer, Field> lastFields = new HashMap<>();
    private final Map<Integer, String> controlText = new HashMap<>();
    private final Map<Integer, Integer> handlerOf = new HashMap<>();
    private final Map<Long, Long> made = new HashMap<>();
    private final List<Path> pointers = new ArrayList<>();
    private final Map<String, Integer> pointerOf = new HashMap<>();
    /** Methods that lead to a write into the game. */
    private final Set<Integer> writers = new HashSet<>();
    private long steps;
    private long groups;
    private int root;
    private boolean titled;

    private final TrainerPe pe;
    private byte[] m;
    private int strings;
    private int stringsEnd;
    private int us;
    private int usEnd;
    private int blob;
    private int blobEnd;
    private final int[] rows = new int[64];
    private final int[] at = new int[64];
    private final int[] rowSize = new int[64];
    private final int[][] columns = new int[64][];
    private int heaps;
    private final Map<Integer, Method> methods = new HashMap<>();

    private TrainerNet(TrainerPe pe, TrainerReader.Job job) {
        this.pe = pe;
        this.job = job;
        this.finds = new TrainerFinds(job);
    }

    static void read(TrainerPe pe, TrainerReader.Job job) throws IOException {
        TrainerNet n = new TrainerNet(pe, job);
        if (n.open()) n.read();
    }

    /* ---- Metadata ---- */

    private boolean open() throws IOException {
        byte[] h = pe.atVa(pe.directory(14), 72);
        if (h == null) return false;
        long size = TrainerPe.u32(h, 12);
        if (size < 32 || size > MAX_FILE) return false;
        m = pe.atVa(pe.base + TrainerPe.u32(h, 8), (int) size);
        if (m == null || TrainerPe.i32(m, 0) != 0x424A5342) return false;
        long p = 16 + TrainerPe.u32(m, 12);
        if (p + 4 > m.length) return false;
        int n = TrainerPe.u16(m, (int) p + 2);
        p += 4;
        int tables = -1;
        for (int i = 0; i < n && p + 12 <= m.length; i++) {
            long off = TrainerPe.u32(m, (int) p);
            long len = TrainerPe.u32(m, (int) p + 4);
            int e = (int) p + 8;
            StringBuilder name = new StringBuilder();
            while (e < m.length && m[e] != 0 && name.length() < 32) name.append((char) m[e++]);
            if (off <= m.length && len <= m.length - off) {
                int from = (int) off;
                int to = (int) (off + len);
                switch (name.toString()) {
                    case "#~": case "#-": tables = from; break;
                    case "#Strings": strings = from; stringsEnd = to; break;
                    case "#US": us = from; usEnd = to; break;
                    case "#Blob": blob = from; blobEnd = to; break;
                    default: break;
                }
            }
            p += 8 + (name.length() + 4 & ~3);
        }
        return tables >= 0 && layout(tables);
    }

    private boolean layout(int t) {
        if (t + 24 > m.length) return false;
        heaps = m[t + 6];
        long valid = TrainerPe.i64(m, t + 8);
        int p = t + 24;
        for (int i = 0; i < 64; i++) {
            if ((valid >> i & 1) == 0) continue;
            if (p + 4 > m.length || i >= TABLES.length) return false;
            long n = TrainerPe.u32(m, p);
            if (n > 1 << 24) return false;
            rows[i] = (int) n;
            p += 4;
        }
        long pos = p;
        for (int i = 0; i < TABLES.length; i++) {
            String[] c = TABLES[i].split(" ");
            columns[i] = new int[c.length + 1];
            int o = 0;
            for (int k = 0; k < c.length; k++) {
                columns[i][k] = o;
                o += width(c[k]);
            }
            columns[i][c.length] = o;
            rowSize[i] = o;
            at[i] = (int) pos;
            pos += (long) rows[i] * o;
            if (pos > m.length) return false;
        }
        return true;
    }

    private int width(String c) {
        switch (c.charAt(0)) {
            case '2': return 2;
            case '4': return 4;
            case 'S': return (heaps & 1) != 0 ? 4 : 2;
            case 'G': return (heaps & 2) != 0 ? 4 : 2;
            case 'B': return (heaps & 4) != 0 ? 4 : 2;
            case 't': return rows[Integer.parseInt(c.substring(1), 16)] > 0xFFFF ? 4 : 2;
            default: break;
        }
        for (String d : CODED) {
            if (d.charAt(0) != c.charAt(1)) continue;
            String[] w = d.split(" ");
            int most = 0;
            for (int i = 2; i < w.length; i++) most = Math.max(most, rows[Integer.parseInt(w[i], 16)]);
            return most > 0xFFFF >> Integer.parseInt(w[1]) ? 4 : 2;
        }
        return 2;
    }

    /** Cell of a table, rows count from 1. */
    private int cell(int table, int row, int column) {
        if (row < 1 || row > rows[table]) return 0;
        int o = at[table] + (row - 1) * rowSize[table] + columns[table][column];
        return columns[table][column + 1] - columns[table][column] == 2 ? TrainerPe.u16(m, o) : TrainerPe.i32(m, o);
    }

    private String string(int i) {
        long p = strings + (i & 0xFFFFFFFFL);
        if (p >= stringsEnd) return "";
        int e = (int) p;
        while (e < stringsEnd && m[e] != 0 && e - p < 512) e++;
        return new String(m, (int) p, e - (int) p, UTF8);
    }

    private int length;

    /** Reads a packed number into "length" and returns where it ends, -1 when it is damaged. */
    private int number(long p, int end) {
        if (p < 0 || p >= end) return -1;
        int o = (int) p;
        int c = m[o] & 255;
        int head = c < 0x80 ? 1 : c < 0xC0 ? 2 : 4;
        if (o + head > end) return -1;
        length = head == 1 ? c : head == 2 ? (c & 63) << 8 | m[o + 1] & 255
                : (c & 31) << 24 | (m[o + 1] & 255) << 16 | (m[o + 2] & 255) << 8 | m[o + 3] & 255;
        return o + head;
    }

    /** As number(), for the length in front of a blob: all of its bytes have to be there. */
    private int packed(long p, int end) {
        int o = number(p, end);
        return o < 0 || length > end - o ? -1 : o;
    }

    private String userString(int token) {
        int p = packed(us + (token & 0xFFFFFFL), usEnd);
        return p < 0 || length > 1 << 16 ? "" : new String(m, p, length & ~1, UTF16);
    }

    private Method method(int token) {
        if (token >>> 24 == 0x2B) {
            int c = cell(0x2B, token & 0xFFFFFF, 0);
            token = ((c & 1) == 0 ? 0x06000000 : 0x0A000000) | c >>> 1;
        }
        int table = token >>> 24;
        int row = token & 0xFFFFFF;
        if (table != 6 && table != 0x0A || row < 1 || row > rows[table]) return null;
        Method x = methods.get(token);
        if (x != null) return x;
        x = new Method();
        x.name = string(cell(table, row, table == 6 ? 3 : 1));
        x.type = "";
        if (table == 6) {
            x.rva = cell(6, row, 0) & 0xFFFFFFFFL;
        } else {
            int c = cell(0x0A, row, 0);
            if ((c & 7) == 1) x.type = string(cell(1, c >>> 3, 1));
        }
        signature(x, cell(table, row, table == 6 ? 4 : 2));
        methods.put(token, x);
        return x;
    }

    private int sigAt;

    private void signature(Method x, int index) {
        int p = packed(blob + (index & 0xFFFFFFFFL), blobEnd);
        x.kinds = new int[0];
        if (p < 0 || length < 3) return;
        int end = p + length;
        int c = m[p++];
        x.self = (c & 0x20) != 0;
        if ((c & 0x10) != 0) p = number(p, end);
        int q = number(p, end);
        if (q < 0) return;
        x.params = Math.min(length, 64);
        sigAt = q;
        x.returns = type(end, 0) != 1;
        x.kinds = new int[x.params];
        for (int i = 0; i < x.params; i++) x.kinds[i] = type(end, 0);
    }

    /** Kind of the next type of a signature, and a step over it. Arrays of bytes come back as 0x105. */
    private int type(int end, int depth) {
        if (sigAt < 0 || sigAt >= end || depth > 16) return 0;
        int c = m[sigAt++] & 255;
        switch (c) {
            case 0x0F: case 0x45:
                type(end, depth + 1);
                return c;
            /* "ref" and "out": the kind behind it matters for arrays that come back. */
            case 0x10: return 0x400 | type(end, depth + 1);
            case 0x1D: return 0x100 | type(end, depth + 1);
            case 0x11: case 0x12: case 0x13: case 0x1E:
                sigAt = number(sigAt, end);
                return c;
            case 0x1F: case 0x20:
                sigAt = number(sigAt, end);
                return type(end, depth + 1);
            case 0x15: {
                type(end, depth + 1);
                sigAt = number(sigAt, end);
                int n = length;
                for (int i = 0; i < n && i < 16 && sigAt > 0; i++) type(end, depth + 1);
                return c;
            }
            case 0x14: {
                int t = type(end, depth + 1);
                sigAt = number(sigAt, end);
                for (int k = 0; k < 2 && sigAt > 0; k++) {
                    sigAt = number(sigAt, end);
                    int n = length;
                    for (int i = 0; i < n && i < 16 && sigAt > 0; i++) sigAt = number(sigAt, end);
                }
                return 0x200 | t;
            }
            default: return c;
        }
    }

    private static final int[] SIZES = new int[256];

    static {
        for (int i : new int[] {0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x1F, 0xDE}) SIZES[i] = 1;
        for (int i = 0x2B; i <= 0x37; i++) SIZES[i] = 1;
        for (int i = 0x38; i <= 0x44; i++) SIZES[i] = 4;
        for (int i : new int[] {0x20, 0x22, 0x27, 0x28, 0x29, 0x6F, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x79, 0x7B, 0x7C, 0x7D, 0x7E,
            0x7F, 0x80, 0x81, 0x8C, 0x8D, 0x8F, 0xA3, 0xA4, 0xA5, 0xC2, 0xC6, 0xD0, 0xDD}) SIZES[i] = 4;
        SIZES[0x21] = SIZES[0x23] = 8;
    }

    /** Length of the operand of the instruction at c[p], which may be the second byte after FE. */
    private static int operand(byte[] c, int p, boolean two) {
        int op = c[p] & 255;
        if (!two && op == 0x45) {
            if (p + 5 > c.length) return -1;
            long n = TrainerPe.u32(c, p + 1);
            return n > 4096 ? -1 : 4 + 4 * (int) n;
        }
        if (!two) return SIZES[op];
        if (op == 0x06 || op == 0x07 || op == 0x15 || op == 0x16 || op == 0x1C) return 4;
        if (op >= 0x09 && op <= 0x0E) return 2;
        return op == 0x12 || op == 0x19 ? 1 : 0;
    }

    private byte[] body(Method x) throws IOException {
        byte[] h = pe.atVa(pe.base + x.rva, 1);
        if (h == null) return null;
        if ((h[0] & 3) == 2) return pe.atVa(pe.base + x.rva + 1, (h[0] & 255) >> 2);
        h = pe.atVa(pe.base + x.rva, 12);
        if (h == null || (h[0] & 3) != 3) return null;
        long n = TrainerPe.u32(h, 4);
        return n > 1 << 20 ? null : pe.atVa(pe.base + x.rva + 12, (int) n);
    }

    /* ---- Following the methods ---- */

    private void read() throws IOException {
        byte[][] t = {"ffxiiiimg".getBytes("US-ASCII"), "ffxiiiimg".getBytes("UTF-16LE")};
        int[] n = pe.find(t, 96L << 20);
        boolean named = n[0] + n[1] > 0;
        for (int i = 1; i <= rows[0x1C]; i++) {
            int c = cell(0x1C, i, 1);
            Method x = (c & 1) == 1 ? method(0x06000000 | c >>> 1) : null;
            if (x == null) continue;
            x.windows = plain(string(cell(0x1C, i, 2)));
            if (x.windows.contains("writeprocessmemory") || x.windows.contains("writevirtualmemory") || x.windows.equals("virtualallocex")
                    || x.windows.equals("createremotethread")) writers.add(0x06000000 | c >>> 1);
        }
        reach();
        /* Each round knows what the one before found: variables, captions, places of byte patterns. The last one counts. */
        long before = -1;
        for (int round = 0; round < 7 && !job.late(); round++) {
            steps = 0;
            finds.restart();
            fields = new HashMap<>();
            for (int i = 1; i <= Math.min(rows[6], 20000) && steps < STEPS_ROUND && !job.late(); i++) {
                Method x = method(0x06000000 | i);
                if (x.rva != 0 && x.windows == null) follow(0x06000000 | i, x);
            }
            lastFields = fields;
            long now = finds.sigs.size() + 31L * handlerOf.size() + 977L * controlText.size() + (long) pointers.size() << 40;
            for (Map.Entry<Integer, Field> e : fields.entrySet()) {
                Field f = e.getValue();
                if (!f.open && f.value != null) now += (e.getKey() + 1L) * (f.value.kind + 7 * f.value.n + 1);
            }
            finds.scan();
            if (now == before) break;
            before = now;
        }
        finds.finish(named);
        finds.leftovers(named);
    }

    private static String plain(String s) {
        String n = s;
        int l = n.length();
        if (l > 4 && (n.charAt(l - 1) == 'A' || n.charAt(l - 1) == 'W') && Character.isLowerCase(n.charAt(l - 2))) n = n.substring(0, l - 1);
        return n.toLowerCase(Locale.ROOT);
    }

    /** Which methods call which, to know the ones that end in a write. */
    private void reach() throws IOException {
        List<int[]> calls = new ArrayList<>();
        for (int i = 1; i <= Math.min(rows[6], 20000); i++) {
            Method x = method(0x06000000 | i);
            byte[] c = x.rva == 0 || job.late() ? null : body(x);
            for (int p = 0; c != null && p < c.length && calls.size() < 1000000;) {
                boolean two = (c[p] & 255) == 0xFE && p + 1 < c.length;
                int o = two ? p + 1 : p;
                int n = operand(c, o, two);
                if (n < 0 || o + 1 + n > c.length) break;
                int op = c[o] & 255;
                if (!two && (op == 0x28 || op == 0x6F || op == 0x73)) {
                    int to = TrainerPe.i32(c, o + 1);
                    if (to >>> 24 == 6) calls.add(new int[] {0x06000000 | i, to});
                }
                p = o + 1 + n;
            }
        }
        for (int depth = 0; depth < MAX_DEPTH; depth++) {
            boolean more = false;
            for (int[] c : calls) if (writers.contains(c[1])) more |= writers.add(c[0]);
            if (!more) break;
        }
    }

    private void follow(int token, Method x) throws IOException {
        root = token;
        String name = x.name;
        Integer c = handlerOf.get(root);
        if (name.equals("MoveNext")) {
            /* The compiler turns an "async" method into a class of its own that is named after it. */
            String t = owner(token & 0xFFFFFF);
            int end = t.indexOf('>');
            if (t.startsWith("<") && end > 1) name = t.substring(1, end);
            for (Map.Entry<Integer, Integer> e : handlerOf.entrySet()) {
                Method h = c != null ? null : method(e.getKey());
                if (h != null && h.name.equals(name)) c = e.getValue();
            }
        }
        String title = c == null ? null : controlText.get(c);
        if (title == null) title = spoken(name);
        titled = title != null;
        State s = new State();
        s.group = ++groups;
        V[] args = new V[x.params + (x.self ? 1 : 0)];
        if (!enter(s, token, x, args)) return;
        List<State> todo = new ArrayList<>();
        todo.add(s);
        Map<Long, int[]> forks = new HashMap<>();
        long mine = 0;
        while (!todo.isEmpty()) {
            s = todo.remove(todo.size() - 1);
            while (!s.frames.isEmpty()) {
                if (++mine > STEPS_ROOT || (++steps & 1023) == 0 && job.late()) return;
                if (title != null && s.frames.size() == 1) finds.text(s.group, title);
                if (!step(s, todo, forks)) break;
            }
        }
    }

    /** Name of the class that a method of this program belongs to. */
    private String owner(int row) {
        int t = 0;
        for (int i = 1; i <= rows[2]; i++) {
            int first = cell(2, i, 5);
            if (first > row) break;
            t = i;
        }
        return t == 0 ? "" : string(cell(2, t, 1));
    }

    private boolean enter(State s, int token, Method x, V[] args) throws IOException {
        int same = 0;
        for (Frame f : s.frames) if (f.token == token) same++;
        byte[] c = s.frames.size() >= MAX_DEPTH || same > 1 ? null : body(x);
        if (c == null) return false;
        Frame f = new Frame();
        f.method = x;
        f.token = token;
        f.c = c;
        f.args = args;
        s.frames.add(f);
        return true;
    }

    /** "InfiniteHp_CheckedChanged" tells a name, "button3_Click" does not. */
    private static String spoken(String method) {
        String n = method.replaceAll("_(Click|CheckedChanged|CheckStateChanged|Tick|Checked|Unchecked|Toggled)$", "");
        if (n.equals(method) || n.length() < 4 || !n.matches("[A-Za-z][A-Za-z0-9_]*")) return null;
        if (n.toLowerCase(Locale.ROOT).matches("(btn|chk|cb|tmr)?(button|check_?box|radio_?button|timer|picture_?box|label|link_?label|tool_?strip.*|"
                + "menu.*|form|window|toggle|switch|panel|metro.*|guna.*|control|start|attach|update|exit|close|main)*_?\\d*")) return null;
        n = n.replaceAll("^(btn|chk|cb|tmr|button|checkBox|timer)_?(?=[A-Z])", "").replace('_', ' ');
        return n.replaceAll("(?<=[a-z0-9])(?=[A-Z])", " ").trim();
    }

    private static V pop(List<V> s) {
        return s.isEmpty() ? null : s.remove(s.size() - 1);
    }

    private static boolean is(V v, char kind) {
        return v != null && v.kind == kind;
    }

    /** 1 true, 0 false, -1 unknown. */
    private static int truth(V v) {
        if (v == null || v.kind == 'c') return -1;
        return v.kind == 'i' ? v.n != 0 ? 1 : 0 : v.kind == '0' ? 0 : 1;
    }

    private static int compare(int op, V l, V r) {
        if (is(l, '0') || is(r, '0')) {
            V o = is(l, '0') ? r : l;
            if (o == null || o.kind == 'c' || o.kind == 'i') return -1;
            boolean equal = o.kind == '0';
            return op == 0 ? equal ? 1 : 0 : op == 5 ? equal ? 0 : 1 : -1;
        }
        int c;
        if (is(l, 'i') && is(r, 'i')) c = op < 10 ? Long.compare(l.n, r.n) : Long.compareUnsigned(l.n, r.n);
        else if (is(l, 'd') && is(r, 'd')) c = Double.compare(l.d, r.d);
        else return -1;
        boolean v;
        switch (op % 10) {
            case 0: v = c == 0; break;
            case 1: v = c >= 0; break;
            case 2: v = c > 0; break;
            case 3: v = c <= 0; break;
            case 4: v = c < 0; break;
            default: v = c != 0; break;
        }
        return v ? 1 : 0;
    }

    private boolean jump(State s, Frame f, int known, int to, int next, List<State> todo, Map<Long, int[]> forks) {
        boolean top = s.frames.size() == 1;
        if (to < 0 || to >= f.c.length) return false;
        if (known >= 0) {
            f.pc = known == 1 ? to : next;
        } else {
            long key = (long) f.token << 32 | f.pc;
            int[] n = forks.get(key);
            if (n == null) forks.put(key, n = new int[1]);
            if (n[0]++ < FORKS && todo.size() < 500) {
                State o = s.copy();
                o.frames.get(o.frames.size() - 1).pc = next;
                if (top) o.group = ++groups;
                todo.add(o);
                f.pc = to;
            } else {
                f.pc = Math.max(to, next);
            }
        }
        if (top) s.group = ++groups;
        return true;
    }

    /** One instruction. False when this way ends. */
    private boolean step(State s, List<State> todo, Map<Long, int[]> forks) throws IOException {
        Frame f = s.frames.get(s.frames.size() - 1);
        byte[] c = f.c;
        int p = f.pc;
        if (p < 0 || p >= c.length) return false;
        boolean two = (c[p] & 255) == 0xFE && p + 1 < c.length;
        int o = two ? p + 1 : p;
        int n = operand(c, o, two);
        if (n < 0 || o + 1 + n > c.length) return false;
        int op = (two ? 0x100 : 0) | c[o] & 255;
        int a = o + 1;
        int v = n == 1 ? c[a] : n == 2 ? TrainerPe.u16(c, a) : n >= 4 ? TrainerPe.i32(c, a) : 0;
        int next = a + n;
        List<V> st = f.stack;
        if (st.size() > 500) return false;
        if (op >= 0x2B && op <= 0x44 || op == 0xDD || op == 0xDE) {
            int to = next + v;
            int k = op >= 0xDD ? 0 : op < 0x38 ? op - 0x2B : op - 0x38;
            if (op >= 0xDD) st.clear();
            if (k == 0) {
                f.pc = to;
                return to >= 0 && to < c.length;
            }
            int known;
            if (k < 3) {
                known = truth(pop(st));
                if (known >= 0 && k == 1) known = 1 - known;
            } else {
                V r = pop(st);
                V l = pop(st);
                int[] map = {0, 1, 2, 3, 4, 5, 11, 12, 13, 14};
                known = compare(map[k - 3], l, r);
            }
            return jump(s, f, known, to, next, todo, forks);
        }
        f.pc = next;
        switch (op) {
            case 0x02: case 0x03: case 0x04: case 0x05: st.add(op - 2 < f.args.length ? f.args[op - 2] : null); break;
            case 0x0E: case 0x109: st.add((v & 255) < f.args.length ? f.args[v & 255] : null); break;
            case 0x0F: case 0x10A: st.add(ref(s, 'A', v & 255)); break;
            case 0x10: case 0x10B: {
                V x = pop(st);
                if ((v & 255) < f.args.length) f.args[v & 255] = x;
                break;
            }
            case 0x06: case 0x07: case 0x08: case 0x09: st.add(f.locals[op - 6]); break;
            case 0x11: case 0x10C: st.add((v & 255) < 64 ? f.locals[v & 255] : null); break;
            case 0x12: case 0x10D: st.add((v & 255) < 64 ? ref(s, 'L', v & 255) : null); break;
            case 0x0A: case 0x0B: case 0x0C: case 0x0D: f.locals[op - 0x0A] = pop(st); break;
            case 0x13: case 0x10E: {
                V x = pop(st);
                if ((v & 255) < 64) f.locals[v & 255] = x;
                break;
            }
            case 0x14: st.add(new V('0', 0)); break;
            case 0x15: case 0x16: case 0x17: case 0x18: case 0x19: case 0x1A: case 0x1B: case 0x1C: case 0x1D: case 0x1E:
                st.add(V.num(op - 0x16, 4));
                break;
            case 0x1F: case 0x20: st.add(V.num(v, 4)); break;
            case 0x21: st.add(V.num(TrainerPe.i64(c, a), 8)); break;
            case 0x22: st.add(V.real(Float.intBitsToFloat(v), true)); break;
            case 0x23: st.add(V.real(Double.longBitsToDouble(TrainerPe.i64(c, a)), false)); break;
            case 0x25: {
                V x = pop(st);
                st.add(x);
                st.add(x);
                break;
            }
            case 0x26: pop(st); break;
            case 0x28: case 0x6F: case 0x73: call(s, f, v, op == 0x73); break;
            case 0x2A: {
                V r = f.method.returns ? pop(st) : null;
                s.frames.remove(s.frames.size() - 1);
                if (s.frames.isEmpty()) return false;
                if (f.method.returns) s.frames.get(s.frames.size() - 1).stack.add(r);
                break;
            }
            case 0x7A: case 0x11A: return false;
            case 0x45: {
                V x = pop(st);
                int k = n / 4 - 1;
                if (is(x, 'i')) {
                    if (x.n >= 0 && x.n < k) f.pc = next + TrainerPe.i32(c, a + 4 + 4 * (int) x.n);
                    return true;
                }
                for (int i = 0; i < k && i < 64 && todo.size() < 500; i++) {
                    State b = s.copy();
                    b.frames.get(b.frames.size() - 1).pc = next + TrainerPe.i32(c, a + 4 + 4 * i);
                    if (b.frames.size() == 1) b.group = ++groups;
                    todo.add(b);
                }
                break;
            }
            case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F: case 0x60: case 0x61: case 0x62:
            case 0x63: case 0x64: case 0xD6: case 0xD7: case 0xD8: case 0xD9: case 0xDA: case 0xDB: {
                V r = pop(st);
                V l = pop(st);
                st.add(sum(op, l, r));
                break;
            }
            case 0x65: case 0x66: {
                V x = pop(st);
                st.add(is(x, 'i') ? V.num(op == 0x65 ? -x.n : ~x.n, x.size) : is(x, 'd') && op == 0x65 ? V.real(-x.d, x.single) : null);
                break;
            }
            case 0x67: case 0x68: case 0x69: case 0x6A: case 0x6B: case 0x6C: case 0x6D: case 0x6E: case 0x76: case 0x82: case 0x83:
            case 0x84: case 0x85: case 0x86: case 0x87: case 0x88: case 0x89: case 0x8A: case 0x8B: case 0xB3: case 0xB4: case 0xB5:
            case 0xB6: case 0xB7: case 0xB8: case 0xB9: case 0xBA: case 0xD1: case 0xD2: case 0xD3: case 0xD4: case 0xD5: case 0xE0:
                st.add(convert(op, pop(st)));
                break;
            case 0x71: case 0x46: case 0x47: case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
            case 0x50: st.add(get(s, pop(st))); break;
            case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57: case 0xDF: case 0x81: {
                V x = pop(st);
                set(s, pop(st), x);
                break;
            }
            case 0x72: st.add(V.text(userString(v))); break;
            case 0x75: case 0x74: case 0x79: case 0x8C: case 0xA5: break;
            case 0x7B: case 0x7E:
                if (op == 0x7B) pop(st);
                st.add(field(s, v));
                break;
            case 0x7C: case 0x7F: {
                if (op == 0x7C) pop(st);
                V r = new V('r', v & 0xFFFFFFFFL);
                r.frame = -1;
                st.add(r);
                break;
            }
            case 0x7D: case 0x80: {
                V x = pop(st);
                if (op == 0x7D) pop(st);
                field(s, v, x);
                break;
            }
            case 0x8D: st.add(array(v, pop(st))); break;
            case 0x8E: {
                V x = pop(st);
                st.add(is(x, 'a') ? V.num(x.b.length / x.size, 4) : is(x, 'o') ? V.num(x.items.length, 4) : null);
                break;
            }
            case 0x8F: pop(st);
                pop(st);
                st.add(null);
                break;
            case 0x90: case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: case 0x98: case 0x99: case 0x9A:
            case 0xA3: {
                V i = pop(st);
                st.add(element(pop(st), i));
                break;
            }
            case 0x9B: case 0x9C: case 0x9D: case 0x9E: case 0x9F: case 0xA0: case 0xA1: case 0xA2: case 0xA4: {
                V x = pop(st);
                V i = pop(st);
                element(pop(st), i, x);
                break;
            }
            case 0xD0: st.add(new V('t', v & 0xFFFFFFFFL)); break;
            case 0x101: case 0x102: case 0x103: case 0x104: case 0x105: {
                V r = pop(st);
                V l = pop(st);
                int[] map = {0, 2, 12, 4, 14};
                int k = op == 0x103 && is(r, '0') && l != null && l.kind != 'c' && l.kind != 'i' ? l.kind == '0' ? 0 : 1 : compare(map[op - 0x101], l, r);
                st.add(k < 0 ? null : V.num(k, 4));
                break;
            }
            case 0x106: st.add(new V('m', v)); break;
            case 0x107: pop(st);
                st.add(new V('m', v));
                break;
            case 0x115: set(s, pop(st), null); break;
            case 0x11C: st.add(null); break;
            case 0x10F: case 0x117: case 0x118: case 0x111: return false;
            default: break;
        }
        return true;
    }

    /* ---- Values ---- */

    /** 'L' for a local variable, 'A' for an argument of the current method. */
    private static V ref(State s, char what, int i) {
        V v = new V('r', what == 'A' ? 1000 + i : i);
        v.frame = s.frames.size() - 1;
        return v;
    }

    private V get(State s, V r) {
        if (!is(r, 'r')) return null;
        if (r.frame < 0) return field(s, (int) r.n);
        if (r.frame >= s.frames.size()) return null;
        Frame f = s.frames.get(r.frame);
        int i = (int) r.n;
        return i >= 1000 ? i - 1000 < f.args.length ? f.args[i - 1000] : null : f.locals[i];
    }

    private void set(State s, V r, V x) {
        if (!is(r, 'r')) return;
        if (r.frame < 0) {
            field(s, (int) r.n, x);
        } else if (r.frame < s.frames.size()) {
            Frame f = s.frames.get(r.frame);
            int i = (int) r.n;
            if (i < 1000) f.locals[i] = x;
            else if (i - 1000 < f.args.length) f.args[i - 1000] = x;
        }
    }

    /** The value itself where a method was given a reference to it. */
    private V plain(State s, V v) {
        return is(v, 'r') ? get(s, v) : v;
    }

    private static V sum(int op, V l, V r) {
        if (is(l, 'd') && is(r, 'd')) {
            double d = op == 0x58 ? l.d + r.d : op == 0x59 ? l.d - r.d : op == 0x5A ? l.d * r.d : op == 0x5B ? l.d / r.d : Double.NaN;
            return Double.isNaN(d) ? null : V.real(d, l.single && r.single);
        }
        if (!is(l, 'i') || !is(r, 'i')) return null;
        long n;
        switch (op) {
            case 0x58: case 0xD6: case 0xD7: n = l.n + r.n; break;
            case 0x59: case 0xDA: case 0xDB: n = l.n - r.n; break;
            case 0x5A: case 0xD8: case 0xD9: n = l.n * r.n; break;
            case 0x5B: case 0x5C:
                if (r.n == 0) return null;
                n = l.n / r.n;
                break;
            case 0x5D: case 0x5E:
                if (r.n == 0) return null;
                n = l.n % r.n;
                break;
            case 0x5F: n = l.n & r.n; break;
            case 0x60: n = l.n | r.n; break;
            case 0x61: n = l.n ^ r.n; break;
            case 0x62: n = l.n << (r.n & 63); break;
            case 0x64: n = (l.size == 8 ? l.n : l.n & 0xFFFFFFFFL) >>> (r.n & 63); break;
            default: n = l.n >> (r.n & 63); break;
        }
        boolean wide = l.size == 8 || r.size == 8;
        V v = V.num(wide ? n : (int) n, wide ? 8 : 4);
        v.found = l.found || r.found;
        return v;
    }

    private static V convert(int op, V x) {
        if (x == null) return null;
        boolean real = op == 0x6B || op == 0x6C || op == 0x76;
        if (x.kind == 'd') {
            if (real) return V.real(op == 0x6B ? (float) x.d : x.d, op == 0x6B);
            return Math.abs(x.d) < 1e18 ? convert(op, V.num((long) x.d, 8)) : null;
        }
        if (x.kind != 'i') return x;
        if (real) return V.real(x.n, op == 0x6B);
        long n = x.n;
        int size = 4;
        switch (op) {
            case 0x67: case 0x82: case 0xB3: n = (byte) n; break;
            case 0xD2: case 0x86: case 0xB4: n &= 0xFF; break;
            case 0x68: case 0x83: case 0xB5: n = (short) n; break;
            case 0xD1: case 0x87: case 0xB6: n &= 0xFFFF; break;
            case 0x69: case 0x84: case 0xB7: case 0x6D: case 0x88: case 0xB8: n = (int) n; break;
            case 0x6E: case 0x89: case 0xBA:
                if (x.size < 8) n &= 0xFFFFFFFFL;
                size = 8;
                break;
            /* Trainers are 32-bit or handle 32-bit addresses, so native numbers may stay as they are. */
            default: size = op == 0x6A || op == 0x85 || op == 0xB9 ? 8 : x.size; break;
        }
        V v = V.num(n, size);
        v.found = x.found;
        return v;
    }

    private V array(int type, V count) {
        if (!is(count, 'i') || count.n < 0) return null;
        String n = type >>> 24 == 1 ? string(cell(1, type & 0xFFFFFF, 1)) : "";
        int size;
        switch (n) {
            case "Byte": case "SByte": case "Boolean": size = 1; break;
            case "Int16": case "UInt16": case "Char": size = 2; break;
            case "Int32": case "UInt32": case "Single": size = 4; break;
            case "Int64": case "UInt64": case "Double": size = 8; break;
            default: size = 0; break;
        }
        if (count.n * Math.max(size, 8) > MAX_ARRAY) return null;
        V v = new V(size == 0 ? 'o' : 'a', 0);
        v.size = size;
        if (size == 0) v.items = new V[(int) count.n];
        else v.b = new byte[(int) count.n * size];
        return v;
    }

    private static V element(V x, V i) {
        if (!is(i, 'i') || i.n < 0) return null;
        if (is(x, 'o')) return i.n < x.items.length ? x.items[(int) i.n] : null;
        if (!is(x, 'a') || x.vague || (i.n + 1) * x.size > x.b.length) return null;
        long w = 0;
        for (int k = 0; k < x.size; k++) w |= (x.b[(int) i.n * x.size + k] & 255L) << (8 * k);
        return V.num(x.size == 4 ? (int) w : w, x.size == 8 ? 8 : 4);
    }

    private static void element(V x, V i, V v) {
        if (is(x, 'o')) {
            if (is(i, 'i') && i.n >= 0 && i.n < x.items.length) x.items[(int) i.n] = v;
            else Arrays.fill(x.items, null);
            return;
        }
        if (!is(x, 'a')) return;
        if (!is(i, 'i') || i.n < 0 || (i.n + 1) * x.size > x.b.length || !is(v, 'i') && !is(v, 'd')) {
            x.vague = true;
            return;
        }
        long w = v.kind == 'i' ? v.n : x.size == 4 ? Float.floatToRawIntBits((float) v.d) : Double.doubleToRawLongBits(v.d);
        for (int k = 0; k < x.size; k++) x.b[(int) i.n * x.size + k] = (byte) (w >> (8 * k));
    }

    /** A variable of a class: set on this way, else always the same in the whole program, else unknown. */
    private V field(State s, int token) {
        if (s.fields.containsKey(token)) return s.fields.get(token);
        if (token >>> 24 != 4) {
            String n = token >>> 24 == 0x0A ? string(cell(0x0A, token & 0xFFFFFF, 1)) : "";
            return n.equals("Zero") ? V.num(0, 4) : n.equals("Empty") ? V.text("") : null;
        }
        Field f = lastFields.get(token);
        if (f != null && !f.open && f.value != null) {
            V v = f.value.copy(new IdentityHashMap<V, V>());
            s.fields.put(token, v);
            return v;
        }
        /* Buttons and check boxes are recognized by the variable they are kept in. */
        return new V('c', token);
    }

    private void field(State s, int token, V v) {
        s.fields.put(token, is(v, 'n') ? new V('c', token) : v);
        if (is(v, 'r') || is(v, 'c') || is(v, 'n')) v = null;
        Field f = fields.get(token);
        if (f == null) {
            f = new Field();
            f.value = v == null ? null : v.copy(new IdentityHashMap<V, V>());
            f.open = v == null;
            if (fields.size() < 100000) fields.put(token, f);
            return;
        }
        if (f.value != null && f.value.same(v)) return;
        /* Programs set their variables to 0 first. */
        boolean zero = is(v, 'i') && v.n == 0 || is(v, '0');
        boolean was = is(f.value, 'i') && f.value.n == 0 || is(f.value, '0');
        if (zero && is(f.value, 'i') && address(f.value.n)) return;
        if (was && is(v, 'i') && address(v.n)) {
            f.value = v;
            return;
        }
        f.open = true;
    }

    /** A number that is an address in the game or in memory the trainer asked for. */
    private boolean address(long n) {
        return n >= GAME && n < job.game.end || job.caves.contains(n) || pointer(n);
    }

    private boolean pointer(long n) {
        return n >= GAME_PTR && n < GAME_PTR + ((long) pointers.size() << 20);
    }

    /* ---- Calls ---- */

    private static final V NOTHING = new V('?', 0);

    private void call(State s, Frame f, int token, boolean create) throws IOException {
        Method x = method(token);
        if (x == null) {
            f.stack.clear();
            return;
        }
        int n = x.params + (x.self && !create ? 1 : 0);
        V[] raw = new V[n];
        for (int i = n - 1; i >= 0; i--) raw[i] = pop(f.stack);
        V[] a = new V[n];
        for (int i = 0; i < n; i++) a[i] = plain(s, raw[i]);
        int own = token >>> 24 == 0x2B ? 0 : token;
        if (create && own >>> 24 == 6 && x.rva != 0) {
            V me = new V('n', 0);
            f.stack.add(me);
            V[] args = new V[n + 1];
            args[0] = me;
            System.arraycopy(raw, 0, args, 1, n);
            enter(s, own, x, args);
            return;
        }
        V r = x.windows != null ? windows(s, x.windows, a, raw) : answer(s, own, x, create, a, raw);
        if (r == ENTERED) return;
        if (x.returns || create) f.stack.add(r == NOTHING ? null : r == null && create ? new V('n', 0) : r);
    }

    private static final V ENTERED = new V('?', 1);

    private V answer(State s, int token, Method x, boolean create, V[] a, V[] raw) throws IOException {
        String name = x.name;
        int first = x.self && !create ? 1 : 0;
        V p0 = a.length > first ? a[first] : null;
        if (create) {
            if (x.type.endsWith("Ptr") && a.length == 1) return p0;
            if (a.length == 2 && is(a[1], 'm')) return a[1];
            if (a.length == 0 && x.type.isEmpty()) return V.bytes(new byte[0]);
            return is(p0, 'i') && p0.found ? p0 : null;
        }
        if (name.equals("set_Text") && a.length == 2) {
            if (is(a[0], 'c') && is(a[1], 's') && !controlText.containsKey((int) a[0].n)) {
                String t = TrainerFinds.label(a[1].s);
                if (t != null) controlText.put((int) a[0].n, t);
            }
            words(s, a);
            return NOTHING;
        }
        if (name.startsWith("add_") && a.length == 2) {
            if (is(a[0], 'c') && is(a[1], 'm') && !handlerOf.containsKey((int) a[1].n)) handlerOf.put((int) a[1].n, (int) a[0].n);
            return NOTHING;
        }
        boolean body = token >>> 24 == 6 && x.rva != 0;
        if (!body) {
            V r = known(x, name, a, first);
            if (r != null) return r;
        }
        /* Libraries take the address as a text. Their own code only takes it apart again. */
        if ((!body || is(p0, 's')) && write(s, x, name, a, first)) return NOTHING;
        if (body && writers.contains(token) && enter(s, token, x, raw)) return ENTERED;
        V found = search(s, x, a, raw, first);
        if (found != null) return found;
        if (body && enter(s, token, x, raw)) return ENTERED;
        for (int i = first; i < a.length; i++) {
            if (is(a[i], 's') && a[i].s.toLowerCase(Locale.ROOT).startsWith("ffxiiiimg") && a[i].s.indexOf('+') < 0) {
                /* The start of the program, or an object for the running game. */
                return name.startsWith("GetProcess") ? NOTHING : V.num(GAME, 8);
            }
        }
        words(s, a);
        /* An address that a byte pattern led to goes through lists, tasks and texts without losing its meaning. */
        for (V v : a) {
            if (!is(v, 'i') || !v.found) continue;
            return name.equals("ToString") ? V.text(Long.toHexString(v.n)) : v;
        }
        return null;
    }

    private static long parse(String s, boolean hex) {
        String t = s.trim();
        if (hex && (t.startsWith("0x") || t.startsWith("0X"))) t = t.substring(2);
        return hex ? Long.parseUnsignedLong(t, 16) : Long.parseLong(t);
    }

    /** The functions of .NET that trainers prepare their bytes with. NOTHING: understood, but the result is unknown. */
    private V known(Method x, String name, V[] a, int first) {
        V p0 = a.length > 0 ? a[0] : null;
        V p1 = a.length > 1 ? a[1] : null;
        try {
            switch (name) {
                case "InitializeArray":
                    if (is(p0, 'a') && is(p1, 't')) fill(p0, (int) p1.n);
                    return NOTHING;
                case "GetBytes": {
                    if (is(a[a.length - 1], 's')) return V.bytes(a[a.length - 1].s.getBytes(UTF8));
                    byte[] b = x.kinds.length == 1 ? value(a[first], x.kinds[0]) : null;
                    return b == null ? NOTHING : V.bytes(b);
                }
                case "ToByte": case "ToSByte": case "ToInt16": case "ToUInt16": case "ToInt32": case "ToUInt32": case "ToInt64": case "ToUInt64":
                case "Parse": case "ToPointer": {
                    V v = null;
                    if (is(p0, 's')) v = V.num(parse(p0.s, is(p1, 'i') && (p1.n == 16 || (p1.n & 0x200) != 0)), 8);
                    if (is(p0, 'i')) v = p0;
                    if (is(p0, 'a') && !p0.vague && p0.size == 1 && is(p1, 'i') && p1.n >= 0) {
                        int n = name.endsWith("16") ? 2 : name.endsWith("64") ? 8 : 4;
                        if (p1.n + n > p0.b.length) return NOTHING;
                        long w = 0;
                        for (int i = 0; i < n; i++) w |= (p0.b[(int) p1.n + i] & 255L) << (8 * i);
                        v = V.num(w, 8);
                    }
                    if (v == null) return NOTHING;
                    boolean wide = name.endsWith("64") || name.equals("Parse") && v.size == 8;
                    V r = V.num(name.equals("ToInt32") ? (int) v.n : v.n, wide ? 8 : 4);
                    r.found = v.found;
                    return r;
                }
                case "op_Explicit": case "op_Implicit": return p0 == null ? NOTHING : p0;
                case "op_Addition": case "Add": case "op_Subtraction": case "Subtract":
                    if (a.length == 2 && is(p0, 'i') && is(p1, 'i')) return sum(name.contains("Sub") ? 0x59 : 0x58, V.num(p0.n, 8), p1);
                    if (a.length == 2 && is(p0, 'a') && name.equals("Add")) {
                        if (p0.size == 1 && is(p1, 'i') && p0.b.length < MAX_ARRAY) append(p0, new byte[] {(byte) p1.n});
                        else p0.vague = true;
                        return NOTHING;
                    }
                    return null;
                case "AddRange":
                    if (is(p0, 'a')) {
                        if (p0.size == 1 && is(p1, 'a') && p1.size == 1 && !p1.vague && p0.b.length + p1.b.length < MAX_ARRAY) append(p0, p1.b);
                        else p0.vague = true;
                    }
                    return NOTHING;
                case "get_BaseAddress": return V.num(GAME, 8);
                case "Concat": {
                    StringBuilder sb = new StringBuilder();
                    V[] parts = a.length == 1 && is(p0, 'o') ? p0.items : a;
                    for (V v : parts) {
                        if (is(v, 's')) sb.append(v.s);
                        else if (is(v, 'i') && !v.found) sb.append(v.n);
                        else return NOTHING;
                    }
                    return sb.length() > MAX_ARRAY ? NOTHING : V.text(sb.toString());
                }
                case "ToString":
                    if (is(p0, 's')) return p0;
                    if (!is(p0, 'i')) return NOTHING;
                    if (!is(p1, 's')) return V.text(p0.found ? Long.toHexString(p0.n) : String.valueOf(p0.n));
                    if (p1.s.matches("[xX]\\d*")) {
                        String h = Long.toHexString(p0.size == 8 ? p0.n : p0.n & 0xFFFFFFFFL);
                        if (p1.s.charAt(0) == 'X') h = h.toUpperCase(Locale.ROOT);
                        int w = p1.s.length() > 1 ? Math.min(64, Integer.parseInt(p1.s.substring(1))) : 0;
                        StringBuilder sb = new StringBuilder();
                        while (sb.length() + h.length() < w) sb.append('0');
                        return V.text(sb + h);
                    }
                    return NOTHING;
                case "get_Length": case "get_Count":
                    if (is(p0, 's')) return V.num(p0.s.length(), 4);
                    return is(p0, 'a') ? V.num(p0.b.length / p0.size, 4) : is(p0, 'o') ? V.num(p0.items.length, 4) : NOTHING;
                case "Substring":
                    if (!is(p0, 's') || !is(p1, 'i') || a.length > 2 && !is(a[2], 'i')) return NOTHING;
                    return V.text(a.length > 2 ? p0.s.substring((int) p1.n, (int) (p1.n + a[2].n)) : p0.s.substring((int) p1.n));
                case "PadLeft": {
                    if (!is(p0, 's') || !is(p1, 'i') || p1.n > 64) return NOTHING;
                    char fill = a.length > 2 && is(a[2], 'i') ? (char) a[2].n : ' ';
                    StringBuilder sb = new StringBuilder();
                    while (sb.length() + p0.s.length() < p1.n) sb.append(fill);
                    return V.text(sb + p0.s);
                }
                case "Replace":
                    return is(p0, 's') && is(p1, 's') && !p1.s.isEmpty() && a.length > 2 && is(a[2], 's') && a[2].s.length() < 16
                            ? V.text(p0.s.replace(p1.s, a[2].s)) : NOTHING;
                case "ToUpper": return is(p0, 's') ? V.text(p0.s.toUpperCase(Locale.ROOT)) : NOTHING;
                case "ToLower": return is(p0, 's') ? V.text(p0.s.toLowerCase(Locale.ROOT)) : NOTHING;
                case "Trim": return is(p0, 's') ? V.text(p0.s.trim()) : NOTHING;
                case "Split": {
                    if (!is(p0, 's') || p0.s.length() > 4000) return NOTHING;
                    char by = is(p1, 'i') ? (char) p1.n : is(p1, 'a') && p1.b.length == 2 ? (char) TrainerPe.u16(p1.b, 0) : 0;
                    if (by == 0) return NOTHING;
                    List<V> out = new ArrayList<>();
                    int from = 0;
                    for (int i = 0; i <= p0.s.length(); i++) {
                        if (i < p0.s.length() && p0.s.charAt(i) != by) continue;
                        out.add(V.text(p0.s.substring(from, i)));
                        from = i + 1;
                    }
                    V v = new V('o', 0);
                    v.items = out.toArray(new V[0]);
                    return v;
                }
                case "op_Equality": case "op_Inequality": case "Equals": {
                    if (p0 == null || p1 == null || p0.kind != p1.kind || p0.kind != 's' && p0.kind != 'i') return NOTHING;
                    return V.num(p0.same(p1) == name.equals("op_Inequality") ? 0 : 1, 4);
                }
                case "ToArray": case "ToList": case "Clone":
                    return is(p0, 'a') || is(p0, 'o') ? p0.copy(new IdentityHashMap<V, V>()) : null;
                case "Reverse":
                    if (!is(p0, 'a') || a.length != 1) {
                        for (V v : a) if (is(v, 'a')) v.vague = true;
                        return NOTHING;
                    }
                    for (int i = 0, k = p0.b.length / p0.size - 1; i < k; i++, k--) {
                        for (int j = 0; j < p0.size; j++) {
                            byte t = p0.b[i * p0.size + j];
                            p0.b[i * p0.size + j] = p0.b[k * p0.size + j];
                            p0.b[k * p0.size + j] = t;
                        }
                    }
                    return NOTHING;
                case "Copy": case "BlockCopy": case "ConstrainedCopy": case "CopyTo": move(name, a); return NOTHING;
                default: return null;
            }
        } catch (NumberFormatException e) {
            return NOTHING;
        } catch (IndexOutOfBoundsException e) {
            return NOTHING;
        }
    }

    private static void append(V list, byte[] b) {
        int n = list.b.length;
        list.b = Arrays.copyOf(list.b, n + b.length);
        System.arraycopy(b, 0, list.b, n, b.length);
    }

    private static void move(String name, V[] a) {
        V from = a[0];
        V to = null;
        long f = 0;
        long t = 0;
        V n = null;
        if (name.equals("CopyTo") && a.length == 3 && is(a[2], 'i')) {
            to = a[1];
            t = a[2].n;
            n = is(from, 'a') ? V.num(from.b.length / from.size, 4) : null;
        } else if (a.length == 3) {
            to = a[1];
            n = a[2];
        } else if (a.length == 5) {
            to = a[2];
            n = is(a[1], 'i') && is(a[3], 'i') ? a[4] : null;
            f = n == null ? 0 : a[1].n;
            t = n == null ? 0 : a[3].n;
        }
        if (!is(to, 'a')) return;
        if (!is(from, 'a') || from.vague || !is(n, 'i') || from.size != to.size || n.n < 0 || f < 0 || t < 0) {
            to.vague = true;
            return;
        }
        int k = name.equals("BlockCopy") ? 1 : to.size;
        if ((f + n.n) * k > from.b.length || (t + n.n) * k > to.b.length) to.vague = true;
        else System.arraycopy(from.b, (int) f * k, to.b, (int) t * k, (int) n.n * k);
    }

    private void fill(V array, int token) {
        for (int i = 1; i <= rows[0x1D]; i++) {
            if (cell(0x1D, i, 1) != (token & 0xFFFFFF)) continue;
            try {
                byte[] b = pe.atVa(pe.base + (cell(0x1D, i, 0) & 0xFFFFFFFFL), array.b.length);
                if (b != null) {
                    System.arraycopy(b, 0, array.b, 0, b.length);
                    return;
                }
            } catch (IOException e) {
                break;
            }
        }
        array.vague = true;
    }

    /** Bytes of a value as the parameter type wants them, null when it is unknown. */
    private byte[] value(V v, int kind) {
        if (v == null) return null;
        if (v.kind == 'a') return v.vague || v.size != 1 ? null : v.b.clone();
        if (v.kind == 'd') {
            if (kind == 0x0D || v.single && kind != 0x0C) return TrainerPlan.le(Float.floatToRawIntBits((float) v.d), 4);
            return TrainerPlan.le(Double.doubleToRawLongBits(v.d), 8);
        }
        /* A number read from the game: the trainer adds to what is there. */
        if (v.kind != 'i' || pointer(v.n & 0xFFFFFFFFL)) return null;
        switch (kind) {
            case 0x02: case 0x04: case 0x05: return TrainerPlan.le(v.n, 1);
            case 0x03: case 0x06: case 0x07: return TrainerPlan.le(v.n, 2);
            case 0x0A: case 0x0B: return TrainerPlan.le(v.n, 8);
            case 0x0D: return TrainerPlan.le(Float.floatToRawIntBits(v.n), 4);
            default: return TrainerPlan.le(v.n, v.size == 8 && kind != 0x08 && kind != 0x09 ? 8 : 4);
        }
    }

    private void words(State s, V[] a) {
        if (titled) return;
        for (V v : a) if (is(v, 's')) finds.text(s.group, v.s);
    }

    /** A call that is given a byte pattern is a search in the game. Its answer comes from the game program. */
    private V search(State s, Method x, V[] a, V[] raw, int first) throws IOException {
        Sig sig = null;
        boolean sure = true;
        for (V v : a) {
            Sig t = null;
            if (is(v, 's')) t = TrainerFinds.textPattern(v.s);
            if (is(v, 'o')) {
                StringBuilder sb = new StringBuilder();
                for (V i : v.items) sb.append(is(i, 's') ? i.s : "-").append(' ');
                t = v.items.length > 256 ? null : TrainerFinds.textPattern(sb.toString());
            }
            if (t != null) sig = finds.sig(t.value, t.mask);
            if (sig != null) break;
            if (!is(v, 's') || !TrainerFinds.isMask(v.s)) continue;
            for (V b : a) {
                if (!is(b, 'a') || b.vague || b.size != 1 || b.b.length < v.s.length()) continue;
                byte[] mask = new byte[v.s.length()];
                for (int i = 0; i < mask.length; i++) if (Character.toLowerCase(v.s.charAt(i)) == 'x') mask[i] = -1;
                sig = finds.sig(Arrays.copyOf(b.b, mask.length), mask);
            }
        }
        for (V b : a) {
            /* Plain bytes without wildcards, as long as nothing else tells what the method does. */
            if (sig != null || !is(b, 'a') || b.vague || b.size != 1 || b.b.length < 6 || !x.returns) continue;
            byte[] mask = new byte[b.b.length];
            Arrays.fill(mask, (byte) -1);
            sig = finds.sig(b.b, mask);
            sure = x.name.toLowerCase(Locale.ROOT).matches(".*(scan|find|search|pattern|aob|sig).*");
            if (sig != null && !sure && sig.count >= 0 && !sig.unique()) sig = null;
        }
        if (sig == null) return null;
        long at = finds.place(sig, sure);
        if (at == 0) return NOTHING;
        /* Some searches also hand back the bytes they found, to restore them later. */
        for (int i = first; i < raw.length; i++) {
            if (is(raw[i], 'r') && i - first < x.kinds.length && (x.kinds[i - first] & 0x7FF) == 0x505) {
                byte[] b = job.game.read(at, sig.value.length);
                set(s, raw[i], b == null ? null : V.bytes(b));
            }
        }
        V v = V.num(at, 8);
        v.found = true;
        return v;
    }

    private Path place(V v) {
        if (v == null) return null;
        if (v.kind == 's') return address(v.s);
        if (v.kind != 'i') return null;
        long n = v.n & 0xFFFFFFFFL;
        if (pointer(n)) return pointers.get((int) ((n - GAME_PTR) >> 20)).plus((n - GAME_PTR & 0xFFFFF) - 0x80000);
        return address(n) ? new Path(n) : null;
    }

    /** "ffxiiiimg.exe+0x242B230,0x2578" and its short forms, as the library Memory.dll takes them. */
    private Path address(String s) {
        String[] w = s.split(",");
        Path p = null;
        for (int i = 0; i < w.length; i++) {
            long sum = 0;
            for (String t : w[i].trim().split("\\+")) {
                String u = t.trim().toLowerCase(Locale.ROOT).replace("\"", "");
                if (i == 0 && (u.equals("base") || u.equals("main") || u.equals("ffxiiiimg.exe") || u.equals("ffxiiiimg"))) {
                    sum += GAME;
                    continue;
                }
                long n = TrainerAsm.hexNumber(u);
                if (n < 0 || n > 0xFFFFFFFFL) return null;
                sum += n;
            }
            try {
                p = i == 0 ? new Path(sum) : p.follow().plus((int) sum);
            } catch (Unsupported e) {
                return null;
            }
        }
        return p != null && job.game.contains(p.base, 1) ? p : null;
    }

    /** Functions of memory libraries: WriteInt32(address, value), WriteMemory("module+offset", "int", "99") and the like. */
    private boolean write(State s, Method x, String name, V[] a, int first) throws IOException {
        String low = name.toLowerCase(Locale.ROOT);
        boolean freeze = low.startsWith("freeze");
        boolean make = low.equals("createcodecave");
        if (!low.startsWith("write") && !low.startsWith("patch") && !low.startsWith("nop") && !freeze && !make) return false;
        if (a.length < first + 2) return false;
        Path p = place(a[first]);
        int i = first + 1;
        if (p == null && a.length > i + 1 && !is(a[first], 's')) p = place(a[i++]);
        if (p == null) {
            if (is(a[first], 's') || is(a[first], 'i') || is(a[first], '0')) return false;
            finds.lost();
            return true;
        }
        V v = a[i];
        int kind = i - first < x.kinds.length ? x.kinds[i - first] : 0;
        if (make) {
            cave(s, p, v, a.length > i + 1 ? a[i + 1] : null);
        } else if (low.startsWith("nop")) {
            byte[] b = is(v, 'i') && v.n > 0 && v.n <= 256 ? new byte[(int) v.n] : null;
            if (b != null) Arrays.fill(b, (byte) 0x90);
            finds.write(s.group, p, b);
        } else if (is(v, 's') && a.length > i + 1 && (low.equals("writememory") || freeze)) {
            finds.write(s.group, p, typed(v.s, a[i + 1]));
        } else if (is(v, 's')) {
            Sig b = TrainerScript.pattern(v.s);
            finds.write(s.group, p, b == null || b.fixedBytes() < b.value.length ? null : b.value);
        } else {
            if (is(v, 'i') && (kind & 0xFF) == 0x1E) kind = v.size == 8 ? 0x0A : 0x08;
            finds.write(s.group, p, value(v, low.endsWith("int16") || low.endsWith("short") ? 6 : low.endsWith("byte") && is(v, 'i') ? 5
                    : low.endsWith("float") || low.endsWith("single") ? 0x0D : low.endsWith("double") ? 0x0C : kind));
        }
        return true;
    }

    /** Type and value as texts. The numbers are read exactly as Memory.dll does it. */
    private static byte[] typed(String type, V v) {
        if (!is(v, 's')) return null;
        String s = v.s.trim();
        try {
            switch (type.toLowerCase(Locale.ROOT)) {
                case "int": return TrainerPlan.le(Integer.parseInt(s), 4);
                case "byte": return TrainerPlan.le(Integer.parseInt(s.replace("0x", ""), 16), 1);
                case "2bytes": return TrainerPlan.le(Integer.parseInt(s), 2);
                case "long": return TrainerPlan.le(Long.parseLong(s), 8);
                case "float": return TrainerPlan.le(Float.floatToRawIntBits(Float.parseFloat(s.replace(',', '.'))), 4);
                case "double": return TrainerPlan.le(Double.doubleToRawLongBits(Double.parseDouble(s.replace(',', '.'))), 8);
                case "bytes": {
                    Sig p = TrainerScript.pattern(s);
                    return p == null || p.fixedBytes() < p.value.length ? null : p.value;
                }
                default: return null;
            }
        } catch (NumberFormatException e) {
            return null;
        }
    }

    /** CreateCodeCave(address, new code, replaced bytes): the library adds the two jumps itself. */
    private void cave(State s, Path p, V code, V replaced) throws IOException {
        boolean known = p.fixed() && is(code, 'a') && !code.vague && code.size == 1 && is(replaced, 'i') && replaced.n >= 5 && replaced.n <= 64;
        long to = known ? memory(p.base, code.b.length + 5) : 0;
        if (to == 0) {
            finds.write(s.group, p, null);
            return;
        }
        byte[] c = Arrays.copyOf(code.b, code.b.length + 5);
        c[code.b.length] = (byte) 0xE9;
        System.arraycopy(TrainerPlan.le(p.base + replaced.n - (to + c.length), 4), 0, c, code.b.length + 1, 4);
        byte[] h = new byte[(int) replaced.n];
        Arrays.fill(h, (byte) 0x90);
        h[0] = (byte) 0xE9;
        System.arraycopy(TrainerPlan.le(to - (p.base + 5), 4), 0, h, 1, 4);
        finds.write(s.group, new Path(to), c);
        finds.write(s.group, p, h);
    }

    /** The same place in the program always gets the same memory, also in the next round. */
    private long memory(long key, int size) {
        Long a = made.get(key);
        try {
            if (a == null) made.put(key, a = finds.region(size));
            return a;
        } catch (Unsupported e) {
            return 0;
        }
    }

    private V windows(State s, String name, V[] a, V[] raw) throws IOException {
        switch (name) {
            case "writeprocessmemory": case "ntwritevirtualmemory": case "zwwritevirtualmemory": {
                if (a.length < 4) return null;
                Path p = place(a[1]);
                byte[] b = value(a[2], 0x08);
                if (b != null && is(a[3], 'i') && a[3].n > 0 && a[3].n < b.length) b = Arrays.copyOf(b, (int) a[3].n);
                if (p == null) finds.lost();
                else finds.write(s.group, p, b);
                return V.num(1, 4);
            }
            case "readprocessmemory": case "ntreadvirtualmemory": {
                if (a.length < 4) return null;
                Path p = place(a[1]);
                V to = a[2];
                V at = p == null ? null : pointerAt(p);
                if (is(to, 'a')) {
                    byte[] is = p != null && p.fixed() && job.game.isConstant(p.base, to.b.length) ? job.game.read(p.base, to.b.length) : null;
                    to.vague = is == null && (at == null || to.b.length != 4);
                    if (is != null) System.arraycopy(is, 0, to.b, 0, is.length);
                    else if (!to.vague) System.arraycopy(TrainerPlan.le(at.n, 4), 0, to.b, 0, 4);
                } else if (is(raw[2], 'r')) {
                    set(s, raw[2], at);
                }
                return V.num(1, 4);
            }
            case "virtualallocex": {
                V n = a.length > 2 ? a[2] : null;
                long key = 0;
                for (Frame f : s.frames) key = key * 1000003 + f.token * 31L + f.pc;
                long at = memory(key, is(n, 'i') ? (int) Math.max(16, Math.min(n.n, 1 << 16)) : 4096);
                return at == 0 ? null : V.num(at, 8);
            }
            case "createremotethread":
                finds.thread(s.group);
                return null;
            case "openprocess": case "virtualprotectex": return V.num(1, 4);
            default:
                for (V v : a) if (is(v, 's') && v.s.toLowerCase(Locale.ROOT).startsWith("ffxiiiimg")) return V.num(GAME, 8);
                return null;
        }
    }

    private V pointerAt(Path p) {
        String key = p.base + "/" + p.offsets();
        Integer i = pointerOf.get(key);
        if (i == null) {
            try {
                if (pointers.size() >= 1024) return null;
                pointers.add(p.follow());
            } catch (Unsupported e) {
                return null;
            }
            i = pointers.size() - 1;
            pointerOf.put(key, i);
        }
        return V.num(GAME_PTR + ((long) i << 20) + 0x80000, 8);
    }
}
