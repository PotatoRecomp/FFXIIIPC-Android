package com.shiinobu.ff13;

import java.io.IOException;
import java.nio.charset.Charset;
import java.util.Locale;
import java.util.Map;

/** Recognizes programs whose contents are packed or encrypted, and who made a trainer. It never tries to open them. */
final class TrainerGuard {
    private static final Charset LATIN1 = Charset.forName("ISO-8859-1");
    private static final long SEARCH_LIMIT = 96L << 20;
    private static final double NOISE = 7.2;

    /** Text in the file, name of the product. A text alone proves nothing: it only names what the shape already shows. */
    private static final String[][] MARKS = {
        {"Enigma Protector", "Enigma Protector"},
        {"enigmaprotector.com", "Enigma Protector"},
        {"VMProtect", "VMProtect"},
        {"Themida", "Themida"},
        {"WinLicense", "WinLicense"},
        {"Obsidium", "Obsidium"},
        {"ASProtect", "ASProtect"},
        {"SafeEngine", "Safengine"},
        {"UPX!", "UPX"},
    };

    /** Start of a section name, name of the product. */
    private static final String[][] SECTIONS = {
        {".enigma", "Enigma Protector"}, {".vmp", "VMProtect"}, {".themida", "Themida"}, {".winlice", "WinLicense"},
        {"upx", "UPX"}, {".aspack", "ASPack"}, {".adata", "ASPack"}, {"pec1", "PECompact"}, {"pec2", "PECompact"},
        {".mpress", "MPRESS"}, {".petite", "Petite"}, {".nsp", "NsPack"}, {".perplex", "Perplex"}, {".sforce", "StarForce"},
        {".bind", "SteamStub"}, {"obsidium", "Obsidium"},
    };

    /** Names that tools which scramble .NET programs leave behind, name of the product. */
    private static final String[][] SCRAMBLERS = {
        {"ConfusedByAttribute", "ConfuserEx"}, {"SmartAssembly.Attributes", "SmartAssembly"}, {"DotfuscatorAttribute", "Dotfuscator"},
        {"BabelObfuscatorAttribute", "Babel Obfuscator"}, {"ProtectedWithCryptoObfuscator", "Crypto Obfuscator"},
        {"ObfuscatedByGoliath", "Goliath"},
    };

    private TrainerGuard() {
    }

    /** Signs of installer kits. They carry other files, so what they install stays unknown. */
    private static final String[] KITS = {"Nullsoft.NSIS", "Inno Setup", "WixBundle", "7zS.sfx", "Squirrel.Windows"};

    /** Beginnings of files inside the file. The text of the DOS header is in every program once. */
    private static final String[] CARGO = {"PK\3\4", "7z\u00BC\u00AF\u0027\u001C", "MSCF\0\0\0\0", "Rar!\u001A\u0007",
        "This program cannot be run in DOS mode"};

    /**
     * Name of the protection, "" when the contents are packed or protected by something unknown, null when the program
     * looks open. Without "shape" only the names of the sections count.
     */
    static String protection(TrainerPe pe, boolean shape) throws IOException {
        for (TrainerPe.Section s : pe.sections) {
            String n = s.name.toLowerCase(Locale.ROOT);
            for (String[] m : SECTIONS) if (n.startsWith(m[0])) return m[1];
        }
        if (!shape || !closed(pe)) return null;
        byte[][] texts = new byte[MARKS.length][];
        for (int i = 0; i < texts.length; i++) texts[i] = MARKS[i][0].getBytes(LATIN1);
        int[] seen = pe.find(texts, SEARCH_LIMIT);
        for (int i = 0; i < seen.length; i++) if (seen[i] > 0) return MARKS[i][1];
        return "";
    }

    /** Name of the tool that scrambled a .NET program, null without a sign of one. */
    static String scrambler(TrainerPe pe) throws IOException {
        byte[][] texts = new byte[SCRAMBLERS.length][];
        for (int i = 0; i < texts.length; i++) texts[i] = SCRAMBLERS[i][0].getBytes(LATIN1);
        int[] seen = pe.find(texts, SEARCH_LIMIT);
        for (int i = 0; i < seen.length; i++) if (seen[i] > 0) return SCRAMBLERS[i][1];
        return null;
    }

    /** What to say about a program that can be read but changes nothing in this game. */
    static String nothingInside(TrainerPe pe) throws IOException {
        Map<String, String> v = pe.version();
        String product = TrainerPlan.clean(v.get("ProductName"), 60);
        String about = TrainerPlan.clean(v.get("FileDescription"), 60);
        String name = product.isEmpty() ? about : product;
        String setup = null;
        for (String k : new String[] {"FileDescription", "ProductName", "InternalName", "OriginalFilename"}) {
            String low = TrainerPlan.clean(v.get(k), 200).toLowerCase(Locale.ROOT);
            if (setup == null && (low.contains("setup") || low.contains("install") || low.contains("download"))) {
                setup = k.equals("FileDescription") || k.equals("ProductName") ? TrainerPlan.clean(v.get(k), 60) : name;
            }
        }
        byte[][] texts = new byte[KITS.length + CARGO.length][];
        for (int i = 0; i < texts.length; i++) {
            texts[i] = (i < KITS.length ? KITS[i] : CARGO[i - KITS.length]).getBytes(LATIN1);
        }
        int[] seen = pe.find(texts, SEARCH_LIMIT);
        boolean kit = false;
        boolean cargo = pe.attachment() > 1 << 16;
        for (int i = 0; i < seen.length; i++) {
            if (i < KITS.length) kit |= seen[i] > 0;
            else cargo |= seen[i] > (i == seen.length - 1 ? 1 : 0);
        }
        if (setup == null && !kit) {
            return (name.isEmpty() ? "No" : name + ": no") + " memory changes for this game found in this file";
        }
        if (setup == null || setup.isEmpty()) setup = name.isEmpty() ? "Installer" : name;
        /* "No cheats inside" is only said when nothing is packed inside that could hold some. */
        return kit || cargo ? setup + ": an installer. What it installs is packed inside and cannot be read"
                : setup + ": only an installer, there are no cheats inside this file";
    }

    /** Compilers name their sections, import many functions and leave code readable. Protectors do none of it. */
    private static boolean closed(TrainerPe pe) throws IOException {
        long total = 0;
        long noisy = 0;
        int nameless = 0;
        boolean entryNoisy = false;
        for (TrainerPe.Section s : pe.sections) {
            if (s.name.isEmpty()) nameless++;
            /* Pictures and music in the resources are noise in every program. */
            if (s.name.equalsIgnoreCase(".rsrc") || s.rsize < 4096) continue;
            double e = pe.entropy(s);
            total += s.rsize;
            if (e > NOISE) {
                noisy += s.rsize;
                entryNoisy |= pe.entry >= s.va && pe.entry < s.va + s.vsize || s.executable();
            }
        }
        if (total == 0) return false;
        boolean mostlyNoise = noisy * 2 > total;
        boolean fewImports = pe.imports.size() < 12 || pe.importDlls >= 3 && pe.imports.size() < pe.importDlls * 2;
        return mostlyNoise && (entryNoisy || fewImports || nameless * 2 > pe.sections.size());
    }

    /** "Cheat Happens" from the version information, null when it does not say who made the trainer. */
    static String maker(TrainerPe pe) throws IOException {
        Map<String, String> v = pe.version();
        for (String k : new String[] {"ProductName", "FileDescription"}) {
            String s = TrainerPlan.clean(v.get(k), 60);
            String low = s.toLowerCase(Locale.ROOT);
            if (low.endsWith(" trainer") && low.length() > 11 && !low.startsWith("final fantasy")) {
                return s.substring(0, s.length() - 8).trim();
            }
        }
        String c = TrainerPlan.clean(v.get("CompanyName"), 60);
        return c.length() < 2 || c.toLowerCase(Locale.ROOT).startsWith("microsoft") ? null : c;
    }
}
