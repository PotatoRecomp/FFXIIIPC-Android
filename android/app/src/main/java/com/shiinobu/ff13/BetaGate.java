package com.shiinobu.ff13;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.lang.reflect.Method;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.Locale;

/**
 * Remote Beta lifecycle gate matching the re4wii-android / BullyWii-Android convention.
 *
 * - Normal Beta (BuildConfig.BETA && BETA_TRACK empty):
 *   Reads beta-channel.json from shiinobu/ff13-beta-android.
 *   404 or offline leaves the Beta playable until a check observes {"enabled": false} or
 *   {"min_beta": N} > VERSION_CODE. Once ended, LauncherActivity persists betaEnded so
 *   going offline cannot reopen an expired Beta.
 * - Private Test Track (BuildConfig.BETA && !BETA_TRACK.isEmpty()):
 *   Reads beta-channel-<track>.json and runs ONLY while online and open (404 / offline = locked).
 * - Release (!BuildConfig.BETA):
 *   Never locked by BetaGate.
 *
 * Local testing override: adb shell setprop debug.ff13.beta_url http://127.0.0.1:8080/beta-channel.json
 */
public final class BetaGate {
    public static final String RELEASE_VERSION = "1.0";
    private static final int TIMEOUT_MS = 10000;
    private static final String TRACK_CLOSED = "This closed test has ended. Thanks for testing!";

    private static final String BETA_STATUS_URL =
        "https://raw.githubusercontent.com/shiinobu/ff13-beta-android/main/beta-channel"
            + (BuildConfig.BETA_TRACK.isEmpty() ? "" : "-" + BuildConfig.BETA_TRACK.toLowerCase(Locale.US))
            + ".json";

    private BetaGate() {}

    public static boolean isBeta() {
        return BuildConfig.BETA;
    }

    public static boolean isPrivateTrack() {
        return BuildConfig.BETA && !BuildConfig.BETA_TRACK.isEmpty();
    }

    public static String displayVersion() {
        if (!BuildConfig.BETA) {
            return "v" + BuildConfig.VERSION_NAME;
        }
        if (!BuildConfig.BETA_LABEL.isEmpty()) {
            return BuildConfig.BETA_LABEL;
        }
        if (!BuildConfig.BETA_TRACK.isEmpty()) {
            return "Beta " + BuildConfig.VERSION_CODE + " (" + BuildConfig.BETA_TRACK + ")";
        }
        return "Beta " + BuildConfig.VERSION_CODE;
    }

    public static String buildTag() {
        String flavor = BuildConfig.PGO_RECORDER
            ? "ThinLTO+PGO-Rec"
            : (BuildConfig.PGO_BUILD ? "PGO+ThinLTO" : "Standard");
        return displayVersion() + " · " + flavor;
    }

    /**
     * Check remote beta-channel status (call off UI thread).
     * Returns null while the Beta may run, or a user-facing lock reason if ended/too old.
     */
    public static String check() throws IOException {
        if (!BuildConfig.BETA) return null;
        String urlStr = debugProperty("debug.ff13.beta_url", BETA_STATUS_URL);
        if (urlStr.isEmpty()) return null;

        HttpURLConnection conn = open(urlStr);
        try {
            int code = conn.getResponseCode();
            if (code == HttpURLConnection.HTTP_NOT_FOUND) {
                return BuildConfig.BETA_TRACK.isEmpty() ? null : TRACK_CLOSED;
            }
            if (code != HttpURLConnection.HTTP_OK) {
                throw new IOException("GitHub answered HTTP " + code);
            }
            JSONObject status = new JSONObject(readAll(conn.getInputStream()));
            if (!status.optBoolean("enabled", true)) {
                return status.optString("message",
                    BuildConfig.BETA_TRACK.isEmpty()
                        ? "This Beta has been switched off. Please upgrade to the latest release."
                        : TRACK_CLOSED);
            }
            int minBeta = status.optInt("min_beta", 0);
            if (minBeta > 0 && BuildConfig.VERSION_CODE < minBeta) {
                return status.optString("min_beta_message",
                    "This Beta (" + displayVersion() + ") is too old. Please install Beta " + minBeta + " or newer.");
            }
            return null;
        } catch (JSONException e) {
            throw new IOException("Unreadable beta-channel.json: " + e.getMessage());
        } finally {
            conn.disconnect();
        }
    }

    private static HttpURLConnection open(String urlStr) throws IOException {
        HttpURLConnection conn = (HttpURLConnection) new URL(urlStr).openConnection();
        conn.setConnectTimeout(TIMEOUT_MS);
        conn.setReadTimeout(TIMEOUT_MS);
        conn.setUseCaches(false);
        conn.setRequestProperty("User-Agent", "FF13-Recomp/" + BuildConfig.VERSION_NAME);
        return conn;
    }

    private static String readAll(InputStream in) throws IOException {
        ByteArrayOutputStream baos = new ByteArrayOutputStream();
        byte[] buf = new byte[4096];
        int n;
        while ((n = in.read(buf)) > 0) {
            baos.write(buf, 0, n);
            if (baos.size() > 256 * 1024) break;
        }
        return new String(baos.toByteArray(), StandardCharsets.UTF_8);
    }

    static String debugProperty(String key, String fallback) {
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            Method get = sp.getMethod("get", String.class, String.class);
            String v = (String) get.invoke(null, key, "");
            if (v != null && !v.trim().isEmpty()) return v.trim();
        } catch (Throwable ignored) {
        }
        return fallback;
    }
}
