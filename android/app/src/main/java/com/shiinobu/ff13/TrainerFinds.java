package com.shiinobu.ff13;

import com.shiinobu.ff13.TrainerImage.Sig;
import com.shiinobu.ff13.TrainerPlan.Path;
import com.shiinobu.ff13.TrainerPlan.Unsupported;
import com.shiinobu.ff13.TrainerPlan.Writes;
import java.io.IOException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;

/**
 * Collects the memory writes that were read out of a trainer program and decides which of them are proven.
 *
 * A write to the game's code only counts when the trainer shows that it knows this exact program: a byte pattern of it is
 * found once in the game, or it also carries the original bytes for the same place and they are right. Everything else is
 * listed as not supported. A wrong patch would crash the game, so there is no "probably".
 */
final class TrainerFinds {
    private static final int MAX_GROUPS = 4000;
    private static final int MAX_WRITES = 512;

    /** What one action of the trainer does. */
    private static final class Group {
        final Map<String, Path> where = new LinkedHashMap<>();
        final Map<String, byte[]> what = new LinkedHashMap<>();
        /** What it writes into memory that the trainer asked for, in order: first the code, then the numbers in it. */
        final Writes cave = new Writes();
        final Set<String> texts = new LinkedHashSet<>();
        /** A place where the bytes are not known. */
        Path vague;
        final Set<Long> vagueCaves = new HashSet<>();
        boolean thread;
    }

    private final TrainerReader.Job job;
    private final TrainerImage img;
    final Map<String, Sig> sigs = new LinkedHashMap<>();
    private final Map<Long, Group> groups = new LinkedHashMap<>();
    /** Original bytes the trainer carries: address to length. */
    private final TreeMap<Long, Integer> originals = new TreeMap<>();
    private final Set<Long> hits = new HashSet<>();
    private final Set<Long> searched = new HashSet<>();
    private final Set<Long> firsts = new HashSet<>();
    private final Set<Sig> searches = new LinkedHashSet<>();
    /** Memory the trainer asked for: address to size. */
    private final TreeMap<Long, Integer> regions = new TreeMap<>();
    private int unplaced;
    private final Map<String, String> labels = new HashMap<>();

    TrainerFinds(TrainerReader.Job job) {
        this.job = job;
        this.img = job.game;
    }

    /** Remembers a byte pattern. Patterns are searched together, so the answer comes with the next scan(). */
    Sig sig(byte[] value, byte[] mask) {
        if (value.length < 5 || value.length > 256) return null;
        Sig s = new Sig(value.clone(), mask.clone());
        if (s.fixedBytes() < 5) return null;
        Sig old = sigs.get(s.key());
        if (old != null) return old;
        if (sigs.size() >= 4096) return null;
        sigs.put(s.key(), s);
        return s;
    }

    void scan() throws IOException {
        img.scan(sigs.values());
    }

    /**
     * The place of a pattern the trainer uses, 0 when it is not certain. Plain bytes ("sure" is false) also turn up when a
     * program copies some, so alone they do not mean that it looks for something in the game.
     *
     * Searches in trainers take the first place that fits. When a pattern fits more often, this is followed only if other
     * patterns of the same trainer fit exactly once: they show that it is made for this very program.
     */
    long place(Sig s, boolean sure) {
        if (s != null && sure && s.count >= 0) searches.add(s);
        if (s == null || s.count < 1 || !img.isCode(s.hits[0], s.value.length)) return 0;
        if (s.unique()) {
            if (sure) searched.add(s.hits[0]);
        } else if (!sure || searched.size() < 3 || s.count > TrainerImage.MAX_HITS) {
            return 0;
        } else {
            firsts.add(s.hits[0]);
        }
        hits.add(s.hits[0]);
        return s.hits[0];
    }

    /** Only the last round of reading counts. The rounds before it work out addresses. */
    void restart() {
        groups.clear();
        originals.clear();
        unplaced = 0;
    }

    /** Memory in the game for the trainer's own code. */
    long region(int size) throws Unsupported {
        int n = Math.max(16, Math.min(size, 1 << 16));
        long at = job.caves.take(n);
        regions.put(at, n);
        return at;
    }

    private Group group(long id) {
        Group g = groups.get(id);
        if (g == null && groups.size() < MAX_GROUPS) groups.put(id, g = new Group());
        return g;
    }

    void text(long id, String s) {
        /* The same texts come by thousands of times, and telling a name from other texts is slow. */
        String n = labels.get(s);
        if (n == null) {
            n = label(s);
            if (labels.size() < 5000) labels.put(s, n == null ? "" : n);
        }
        Group g = n == null || n.isEmpty() ? null : group(id);
        if (g != null && g.texts.size() < 8) g.texts.add(n);
    }

    void thread(long id) {
        Group g = group(id);
        if (g != null) g.thread = true;
    }

    /** The trainer writes to an address that could not be worked out. */
    void lost() {
        unplaced++;
    }

    void write(long id, Path p, byte[] data) throws IOException {
        Group g = group(id);
        if (g == null || g.where.size() >= MAX_WRITES) return;
        if (p.fixed() && job.caves.contains(p.base)) {
            if (data == null) g.vagueCaves.add(p.base);
            else if (g.cave.at.size() < 2000) g.cave.put(p.base, data);
            return;
        }
        if (data != null && p.fixed() && img.isCode(p.base, data.length) && Arrays.equals(img.read(p.base, data.length), data)) {
            Integer n = originals.get(p.base);
            originals.put(p.base, Math.max(n == null ? 0 : n, data.length));
            return;
        }
        if (data == null) {
            g.vague = p;
            return;
        }
        String key = TrainerPlan.hex8(p.base) + "/" + p.offsets();
        byte[] old = g.what.get(key);
        /* Two values for the same place in one action are two steps of it. The first is the one that switches on. */
        if (old != null && !Arrays.equals(old, data)) return;
        g.where.put(key, p);
        g.what.put(key, data);
    }

    /** A name for a menu, or null for texts that name something else. */
    static String label(String s) {
        String n = TrainerPlan.clean(s, 120);
        if (n.length() > 100) return null;
        n = n.replaceAll("%[-0-9.]*[a-zA-Z]", " ").trim();
        n = n.replaceAll("(?i)^[\\[(<]?\\s*(f\\d{1,2}|(num(pad)?|numpad key|ctrl|alt|shift)\\s*[-+_ ]?\\s*[\\w.]{1,2}|\\d)\\s*[\\])>]?\\s*[-:=.)>]*\\s*(?=\\S{2})", "");
        n = n.replaceAll("(?i)\\s*[-\u2013\u2014:(\\[]*\\s*(ctrl|alt|shift)?\\s*\\+?\\s*(f\\d{1,2}|num(pad)?\\s*\\w|\\w)\\s*[)\\]]?\\s+(enable|on)\\s*/\\s*(disable|off)$", "");
        n = n.replaceAll("(?i)\\s*[-\u2013\u2014:(\\[]+\\s*(ctrl|alt|shift)?\\s*\\+?\\s*(f\\d{1,2}|num(pad)?\\s*\\w)\\s*[)\\]]?$", "");
        n = n.replaceAll("(?i)[\\s:=\\-\\[(<]*\\b(on|off|enabled?|disabled?|activated?|deactivated?|active|inactive)\\b[\\])>!.\\s]*$", "");
        n = n.replaceAll("(?i)^(enable|disable|activate|deactivate|toggle)\\s+", "").trim();
        int letters = 0;
        for (int i = 0; i < n.length(); i++) if (Character.isLetter(n.charAt(i))) letters++;
        String low = n.toLowerCase(Locale.ROOT);
        if (letters < 3 || letters * 3 < n.length() || low.matches(".*(\\.(exe|dll|wav|mp3|txt|ini|com)|https?:|www\\.|[\\\\/]).*")) return null;
        if (low.matches(".*(error|fail|cannot|could not|not found|privilege|process|module|kernel32|ntdll|user32|memory|invalid|"
                + "press |waiting|game (is )?(not )?(running|found)|trainer|version|made by|thanks|virtual|window|thread|exception).*")) return null;
        return n;
    }

    private static final class Out {
        Group group;
        String name;
        List<String> lines = new ArrayList<>();
        Set<String> keys = new HashSet<>();
        String reason;
        /** Memory of the trainer as this action leaves it. */
        final TreeMap<Long, byte[]> memory = new TreeMap<>();
        final Set<Long> touched = new HashSet<>();
        /** How often the same action was seen together with a single text. */
        final Map<String, Integer> names = new LinkedHashMap<>();
        boolean effect = true;
        int index = -1;
        boolean needed;
    }

    /** "named": the program carries the name of the game's process. */
    void finish(boolean named) throws IOException {
        List<Out> outs = new ArrayList<>();
        List<Group> onlyMemory = new ArrayList<>();
        Set<Set<String>> seen = new HashSet<>();
        for (Group g : groups.values()) {
            if (g.what.isEmpty() && g.vague == null) {
                if (!g.cave.at.isEmpty()) onlyMemory.add(g);
                continue;
            }
            Out o = new Out();
            o.group = g;
            if (g.what.isEmpty()) {
                g.where.put("?" + TrainerPlan.hex8(g.vague.base) + "/" + g.vague.offsets(), g.vague);
                o.keys.addAll(g.where.keySet());
            }
            for (Map.Entry<String, byte[]> e : g.what.entrySet()) o.keys.add(e.getKey() + "=" + TrainerPlan.hex(e.getValue()));
            if (!seen.add(o.keys)) {
                for (Out k : outs) if (k.keys.equals(o.keys)) vote(k.names, g);
                continue;
            }
            vote(o.names, g);
            outs.add(o);
        }
        drop(outs);
        for (Out o : outs) {
            if (job.late()) return;
            try {
                prove(o, named, onlyMemory);
            } catch (Unsupported e) {
                o.reason = e.getMessage();
            }
            String at = "";
            for (Path p : o.group.where.values()) {
                if (at.isEmpty()) at = (img.isCode(p.base, 1) ? "Patch at " : "Value at ") + TrainerPlan.hex8(p.base);
            }
            o.name = at;
            int most = 0;
            for (Map.Entry<String, Integer> e : o.names.entrySet()) {
                if (e.getValue() <= most) continue;
                most = e.getValue();
                o.name = e.getKey();
            }
        }
        List<Out> on = switches(outs, onlyMemory);
        Set<String> good = new HashSet<>();
        for (Out o : outs) {
            if (o.reason != null) continue;
            /* A hook that waits for a switch is no cheat by itself. */
            boolean hidden = !o.effect && o.needed;
            good.addAll(o.group.where.keySet());
            String note = o.name.contains(" at ") && !hidden ? "The trainer does not tell a name." : "";
            for (Path p : o.group.where.values()) {
                if (!firsts.contains(p.base) || note.contains("several")) continue;
                note = (note + " A byte pattern of it fits several places. The first one is taken, as the trainer does.").trim();
            }
            TrainerReader.Feature f = job.add(o.name, o.lines, note);
            f.hidden = hidden;
            o.index = job.result.features.indexOf(f);
        }
        for (Out o : on) {
            List<String> lines = new ArrayList<>();
            boolean all = true;
            for (Out b : outs) {
                if (!uses(b, o)) continue;
                all &= b.index >= 0;
                lines.add("needs\t@\t@" + b.index);
            }
            lines.addAll(o.lines);
            if (all) job.add(o.name, lines, o.name.contains(" at ") ? "The trainer does not tell a name." : "");
        }
        for (Out o : outs) {
            /* The same place on a way with less knowledge says nothing new. */
            boolean known = true;
            for (String k : o.group.where.keySet()) known &= good.contains(k.replace("?", ""));
            if (o.reason != null && !known) job.add(o.name, null, o.reason);
        }
    }

    /** On ways through the program that mix several actions, the texts do not tell which one belongs to which. */
    private static void vote(Map<String, Integer> names, Group g) {
        if (g.texts.size() != 1) return;
        String n = g.texts.iterator().next();
        Integer c = names.get(n);
        names.put(n, c == null ? 1 : c + 1);
    }

    private static boolean uses(Out base, Out one) {
        if (base.reason != null) return false;
        for (long a : one.group.cave.at) if (base.touched.contains(a)) return true;
        return false;
    }

    /** Actions that only set a number in the trainer's own memory switch on what the hooks there are waiting for. */
    private List<Out> switches(List<Out> outs, List<Group> groups) {
        List<Out> on = new ArrayList<>();
        Set<String> seen = new HashSet<>();
        for (Group g : groups) {
            Out o = new Out();
            o.group = g;
            StringBuilder key = new StringBuilder();
            boolean change = false;
            for (int i = 0; i < g.cave.at.size(); i++) {
                long va = g.cave.at.get(i);
                byte[] b = g.cave.bytes.get(i);
                byte[] was = null;
                for (Out k : outs) {
                    if (k.reason != null || !k.touched.contains(va)) continue;
                    was = TrainerWatch.at(k.memory, va, b.length);
                    if (was == null) was = new byte[0];
                    was = Arrays.copyOf(was, b.length);
                }
                if (was == null || b.length > 8) continue;
                /* Writing what is there from the start is how a switch goes off again. */
                change |= !Arrays.equals(was, b);
                String l = TrainerPlan.data(false, new Path(va), b);
                o.lines.add(l);
                key.append(l);
            }
            if (!change || !seen.add(key.toString())) continue;
            o.name = g.texts.size() == 1 ? g.texts.iterator().next() : "Switch at " + TrainerPlan.hex8(g.cave.at.get(0));
            for (Out k : outs) k.needed |= uses(k, o);
            on.add(o);
        }
        return on;
    }

    /** What is known about changes that could not be read, when nothing else tells the player about them. */
    void leftovers(boolean named) {
        int before = job.result.features.size();
        int wrong = 0;
        for (Sig s : searches) if (!s.unique() && !(s.count > 0 && firsts.contains(s.hits[0]))) wrong++;
        if (wrong > 0) {
            job.add(wrong == 1 ? "One more change" : wrong + " more changes", null, "The trainer looks for bytes that this game program "
                    + "does not have, or has in several places. It may be for another version.");
        }
        if (before > 0) return;
        if (!searched.isEmpty()) {
            job.add("Patch at " + TrainerPlan.hex8(Collections.min(searched)), null, "The trainer looks for this place in the game, but "
                    + "what it changes there is only worked out while it runs.");
        } else if (unplaced > 0 && named) {
            job.add("Changes of this trainer", null, "It changes memory of the game, but the addresses are only worked out while it runs.");
        }
    }

    /** An action that is nothing but several other ones together ("all on") would only be in the way. */
    private static void drop(List<Out> outs) {
        for (int i = outs.size() - 1; i >= 0; i--) {
            Set<String> rest = new HashSet<>(outs.get(i).keys);
            int parts = 0;
            for (int k = 0; k < outs.size(); k++) {
                Out o = outs.get(k);
                if (k == i || o.keys.size() >= outs.get(i).keys.size() || !outs.get(i).keys.containsAll(o.keys)) continue;
                rest.removeAll(o.keys);
                parts++;
            }
            if (parts > 1 && rest.isEmpty()) outs.remove(i);
        }
        /* What is left inside of a larger action is the beginning of it, seen on a way that ended early. */
        for (int i = outs.size() - 1; i >= 0; i--) {
            for (Out o : outs) {
                if (o == outs.get(i) || o.keys.size() <= outs.get(i).keys.size() || !o.keys.containsAll(outs.get(i).keys)) continue;
                outs.remove(i);
                break;
            }
        }
    }

    private boolean proven(Group g, long va, byte[] now) throws IOException {
        int len = now.length;
        Map.Entry<Long, Integer> e = originals.floorEntry(va);
        if (e != null && va < e.getKey() + e.getValue() && e.getValue() >= 2) return true;
        for (Sig s : sigs.values()) {
            if (s.count < 1) continue;
            long h = s.hits[0];
            /* Patterns sit on the changed place or a little in front of it. */
            if (hits.contains(h) && va >= h - 64 && va + len <= h + s.value.length + 128) return true;
        }
        /* A hook has to carry along the instructions it replaces, so its new code shows what the author saw there. */
        byte[] was = len < 5 || (now[0] & 255) != 0xE9 ? null : img.read(va, len);
        if (was == null) return false;
        for (byte[] c : g.cave.bytes) {
            for (int i = 0; i + len <= c.length; i++) {
                int k = 0;
                while (k < len && c[i + k] == was[k]) k++;
                if (k == len) return true;
            }
        }
        return false;
    }

    private void prove(final Out o, boolean named, List<Group> others) throws Unsupported, IOException {
        if (o.group.vague != null) throw new Unsupported("Some of the bytes it writes are only worked out while the trainer runs.");
        if (o.group.thread) throw new Unsupported("It starts its own thread in the game, which is not possible here.");
        Writes code = new Writes();
        Writes copies = new Writes();
        List<String> data = new ArrayList<>();
        for (Map.Entry<String, Path> e : o.group.where.entrySet()) {
            Path p = e.getValue();
            byte[] b = o.group.what.get(e.getKey());
            if (p.fixed() && img.isCode(p.base, b.length)) {
                if (!proven(o.group, p.base, b)) {
                    throw new Unsupported("Nothing in the trainer proves that it is made for this version of the game.");
                }
                TrainerScript.whole(img, p.base, b, code);
            } else if (!named) {
                throw new Unsupported("Nothing in the trainer proves that it is made for this game.");
            } else if (p.fixed() && img.isConstant(p.base, b.length)) {
                TrainerConst.redirect(img, job.caves, p.base, b, 0, code, copies);
            } else if (p.fixed() ? img.contains(p.base, b.length) : img.contains(p.base, 4) && !img.isCode(p.base, 4)) {
                data.add(TrainerPlan.data(true, p, b));
            } else {
                throw new Unsupported(TrainerPlan.outside(p.base));
            }
        }
        code = code.flat();
        memory(o, code, others);
        for (int i = 0; i < code.at.size(); i++) TrainerPlan.write(o.lines, img, code.at.get(i), code.bytes.get(i), true);
        for (Map.Entry<Long, byte[]> e : o.memory.entrySet()) o.lines.add(TrainerPlan.cave(e.getKey(), e.getValue()));
        for (int i = 0; i < copies.at.size(); i++) o.lines.add(TrainerPlan.cave(copies.at.get(i), copies.bytes.get(i)));
        o.lines.addAll(data);
        if (o.lines.isEmpty()) throw new Unsupported("It writes what the game already has there.");
        TrainerWatch w = new TrainerWatch(img, code, o.memory, new TrainerWatch.Memory() {
            @Override
            public long value(long va, int size) {
                byte[] b = TrainerWatch.at(o.memory, va, size);
                return b == null || b.length < size ? 0 : size == 1 ? b[0] & 255 : TrainerPe.u32(b, 0);
            }
        });
        o.effect = w.effect || !data.isEmpty();
    }

    private long regionOf(long va) {
        Map.Entry<Long, Integer> e = regions.floorEntry(va);
        return e == null || va >= e.getKey() + e.getValue() ? 0 : e.getKey();
    }

    /** Puts the trainer's own memory together, as far as the changed places lead into it, and checks its jumps. */
    private void memory(Out o, Writes code, List<Group> others) throws Unsupported {
        Writes own = o.group.cave.flat();
        List<Long> todo = new ArrayList<>();
        for (int i = 0; i < code.at.size(); i++) {
            follow(code.at.get(i), code.bytes.get(i), todo, true);
            TrainerWatch.touched(code.bytes.get(i), o.touched);
        }
        TreeMap<Long, byte[]> parts = new TreeMap<>();
        for (int i = 0; i < own.at.size(); i++) parts.put(own.at.get(i), own.bytes.get(i));
        for (long to : todo) {
            if (TrainerWatch.at(parts, to, 1) != null) continue;
            /* The code was put there by another action, for example when the trainer started. */
            Writes all = new Writes();
            for (Group g : others) {
                Writes f = g.cave.flat();
                for (int i = 0; i < f.at.size(); i++) if (f.bytes.get(i).length > 8 || g.cave.at.size() > 1) all.put(f.at.get(i), f.bytes.get(i));
            }
            all = all.flat();
            for (int i = 0; i < all.at.size(); i++) {
                byte[] had = parts.get(all.at.get(i));
                if (had == null) parts.put(all.at.get(i), all.bytes.get(i));
            }
            break;
        }
        Set<Long> done = new HashSet<>();
        Set<Long> used = new HashSet<>();
        while (!todo.isEmpty()) {
            long to = todo.remove(todo.size() - 1);
            Map.Entry<Long, byte[]> e = parts.floorEntry(to);
            long r = regionOf(to);
            if (e == null || r == 0 || to >= e.getKey() + e.getValue().length) {
                throw new Unsupported("The code it adds to the game is only put together while the trainer runs.");
            }
            used.add(r);
            if (!done.add(to)) continue;
            byte[] b = Arrays.copyOfRange(e.getValue(), (int) (to - e.getKey()), e.getValue().length);
            follow(to, b, todo, false);
            TrainerWatch.touched(e.getValue(), o.touched);
        }
        /* Numbers may lie in memory that was asked for separately. */
        for (long t : o.touched) if (regionOf(t) != 0) used.add(regionOf(t));
        for (long r : used) {
            for (long v : o.group.vagueCaves) {
                if (regionOf(v) == r) throw new Unsupported("The code it adds to the game is only put together while the trainer runs.");
            }
            int size = regions.get(r);
            long end = r;
            for (Map.Entry<Long, byte[]> e : parts.subMap(r, r + size).entrySet()) end = Math.max(end, e.getKey() + e.getValue().length);
            for (long t : o.touched) if (t >= r && t < r + size) end = Math.max(end, Math.min(t + 16, r + size));
            byte[] b = new byte[(int) Math.min(size, end - r)];
            for (Map.Entry<Long, byte[]> e : parts.subMap(r, r + size).entrySet()) {
                int at = (int) (e.getKey() - r);
                System.arraycopy(e.getValue(), 0, b, at, Math.min(e.getValue().length, b.length - at));
            }
            if (b.length > 0) o.memory.put(r, b);
        }
    }

    /** Collects where new code jumps to. A jump into nowhere shows that the bytes were not understood. */
    private void follow(long va, byte[] b, List<Long> todo, boolean strict) throws Unsupported {
        TrainerX86 x = new TrainerX86();
        int p = 0;
        while (p < b.length && x.decode(b, p, b.length, false)) {
            if (x.jump) {
                long to = x.target(va + p);
                if (job.caves.contains(to)) todo.add(to);
                else if (!img.isCode(to, 1)) throw new Unsupported("Its new code jumps to a place that does not exist here.");
            }
            p += x.length;
            /* Behind a jump there may be numbers instead of code. */
            if (x.stops() && !strict) return;
        }
        if (p < b.length && strict) throw new Unsupported("Its new code cannot be read.");
    }

    boolean empty() {
        return groups.isEmpty() && hits.isEmpty() && unplaced == 0;
    }

    /** True for a string that is a byte pattern: at least five bytes, each as two digits or as a wildcard. */
    static Sig textPattern(String s) {
        String t = s.trim();
        if (t.length() < 10 || t.length() > 1200) return null;
        if (t.startsWith("\\x")) t = t.replace("\\x", " ").trim();
        String[] w = t.split("[ ,]+");
        if (w.length < 5) return null;
        int fixed = 0;
        for (String x : w) {
            String y = x.startsWith("0x") || x.startsWith("0X") ? x.substring(2) : x;
            if (y.length() > 2) return null;
            boolean hex = y.length() == 2;
            for (int i = 0; i < y.length(); i++) {
                char c = y.charAt(i);
                if (c != '?' && c != '*' && (Character.digit(c, 16) < 0 || c > 'f')) return null;
                hex &= c != '?' && c != '*';
            }
            if (y.isEmpty() || !hex && y.indexOf('?') < 0 && y.indexOf('*') < 0) return null;
            if (hex) fixed++;
        }
        return fixed < 5 ? null : TrainerScript.pattern(t.replace("0X", "0x"));
    }

    /** "xx????x", the usual companion of a binary pattern. */
    static boolean isMask(String s) {
        if (s.length() < 5 || s.length() > 256) return false;
        int x = 0;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == 'x' || c == 'X') x++;
            else if (c != '?' && c != '.') return false;
        }
        return x >= 5;
    }
}
