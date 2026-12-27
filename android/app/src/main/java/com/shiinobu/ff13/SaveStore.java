package com.shiinobu.ff13;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

/**
 * The save files of the game: list, back up, restore, import. File code without Android classes, tested on a PC.
 *
 * ffxiiiimg.exe names them ff13-%02d.dat in SquareEnix/FinalFantasyXIII/save. A file starts with two 32-bit values
 * and then the text of the load menu: chapter, empty line, place, "Play Time: hhh:mm:ss". Nothing here changes the
 * content of a save, files are only copied as a whole.
 */
final class SaveStore {
    static final String GAME_DIR = "SquareEnix/FinalFantasyXIII/save";
    private static final Pattern NAME = Pattern.compile("ff13-(\\d\\d)\\.dat");
    private static final Pattern PLAY_TIME = Pattern.compile("Play Time: (\\d+:\\d\\d:\\d\\d)");
    private static final int TEXT_AT = 8;
    private static final int TEXT_MAX = 512;
    /** A save of the PC version has 300,600 bytes. */
    private static final int MIN_SIZE = 64 * 1024;
    private static final int MAX_SIZE = 4 * 1024 * 1024;

    static final class Slot {
        final String name;
        final String chapter;
        final String place;
        final String playTime;
        final long modified;

        Slot(String name, String chapter, String place, String playTime, long modified) {
            this.name = name;
            this.chapter = chapter;
            this.place = place;
            this.playTime = playTime;
            this.modified = modified;
        }

        /** The number the game shows, 1 for ff13-00.dat. */
        int number() { return Integer.parseInt(name.substring(5, 7)) + 1; }
    }

    private final File saves;
    private final File backups;

    /** @param saves the Saves folder of the workspace, @param backups where the zip files go */
    SaveStore(File saves, File backups) {
        this.saves = new File(saves, GAME_DIR);
        this.backups = backups;
    }

    List<Slot> slots() {
        List<Slot> out = new ArrayList<>();
        for (File f : files(saves, NAME)) {
            try {
                Slot s = parse(f.getName(), readHead(f), f.length(), f.lastModified());
                out.add(s != null ? s : new Slot(f.getName(), null, null, null, f.lastModified()));
            } catch (IOException e) {
                out.add(new Slot(f.getName(), null, null, null, f.lastModified()));
            }
        }
        return out;
    }

    /** Newest first. */
    List<File> backups() {
        List<File> out = files(backups, Pattern.compile("ff13-saves-.*\\.zip"));
        Collections.sort(out, (a, b) -> b.getName().compareTo(a.getName()));
        return out;
    }

    /** Packs every save into a new zip and reads it back. Returns null when there is nothing to pack. */
    File backup(String tag) throws IOException {
        Map<String, byte[]> all = new TreeMap<>();
        Map<String, Long> times = new TreeMap<>();
        for (File f : files(saves, NAME)) {
            all.put(f.getName(), read(f));
            times.put(f.getName(), f.lastModified());
        }
        if (all.isEmpty()) return null;
        if (!backups.isDirectory() && !backups.mkdirs()) throw new IOException("Cannot create " + backups);

        String base = "ff13-saves-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date())
            + (tag == null || tag.isEmpty() ? "" : "-" + tag);
        File zip = new File(backups, base + ".zip");
        for (int i = 2; zip.exists(); i++) zip = new File(backups, base + "-" + i + ".zip");
        File tmp = new File(backups, zip.getName() + ".tmp");
        try {
            try (FileOutputStream raw = new FileOutputStream(tmp); ZipOutputStream out = new ZipOutputStream(raw)) {
                for (Map.Entry<String, byte[]> e : all.entrySet()) {
                    ZipEntry entry = new ZipEntry("Saves/" + GAME_DIR + "/" + e.getKey());
                    entry.setTime(times.get(e.getKey()));
                    out.putNextEntry(entry);
                    out.write(e.getValue());
                    out.closeEntry();
                }
                out.finish();
                raw.getFD().sync();
            }
            Map<String, byte[]> back = unzip(tmp, false, new TreeMap<>());
            if (!back.keySet().equals(all.keySet())) throw new IOException("Backup is incomplete");
            for (String n : all.keySet()) {
                if (!Arrays.equals(all.get(n), back.get(n))) throw new IOException("Backup differs from " + n);
            }
            if (!tmp.renameTo(zip)) throw new IOException("Cannot write " + zip.getName());
        } finally {
            tmp.delete();
        }
        return zip;
    }

    /** Puts the saves of a zip back. Slots that are not in it stay. The present saves are backed up first. */
    List<String> restore(File zip) throws IOException {
        Map<String, Long> times = new TreeMap<>();
        Map<String, byte[]> all = unzip(zip, true, times);
        if (all.isEmpty()) throw new IOException("No FF13 saves in this file");
        backup("before-restore");
        for (Map.Entry<String, byte[]> e : all.entrySet()) put(e.getKey(), e.getValue(), times.get(e.getKey()));
        return new ArrayList<>(all.keySet());
    }

    /**
     * Takes a picked file: a zip with saves, or one save. A save keeps its slot when its name has one, otherwise it
     * goes to the first free slot.
     */
    List<String> importFile(File picked, String pickedName) throws IOException {
        try (InputStream in = new FileInputStream(picked)) {
            if (in.read() == 'P' && in.read() == 'K') return restore(picked);
        }
        byte[] data = read(picked);
        if (parse("ff13-00.dat", data, 0) == null) throw new IOException("Not a save of FF13 for PC (English)");
        Matcher m = pickedName == null ? null : Pattern.compile("ff13-\\d\\d(?!\\d)").matcher(pickedName);
        String name = m != null && m.find() ? m.group() + ".dat" : null;
        for (int i = 0; name == null && i < 100; i++) {
            String n = String.format(Locale.US, "ff13-%02d.dat", i);
            if (!new File(saves, n).exists()) name = n;
        }
        if (name == null) throw new IOException("No free save slot");
        backup("before-import");
        put(name, data, System.currentTimeMillis());
        return Collections.singletonList(name);
    }

    private void put(String name, byte[] data, long modified) throws IOException {
        if (!saves.isDirectory() && !saves.mkdirs()) throw new IOException("Cannot create " + saves);
        File tmp = new File(saves, name + ".tmp");
        try {
            try (FileOutputStream out = new FileOutputStream(tmp)) {
                out.write(data);
                out.getFD().sync();
            }
            if (!Arrays.equals(read(tmp), data)) throw new IOException("Cannot write " + name);
            tmp.setLastModified(modified); // the date in the launcher, only for show when the storage refuses it
            // the old save is only replaced once the new one is complete on the disk
            java.nio.file.Files.move(tmp.toPath(), new File(saves, name).toPath(),
                java.nio.file.StandardCopyOption.REPLACE_EXISTING);
        } finally {
            tmp.delete();
        }
    }

    /** The saves in a zip by file name, whatever folder they are in. {@code check}: every one must be a readable save. */
    private static Map<String, byte[]> unzip(File zip, boolean check, Map<String, Long> times) throws IOException {
        Map<String, byte[]> out = new TreeMap<>();
        try (ZipInputStream in = new ZipInputStream(new FileInputStream(zip))) {
            for (ZipEntry e; (e = in.getNextEntry()) != null; ) {
                String n = e.getName().substring(e.getName().replace('\\', '/').lastIndexOf('/') + 1);
                if (e.isDirectory() || !NAME.matcher(n).matches()) continue;
                byte[] data = readAll(in, n);
                if (check && parse(n, data, 0) == null) throw new IOException(n + " is damaged or not an FF13 save");
                if (out.put(n, data) != null) throw new IOException(n + " is in this file twice");
                times.put(n, e.getTime() > 0 ? e.getTime() : System.currentTimeMillis());
            }
        } catch (IllegalArgumentException e) { // a name that is not valid UTF-8
            throw new IOException("Unreadable zip file", e);
        }
        return out;
    }

    /** Null when this is not a save. */
    static Slot parse(String name, byte[] data, long modified) {
        return parse(name, data, data.length, modified);
    }

    /** {@code data}: at least the first TEXT_AT + TEXT_MAX bytes of a file with {@code size} bytes. */
    private static Slot parse(String name, byte[] data, long size, long modified) {
        if (size < MIN_SIZE || size > MAX_SIZE || data.length < TEXT_AT + TEXT_MAX) return null;
        int end = TEXT_AT;
        while (end < TEXT_AT + TEXT_MAX && data[end] != 0) end++;
        // 0x81..0x9F lead a two-byte symbol of the game's font, for example the dash in the place name
        StringBuilder text = new StringBuilder();
        for (int i = TEXT_AT; i < end; i++) {
            int c = data[i] & 0xFF;
            if (c >= 0x81 && c <= 0x9F && i + 1 < end) {
                text.append('-');
                i++;
            } else {
                text.append(new String(data, i, 1, StandardCharsets.ISO_8859_1));
            }
        }
        Matcher time = PLAY_TIME.matcher(text);
        if (!time.find()) return null;
        List<String> lines = new ArrayList<>();
        for (String l : text.substring(0, time.start()).split("\n")) {
            if (!l.trim().isEmpty()) lines.add(l.trim());
        }
        return new Slot(name, lines.isEmpty() ? "" : lines.get(0),
            lines.size() < 2 ? "" : lines.get(lines.size() - 1), time.group(1), modified);
    }

    private static List<File> files(File dir, Pattern name) {
        List<File> out = new ArrayList<>();
        File[] all = dir.listFiles();
        if (all != null) {
            for (File f : all) if (f.isFile() && name.matcher(f.getName()).matches()) out.add(f);
        }
        Collections.sort(out);
        return out;
    }

    /** The part with the texts, so that a long list of saves opens quickly. */
    private static byte[] readHead(File f) throws IOException {
        byte[] out = new byte[TEXT_AT + TEXT_MAX];
        int len = 0;
        try (InputStream in = new FileInputStream(f)) {
            for (int n; len < out.length && (n = in.read(out, len, out.length - len)) > 0; ) len += n;
        }
        return Arrays.copyOf(out, len);
    }

    private static byte[] read(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) { return readAll(in, f.getName()); }
    }

    private static byte[] readAll(InputStream in, String name) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        for (int n; (n = in.read(buf)) > 0; ) {
            out.write(buf, 0, n);
            if (out.size() > MAX_SIZE) throw new IOException(name + " is too large for a save");
        }
        return out.toByteArray();
    }
}
