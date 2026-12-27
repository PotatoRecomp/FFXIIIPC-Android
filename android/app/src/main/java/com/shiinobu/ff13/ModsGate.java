package com.shiinobu.ff13;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.system.Os;
import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.CharsetEncoder;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileVisitOption;
import java.nio.file.FileVisitResult;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.SimpleFileVisitor;
import java.nio.file.StandardCopyOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collection;
import java.util.Collections;
import java.util.EnumSet;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Properties;
import java.util.Set;
import java.util.zip.CRC32;

/**
 * The one gate for the Mods folder (files/ff13_mods.properties).
 *
 * It decides which file mods (Mods/<name>/) and which trainer features (Mods/Exe/) are used and writes that decision
 * into one file, Cache/Mods/gate.plan. The native code reads nothing else. The master switch is OFF by default; then
 * the plan is empty and nothing from the Mods folder is used.
 *
 * Trainers are only read, never started. Reading can take long, so it happens on a background thread and the result
 * is kept in Cache/Mods.
 */
public final class ModsGate {
    private static final String TAG = "FF13ModsGate";
    private static final String FILE_NAME = "ff13_mods.properties";
    /** Rebuilding the settings page must not walk through the Mods folder again each time. */
    private static final long FRESH_MS = 15_000L;

    private static volatile ModsGate sInstance;

    private final AppSettings settings;
    private final Core core;
    private final Handler ui = new Handler(Looper.getMainLooper());

    /** Changed on the UI thread only, so a menu never sees two different lists while it is built. */
    private volatile Core.Scan scan;
    private long scanTime;
    private boolean scanning;
    private boolean scanningAgain;
    private boolean againWanted;
    private final List<Runnable> waiting = new ArrayList<>();

    /** Set in the process of the game, after applyEnvToProcess(). */
    private boolean inGame;
    private List<String> startFiles = Collections.emptyList();
    /** What the plan on disk was made from. This is asked for every changed setting and at every slider step. */
    private String lastLook;
    private int lastChanges;

    public static ModsGate get(Context ctx) {
        ModsGate g = sInstance;
        if (g == null) {
            synchronized (ModsGate.class) {
                g = sInstance;
                if (g == null) {
                    g = new ModsGate(ctx.getApplicationContext());
                    sInstance = g;
                }
            }
        }
        g.core.reloadIfChanged();
        return g;
    }

    private ModsGate(Context app) {
        settings = new AppSettings(app);
        File dir = app.getFilesDir();
        if (dir != null && !dir.exists()) dir.mkdirs();
        core = new Core(new File(dir, FILE_NAME), Integer.toString(android.os.Process.myPid()), buildStamp(app),
            text -> Log.w(TAG, text));
    }

    /** A new build may read trainers better, so results of another build are not used. */
    private static String buildStamp(Context app) {
        try {
            return BuildConfig.VERSION_CODE + "." + app.getPackageManager().getPackageInfo(app.getPackageName(), 0).lastUpdateTime;
        } catch (Exception e) {
            return Integer.toString(BuildConfig.VERSION_CODE);
        }
    }

    private Core.Folders folders() {
        settings.reloadIfChanged();
        File white = AppSettings.resolveWhiteDataDir(new File(settings.gameDir()));
        return new Core.Folders(settings.modsDir(), new File(settings.cacheDir(), "Mods"),
            new File(white, "prog/win/bin/ffxiiiimg.exe"));
    }

    // ---- State ----
    public boolean masterEnabled() { return core.master(); }
    public void setMasterEnabled(boolean v) { core.setMaster(v); }

    boolean fileOn(Core.FileMod m) { return core.fileOn(m.name); }
    void setFileOn(Core.FileMod m, boolean v) { core.setFileOn(m.name, v); }

    boolean featureOn(Core.Feature f) { return core.featureOn(f.key); }
    void setFeatureOn(Core.Feature f, boolean v) { core.setFeatureOn(f.key, v); }

    /** Moves a file mod one place up (-1) or down (1) in the list. */
    void moveFile(Core.FileMod m, int by) {
        Core.Scan s = scan;
        if (s != null) core.move(s.fileNames(), m.name, by);
    }

    /** Back to the first start: gate off, every file mod on in its first order, every trainer switch off. */
    public void resetAll() { core.reset(); }

    // ---- Content of the folder ----
    public String modsPath() { return settings.modsDir().getAbsolutePath(); }
    public String trainersPath() { return new File(settings.modsDir(), Core.EXE_DIR).getAbsolutePath(); }

    /** File mods as shown in the menu: the first one wins when two change the same file. */
    List<Core.FileMod> files() {
        Core.Scan s = scan;
        return s == null ? Collections.<Core.FileMod>emptyList() : core.ordered(s);
    }

    List<Core.Trainer> trainers() {
        Core.Scan s = scan;
        return s == null ? Collections.<Core.Trainer>emptyList() : s.trainers;
    }

    boolean readable() { Core.Scan s = scan; return s == null || s.readable; }
    boolean listCut()  { Core.Scan s = scan; return s != null && s.cut; }

    /** True while the menu has to say that the folder is being read. A silent check for changes does not count. */
    synchronized boolean reading() {
        Core.Scan s = scan;
        return scanning && (scanningAgain || s == null || !s.complete);
    }

    /** Changes whenever the menu has to be drawn again after a scan. */
    String look() {
        Core.Scan s = scan;
        return reading() + "|" + (s == null ? "" : s.look);
    }

    int filesOn()    { return core.activeFiles(scan).size(); }
    int featuresOn() { return core.activeFeatures(scan); }
    int featuresOn(Core.Trainer t) { return core.featuresOn(t); }

    /** True in the game when the file mods in use differ from those the game was started with. */
    public boolean restartNeeded() {
        return inGame && !core.activeFiles(scan).equals(startFiles);
    }

    /**
     * Reads the Mods folder on a background thread. {@code changed} runs on the UI thread, possibly twice: once with
     * the names, once with everything. {@code again} also reads the trainers again whose result is already known.
     */
    public void scanInBackground(boolean again, Runnable changed) {
        final Core.Folders at = folders();
        synchronized (this) {
            Core.Scan s = scan;
            boolean fresh = s != null && s.complete && s.at.equals(at)
                && SystemClock.elapsedRealtime() - scanTime < FRESH_MS;
            if (fresh && !again && !scanning) return;
            if (changed != null) waiting.add(changed);
            if (scanning) {
                againWanted |= again && !scanningAgain;
                return;
            }
            scanning = true;
            scanningAgain = again;
        }
        Thread t = new Thread(() -> scanThread(at, again), "mods-scan");
        t.setDaemon(true);
        t.start();
    }

    private void scanThread(Core.Folders at, boolean again) {
        Core.Scan full = null;
        try {
            android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_BACKGROUND);
            Core.Scan have = scan;
            if (have == null || !have.at.equals(at)) {
                Core.Scan names = core.scan(at, null, false);
                ui.post(() -> deliver(names, false));
            }
            full = core.scan(at, TrainerReader::read, again);
        } catch (Throwable e) {
            Log.w(TAG, "Failed to read the Mods folder: " + e);
        }
        final Core.Scan result = full;
        ui.post(() -> deliver(result, true));
    }

    private void deliver(Core.Scan s, boolean last) {
        boolean differs = false;
        boolean again = false;
        List<Runnable> run;
        synchronized (this) {
            if (s != null) {
                differs = scan == null || !scan.look.equals(s.look);
                scan = s;
            }
            run = new ArrayList<>(waiting);
            if (last) {
                scanning = false;
                scanningAgain = false;
                scanTime = SystemClock.elapsedRealtime();
                waiting.clear();
                again = againWanted;
                againWanted = false;
            }
        }
        if (inGame && differs) applyLiveNative();
        if (differs || last) for (Runnable r : run) r.run();
        // The player can press "Scan Again" or choose another game folder while the folder is being read.
        if (again || last && s != null && !s.at.equals(folders())) {
            scanInBackground(again, () -> { for (Runnable r : run) r.run(); });
        }
    }

    // ---- To the native code ----

    /** Before the game starts: writes the plan and tells the native code where it is. */
    public void applyEnvToProcess() {
        core.reloadIfChanged();
        inGame = true;
        if (core.master()) readKnown();
        startFiles = core.activeFiles(scan);
        push(false);
    }

    /** While the game runs: trainer features change at once, file mods stay as they were at the start. */
    public void applyLiveNative() {
        core.reloadIfChanged();
        if (core.master() && scan == null) readKnown();
        push(true);
    }

    /** Names and saved results only, so this is quick. New trainers follow from the background thread. */
    private void readKnown() {
        try {
            scan = core.scan(folders(), null, false);
        } catch (RuntimeException e) {
            Log.w(TAG, "Failed to list the Mods folder: " + e);
            return;
        }
        if (scan.pending > 0) scanInBackground(false, null);
    }

    private void push(boolean live) {
        boolean on = core.master();
        String look = scan == null ? "" : scan.look;
        int changes = core.changes();
        if (live && changes == lastChanges && look.equals(lastLook)) return;
        File file = new File(folders().cache, Core.PLAN_NAME);
        boolean written = core.writePlan(file, core.plan(scan));
        if (!written) Log.w(TAG, "The plan could not be written, mods stay off: " + file);
        lastLook = written ? look : null;
        lastChanges = changes;
        if (!live) {
            setenvSafe("FF13_MODS_PLAN", file.getAbsolutePath());
            setenvSafe("FF13_MODS_GATE", on && written ? "1" : "0");
            return;
        }
        try {
            FF13Activity.nativeReloadMods(on && written, file.getAbsolutePath());
        } catch (UnsatisfiedLinkError ignored) {
        }
    }

    /** Why a feature that is switched on does not work, or "" when it does. The game knows this one frame after the switch. */
    public String problem(Core.Trainer t, Core.Feature f) {
        if (!inGame) return "";
        try {
            byte[] raw = FF13Activity.nativeGetModsProblems();
            return raw == null ? "" : Core.findProblem(new String(raw, java.nio.charset.StandardCharsets.UTF_8), t.file, f.name);
        } catch (UnsatisfiedLinkError ignored) {
            return "";
        }
    }

    private static void setenvSafe(String k, String v) {
        try { Os.setenv(k, v, true); } catch (Throwable ignored) {}
    }

    /** For the log: "off" or "on files=2 trainers=1 features=3" (used mods, trainers found, features switched on). */
    public String summary() {
        core.reloadIfChanged();
        if (!core.master()) return "off";
        Core.Scan s = scan;
        if (s == null) {
            try {
                s = core.scan(folders(), null, false);
            } catch (RuntimeException e) {
                return "on (Mods folder not readable)";
            }
        }
        return core.summary(s);
    }

    // =================================================================================================================

    /** Everything that needs no Android, so that it can be tested on a desktop JVM. */
    static final class Core {
        static final String EXE_DIR = "Exe";
        static final String PLAN_NAME = "gate.plan";
        static final String PLAN_HEADER = "ff13mods\t1";
        private static final String CACHE_HEADER = "ff13modscache\t1";

        static final int MAX_FILE_MODS = 256;
        static final int MAX_TRAINERS = 64;
        static final int MAX_FEATURES = 2000;
        static final int MAX_LINES = 4096;
        /** Limits of rt_mods_gate.c, which would leave out the rest without a word to the player. */
        static final int MAX_ALL_FEATURES = 4096;
        static final int MAX_OFFSETS = 16;
        static final int MAX_VALUE = 4096;
        static final int MAX_NAME = 200;
        static final int MAX_NOTE = 400;
        /** Characters of plan lines, for one trainer and for all of them together. */
        static final int MAX_TRAINER_TEXT = 4 << 20;
        static final int MAX_ALL_TEXT = 16 << 20;
        /** The reader takes programs of this size too, it does not load them as a whole. */
        static final long MAX_TRAINER_SIZE = 512L << 20;
        /** Files counted in one scan. More are not needed to use the mod, only to show its size. */
        static final int MAX_COUNTED = 50_000;
        private static final int MAX_DEPTH = 16;
        private static final int MAX_SAVED_ORDER = 1000;
        private static final long CAVE_FIRST = 0xE8000000L, CAVE_END = 0xE9000000L;

        static final String ERR_SIZE = "This file is too large for a trainer.";
        static final String ERR_READ = "This trainer could not be read.";
        static final String ERR_TIME = "Reading this trainer took too long.";
        static final String ERR_TEXT = "This trainer contains too much data.";
        static final String ERR_CAVE = "This trainer needs the same memory as another one. Keep fewer trainers in the folder.";
        static final String NOTE_NEEDS = "This switch needs another part of the trainer that cannot be used here.";
        static final String NOTE_LINES = "This switch contains data that cannot be used.";
        static final String NOTE_EMPTY = "This switch changes nothing that is known here.";

        private static final String K_MASTER = "master_enabled";
        private static final String K_ORDER = "file.order";
        private static final String K_FILE = "file.on.";
        private static final String K_FEATURE = "feature.on.";

        /** The slot is the part of the cave area for this trainer, see TrainerReader.slotFor(). */
        interface Reader { TrainerReader.Result read(File trainer, File gameExe, int caveSlot); }
        interface Warn { void warn(String text); }

        /** Where to look. The player can change the game folder while the launcher runs. */
        static final class Folders {
            final File mods, cache, gameExe;
            Folders(File mods, File cache, File gameExe) {
                this.mods = mods;
                this.cache = cache;
                this.gameExe = gameExe;
            }
            @Override public boolean equals(Object o) {
                return o instanceof Folders && mods.equals(((Folders) o).mods) && cache.equals(((Folders) o).cache)
                    && gameExe.equals(((Folders) o).gameExe);
            }
            @Override public int hashCode() { return mods.hashCode(); }
        }

        static final class FileMod {
            final String name;
            /** False for a folder name that cannot be written into the plan. */
            final boolean usable;
            /** -1 while not counted yet. */
            final int files;
            final long bytes;
            /** True when counting stopped at the limit. */
            final boolean more;
            FileMod(String name, boolean usable, int files, long bytes, boolean more) {
                this.name = name;
                this.usable = usable;
                this.files = files;
                this.bytes = bytes;
                this.more = more;
            }
        }

        static final class Feature {
            /** Trainer file, number among features of the same name, name: survives changes elsewhere in the folder. */
            final String key;
            final String name, note;
            final boolean supported;
            /** A part that other features need. It has no switch, native switches it on together with them. */
            final boolean hidden;
            /** Checked plan lines with "@" in place of the id and "@3" for the id of the trainer's feature number 3. */
            final List<String> lines;
            Feature(String key, String name, String note, boolean supported, boolean hidden, List<String> lines) {
                this.key = key;
                this.name = name;
                this.note = note;
                this.supported = supported;
                this.hidden = hidden;
                this.lines = lines;
            }
        }

        static final class Trainer {
            final String file, kind;
            /** Empty when the trainer was read. */
            final String error;
            /** True while the trainer was found but not read yet. */
            final boolean pending;
            final List<Feature> features;
            final int text;
            /** The part of the cave area it uses, empty when both are equal. */
            final long caveFrom, caveTo;
            Trainer(String file, String kind, String error, boolean pending, List<Feature> features) {
                this.file = file;
                this.kind = kind;
                this.error = error;
                this.pending = pending;
                this.features = features;
                int n = 0;
                long from = CAVE_END, to = CAVE_FIRST;
                for (Feature f : features) {
                    for (String l : f.lines) {
                        n += l.length();
                        if (!l.startsWith("cave\t")) continue;
                        String[] c = l.split("\t");
                        long va = number(c[2]);
                        from = Math.min(from, va);
                        to = Math.max(to, va + c[3].length() / 2);
                    }
                }
                this.text = n;
                this.caveFrom = from < to ? from : 0;
                this.caveTo = from < to ? to : 0;
            }

            boolean caveMeets(Trainer t) { return caveFrom < t.caveTo && t.caveFrom < caveTo; }
        }

        static final class Scan {
            final Folders at;
            final boolean readable, complete, cut;
            final List<FileMod> files;
            final List<Trainer> trainers;
            final int pending;
            /** Everything a menu shows, to notice whether it has to be drawn again. */
            final String look;

            Scan(Folders at, boolean readable, boolean complete, boolean cut, List<FileMod> files, List<Trainer> trainers) {
                this.at = at;
                this.readable = readable;
                this.complete = complete;
                this.cut = cut;
                this.files = Collections.unmodifiableList(files);
                this.trainers = Collections.unmodifiableList(trainers);
                StringBuilder sb = new StringBuilder(at.mods.getPath()).append('|').append(readable).append(cut);
                for (FileMod m : files) {
                    sb.append('\n').append(m.name).append('/').append(m.files).append('/').append(m.bytes).append(m.more);
                }
                int waiting = 0;
                for (Trainer t : trainers) {
                    if (t.pending) waiting++;
                    CRC32 crc = new CRC32();
                    for (Feature f : t.features) {
                        crc.update((f.key + '\n' + f.note + '\n' + f.supported + f.hidden + '\n').getBytes(StandardCharsets.UTF_8));
                        for (String l : f.lines) crc.update(l.getBytes(StandardCharsets.UTF_8));
                    }
                    sb.append('\n').append(t.file).append('/').append(t.kind).append('/').append(t.error).append('/')
                      .append(t.pending).append('/').append(t.features.size()).append('/').append(crc.getValue());
                }
                this.pending = waiting;
                this.look = sb.toString();
            }

            /** Usable file mods, in alphabetical order. */
            List<String> fileNames() {
                List<String> out = new ArrayList<>();
                for (FileMod m : files) if (m.usable) out.add(m.name);
                return out;
            }
        }

        private final File stateFile;
        private final String tmpTag;
        private final String stamp;
        private final Warn log;
        private final Properties props = new Properties();
        private long lastMtime = -1L;
        private long lastLen = -1L;
        private int changes;
        /** Changed by tests only. */
        long readLimitMs = 60_000L;
        boolean syncState = true;

        Core(File stateFile, String tmpTag, String stamp, Warn log) {
            this.stateFile = stateFile;
            this.tmpTag = tmpTag;
            this.stamp = cleanText(stamp, MAX_NAME);
            this.log = log;
            reloadIfChanged();
        }

        // ---- State file ----

        synchronized void reloadIfChanged() {
            if (!stateFile.isFile()) return;
            long m = stateFile.lastModified();
            long l = stateFile.length();
            if (m == lastMtime && l == lastLen) return;
            Properties fresh = new Properties();
            try (InputStream in = new FileInputStream(stateFile)) {
                fresh.load(in);
                props.clear();
                props.putAll(fresh);
                changes++;
            } catch (Exception e) {
                // A damaged file must not switch anything on; the state so far stays, at first the defaults.
                log.warn("Failed to read the mods gate file: " + e.getMessage());
            }
            lastMtime = m;
            lastLen = l;
        }

        /** Counts every change of the state, here or in the other process. */
        synchronized int changes() {
            reloadIfChanged();
            return changes;
        }

        private void save() {
            changes++;
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            try {
                props.store(out, "ff13-recomp Mods Gate");
            } catch (IOException e) {
                return;
            }
            if (!writeFile(stateFile, out.toByteArray(), syncState)) {
                log.warn("Failed to write the mods gate file");
                return;
            }
            lastMtime = stateFile.lastModified();
            lastLen = stateFile.length();
        }

        private void put(String key, String value) {
            reloadIfChanged();
            if (value == null) props.remove(key);
            else props.setProperty(key, value);
            save();
        }

        synchronized boolean master() {
            reloadIfChanged();
            return "true".equals(props.getProperty(K_MASTER));
        }
        synchronized void setMaster(boolean on) { put(K_MASTER, on ? "true" : "false"); }

        /** Only what differs from the default is stored: file mods start on, features start off. */
        synchronized boolean fileOn(String name) {
            reloadIfChanged();
            return !"false".equals(props.getProperty(K_FILE + name));
        }
        synchronized void setFileOn(String name, boolean on) { put(K_FILE + name, on ? null : "false"); }

        synchronized boolean featureOn(String key) {
            reloadIfChanged();
            return isOn(key);
        }
        /** Without looking at the file: a trainer can have hundreds of features. */
        private boolean isOn(String key) { return "true".equals(props.getProperty(K_FEATURE + key)); }
        synchronized void setFeatureOn(String key, boolean on) { put(K_FEATURE + key, on ? "true" : null); }

        synchronized void reset() {
            props.clear();
            props.setProperty(K_MASTER, "false");
            save();
        }

        // ---- Order of the file mods ----

        private List<String> savedOrder() {
            LinkedHashSet<String> out = new LinkedHashSet<>();
            for (String n : props.getProperty(K_ORDER, "").split("\n")) if (usableName(n)) out.add(n);
            return new ArrayList<>(out);
        }

        private void saveOrder(List<String> order) {
            StringBuilder sb = new StringBuilder();
            for (String n : order) sb.append(sb.length() > 0 ? "\n" : "").append(n);
            props.setProperty(K_ORDER, sb.toString());
            save();
        }

        /** New mods come first, because the player added them last. Names of removed mods keep their place. */
        private List<String> withNew(Collection<String> names) {
            List<String> saved = savedOrder();
            List<String> out = new ArrayList<>(names);
            out.removeAll(new HashSet<>(saved));
            sort(out);
            out.addAll(saved);
            return out;
        }

        /** Remembers new mods, so that later ones are placed above them and not between them. */
        private synchronized void keepOrder(List<String> names) {
            reloadIfChanged();
            List<String> all = withNew(names);
            if (all.size() == savedOrder().size()) return;
            if (all.size() > MAX_SAVED_ORDER) all.retainAll(new HashSet<>(names));
            saveOrder(all);
        }

        /** The given mods, highest priority first. */
        synchronized List<String> order(Collection<String> names) {
            reloadIfChanged();
            List<String> out = withNew(names);
            out.retainAll(new HashSet<>(names));
            return out;
        }

        synchronized void move(Collection<String> names, String name, int by) {
            List<String> shown = order(names);
            int from = shown.indexOf(name);
            int to = from + by;
            if (from < 0 || to < 0 || to >= shown.size()) return;
            List<String> all = withNew(names);
            Collections.swap(all, all.indexOf(name), all.indexOf(shown.get(to)));
            saveOrder(all);
        }

        /** File mods for the menu: highest priority first, unusable folders last. */
        List<FileMod> ordered(Scan s) {
            Map<String, FileMod> byName = new HashMap<>();
            List<FileMod> unusable = new ArrayList<>();
            for (FileMod m : s.files) {
                if (m.usable) byName.put(m.name, m);
                else unusable.add(m);
            }
            List<FileMod> out = new ArrayList<>();
            for (String n : order(s.fileNames())) out.add(byName.get(n));
            out.addAll(unusable);
            return out;
        }

        // ---- What is in use ----

        /** Names for the "file" lines, lowest priority first. Empty with the gate off. */
        synchronized List<String> activeFiles(Scan s) {
            List<String> out = new ArrayList<>();
            if (s == null || !master()) return out;
            for (String n : order(s.fileNames())) if (fileOn(n)) out.add(n);
            Collections.reverse(out);
            return out;
        }

        synchronized int activeFeatures(Scan s) {
            int n = 0;
            if (s == null || !master()) return 0;
            for (Trainer t : s.trainers) n += featuresOn(t);
            return n;
        }

        /** Chosen features of one trainer, also while the gate is off. */
        synchronized int featuresOn(Trainer t) {
            int n = 0;
            for (Feature f : t.features) if (f.supported && !f.hidden && isOn(f.key)) n++;
            return n;
        }

        String summary(Scan s) {
            if (!master()) return "off";
            int errors = 0;
            for (Trainer t : s.trainers) if (!t.error.isEmpty()) errors++;
            return "on files=" + activeFiles(s).size() + " trainers=" + s.trainers.size() + " features=" + activeFeatures(s)
                + (errors > 0 ? " unreadable=" + errors : "") + (s.pending > 0 ? " pending=" + s.pending : "");
        }

        static String findProblem(String all, String trainer, String name) {
            String start = trainer + "\t" + name + "\t";
            for (String line : all.split("\n")) if (line.startsWith(start)) return line.substring(start.length());
            return "";
        }

        synchronized String plan(Scan s) {
            StringBuilder sb = new StringBuilder(PLAN_HEADER).append('\n');
            if (s == null || !master()) return sb.toString();
            for (String n : activeFiles(s)) sb.append("file\t").append(n).append('\n');
            int id = 0;
            for (Trainer t : s.trainers) {
                int[] ids = new int[t.features.size()]; // all of them first: a feature can need one that follows it
                for (int i = 0; i < ids.length; i++) if (t.features.get(i).supported) ids[i] = ++id;
                for (int i = 0; i < ids.length; i++) {
                    Feature f = t.features.get(i);
                    if (!f.supported) continue;
                    sb.append("feature\t").append(ids[i]).append('\t').append(!f.hidden && isOn(f.key) ? '1' : '0')
                      .append('\t').append(field(t.file)).append('\t').append(field(f.name)).append('\n');
                    for (String l : f.lines) {
                        int at = l.indexOf('@');
                        int needed = neededBy(l);
                        sb.append(l, 0, at).append(ids[i]);
                        if (needed >= 0) sb.append('\t').append(ids[needed]);
                        else sb.append(l, at + 1, l.length());
                        sb.append('\n');
                    }
                }
            }
            return sb.toString();
        }

        private static String field(String s) {
            String c = cleanText(s, MAX_NAME);
            return c.isEmpty() ? "-" : c;
        }

        boolean writePlan(File file, String plan) {
            // The name of the folder in Mods is needed byte by byte, usableName() made sure that it survives this.
            return writeFile(file, plan.getBytes(StandardCharsets.UTF_8), false);
        }

        // ---- Reading the folder ----

        /** With {@code reader} null only names and saved results are used, which is quick. Otherwise call it in the background. */
        Scan scan(Folders at, Reader reader, boolean again) {
            File[] top = at.mods.listFiles();
            if (top == null) {
                return new Scan(at, false, reader != null, false, new ArrayList<FileMod>(), new ArrayList<Trainer>());
            }
            List<String> names = new ArrayList<>();
            File exeDir = null;
            for (File f : top) {
                String n = f.getName();
                if (n.startsWith(".") || !f.isDirectory()) continue;
                if (!n.equalsIgnoreCase(EXE_DIR)) names.add(n);
                else if (exeDir == null || n.equals(EXE_DIR)) exeDir = f;
            }
            sort(names);
            boolean cut = names.size() > MAX_FILE_MODS;
            if (cut) names = new ArrayList<>(names.subList(0, MAX_FILE_MODS));

            List<FileMod> files = new ArrayList<>();
            int[] left = { MAX_COUNTED };
            for (String n : names) {
                boolean usable = usableName(n);
                files.add(reader == null ? new FileMod(n, usable, -1, 0, false) : count(new File(at.mods, n), usable, left));
            }

            List<String> trainerNames = new ArrayList<>();
            String[] inExe = exeDir == null ? null : exeDir.list();
            if (inExe != null) for (String n : inExe) if (isTrainer(n)) trainerNames.add(n);
            sort(trainerNames);
            List<Trainer> trainers = new ArrayList<>();
            Set<String> used = new HashSet<>();
            int text = 0;
            int features = 0;
            for (String n : trainerNames) {
                File f = new File(exeDir, n);
                if (!f.isFile()) continue;
                if (trainers.size() == MAX_TRAINERS) {
                    cut = true;
                    break;
                }
                used.add(cacheName(n));
                Trainer t = trainer(f, at, reader, again);
                if (text + t.text > MAX_ALL_TEXT || features + t.features.size() > MAX_ALL_FEATURES) {
                    t = failed(n, t.kind, ERR_TEXT);
                }
                for (Trainer other : trainers) {
                    if (t.caveMeets(other)) {
                        t = failed(n, t.kind, ERR_CAVE);
                        break;
                    }
                }
                text += t.text;
                features += t.features.size();
                trainers.add(t);
            }
            if (reader != null) removeOldCache(at.cache, used);
            Scan s = new Scan(at, true, reader != null, cut, files, trainers);
            keepOrder(s.fileNames());
            return s;
        }

        private static boolean isTrainer(String name) {
            String n = name.toLowerCase(Locale.ROOT);
            return !n.startsWith(".") && (n.endsWith(".exe") || n.endsWith(".ct") || n.endsWith(".cetrainer"));
        }

        private static FileMod count(File dir, boolean usable, int[] left) {
            final int[] files = { 0 };
            final long[] bytes = { 0 };
            final boolean[] more = { false };
            try {
                Files.walkFileTree(dir.toPath(), EnumSet.noneOf(FileVisitOption.class), MAX_DEPTH, new SimpleFileVisitor<Path>() {
                    @Override public FileVisitResult visitFile(Path p, BasicFileAttributes a) {
                        if (!a.isRegularFile() || p.getFileName().toString().startsWith(".")) return FileVisitResult.CONTINUE;
                        if (left[0] <= 0) {
                            more[0] = true;
                            return FileVisitResult.TERMINATE;
                        }
                        left[0]--;
                        files[0]++;
                        bytes[0] += a.size();
                        return FileVisitResult.CONTINUE;
                    }
                    @Override public FileVisitResult visitFileFailed(Path p, IOException e) { return FileVisitResult.CONTINUE; }
                    @Override public FileVisitResult postVisitDirectory(Path p, IOException e) { return FileVisitResult.CONTINUE; }
                });
            } catch (IOException | RuntimeException e) {
                more[0] = true; // the size is only information, the mod itself stays usable
            }
            return new FileMod(dir.getName(), usable, files[0], bytes[0], more[0]);
        }

        // ---- Trainers ----

        private Trainer trainer(File f, Folders at, Reader reader, boolean again) {
            String name = f.getName();
            File saved = new File(at.cache, cacheName(name));
            int slot = TrainerReader.slotFor(f);
            String key = cacheKey(f, at.gameExe, slot);
            if (!again) {
                Trainer t = loadCache(saved, key, name);
                if (t != null) return t;
            }
            if (reader == null) return new Trainer(name, kindOf(name), "", true, Collections.<Feature>emptyList());
            Trainer t = f.length() > MAX_TRAINER_SIZE ? failed(name, kindOf(name), ERR_SIZE) : read(f, at.gameExe, slot, reader);
            // A file that is still being copied is read again next time.
            if (key.equals(cacheKey(f, at.gameExe, slot))) saveCache(saved, key, t);
            return t;
        }

        private static Trainer failed(String name, String kind, String error) {
            return new Trainer(name, kind, error, false, Collections.<Feature>emptyList());
        }

        private static String kindOf(String name) {
            return name.substring(name.lastIndexOf('.') + 1).toUpperCase(Locale.ROOT);
        }

        /** On its own thread, so that a parser that never ends or runs out of stack costs one trainer and not the menu. */
        private Trainer read(File f, File gameExe, int slot, Reader reader) {
            String name = f.getName();
            final TrainerReader.Result[] result = new TrainerReader.Result[1];
            final Throwable[] error = new Throwable[1];
            Thread t = new Thread(null, () -> {
                try {
                    result[0] = reader.read(f, gameExe, slot);
                } catch (Throwable e) {
                    error[0] = e;
                }
            }, "mods-reader", 4L << 20);
            t.setDaemon(true);
            t.setPriority(Thread.MIN_PRIORITY);
            t.start();
            try {
                t.join(readLimitMs);
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
            if (t.isAlive()) {
                t.interrupt();
                log.warn("Trainer not read in time: " + cleanText(name, MAX_NAME));
                return failed(name, kindOf(name), ERR_TIME);
            }
            if (error[0] != null || result[0] == null) {
                log.warn("Trainer not read: " + cleanText(name, MAX_NAME) + ": " + error[0]);
                return failed(name, kindOf(name), ERR_READ);
            }
            try {
                return convert(name, result[0]);
            } catch (RuntimeException e) {
                log.warn("Trainer result not usable: " + cleanText(name, MAX_NAME) + ": " + e);
                return failed(name, kindOf(name), ERR_READ);
            }
        }

        private static Trainer convert(String name, TrainerReader.Result r) {
            String kind = cleanText(r.kind, 40);
            if (kind.isEmpty()) kind = kindOf(name);
            String error = cleanText(r.error, MAX_NOTE);
            FeatureList list = new FeatureList(name);
            if (r.features != null) {
                for (TrainerReader.Feature f : r.features) {
                    if (f != null) list.add(f.name, f.note, f.supported, f.hidden, f.lines);
                    else list.add("", "", false, true, null); // the others count on their numbers
                }
            }
            list.checkNeeds();
            if (list.tooMuch) return failed(name, kind, ERR_TEXT);
            return new Trainer(name, kind, error, false, list.features);
        }

        /** Builds the features of one trainer from untrusted input: the reader's result or a saved one. */
        private static final class FeatureList {
            final List<Feature> features = new ArrayList<>();
            boolean tooMuch;
            private final String file;
            private final Map<String, Integer> seen = new HashMap<>();
            private int text;

            FeatureList(String file) { this.file = file; }

            void add(String rawName, String rawNote, boolean supported, boolean hidden, List<String> rawLines) {
                if (features.size() == MAX_FEATURES) {
                    tooMuch = true;
                    return;
                }
                String name = cleanText(rawName, MAX_NAME);
                String note = cleanText(rawNote, MAX_NOTE);
                Integer before = seen.get(name);
                int number = before == null ? 0 : before + 1;
                seen.put(name, number);
                List<String> lines = new ArrayList<>();
                if (supported) {
                    String problem = null;
                    if (rawLines == null || rawLines.isEmpty()) problem = NOTE_EMPTY;
                    else if (rawLines.size() > MAX_LINES) problem = NOTE_LINES;
                    else {
                        for (String l : rawLines) {
                            if (!goodLine(l)) {
                                problem = NOTE_LINES;
                                break;
                            }
                            text += l.length();
                            if (text > MAX_TRAINER_TEXT) {
                                tooMuch = true;
                                return;
                            }
                            lines.add(l);
                        }
                    }
                    if (problem != null) {
                        supported = false;
                        note = problem;
                        lines.clear();
                    }
                }
                features.add(new Feature(file + "/" + number + "/" + name, name, note, supported, hidden,
                    Collections.unmodifiableList(lines)));
            }

            /**
             * Keeps the features whose needed parts can all be used. It starts with those that need nothing and goes on
             * with those that need only these, so features that need each other in a circle are never reached.
             */
            void checkNeeds() {
                int n = features.size();
                int[][] needs = new int[n][];
                int[] open = new int[n];
                List<List<Integer>> users = new ArrayList<>();
                for (int i = 0; i < n; i++) users.add(new ArrayList<Integer>());
                for (int i = 0; i < n; i++) {
                    Set<Integer> own = new LinkedHashSet<>();
                    for (String l : features.get(i).lines) if (neededBy(l) >= 0) own.add(neededBy(l));
                    needs[i] = new int[own.size()];
                    int k = 0;
                    for (int needed : own) {
                        needs[i][k++] = needed;
                        if (needed < n) users.get(needed).add(i);
                    }
                    open[i] = k; // one that points past the end is never answered
                }
                boolean[] good = new boolean[n];
                List<Integer> next = new ArrayList<>();
                for (int i = 0; i < n; i++) if (features.get(i).supported && open[i] == 0) next.add(i);
                for (int k = 0; k < next.size(); k++) {
                    good[next.get(k)] = true;
                    for (int user : users.get(next.get(k))) {
                        if (--open[user] == 0 && features.get(user).supported) next.add(user);
                    }
                }
                List<Feature> all = new ArrayList<>(features);
                for (int i = 0; i < n; i++) {
                    Feature f = all.get(i);
                    if (good[i] || !f.supported) continue;
                    // The reason of the part that does not work says more than "it needs another part".
                    int part = i;
                    for (int step = 0; step < 16 && part < n && all.get(part).supported; step++) part = firstMissing(needs[part], good);
                    String reason = part < n && !all.get(part).supported ? all.get(part).note : "";
                    features.set(i, new Feature(f.key, f.name, reason.isEmpty() ? NOTE_NEEDS : reason, false, f.hidden,
                        Collections.<String>emptyList()));
                }
            }

            private static int firstMissing(int[] needs, boolean[] good) {
                for (int n : needs) if (n >= good.length || !good[n]) return n;
                return good.length;
            }
        }

        // ---- Checks ----

        /** One line of a feature as the contract describes it. A line break in it would be a line of its own in the plan. */
        static boolean goodLine(String l) {
            if (l == null || l.length() > MAX_TRAINER_TEXT) return false;
            String[] f = l.split("\t", -1);
            if (f.length < 3 || !f[1].equals("@")) return false;
            switch (f[0]) {
                case "needs":
                    return f.length == 3 && f[2].matches("@[0-9]{1,4}");
                case "data":
                    return f.length == 6 && (f[2].equals("once") || f[2].equals("hold")) && number(f[3]) >= 0
                        && offsets(f[4]) && bytes(f[5]) > 0 && bytes(f[5]) <= MAX_VALUE;
                case "code":
                    return f.length == 5 && number(f[2]) >= 0 && bytes(f[3]) > 0 && bytes(f[3]) == bytes(f[4]);
                case "cave": {
                    long va = number(f[2]);
                    int n = f.length == 4 ? bytes(f[3]) : 0;
                    return n > 0 && va >= CAVE_FIRST && va + n <= CAVE_END;
                }
                default:
                    return false;
            }
        }

        /** Number of the feature that a checked "needs" line asks for, -1 for the other lines. */
        private static int neededBy(String l) {
            return l.startsWith("needs\t") ? Integer.parseInt(l.substring(l.lastIndexOf('@') + 1)) : -1;
        }

        /** 1 to 8 hex digits, or -1. */
        private static long number(String s) {
            return s.length() <= 8 && hex(s) ? Long.parseLong(s, 16) : -1;
        }

        private static boolean offsets(String s) {
            if (s.equals("-")) return true;
            String[] parts = s.split(",", -1);
            if (parts.length > MAX_OFFSETS) return false;
            for (String p : parts) if (number(p) < 0) return false;
            return true;
        }

        private static int bytes(String s) { return s.length() % 2 == 0 && hex(s) ? s.length() / 2 : 0; }

        private static boolean hex(String s) {
            for (int i = 0; i < s.length(); i++) {
                char c = s.charAt(i);
                if (!(c >= '0' && c <= '9' || c >= 'a' && c <= 'f' || c >= 'A' && c <= 'F')) return false;
            }
            return !s.isEmpty();
        }

        /** The plan carries the folder name as it is, so a name that would not arrive unchanged cannot be used. */
        static boolean usableName(String n) {
            if (n.isEmpty() || n.equals(".") || n.equals("..")) return false;
            for (int i = 0; i < n.length(); i++) {
                char c = n.charAt(i);
                if (c < 0x20 || c == 0x7F || c == '/' || c == '\\') return false;
            }
            CharsetEncoder utf8 = StandardCharsets.UTF_8.newEncoder();
            try {
                ByteBuffer b = utf8.encode(java.nio.CharBuffer.wrap(n));
                return b.remaining() > 0;
            } catch (CharacterCodingException e) {
                return false; // half a surrogate pair: Android could not decode the real name
            }
        }

        /** One line of text without characters that break the plan or hide what a name really says. */
        static String cleanText(String s, int max) {
            if (s == null) return "";
            StringBuilder sb = new StringBuilder(Math.min(s.length(), max));
            for (int i = 0; i < s.length() && sb.length() < max; ) {
                int c = s.codePointAt(i);
                i += Character.charCount(c);
                boolean line = Character.isISOControl(c) || c == 0x2028 || c == 0x2029;
                boolean direction = c >= 0x202A && c <= 0x202E || c >= 0x2066 && c <= 0x2069 || c == 0xFEFF;
                if (direction) continue;
                if (line || c == ' ') {
                    if (sb.length() > 0 && sb.charAt(sb.length() - 1) != ' ') sb.append(' ');
                } else if (c >= 0xD800 && c <= 0xDFFF) {
                    sb.append('?');
                } else {
                    sb.appendCodePoint(c);
                }
            }
            return sb.toString().trim();
        }

        private static void sort(List<String> names) {
            Collections.sort(names, (a, b) -> {
                int d = a.compareToIgnoreCase(b);
                return d != 0 ? d : a.compareTo(b);
            });
        }

        // ---- Saved results: one text file per trainer, with a checksum in the last line ----

        static String cacheName(String trainer) {
            try {
                byte[] d = MessageDigest.getInstance("SHA-256").digest(trainer.getBytes(StandardCharsets.UTF_8));
                StringBuilder sb = new StringBuilder("trainer_");
                for (int i = 0; i < 8; i++) sb.append(String.format(Locale.ROOT, "%02x", d[i]));
                return sb.append(".txt").toString();
            } catch (java.security.NoSuchAlgorithmException e) {
                throw new IllegalStateException(e);
            }
        }

        private String cacheKey(File trainer, File exe, int slot) {
            return "key\t" + stamp + "\t" + cleanText(trainer.getName(), MAX_NAME) + "\t" + trainer.length() + "\t"
                + trainer.lastModified() + "\t" + exe.length() + "\t" + exe.lastModified() + "\t"
                + slot; // it can change when another trainer comes into the folder
        }

        private void saveCache(File file, String key, Trainer t) {
            StringBuilder sb = new StringBuilder(t.text + 4096);
            sb.append(CACHE_HEADER).append('\n').append(key).append('\n');
            sb.append("trainer\t").append(t.kind).append('\t').append(t.error).append('\n');
            for (Feature f : t.features) {
                sb.append("feature\t").append(f.supported ? '1' : '0').append('\t').append(f.hidden ? '1' : '0')
                  .append('\t').append(f.name).append('\t')
                  .append(f.note).append('\n');
                for (String l : f.lines) sb.append(l).append('\n');
            }
            byte[] body = sb.toString().getBytes(StandardCharsets.UTF_8);
            byte[] end = ("end\t" + checksum(body, body.length) + "\n").getBytes(StandardCharsets.US_ASCII);
            byte[] all = java.util.Arrays.copyOf(body, body.length + end.length);
            System.arraycopy(end, 0, all, body.length, end.length);
            if (!writeFile(file, all, false)) log.warn("Trainer result not saved: " + file);
        }

        private static String checksum(byte[] data, int len) {
            CRC32 crc = new CRC32();
            crc.update(data, 0, len);
            return String.format(Locale.ROOT, "%08x", crc.getValue());
        }

        /** Null when there is no result for exactly this file, or when the result is damaged. */
        private Trainer loadCache(File file, String key, String name) {
            if (!file.isFile() || file.length() > 4L * MAX_TRAINER_TEXT) return null;
            try {
                byte[] all = Files.readAllBytes(file.toPath());
                int body = all.length - ("end\t".length() + 8 + 1);
                if (body <= 0) return null;
                String end = new String(all, body, all.length - body, StandardCharsets.US_ASCII);
                if (!end.equals("end\t" + checksum(all, body) + "\n")) return null;
                String[] lines = new String(all, 0, body, StandardCharsets.UTF_8).split("\n");
                if (lines.length < 3 || !lines[0].equals(CACHE_HEADER) || !lines[1].equals(key)) return null;
                String[] head = lines[2].split("\t", -1);
                if (head.length != 3 || !head[0].equals("trainer")) return null;
                FeatureList list = new FeatureList(name);
                for (int i = 3; i < lines.length; ) {
                    String[] f = lines[i++].split("\t", -1);
                    if (f.length != 5 || !f[0].equals("feature")) return null;
                    List<String> own = new ArrayList<>();
                    while (i < lines.length && !lines[i].startsWith("feature\t")) own.add(lines[i++]);
                    list.add(f[3], f[4], f[1].equals("1"), f[2].equals("1"), own);
                }
                list.checkNeeds();
                if (list.tooMuch) return null;
                return new Trainer(name, cleanText(head[1], 40), cleanText(head[2], MAX_NOTE), false, list.features);
            } catch (IOException | RuntimeException e) {
                return null;
            }
        }

        private static void removeOldCache(File dir, Set<String> used) {
            String[] names = dir.list();
            if (names == null) return;
            for (String n : names) {
                if (n.startsWith("trainer_") && !used.contains(n)) new File(dir, n).delete();
            }
        }

        // ---- Files ----

        /** Writes beside the target and renames, so that a reader sees the old or the new file, never half of one. */
        private boolean writeFile(File file, byte[] data, boolean sync) {
            File dir = file.getParentFile();
            if (dir != null && !dir.isDirectory()) dir.mkdirs();
            File tmp = new File(dir, file.getName() + ".tmp." + tmpTag);
            try (FileOutputStream out = new FileOutputStream(tmp, false)) {
                out.write(data);
                out.flush();
                if (sync) {
                    try { out.getFD().sync(); } catch (IOException ignored) {}
                }
            } catch (IOException e) {
                tmp.delete();
                return false;
            }
            try {
                Files.move(tmp.toPath(), file.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
                return true;
            } catch (IOException | RuntimeException e) {
                tmp.delete();
                return false;
            }
        }
    }
}
