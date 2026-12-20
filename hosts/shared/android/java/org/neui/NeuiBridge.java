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
  static final int EV_DENSITY = 7;       // a = density (configuration change)

  // Registered by android_main.cpp's JNI_OnLoad.
  static native void nativeStart(String[] args);
  static native void nativePost(int type, int frame, float a, float b, float c, float d);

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
