package com.shiinobu.ff13;

import java.util.regex.Matcher;
import java.util.regex.Pattern;

/** A published version of the app. */
final class ReleaseInfo {
    private static final int MAX_NOTES = 6;

    final String version; // "1.1", from the tag "v1.1"
    final String apkUrl;
    final long size;
    final String sha256;  // lowercase hex, or null when GitHub lists none
    final String notes;   // the first new things as plain lines, or ""

    ReleaseInfo(String version, String apkUrl, long size, String sha256, String notes) {
        this.version = version;
        this.apkUrl = apkUrl;
        this.size = size;
        this.sha256 = sha256;
        this.notes = notes;
    }

    /** Every release has two APKs. The phone keeps the kind it has. */
    static boolean isApk(String name, boolean armv80) {
        return name.endsWith("-android-arm64.apk") && name.contains("-armv80-") == armv80;
    }

    static String versionOf(String tag) {
        return tag.replaceFirst("^[vV]", "");
    }

    static String shaOf(String digest) {
        return digest.matches("sha256:[0-9a-fA-F]{64}") ? digest.substring(7).toLowerCase(java.util.Locale.US) : null;
    }

    /** "1.10" is newer than "1.9". Anything behind a space, as in "1.0 ARMv8.0", does not count. */
    static boolean isNewer(String remote, String local) {
        String[] a = remote.trim().split(" ")[0].split("\\."), b = local.trim().split(" ")[0].split("\\.");
        for (int i = 0; i < Math.max(a.length, b.length); i++) {
            int x = i < a.length ? number(a[i]) : 0, y = i < b.length ? number(b[i]) : 0;
            if (x != y) return x > y;
        }
        return false;
    }

    private static int number(String part) {
        int value = 0;
        for (int i = 0; i < part.length() && i < 9 && Character.isDigit(part.charAt(i)); i++) {
            value = value * 10 + part.charAt(i) - '0';
        }
        return value;
    }

    /** The list under "What's new" or "Highlights" of the release page, without its markup. */
    static String notesOf(String body) {
        Matcher section = Pattern.compile("(?ms)^##\\s+(?:What.s new|Highlights)\\s*$(.*?)(?=^##\\s|\\z)").matcher(body.replace("\r", ""));
        if (!section.find()) return "";
        StringBuilder out = new StringBuilder();
        Matcher item = Pattern.compile("(?m)^[-*]\\s+(.+)$").matcher(section.group(1));
        for (int n = 0; n < MAX_NOTES && item.find(); n++) {
            String line = item.group(1).replaceAll("\\[([^\\]]*)\\]\\([^)]*\\)", "$1").replaceAll("\\*\\*|`", "").trim();
            if (out.length() > 0) out.append('\n');
            out.append("\u2022 ").append(line);
        }
        return out.toString();
    }
}
