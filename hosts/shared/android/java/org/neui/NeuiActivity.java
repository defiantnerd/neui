package org.neui;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.graphics.Color;
import android.graphics.Insets;
import android.os.Build;
import android.os.Bundle;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.widget.FrameLayout;

import java.util.ArrayList;

/**
 * The Activity of a neui app (plans/android-host.md, decision 4): a plain
 * android.app.Activity whose content is one {@link NeuiSurfaceView}, and the
 * starter of the native neui thread that runs the client's main().
 *
 * The manifest names the native library in the activity's meta-data
 * "org.neui.lib_name" and lists configChanges, so rotation, a density change
 * or a keyboard does not recreate the Activity - they arrive as a new surface
 * size (RESIZE) and a configuration record instead.
 *
 * An instance can still be replaced: the system recreates it for a change the
 * list does not cover (or one a newer platform adds) and destroys a stopped
 * one under memory pressure, and a relaunch right after Back creates a new
 * instance before the old one is destroyed. None of that touches the neui
 * session: the frame's surface target belongs to NeuiBridge, the new
 * instance's view reports into it and the frame goes on drawing there. Only
 * the last instance FINISHING (Back, finish(), not a recreation) ends the
 * session: EV_DESTROY closes the frames, run() returns, and main() returning
 * exits the process.
 *
 * Launch options, as intent extras (`adb shell am start -n <pkg>/org.neui.NeuiActivity ...`):
 *  - `--es NEUI_<NAME> <value>`: set as the environment variable NEUI_<NAME>
 *    before main() starts - the debug switches neui reads elsewhere from the
 *    environment (NEUI_DEBUG_FULL_REPAINT, ...) work this way too.
 *    NEUI_ANDROID_RENDER=software draws through Surface.lockCanvas instead of
 *    the GPU, for A/B checks.
 *  - `--esa neui.args a,b,c`: argv[1..] of main().
 */
public class NeuiActivity extends Activity {
  static final String TAG = "neui";

  // Every instance not yet destroyed, oldest first (UI thread only).
  static final ArrayList<NeuiActivity> instances = new ArrayList<>();

  private NeuiSurfaceView view;
  /** Created after the session began ending or main() returned (see NeuiBridge.onMainReturned). */
  boolean relaunched;

  @Override protected void onCreate(Bundle state) {
    super.onCreate(state);
    relaunched = NeuiBridge.ending || NeuiBridge.mainReturned;
    NeuiBridge.appContext = getApplicationContext();

    // Stage 2: the surface sits inside the system bars and the display
    // cutout, so no content is drawn under them. Stage 3 takes the full
    // window and hands the insets to the host's safe-area seam instead.
    FrameLayout root = new FrameLayout(this);
    root.setBackgroundColor(Color.BLACK);
    root.setOnApplyWindowInsetsListener((v, insets) -> {
      int l, t, r, b;
      if (Build.VERSION.SDK_INT >= 30) {
        Insets in = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
        l = in.left; t = in.top; r = in.right; b = in.bottom;
      } else {
        l = insets.getSystemWindowInsetLeft(); t = insets.getSystemWindowInsetTop();
        r = insets.getSystemWindowInsetRight(); b = insets.getSystemWindowInsetBottom();
      }
      v.setPadding(l, t, r, b);
      return insets;
    });
    view = new NeuiSurfaceView(this, NeuiBridge.target());
    root.addView(view, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                                                    ViewGroup.LayoutParams.MATCH_PARENT));
    setContentView(root);
    // Published only now: the neui thread may bind a frame to it at once.
    instances.add(this);
    NeuiBridge.activity = this;

    if (NeuiBridge.mainReturned) {
      // main() is already over (the app quit, or is quitting, by itself):
      // nothing can ever be shown in this process. Start afresh.
      NeuiBridge.restart(this);
      return;
    }
    if (NeuiBridge.started) {
      // The process outlived an earlier instance. The neui thread is up and
      // its frame (if any) draws into the surface this view now provides -
      // or, while the session is ending, NeuiBridge.onMainReturned restarts
      // the app once main() returns.
      return;
    }
    Intent intent = getIntent();
    applyEnvironment(intent);
    String lib = libraryName();
    try {
      System.loadLibrary(lib);
    } catch (UnsatisfiedLinkError e) {
      Log.e(TAG, "cannot load lib" + lib + ".so: " + e);
      finish();
      return;
    }
    ArrayList<String> args = new ArrayList<>();
    args.add(lib);
    String[] extra = intent != null ? intent.getStringArrayExtra("neui.args") : null;
    if (extra != null) for (String s : extra) args.add(s);
    NeuiBridge.started = true;
    NeuiBridge.nativeStart(args.toArray(new String[0]));
  }

  private String libraryName() {
    try {
      ActivityInfo ai = getPackageManager().getActivityInfo(getComponentName(), PackageManager.GET_META_DATA);
      if (ai.metaData != null) {
        String name = ai.metaData.getString("org.neui.lib_name");
        if (name != null && !name.isEmpty()) return name;
      }
    } catch (PackageManager.NameNotFoundException e) {
      // fall through
    }
    return "main";
  }

  private static void applyEnvironment(Intent intent) {
    Bundle extras = intent != null ? intent.getExtras() : null;
    if (extras == null) return;
    for (String key : extras.keySet()) {
      if (!key.startsWith("NEUI_")) continue;
      Object v = extras.get(key);
      if (!(v instanceof String)) continue;
      try {
        Os.setenv(key, (String) v, true);
      } catch (ErrnoException e) {
        Log.w(TAG, "setenv " + key + ": " + e);
      }
      if (key.equals("NEUI_ANDROID_RENDER") && "software".equals(v))
        NeuiSurfaceTarget.forceSoftware = true;
    }
  }

  @Override protected void onResume() {
    super.onResume();
    NeuiBridge.post(NeuiBridge.EV_RESUME, 0, 0, 0, 0, 0);
  }

  @Override protected void onPause() {
    NeuiBridge.post(NeuiBridge.EV_PAUSE, 0, 0, 0, 0, 0);
    super.onPause();
  }

  @Override public void onWindowFocusChanged(boolean hasFocus) {
    super.onWindowFocusChanged(hasFocus);
    int frame;
    synchronized (view.target.lock) { frame = view.target.frameId; }
    if (frame != 0) NeuiBridge.post(NeuiBridge.EV_FOCUS, frame, hasFocus ? 1 : 0, 0, 0, 0);
  }

  @Override public void onConfigurationChanged(Configuration config) {
    super.onConfigurationChanged(config);
    // A new density arrives here; a new size follows through surfaceChanged.
    NeuiBridge.post(NeuiBridge.EV_DENSITY, 0, NeuiBridge.density(), 0, 0, 0);
  }

  @Override protected void onDestroy() {
    instances.remove(this);
    if (NeuiBridge.activity == this)
      NeuiBridge.activity = instances.isEmpty() ? null : instances.get(instances.size() - 1);
    // Back (until Stage 4 routes it to neui) or finish(), and no other
    // instance left to show the frames: the session ends, the frames close
    // without a veto. A recreation or the system reclaiming a stopped
    // instance is not finishing, and the frames wait for the next surface.
    boolean another = false;
    for (NeuiActivity a : instances) if (!a.isFinishing()) another = true;
    if (NeuiBridge.isFinishingForGood(this) && !another && !NeuiBridge.ending) {
      NeuiBridge.ending = true;
      NeuiBridge.post(NeuiBridge.EV_DESTROY, 0, 0, 0, 0, 0);
    }
    super.onDestroy();
    if (NeuiBridge.mainReturned && instances.isEmpty()) NeuiBridge.exitProcess();
  }
}
