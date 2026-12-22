package com.shiinobu.ff13;

import android.content.res.Resources;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * UI language (English / Indonesian). The English text in the code is the lookup key and the
 * fallback; LangId holds the Indonesian text. Logs, markers and settings always stay in English.
 */
public final class Lang {
    public static final String ENGLISH = "en";
    public static final String INDONESIAN = "id";

    private static final Locale LOCALE_ID = new Locale("in", "ID");
    private static volatile boolean indonesian = false;

    private Lang() {}

    /** Loaded only when Indonesian is active. */
    private static final class Table {
        static final Map<String, String> TEXT = new HashMap<>();
        /** Entries with %s, as patterns that recognise an already formatted English message. */
        static final Map<Pattern, String> TEMPLATES = new HashMap<>();
        static {
            for (int i = 0; i + 1 < LangId.TEXT.length; i += 2) {
                String en = LangId.TEXT[i];
                TEXT.put(en, LangId.TEXT[i + 1]);
                if (en.contains("%s")) {
                    StringBuilder re = new StringBuilder();
                    String[] parts = en.split("%s", -1);
                    for (int p = 0; p < parts.length; p++) {
                        if (p > 0) re.append("(.+?)");
                        re.append(Pattern.quote(parts[p]));
                    }
                    TEMPLATES.put(Pattern.compile(re.toString(), Pattern.DOTALL), LangId.TEXT[i + 1]);
                }
            }
        }
    }

    /** {@code saved} is "en", "id", or empty to follow the device language. */
    static void apply(String saved) {
        indonesian = isIndonesian(saved == null || saved.isEmpty() ? deviceLanguage() : saved);
    }

    public static boolean isIndonesianActive() { return indonesian; }

    /** Android reports Indonesian as "in" (old ISO code) or "id". */
    static boolean isIndonesian(String language) {
        return "id".equalsIgnoreCase(language) || "in".equalsIgnoreCase(language);
    }

    /** System resources, because Android reorders the app's own locale list to match its (English) resources. */
    private static String deviceLanguage() {
        return Resources.getSystem().getConfiguration().getLocales().get(0).getLanguage();
    }

    /** Translates a fixed text. Unknown text is returned unchanged. */
    public static String t(String en) {
        if (!indonesian || en == null) return en;
        String id = Table.TEXT.get(en);
        return id != null ? id : en;
    }

    public static String[] t(String[] en) {
        String[] out = new String[en.length];
        for (int i = 0; i < en.length; i++) out[i] = t(en[i]);
        return out;
    }

    /** Translates a format string, then fills it in. */
    public static String f(String en, Object... args) {
        return String.format(indonesian ? LOCALE_ID : Locale.US, t(en), args);
    }

    /** Translates a finished English message that is also written to the log. */
    public static String msg(String en) {
        if (!indonesian || en == null) return en;
        String id = Table.TEXT.get(en);
        if (id != null) return id;
        for (Map.Entry<Pattern, String> e : Table.TEMPLATES.entrySet()) {
            Matcher m = e.getKey().matcher(en);
            if (!m.matches()) continue;
            Object[] args = new Object[m.groupCount()];
            for (int i = 0; i < args.length; i++) args[i] = t(m.group(i + 1));
            return String.format(LOCALE_ID, e.getValue(), args);
        }
        return en;
    }
}
