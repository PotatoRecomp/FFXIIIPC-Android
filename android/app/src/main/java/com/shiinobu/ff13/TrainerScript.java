package com.shiinobu.ff13;

import com.shiinobu.ff13.TrainerExpr.Missing;
import com.shiinobu.ff13.TrainerImage.Sig;
import com.shiinobu.ff13.TrainerPlan.Path;
import com.shiinobu.ff13.TrainerPlan.Unsupported;
import com.shiinobu.ff13.TrainerPlan.Writes;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;

/**
 * Translates the [ENABLE] part of one Auto Assembler script into bytes. The [DISABLE] part is not needed: the original
 * bytes come from the game program itself and are put back by the engine.
 *
 * What a script does while the game runs is only assembled here, never executed. A line that is not understood makes the
 * whole script unsupported, because half a patch crashes the game.
 */
final class TrainerScript {
    private static final int MAX_LINES = 20000;
    private static final int MAX_ALLOC = 1 << 16;
    /** What the scripts of one table share. */
    static final class Shared {
        final TrainerImage img;
        final TrainerPlan.Caves caves;
        /** Names that scripts gave to the whole table, in lower case, with the script they come from. */
        final Map<String, Long> symbols = new HashMap<>();
        final Map<String, Integer> owner = new HashMap<>();
        final Map<String, Long> global = new HashMap<>();
        final Map<String, Sig> sigs = new HashMap<>();
        /** What the caves hold at the start, to know which way a switch stands. */
        final TreeMap<Long, byte[]> memory = new TreeMap<>();

        Shared(TrainerImage img, TrainerPlan.Caves caves) {
            this.img = img;
            this.caves = caves;
        }
    }

    /** One translated script. */
    static final class Patch {
        final List<String> lines = new ArrayList<>();
        /** Scripts whose names it uses. */
        final Set<Integer> needs = new HashSet<>();
        /** Every address of the caves that appears in its bytes. */
        final Set<Long> touched = new HashSet<>();
        final Map<String, Long> global = new HashMap<>();
        /** Address of a switch and the value that turns it on. */
        final Map<Long, Long> switches = new LinkedHashMap<>();
        final Map<String, Long> registered = new LinkedHashMap<>();
        /** What its memory holds at the start. */
        final Map<Long, byte[]> memory = new HashMap<>();
        /** It changes the game even with all its switches off. */
        boolean effect;
    }

    private static final class Alloc {
        long at;
        long size;
        /** End of the part that is really used. */
        long used;
    }

    private static final class Item {
        String text;
        int line;
        boolean position;
        long at;
        int length;
    }

    private final Shared shared;
    private final TrainerPlan.Caves caves;
    private final int index;
    private final List<String> source;
    private final Patch out = new Patch();
    private final Map<String, String> defines = new LinkedHashMap<>();
    private final Map<String, Long> scans = new HashMap<>();
    private final Map<String, Alloc> allocs = new LinkedHashMap<>();
    /** Labels in lower case: the line that places them, -1 while unknown. */
    private final Map<String, Integer> labelLine = new HashMap<>();
    private final Map<String, Long> labelAt = new HashMap<>();
    private final List<String> register = new ArrayList<>();
    private final List<Item> items = new ArrayList<>();
    /** What the first translation used of its memory. The second one takes no more than that. */
    private Map<String, Long> sizes;
    private final Map<Long, Long> viaAt = new HashMap<>();
    private int now;
    private String missing;

    private TrainerScript(Shared shared, int index, List<String> source, TrainerPlan.Caves caves, Map<String, Long> sizes) {
        this.shared = shared;
        this.index = index;
        this.source = source;
        this.caves = caves;
        this.sizes = sizes;
    }

    /** Adds all byte patterns of a script to the search list, so the game program is read only once for a table. */
    static void collect(String script, Map<String, Sig> sigs) {
        for (String l : stripped(enabled(script))) {
            String low = l.toLowerCase(Locale.ROOT);
            if (!low.startsWith("aobscan")) continue;
            Sig s = pattern(scanArgs(l));
            if (s == null || sigs.size() >= 2000) continue;
            String key = s.key();
            if (!sigs.containsKey(key)) sigs.put(key, s);
        }
    }

    static Patch compile(String script, int index, Shared shared) throws Unsupported, Missing, IOException {
        List<String> raw = enabled(script);
        refuse(raw);
        List<String> lines = stripped(raw);
        if (lines.size() > MAX_LINES) throw new Unsupported("The script is too long.");
        named(lines);
        /*
         * Scripts ask for 2048 bytes and use 60. The first translation keeps all of it free and measures, the second one
         * moves everything together, so a table with hundreds of scripts still fits.
         */
        TrainerPlan.Caves scratch = new TrainerPlan.Caves(0);
        TrainerPlan.Caves real = shared.caves;
        TrainerScript first = new TrainerScript(shared, index, lines, scratch, null);
        first.run();
        Map<String, Long> sizes = new HashMap<>();
        for (Map.Entry<String, Alloc> e : first.allocs.entrySet()) sizes.put(e.getKey(), e.getValue().used - e.getValue().at);
        long mark = real.next;
        TrainerScript second = new TrainerScript(shared, index, lines, real, sizes);
        boolean done = false;
        try {
            second.run();
            done = true;
        } finally {
            if (!done) real.next = mark;
        }
        second.original(stripped(part(script, 1)));
        return second.out;
    }

    private static List<String> enabled(String script) {
        return part(script, 2);
    }

    /** The lines without [ENABLE] (1) or [DISABLE] (2). Those before the markers belong to both, as in Cheat Engine. */
    private static List<String> part(String script, int without) {
        List<String> on = new ArrayList<>();
        int part = 0;
        for (String l : script.split("\r\n|\n|\r", -1)) {
            String t = l.trim();
            if (t.equalsIgnoreCase("[ENABLE]")) part = 1;
            else if (t.equalsIgnoreCase("[DISABLE]")) part = 2;
            else if (part != without) on.add(l);
        }
        return on;
    }

    private static void refuse(List<String> lines) throws Unsupported {
        for (String l : lines) {
            String t = l.trim().toLowerCase(Locale.ROOT);
            if (!t.startsWith("{$")) continue;
            if (t.startsWith("{$lua")) throw new Unsupported("It is written in Lua, a language of Cheat Engine that is not run here.");
            if (t.startsWith("{$c}") || t.startsWith("{$ccode") || t.startsWith("{$c ")) {
                throw new Unsupported("It contains C code, which only Cheat Engine can translate.");
            }
            if (t.startsWith("{$try") || t.startsWith("{$except")) {
                throw new Unsupported("It catches its own errors ({$try}), which is not possible here.");
            }
        }
    }

    /** Removes comments: "//", braces and C style. Braces may go over many lines. */
    private static List<String> stripped(List<String> lines) {
        List<String> out = new ArrayList<>();
        char in = 0;
        for (String l : lines) {
            StringBuilder sb = new StringBuilder();
            boolean quote = false;
            for (int i = 0; i < l.length(); i++) {
                char c = l.charAt(i);
                char next = i + 1 < l.length() ? l.charAt(i + 1) : 0;
                if (in != 0) {
                    if (in == '{' && c == '}') in = 0;
                    if (in == '*' && c == '*' && next == '/') {
                        in = 0;
                        i++;
                    }
                    continue;
                }
                if (c == '\'') quote = !quote;
                if (!quote && c == '/' && next == '/') break;
                if (!quote && (c == '{' || c == '/' && next == '*')) {
                    in = c == '{' ? '{' : '*';
                    sb.append(' ');
                    if (in == '*') i++;
                    continue;
                }
                sb.append(c == '\t' ? ' ' : c);
            }
            out.add(sb.toString().trim());
        }
        return out;
    }

    /** Gives "@@:" a name and turns "@f" and "@b" into the next and the last label. */
    private static void named(List<String> lines) {
        for (int i = 0; i < lines.size(); i++) if (lines.get(i).equals("@@:")) lines.set(i, "unnamed." + i + ".label:");
        String last = null;
        for (int i = 0; i < lines.size(); i++) {
            String l = lines.get(i);
            if (l.endsWith(":")) {
                last = l.substring(0, l.length() - 1);
                continue;
            }
            String low = l.toLowerCase(Locale.ROOT);
            if (low.endsWith("@b") && last != null) lines.set(i, l.substring(0, l.length() - 2) + last);
            if (!low.endsWith("@f")) continue;
            for (int k = i + 1; k < lines.size(); k++) {
                if (!lines.get(k).endsWith(":")) continue;
                lines.set(i, l.substring(0, l.length() - 2) + lines.get(k).substring(0, lines.get(k).length() - 1));
                break;
            }
        }
    }

    private static boolean word(char c) {
        return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '.' || c == '_' || c == '#' || c == '@'
                || c >= 128;
    }

    /** Replaces whole words outside of quotes, upper and lower case matter. */
    private String defined(String s) throws Unsupported {
        for (Map.Entry<String, String> d : defines.entrySet()) {
            String n = d.getKey();
            if (s.indexOf(n) < 0) continue;
            StringBuilder sb = new StringBuilder();
            char quote = 0;
            for (int i = 0; i < s.length();) {
                char c = s.charAt(i);
                if (quote != 0) {
                    if (c == quote) quote = 0;
                } else if (c == '\'' || c == '"') {
                    quote = c;
                } else if (word(c)) {
                    int e = i;
                    while (e < s.length() && word(s.charAt(e))) e++;
                    String w = s.substring(i, e);
                    sb.append(w.equals(n) ? d.getValue() : w);
                    i = e;
                    continue;
                }
                sb.append(c);
                i++;
            }
            s = sb.toString();
            if (s.length() > 4000) throw new Unsupported("The script has a line that is too long.");
        }
        return s;
    }

    private static String[] scanArgs(String line) {
        int a = line.indexOf('(');
        int e = line.lastIndexOf(')');
        return a < 0 || e < a ? new String[0] : line.substring(a + 1, e).split(",");
    }

    /** "89 4A ? 8B 4?" or "894A??8B", null when it is no pattern. */
    static Sig pattern(String[] args) {
        if (args.length < 2) return null;
        return pattern(args[args.length - 1]);
    }

    static Sig pattern(String text) {
        String t = text.replace("0x", "").replace("\"", " ").replace("'", " ").trim();
        List<Integer> v = new ArrayList<>();
        List<Integer> m = new ArrayList<>();
        for (String w : t.split("[\\s,]+")) {
            if (w.isEmpty()) continue;
            for (int i = 0; i < w.length(); i += 2) {
                String b = w.substring(i, Math.min(w.length(), i + 2));
                if (b.length() == 1) {
                    /* A lone hexadecimal digit is a byte below 16, any other lone character stands for a whole byte. */
                    int d = Character.digit(b.charAt(0), 16);
                    if (w.length() > 1) return null;
                    v.add(Math.max(d, 0));
                    m.add(d < 0 ? 0 : 255);
                    continue;
                }
                int hi = Character.digit(b.charAt(0), 16);
                int lo = Character.digit(b.charAt(1), 16);
                v.add(Math.max(hi, 0) << 4 | Math.max(lo, 0));
                m.add((hi < 0 ? 0 : 0xF0) | (lo < 0 ? 0 : 15));
                if (v.size() > 1024) return null;
            }
        }
        if (v.size() < 2) return null;
        byte[] value = new byte[v.size()];
        byte[] mask = new byte[v.size()];
        for (int i = 0; i < value.length; i++) {
            value[i] = (byte) (int) v.get(i);
            mask[i] = (byte) (int) m.get(i);
        }
        return new Sig(value, mask);
    }

    private void run() throws Unsupported, Missing, IOException {
        parse();
        for (String r : register) {
            String low = r.toLowerCase(Locale.ROOT);
            if (!allocs.containsKey(low) && !labelLine.containsKey(low) && !scans.containsKey(low) && !defines.containsKey(r)
                    && !shared.symbols.containsKey(low)) {
                throw new Unsupported("The script gives out a name that it never sets: \"" + TrainerPlan.clean(r, 40) + "\".");
            }
        }
        place();
        finish(emit());
    }

    /** Names in the order in which Cheat Engine knows them: own ones first, then those of other scripts. */
    private Long find(String name) throws Unsupported {
        String low = name.toLowerCase(Locale.ROOT);
        Alloc a = allocs.get(low);
        if (a != null) return a.at;
        Long v = scans.get(low);
        if (v != null) return v;
        if (labelLine.containsKey(low)) {
            v = labelAt.get(low);
            /* On the first pass a label further down gets any near address. Only the length counts then. */
            return v != null ? v : Long.valueOf(items.isEmpty() ? 0 : items.get(Math.min(now, items.size() - 1)).at);
        }
        v = shared.symbols.get(low);
        if (v != null) {
            int from = shared.owner.get(low);
            if (from >= 0 && from != index) out.needs.add(from);
            return v;
        }
        return TrainerExpr.module(name);
    }

    private final TrainerExpr.Names exprNames = new TrainerExpr.Names() {
        @Override
        public Long find(String name) throws Unsupported {
            return TrainerScript.this.find(name);
        }
    };

    private final TrainerAsm.Names asmNames = new TrainerAsm.Names() {
        @Override
        public Long find(String name) throws Unsupported {
            Long v = TrainerScript.this.find(name);
            if (v == null && TrainerAsm.hexNumber(name) < 0) missing = name;
            return v;
        }

        @Override
        public boolean later(String name) {
            Integer l = labelLine.get(name.toLowerCase(Locale.ROOT));
            return l != null && l > now;
        }
    };

    private void parse() throws Unsupported, Missing, IOException {
        for (int n = 0; n < source.size(); n++) {
            String l = source.get(n);
            if (l.isEmpty()) continue;
            int open = l.indexOf('(');
            String cmd = open > 0 ? l.substring(0, open).trim().toLowerCase(Locale.ROOT) : "";
            if (cmd.equals("registersymbol")) {
                for (String s : inside(l).split("[, ]+")) if (!s.isEmpty()) register.add(s);
                continue;
            }
            if (cmd.equals("unregistersymbol") || cmd.equals("dealloc") || cmd.equals("fullaccess")) continue;
            if (cmd.equals("define")) {
                String in = inside(l);
                int comma = in.indexOf(',');
                if (comma < 0) throw new Unsupported("The script has a line that is not complete: \"" + shown(l) + "\".");
                String value = defined(in.substring(comma + 1).trim());
                defines.put(in.substring(0, comma).trim(), value);
                continue;
            }
            if (cmd.startsWith("aobscan")) {
                scan(cmd, l);
                continue;
            }
            l = defined(l);
            switch (cmd) {
                case "alloc": case "allocnx": case "allocxo": case "globalalloc": case "sharedalloc":
                    alloc(cmd, l);
                    continue;
                case "label":
                    for (String s : inside(l).split("[, ]+")) {
                        if (!s.isEmpty()) labelLine.put(s.toLowerCase(Locale.ROOT), -1);
                    }
                    continue;
                case "assert":
                    check(l);
                    continue;
                case "createthread": case "createthreadandwait":
                    throw new Unsupported("It starts its own thread in the game, which is not possible here.");
                case "loadlibrary":
                    throw new Unsupported("It loads a Windows library into the game, which is not possible here.");
                case "loadbinary": case "include":
                    throw new Unsupported("It needs another file from the PC where it was made.");
                case "luacall":
                    throw new Unsupported("It is written in Lua, a language of Cheat Engine that is not run here.");
                case "kalloc":
                    throw new Unsupported("It needs the driver of Cheat Engine, which is not possible here.");
                default: break;
            }
            if (l.toLowerCase(Locale.ROOT).startsWith("struct ")) {
                throw new Unsupported("It uses \"struct\", which is not known here.");
            }
            Item i = new Item();
            i.text = l;
            i.line = n;
            i.position = l.endsWith(":");
            items.add(i);
        }
        /* Cheat Engine also takes labels that were never declared, as long as their name is no address. */
        for (int k = 0; k < items.size(); k++) {
            Item i = items.get(k);
            if (!i.position) continue;
            String name = i.text.substring(0, i.text.length() - 1).trim();
            String low = name.toLowerCase(Locale.ROOT);
            boolean known = labelLine.containsKey(low);
            if (known && labelLine.get(low) >= 0) {
                throw new Unsupported("The script places a label twice: \"" + shown(name) + "\".");
            }
            if (!known) {
                if (!simple(name) || TrainerAsm.hexNumber(name) >= 0 || allocs.containsKey(low) || scans.containsKey(low)
                        || shared.symbols.containsKey(low) || low.equals("$process") || low.endsWith(".exe") || low.endsWith(".dll")) {
                    continue;
                }
            }
            labelLine.put(low, k);
        }
        for (Map.Entry<String, Integer> e : labelLine.entrySet()) {
            if (e.getValue() < 0) throw new Unsupported("The script never places its label \"" + shown(e.getKey()) + "\".");
        }
    }

    private static boolean simple(String s) {
        for (int i = 0; i < s.length(); i++) if (!word(s.charAt(i)) || s.charAt(i) == '#') return false;
        return !s.isEmpty();
    }

    private static String shown(String s) {
        return TrainerPlan.clean(s, 60).replace('"', '\'');
    }

    private static String inside(String l) throws Unsupported {
        int a = l.indexOf('(');
        int e = l.lastIndexOf(')');
        if (e < a) throw new Unsupported("The script has a line that is not complete: \"" + shown(l) + "\".");
        return l.substring(a + 1, e);
    }

    private void alloc(String cmd, String l) throws Unsupported {
        String[] a = inside(l).split(",");
        String name = a[0].trim().toLowerCase(Locale.ROOT);
        long size = 4096;
        if (a.length > 1) {
            String s = a[1].trim();
            /* Sizes are decimal here, other than all numbers around them. */
            size = s.startsWith("$") || s.startsWith("0x") ? TrainerAsm.hexNumber(s) : -1;
            try {
                if (size < 0) size = Long.parseLong(s);
            } catch (NumberFormatException e) {
                throw new Unsupported("The script has a line that cannot be translated: \"" + shown(l) + "\".");
            }
        }
        if (name.isEmpty() || size <= 0 || size > MAX_ALLOC) throw new Unsupported("The script asks for too much memory.");
        if (allocs.containsKey(name)) throw new Unsupported("The script asks for memory with the same name twice.");
        boolean global = cmd.equals("globalalloc") || cmd.equals("sharedalloc");
        /* Another script of the table asked for this memory first. Its name is found like any other from there. */
        if (global && shared.global.containsKey(name)) return;
        Alloc x = new Alloc();
        x.size = sizes != null && sizes.containsKey(name) ? sizes.get(name) : size;
        x.at = caves.take(x.size);
        if (global) {
            out.global.put(name, x.at);
            register.add(a[0].trim());
        }
        allocs.put(name, x);
    }

    private void scan(String cmd, String l) throws Unsupported, Missing, IOException {
        String[] a = scanArgs(l);
        String name = a.length > 0 ? a[0].trim() : "";
        Sig s = pattern(a);
        int want = cmd.equals("aobscanmodule") ? 3 : cmd.equals("aobscanregion") ? 4 : 2;
        if (s == null || a.length < want) throw new Unsupported("The script has a byte pattern that cannot be read.");
        if (cmd.equals("aobscanmodule") && TrainerExpr.module(a[1].trim().replace("\"", "")) == null) {
            throw new Unsupported("It changes another program: \"" + shown(a[1]) + "\".");
        }
        Sig known = shared.sigs.get(s.key());
        if (known == null) {
            known = s;
            shared.sigs.put(s.key(), s);
        }
        if (known.count < 0) shared.img.scan(Arrays.asList(known));
        long from = 0;
        long to = Long.MAX_VALUE;
        if (cmd.equals("aobscanregion")) {
            from = TrainerExpr.parse(defined(a[1]), shared.img, exprNames).base;
            to = TrainerExpr.parse(defined(a[2]), shared.img, exprNames).base;
        }
        long hit = 0;
        int hits = 0;
        for (int i = 0; i < Math.min(known.count, TrainerImage.MAX_HITS); i++) {
            if (known.hits[i] < from || known.hits[i] >= to) continue;
            if (cmd.equals("aobscanex") && !shared.img.isCode(known.hits[i], 1)) continue;
            hit = known.hits[i];
            hits++;
        }
        if (hits == 0) throw new Unsupported("The game program does not contain the bytes it looks for. It may be for another version.");
        if (hits > 1 || known.count > TrainerImage.MAX_HITS) {
            throw new Unsupported("The bytes it looks for are in the game program more than once, so the right place is not certain.");
        }
        scans.put(name.toLowerCase(Locale.ROOT), hit);
    }

    /** assert(address, bytes): the script itself says what the original has to be. */
    private void check(String l) throws Unsupported, Missing, IOException {
        String in = inside(l);
        int comma = in.indexOf(',');
        Sig s = comma < 0 ? null : pattern(in.substring(comma + 1));
        if (s == null) return;
        Path p = TrainerExpr.parse(in.substring(0, comma), shared.img, exprNames);
        byte[] b = p.fixed() ? shared.img.read(p.base, s.value.length) : null;
        for (int i = 0; b != null && i < b.length; i++) {
            if ((b[i] & s.mask[i]) != s.value[i]) throw new Unsupported("It is made for another version of the game.");
        }
    }

    /** First pass: gives every line its address. Lengths never depend on addresses that are not known yet. */
    private void place() throws Unsupported, Missing, IOException {
        long at = -1;
        for (now = 0; now < items.size(); now++) {
            Item i = items.get(now);
            if (i.position) {
                String name = i.text.substring(0, i.text.length() - 1).trim();
                Integer label = labelLine.get(name.toLowerCase(Locale.ROOT));
                if (label != null && label == now) {
                    if (at < 0) throw new Unsupported("The script places a label before it says where to write.");
                    labelAt.put(name.toLowerCase(Locale.ROOT), at);
                } else {
                    Path p = TrainerExpr.parse(name, shared.img, exprNames);
                    at = p.fixed() ? p.base : dynamic(p);
                    if (p.via != 0) viaAt.put(at, p.via);
                }
                i.at = at;
                continue;
            }
            if (at < 0) throw new Unsupported("The script does not say where to write its first line.");
            i.at = at;
            i.length = bytes(i).length;
            at += i.length;
        }
    }

    /** Pointer paths of position lines. They get addresses above 32 bits, which no real address can have. */
    private final List<Path> paths = new ArrayList<>();

    private long dynamic(Path p) {
        paths.add(p);
        return (long) paths.size() << 40;
    }

    private Writes emit() throws Unsupported, Missing, IOException {
        Writes w = new Writes();
        for (now = 0; now < items.size(); now++) {
            Item i = items.get(now);
            if (i.position) continue;
            byte[] b = bytes(i);
            if (b.length != i.length) throw new Unsupported("The script cannot be translated: a line changed its length.");
            if (i.at >= 1L << 40) {
                Path p = paths.get((int) (i.at >> 40) - 1).plus(i.at & 0xFFFFFFFFFFL);
                if (!data(i.text)) throw new Unsupported("It changes code at an address that is only known while the game runs.");
                out.lines.add(TrainerPlan.data(false, p, b));
                out.effect = true;
                continue;
            }
            if (i.at >= TrainerPlan.CAVE_START && i.at < TrainerPlan.CAVE_END) {
                Alloc a = allocAt(i.at);
                if (a != null && i.at + b.length > a.at + a.size) {
                    throw new Unsupported("The script writes past the end of its own memory.");
                }
                if (a != null) a.used = Math.max(a.used, i.at + b.length);
            }
            w.put(i.at, b);
        }
        return w;
    }

    private Alloc allocAt(long va) {
        for (Alloc a : allocs.values()) if (va >= a.at && va < a.at + a.size) return a;
        return null;
    }

    private static boolean data(String l) {
        String low = l.toLowerCase(Locale.ROOT);
        return low.matches("d[bwdq] .*");
    }

    private byte[] bytes(Item i) throws Unsupported, Missing, IOException {
        String l = i.text;
        int sp = 0;
        while (sp < l.length() && l.charAt(sp) > ' ' && l.charAt(sp) != '(') sp++;
        String cmd = l.substring(0, sp).toLowerCase(Locale.ROOT);
        String rest = l.substring(sp).trim();
        missing = null;
        try {
            switch (cmd) {
                case "db": return numbers(i, rest, 1);
                case "dw": return numbers(i, rest, 2);
                case "dd": return numbers(i, rest, 4);
                case "dq": return numbers(i, rest, 8);
                case "resb": return zeros(rest, 1);
                case "resw": return zeros(rest, 2);
                case "resd": return zeros(rest, 4);
                case "resq": return zeros(rest, 8);
                case "align": {
                    String[] a = rest.split("[ ,]+");
                    long n = TrainerAsm.hexNumber(a[0]);
                    if (n < 1 || n > 4096) throw new Unsupported("The script has a line that cannot be translated: \"" + shown(l) + "\".");
                    byte[] b = new byte[(int) ((n - i.at % n) % n)];
                    if (a.length > 1) Arrays.fill(b, (byte) TrainerAsm.hexNumber(a[1]));
                    return b;
                }
                case "readmem": return copy(l);
                case "reassemble": return again(l, i.at);
                default: return TrainerAsm.assemble(l, i.at, asmNames);
            }
        } catch (Unsupported e) {
            if (missing != null) throw new Missing(missing);
            throw e;
        }
    }

    private byte[] zeros(String rest, int size) throws Unsupported {
        long n = TrainerAsm.hexNumber(rest);
        if (n < 1 || n > 4096) throw new Unsupported("The script asks for too much memory.");
        return new byte[(int) n * size];
    }

    private byte[] numbers(Item item, String rest, int size) throws Unsupported, IOException {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        int p = 0;
        int n = rest.length();
        while (p < n) {
            char c = rest.charAt(p);
            if (c <= ' ' || c == ',') {
                p++;
                continue;
            }
            int from = p;
            if (c == '\'' || c == '"') {
                int e = rest.indexOf(c, p + 1);
                if (e < 0) e = n;
                for (int k = p + 1; k < e; k++) {
                    b.write(rest.charAt(k));
                    if (size == 2) b.write(rest.charAt(k) >> 8);
                }
                p = e + 1;
                continue;
            }
            int depth = 0;
            while (p < n && (depth > 0 || rest.charAt(p) > ' ' && rest.charAt(p) != ',')) {
                if (rest.charAt(p) == '(') depth++;
                if (rest.charAt(p) == ')') depth--;
                p++;
            }
            String t = rest.substring(from, p);
            /* "(float) 1.5" has a blank in it. */
            while (t.endsWith(")") && p < n && rest.charAt(p) == ' ' && t.startsWith("(")) {
                while (p < n && rest.charAt(p) == ' ') p++;
                from = p;
                while (p < n && rest.charAt(p) > ' ' && rest.charAt(p) != ',') p++;
                t += rest.substring(from, p);
            }
            if (size == 1 && t.matches("\\?+|\\*+")) {
                byte[] was = item.at < 1L << 40 ? shared.img.read(item.at + b.size(), 1) : null;
                if (was == null) throw new Unsupported("The script keeps bytes that are only known while the game runs.");
                b.write(was[0]);
                continue;
            }
            if (size == 1 && (t.startsWith("+") || t.startsWith("-"))) {
                throw new Unsupported("The script adds to a value instead of setting it.");
            }
            long v = TrainerAsm.number(t, asmNames, new boolean[2]);
            for (int k = 0; k < size; k++) b.write((int) (v >> (8 * k)));
            if (b.size() > 1 << 16) throw new Unsupported("The script is too long.");
        }
        return b.toByteArray();
    }

    /** readmem(address, size): puts a copy of the original bytes here. */
    private byte[] copy(String l) throws Unsupported, Missing, IOException {
        String[] a = inside(l).split(",");
        Path p = TrainerExpr.parse(a[0], shared.img, exprNames);
        int n;
        try {
            n = a.length > 1 ? Integer.parseInt(a[1].trim()) : 0;
        } catch (NumberFormatException e) {
            n = 0;
        }
        if (n < 1 || n > 4096 || !p.fixed() || !shared.img.isConstant(p.base, n)) {
            throw new Unsupported("The script copies memory that is only known while the game runs.");
        }
        return shared.img.read(p.base, n);
    }

    /** reassemble(address): puts the original instruction here and corrects the distance of a jump. */
    private byte[] again(String l, long at) throws Unsupported, Missing, IOException {
        Path p = TrainerExpr.parse(inside(l), shared.img, exprNames);
        byte[] b = p.fixed() && shared.img.isCode(p.base, 16) ? shared.img.read(p.base, 16) : null;
        TrainerX86 x = new TrainerX86();
        if (b == null || !x.decode(b, 0, 16, false)) throw new Unsupported("The script copies code that is not part of the game program.");
        if (!x.jump) return Arrays.copyOf(b, x.length);
        long to = x.target(p.base);
        boolean call = x.isCall();
        if (!call && !x.conditional() && x.op != 0xE9 && x.op != 0xEB) throw new Unsupported("The script copies a loop, which cannot be moved.");
        byte[] head = x.conditional() ? new byte[] {0x0F, (byte) (0x80 | x.op & 15)} : new byte[] {(byte) (call ? 0xE8 : 0xE9)};
        byte[] r = Arrays.copyOf(head, head.length + 4);
        System.arraycopy(TrainerPlan.le(to - (at + r.length), 4), 0, r, head.length, 4);
        return r;
    }

    private void finish(Writes raw) throws Unsupported, IOException {
        Writes w = raw.flat();
        Writes code = new Writes();
        Writes copies = new Writes();
        final TreeMap<Long, byte[]> own = new TreeMap<>();
        for (int i = 0; i < w.at.size(); i++) {
            long va = w.at.get(i);
            byte[] b = w.bytes.get(i);
            if (va >= TrainerPlan.CAVE_START && va < TrainerPlan.CAVE_END) {
                own.put(va, b);
            } else if (shared.img.isCode(va, b.length)) {
                byte[] was = shared.img.read(va, b.length);
                if (Arrays.equals(was, b)) continue;
                whole(shared.img, va, b, code);
            } else if (shared.img.isConstant(va, b.length)) {
                Long via = viaAt.get(va);
                TrainerConst.redirect(shared.img, caves, va, b, via == null ? 0 : via, code, copies);
                out.effect = true;
            } else if (shared.img.contains(va, b.length)) {
                out.lines.add(TrainerPlan.data(false, new Path(va), b));
                out.effect = true;
            } else {
                throw new Unsupported(TrainerPlan.outside(va));
            }
        }
        code = code.flat();
        TrainerWatch watch = new TrainerWatch(shared.img, code, own, new TrainerWatch.Memory() {
            @Override
            public long value(long va, int size) {
                byte[] b = TrainerWatch.at(own, va, size);
                if (b == null) b = TrainerWatch.at(shared.memory, va, size);
                return b == null || b.length < size ? 0 : size == 1 ? b[0] & 255 : TrainerPe.u32(b, 0);
            }
        });
        out.effect |= watch.effect;
        out.switches.putAll(watch.switches);
        for (byte[] b : own.values()) TrainerWatch.touched(b, out.touched);
        for (byte[] b : code.bytes) TrainerWatch.touched(b, out.touched);
        for (int i = 0; i < code.at.size(); i++) TrainerPlan.write(out.lines, shared.img, code.at.get(i), code.bytes.get(i), false);
        /* The memory of the script gets one line per name, unwritten parts as zeros, so the engine knows how far it goes. */
        for (Alloc a : allocs.values()) {
            for (long t : out.touched) if (t >= a.at && t < a.at + a.size) a.used = Math.max(a.used, Math.min(t + 16, a.at + a.size));
            /* Memory that no byte of the script names is reached through a register. Then all of it may be in use. */
            if (a.used <= a.at) a.used = a.at + Math.min(a.size, 4096);
            byte[] b = new byte[(int) (a.used - a.at)];
            for (Map.Entry<Long, byte[]> e : own.entrySet()) {
                long off = e.getKey() - a.at;
                if (off >= 0 && off + e.getValue().length <= b.length) System.arraycopy(e.getValue(), 0, b, (int) off, e.getValue().length);
            }
            out.lines.add(TrainerPlan.cave(a.at, b));
            out.memory.put(a.at, b);
        }
        for (int i = 0; i < copies.at.size(); i++) out.lines.add(TrainerPlan.cave(copies.at.get(i), copies.bytes.get(i)));
        for (Map.Entry<Long, byte[]> e : own.entrySet()) {
            /* Memory of another script: it exists while that one is on, this one only changes it. */
            if (allocAt(e.getKey()) == null) out.lines.add(TrainerPlan.data(false, new Path(e.getKey()), e.getValue()));
        }
        for (String r : register) {
            Long v = find(r);
            if (v == null) continue;
            out.registered.put(r.toLowerCase(Locale.ROOT), v);
        }
    }

    /**
     * The [DISABLE] part holds the bytes that were there when the script was made. When most of them are not in this game
     * program, the script is for another version, and its fixed addresses point to the wrong places. Single differences
     * are slips of the author and do no harm, because the original bytes never come from the script.
     */
    private void original(List<String> lines) throws Unsupported, IOException {
        long at = -1;
        int same = 0;
        int all = 0;
        long where = 0;
        for (String l : lines) {
            if (l.isEmpty() || l.indexOf('(') > 0 && !data(l)) continue;
            l = defined(l);
            if (l.endsWith(":")) {
                try {
                    Path p = TrainerExpr.parse(l.substring(0, l.length() - 1), shared.img, exprNames);
                    at = p.fixed() ? p.base : -1;
                } catch (Missing | Unsupported e) {
                    at = -1;
                }
                continue;
            }
            if (at < 0 || !data(l) || !shared.img.isCode(at, 1)) {
                at = -1;
                continue;
            }
            Item i = new Item();
            i.text = l;
            i.at = at;
            byte[] want;
            try {
                want = bytes(i);
            } catch (Missing | Unsupported e) {
                at = -1;
                continue;
            }
            byte[] is = shared.img.read(at, want.length);
            for (int k = 0; is != null && k < is.length; k++) {
                all++;
                if (is[k] == want[k]) same++;
                else if (where == 0) where = at;
            }
            at += want.length;
        }
        if (all > 0 && same * 2 < all) {
            throw new Unsupported("It is made for another version of the game: the original code at " + TrainerPlan.hex8(where)
                    + " is different.");
        }
    }

    /**
     * The engine replaces whole instructions. A patch that begins or ends inside of one is made larger: in front with the
     * original bytes, behind with empty instructions when a jump makes that part unreachable, else with the original.
     */
    static void whole(TrainerImage img, long va, byte[] b, Writes code) throws IOException {
        long from = TrainerX86.startOf(img, va);
        if (from < 0 || from > va) from = va;
        TrainerX86 x = new TrainerX86();
        long to = from;
        while (to < va + b.length) {
            byte[] o = img.read(to, 16);
            if (o == null || !x.decode(o, 0, 16, false)) {
                to = va + b.length;
                break;
            }
            to += x.length;
        }
        byte[] all = img.read(from, (int) (to - from));
        if (all == null) {
            code.put(va, b);
            return;
        }
        System.arraycopy(b, 0, all, (int) (va - from), b.length);
        int p = (int) (va - from);
        int end = p + b.length;
        boolean jumped = false;
        while (p < end && x.decode(all, p, end, false)) {
            jumped = x.stops();
            p += x.length;
        }
        if (jumped && p == end) Arrays.fill(all, end, all.length, (byte) 0x90);
        code.put(from, all);
    }

    /** Names of a script become known to the whole table once it could be translated. */
    static void publish(Patch p, int index, Shared shared) {
        shared.memory.putAll(p.memory);
        shared.global.putAll(p.global);
        for (Map.Entry<String, Long> e : p.registered.entrySet()) {
            if (shared.symbols.containsKey(e.getKey())) continue;
            shared.symbols.put(e.getKey(), e.getValue());
            shared.owner.put(e.getKey(), index);
        }
    }
}
