package org.neui;

import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ClipboardManager;
import android.content.Context;
import android.os.PersistableBundle;
import android.text.Html;
import android.util.Log;

/**
 * The system clipboard for the neui thread (plans/android-host.md, decision 7;
 * hosts/shared/android/clipboard_android.h has the rules). Every method is
 * called on the neui thread: ClipboardManager is a binder client, safe off the
 * UI thread, and the manager itself is fetched once on the UI thread
 * ({@link #init}).
 *
 * A clip neui writes carries plain text and, when the item had it, HTML -
 * what other apps can read; an HTML-only item gets the plain text of its HTML
 * - plus the serial number of the write and a per-process nonce in its
 * description's extras, by which the neui side recognises its own clip and
 * returns the formats ClipData has no room for (kept in-process). A copy from
 * a password field is flagged sensitive (API 33+).
 *
 * Android 10 and later refuse a read while the app's window does not have the
 * input focus (getPrimaryClip returns null, logcat says "Denying clipboard
 * access"): that is an empty clipboard here, not an error. A clip of several
 * items is read as its first; a URI or Intent item has no text here (content
 * URIs wait for Stage 7).
 */
final class NeuiClipboard {
  private NeuiClipboard() {}

  static final String SERIAL = "org.neui.clip.serial";
  static final String NONCE = "org.neui.clip.nonce";
  private static volatile ClipboardManager manager;

  /** UI thread, once per process (NeuiActivity.onCreate). */
  static void init(Context app) {
    if (manager == null && app != null)
      manager = (ClipboardManager) app.getSystemService(Context.CLIPBOARD_SERVICE);
  }

  static boolean setClip(String text, String html, long serial, long nonce, boolean sensitive) {
    ClipboardManager cm = manager;
    if (cm == null) return false;
    try {
      if (text == null && html != null) text = Html.fromHtml(html, Html.FROM_HTML_MODE_LEGACY).toString();
      ClipData cd = html != null ? ClipData.newHtmlText("neui", text != null ? text : "", html)
                                 : ClipData.newPlainText("neui", text != null ? text : "");
      PersistableBundle extras = new PersistableBundle();
      extras.putLong(SERIAL, serial);
      extras.putLong(NONCE, nonce);
      if (sensitive && android.os.Build.VERSION.SDK_INT >= 33)
        extras.putBoolean(ClipDescription.EXTRA_IS_SENSITIVE, true);
      cd.getDescription().setExtras(extras);
      cm.setPrimaryClip(cd);
      return true;
    } catch (RuntimeException e) {
      Log.w(NeuiBridge.TAG, "clipboard write: " + e);
      return false;
    }
  }

  /** {text, html, serial, nonce}, each null when absent; null for no clip (or a refused read). */
  static String[] getClip() {
    ClipboardManager cm = manager;
    if (cm == null) return null;
    ClipData cd;
    try {
      cd = cm.getPrimaryClip();
    } catch (RuntimeException e) {
      Log.w(NeuiBridge.TAG, "clipboard read: " + e);
      return null;
    }
    if (cd == null || cd.getItemCount() == 0) return null;
    ClipData.Item it = cd.getItemAt(0);
    CharSequence t = it.getText();
    String html = it.getHtmlText();
    String text = t != null ? t.toString() : null;
    if (text == null && html != null) text = Html.fromHtml(html, Html.FROM_HTML_MODE_LEGACY).toString();
    long serial = 0, nonce = 0;
    ClipDescription d = cd.getDescription();
    PersistableBundle extras = d != null ? d.getExtras() : null;
    if (extras != null) {
      serial = extras.getLong(SERIAL, 0);
      nonce = extras.getLong(NONCE, 0);
    }
    if (text == null && html == null) return null;
    return new String[] { text, html, Long.toString(serial), Long.toString(nonce) };
  }

  static boolean hasText() {
    ClipboardManager cm = manager;
    if (cm == null) return false;
    try {
      ClipDescription d = cm.getPrimaryClipDescription();
      return d != null && d.hasMimeType("text/*");
    } catch (RuntimeException e) {
      return false;
    }
  }
}
