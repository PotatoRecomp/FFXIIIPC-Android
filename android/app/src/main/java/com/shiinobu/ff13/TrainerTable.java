package com.shiinobu.ff13;

import com.shiinobu.ff13.TrainerExpr.Missing;
import com.shiinobu.ff13.TrainerPlan.Path;
import com.shiinobu.ff13.TrainerPlan.Unsupported;
import com.shiinobu.ff13.TrainerPlan.Writes;
import com.shiinobu.ff13.TrainerXml.Node;
import java.io.IOException;
import java.nio.charset.Charset;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Reads the entries of a Cheat Engine table and turns them into features.
 *
 * The entries depend on each other. Typical tables have a script that only makes room for some numbers, a script that hooks
 * the game and looks at these numbers, and small entries that set one of them to 1. Only the last ones are cheats for a
 * player; the scripts behind them become hidden features that the others need.
 */
final class TrainerTable {
    private static final int MAX_RECORDS = 60000;
    private static final int MAX_SCRIPTS = 1000;
    /** Parts of a table that hold no cheats: windows, attached files, notes. They can be many megabytes. */
    private static final Set<String> SKIP = new HashSet<>(Arrays.asList("forms", "files", "structures", "comments",
            "disassemblercomments", "cheatcodes", "signature", "trainerform"));
    private static final Pattern TAG = Pattern.compile("^\\[[^\\]]*(ASM|LUA)[^\\]]*\\]\\s*", Pattern.CASE_INSENSITIVE);
    private static final Pattern WATCH_ONLY = Pattern.compile("base\\s*(address|pointer)", Pattern.CASE_INSENSITIVE);
    private static final Pattern LUA_SCRIPT = Pattern.compile("autoAssemble\\s*\\(\\s*\\[(=*)\\[(.*?)\\]\\1\\]", Pattern.DOTALL);
    private static final Pattern LUA_WRITE = Pattern.compile("\\b(write(Integer|SmallInteger|Qword|Float|Double|String|Bytes|"
            + "Region\\w*)|autoAssemble)\\s*\\(");
    private static final Pattern FUNCTION = Pattern.compile("function\\s+([A-Za-z_][\\w.:]*)");

    private static final class Record {
        Node node;
        Record parent;
        String name;
        String type;
        String script;
        Path path;
        boolean open;
        TrainerScript.Patch patch;
        String reason;
        Draft draft;
    }

    /** A feature on its way into the result. */
    private static final class Draft {
        String name;
        String note = "";
        List<String> lines;
        boolean hidden;
        final Set<Draft> needs = new LinkedHashSet<>();
    }

    private final TrainerReader.Job job;
    private final TrainerImage img;
    private final TrainerScript.Shared shared;
    private final List<Record> records = new ArrayList<>();
    private final List<Record> scripts = new ArrayList<>();
    private final List<Draft> drafts = new ArrayList<>();
    /** Entries that only show a number, and entries that cannot be used, by reason. */
    private final List<String> byHand = new ArrayList<>();
    private final Map<String, List<String>> failed = new LinkedHashMap<>();
    /** Names whose owners were asked for while an address was worked out. */
    private final Set<Integer> asked = new HashSet<>();

    private TrainerTable(TrainerReader.Job job) {
        this.job = job;
        this.img = job.game;
        this.shared = new TrainerScript.Shared(job.game, job.caves);
    }

    static void read(byte[] xml, TrainerReader.Job job) throws IOException {
        Node root = TrainerXml.parse(xml, SKIP);
        Node table = root.child("CheatTable");
        if (table == null) throw new IOException("this is no Cheat Engine table");
        new TrainerTable(job).read(table);
    }

    private final TrainerExpr.Names names = new TrainerExpr.Names() {
        @Override
        public Long find(String name) {
            String low = name.toLowerCase(Locale.ROOT);
            Long v = shared.symbols.get(low);
            Integer from = shared.owner.get(low);
            if (v != null && from != null && from >= 0) asked.add(from);
            return v;
        }
    };

    private void read(Node table) throws IOException {
        symbols(table.child("UserdefinedSymbols"));
        Node entries = table.child("CheatEntries");
        if (entries != null) flatten(entries, null);
        lua(table.get("LuaScript"));
        compile();
        for (Record r : records) {
            if (r.script != null) script(r);
            else value(r);
        }
        publish();
    }

    /** Fixed names the author gave to addresses by hand. */
    private void symbols(Node list) throws IOException {
        if (list == null) return;
        for (Node n : list.children) {
            try {
                Path p = TrainerExpr.parse(n.get("Address"), img, names);
                if (!p.fixed() || n.get("Name").isEmpty()) continue;
                shared.symbols.put(n.get("Name").toLowerCase(Locale.ROOT), p.base);
                shared.owner.put(n.get("Name").toLowerCase(Locale.ROOT), -1);
            } catch (Unsupported | Missing e) {
                continue;
            }
        }
    }

    private void flatten(Node list, Record parent) {
        for (Node n : list.children) {
            if (records.size() >= MAX_RECORDS) return;
            if (!n.name.equalsIgnoreCase("CheatEntry")) continue;
            Record r = new Record();
            r.node = n;
            r.parent = parent;
            String d = n.get("Description");
            if (d.length() > 1 && d.startsWith("\"") && d.endsWith("\"")) d = d.substring(1, d.length() - 1);
            r.name = TrainerPlan.clean(TAG.matcher(d.trim()).replaceFirst(""), 80);
            r.type = n.get("VariableType").toLowerCase(Locale.ROOT);
            Node s = n.child("AssemblerScript");
            if (s != null && (r.type.equals("auto assembler script") || r.type.isEmpty())) {
                r.script = s.text;
                if (scripts.size() < MAX_SCRIPTS) scripts.add(r);
                else r.reason = "The table has too many scripts.";
            }
            records.add(r);
            Node more = n.child("CheatEntries");
            if (more != null) flatten(more, r);
        }
    }

    /** Scripts that the table's Lua program would switch on can be read as long as they are written out in full. */
    private void lua(String text) {
        if (text.isEmpty()) return;
        Matcher m = LUA_SCRIPT.matcher(text);
        boolean any = false;
        while (m.find() && scripts.size() < MAX_SCRIPTS) {
            Record r = new Record();
            String before = text.substring(Math.max(0, m.start() - 4000), m.start());
            Matcher f = FUNCTION.matcher(before);
            String in = null;
            while (f.find()) in = f.group(1);
            r.name = in == null ? "Script in the table's Lua program" : "Script in Lua: " + in;
            r.type = "auto assembler script";
            r.script = m.group(2);
            records.add(r);
            scripts.add(r);
            any = true;
        }
        if (!any && LUA_WRITE.matcher(text).find()) {
            fail("The table has a Lua program of its own, a language of Cheat Engine that is not run here.", "Lua program of the table");
        }
    }

    /** Scripts may use names that a later one sets, so the open ones are tried again as long as there is progress. */
    private void compile() throws IOException {
        for (Record r : scripts) TrainerScript.collect(r.script, shared.sigs);
        img.scan(shared.sigs.values());
        for (Record r : scripts) r.open = true;
        boolean progress = true;
        while (progress) {
            progress = false;
            for (int i = 0; i < scripts.size(); i++) {
                Record r = scripts.get(i);
                if (!r.open) continue;
                if (job.late()) {
                    r.open = false;
                    r.reason = "Reading the table took too long, this part was left out.";
                    continue;
                }
                try {
                    r.patch = TrainerScript.compile(r.script, i, shared);
                    TrainerScript.publish(r.patch, i, shared);
                    r.open = false;
                    r.reason = null;
                    progress = true;
                } catch (Unsupported e) {
                    r.open = false;
                    r.reason = e.getMessage();
                } catch (Missing e) {
                    r.reason = "It needs the name \"" + TrainerPlan.clean(e.name, 40) + "\", which no readable script of the table sets.";
                }
            }
        }
    }

    private Draft draft(Record r) {
        if (r.draft != null) return r.draft;
        Draft d = new Draft();
        r.draft = d;
        d.name = r.name.isEmpty() ? "Script" : r.name;
        d.lines = r.patch.lines;
        d.hidden = !r.patch.effect;
        for (int i : r.patch.needs) if (scripts.get(i).patch != null) d.needs.add(draft(scripts.get(i)));
        return d;
    }

    private void script(Record r) {
        if (r.patch == null) {
            fail(r.reason == null ? "It cannot be translated." : r.reason, full(r, null));
            return;
        }
        Draft d = draft(r);
        d.name = full(r, null);
        drafts.add(d);
    }

    private void fail(String reason, String name) {
        List<String> l = failed.get(reason);
        if (l == null) failed.put(reason, l = new ArrayList<>());
        l.add(name);
    }

    /** The name alone is on the screen of the player, without the tree it had in Cheat Engine. */
    private String full(Record r, String more) {
        String n = r.name;
        while (n.endsWith("?")) n = n.substring(0, n.length() - 1).trim();
        if (n.isEmpty()) n = r.script != null ? "Script" : "Value";
        Record g = r.parent;
        while (g != null && (g.script != null || g.name.isEmpty())) g = g.parent;
        if (g != null && !n.toLowerCase(Locale.ROOT).contains(g.name.toLowerCase(Locale.ROOT)) && (n.length() < 14 || twice(r))) {
            n = g.name + ": " + n;
        }
        return TrainerPlan.clean(more == null ? n : n + ": " + more, 80);
    }

    private Set<String> doubles;

    private boolean twice(Record r) {
        if (doubles == null) {
            doubles = new HashSet<>();
            Set<String> seen = new HashSet<>();
            for (Record o : records) if (!seen.add(o.name)) doubles.add(o.name);
        }
        return doubles.contains(r.name);
    }

    /** Address of an entry: its own text, relative to its parent when it begins with a sign, then the pointer steps. */
    private Path path(Record r) throws Unsupported, Missing, IOException {
        if (r.path != null) return r.path;
        String a = r.node.get("Address");
        if (a.isEmpty()) return null;
        Path p = TrainerExpr.parse(a, img, names);
        if (a.startsWith("+") || a.startsWith("-")) {
            Record up = r.parent;
            while (up != null && (up.node == null || up.node.get("Address").isEmpty() || up.node.get("Address").equals("0"))) up = up.parent;
            if (up != null) {
                Path base = path(up);
                if (base == null || !p.fixed()) throw new Unsupported("Its address cannot be understood.");
                p = base.plus((int) p.base);
            }
        }
        Node offs = r.node.child("Offsets");
        /* The file lists the steps from the last one to the first one. */
        for (int i = offs == null ? -1 : offs.children.size() - 1; i >= 0; i--) {
            Node o = offs.children.get(i);
            if (!o.name.equalsIgnoreCase("Offset")) continue;
            Path step = TrainerExpr.parse(o.text.trim().isEmpty() ? "0" : o.text, img, names);
            if (!step.fixed()) throw new Unsupported("Its address cannot be understood.");
            p = p.follow().plus((int) step.base);
        }
        r.path = p;
        return p;
    }

    /** Scripts that look at a number in a cave: those that make it, and those whose code asks for it. */
    private void users(long va, Draft d) {
        for (Record s : scripts) {
            if (s.patch == null) continue;
            boolean makes = false;
            for (Map.Entry<Long, byte[]> e : s.patch.memory.entrySet()) {
                makes |= va >= e.getKey() && va < e.getKey() + e.getValue().length;
            }
            if (makes || s.patch.touched.contains(va)) d.needs.add(draft(s));
        }
    }

    private void value(Record r) throws IOException {
        if (r.node == null || r.type.isEmpty() || r.node.get("Address").isEmpty()) return;
        if (r.node.get("GroupHeader").equals("1") && r.node.get("Address").equals("0")) return;
        if (job.late()) return;
        asked.clear();
        try {
            /* What a number should be: a switch of a script, the value saved with the table, or the value of a hotkey. */
            List<String[]> wanted = new ArrayList<>();
            Path p = null;
            String reason = null;
            try {
                p = path(r);
            } catch (Missing e) {
                reason = "It needs a name that no readable script of the table sets.";
            } catch (Unsupported e) {
                reason = e.getMessage();
            }
            boolean cave = p != null && job.caves.contains(p.base);
            boolean flag = false;
            if (cave && p.fixed()) {
                Long on = null;
                for (Record s : scripts) {
                    if (s.patch != null && s.patch.switches.containsKey(p.base)) on = s.patch.switches.get(p.base);
                }
                if (on != null) {
                    flag = true;
                    if (WATCH_ONLY.matcher(r.name).find()) return;
                    byte[] now = TrainerWatch.at(shared.memory, p.base, 4);
                    long first = now == null || now.length < 4 ? 0 : TrainerPe.u32(now, 0);
                    for (String line : r.node.get("DropDownList").split("[\r\n]+")) {
                        int c = line.indexOf(':');
                        if (c < 1 || line.toLowerCase(Locale.ROOT).startsWith("0:n") || wanted.size() >= 12) continue;
                        try {
                            if (Long.parseLong(line.substring(0, c).trim()) == first) continue;
                        } catch (NumberFormatException e) {
                            continue;
                        }
                        wanted.add(new String[] {line.substring(0, c).trim(), "once", line.substring(c + 1).trim()});
                    }
                    if (wanted.size() == 1) wanted.get(0)[2] = null;
                    if (wanted.isEmpty()) wanted.add(new String[] {String.valueOf(on), "once", null});
                }
            }
            if (!flag) {
                Node last = r.node.child("LastState");
                String v = last == null ? null : last.attributes.get("Value");
                if (v != null && !v.trim().isEmpty() && !v.trim().startsWith("??")) wanted.add(new String[] {v, "hold", null});
                Node keys = r.node.child("Hotkeys");
                for (Node k : keys == null ? new ArrayList<Node>() : keys.children) {
                    if (!k.get("Action").equals("Set Value") || k.get("Value").isEmpty() || wanted.size() >= 12) continue;
                    String about = k.get("Description");
                    wanted.add(new String[] {k.get("Value"), "once", about.isEmpty() || about.equals(r.name) ? null : about});
                }
            }
            if (wanted.isEmpty()) {
                byHand.add(r.name);
                return;
            }
            if (reason != null) {
                fail(reason, full(r, null));
                return;
            }
            for (String[] w : wanted) {
                Draft d = new Draft();
                String more = w[2] != null ? w[2] : flag ? null : TrainerPlan.clean(w[0], 24);
                d.name = full(r, more);
                d.lines = lines(r, p, w[0], w[1].equals("hold"));
                if (cave) users(p.base, d);
                for (int i : asked) if (scripts.get(i).patch != null) d.needs.add(draft(scripts.get(i)));
                if (!flag && w[1].equals("hold")) d.note = "Keeps the value that was saved in the table.";
                drafts.add(d);
            }
        } catch (Unsupported e) {
            fail(e.getMessage(), full(r, null));
        }
    }

    private List<String> lines(Record r, Path p, String text, boolean hold) throws Unsupported, IOException {
        List<String> out = new ArrayList<>();
        byte[] mask = null;
        byte[] v = bytes(r, text.trim());
        if (r.type.equals("array of byte")) {
            TrainerImage.Sig s = v == null ? TrainerScript.pattern(text) : null;
            if (s != null) {
                v = s.value;
                mask = s.mask;
            }
        }
        if (v == null || v.length == 0) throw new Unsupported("The table gives it a value that is worked out while Cheat Engine runs.");
        /* Bytes written as "??" stay as they are: the value falls into parts. */
        int i = 0;
        while (i < v.length) {
            if (mask != null && mask[i] != -1) {
                if (mask[i] != 0) throw new Unsupported("It changes half bytes, which is not possible here.");
                i++;
                continue;
            }
            int e = i;
            while (e < v.length && (mask == null || mask[e] == -1)) e++;
            put(p.plus(i), Arrays.copyOfRange(v, i, e), hold, out);
            i = e;
        }
        if (out.isEmpty()) throw new Unsupported("The game has this value already.");
        return out;
    }

    private void put(Path p, byte[] b, boolean hold, List<String> out) throws Unsupported, IOException {
        boolean cave = job.caves.contains(p.base);
        if (!p.fixed()) {
            if (!cave && (!img.contains(p.base, 4) || img.isCode(p.base, 4))) throw new Unsupported(TrainerPlan.outside(p.base));
            out.add(TrainerPlan.data(hold, p, b));
            return;
        }
        if (cave) {
            out.add(TrainerPlan.data(hold, p, b));
            return;
        }
        if (!img.contains(p.base, b.length)) throw new Unsupported(TrainerPlan.outside(p.base));
        Writes code = new Writes();
        Writes copies = new Writes();
        if (img.isCode(p.base, b.length)) {
            TrainerScript.whole(img, p.base, b, code);
        } else if (img.isConstant(p.base, b.length)) {
            TrainerConst.redirect(img, job.caves, p.base, b, 0, code, copies);
        } else {
            out.add(TrainerPlan.data(hold, p, b));
            return;
        }
        for (int i = 0; i < copies.at.size(); i++) out.add(TrainerPlan.cave(copies.at.get(i), copies.bytes.get(i)));
        code = code.flat();
        for (int i = 0; i < code.at.size(); i++) TrainerPlan.write(out, img, code.at.get(i), code.bytes.get(i), hold);
    }

    /** The value as the game stores it, null when it is no plain number or text. */
    private static byte[] bytes(Record r, String text) throws Unsupported {
        boolean hex = r.node.get("ShowAsHex").equals("1");
        String type = r.type;
        boolean turned = false;
        if (type.equals("custom")) {
            String c = r.node.get("CustomType").toLowerCase(Locale.ROOT);
            turned = c.endsWith(" big endian");
            if (c.equals("2 byte big endian")) type = "2 bytes";
            else if (c.equals("4 byte big endian")) type = "4 bytes";
            else if (c.equals("float big endian")) type = "float";
            else throw new Unsupported("It has a kind of number that only this table knows: \"" + TrainerPlan.clean(c, 40) + "\".");
        }
        try {
            byte[] b;
            switch (type) {
                case "byte": b = TrainerPlan.le(whole(text, hex), 1); break;
                case "2 bytes": b = TrainerPlan.le(whole(text, hex), 2); break;
                case "4 bytes": b = TrainerPlan.le(whole(text, hex), 4); break;
                case "8 bytes": b = TrainerPlan.le(whole(text, hex), 8); break;
                case "float":
                    b = TrainerPlan.le(hex ? whole(text, true) : Float.floatToRawIntBits(Float.parseFloat(real(text))), 4);
                    break;
                case "double":
                    b = TrainerPlan.le(hex ? whole(text, true) : Double.doubleToRawLongBits(Double.parseDouble(real(text))), 8);
                    break;
                case "string": {
                    boolean wide = r.node.get("Unicode").equals("1");
                    String s = r.node.get("ZeroTerminate").equals("0") ? text : text + "\0";
                    b = s.length() > 1000 ? null : s.getBytes(Charset.forName(wide ? "UTF-16LE" : "UTF-8"));
                    break;
                }
                case "array of byte": return null;
                case "binary": throw new Unsupported("It changes single bits, which is not possible here.");
                default: throw new Unsupported("It has a kind of number that is not known here: \"" + TrainerPlan.clean(r.type, 40) + "\".");
            }
            for (int i = 0; turned && b != null && i < b.length / 2; i++) {
                byte t = b[i];
                b[i] = b[b.length - 1 - i];
                b[b.length - 1 - i] = t;
            }
            return b;
        } catch (NumberFormatException e) {
            return null;
        }
    }

    private static String real(String s) {
        String t = s.trim().replace(',', '.');
        if (!t.matches("[-+]?[0-9]*\\.?[0-9]*([eE][-+]?[0-9]+)?")) throw new NumberFormatException();
        return t;
    }

    private static long whole(String s, boolean hex) {
        String t = s.trim();
        boolean minus = t.startsWith("-");
        if (minus) t = t.substring(1).trim();
        if (t.startsWith("0x") || t.startsWith("0X") || t.startsWith("$")) {
            hex = true;
            t = t.substring(t.charAt(0) == '$' ? 1 : 2);
        }
        if (t.isEmpty() || t.startsWith("-") || t.startsWith("+")) throw new NumberFormatException();
        long v = hex ? Long.parseUnsignedLong(t, 16) : Long.parseUnsignedLong(t);
        return minus ? -v : v;
    }

    /** Puts each feature behind the hidden ones it needs. Helpers that nobody needs are left out. */
    private void publish() {
        Map<Draft, Integer> index = new LinkedHashMap<>();
        for (Draft d : drafts) if (!d.hidden && !d.lines.isEmpty()) add(d, index, 0);
        for (Map.Entry<String, List<String>> e : failed.entrySet()) {
            List<String> l = e.getValue();
            /* Scripts are few and each is a cheat of its own. Long lists come from values and get one line. */
            if (l.size() <= 8) for (String n : l) job.add(n, null, e.getKey());
            else job.add(l.size() + " entries (" + some(l) + ")", null, e.getKey());
        }
        if (!byHand.isEmpty()) {
            job.add(byHand.size() + " values to look at or edit by hand", null, "The table gives them no fixed value, so there is nothing "
                    + "to switch on: " + some(byHand) + ".");
        }
    }

    private static String some(List<String> l) {
        StringBuilder sb = new StringBuilder();
        Set<String> seen = new HashSet<>();
        for (String s : l) {
            if (s.isEmpty() || !seen.add(s)) continue;
            if (seen.size() > 4) return sb.append(", ...").toString();
            sb.append(sb.length() > 0 ? ", " : "").append(TrainerPlan.clean(s, 28));
        }
        return sb.toString();
    }

    private int add(Draft d, Map<Draft, Integer> index, int depth) {
        Integer known = index.get(d);
        if (known != null) return known;
        List<Integer> needs = new ArrayList<>();
        if (depth < 32) for (Draft n : d.needs) if (n != d) needs.add(add(n, index, depth + 1));
        known = index.get(d);
        if (known != null) return known;
        if (job.full()) return -1;
        List<String> lines = new ArrayList<>();
        for (int n : needs) if (n >= 0) lines.add("needs\t@\t@" + n);
        lines.addAll(d.lines);
        TrainerReader.Feature f = job.add(d.name, lines, needs.contains(-1) ? "The table has too many cheats, this one is not complete." : d.note);
        f.hidden = d.hidden;
        f.supported = !needs.contains(-1);
        index.put(d, job.result.features.size() - 1);
        return job.result.features.size() - 1;
    }
}
