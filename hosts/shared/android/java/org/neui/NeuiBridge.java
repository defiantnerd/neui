package org.neui;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.os.Handler;
import android.os.Looper;
import android.util.DisplayMetrics;
import android.util.Log;

/**
 * The JNI surface between the Java glue and the neui thread
 * (hosts/crossplatform/platform_android.cpp + android_main.cpp).
 *
 * Direction UI -> neui: {@link #post} only queues a record and wakes the neui
 * thread's ALooper; the UI thread never waits on neui. Direction neui -> UI:
 * the static methods below, called on the neui thread; anything that touches
 * a View is posted to the UI thread.
 *
 * The bridge, not the Activity, owns the frame's {@link NeuiSurfaceTarget}:
 * the process (and the neui thread with its frames) can outlive an Activity
 * instance - the system recreates one for a configuration change it does not
 * hand over, or destroys a stopped one, and a relaunch can create a new
 * instance before the old one is destroyed. Each instance's view reports into
 * the same target.
 *
 * Record types are the numbers platform_android.cpp reads.
 */
public final class NeuiBridge {
  private NeuiBridge() {}

  static final String TAG = "neui";

  static final int EV_SURFACE = 1;       // frame, a = width px, b = height px, c = density
  static final int EV_SURFACE_LOST = 2;  // frame
  static final int EV_PAUSE = 3;
  static final int EV_RESUME = 4;
  static final int EV_DESTROY = 5;       // the app's Activity finished for good
  static final int EV_FOCUS = 6;         // a = 1 gained, 0 lost
  static final int EV_CONFIG = 7;        // a = night (1/0), b = font scale, c = animator scale, d = density
  static final int EV_INSETS = 8;        // a, b, c, d = left, top, right, bottom px (bars + cutout)
  static final int EV_BACK = 9;          // the system Back (key, gesture or button)
  static final int EV_STOP = 10;         // the Activity is no longer visible (onStop)
  static final int EV_START = 11;        // visible again (onStart)
  static final int EV_MSGBOX = 12;       // frame = the box's token, a = the NEUI_ID_* pressed (0 = none)
  static final int EV_IME_INSET = 13;    // a = the soft keyboard's height over the window, px (0 = none)
  static final int EV_DOC = 14;          // frame = the picker's token, a = 1 picked / 0 cancelled / -1 no picker, text = URIs
  static final int EV_ROTATION = 15;     // a = Display.getRotation(), b, c = the display's size in px at that rotation
  // Input, through nativePostInput (frame = the target's frame id; x, y in px
  // of the surface; t = the event's own time, SystemClock.uptimeMillis base).
  static final int EV_TOUCH = 20;        // i0 action, i1 pointer id, i2 tool, i3 buttons, i4 meta, i5 new stream
  static final int EV_MOUSE = 21;        // i0 action, i1 action button, i3 buttons, i4 meta
  static final int EV_HOVER = 22;        // i0 action, i3 buttons, i4 meta
  static final int EV_SCROLL = 23;       // c = AXIS_VSCROLL, d = AXIS_HSCROLL, i3 buttons, i4 meta
  static final int EV_KEY = 24;          // i0 action, i1 key code, i2 repeat, i3 unicode, i4 meta
  static final int EV_DND = 25;          // a drag from another app (NeuiDnd), through nativePostDnd

  // Registered by android_main.cpp's JNI_OnLoad.
  static native void nativeStart(String[] args, android.content.res.AssetManager assets);
  static native void nativePost(int type, int frame, float a, float b, float c, float d);
  static native void nativePostInput(int type, int frame, int i0, int i1, int i2, int i3, int i4,
                                     int i5, long t, float a, float b, float c, float d);
  /**
   * Whether neui takes this key event (hosts/shared/android/input_android.h,
   * android_key_wanted). A pure function of its arguments: safe on the UI
   * thread, touches no neui state.
   */
  static native boolean nativeKeyWanted(int metaState, int keyCode, int unicode);
  /**
   * A DIALOG's window size in px, {w, h}, for a create size of `wDp` x `hDp`
   * at `density` in an area of `availW` x `availH` px
   * (hosts/shared/android/dialog_android.h, android_dialog_size). Pure, as
   * nativeKeyWanted: safe on the UI thread.
   */
  static native int[] nativeDialogSize(int wDp, int hDp, float density, int availW, int availH);
  /**
   * An IME edit of a text widget's mirror (NeuiInputConnection): kind 1 = its
   * new state (text, selection anchor / cursor, composing start / end in
   * UTF-16 units, -1 = none), 2 = the action key (a = the action id), 3 = a
   * context-menu command (a = NEUI_CMD_*). A state also says what the edit
   * meant relative to the caret (rel = NeuiInputConnection.REL_*: the text
   * typed, or the code points deleted before / after), for an edit the neui
   * side finds stale. Converted to UTF-8 and queued.
   */
  /** A record with a text payload (EV_DOC): frame, a, text (may be null). */
  static native void nativePostText(int type, int frame, int a, String text);
  /**
   * A drag event for `frame` (NeuiDnd: kind ENTER / LOCATION / EXIT / DROP /
   * ENDED, view px, the drop's permission id); the lists are one entry per
   * line, any may be null.
   */
  static native void nativePostDnd(int frame, int kind, float x, float y, int dropId, String mimes,
                                   String text, String html, String uris);
  static native void nativePostIme(int frame, int widget, int epoch, int kind, String text,
                                   int a, int c, int compStart, int compEnd,
                                   int rel, String relText, int relBefore, int relAfter);

  static final Handler ui = new Handler(Looper.getMainLooper());
  /** The newest Activity instance that is not destroyed; null between instances. */
  static volatile NeuiActivity activity;
  static volatile Context appContext;
  static volatile boolean started;
  /** EV_DESTROY was posted: the session's frames are closing, main() is about to return. */
  static volatile boolean ending;
  static volatile boolean mainReturned;

  // The surface target of the (one, in Stage 2) top-level frame.
  private static NeuiSurfaceTarget target;

  static synchronized NeuiSurfaceTarget target() {
    if (target == null) target = new NeuiSurfaceTarget();
    return target;
  }

  static void post(int type, int frame, float a, float b, float c, float d) {
    if (started) nativePost(type, frame, a, b, c, d);
  }

  static void postText(int type, int frame, int a, String text) {
    if (started) nativePostText(type, frame, a, text);
  }

  static void postDnd(int frame, int kind, float x, float y, int dropId, String mimes, String text,
                      String html, String uris) {
    if (started) nativePostDnd(frame, kind, x, y, dropId, mimes, text, html, uris);
  }

  static void postIme(int frame, int widget, int epoch, int kind, String text, int a, int c,
                      int compStart, int compEnd, int rel, String relText, int relBefore, int relAfter) {
    if (started)
      nativePostIme(frame, widget, epoch, kind, text, a, c, compStart, compEnd, rel, relText, relBefore,
                    relAfter);
  }

  static void postInput(int type, int frame, int i0, int i1, int i2, int i3, int i4, int i5,
                        long t, float a, float b, float c, float d) {
    if (started) nativePostInput(type, frame, i0, i1, i2, i3, i4, i5, t, a, b, c, d);
  }

  /** The configuration as an EV_CONFIG record (night, font scale, animator scale, density). */
  static void postConfig(Context c) {
    if (c == null) return;
    android.content.res.Configuration cfg = c.getResources().getConfiguration();
    boolean night = (cfg.uiMode & android.content.res.Configuration.UI_MODE_NIGHT_MASK)
                    == android.content.res.Configuration.UI_MODE_NIGHT_YES;
    post(EV_CONFIG, 0, night ? 1 : 0, cfg.fontScale > 0f ? cfg.fontScale : 1f,
         animatorScale(c), density());
  }

  static float animatorScale(Context c) {
    try {
      return android.provider.Settings.Global.getFloat(c.getContentResolver(),
          android.provider.Settings.Global.ANIMATOR_DURATION_SCALE, 1f);
    } catch (RuntimeException e) {
      return 1f;
    }
  }

  // ---- Called on the neui thread -------------------------------------------

  /**
   * Binds the surface target to a neui frame. Returns it, or null when the
   * session is ending or the target already serves another frame - a frame
   * without a surface is not painted and does not keep run() running. No live
   * Activity is needed: the target is the bridge's, and a frame created while
   * the Activity instance is destroyed but not finished (reclaimed in the
   * background) gets its surface from the next instance.
   */
  static NeuiSurfaceTarget attachFrame(int frameId) {
    if (ending || mainReturned) return null;
    NeuiSurfaceTarget t = target();
    return t.attach(frameId) ? t : null;
  }

  static void detachFrame(NeuiSurfaceTarget t) {
    if (t != null) t.detach();
  }

  /** Physical px per dp of the app's display (1 when unknown). */
  static float density() {
    Context c = activity != null ? activity : appContext;
    if (c == null) return 1f;
    DisplayMetrics dm = c.getResources().getDisplayMetrics();
    return dm.density > 0f ? dm.density : 1f;
  }

  // The configuration as the neui thread first sees it (platform_init), so
  // the first frame already paints with the right palette and text scale.
  // Later changes arrive as EV_CONFIG records.
  static boolean nightMode() {
    Context c = activity != null ? activity : appContext;
    if (c == null) return false;
    return (c.getResources().getConfiguration().uiMode
            & android.content.res.Configuration.UI_MODE_NIGHT_MASK)
           == android.content.res.Configuration.UI_MODE_NIGHT_YES;
  }

  static float fontScale() {
    Context c = activity != null ? activity : appContext;
    if (c == null) return 1f;
    float s = c.getResources().getConfiguration().fontScale;
    return s > 0f ? s : 1f;
  }

  static float animatorScaleNow() {
    Context c = appContext;
    return c != null ? animatorScale(c) : 1f;
  }

  /** android.view.PointerIcon.TYPE_* for a mouse over the frame's view. */
  static void setPointerIcon(int type) {
    ui.post(() -> {
      NeuiActivity a = activity;
      if (a != null) a.setPointerIconType(type);
      NeuiDialogs.setPointerIconType(type);
    });
  }

  // ---- NEUI_API_ANDROID: window state (neui thread -> UI thread) -----------------
  //
  // Process-wide, kept here (not on an instance) and applied to every instance,
  // also to one the system makes later (NeuiActivity.applyWindowState).

  /** FLAG_KEEP_SCREEN_ON on the Activity's window. */
  static volatile boolean keepScreenOn;
  /** ActivityInfo.SCREEN_ORIENTATION_* (-1 = unspecified). */
  static volatile int requestedOrientation = -1;
  /** The status and navigation bars hidden (immersive). */
  static volatile boolean barsHidden;

  static void setKeepScreenOn(boolean on) {
    keepScreenOn = on;
    ui.post(() -> { for (NeuiActivity a : NeuiActivity.instances) a.applyWindowState(); });
  }

  static void setRequestedOrientation(int o) {
    requestedOrientation = o;
    ui.post(() -> { for (NeuiActivity a : NeuiActivity.instances) a.applyWindowState(); });
  }

  static void setBarsHidden(boolean hidden) {
    barsHidden = hidden;
    ui.post(() -> { for (NeuiActivity a : NeuiActivity.instances) a.applyWindowState(); });
  }

  static int sdkInt() {
    return android.os.Build.VERSION.SDK_INT;
  }

  static void setTitle(String title) {
    ui.post(() -> {
      NeuiActivity a = activity;
      if (a != null) a.setTitle(title);
    });
  }

  /**
   * The client's main() returned: the app is over. Every Activity instance
   * finishes; the process exits once the last is destroyed (or now, when
   * there is none), so the next launch starts main() afresh.
   *
   * The session is marked over first (`ending`, `mainReturned`), so an
   * instance created from now on knows it can never show anything. Such an
   * instance - the user relaunched the app after Back, or right after the app
   * closed its own window - restarts the app: a new task for the same
   * Activity is requested while this process is still in the foreground, the
   * process exits, and the system starts a fresh one. This is a common path,
   * not a corner: the system often delivers the old instance's onDestroy and
   * the new one's onCreate back to back.
   */
  static void onMainReturned(int code) {
    Log.i(TAG, "main() returned " + code);
    ending = true;
    mainReturned = true;
    ui.post(() -> {
      NeuiActivity relaunch = null;
      for (NeuiActivity a : NeuiActivity.instances)
        if (a.relaunched && !a.isFinishing() && !a.isDestroyed()) relaunch = a;
      if (relaunch != null) {
        restart(relaunch);
      } else if (NeuiActivity.instances.isEmpty()) {
        exitProcess();
      } else {
        for (NeuiActivity a : new java.util.ArrayList<>(NeuiActivity.instances))
          if (!a.isFinishing()) a.finish();   // the last onDestroy exits
      }
    });
  }

  /** Requests a fresh task for `a`'s Activity (with its extras), then exits. */
  static void restart(NeuiActivity a) {
    Log.i(TAG, "relaunched after main() ended: restarting the app");
    Intent restart = Intent.makeRestartActivityTask(a.getComponentName());
    if (a.getIntent() != null && a.getIntent().getExtras() != null)
      restart.putExtras(a.getIntent().getExtras());
    a.startActivity(restart);
    exitProcess();
  }

  static void exitProcess() {
    Log.i(TAG, "exiting");
    System.exit(0);
  }

  static boolean isFinishingForGood(Activity a) {
    return a.isFinishing() && !a.isChangingConfigurations();
  }
}
