package com.shiinobu.ff13;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;

/**
 * Pure Android Framework read-only ContentProvider serving log zip bundles from cache/share/
 * to external apps (Telegram, Discord, email) via Android's share sheet.
 */
public final class LogShareProvider extends ContentProvider {
    public static String authority() {
        return BuildConfig.APPLICATION_ID + ".logs";
    }

    public static File dir(Context ctx) {
        File d = new File(ctx.getCacheDir(), "share");
        d.mkdirs();
        return d;
    }

    public static Uri uriFor(File file) {
        return new Uri.Builder()
            .scheme("content")
            .authority(authority())
            .appendPath(file.getName())
            .build();
    }

    private File resolveFile(Uri uri) throws FileNotFoundException {
        String name = uri != null ? uri.getLastPathSegment() : null;
        if (name == null || name.isEmpty() || name.contains("/") || name.contains("\\") || name.startsWith(".")) {
            throw new FileNotFoundException(String.valueOf(uri));
        }
        Context ctx = getContext();
        if (ctx == null) throw new FileNotFoundException("No context");
        File f = new File(dir(ctx), name);
        if (!f.isFile()) throw new FileNotFoundException(String.valueOf(uri));
        return f;
    }

    @Override public boolean onCreate() { return true; }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new FileNotFoundException("read only");
        return ParcelFileDescriptor.open(resolveFile(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] args, String sort) {
        File f;
        try {
            f = resolveFile(uri);
        } catch (FileNotFoundException e) {
            return null;
        }
        MatrixCursor cursor = new MatrixCursor(new String[] { OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE }, 1);
        cursor.addRow(new Object[] { f.getName(), f.length() });
        return cursor;
    }

    @Override public String getType(Uri uri) { return "application/zip"; }
    @Override public Uri insert(Uri uri, ContentValues values) { return null; }
    @Override public int delete(Uri uri, String selection, String[] args) { return 0; }
    @Override public int update(Uri uri, ContentValues values, String selection, String[] args) { return 0; }
}
