package com.shiinobu.ff13;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.zip.CRC32;
import java.util.zip.DataFormatException;
import java.util.zip.Inflater;

/**
 * Turns a trainer made for the PC version into plain lines of memory changes for gate.plan.
 *
 * A trainer is untrusted input. It is read as data and never started, in no way: its Windows calls would mean nothing in
 * this port anyway, only WHICH addresses it changes to WHAT matters. Everything found is checked against the game's own
 * program, and what cannot be proven is listed as not supported together with the reason.
 *
 * This class decides what kind of file it is. TrainerTable reads Cheat Engine tables, TrainerNative and TrainerNet read
 * programs, TrainerGuard recognizes the ones nobody can read.
 */
final class TrainerReader {
    static final int MAX_FEATURES = 256;
    static final int MAX_TABLE = 24 << 20;
    private static final long MAX_PROGRAM = 512L << 20;
    /** Phones need a few times longer than a PC. This is only for files that are made to hold up the launcher. */
    private static final long TIME_LIMIT_MS = 25000;

    static final class Feature {
        String name = "";
        String note = "";
        boolean supported;
        /** A part that others need, such as a script that only finds an address. The menu shows no switch for it. */
        boolean hidden;
        /** Plan lines with "@" as id. "needs @ @3" means feature 3 of the same list. */
        List<String> lines = new ArrayList<>();
    }

    static final class Result {
        String file = "";
        String kind = "";
        /** Null when the file was read. The features may still be unsupported. */
        String error;
        List<Feature> features = new ArrayList<>();
        /** Who made the trainer, null when it does not say. */
        String maker;
        /** The part of the cave area this file uses, see TrainerPlan.SLOTS. */
        int caveSlot;
    }

    /** What the readers of the single kinds share. */
    static final class Job {
        final TrainerImage game;
        final TrainerPlan.Caves caves;
        final Result result;
        private final long end = System.nanoTime() + TIME_LIMIT_MS * 1000000L;

        Job(TrainerImage game, Result result) {
            this.game = game;
            this.result = result;
            this.caves = new TrainerPlan.Caves(result.caveSlot);
        }

        /** Hostile files must not hold up the launcher. */
        boolean late() {
            return System.nanoTime() - end > 0;
        }

        boolean full() {
            return result.features.size() >= MAX_FEATURES;
        }

        Feature add(String name, List<String> lines, String note) {
            Feature f = new Feature();
            f.name = TrainerPlan.clean(name, 80);
            f.note = TrainerPlan.clean(note, 240);
            f.supported = lines != null;
            if (lines != null) f.lines = lines;
            if (!full()) result.features.add(f);
            return f;
        }
    }

    private TrainerReader() {
    }

    /** Reads one trainer. Never throws, never runs the trainer. */
    static Result read(File trainer, File gameExe) {
        int slot = 0;
        try {
            slot = slotFor(trainer);
        } catch (RuntimeException e) {
            /* A folder that cannot be listed: read() below reports what is wrong with the file. */
            slot = 0;
        }
        return read(trainer, gameExe, slot);
    }

    /**
     * As above with a chosen slot of the cave area. Two trainers that are on at the same time need different slots, 0 to
     * TrainerPlan.SLOTS - 1.
     */
    static Result read(File trainer, File gameExe, int caveSlot) {
        Result r = new Result();
        r.caveSlot = caveSlot & (TrainerPlan.SLOTS - 1);
        r.kind = "Unknown";
        try {
            r.file = trainer.getName();
            TrainerImage game = new TrainerImage(gameExe);
            try {
                read(trainer, new Job(game, r));
            } finally {
                game.close();
            }
        } catch (IOException e) {
            r.error = "Cannot be read: " + TrainerPlan.clean(e.getMessage(), 160);
        } catch (OutOfMemoryError e) {
            r.features = new ArrayList<>();
            r.error = "Cannot be read: the file needs too much memory";
        } catch (Throwable e) {
            /* A damaged file must never take the launcher down. */
            r.features = new ArrayList<>();
            r.error = "Cannot be read: the file is damaged (" + e.getClass().getSimpleName() + ")";
        }
        finish(r);
        return r;
    }

    /**
     * The slot depends on the file name alone, so the plan of a trainer does not change when others come and go. Only when
     * two names in the folder want the same slot, the later one in the alphabet takes the next free slot.
     */
    static int slotFor(File trainer) {
        String own = trainer.getName();
        File dir = trainer.getAbsoluteFile().getParentFile();
        String[] names = dir == null ? null : dir.list();
        if (names == null) return wanted(own);
        List<String> sorted = new ArrayList<>();
        for (String n : names) if (isTrainerName(n)) sorted.add(n);
        java.util.Collections.sort(sorted);
        boolean[] used = new boolean[TrainerPlan.SLOTS];
        List<String> second = new ArrayList<>();
        for (String n : sorted) {
            int s = wanted(n);
            if (used[s]) {
                second.add(n);
                continue;
            }
            used[s] = true;
            if (n.equals(own)) return s;
        }
        for (String n : second) {
            int s = wanted(n);
            for (int i = 0; i < TrainerPlan.SLOTS && used[s]; i++) s = (s + 1) % TrainerPlan.SLOTS;
            used[s] = true;
            if (n.equals(own)) return s;
        }
        return wanted(own);
    }

    static boolean isTrainerName(String name) {
        String n = name.toLowerCase(Locale.ROOT);
        return n.endsWith(".exe") || n.endsWith(".ct") || n.endsWith(".cetrainer");
    }

    private static int wanted(String name) {
        CRC32 c = new CRC32();
        for (int i = 0; i < name.length(); i++) {
            c.update(name.charAt(i) & 255);
            c.update(name.charAt(i) >> 8);
        }
        return (int) (c.getValue() % TrainerPlan.SLOTS);
    }

    private static void read(File trainer, Job job) throws IOException {
        long size = trainer.length();
        byte[] head = new byte[(int) Math.min(size, 64)];
        RandomAccessFile f = new RandomAccessFile(trainer, "r");
        try {
            f.readFully(head);
            if (head.length < 16) throw new IOException("the file is empty");
            if (head[0] != 'M' || head[1] != 'Z') {
                if (size > MAX_TABLE) throw new IOException("the file is too large for a trainer");
                byte[] all = new byte[(int) size];
                f.seek(0);
                f.readFully(all);
                table(all, trainer.getName().toLowerCase(Locale.ROOT).endsWith(".cetrainer"), job);
                return;
            }
        } finally {
            f.close();
        }
        if (size > MAX_PROGRAM) throw new IOException("the file is too large for a trainer");
        TrainerPe pe = new TrainerPe(trainer);
        try {
            program(pe, job);
        } finally {
            pe.close();
        }
    }

    private static void table(byte[] all, boolean trainer, Job job) throws IOException {
        Result r = job.result;
        r.kind = trainer ? "Cheat Engine trainer" : "Cheat Engine table";
        if (!TrainerXml.looksLikeXml(all)) {
            if (starts(all, "CHEATENGINE")) {
                r.error = "A table of a very old Cheat Engine. Open it on a PC and save it once with a newer one.";
                return;
            }
            byte[] open = unprotect(all);
            if (open == null) {
                r.kind = "Unknown";
                r.error = "Not a trainer that can be read: neither a program nor a Cheat Engine table";
                return;
            }
            r.kind = "Cheat Engine trainer";
            all = open;
        }
        TrainerTable.read(all, job);
        if (r.features.isEmpty() && r.error == null) r.error = "The table has no cheats in it";
    }

    private static boolean starts(byte[] b, String s) {
        if (b.length < s.length()) return false;
        for (int i = 0; i < s.length(); i++) if (b[i] != s.charAt(i)) return false;
        return true;
    }

    private static boolean zlib(byte[] b, int at) {
        return b.length >= at + 2 && (b[at] & 15) == 8 && ((b[at] & 255) << 8 | b[at + 1] & 255) % 31 == 0;
    }

    /**
     * Cheat Engine stores a .CETRAINER as "CHEAT" and a zlib stream, hidden behind three rounds of XOR. This undoes what
     * protecttrainer() in its OpenSave.pas does. Null when the bytes are something else.
     */
    static byte[] unprotect(byte[] in) throws IOException {
        byte[] m = in.clone();
        for (int i = 2; i < m.length; i++) m[i] ^= m[i - 2];
        for (int i = m.length - 2; i >= 0; i--) m[i] ^= m[i + 1];
        int k = 0xCE;
        for (int i = 0; i < m.length; i++) m[i] ^= (byte) k++;
        boolean sized = starts(m, "CHEAT");
        int from = sized ? 5 : 0;
        if (!zlib(m, from)) return null;
        Inflater z = new Inflater();
        try {
            z.setInput(m, from, m.length - from);
            byte[] out = inflate(z, MAX_TABLE + 4);
            /* The newer form starts with the length of the table. */
            if (!sized) return out;
            if (out.length < 4) return null;
            int n = TrainerPe.i32(out, 0);
            return Arrays.copyOfRange(out, 4, n < 0 || n > out.length - 4 ? out.length : 4 + n);
        } finally {
            z.end();
        }
    }

    /** Unpacks until the end, the first damage or the limit, whichever comes first. */
    private static byte[] inflate(Inflater z, int limit) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] b = new byte[1 << 15];
        try {
            while (!z.finished()) {
                int n = z.inflate(b);
                if (n == 0 && (z.needsInput() || z.needsDictionary())) break;
                if (out.size() + n > limit) throw new IOException("the unpacked table is too large");
                out.write(b, 0, n);
            }
        } catch (DataFormatException e) {
            if (out.size() == 0) throw new IOException("the packed table is damaged");
        }
        return out.toByteArray();
    }

    private static void program(TrainerPe pe, Job job) throws IOException {
        Result r = job.result;
        r.kind = "Program";
        r.maker = TrainerGuard.maker(pe);
        TrainerPe.Resource archive = pe.resource("#10", "ARCHIVE");
        if (archive != null) {
            r.kind = "Cheat Engine trainer (program)";
            byte[] t = fromArchive(pe, archive);
            if (t == null) {
                r.error = "Made with Cheat Engine, but the table inside is damaged";
                return;
            }
            byte[] xml = TrainerXml.looksLikeXml(t) ? t : unprotect(t);
            if (xml == null) {
                r.error = "Made with Cheat Engine, but the table inside is stored in an unknown way";
                return;
            }
            TrainerTable.read(xml, job);
            if (r.features.isEmpty() && r.error == null) r.error = "The table inside has no cheats in it";
            return;
        }
        boolean net = pe.hasDirectory(14);
        if (!net) {
            String guard = TrainerGuard.protection(pe, true);
            if (guard != null) {
                r.kind = "Protected program";
                r.error = closed(r.maker, guard);
                return;
            }
            r.kind = "Native program";
            TrainerNative.read(pe, job);
        } else {
            r.kind = ".NET program";
            TrainerNet.read(pe, job);
        }
        if (job.late()) {
            if (r.features.isEmpty()) r.error = "Reading it took too long";
            else job.add("More changes", null, "Reading the whole trainer took too long, so some of it may be missing.");
            return;
        }
        if (!r.features.isEmpty() || r.error != null) return;
        /* Pictures inside a .NET program look like noise, so there only a clear sign counts. */
        String guard = net ? TrainerGuard.protection(pe, false) : null;
        if (net && guard == null) guard = TrainerGuard.scrambler(pe);
        r.error = guard != null ? closed(r.maker, guard) : TrainerGuard.nothingInside(pe);
    }

    private static String closed(String maker, String guard) {
        String who = maker == null ? "Trainer" : maker + " trainer";
        if (guard.isEmpty()) return who + ", packed or protected: its contents cannot be read";
        boolean packer = Arrays.asList("UPX", "ASPack", "PECompact", "MPRESS", "Petite", "NsPack").contains(guard);
        return who + (packer ? ", packed with " : ", protected with ") + guard + ": its contents cannot be read";
    }

    /**
     * The table inside a trainer program made with Cheat Engine. The small form keeps the .CETRAINER as it is. The large
     * form is an archive: the number of files, then one zlib stream of name, folder and contents, each with its length.
     */
    private static byte[] fromArchive(TrainerPe pe, TrainerPe.Resource r) throws IOException {
        byte[] head = pe.at(r.offset, Math.min(r.size, 64));
        if (head == null || head.length < 16) return null;
        if (!zlib(head, 4) || head[3] != 0) return r.size > MAX_TABLE ? null : pe.at(r.offset, r.size);
        int files = Math.min(TrainerPe.i32(head, 0), 4096);
        Unzip in = new Unzip(pe, r.offset + 4, r.size - 4L);
        try {
            for (int i = 0; i < files; i++) {
                byte[] name = in.block(1024);
                byte[] folder = in.block(4096);
                if (name == null || folder == null) return null;
                int size = in.number();
                if (size < 0) return null;
                if (new String(name, "ISO-8859-1").toLowerCase(Locale.ROOT).endsWith(".cetrainer")) {
                    return size > MAX_TABLE ? null : in.take(size);
                }
                if (!in.skip(size)) return null;
            }
        } finally {
            in.z.end();
        }
        return null;
    }

    /** A zlib stream that is read piece by piece from the program, so the large files in it are never held. */
    private static final class Unzip {
        final Inflater z = new Inflater();
        private final TrainerPe pe;
        private long pos;
        private long left;

        Unzip(TrainerPe pe, long pos, long size) {
            this.pe = pe;
            this.pos = pos;
            this.left = size;
        }

        private int some(byte[] b, int len) throws IOException {
            try {
                while (true) {
                    int n = z.inflate(b, 0, len);
                    if (n > 0) return n;
                    if (z.finished() || z.needsDictionary() || left <= 0) return -1;
                    int k = (int) Math.min(left, 1 << 15);
                    byte[] in = pe.at(pos, k);
                    if (in == null) return -1;
                    z.setInput(in);
                    pos += k;
                    left -= k;
                }
            } catch (DataFormatException e) {
                return -1;
            }
        }

        byte[] take(int n) throws IOException {
            ByteArrayOutputStream out = new ByteArrayOutputStream(Math.min(n, 1 << 16));
            byte[] b = new byte[1 << 14];
            while (out.size() < n) {
                int k = some(b, Math.min(b.length, n - out.size()));
                if (k < 0) return null;
                out.write(b, 0, k);
            }
            return out.toByteArray();
        }

        boolean skip(long n) throws IOException {
            byte[] b = new byte[1 << 14];
            while (n > 0) {
                int k = some(b, (int) Math.min(b.length, n));
                if (k < 0) return false;
                n -= k;
            }
            return true;
        }

        int number() throws IOException {
            byte[] b = take(4);
            return b == null ? -1 : TrainerPe.i32(b, 0);
        }

        byte[] block(int max) throws IOException {
            int n = number();
            return n < 0 || n > max ? null : take(n);
        }
    }

    /** Two features that change the same code cannot be on together. The player has to know before it happens. */
    private static void finish(Result r) {
        Map<Long, List<Feature>> byPage = new HashMap<>();
        for (Feature f : r.features) {
            if (!f.supported) f.lines = new ArrayList<>();
            boolean told = false;
            for (String l : f.lines) {
                if (!l.startsWith("code\t")) continue;
                String[] p = l.split("\t");
                long va = Long.parseLong(p[2], 16);
                int len = p[3].length() / 2;
                for (long page = va >> 12; page <= (va + len - 1) >> 12; page++) {
                    List<Feature> near = byPage.get(page);
                    if (near == null) byPage.put(page, near = new ArrayList<>());
                    for (Feature o : near) {
                        if (o == f || told || !overlaps(o, va, len)) continue;
                        f.note = TrainerPlan.clean((f.note + " Cannot be on together with \"" + o.name + "\".").trim(), 240);
                        told = true;
                    }
                    if (!near.contains(f)) near.add(f);
                }
            }
        }
    }

    private static boolean overlaps(Feature f, long va, int len) {
        for (String l : f.lines) {
            if (!l.startsWith("code\t")) continue;
            String[] p = l.split("\t");
            long at = Long.parseLong(p[2], 16);
            if (at < va + len && va < at + p[3].length() / 2) return true;
        }
        return false;
    }
}
