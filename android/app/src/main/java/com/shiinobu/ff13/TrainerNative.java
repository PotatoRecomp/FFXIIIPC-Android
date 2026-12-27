package com.shiinobu.ff13;

import com.shiinobu.ff13.TrainerImage.Sig;
import com.shiinobu.ff13.TrainerPlan.Path;
import com.shiinobu.ff13.TrainerPlan.Unsupported;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.TreeSet;

/**
 * Finds out what a trainer written in C, C++, Delphi or assembly would write into the game.
 *
 * The program is not run. Its instructions are followed on paper: every register and every byte of its stack is either a
 * known number or "unknown", and calls of Windows are answered by a small table. Whatever depends on keys, on time or on
 * the running game is unknown, and at such a branch both ways are looked at. When a path reaches WriteProcessMemory with
 * a known address and known bytes, that is a change of the trainer. TrainerFinds then asks for proof.
 *
 * Addresses that Windows or the game would hand out get made up values in ranges of their own, so sums with them work.
 */
final class TrainerNative {
    private static final long STACK = 0x70000000L;
    private static final long HEAP = 0x71000000L;
    private static final long HEAP_END = 0x7D000000L;
    private static final long DONE = 0x7E000000L;
    private static final long API = 0x7F000000L;
    /** Pointers read from the game: each gets 1 MiB, the distance from its middle is the offset. */
    private static final long GAME_PTR = 0x90000000L;
    private static final int GAME_PTRS = 1024;
    private static final long GAME = 0x400000L;

    private static final int MAX_CODE = 12 << 20;
    private static final int MAX_ROOTS = 400;
    private static final long STEPS_ROOT = 120000;
    private static final long STEPS_ROUND = 2500000;
    private static final int VISITS = 40;
    private static final int LINE = 32;

    /** Calls that make a function worth following. */
    private static final Set<String> WRITERS = new HashSet<>(Arrays.asList("writeprocessmemory", "ntwritevirtualmemory",
            "zwwritevirtualmemory", "virtualallocex", "createremotethread"));
    private static final Set<String> READERS = new HashSet<>(Arrays.asList("readprocessmemory", "ntreadvirtualmemory", "toolhelp32readprocessmemory"));
    /** Calls that wait for the player: what comes after them belongs to something else. */
    private static final Set<String> WAITS = new HashSet<>(Arrays.asList("getasynckeystate", "getkeystate", "getmessage", "peekmessage",
            "sleep", "waitforsingleobject", "_getch", "getchar", "isdlgbuttonchecked"));
    /** Number of arguments, which a Windows function takes off the stack itself. */
    private static final Map<String, Integer> ARGS = new HashMap<>();

    static {
        String all = "writeprocessmemory 5;ntwritevirtualmemory 5;zwwritevirtualmemory 5;readprocessmemory 5;ntreadvirtualmemory 5;"
                + "virtualallocex 5;virtualprotectex 5;virtualfreeex 4;virtualqueryex 4;createremotethread 7;openprocess 3;"
                + "closehandle 1;sleep 1;getasynckeystate 1;getkeystate 1;findwindow 2;findwindowex 4;getwindowthreadprocessid 2;"
                + "messagebox 4;messagebeep 1;beep 2;createtoolhelp32snapshot 2;process32first 2;process32next 2;module32first 2;"
                + "module32next 2;getmodulehandle 1;getprocaddress 2;loadlibrary 1;virtualalloc 4;virtualfree 3;virtualprotect 4;"
                + "getlasterror 0;setwindowtext 2;setdlgitemtext 3;senddlgitemmessage 5;getdlgitem 2;sendmessage 4;postmessage 4;"
                + "isdlgbuttonchecked 2;checkdlgbutton 3;enumprocessmodules 4;enumprocessmodulesex 5;getmodulebasename 4;"
                + "getmodulefilenameex 4;getmoduleinformation 4;playsound 3;sndplaysound 2;registerhotkey 4;unregisterhotkey 2;"
                + "settimer 4;killtimer 2;getexitcodeprocess 2;getcurrentprocess 0;getcurrentprocessid 0;gettickcount 0;"
                + "queryperformancecounter 1;lstrcmpi 2;lstrcmp 2;lstrlen 1;lstrcpy 2;lstrcat 2;rtlmovememory 3;rtlzeromemory 2;"
                + "rtlfillmemory 3;heapalloc 3;heapfree 3;getprocessheap 0;globalalloc 2;localalloc 2;globalfree 1;localfree 1;"
                + "createthread 6;exitprocess 1;waitforsingleobject 2;getstdhandle 1;setconsoletitle 1;writeconsole 5;textout 5;"
                + "drawtext 5;setforegroundwindow 1;showwindow 2;enablewindow 2;invalidaterect 3;suspendthread 1;resumethread 1;"
                + "openthread 3;getexitcodethread 2;multibytetowidechar 6;widechartomultibyte 8;flushinstructioncache 3;"
                + "isdebuggerpresent 0;outputdebugstring 1;getconsolewindow 0;adjusttokenprivileges 6;openprocesstoken 3";
        for (String s : all.split(";")) ARGS.put(s.substring(0, s.indexOf(' ')), Integer.valueOf(s.substring(s.indexOf(' ') + 1)));
    }

    /** 32 bytes of memory. They belong to one path and are copied when another path changes them. */
    private static final class Line {
        final byte[] b = new byte[LINE];
        int known;
        int unknown;
        State owner;
    }

    private static final class State {
        final long[] r = new long[16];
        int known;
        byte[][] xmm = new byte[16][];
        boolean flags;
        boolean zf;
        boolean sf;
        boolean cf;
        boolean of;
        HashMap<Long, Line> mem = new HashMap<>();
        long memHash;
        long low;
        long pc;
        int depth;
        long group;
        int pushes;
        /** Action of the last write, as long as nothing but a text can follow for the player. */
        long lastWrite;
        int forks;
        /** Register that was just compared with a number: on "equal" its value is known. */
        int same = -1;
        long sameValue;

        State copy() {
            State s = new State();
            System.arraycopy(r, 0, s.r, 0, 16);
            s.known = known;
            s.xmm = xmm.clone();
            s.flags = flags;
            s.zf = zf;
            s.sf = sf;
            s.cf = cf;
            s.of = of;
            s.mem = new HashMap<>(mem);
            s.memHash = memHash;
            s.low = low;
            s.pc = pc;
            s.depth = depth;
            s.group = group;
            s.pushes = pushes;
            s.lastWrite = lastWrite;
            s.forks = forks;
            s.same = same;
            s.sameValue = sameValue;
            return s;
        }

        long hash() {
            /* Two ways that differ in what they just wrote are not the same: the text for the player is still to come. */
            long h = mix(memHash * 31 + known + lastWrite);
            for (int i = 0; i < 16; i++) if ((known >> i & 1) != 0) h = mix(h ^ r[i] + i);
            return flags ? h * 31 + (zf ? 1 : 0) + (cf ? 2 : 0) + (sf ? 4 : 0) + (of ? 8 : 0) : h;
        }
    }

    private static long mix(long x) {
        x = (x ^ x >>> 30) * 0xBF58476D1CE4E5B9L;
        x = (x ^ x >>> 27) * 0x94D049BB133111EBL;
        return x ^ x >>> 31;
    }

    private static final class Section {
        long va;
        byte[] b;
        long size;
        boolean code;
        boolean writable;
    }

    private static final class Store {
        long value;
        int size;
        boolean open;
    }

    private final TrainerPe pe;
    private final TrainerReader.Job job;
    private final TrainerFinds finds;
    private final boolean x64;
    private final int word;
    private final List<Section> sections = new ArrayList<>();
    private final Map<Long, Long> slots = new HashMap<>();
    private final List<String> apis = new ArrayList<>();
    private final Map<String, Long> apiOf = new HashMap<>();
    private long[] functions = new long[0];
    private Set<Long> writers = new HashSet<>();
    private Set<Long> readers = new HashSet<>();
    private Set<Long> hinted = new HashSet<>();
    /** What the program stores in its own variables, as far as it is always the same. */
    private Map<Long, Store> stores = new HashMap<>();
    private Map<Long, Store> lastStores = new HashMap<>();
    private final Map<Long, Long> made = new HashMap<>();
    private final List<Path> pointers = new ArrayList<>();
    private final Map<String, Integer> pointerOf = new HashMap<>();
    private long heap = HEAP;
    private final TrainerX86 x = new TrainerX86();
    private long steps;

    private TrainerNative(TrainerPe pe, TrainerReader.Job job) {
        this.pe = pe;
        this.job = job;
        this.finds = new TrainerFinds(job);
        this.x64 = pe.x64;
        this.word = x64 ? 8 : 4;
    }

    static void read(TrainerPe pe, TrainerReader.Job job) throws IOException {
        new TrainerNative(pe, job).read();
    }

    private void read() throws IOException {
        if (!x64 && pe.base >= STACK) return;
        for (TrainerPe.Section s : pe.sections) {
            if (s.name.equalsIgnoreCase(".rsrc") || s.name.equalsIgnoreCase(".reloc")) continue;
            Section n = new Section();
            n.va = s.va;
            n.code = s.executable();
            n.writable = s.writable();
            n.b = pe.load(s, MAX_CODE);
            n.size = Math.max(n.b.length, Math.min(s.vsize, 64L << 20));
            sections.add(n);
        }
        boolean writes = false;
        for (Map.Entry<Long, String> e : pe.imports.entrySet()) {
            String n = plain(e.getValue());
            writes |= WRITERS.contains(n);
            slots.put(e.getKey(), api(n));
        }
        boolean[] texts = mentions();
        if (!writes && !texts[1]) return;
        sweep();
        /* Each round knows what the one before found: places of byte patterns, then variables that keep them. */
        long before = -1;
        for (int round = 0; round < 6 && !job.late(); round++) {
            steps = 0;
            finds.restart();
            stores = new HashMap<>();
            for (long root : roots()) {
                if (steps > STEPS_ROUND || job.late()) break;
                follow(root);
            }
            lastStores = stores;
            long now = finds.sigs.size() + ((long) pointers.size() << 40);
            boolean api = false;
            for (Map.Entry<Long, Store> e : stores.entrySet()) {
                if (e.getValue().open) continue;
                now += mix(e.getKey() ^ e.getValue().value * 31);
                api |= apiAt(e.getValue().value) != null;
            }
            finds.scan();
            /* Functions that the program looks up by name are known now, and with them more places that write. */
            if (round == 0 && api) sweep();
            if (now == before) break;
            before = now;
        }
        finds.finish(texts[0]);
        tables(texts[0]);
        finds.leftovers(texts[0]);
    }

    /** Whether the program names the game's process, and whether it names the function that writes to other programs. */
    private boolean[] mentions() throws IOException {
        byte[][] t = new byte[4][];
        String game = "ffxiiiimg";
        String write = "WriteProcessMemory";
        t[0] = game.getBytes("US-ASCII");
        t[1] = game.getBytes("UTF-16LE");
        t[2] = write.getBytes("US-ASCII");
        t[3] = write.getBytes("UTF-16LE");
        int[] n = pe.find(t, 96L << 20);
        return new boolean[] {n[0] + n[1] > 0, n[2] + n[3] > 0};
    }

    /** "WriteProcessMemory", "K32EnumProcessModules" and "FindWindowA" without what does not matter. */
    private static String plain(String s) {
        String n = s.startsWith("K32") ? s.substring(3) : s;
        int l = n.length();
        if (l > 4 && (n.charAt(l - 1) == 'A' || n.charAt(l - 1) == 'W') && Character.isLowerCase(n.charAt(l - 2))) n = n.substring(0, l - 1);
        return n.toLowerCase(Locale.ROOT);
    }

    private long api(String name) {
        Long a = apiOf.get(name);
        if (a == null) {
            a = API + apis.size() * 16L;
            apis.add(name);
            apiOf.put(name, a);
        }
        return a;
    }

    private String apiAt(long va) {
        int i = va >= API && va < API + apis.size() * 16L && (va & 15) == 0 ? (int) ((va - API) >> 4) : -1;
        return i < 0 ? null : apis.get(i);
    }

    private Section section(long va) {
        for (Section s : sections) if (va >= s.va && va < s.va + s.size) return s;
        return null;
    }

    private boolean isCode(long va) {
        Section s = section(va);
        return s != null && s.code && va < s.va + s.b.length;
    }

    /* ---- Finding the functions that matter ---- */

    /** Reads all code once and notes which functions exist and which of them lead to a write. */
    private void sweep() {
        TreeSet<Long> starts = new TreeSet<>();
        starts.add(pe.entry);
        List<long[]> calls = new ArrayList<>();
        List<Long> writeAt = new ArrayList<>();
        List<Long> readAt = new ArrayList<>();
        List<Long> hintAt = new ArrayList<>();
        table(starts);
        Map<Long, Boolean> hint = new HashMap<>();
        for (Section s : sections) {
            if (!s.code) continue;
            boolean stopped = true;
            boolean padded = true;
            /* Furthest place that the function so far jumps to. Behind a "ret" further down a new one begins. */
            long reached = 0;
            for (int p = 0; p < s.b.length;) {
                long va = s.va + p;
                int c = s.b[p] & 255;
                if (c == 0xCC || stopped && (c == 0x90 || c == 0)) {
                    stopped = padded = true;
                    p++;
                    continue;
                }
                if (stopped && (va > reached || padded && (va & 15) == 0)) {
                    starts.add(va);
                    reached = va;
                }
                stopped = padded = false;
                int guard = cookie(s.b, p);
                if (guard > 0) {
                    p += guard;
                    stopped = true;
                    continue;
                }
                if (!x.decode(s.b, p, s.b.length, x64)) {
                    p++;
                    continue;
                }
                if (x.jump) {
                    long to = x.target(va);
                    if (x.isCall() && isCode(to)) starts.add(to);
                    if (!x.isCall() && to > reached && to - va < 0x8000) reached = to;
                    if ((x.isCall() || x.op == 0xE9 && x.map == 0) && isCode(to) && calls.size() < 2000000) calls.add(new long[] {va, to});
                } else if (x.memory() && x.base == -1 && x.index == -1) {
                    long a = address(va);
                    Long f = slots.get(a);
                    Store st = f != null ? null : lastStores.get(a);
                    if (f == null && st != null && !st.open && apiAt(st.value) != null) f = st.value;
                    if (f != null) {
                        if (WRITERS.contains(apiAt(f))) writeAt.add(va);
                        if (READERS.contains(apiAt(f))) readAt.add(va);
                    } else if (x64 && x.op == 0x8D) {
                        if (isCode(a)) starts.add(a);
                        else if (special(a, hint)) hintAt.add(va);
                    }
                }
                if (!x64 && x.immSize == 4 && !x.jump) {
                    long a = x.imm & 0xFFFFFFFFL;
                    /* Windows calls some functions itself: the program only hands over their address. */
                    if (isCode(a) && opening(section(a).b, (int) (a - section(a).va))) starts.add(a);
                    else if (special(a, hint)) hintAt.add(va);
                }
                stopped = x.stops();
                p += x.length;
            }
        }
        functions = new long[starts.size()];
        int i = 0;
        for (long f : starts) functions[i++] = f;
        writers = reach(writeAt, calls);
        readers = reach(readAt, calls);
        hinted = new HashSet<>();
        for (long h : hintAt) hinted.add(function(h));
    }

    /** 64-bit programs list all their functions for the handling of errors. */
    private void table(TreeSet<Long> starts) {
        if (!x64 || !pe.hasDirectory(3)) return;
        Section s = section(pe.directory(3));
        if (s == null) return;
        int from = (int) (pe.directory(3) - s.va);
        long n = Math.min(pe.directorySize(3) / 12, 200000);
        for (int i = 0; i < n && from + i * 12 + 12 <= s.b.length; i++) {
            long f = pe.base + TrainerPe.u32(s.b, from + i * 12);
            /* Entries that continue another one point to it. The middle of a function is no start. */
            long u = pe.base + TrainerPe.u32(s.b, from + i * 12 + 8);
            int flags = staticByte(u);
            if (isCode(f) && (flags < 0 || flags >> 3 != 4)) starts.add(f);
        }
    }

    /**
     * The check that the compiler of Microsoft puts at the end of functions with arrays. It jumps to code that ends the
     * program, which would tie all functions of a program together. Returns its length, 0 for other code.
     */
    private int cookie(byte[] b, int p) {
        int n = x64 ? 7 : 6;
        if (p + n + 24 > b.length || (b[p + n - 6] & 255) != 0x3B || b[p + n - 5] != 0x0D || x64 && b[p] != 0x48) return 0;
        for (int i = p + n; i < p + n + 20; i++) {
            if ((b[i] & 255) == 0xE9) return i + 5 - p;
            if ((b[i] & 255) == 0xC3 || (b[i] & 255) == 0xF2 || b[i] == 0x75 || b[i] <= 2 && b[i] > 0) continue;
            /* The 64-bit form also looks at the upper half of the number. */
            if (!x64) return 0;
        }
        return 0;
    }

    /** The usual first instructions of a function. */
    private boolean opening(byte[] b, int p) {
        if (p + 4 > b.length) return false;
        int c = b[p] & 255;
        int d = b[p + 1] & 255;
        int e = b[p + 2] & 255;
        if (c == 0x55) return d == 0x8B && e == 0xEC || d == 0x89 && e == 0xE5 || x64 && d == 0x48;
        if (c == 0x8B && d == 0xFF && e == 0x55) return true;
        if (x64) return c == 0x48 && (d == 0x83 && e == 0xEC || d == 0x81 && e == 0xEC || d == 0x89 && (e & 0xC7) == 0x44) || c == 0x40 && d >= 0x53 && d <= 0x57;
        return c == 0x83 && d == 0xEC || c == 0x81 && d == 0xEC;
    }

    private long address(long va) {
        return x.rip ? va + x.length + x.disp : x64 ? x.disp : x.disp & 0xFFFFFFFFL;
    }

    /** The address of a text that is a byte pattern, a mask or the name of the writing function. */
    private boolean special(long va, Map<Long, Boolean> seen) {
        Section s = section(va);
        if (s == null || s.code && va < s.va + 16) return false;
        Boolean b = seen.get(va);
        if (b != null) return b;
        String t = text(null, va, 1200);
        boolean y = t != null && (TrainerFinds.isMask(t) || TrainerFinds.textPattern(t) != null || WRITERS.contains(t.toLowerCase(Locale.ROOT)));
        if (seen.size() < 200000) seen.put(va, y);
        return y;
    }

    private long function(long va) {
        int i = Arrays.binarySearch(functions, va);
        return functions[i >= 0 ? i : Math.max(0, -i - 2)];
    }

    private Set<Long> reach(List<Long> at, List<long[]> calls) {
        Set<Long> out = new HashSet<>();
        for (long a : at) out.add(function(a));
        for (int depth = 0; depth < 10; depth++) {
            boolean more = false;
            for (long[] c : calls) {
                if (!out.contains(c[1])) continue;
                more |= out.add(function(c[0]));
            }
            if (!more) break;
        }
        return out;
    }

    private List<Long> roots() {
        TreeSet<Long> r = new TreeSet<>(writers);
        r.addAll(hinted);
        List<Long> l = new ArrayList<>(r);
        return l.size() > MAX_ROOTS ? l.subList(0, MAX_ROOTS) : l;
    }

    /* ---- Memory ---- */

    private int staticByte(long va) {
        Section s = section(va);
        if (s == null) return -1;
        long o = va - s.va;
        return o < s.b.length ? s.b[(int) o] & 255 : 0;
    }

    /** A byte of memory, -1 when it is unknown. */
    private int load(State s, long va) {
        Line l = s == null ? null : s.mem.get(va >> 5);
        int k = (int) va & 31;
        if (l != null) {
            if ((l.known >> k & 1) != 0) return l.b[k] & 255;
            if ((l.unknown >> k & 1) != 0) return -1;
        }
        return staticByte(va);
    }

    private void store(State s, long va, int v) {
        Line l = s.mem.get(va >> 5);
        if (l == null || l.owner != s) {
            Line n = new Line();
            if (l != null) {
                System.arraycopy(l.b, 0, n.b, 0, LINE);
                n.known = l.known;
                n.unknown = l.unknown;
            }
            n.owner = s;
            s.mem.put(va >> 5, n);
            l = n;
        }
        int k = (int) va & 31;
        if ((l.known >> k & 1) != 0) s.memHash ^= mix(va * 257 + (l.b[k] & 255));
        l.known &= ~(1 << k);
        l.unknown &= ~(1 << k);
        if (v == -1) {
            l.unknown |= 1 << k;
        } else if (v >= 0) {
            l.known |= 1 << k;
            l.b[k] = (byte) v;
            s.memHash ^= mix(va * 257 + v);
        }
        if (va < s.low && va > STACK - (1 << 20) && va < STACK + (1 << 20)) s.low = va;
    }

    private boolean ok;

    /** Reads a number and says in "ok" whether all of it is known. */
    private long get(State s, long va, int size) {
        ok = false;
        Long f = size == word ? slots.get(va) : null;
        if (f != null) {
            /* Windows puts the addresses of its functions here before the program starts. */
            ok = true;
            return f;
        }
        Section g = section(va);
        if (g != null && g.writable && !touched(s, va, size)) {
            Store st = lastStores.get(va);
            if (st != null) {
                if (st.open) return 0;
                ok = true;
                return cut(st.value, size);
            }
        }
        long v = 0;
        for (int i = 0; i < size; i++) {
            int b = load(s, va + i);
            if (b < 0) return 0;
            v |= (long) b << (8 * i);
        }
        ok = true;
        return v;
    }

    private static boolean touched(State s, long va, int size) {
        for (int i = 0; i < size; i++) {
            Line l = s == null ? null : s.mem.get((va + i) >> 5);
            if (l != null && ((l.known | l.unknown) >> ((int) (va + i) & 31) & 1) != 0) return true;
        }
        return false;
    }

    private void put(State s, long va, int size, long v, boolean known) {
        Section g = section(va);
        if (g != null) {
            if (!g.writable) return;
            note(va, size, v, known);
        } else if (va < STACK - (1 << 20) || va >= DONE) {
            return;
        }
        for (int i = 0; i < size; i++) store(s, va + i, known ? (int) (v >> (8 * i)) & 255 : -1);
    }

    /** Variables that always get the same address can be trusted in other functions, switches and counters cannot. */
    private void note(long va, int size, long v, boolean known) {
        if (stores.size() > 100000) return;
        Store st = stores.get(va);
        boolean address = known && size >= 4 && (job.game.contains(v, 1) || v >= HEAP && v < GAME_PTR + ((long) GAME_PTRS << 20)
                || job.caves.contains(v) || v == GAME);
        if (st == null) {
            stores.put(va, st = new Store());
            st.value = v;
            st.size = size;
            st.open = !address;
        } else if (!address || st.value != v) {
            /* Setting a variable back to 0 is how programs start and end. */
            if (!known || v != 0) st.open = true;
        }
    }

    private static long cut(long v, int size) {
        return size == 8 ? v : size == 4 ? v & 0xFFFFFFFFL : size == 2 ? v & 0xFFFF : v & 0xFF;
    }

    private static long sign(long v, int size) {
        return size == 8 ? v : size == 4 ? (int) v : size == 2 ? (short) v : (byte) v;
    }

    private static boolean printable(int c) {
        return c >= 32 && c < 127 || c == 9 || c == 10 || c == 13;
    }

    /** A text in one or two bytes per letter, null when there is none. */
    private String text(State s, long va, int max) {
        int a = load(s, va);
        int b = load(s, va + 1);
        if (a < 0 || b < 0 || !printable(a)) return null;
        boolean wide = b == 0 && load(s, va + 2) > 0;
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < max; i++) {
            int c = load(s, va + (wide ? 2L * i : i));
            if (c < 0 || wide && load(s, va + 2L * i + 1) != 0) return null;
            if (c == 0) return sb.length() < 2 ? null : sb.toString();
            if (!printable(c)) return null;
            sb.append((char) c);
        }
        return null;
    }

    /* ---- Registers and operands ---- */

    private long reg(State s, int i, int size) {
        if (size == 1 && i >= 4 && i < 8 && x.rex == 0) {
            ok = (s.known >> (i - 4) & 1) != 0;
            return s.r[i - 4] >> 8 & 0xFF;
        }
        ok = (s.known >> i & 1) != 0;
        return cut(s.r[i], size);
    }

    private void reg(State s, int i, int size, long v, boolean known) {
        if (s.same == i) s.same = -1;
        if (size < 4) {
            int k = size == 1 && i >= 4 && i < 8 && x.rex == 0 ? i - 4 : i;
            if (!known || (s.known >> k & 1) == 0) {
                /* The rest of the register stays, but a register that is known in part counts as unknown. */
                s.known &= ~(1 << k);
                return;
            }
            long old = s.r[k];
            if (size == 2) s.r[k] = old & ~0xFFFFL | v & 0xFFFF;
            else s.r[k] = k != i ? old & ~0xFF00L | (v & 0xFF) << 8 : old & ~0xFFL | v & 0xFF;
            return;
        }
        s.r[i] = cut(v, size);
        s.known = known ? s.known | 1 << i : s.known & ~(1 << i);
    }

    private long address(State s, long va) {
        if (x.base == -1 && x.index == -1) {
            ok = x.segment != 0x64 && x.segment != 0x65;
            return address(va);
        }
        ok = false;
        if (x.base == -2 || x.segment == 0x64 || x.segment == 0x65) return 0;
        long a = x.disp;
        if (x.base >= 0) {
            if ((s.known >> x.base & 1) == 0) return 0;
            a += s.r[x.base];
        }
        if (x.index >= 0) {
            if ((s.known >> x.index & 1) == 0) return 0;
            a += s.r[x.index] * x.scale;
        }
        ok = true;
        return x64 ? a : a & 0xFFFFFFFFL;
    }

    private long rm(State s, long va, int size) {
        if (x.mod == 3) return reg(s, x.rm, size);
        long a = address(s, va);
        return ok ? get(s, a, size) : 0;
    }

    private void rm(State s, long va, int size, long v, boolean known) {
        if (x.mod == 3) {
            reg(s, x.rm, size, v, known);
            return;
        }
        long a = address(s, va);
        if (ok) put(s, a, size, v, known);
    }

    private void push(State s, long v, boolean known) {
        s.r[4] -= word;
        s.pushes++;
        put(s, s.r[4], word, v, known);
    }

    private long pop(State s) {
        long v = get(s, s.r[4], word);
        s.r[4] += word;
        return v;
    }

    /* ---- Following the code ---- */

    private void follow(long root) throws IOException {
        State s = new State();
        s.pc = root;
        s.r[4] = STACK;
        s.known = 1 << 4;
        s.low = STACK;
        s.group = mix(root);
        put(s, STACK, word, DONE, true);
        List<State> todo = new ArrayList<>();
        todo.add(s);
        Map<Long, Set<Long>> visits = new HashMap<>();
        long mine = 0;
        while (!todo.isEmpty() && mine < STEPS_ROOT) {
            s = todo.remove(todo.size() - 1);
            while (s != null && mine++ < STEPS_ROOT) {
                steps++;
                if ((steps & 4095) == 0 && job.late()) return;
                s = step(s, todo, visits);
            }
        }
    }

    /** Enters another block. Ways that arrive in the same condition as an earlier one end here. */
    private State enter(State s, long to, boolean fork, Map<Long, Set<Long>> visits) {
        s.pc = to;
        s.pushes = 0;
        if (!isCode(to)) return null;
        /* Bytes below the stack pointer are gone. Left in, they would make equal conditions look different. */
        if ((s.known >> 4 & 1) != 0) {
            for (long a = Math.max(s.low, s.r[4] - 4096); a < s.r[4]; a++) {
                Line l = s.mem.get(a >> 5);
                if (l != null && ((l.known | l.unknown) >> ((int) a & 31) & 1) != 0) store(s, a, -2);
            }
            s.low = s.r[4];
        }
        long h = s.hash();
        Set<Long> seen = visits.get(to);
        if (seen == null) visits.put(to, seen = new HashSet<>());
        if (seen.size() >= VISITS || !seen.add(h)) return null;
        if (fork && s.depth == 0) {
            s.group = mix(to * 31 + h);
            if (++s.forks > 2) s.lastWrite = 0;
        }
        return s;
    }

    private void both(State s, long yes, long no, List<State> todo, Map<Long, Set<Long>> visits) {
        State b = s.copy();
        if (s.same >= 0 && (x.op & 15) == 4) {
            b.r[s.same] = s.sameValue;
            b.known |= 1 << s.same;
        }
        b.same = -1;
        State k = enter(b, yes, true, visits);
        State n = enter(s, no, true, visits);
        if (n != null && todo.size() < 4000) todo.add(n);
        if (k != null && todo.size() < 4000) todo.add(k);
    }

    /** One instruction. Returns null when this way ends or when it went to "todo". */
    private State step(State s, List<State> todo, Map<Long, Set<Long>> visits) throws IOException {
        Section c = section(s.pc);
        if (c == null || !c.code || !x.decode(c.b, (int) (s.pc - c.va), c.b.length, x64)) return null;
        long va = s.pc;
        long next = va + x.length;
        int op = x.op;
        int size = x.wide ? 8 : x.word ? 2 : 4;
        if (x.vex) {
            if (x.reg < 16) s.xmm[x.reg] = null;
            s.pc = next;
            return s;
        }
        if (x.map == 1) return wide(s, va, next, size, todo, visits);
        if (x.map != 0) {
            s.pc = next;
            return s;
        }
        if (op < 0x40 && (op & 7) < 6) {
            int z = (op & 1) == 0 ? 1 : size;
            int k = op & 7;
            boolean toReg = k == 2 || k == 3;
            long a = k > 3 ? reg(s, 0, z) : toReg ? reg(s, x.reg, z) : rm(s, va, z);
            boolean ka = ok;
            long b = k > 3 ? x.imm : toReg ? rm(s, va, z) : reg(s, x.reg, z);
            boolean kb = k > 3 || ok;
            boolean twin = k < 4 && x.mod == 3 && x.reg == x.rm;
            long v = alu(s, op >> 3, a, ka, b, kb, z, twin);
            boolean kv = ok;
            if (k > 3 && op >> 3 == 7) same(s, 0, x.imm, z);
            if (op >> 3 != 7) {
                if (k > 3) reg(s, 0, z, v, kv);
                else if (toReg) reg(s, x.reg, z, v, kv);
                else rm(s, va, z, v, kv);
            }
        } else if (op >= 0x40 && op <= 0x4F) {
            int i = op & 7;
            boolean k = (s.known >> i & 1) != 0;
            boolean cf = s.cf;
            long v = alu(s, op < 0x48 ? 0 : 5, s.r[i], k, 1, true, size, false);
            s.cf = cf;
            reg(s, i, size, v, ok);
        } else if (op >= 0x50 && op <= 0x57) {
            int i = op & 7 | (x.rex & 1) << 3;
            long v = s.r[i];
            push(s, v, (s.known >> i & 1) != 0);
        } else if (op >= 0x58 && op <= 0x5F) {
            long v = pop(s);
            reg(s, op & 7 | (x.rex & 1) << 3, word, v, ok);
        } else if (op == 0x60) {
            long sp = s.r[4];
            for (int i = 0; i < 8; i++) push(s, i == 4 ? sp : s.r[i], (s.known >> i & 1) != 0);
        } else if (op == 0x61) {
            for (int i = 7; i >= 0; i--) {
                long v = pop(s);
                if (i != 4) reg(s, i, 4, v, ok);
            }
        } else if (op == 0x63 && x64) {
            long v = rm(s, va, 4);
            reg(s, x.reg, size, (int) v, ok);
        } else if (op == 0x68 || op == 0x6A) {
            push(s, x64 ? x.imm : x.imm & 0xFFFFFFFFL, true);
        } else if (op == 0x69 || op == 0x6B) {
            long v = rm(s, va, size);
            reg(s, x.reg, size, v * x.imm, ok);
            s.flags = false;
        } else if (x.conditional()) {
            return branch(s, x.target(va), next, todo, visits);
        } else if (op == 0x80 || op == 0x81 || op == 0x83) {
            int z = op == 0x80 ? 1 : size;
            long a = rm(s, va, z);
            boolean ka = ok;
            long v = alu(s, x.reg, a, ka, x.imm, true, z, false);
            boolean kv = ok;
            if (x.reg == 7) {
                if (x.mod == 3) same(s, x.rm, x.imm, z);
            } else {
                rm(s, va, z, v, kv);
            }
        } else if (op == 0x84 || op == 0x85) {
            int z = op == 0x84 ? 1 : size;
            long a = rm(s, va, z);
            boolean ka = ok;
            long b = reg(s, x.reg, z);
            alu(s, 4, a, ka, b, ok, z, false);
            if (x.mod == 3 && x.reg == x.rm) same(s, x.rm, 0, z);
        } else if (op == 0x86 || op == 0x87) {
            int z = op == 0x86 ? 1 : size;
            long a = rm(s, va, z);
            boolean ka = ok;
            long b = reg(s, x.reg, z);
            boolean kb = ok;
            rm(s, va, z, b, kb);
            reg(s, x.reg, z, a, ka);
        } else if (op == 0x88 || op == 0x89) {
            int z = op == 0x88 ? 1 : size;
            long v = reg(s, x.reg, z);
            rm(s, va, z, v, ok);
        } else if (op == 0x8A || op == 0x8B) {
            int z = op == 0x8A ? 1 : size;
            long v = rm(s, va, z);
            reg(s, x.reg, z, v, ok);
        } else if (op == 0x8D) {
            long a = address(s, va);
            reg(s, x.reg, size, a, ok);
        } else if (op == 0x8F) {
            long v = pop(s);
            rm(s, va, word, v, ok);
        } else if (op == 0x90) {
            s.pc = next;
            return s;
        } else if (op > 0x90 && op < 0x98) {
            int i = op & 7 | (x.rex & 1) << 3;
            long v = s.r[0];
            boolean k = (s.known & 1) != 0;
            reg(s, 0, size, s.r[i], (s.known >> i & 1) != 0);
            reg(s, i, size, v, k);
        } else if (op == 0x98) {
            boolean k = (s.known & 1) != 0;
            reg(s, 0, size, sign(s.r[0], size / 2), k);
        } else if (op == 0x99) {
            boolean k = (s.known & 1) != 0;
            reg(s, 2, size, sign(s.r[0], size) < 0 ? -1 : 0, k);
        } else if (op >= 0xA0 && op <= 0xA3) {
            int z = (op & 1) == 0 ? 1 : size;
            long a = x64 ? x.disp : x.disp & 0xFFFFFFFFL;
            if (op < 0xA2) {
                long v = get(s, a, z);
                reg(s, 0, z, v, ok);
            } else {
                long v = reg(s, 0, z);
                put(s, a, z, v, ok);
            }
        } else if (op == 0xA4 || op == 0xA5 || op == 0xAA || op == 0xAB) {
            strings(s, op, size);
        } else if (op == 0xA6 || op == 0xA7 || op == 0xAE || op == 0xAF || op == 0xAC || op == 0xAD) {
            s.flags = false;
            s.known &= op >= 0xAC && op <= 0xAD ? ~(1 | 1 << 6) : ~(1 << 1 | 1 << 6 | 1 << 7);
        } else if (op == 0xA8 || op == 0xA9) {
            int z = op == 0xA8 ? 1 : size;
            long a = reg(s, 0, z);
            alu(s, 4, a, ok, x.imm, true, z, false);
        } else if (op >= 0xB0 && op <= 0xB7) {
            int i = op & 7 | (x.rex & 1) << 3;
            /* The rest of the register is most often unknown. A byte constant alone is still worth keeping. */
            if (i < 4 && (s.known >> i & 1) == 0) reg(s, i, 4, x.imm & 0xFF, true);
            else reg(s, i, 1, x.imm, true);
        } else if (op >= 0xB8 && op <= 0xBF) {
            reg(s, op & 7 | (x.rex & 1) << 3, size, x.imm, true);
        } else if (op == 0xC0 || op == 0xC1 || op >= 0xD0 && op <= 0xD3) {
            int z = (op & 1) == 0 ? 1 : size;
            long n = op < 0xD0 ? x.imm : 1;
            boolean kn = true;
            if (op >= 0xD2) {
                n = s.r[1] & 63;
                kn = (s.known >> 1 & 1) != 0;
            }
            n &= z == 8 ? 63 : 31;
            long v = rm(s, va, z);
            boolean k = ok && kn;
            switch (x.reg) {
                case 4: case 6: v <<= n; break;
                case 5: v >>>= n; break;
                case 7: v = sign(v, z) >> n; break;
                case 0: v = v << n % (z * 8) | v >>> (z * 8 - n % (z * 8)) % (z * 8); break;
                case 1: v = v >>> n % (z * 8) | v << (z * 8 - n % (z * 8)) % (z * 8); break;
                default: k = false; break;
            }
            rm(s, va, z, v, k);
            s.flags = false;
        } else if (op == 0xC2 || op == 0xC3) {
            long to = pop(s);
            if (!ok || to == DONE) return null;
            if (op == 0xC2) s.r[4] += x.imm & 0xFFFF;
            s.depth = Math.max(0, s.depth - 1);
            return enter(s, to, false, visits);
        } else if (op == 0xC6 || op == 0xC7) {
            rm(s, va, op == 0xC6 ? 1 : size, x.imm, true);
        } else if (op == 0xC9) {
            s.r[4] = s.r[5];
            if ((s.known >> 5 & 1) == 0) return null;
            s.known |= 1 << 4;
            long v = pop(s);
            reg(s, 5, word, v, ok);
        } else if (op == 0xCC) {
            return null;
        } else if (op == 0xE8) {
            return call(s, x.target(va), true, next, visits);
        } else if (op == 0xE9 || op == 0xEB) {
            return enter(s, x.target(va), false, visits);
        } else if (op >= 0xE0 && op <= 0xE3) {
            s.known &= ~2;
            s.flags = false;
            s.same = -1;
            both(s, x.target(va), next, todo, visits);
            return null;
        } else if (op == 0xF6 || op == 0xF7) {
            int z = op == 0xF6 ? 1 : size;
            long v = rm(s, va, z);
            boolean k = ok;
            if (x.reg < 2) {
                alu(s, 4, v, k, x.imm, true, z, false);
            } else if (x.reg == 2) {
                rm(s, va, z, ~v, k);
            } else if (x.reg == 3) {
                rm(s, va, z, -v, k);
                s.flags = false;
            } else {
                boolean ka = (s.known & 1) != 0;
                boolean mul = x.reg == 4 || x.reg == 5;
                long a = cut(s.r[0], z);
                long p = x.reg == 5 ? sign(a, z) * sign(v, z) : a * v;
                reg(s, 0, Math.max(z, 4), p, mul && k && ka && z == 4);
                reg(s, 2, Math.max(z, 4), p >>> 32, mul && k && ka && z == 4);
                s.flags = false;
            }
        } else if (op == 0xFE || op == 0xFF) {
            int z = op == 0xFE ? 1 : size;
            if (x.reg < 2) {
                long v = rm(s, va, z);
                boolean cf = s.cf;
                v = alu(s, x.reg == 0 ? 0 : 5, v, ok, 1, true, z, false);
                s.cf = cf;
                rm(s, va, z, v, ok);
            } else if (x.reg == 2 || x.reg == 4) {
                long to = rm(s, va, word);
                boolean k = ok;
                if (x.reg == 2) return call(s, to, k, next, visits);
                if (!k && !x64 && x.mod == 0 && x.base == -1 && x.index >= 0) return table(s, x.disp & 0xFFFFFFFFL, todo, visits);
                if (!k) return null;
                if (apiAt(to) == null) return enter(s, to, false, visits);
                /* A jump to a Windows function ends in the caller. */
                long back = get(s, s.r[4], word);
                if (!ok || back == DONE) return null;
                s.r[4] += word;
                return call(s, to, true, back, visits);
            } else if (x.reg == 6) {
                long v = rm(s, va, word);
                push(s, v, ok);
            } else {
                return null;
            }
        } else if (x.writesRegister() == 8) {
            s.known &= ~(1 | 2 | 4);
        } else if (x.writesMemory()) {
            long a = address(s, va);
            if (ok) put(s, a, op == 0xDD ? 8 : 4, 0, false);
        }
        if ((s.known >> 4 & 1) == 0) return null;
        s.pc = next;
        return s;
    }

    private void same(State s, int reg, long v, int size) {
        s.same = size >= 4 && (s.known >> reg & 1) == 0 ? reg : -1;
        s.sameValue = cut(v, size);
    }

    /** add or adc sbb and sub xor cmp. Leaves in "ok" whether the result is known, and sets the flags. */
    private long alu(State s, int f, long a, boolean ka, long b, boolean kb, int size, boolean twin) {
        s.same = -1;
        a = cut(a, size);
        b = cut(b, size);
        if (twin && (f == 6 || f == 5)) {
            a = b = 0;
            ka = kb = true;
        }
        long v;
        boolean k = ka && kb;
        switch (f) {
            case 0: v = a + b; break;
            case 1: v = a | b; k |= kb && b == cut(-1, size) || ka && a == cut(-1, size); break;
            case 2: v = a + b + (s.cf ? 1 : 0); k &= s.flags; break;
            case 3: v = a - b - (s.cf ? 1 : 0); k &= s.flags; break;
            case 4: v = a & b; k |= kb && b == 0 || ka && a == 0; break;
            case 6: v = a ^ b; break;
            default: v = a - b; break;
        }
        if (f == 1 && k && !(ka && kb)) v = -1;
        if (f == 4 && k && !(ka && kb)) v = 0;
        v = cut(v, size);
        s.flags = k;
        s.zf = v == 0;
        s.sf = sign(v, size) < 0;
        s.cf = f == 0 ? Long.compareUnsigned(v, a) < 0 : (f == 5 || f == 7) && Long.compareUnsigned(a, b) < 0;
        long sa = sign(a, size);
        long sb = sign(b, size);
        long sv = sign(v, size);
        s.of = f == 0 ? (sa ^ sv) < 0 && (sa ^ sb) >= 0 : (f == 5 || f == 7) && (sa ^ sb) < 0 && (sa ^ sv) < 0;
        ok = k;
        return v;
    }

    private static boolean condition(State s, int cc) {
        boolean v;
        switch (cc >> 1) {
            case 0: v = s.of; break;
            case 1: v = s.cf; break;
            case 2: v = s.zf; break;
            case 3: v = s.cf || s.zf; break;
            case 4: v = s.sf; break;
            case 6: v = s.sf != s.of; break;
            case 7: v = s.zf || s.sf != s.of; break;
            default: v = false; break;
        }
        return v == ((cc & 1) == 0);
    }

    private State branch(State s, long yes, long no, List<State> todo, Map<Long, Set<Long>> visits) {
        int cc = x.op & 15;
        if (s.flags && cc >> 1 != 5) return enter(s, condition(s, cc) ? yes : no, true, visits);
        both(s, yes, no, todo, visits);
        return null;
    }

    /** The jump table of a "switch": all its targets are possible. */
    private State table(State s, long at, List<State> todo, Map<Long, Set<Long>> visits) {
        for (int i = 0; i < 256; i++) {
            long to = get(null, at + i * 4L, 4);
            if (!ok || !isCode(to)) break;
            State n = enter(s.copy(), to, true, visits);
            if (n != null && todo.size() < 4000) todo.add(n);
        }
        return null;
    }

    private void strings(State s, int op, int size) {
        int z = (op & 1) == 0 ? 1 : size;
        boolean move = op < 0xA8;
        boolean rep = x.rep != 0;
        long n = rep ? s.r[1] : 1;
        boolean k = (!rep || (s.known >> 1 & 1) != 0) && (s.known >> 7 & 1) != 0 && (!move || (s.known >> 6 & 1) != 0) && n >= 0 && n <= 4096;
        if (k) {
            boolean ka = (s.known & 1) != 0;
            for (int i = 0; i < n; i++) {
                long v = move ? get(s, s.r[6], z) : s.r[0];
                put(s, s.r[7], z, v, move ? ok : ka);
                s.r[7] += z;
                if (move) s.r[6] += z;
            }
        } else {
            s.known &= ~(1 << 7 | (move ? 1 << 6 : 0));
        }
        if (rep) reg(s, 1, word, 0, true);
    }

    /** Instructions after 0F. Of the vector ones only the copies matter: compilers move byte arrays with them. */
    private State wide(State s, long va, long next, int size, List<State> todo, Map<Long, Set<Long>> visits) {
        int op = x.op;
        if (x.conditional()) return branch(s, x.target(va), next, todo, visits);
        s.pc = next;
        if (op >= 0x40 && op <= 0x4F) {
            long v = rm(s, va, size);
            boolean k = ok;
            if (s.flags && (op & 14) != 10) {
                if (condition(s, op & 15)) reg(s, x.reg, size, v, k);
            } else {
                /* "on ? A : B" without a jump: both values are possible, so both ways are followed. */
                int r = x.reg;
                State b = s.copy();
                if (k) {
                    b.r[r] = cut(v, size);
                    b.known |= 1 << r;
                } else {
                    b.known &= ~(1 << r);
                }
                b = enter(b, next, false, visits);
                if (b != null && todo.size() < 4000) todo.add(b);
                s.pc = next;
            }
        } else if (op >= 0x90 && op <= 0x9F) {
            rm(s, va, 1, s.flags && condition(s, op & 15) ? 1 : 0, s.flags && (op & 14) != 10);
        } else if (op == 0xB6 || op == 0xB7 || op == 0xBE || op == 0xBF) {
            int z = (op & 1) == 0 ? 1 : 2;
            long v = rm(s, va, z);
            boolean k = ok;
            reg(s, x.reg, size, op >= 0xBE ? sign(v, z) : v, k);
        } else if (op == 0xAF) {
            long a = rm(s, va, size);
            boolean k = ok;
            long b = reg(s, x.reg, size);
            reg(s, x.reg, size, a * b, k && ok);
            s.flags = false;
        } else if (op == 0x10 || op == 0x28 || op == 0x6F || op == 0x7E && x.rep == 0xF3) {
            int n = op == 0x7E || op == 0x10 && x.rep == 0xF2 || op == 0x6F && !x.word && x.rep == 0 ? 8 : op == 0x10 && x.rep == 0xF3 ? 4 : 16;
            if (x.mod == 3) {
                s.xmm[x.reg] = s.xmm[x.rm];
            } else {
                long a = address(s, va);
                byte[] v = ok ? bytes(s, a, n) : null;
                s.xmm[x.reg] = v == null ? null : Arrays.copyOf(v, 16);
            }
        } else if (op == 0x11 || op == 0x29 || op == 0x7F || op == 0xD6) {
            int n = op == 0xD6 || op == 0x11 && x.rep == 0xF2 || op == 0x7F && !x.word && x.rep == 0 ? 8 : op == 0x11 && x.rep == 0xF3 ? 4 : 16;
            byte[] v = s.xmm[x.reg];
            if (x.mod == 3) {
                s.xmm[x.rm] = v;
            } else {
                long a = address(s, va);
                for (int i = 0; ok && i < n; i++) put(s, a + i, 1, v == null ? 0 : v[i], v != null);
            }
        } else if (op == 0x6E) {
            long v = rm(s, va, size == 8 ? 8 : 4);
            s.xmm[x.reg] = ok ? Arrays.copyOf(TrainerPlan.le(v, size == 8 ? 8 : 4), 16) : null;
        } else if (op == 0x7E) {
            byte[] v = s.xmm[x.reg];
            int n = size == 8 ? 8 : 4;
            long n0 = 0;
            for (int i = 0; v != null && i < n; i++) n0 |= (v[i] & 255L) << (8 * i);
            rm(s, va, n, n0, v != null);
        } else if ((op == 0x57 || op == 0xEF) && x.mod == 3 && x.reg == x.rm) {
            s.xmm[x.reg] = new byte[16];
        } else if (op == 0x05 || op == 0x0B || op == 0x34) {
            return null;
        } else {
            int r = x.writesRegister();
            if (r == 8) s.known &= ~15;
            else if (r >= 0) reg(s, r | (x.rex & 4) << 1, 4, 0, false);
            else if (x.writesMemory()) {
                long a = address(s, va);
                for (int i = 0; ok && i < 16; i++) put(s, a + i, 1, 0, false);
            } else if (op >= 0x10 && op != 0x18 && op != 0x1F && op != 0x2E && op != 0x2F && op != 0xA3 && op != 0xAE) {
                s.xmm[x.reg] = null;
            }
            if (op != 0x1F) s.flags = false;
        }
        return s;
    }

    private byte[] bytes(State s, long va, int n) {
        byte[] b = new byte[n];
        for (int i = 0; i < n; i++) {
            int v = load(s, va + i);
            if (v < 0) return null;
            b[i] = (byte) v;
        }
        return b;
    }

    /* ---- Calls ---- */

    /** Argument number i of a call. For functions of the program itself it is only a guess that looks at all places. */
    private long arg(State s, int i) {
        if (x64) {
            int[] r = {1, 2, 8, 9};
            if (i < 4) {
                ok = (s.known >> r[i] & 1) != 0;
                return s.r[r[i]];
            }
            return get(s, s.r[4] + 8L * i, 8);
        }
        return get(s, s.r[4] + 4L * i, 4);
    }

    private State call(State s, long to, boolean known, long next, Map<Long, Set<Long>> visits) throws IOException {
        String name = known ? apiAt(to) : null;
        /* Small functions that only lead to Windows. */
        for (int i = 0; known && name == null && i < 3 && isCode(to); i++) {
            Section c = section(to);
            TrainerX86 t = new TrainerX86();
            if (!t.decode(c.b, (int) (to - c.va), c.b.length, x64)) break;
            if (t.map == 0 && t.op == 0xFF && t.reg == 4 && t.base == -1 && t.index == -1 && t.mod == 0) {
                long a = t.rip ? to + t.length + t.disp : t.disp & 0xFFFFFFFFL;
                Long f = slots.get(a);
                if (f != null) name = apiAt(f);
                break;
            }
            if (t.map != 0 || t.op != 0xE9) break;
            to = t.target(to);
        }
        if (name != null) return windows(s, name, next);
        if (known && isCode(to)) {
            Section g = section(to);
            if (cookie(g.b, (int) (to - g.va)) > 0) {
                s.pc = next;
                return s;
            }
            long[] copy = copies(s, to);
            if (copy != null) {
                move(s, copy[0], copy[1], copy[2]);
                return answer(s, copy[0], true, 0, next);
            }
            boolean writer = writers.contains(to);
            if (!writer) {
                long found = search(s);
                if (found != 0) return answer(s, found, found > 0, cleanup(to), next);
                if (namesGame(s)) return answer(s, GAME, true, cleanup(to), next);
            }
            if ((writer || readers.contains(to) || leaf(to)) && s.depth < 24) {
                push(s, next, true);
                s.depth++;
                return enter(s, to, false, visits);
            }
            words(s);
            return answer(s, 0, false, cleanup(to), next);
        }
        long found = search(s);
        if (found == 0 && namesGame(s)) found = GAME;
        words(s);
        return answer(s, found, found > 0, -1, next);
    }

    /** Puts the result of a call in place. "clean": bytes of arguments the function removes, -1 when that is unknown. */
    private State answer(State s, long v, boolean known, int clean, long next) {
        if (clean < 0) {
            /* The caller cleans up itself when the next instruction moves the stack pointer. Otherwise the function did. */
            Section c = section(next);
            int p = c == null ? -1 : (int) (next - c.va);
            boolean caller = p >= 0 && p + 3 <= c.b.length && ((c.b[p] & 255) == 0x83 && (c.b[p + 1] & 255) == 0xC4 || c.b[p] == 0x59);
            /* What was pushed since the last call are then its arguments. */
            clean = caller ? 0 : s.pushes * word;
        }
        s.pushes = 0;
        s.r[4] += x64 ? 0 : clean;
        int gone = x64 ? 1 | 1 << 1 | 1 << 2 | 0xF00 : 7;
        s.known &= ~gone;
        s.flags = false;
        s.same = -1;
        for (int i = 0; i < (x64 ? 6 : 8); i++) s.xmm[i] = null;
        s.r[0] = v;
        if (known) s.known |= 1;
        s.pc = next;
        return s;
    }

    /** Bytes a function of the program takes off the stack: the number behind its first "ret". */
    private final Map<Long, Integer> cleanups = new HashMap<>();
    private final Map<Long, Boolean> leaves = new HashMap<>();

    private int cleanup(long f) {
        scanFunction(f);
        return cleanups.get(f);
    }

    /** Short functions that call nothing else, such as "distance of a jump" helpers. */
    private boolean leaf(long f) {
        scanFunction(f);
        return leaves.get(f);
    }

    private void scanFunction(long f) {
        if (cleanups.containsKey(f)) return;
        Section c = section(f);
        TrainerX86 t = new TrainerX86();
        int p = (int) (f - c.va);
        int clean = 0;
        boolean calls = false;
        int n = 0;
        for (; n < 4000 && t.decode(c.b, p, c.b.length, x64); n++) {
            if (t.isCall() || t.map == 0 && t.op == 0xFF && (t.reg == 2 || t.reg == 4)) calls = true;
            p += t.length;
            if (t.map == 0 && (t.op == 0xC2 || t.op == 0xC3)) {
                clean = t.op == 0xC2 ? (int) t.imm & 0xFFFF : 0;
                /* Several "ret" in one function are normal. Padding or a new start ends it. */
                if (p >= c.b.length || (c.b[p] & 255) == 0xCC || c.b[p] == 0 || (c.b[p] & 255) == 0x90
                        || Arrays.binarySearch(functions, c.va + p) >= 0) break;
            }
        }
        cleanups.put(f, clean);
        leaves.put(f, !calls && n < 150);
    }

    /** memcpy as the compilers of Microsoft put it into programs. Returns target, source and length when they are known. */
    private long[] copies(State s, long f) {
        Section c = section(f);
        int p = (int) (f - c.va);
        byte[][] start = x64 ? new byte[][] {{0x4C, (byte) 0x8B, (byte) 0xD9, 0x4C, (byte) 0x8B, (byte) 0xD2},
                {0x48, (byte) 0x8B, (byte) 0xC1, 0x4C, (byte) 0x8D, 0x15}}
                : new byte[][] {{0x57, 0x56, (byte) 0x8B, 0x74, 0x24, 0x10, (byte) 0x8B, 0x4C, 0x24, 0x14, (byte) 0x8B, 0x7C, 0x24, 0x0C}};
        boolean yes = false;
        for (byte[] b : start) yes |= p + b.length <= c.b.length && Arrays.equals(Arrays.copyOfRange(c.b, p, p + b.length), b);
        if (!yes) return null;
        long[] a = new long[3];
        for (int i = 0; i < 3; i++) {
            a[i] = arg(s, i);
            if (!ok) return null;
        }
        return a[2] < 0 || a[2] > 4096 ? null : a;
    }

    private void move(State s, long to, long from, long n) {
        int[] b = new int[(int) n];
        for (int i = 0; i < b.length; i++) b[i] = load(s, from + i);
        for (int i = 0; i < b.length; i++) put(s, to + i, 1, b[i], b[i] >= 0);
    }

    /** All numbers a called function could have been given. */
    private List<Long> given(State s) {
        List<Long> out = new ArrayList<>();
        for (int i = 0; i < 8; i++) {
            long v = arg(s, i);
            if (ok) out.add(v);
        }
        if (!x64) for (int i = 0; i < 3; i++) if ((s.known >> i & 1) != 0) out.add(s.r[i]);
        return out;
    }

    /**
     * A call that is given a byte pattern is a search in the game. The answer comes from the game program: the only place
     * that fits. Returns 0 when it is no search, -1 when the place is not known (yet).
     */
    private long search(State s) {
        List<Long> args = given(s);
        Sig sig = null;
        boolean wild = true;
        for (long a : args) {
            if (a < 0x1000) continue;
            String t = text(s, a, 1200);
            if (t == null) continue;
            Sig p = TrainerFinds.textPattern(t);
            if (p != null) {
                sig = finds.sig(p.value, p.mask);
                break;
            }
            if (!TrainerFinds.isMask(t)) continue;
            for (long b : args) {
                if (b == a || b < 0x1000 || section(b) == null && (b < STACK - (1 << 20) || b >= HEAP_END)) continue;
                byte[] v = new byte[t.length()];
                byte[] m = new byte[t.length()];
                boolean all = true;
                for (int i = 0; i < v.length && all; i++) {
                    if (Character.toLowerCase(t.charAt(i)) != 'x') continue;
                    int c = load(s, b + i);
                    all = c >= 0;
                    v[i] = (byte) c;
                    m[i] = -1;
                }
                if (!all) continue;
                sig = finds.sig(v, m);
                if (sig != null) break;
            }
            if (sig != null) break;
        }
        for (int i = 0; sig == null && i < args.size(); i++) {
            /* A pattern without wildcards comes with its length. */
            long n = args.get(i);
            if (n < 6 || n > 64) continue;
            for (long b : args) {
                if (b < 0x1000 || section(b) == null && (b < STACK - (1 << 20) || b >= HEAP_END)) continue;
                byte[] v = bytes(s, b, (int) n);
                if (v == null || text(s, b, 1200) != null || section(b) != null && section(b).code) continue;
                byte[] m = new byte[v.length];
                Arrays.fill(m, (byte) -1);
                Sig e = finds.sig(v, m);
                if (e != null && (e.count < 0 || e.unique())) {
                    sig = e;
                    wild = false;
                }
            }
        }
        if (sig == null) return 0;
        long at = finds.place(sig, wild);
        return at == 0 ? -1 : at;
    }

    private boolean namesGame(State s) {
        boolean game = false;
        for (long a : given(s)) {
            if (a < 0x1000) continue;
            String t = text(s, a, 64);
            if (t != null && t.toLowerCase(Locale.ROOT).startsWith("ffxiiiimg")) game = true;
            /* Two texts are compared, not looked up. */
            else if (section(a) == null && a >= STACK - (1 << 20) && a < HEAP_END) return false;
        }
        return game;
    }

    /** Texts on the way to a write are what the trainer tells the player about it. */
    private void words(State s) {
        for (long a : given(s)) {
            if (a < 0x1000 || section(a) == null) continue;
            String t = text(s, a, 120);
            if (t == null) continue;
            finds.text(s.group, t);
            /* "on ? A : B" stands behind the write and starts a new action, but still talks about this one. */
            if (s.lastWrite != 0 && s.lastWrite != s.group) finds.text(s.lastWrite, t);
        }
    }

    private long madeUp(State s, long site, long base, int size) throws Unsupported {
        /* The same call from the same place always gets the same address, also in the next round. */
        long key = site * 31;
        long sp = s.r[4];
        for (int i = 0, n = 0; i < 64 && n < 4; i++) {
            long v = get(s, sp + (long) i * word, word);
            if (ok && isCode(v) && v != site) {
                key = key * 31 + v;
                n++;
            }
        }
        key = mix(key) ^ base;
        Long a = made.get(key);
        if (a != null) return a;
        if (base == TrainerPlan.CAVE_START) {
            a = finds.region(size);
        } else {
            if (heap + 0x10000 > HEAP_END) throw new Unsupported("");
            a = heap;
            heap += 0x10000;
        }
        made.put(key, a);
        return a;
    }

    /** The address in the game that a number stands for, null when it stands for nothing there. */
    private Path place(long v) {
        long end = GAME_PTR + ((long) pointers.size() << 20);
        if (v >= GAME_PTR && v < end) {
            int i = (int) ((v - GAME_PTR) >> 20);
            Path p = pointers.get(i);
            return p.plus((v - GAME_PTR & 0xFFFFF) - 0x80000);
        }
        if (v >= job.caves.start && v < job.caves.end || v >= GAME && v < job.game.end) return new Path(v);
        return null;
    }

    private State windows(State s, String name, long next) throws IOException {
        Integer count = ARGS.get(name);
        int clean = count == null ? -1 : count * 4;
        long a0 = arg(s, 0);
        boolean k0 = ok;
        long a1 = arg(s, 1);
        boolean k1 = ok;
        long a2 = arg(s, 2);
        boolean k2 = ok;
        long a3 = arg(s, 3);
        boolean k3 = ok;
        switch (name) {
            case "writeprocessmemory": case "ntwritevirtualmemory": case "zwwritevirtualmemory": {
                Path p = k1 ? place(x64 ? a1 : a1 & 0xFFFFFFFFL) : null;
                if (p == null) {
                    finds.lost();
                } else {
                    byte[] b = k2 && k3 && a3 > 0 && a3 <= 4096 ? bytes(s, a2, (int) a3) : null;
                    /* A pointer that was read from the game in the new value: the trainer adds to what is there. */
                    for (int i = 0; b != null && i + 4 <= b.length; i++) {
                        long v = TrainerPe.u32(b, i);
                        if (v >= GAME_PTR && v < GAME_PTR + ((long) pointers.size() << 20)) b = null;
                    }
                    finds.write(s.group, p, b);
                    s.lastWrite = s.group;
                    s.forks = 0;
                }
                return answer(s, name.startsWith("w") ? 1 : 0, true, clean, next);
            }
            case "readprocessmemory": case "ntreadvirtualmemory": case "toolhelp32readprocessmemory": {
                Path p = k1 ? place(x64 ? a1 : a1 & 0xFFFFFFFFL) : null;
                int n = k3 && a3 > 0 && a3 <= 4096 ? (int) a3 : 0;
                byte[] is = p != null && p.fixed() && n > 0 && job.game.isConstant(p.base, n) ? job.game.read(p.base, n) : null;
                if (k2 && is != null) {
                    for (int i = 0; i < n; i++) put(s, a2 + i, 1, is[i], true);
                } else if (k2 && p != null && n == 4) {
                    put(s, a2, 4, pointer(p), true);
                } else if (k2) {
                    for (int i = 0; i < Math.max(n, 4); i++) put(s, a2 + i, 1, 0, false);
                }
                return answer(s, name.startsWith("nt") ? 0 : 1, true, clean, next);
            }
            case "virtualallocex": case "virtualalloc": case "heapalloc": case "globalalloc": case "localalloc": case "malloc":
            case "calloc": case "??2@yapaxi@z": case "??2@yapeax_k@z": case "??_u@yapaxi@z": case "??_u@yapeax_k@z": case "rtlallocateheap": {
                boolean cave = name.equals("virtualallocex");
                try {
                    long at = madeUp(s, s.pc, cave ? TrainerPlan.CAVE_START : HEAP, cave && k2 ? (int) Math.min(a2, 1 << 16) : 1024);
                    return answer(s, at, true, clean < 0 ? 0 : clean, next);
                } catch (Unsupported e) {
                    return answer(s, 0, false, clean < 0 ? 0 : clean, next);
                }
            }
            case "createremotethread":
                finds.thread(s.group);
                return answer(s, 0x5A00, true, clean, next);
            case "getprocaddress": {
                String t = k1 && a1 > 0xFFFF ? text(s, a1, 128) : null;
                return answer(s, t == null ? 0 : api(plain(t)), t != null, clean, next);
            }
            case "getmodulehandle": case "loadlibrary":
                if (namesGame(s)) return answer(s, GAME, true, clean, next);
                return answer(s, 0x5B00, true, clean, next);
            case "openprocess": case "createtoolhelp32snapshot": case "findwindow": case "virtualprotectex": case "virtualprotect":
            case "process32first": case "getcurrentprocess": case "createthread":
                return answer(s, 0x5C00, true, clean, next);
            case "module32first":
                if (k1) put(s, a1 + (x64 ? 0x18 : 0x14), word, GAME, true);
                return answer(s, 1, true, clean, next);
            case "enumprocessmodules": case "enumprocessmodulesex":
                if (k1) put(s, a1, word, GAME, true);
                return answer(s, 1, true, clean, next);
            case "memcpy": case "memmove": case "rtlmovememory": case "rtlcopymemory":
                if (k0 && k1 && k2 && a2 >= 0 && a2 <= 4096) move(s, a0, a1, a2);
                return answer(s, a0, k0, Math.max(clean, 0), next);
            case "memset": case "rtlzeromemory": {
                boolean zero = !name.equals("memset");
                long n = zero ? a1 : a2;
                if (k0 && (zero ? k1 : k2) && n >= 0 && n <= 4096) for (int i = 0; i < n; i++) put(s, a0 + i, 1, zero ? 0 : a1, zero || k1);
                return answer(s, a0, k0, Math.max(clean, 0), next);
            }
            case "exitprocess": case "exit": case "_exit": case "terminateprocess":
                return null;
            default: break;
        }
        long found = search(s);
        words(s);
        if (WAITS.contains(name)) s.lastWrite = 0;
        return answer(s, found, found > 0, clean, next);
    }

    private long pointer(Path p) {
        String key = p.base + "/" + p.offsets();
        Integer i = pointerOf.get(key);
        if (i == null) {
            Path to = null;
            try {
                to = pointers.size() < GAME_PTRS ? p.follow() : null;
            } catch (Unsupported e) {
                to = null;
            }
            if (to == null) return 0x5D00;
            i = pointers.size();
            pointers.add(to);
            pointerOf.put(key, i);
        }
        return GAME_PTR + ((long) i << 20) + 0x80000;
    }

    /* ---- Tables ---- */

    /**
     * Some trainers keep all their patches in one table and pick a line of it while they run. Such a line shows itself: it
     * holds an address of the game and points to the original bytes of just this address.
     */
    private void tables(boolean named) throws IOException {
        TrainerFinds more = new TrainerFinds(job);
        long id = 1;
        for (Section s : sections) {
            if (s.code) continue;
            for (int p = 0; p + word <= s.b.length; p += 4) {
                if ((p & 0xFFFF) == 0 && job.late()) return;
                long v = TrainerPe.u32(s.b, p);
                if (v < 0x1000 || v >= job.game.end) continue;
                /* Addresses of the program itself look like addresses of the game. */
                if (v >= GAME && section(v) != null) continue;
                long va = v >= GAME ? v : v + GAME;
                if (!job.game.isCode(va, 1)) continue;
                long[] ptr = new long[17];
                for (int k = -8; k <= 8; k++) {
                    int q = p + k * word;
                    if (k == 0 || q < 0 || q + word > s.b.length) continue;
                    long t = x64 ? TrainerPe.i64(s.b, q & ~7) : TrainerPe.u32(s.b, q);
                    if (section(t) != null) ptr[k + 8] = t;
                }
                byte[] game = job.game.read(va, 32);
                if (game == null) continue;
                int same = 0;
                int from = -1;
                for (int k = 0; k < 17; k++) {
                    int n = 0;
                    while (ptr[k] != 0 && n < 32 && staticByte(ptr[k] + n) == (game[n] & 255)) n++;
                    if (n > same) {
                        same = n;
                        from = k;
                    }
                }
                if (same < 4) continue;
                /* The length stands next to it as a number. */
                int len = 0;
                for (int i = 2; i < 34 && len == 0; i++) {
                    int q = p + ((i & 1) == 0 ? i / 2 : -(i / 2)) * 4;
                    if (q < 0 || q + 4 > s.b.length) continue;
                    long n = TrainerPe.u32(s.b, q);
                    /* Half of a 64-bit address is no length. */
                    if (x64 && (q & ~7) + 8 <= s.b.length && section(TrainerPe.i64(s.b, q & ~7)) != null) continue;
                    if (n >= 1 && n <= same) len = (int) n;
                }
                if (len == 0) continue;
                int best = -1;
                for (int k = 0; k < 17; k++) {
                    if (k == from || ptr[k] == 0 || text(null, ptr[k], 120) != null) continue;
                    if (best < 0 || Math.abs(k - from) < Math.abs(best - from)) best = k;
                }
                byte[] b = best < 0 ? null : bytes(null, ptr[best], len);
                if (b == null) continue;
                more.write(id, new Path(va), Arrays.copyOf(game, len));
                more.write(id, new Path(va), b);
                for (int i = 2; i < 18; i++) {
                    int k = 8 + ((i & 1) == 0 ? -(i / 2) : i / 2);
                    String t = ptr[k] == 0 ? null : text(null, ptr[k], 120);
                    if (t == null || TrainerFinds.label(t) == null) continue;
                    more.text(id, t);
                    break;
                }
                id++;
            }
        }
        int had = job.result.features.size();
        if (id > 1) more.finish(named);
        /* Lines that were already found by following the code. */
        Set<String> lines = new HashSet<>();
        List<TrainerReader.Feature> f = job.result.features;
        for (int i = 0; i < f.size(); i++) {
            String key = f.get(i).lines.toString();
            if (!f.get(i).lines.isEmpty() && !lines.add(key) && i >= had) f.remove(i--);
        }
    }
}
