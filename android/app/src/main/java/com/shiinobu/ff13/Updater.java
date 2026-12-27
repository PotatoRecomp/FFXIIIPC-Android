package com.shiinobu.ff13;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.provider.Settings;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.net.URLConnection;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;

/**
 * Updates of the release from this project's GitHub releases, after the updater of RE4Wii-Android. The APK goes straight
 * into an install session and has to match the SHA-256 that GitHub lists. Android installs it only when it is signed with
 * the key of this app, and asks the player first.
 *
 * Testing: adb shell setprop debug.ff13.update_url file:///sdcard/latest.json
 */
final class Updater {
    enum State { IDLE, CHECKING, LATEST, AVAILABLE, DOWNLOADING, INSTALLING, FAILED }

    private static final String LATEST = "https://api.github.com/repos/PotatoRecomp/FFXIIIPC-Android/releases/latest";
    private static final String DOWNLOADS = "https://github.com/PotatoRecomp/FFXIIIPC-Android/releases/download/";
    private static final int TIMEOUT_MS = 15_000;
    private static final long CHECK_AGAIN_MS = 60 * 60_000L;

    private static final Handler MAIN = new Handler(Looper.getMainLooper());

    // All of this belongs to the main thread. It survives a rebuilt launcher.
    private static State state = State.IDLE;
    private static ReleaseInfo release;
    private static int percent;
    private static String error = "";
    private static boolean byHand;
    private static boolean waitsForPermission;
    private static Intent confirmation;
    private static long checkedAt;
    private static Runnable listener;

    private static volatile boolean cancelled;

    private Updater() {}

    static State state() { return state; }
    static ReleaseInfo release() { return release; }
    static int percent() { return percent; }
    static String error() { return error; }
    static boolean askedByHand() { return byHand; }
    static void setListener(Runnable r) { listener = r; }
    static void removeListener(Runnable r) { if (listener == r) listener = null; }

    private static String override() { return BetaGate.debugProperty("debug.ff13.update_url", ""); }

    /** The Beta has its own channel (BetaGate). */
    static boolean enabled() { return BuildConfig.ONLINE_UPDATES || !override().isEmpty(); }

    private static void set(State s, String message) {
        state = s;
        error = message;
        if (listener != null) listener.run();
    }

    private static boolean busy() {
        return state == State.CHECKING || state == State.DOWNLOADING || state == State.INSTALLING;
    }

    /** The launcher checks by itself, at most once an hour. Without internet it stays silent. */
    static void check(Context context, boolean askedByPlayer) {
        if (!enabled() || busy()) return;
        long now = SystemClock.elapsedRealtime();
        if (!askedByPlayer && checkedAt != 0 && now - checkedAt < CHECK_AGAIN_MS) return;
        checkedAt = now;
        byHand = askedByPlayer;
        set(State.CHECKING, "");
        Context app = context.getApplicationContext();
        new Thread(() -> {
            ReleaseInfo found = null;
            String failure = null;
            try {
                found = latest();
            } catch (IOException | JSONException | RuntimeException e) {
                failure = String.valueOf(e.getMessage());
            }
            ReleaseInfo r = found;
            String why = failure;
            MAIN.post(() -> {
                if (why != null) {
                    log(app, "Check failed: " + why);
                    set(byHand ? State.FAILED : State.IDLE, "GitHub could not be reached. Check your internet connection.");
                } else if (r != null && ReleaseInfo.isNewer(r.version, BuildConfig.VERSION_NAME)) {
                    log(app, "Version " + r.version + " is available, installed is " + BuildConfig.VERSION_NAME);
                    release = r;
                    set(State.AVAILABLE, "");
                } else {
                    release = null;
                    set(State.LATEST, "");
                }
            });
        }, "ff13-update-check").start();
    }

    /** Null while there is no release, or none with an APK for this phone. */
    private static ReleaseInfo latest() throws IOException, JSONException {
        String test = override();
        URLConnection connection = open(test.isEmpty() ? LATEST : test);
        connection.setRequestProperty("Accept", "application/vnd.github+json");
        if (codeOf(connection) == HttpURLConnection.HTTP_NOT_FOUND) return null;
        JSONObject json = new JSONObject(readAll(connection));
        JSONArray assets = json.getJSONArray("assets");
        boolean armv80 = "armv8-a".equals(BuildConfig.CPU_BASELINE);
        for (int i = 0; i < assets.length(); i++) {
            JSONObject asset = assets.getJSONObject(i);
            if (!ReleaseInfo.isApk(asset.getString("name"), armv80)) continue;
            String url = asset.getString("browser_download_url");
            if (test.isEmpty() && !url.startsWith(DOWNLOADS)) throw new IOException("unexpected download address");
            return new ReleaseInfo(ReleaseInfo.versionOf(json.getString("tag_name")), url, asset.optLong("size", -1),
                ReleaseInfo.shaOf(asset.optString("digest", "")), ReleaseInfo.notesOf(json.optString("body", "")));
        }
        return null;
    }

    /** Asks for the permission to install first, when Android wants it. */
    static void start(Activity activity) {
        if (release == null || busy()) return;
        if (!activity.getPackageManager().canRequestPackageInstalls()) {
            waitsForPermission = true;
            activity.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                Uri.parse("package:" + activity.getPackageName())));
            return;
        }
        waitsForPermission = false;
        cancelled = false;
        percent = 0;
        set(State.DOWNLOADING, "");
        Context app = activity.getApplicationContext();
        ReleaseInfo r = release;
        new Thread(() -> {
            String failure = null;
            try {
                downloadAndInstall(app, r);
            } catch (IOException | RuntimeException e) {
                failure = String.valueOf(e.getMessage());
            }
            String why = failure;
            MAIN.post(() -> {
                if (cancelled) {
                    set(State.AVAILABLE, "");
                } else if (why != null) {
                    log(app, "Download failed: " + why);
                    set(State.FAILED, "The download failed. Check your internet connection and the free space.");
                }
            });
        }, "ff13-update").start();
    }

    /** Back from the settings page: goes on where the player left. */
    static void resume(Activity activity) {
        if (!waitsForPermission) return;
        waitsForPermission = false;
        if (activity.getPackageManager().canRequestPackageInstalls()) start(activity);
    }

    static void cancel() { cancelled = true; }

    /** From UpdateReceiver: Android wants the player to confirm. */
    static void confirm(Context context, Intent intent) {
        confirmation = intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        openConfirmation(context);
    }

    /** Also from the card, for a player who left the question of Android without an answer. */
    static void openConfirmation(Context context) {
        if (confirmation != null) context.startActivity(confirmation);
    }

    /** From UpdateReceiver. After a success this process no longer exists. */
    static void installEnded(Context context, boolean refusedByPlayer, String message) {
        log(context, "Not installed: " + message);
        confirmation = null;
        if (state != State.INSTALLING) return; // an older session
        if (refusedByPlayer) set(State.AVAILABLE, "");
        else set(State.FAILED, "Android did not install the update.");
    }

    private static void downloadAndInstall(Context context, ReleaseInfo r) throws IOException {
        PackageInstaller installer = context.getPackageManager().getPackageInstaller();
        for (PackageInstaller.SessionInfo old : installer.getMySessions()) { // left by a closed app, 130 MB each
            try {
                installer.abandonSession(old.getSessionId());
            } catch (SecurityException ignored) {
                // Android has ended it already.
            }
        }
        PackageInstaller.SessionParams params =
            new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        params.setAppPackageName(context.getPackageName());
        if (r.size > 0) params.setSize(r.size);
        int id = installer.createSession(params);
        boolean committed = false;
        try (PackageInstaller.Session session = installer.openSession(id)) {
            MessageDigest sha;
            try {
                sha = MessageDigest.getInstance("SHA-256");
            } catch (NoSuchAlgorithmException e) {
                throw new IOException(e);
            }
            URLConnection connection = open(r.apkUrl);
            if (codeOf(connection) != HttpURLConnection.HTTP_OK) throw new IOException("no such file");
            long done = 0;
            try (InputStream in = connection.getInputStream(); OutputStream out = session.openWrite("base.apk", 0, r.size)) {
                byte[] buffer = new byte[1 << 16];
                for (int n; (n = in.read(buffer)) > 0; ) {
                    if (cancelled) throw new IOException("cancelled");
                    out.write(buffer, 0, n);
                    sha.update(buffer, 0, n);
                    done += n;
                    int now = r.size > 0 ? (int) (100 * done / r.size) : 0;
                    MAIN.post(() -> {
                        if (state != State.DOWNLOADING || now == percent) return;
                        percent = now;
                        if (listener != null) listener.run();
                    });
                }
                session.fsync(out);
            } finally {
                close(connection);
            }
            if (r.size > 0 && done != r.size) throw new IOException("incomplete, " + done + " of " + r.size + " bytes");
            if (r.sha256 != null && !r.sha256.equals(hex(sha.digest()))) throw new IOException("wrong SHA-256");
            if (cancelled) throw new IOException("cancelled");
            log(context, "Version " + r.version + " downloaded, " + done + " bytes, SHA-256 "
                + (r.sha256 != null ? "correct" : "not listed"));
            MAIN.post(() -> set(State.INSTALLING, ""));
            int flags = PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0);
            session.commit(PendingIntent.getBroadcast(context, id, new Intent(context, UpdateReceiver.class), flags)
                .getIntentSender());
            committed = true;
        } finally {
            if (!committed) installer.abandonSession(id);
        }
    }

    private static URLConnection open(String url) throws IOException {
        URLConnection connection = new URL(url).openConnection();
        connection.setConnectTimeout(TIMEOUT_MS);
        connection.setReadTimeout(TIMEOUT_MS);
        connection.setUseCaches(false);
        connection.setRequestProperty("User-Agent", "FFXIIIPC/" + BuildConfig.VERSION_NAME.replace(' ', '-'));
        return connection;
    }

    /** 200 or 404, everything else is an error. */
    private static int codeOf(URLConnection connection) throws IOException {
        if (!(connection instanceof HttpURLConnection)) return HttpURLConnection.HTTP_OK;
        int code = ((HttpURLConnection) connection).getResponseCode();
        if (code == HttpURLConnection.HTTP_OK || code == HttpURLConnection.HTTP_NOT_FOUND) return code;
        throw new IOException("HTTP " + code);
    }

    private static void close(URLConnection connection) {
        if (connection instanceof HttpURLConnection) ((HttpURLConnection) connection).disconnect();
    }

    private static String readAll(URLConnection connection) throws IOException {
        try (InputStream in = connection.getInputStream()) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buffer = new byte[8192];
            for (int n; (n = in.read(buffer)) > 0; ) {
                out.write(buffer, 0, n);
                if (out.size() > 1 << 20) throw new IOException("answer too long");
            }
            return new String(out.toByteArray(), StandardCharsets.UTF_8);
        } finally {
            close(connection);
        }
    }

    private static String hex(byte[] bytes) {
        StringBuilder s = new StringBuilder(bytes.length * 2);
        for (byte b : bytes) s.append(Character.forDigit(b >> 4 & 15, 16)).append(Character.forDigit(b & 15, 16));
        return s.toString();
    }

    private static void log(Context context, String message) {
        FF13Log.logEvent(context, new AppSettings(context), "UPDATE", message);
    }
}
