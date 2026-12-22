package org.neui;

import android.app.AlertDialog;
import android.app.Dialog;
import android.content.DialogInterface;
import android.graphics.Insets;
import android.graphics.Rect;
import android.graphics.drawable.ColorDrawable;
import android.os.Build;
import android.util.Log;
import android.view.KeyEvent;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.WindowMetrics;
import android.widget.Button;
import android.widget.FrameLayout;

import java.util.ArrayList;

/**
 * The windows of neui's blocking UI (plans/android-host.md, Stage 4): a DIALOG
 * frame is an android.app.Dialog with a {@link NeuiSurfaceView} of its own, and
 * NEUI_API_NOTIFY::message_box is an AlertDialog.
 *
 * The neui frame outlives the Java window, as the APPWINDOW outlives its
 * Activity instance: an entry here holds what the window needs (the frame's
 * {@link NeuiSurfaceTarget}, its size, the box's text and buttons), and the
 * window itself is made on the Activity instance that is current. When that
 * instance goes (the system recreates it, or a relaunch replaces it) every
 * window is dismissed silently - no result, no close request - and made again
 * on the next instance. Rotation and the other handed-over configuration
 * changes keep the instance, so the windows stay; a dialog's size is
 * re-clamped to the new display ({@link #relayout}).
 *
 * Threads: the neui thread calls the static entry points below through JNI;
 * each of them only posts to the UI thread (a target is created on the neui
 * thread, which is fine: it is a plain object until a surface reaches it).
 * The UI thread never waits on neui: a pressed message-box button is an
 * EV_MSGBOX record, Back on a dialog an EV_BACK record for its frame.
 *
 * Rules a DIALOG keeps from Stage 0: each has its own target, so its own
 * HardwareRenderer (one renderer per Surface); the neui side destroys that
 * renderer before it asks for the window to go, so a Surface never outlives
 * the renderer bound to it unannounced (and the target unbinds a Surface that
 * goes first, as for the main frame).
 */
final class NeuiDialogs {
  private NeuiDialogs() {}

  static final String TAG = "neui";

  // ---- Entries (UI thread only) --------------------------------------------------

  private abstract static class Entry {
    NeuiActivity on;          // the instance whose window shows it, or null
    abstract void show(NeuiActivity a);
    abstract void dismissSilently();
  }

  /** The open windows, oldest first. UI thread only. */
  private static final ArrayList<Entry> entries = new ArrayList<>();

  // ---- DIALOG frames --------------------------------------------------------------

  private static final class DialogEntry extends Entry {
    final NeuiSurfaceTarget target;
    final int frameId;
    final int wDp, hDp;
    final boolean modal;
    String title;
    boolean hidden;
    FrameDialog dialog;

    DialogEntry(NeuiSurfaceTarget t, int frame, int w, int h, boolean modal, String title) {
      target = t; frameId = frame; wDp = w; hDp = h; this.modal = modal; this.title = title;
    }

    @Override void show(NeuiActivity a) {
      if (hidden || a == null || a.isFinishing() || a.isDestroyed()) return;
      try {
        FrameDialog d = new FrameDialog(a, this);
        dialog = d;
        on = a;
        d.show();
      } catch (RuntimeException e) {
        // A window token that went away under us (the instance is being
        // destroyed): the next instance shows it.
        Log.w(TAG, "dialog for frame " + frameId + " not shown: " + e);
        dialog = null;
        on = null;
      }
    }

    @Override void dismissSilently() {
      FrameDialog d = dialog;
      dialog = null;
      on = null;
      if (d != null) {
        d.unregisterBack();
        try { d.dismiss(); } catch (RuntimeException e) { Log.w(TAG, "dismiss: " + e); }
      }
    }
  }

  /**
   * The window of a DIALOG frame: no title bar (the frame draws all of it; the
   * title is the window's title, which accessibility and the window manager
   * see), the surface exactly the frame's size, clamped to the display. A modal
   * dialog dims and blocks what is behind it (the Dialog default); a non-modal
   * one lets touches outside it through to the Activity.
   */
  static final class FrameDialog extends Dialog {
    final DialogEntry entry;
    final NeuiSurfaceView view;
    private Object backCallback;

    FrameDialog(NeuiActivity a, DialogEntry e) {
      super(a, android.R.style.Theme_DeviceDefault_Dialog_NoActionBar);
      entry = e;
      requestWindowFeature(Window.FEATURE_NO_TITLE);
      FrameLayout root = new FrameLayout(a);
      view = new NeuiSurfaceView(a, e.target);
      root.addView(view, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                                                      ViewGroup.LayoutParams.MATCH_PARENT));
      setContentView(root);
      // Back is a close request neui decides on (EV_BACK), never a dismissal
      // by the Dialog itself; nor is a tap outside.
      setCancelable(false);
      setCanceledOnTouchOutside(false);
      if (e.title != null) setTitle(e.title);
      Window w = getWindow();
      if (w != null) {
        // A plain background: no inset drawable around the surface, so the
        // window is exactly the surface. Seen only until the first frame.
        boolean night = (a.getResources().getConfiguration().uiMode
                         & android.content.res.Configuration.UI_MODE_NIGHT_MASK)
                        == android.content.res.Configuration.UI_MODE_NIGHT_YES;
        w.setBackgroundDrawable(new ColorDrawable(night ? 0xFF2B2B2B : 0xFFECECEC));
        // The soft keyboard pans the window to the caret (NeuiSurfaceView's
        // focused rect), as a Dialog with a text field would.
        w.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_PAN);
        if (!e.modal) {
          w.addFlags(WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL);
          w.clearFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND);
        }
      }
      applySize(a);
      registerBack();
    }

    void applySize(NeuiActivity a) {
      Window w = getWindow();
      if (w == null) return;
      int[] avail = availablePx(a);
      int[] px = NeuiBridge.nativeDialogSize(entry.wDp, entry.hDp, NeuiBridge.density(),
                                             avail[0], avail[1]);
      w.setLayout(px[0], px[1]);
    }

    private void registerBack() {
      if (Build.VERSION.SDK_INT < 33) return;
      android.window.OnBackInvokedCallback cb = this::back;
      backCallback = cb;
      getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
          android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb);
    }

    void unregisterBack() {
      if (Build.VERSION.SDK_INT >= 33 && backCallback != null) {
        getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(
            (android.window.OnBackInvokedCallback) backCallback);
        backCallback = null;
      }
    }

    private void back() {
      if (!NeuiBridge.ending && !NeuiBridge.mainReturned)
        NeuiBridge.post(NeuiBridge.EV_BACK, entry.frameId, 0, 0, 0, 0);
    }

    // API 29-32 (and 33+ if the callback above were not registered).
    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() {
      back();
    }

    // Hardware keys: the dialog's window has the focus, so its keys come here,
    // not to the Activity; the same rule (android_key_wanted) decides.
    @Override public boolean dispatchKeyEvent(KeyEvent e) {
      if (NeuiActivity.forwardKey(e, entry.frameId)) return true;
      return super.dispatchKeyEvent(e);
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
      super.onWindowFocusChanged(hasFocus);
      if (!hasFocus) NeuiActivity.releaseKeys(entry.frameId);
      NeuiBridge.post(NeuiBridge.EV_FOCUS, entry.frameId, hasFocus ? 1 : 0, 0, 0, 0);
    }
  }

  // The part of the display a dialog window may use, in px: the window's
  // bounds minus the system bars and the cutout (WindowMetrics from API 30 on;
  // API 29 has no window metrics, so the configuration's screen size).
  static int[] availablePx(NeuiActivity a) {
    try {
      if (Build.VERSION.SDK_INT >= 30) {
        WindowMetrics m = a.getWindowManager().getCurrentWindowMetrics();
        Rect b = m.getBounds();
        Insets in = m.getWindowInsets().getInsetsIgnoringVisibility(
            WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        return new int[] { b.width() - in.left - in.right, b.height() - in.top - in.bottom };
      }
      // The configuration's screen size is the display minus the bars and
      // the cutout, and it is already the new one in onConfigurationChanged
      // (relayout), where the decor view still has the old orientation's
      // size: a dialog turned to landscape would keep its portrait width.
      android.content.res.Configuration c = a.getResources().getConfiguration();
      android.util.DisplayMetrics dm = a.getResources().getDisplayMetrics();
      if (c.screenWidthDp > 0 && c.screenHeightDp > 0)
        return new int[] { (int) (c.screenWidthDp * dm.density), (int) (c.screenHeightDp * dm.density) };
      return new int[] { dm.widthPixels, dm.heightPixels };
    } catch (RuntimeException e) {
      return new int[] { 0, 0 };   // unknown: no clamp
    }
  }

  // ---- Message boxes ------------------------------------------------------------

  private static final class BoxEntry extends Entry {
    final int token;
    final String caption, text;
    final int[] ids;         // NEUI_ID_* per slot (positive, negative, neutral), 0 = none
    final String[] labels;
    final int backResult;
    final boolean outside;
    final int defaultSlot;
    final int icon;          // NEUI_MB_ICON* nibble
    boolean done;
    AlertDialog dialog;

    BoxEntry(int token, String caption, String text, int[] ids, String[] labels, int backResult,
             boolean outside, int defaultSlot, int icon) {
      this.token = token; this.caption = caption; this.text = text; this.ids = ids;
      this.labels = labels; this.backResult = backResult; this.outside = outside;
      this.defaultSlot = defaultSlot; this.icon = icon;
    }

    private static final int[] WHICH = { DialogInterface.BUTTON_POSITIVE,
                                         DialogInterface.BUTTON_NEGATIVE,
                                         DialogInterface.BUTTON_NEUTRAL };

    @Override void show(NeuiActivity a) {
      if (done || a == null || a.isFinishing() || a.isDestroyed()) return;
      try {
        // Light or dark as the night mode (neui's palette follows it too).
        boolean night = (a.getResources().getConfiguration().uiMode
                         & android.content.res.Configuration.UI_MODE_NIGHT_MASK)
                        == android.content.res.Configuration.UI_MODE_NIGHT_YES;
        AlertDialog.Builder b = new AlertDialog.Builder(a, night
            ? android.R.style.Theme_DeviceDefault_Dialog_Alert
            : android.R.style.Theme_DeviceDefault_Light_Dialog_Alert);
        if (caption != null && !caption.isEmpty()) b.setTitle(caption);
        b.setMessage(text != null ? text : "");
        switch (icon) {
          case 0x10: case 0x30: b.setIcon(android.R.drawable.ic_dialog_alert); break;   // error, warning
          case 0x20: case 0x40: b.setIcon(android.R.drawable.ic_dialog_info); break;    // question, information
          default: break;
        }
        for (int s = 0; s < 3; ++s) {
          if (ids[s] == 0) continue;
          final int id = ids[s];
          DialogInterface.OnClickListener l = (d, which) -> result(id);
          if (s == 0) b.setPositiveButton(labels[s], l);
          else if (s == 1) b.setNegativeButton(labels[s], l);
          else b.setNeutralButton(labels[s], l);
        }
        // Back always dismisses (it never traps the user), with the box's
        // cancel result; a tap outside only when the box has a cancel button
        // (hosts/shared/android/dialog_android.h, android_msgbox).
        b.setCancelable(true);
        b.setOnCancelListener(d -> result(backResult));
        AlertDialog d = b.create();
        d.setCanceledOnTouchOutside(outside);
        dialog = d;
        on = a;
        d.show();
        // The default button takes the focus, so Enter on a hardware keyboard
        // presses it.
        Button def = d.getButton(WHICH[defaultSlot >= 0 && defaultSlot < 3 ? defaultSlot : 0]);
        if (def != null) {
          def.setFocusable(true);
          def.setFocusableInTouchMode(true);
          def.requestFocus();
        }
      } catch (RuntimeException e) {
        Log.w(TAG, "message box not shown: " + e);
        dialog = null;
        on = null;
      }
    }

    void result(int id) {
      if (done) return;
      done = true;
      entries.remove(this);
      dialog = null;
      on = null;
      NeuiBridge.post(NeuiBridge.EV_MSGBOX, token, id, 0, 0, 0);
    }

    @Override void dismissSilently() {
      AlertDialog d = dialog;
      dialog = null;
      on = null;
      if (d != null) {
        try { d.dismiss(); } catch (RuntimeException e) { Log.w(TAG, "dismiss: " + e); }
      }
    }
  }

  // ---- Called on the neui thread ---------------------------------------------------

  /**
   * A window for DIALOG frame `frameId`, `w` x `h` dp. Returns its surface
   * target (bound to the frame), or null when the session is ending.
   */
  static NeuiSurfaceTarget openDialog(int frameId, int w, int h, boolean modal, String title) {
    if (NeuiBridge.ending || NeuiBridge.mainReturned) return null;
    final NeuiSurfaceTarget t = new NeuiSurfaceTarget();
    t.attach(frameId);
    NeuiBridge.ui.post(() -> {
      DialogEntry e = new DialogEntry(t, frameId, w, h, modal, title);
      entries.add(e);
      e.show(NeuiBridge.activity);
    });
    return t;
  }

  /** The frame is gone: its window goes (the renderer is destroyed already). */
  static void closeDialog(NeuiSurfaceTarget t) {
    NeuiBridge.ui.post(() -> {
      DialogEntry e = find(t);
      if (e == null) return;
      entries.remove(e);
      e.dismissSilently();
    });
  }

  static void showDialog(NeuiSurfaceTarget t, boolean show) {
    NeuiBridge.ui.post(() -> {
      DialogEntry e = find(t);
      if (e == null || e.hidden == !show) return;
      e.hidden = !show;
      if (!show) e.dismissSilently();
      else e.show(NeuiBridge.activity);
    });
  }

  static void setDialogTitle(NeuiSurfaceTarget t, String title) {
    NeuiBridge.ui.post(() -> {
      DialogEntry e = find(t);
      if (e == null) return;
      e.title = title;
      if (e.dialog != null) e.dialog.setTitle(title);
    });
  }

  /**
   * A message box; its result comes back as an EV_MSGBOX record for `token`.
   * False (refused, nothing posted) while the session is ending: no Activity
   * instance can ever show it then, and the caller must not wait for it.
   */
  static boolean messageBox(int token, String caption, String text, int[] ids, String[] labels,
                            int backResult, boolean outside, int defaultSlot, int icon) {
    if (NeuiBridge.ending || NeuiBridge.mainReturned) return false;
    NeuiBridge.ui.post(() -> {
      BoxEntry e = new BoxEntry(token, caption, text, ids, labels, backResult, outside,
                                defaultSlot, icon);
      entries.add(e);
      e.show(NeuiBridge.activity);
    });
    return true;
  }

  /**
   * Back reached a neui window while this box waits (its window not focused
   * yet, or no Activity to show it on): the box is cancelled as Back on it
   * would - its cancel result comes back as its EV_MSGBOX record.
   */
  static void cancelMessageBox(int token) {
    NeuiBridge.ui.post(() -> {
      for (Entry e : new ArrayList<>(entries)) {
        if (!(e instanceof BoxEntry) || ((BoxEntry) e).token != token) continue;
        BoxEntry b = (BoxEntry) e;
        b.dismissSilently();
        b.result(b.backResult);
      }
    });
  }

  /** The neui side gave up waiting (the app is quitting): the box goes, no result. */
  static void dismissMessageBox(int token) {
    NeuiBridge.ui.post(() -> {
      for (Entry e : new ArrayList<>(entries)) {
        if (e instanceof BoxEntry && ((BoxEntry) e).token == token) {
          ((BoxEntry) e).done = true;
          entries.remove(e);
          e.dismissSilently();
        }
      }
    });
  }

  private static DialogEntry find(NeuiSurfaceTarget t) {
    for (Entry e : entries)
      if (e instanceof DialogEntry && ((DialogEntry) e).target == t) return (DialogEntry) e;
    return null;
  }

  // ---- Activity instances (UI thread) ---------------------------------------------

  /** `a` is the current instance: every window moves onto it, in the order opened. */
  static void attachAll(NeuiActivity a) {
    if (a == null || a.isFinishing() || a.isDestroyed()) return;
    for (Entry e : new ArrayList<>(entries)) {
      if (e.on == a) continue;
      e.dismissSilently();
      e.show(a);
    }
  }

  /** `a` is being destroyed: its windows go; the newest other instance shows them. */
  static void detachAll(NeuiActivity a) {
    boolean any = false;
    for (Entry e : new ArrayList<>(entries)) {
      if (e.on != a) continue;
      e.dismissSilently();
      any = true;
    }
    NeuiActivity next = NeuiBridge.activity;
    if (any && next != null && next != a) attachAll(next);
  }

  /** The view of DIALOG frame `frame`, while its window is up (UI thread). */
  static NeuiSurfaceView viewFor(int frame) {
    for (Entry e : entries) {
      if (e instanceof DialogEntry && ((DialogEntry) e).frameId == frame) {
        FrameDialog d = ((DialogEntry) e).dialog;
        return d != null ? d.view : null;
      }
    }
    return null;
  }

  /** The mouse pointer's icon over the dialogs' views too (one cursor per session). */
  static void setPointerIconType(int type) {
    for (Entry e : entries) {
      if (e instanceof DialogEntry) {
        FrameDialog d = ((DialogEntry) e).dialog;
        if (d != null) d.view.setPointerIconType(type);
      }
    }
  }

  /** The display changed (rotation, size, density): dialogs re-clamp. */
  static void relayout(NeuiActivity a) {
    for (Entry e : entries) {
      if (e instanceof DialogEntry) {
        FrameDialog d = ((DialogEntry) e).dialog;
        if (d != null && e.on == a) d.applySize(a);
      }
    }
  }
}
