package org.neui;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import android.util.Log;

import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;

/**
 * NEUI_API_NOTIFY's file dialogs on Android (plans/android-host.md, Stage 7):
 * the system's document picker (the Storage Access Framework) and the copies
 * between documents and the files the client gets.
 *
 * The neui thread asks for a picker ({@link #request}) and then waits in its
 * nested loop, as for a message box; the UI thread starts the picker Activity
 * on the current NeuiActivity instance and hands the result back as an
 * EV_DOC record - it only queues, it never waits on neui. One picker at a
 * time. The pending request outlives an Activity instance: one the system
 * recreates gets the result (Android delivers it to the new instance), one
 * that is destroyed before the picker started gets it started on the next;
 * an instance FINISHING with the picker open (no result can come any more)
 * answers "cancelled" itself, so the neui thread never waits for nothing.
 *
 * The copies run on the neui thread (copyFromDocument / copyToDocument): a
 * document provider can be slow, and the UI thread must not wait on it.
 */
final class NeuiFiles {
  private NeuiFiles() {}

  static final String TAG = "neui";
  /**
   * neui's pickers use request codes REQUEST_BASE + (token & 0xffff)
   * (startActivityForResult): each request has its own, so a late result of
   * an abandoned picker (its RESULT_CANCELED arriving after a new request
   * started) is recognised and dropped.
   */
  static final int REQUEST_BASE = 0x4e550000;
  static final int REQUEST_MASK = 0xffff0000;

  static int requestCodeOf(int token) { return REQUEST_BASE | (token & 0xffff); }

  // ---- The picker (UI thread) ------------------------------------------------------

  private static final class Pending {
    final int token;
    final Intent intent;
    Activity on;          // the instance that started it, or null (not started yet)
    Pending(int token, Intent intent) { this.token = token; this.intent = intent; }
  }

  private static Pending pending;   // UI thread only

  /**
   * Called on the neui thread: start the picker. Open: `mimes` (empty = any
   * type), `multiple`. Save: `title` (the suggested name) and `saveMime`.
   * `initialUri`: a document URI to start in (EXTRA_INITIAL_URI), or null.
   * False (nothing will be posted) while the session is ending.
   */
  static boolean request(int token, boolean save, String[] mimes, String title, String saveMime,
                         boolean multiple, String initialUri) {
    if (NeuiBridge.ending || NeuiBridge.mainReturned) return false;
    final Intent i;
    if (save) {
      i = new Intent(Intent.ACTION_CREATE_DOCUMENT);
      i.addCategory(Intent.CATEGORY_OPENABLE);
      i.setType(saveMime != null && !saveMime.isEmpty() ? saveMime : "application/octet-stream");
      if (title != null && !title.isEmpty()) i.putExtra(Intent.EXTRA_TITLE, title);
    } else {
      i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
      i.addCategory(Intent.CATEGORY_OPENABLE);
      if (mimes == null || mimes.length == 0) {
        i.setType("*/*");
      } else if (mimes.length == 1) {
        i.setType(mimes[0]);
      } else {
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_MIME_TYPES, mimes);
      }
      if (multiple) i.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
    }
    // Write too where the provider allows it: an opened path is linked to its
    // document (d/android.h), so a save to the same path reaches it.
    i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
    if (initialUri != null && !initialUri.isEmpty())
      i.putExtra(DocumentsContract.EXTRA_INITIAL_URI, Uri.parse(initialUri));
    NeuiBridge.ui.post(() -> {
      if (pending != null) {   // one at a time (the neui side checks too)
        NeuiBridge.postText(NeuiBridge.EV_DOC, token, -1, null);
        return;
      }
      pending = new Pending(token, i);
      start(NeuiBridge.activity);
    });
    return true;
  }

  private static void start(NeuiActivity a) {
    Pending p = pending;
    if (p == null || p.on != null || a == null || a.isFinishing() || a.isDestroyed()) return;
    try {
      a.startActivityForResult(p.intent, requestCodeOf(p.token));
      p.on = a;
    } catch (ActivityNotFoundException | SecurityException e) {
      Log.w(TAG, "no document picker: " + e);
      pending = null;
      NeuiBridge.postText(NeuiBridge.EV_DOC, p.token, -1, null);
    }
  }

  /** NeuiActivity.onActivityResult. True when it was neui's picker. */
  static boolean onResult(int requestCode, int resultCode, Intent data) {
    if ((requestCode & REQUEST_MASK) != REQUEST_BASE) return false;
    Pending p = pending;
    if (p == null || requestCodeOf(p.token) != requestCode) {
      Log.i(TAG, "a stale picker result (request " + Integer.toHexString(requestCode) + ") dropped");
      return true;   // nobody waits for this one any more
    }
    pending = null;
    StringBuilder uris = new StringBuilder();
    if (resultCode == Activity.RESULT_OK && data != null) {
      ClipData clip = data.getClipData();
      if (clip != null) {
        for (int k = 0; k < clip.getItemCount(); ++k) {
          Uri u = clip.getItemAt(k).getUri();
          if (u != null) uris.append(u.toString()).append('\n');
        }
      }
      if (uris.length() == 0 && data.getData() != null) uris.append(data.getData().toString()).append('\n');
    }
    NeuiBridge.postText(NeuiBridge.EV_DOC, p.token, uris.length() > 0 ? 1 : 0, uris.toString());
    return true;
  }

  /** A new current instance: a picker not started yet starts on it. */
  static void attach(NeuiActivity a) {
    if (pending != null && pending.on == null) start(a);
  }

  /**
   * `a` is being destroyed. A recreation (or the system reclaiming it) gets
   * the result on the next instance; an instance finishing for good never
   * gets one - the picker is cancelled and "cancelled" posted, so the neui
   * thread does not wait forever.
   */
  static void detach(NeuiActivity a) {
    Pending p = pending;
    if (p == null || p.on != a) return;
    if (!NeuiBridge.isFinishingForGood(a)) return;
    pending = null;
    NeuiBridge.postText(NeuiBridge.EV_DOC, p.token, 0, null);
  }

  /** The neui thread stopped waiting (the session is ending): the picker goes. */
  static void cancel(int token) {
    NeuiBridge.ui.post(() -> {
      Pending p = pending;
      if (p == null || p.token != token) return;
      pending = null;
      Activity a = p.on;
      if (a != null && !a.isDestroyed()) {
        try { a.finishActivity(requestCodeOf(p.token)); } catch (RuntimeException e) { Log.w(TAG, "finishActivity: " + e); }
      }
    });
  }

  // ---- Documents (neui thread) --------------------------------------------------------

  private static ContentResolver resolver() {
    Context c = NeuiBridge.appContext;
    return c != null ? c.getContentResolver() : null;
  }

  /** The app's cache directory (absolute), or "" when there is no context yet. */
  static String cacheDir() {
    Context c = NeuiBridge.appContext;
    return c != null && c.getCacheDir() != null ? c.getCacheDir().getAbsolutePath() : "";
  }

  /** The document's display name (OpenableColumns), else its URI's last segment, else "". */
  static String displayName(String uri) {
    ContentResolver r = resolver();
    if (r == null || uri == null) return "";
    Uri u = Uri.parse(uri);
    try (Cursor c = r.query(u, new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) {
      if (c != null && c.moveToFirst() && !c.isNull(0)) {
        String n = c.getString(0);
        if (n != null && !n.isEmpty()) return n;
      }
    } catch (RuntimeException e) {
      Log.w(TAG, "display name of " + uri + ": " + e);
    }
    String last = u.getLastPathSegment();
    return last != null ? last : "";
  }

  /** The document's MIME type, or "" when the provider does not say. */
  static String typeOf(String uri) {
    ContentResolver r = resolver();
    if (r == null || uri == null) return "";
    try {
      String t = r.getType(Uri.parse(uri));
      return t != null ? t : "";
    } catch (RuntimeException e) {
      return "";
    }
  }

  /** The document's bytes into `path` (created / truncated). Its length, or -1. */
  static long copyFromDocument(String uri, String path) {
    ContentResolver r = resolver();
    if (r == null) return -1;
    try (InputStream in = r.openInputStream(Uri.parse(uri));
         OutputStream out = new FileOutputStream(path)) {
      if (in == null) return -1;
      return pump(in, out);
    } catch (IOException | RuntimeException e) {
      Log.w(TAG, "reading " + uri + " failed: " + e);
      return -1;
    }
  }

  /**
   * `path` into the document, replacing what it held. The cache file is
   * opened FIRST: a missing or unreadable file must not truncate the
   * document. Mode "wt"; a provider that refuses it (IllegalArgument /
   * UnsupportedOperation / FileNotFound - providers differ in how they say
   * no) gets "w", which on a few providers leaves the tail of a longer old
   * content (logged). `deadlineMs` (SystemClock.uptimeMillis, 0 = none): the
   * copy gives up when it passes (the exit flush). True when every byte was
   * written.
   */
  static boolean copyToDocument(String path, String uri, long deadlineMs) {
    ContentResolver r = resolver();
    if (r == null) return false;
    Uri u = Uri.parse(uri);
    InputStream in;
    try {
      in = new FileInputStream(path);
    } catch (IOException e) {
      Log.w(TAG, "write-back of " + uri + ": the file is not readable, the document is left alone: " + e);
      return false;
    }
    OutputStream out = null;
    try {
      try {
        out = r.openOutputStream(u, "wt");
      } catch (IllegalArgumentException | UnsupportedOperationException | java.io.FileNotFoundException e) {
        Log.w(TAG, uri + " refuses mode wt, writing with w: " + e);
        out = r.openOutputStream(u, "w");
      }
      if (out == null) return false;
      if (pump(in, out, deadlineMs) < 0) {
        Log.w(TAG, "write-back of " + uri + " ran out of time");
        return false;
      }
      out.close();
      out = null;
      return true;
    } catch (IOException | RuntimeException e) {
      Log.w(TAG, "writing " + uri + " failed: " + e);
      return false;
    } finally {
      try { in.close(); } catch (IOException e) { /* read side */ }
      if (out != null) try { out.close(); } catch (IOException e) { /* already failed */ }
    }
  }

  private static long pump(InputStream in, OutputStream out) throws IOException {
    return pump(in, out, 0);
  }

  /** -1 when `deadlineMs` (uptime, 0 = none) passed before the end. */
  private static long pump(InputStream in, OutputStream out, long deadlineMs) throws IOException {
    byte[] buf = new byte[64 * 1024];
    long total = 0;
    for (int n; (n = in.read(buf)) > 0; ) {
      if (deadlineMs != 0 && android.os.SystemClock.uptimeMillis() > deadlineMs) return -1;
      out.write(buf, 0, n);
      total += n;
    }
    return total;
  }
}
