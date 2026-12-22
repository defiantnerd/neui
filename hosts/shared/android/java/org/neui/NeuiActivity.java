package org.neui;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.database.ContentObserver;
import android.graphics.Color;
import android.graphics.Insets;
import android.os.Build;
import android.os.Bundle;
import android.provider.Settings;
import android.system.ErrnoException;
import android.system.Os;
import android.util.Log;
import android.view.DisplayCutout;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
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
 *    the GPU, for A/B checks. Partial repaint (Stage 6): NEUI_DEBUG_FULL_REPAINT=1
 *    and NEUI_DEBUG_DAMAGE=1 as on every xpl platform; NEUI_DEBUG_PAINT_STATS=1
 *    logs once a second (logcat tags neui-paint and, for the host's own line
 *    on stderr, neui-stdio); NEUI_ANDROID_PATCHES=<n> sets the patch pool size
 *    (0 = every frame full, an A/B switch on the backend alone);
 *    NEUI_ANDROID_PATCH_OVERDRAW=<percent> and NEUI_ANDROID_PATCH_COST=<percent>
 *    its two bounds (patch_pool_android.h);
 *    NEUI_ANDROID_STDIO=1 sends stdout / stderr to logcat (neui-stdio).
 *  - `--esa neui.args a,b,c`: argv[1..] of main().
 *
 * Window: edge to edge. The surface covers the whole window, under the status
 * bar, the navigation bar and the display cutout; their sizes go to the neui
 * thread (EV_INSETS), where the top one becomes the frame's extra top inset
 * and all four are reported through NEUI_API_METRICS::safe_area_insets, as
 * on iOS.
 *
 * Input: pointer events go raw through {@link NeuiSurfaceView}; hardware keys
 * are taken here, before any view (dispatchKeyEvent), when neui has a use for
 * them; Back is taken through the platform's back callback and posted as
 * EV_BACK - the neui thread decides what it closes.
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

    FrameLayout root = new FrameLayout(this);
    root.setBackgroundColor(Color.BLACK);
    root.setOnApplyWindowInsetsListener((v, insets) -> {
      postInsets(insets);
      postIme(insets);
      return insets;
    });
    view = new NeuiSurfaceView(this, NeuiBridge.target());
    view.pans = true;
    NeuiClipboard.init(getApplicationContext());
    root.addView(view, new FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                                                    ViewGroup.LayoutParams.MATCH_PARENT));
    setContentView(root);
    edgeToEdge();   // after setContentView: the insets controller needs the decor view
    // The soft keyboard's height arrives as an inset (the window does not
    // resize: it is edge to edge); the view pans, the frame keeps its size.
    // STATE_HIDDEN: with UNSPECIFIED and a resizable window the system showed
    // the keyboard by itself at launch whenever the client had focused a text
    // field (neui_example does); it comes up only for a touch on a field
    // (NeuiSurfaceView.imeKeyboard), as Stage 5 decided.
    getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE
                                 | WindowManager.LayoutParams.SOFT_INPUT_STATE_HIDDEN);
    // Published only now: the neui thread may bind a frame to it at once.
    instances.add(this);
    NeuiBridge.activity = this;
    registerBack();
    watchAnimatorScale();
    watchDisplay();
    applyWindowState();   // keep-screen-on, orientation, bars, as NEUI_API_ANDROID left them

    if (NeuiBridge.mainReturned) {
      // main() is already over (the app quit, or is quitting, by itself):
      // nothing can ever be shown in this process. Start afresh.
      NeuiBridge.restart(this);
      return;
    }
    if (NeuiBridge.started) {
      // The dialogs and message boxes the session has open (an earlier
      // instance showed them) are made again on this one.
      NeuiDialogs.attachAll(this);
      // A document picker the neui thread asked for while no instance was
      // up starts here (one started on an earlier instance answers there,
      // or on this one when it is that instance recreated).
      NeuiFiles.attach(this);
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
    NeuiBridge.nativeStart(args.toArray(new String[0]), getApplicationContext().getAssets());
    // The records posted before the start were dropped: the display again.
    lastRotation = -1;
    postRotation();
  }

  // ---- Window: edge to edge ------------------------------------------------------

  private void edgeToEdge() {
    Window w = getWindow();
    if (Build.VERSION.SDK_INT >= 30) {
      w.setDecorFitsSystemWindows(false);
    } else {
      w.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_LAYOUT_STABLE
          | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
    }
    w.setStatusBarColor(Color.TRANSPARENT);
    w.setNavigationBarColor(Color.TRANSPARENT);
    w.setNavigationBarContrastEnforced(false);
    WindowManager.LayoutParams lp = w.getAttributes();
    // Into the cutout on every edge (API 30+); API 29 only knows the short edges.
    lp.layoutInDisplayCutoutMode = Build.VERSION.SDK_INT >= 30
        ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
        : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
    w.setAttributes(lp);
    applyBarAppearance(getResources().getConfiguration());
  }

  // Dark status / navigation bar icons over a light neui palette, light ones
  // over a dark palette (the palette follows the night mode).
  private void applyBarAppearance(Configuration cfg) {
    boolean night = (cfg.uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES;
    Window w = getWindow();
    if (Build.VERSION.SDK_INT >= 30) {
      WindowInsetsController c = w.getInsetsController();
      if (c == null) return;
      int light = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS
                | WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
      c.setSystemBarsAppearance(night ? 0 : light, light);
    } else {
      View d = w.getDecorView();
      int f = d.getSystemUiVisibility();
      int light = View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR | View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR;
      d.setSystemUiVisibility(night ? (f & ~light) : (f | light));
    }
  }

  // ---- NEUI_API_ANDROID: window state ------------------------------------------------

  /**
   * Applies what NEUI_API_ANDROID set (NeuiBridge.keepScreenOn,
   * requestedOrientation, barsHidden) to this instance's window. UI thread;
   * on every instance when a value changes, and on a new one in onCreate.
   */
  @SuppressWarnings("deprecation")
  void applyWindowState() {
    if (isDestroyed()) return;
    Window w = getWindow();
    if (NeuiBridge.keepScreenOn) w.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    else w.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
    final int o = NeuiBridge.requestedOrientation;
    if (getRequestedOrientation() != o) setRequestedOrientation(o);
    final boolean hide = NeuiBridge.barsHidden;
    if (Build.VERSION.SDK_INT >= 30) {
      WindowInsetsController c = w.getInsetsController();
      if (c == null) return;
      if (hide) {
        c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        c.hide(WindowInsets.Type.systemBars());
      } else {
        c.show(WindowInsets.Type.systemBars());
      }
    } else {
      View d = w.getDecorView();
      final int imm = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                      | View.SYSTEM_UI_FLAG_FULLSCREEN;
      int f = d.getSystemUiVisibility();
      d.setSystemUiVisibility(hide ? (f | imm) : (f & ~imm));
    }
  }

  // The display's rotation (EV_ROTATION): NEUI_API_ANDROID::orientation, and
  // NEUI_ANDROID_ENV_ORIENTATION also for a turn by 180 degrees, which changes
  // no size and no configuration. A DisplayListener, registered once per
  // process: it is called only when the display changes.
  private static android.hardware.display.DisplayManager.DisplayListener displayListener;
  private static int lastRotation = -1, lastW, lastH;

  private void watchDisplay() {
    if (displayListener == null) {
      android.hardware.display.DisplayManager dm = getApplicationContext().getSystemService(
          android.hardware.display.DisplayManager.class);
      if (dm != null) {
        displayListener = new android.hardware.display.DisplayManager.DisplayListener() {
          @Override public void onDisplayAdded(int id) {}
          @Override public void onDisplayRemoved(int id) {}
          @Override public void onDisplayChanged(int id) {
            if (id == android.view.Display.DEFAULT_DISPLAY) postRotation();
          }
        };
        dm.registerDisplayListener(displayListener, NeuiBridge.ui);
      }
    }
    postRotation();
  }

  @SuppressWarnings("deprecation")
  static void postRotation() {
    NeuiActivity a = NeuiBridge.activity;
    if (a == null) return;
    android.view.Display d = Build.VERSION.SDK_INT >= 30 ? a.getDisplay() : a.getWindowManager().getDefaultDisplay();
    if (d == null) return;
    final int rot = d.getRotation();
    // The mode's size is the natural (rotation 0) one.
    android.view.Display.Mode m = d.getMode();
    final int pw = m.getPhysicalWidth(), ph = m.getPhysicalHeight();
    final int w = rot % 2 == 0 ? pw : ph, h = rot % 2 == 0 ? ph : pw;
    if (rot == lastRotation && w == lastW && h == lastH) return;
    lastRotation = rot; lastW = w; lastH = h;
    NeuiBridge.post(NeuiBridge.EV_ROTATION, 0, rot, w, h, 0);
  }

  @SuppressWarnings("deprecation")
  @Override protected void onActivityResult(int requestCode, int resultCode, Intent data) {
    if (NeuiFiles.onResult(requestCode, resultCode, data)) return;
    super.onActivityResult(requestCode, resultCode, data);
  }

  // The status bar, the navigation bar and the cutout, per edge (the larger
  // of bar and cutout). Posted for every frame (frame 0): there is one surface.
  private static void postInsets(WindowInsets insets) {
    int l, t, r, b;
    if (Build.VERSION.SDK_INT >= 30) {
      Insets in = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
      l = in.left; t = in.top; r = in.right; b = in.bottom;
    } else {
      l = insets.getSystemWindowInsetLeft(); t = insets.getSystemWindowInsetTop();
      r = insets.getSystemWindowInsetRight(); b = insets.getSystemWindowInsetBottom();
      DisplayCutout cut = insets.getDisplayCutout();
      if (cut != null) {
        l = Math.max(l, cut.getSafeInsetLeft());  t = Math.max(t, cut.getSafeInsetTop());
        r = Math.max(r, cut.getSafeInsetRight()); b = Math.max(b, cut.getSafeInsetBottom());
      }
    }
    NeuiBridge.post(NeuiBridge.EV_INSETS, 0, l, t, r, b);
  }

  // The soft keyboard's height over the window (EV_IME_INSET), and the
  // view's pan. API 29 has no ime() type: the system-window inset above the
  // stable one is the keyboard there.
  @SuppressWarnings("deprecation")
  private void postIme(WindowInsets insets) {
    int ime;
    if (Build.VERSION.SDK_INT >= 30) {
      ime = insets.getInsets(WindowInsets.Type.ime()).bottom;
    } else {
      ime = Math.max(0, insets.getSystemWindowInsetBottom() - insets.getStableInsetBottom());
    }
    if (view != null && view.imeBottom != ime) {
      view.imeBottom = ime;
      view.updatePan();
    }
    NeuiBridge.post(NeuiBridge.EV_IME_INSET, 0, ime, 0, 0, 0);
  }

  NeuiSurfaceView surfaceView() { return view; }

  // A band over the status bar while the view is panned up (the soft
  // keyboard): the frame's content slid up would otherwise draw under the
  // status bar. The colour is neui's default frame background for the night
  // mode (a client that paints its own background differs). It takes no
  // touches: they go on to the view below.
  private View shade;

  void panShade(int heightPx) {
    if (heightPx <= 0) {
      if (shade != null) shade.setVisibility(View.GONE);
      return;
    }
    if (shade == null) {
      shade = new View(this);
      ((ViewGroup) view.getParent()).addView(shade, new FrameLayout.LayoutParams(
          ViewGroup.LayoutParams.MATCH_PARENT, heightPx));
    }
    boolean night = (getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK)
                    == Configuration.UI_MODE_NIGHT_YES;
    shade.setBackgroundColor(night ? 0xFF202020 : 0xFFF3F3F3);
    ViewGroup.LayoutParams lp = shade.getLayoutParams();
    if (lp.height != heightPx) { lp.height = heightPx; shade.setLayoutParams(lp); }
    shade.setVisibility(View.VISIBLE);
  }

  void setPointerIconType(int type) {
    if (view != null) view.setPointerIconType(type);
  }

  // ---- Back ------------------------------------------------------------------------

  // Back goes to the neui thread while a frame is up (EV_BACK: an open popup
  // menu, menubar menu or combo list closes; else the topmost modal DIALOG,
  // else this frame gets a close request with the APP_QUIT veto - see
  // platform_android.cpp handle_back). A DIALOG's window posts its own Back
  // for its frame (NeuiDialogs.FrameDialog), a message box takes Back itself. Without a frame it finishes the Activity, as
  // Back always did. Which callback delivers it, per API level:
  //  - 29-32: onBackPressed (no OnBackInvokedDispatcher).
  //  - 33-35: the OnBackInvokedCallback, because the manifest sets
  //    android:enableOnBackInvokedCallback="true" (without it these releases
  //    ignore the registration and call onBackPressed - which would also work).
  //  - 36+ with target SDK 36: the OnBackInvokedCallback; onBackPressed is not
  //    called there at all.
  // Only API 36 has been run (plans/android-host.md, Stage 3 results).
  private Object backCallback;

  private void registerBack() {
    if (Build.VERSION.SDK_INT < 33) return;
    android.window.OnBackInvokedCallback cb = this::onBack;
    backCallback = cb;
    getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
        android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb);
  }

  private void onBack() {
    int frame = view != null ? view.target.frameId : 0;
    if (frame != 0 && !NeuiBridge.ending && !NeuiBridge.mainReturned) {
      NeuiBridge.post(NeuiBridge.EV_BACK, frame, 0, 0, 0, 0);
    } else {
      finish();
    }
  }

  @SuppressWarnings("deprecation")
  @Override public void onBackPressed() {
    onBack();
  }

  // ---- Keys ------------------------------------------------------------------------

  /**
   * Hardware keys neui has a use for are taken here, before any view; the
   * rest (volume, media, a numpad key with Num Lock off ...) go on to Android
   * so its own handling - or the key's fallback - still happens. The answer
   * has to be given now, so it is the pure android_key_wanted, not neui's
   * dispatch. BACK is Back (above), never a key.
   */
  @Override public boolean dispatchKeyEvent(KeyEvent e) {
    if (forwardKey(e, view != null ? view.target.frameId : 0)) return true;
    return super.dispatchKeyEvent(e);
  }

  /**
   * Posts a key event to `frame` when neui takes it (true); a DIALOG's window
   * uses the same rule for its own frame (NeuiDialogs.FrameDialog). No frame
   * bound (0: before the first, after the last): nobody would get it, so
   * Android keeps it.
   */
  // Keys whose press was forwarded, and to which frame (UI thread only).
  private static final android.util.SparseIntArray keysDown = new android.util.SparseIntArray();

  /**
   * Whether a key goes to neui before the input method (a text field's view,
   * NeuiSurfaceView.dispatchKeyEventPreIme). Android hands keys to the IME
   * first, and an IME may keep any: Gboard turns Ctrl+Z into a deleted
   * character and keeps some releases. So, while no composition runs, the
   * keys that are never text go to neui first - Ctrl / Meta chords and those
   * modifiers on their own, Tab, Escape, F1-F12 - and the release of a key
   * whose press neui was given always does. Printable, navigation and
   * editing keys stay IME-first (an IME may compose from them, and a
   * Backspace taken early would overtake a letter still with the IME).
   * A chord pressed within the IME's round trip of a letter (a few ms) can
   * reach neui before that letter: the letter then lands as a stale edit
   * typed at the caret (ime_relative_plan), after the chord.
   */
  static boolean takesBeforeIme(KeyEvent e, boolean composing) {
    final int code = e.getKeyCode(), action = e.getAction();
    if (action == KeyEvent.ACTION_UP) return keysDown.indexOfKey(code) >= 0;
    if (action != KeyEvent.ACTION_DOWN || composing) return false;
    if ((e.getMetaState() & (KeyEvent.META_CTRL_ON | KeyEvent.META_META_ON)) != 0) return true;
    switch (code) {
      case KeyEvent.KEYCODE_CTRL_LEFT: case KeyEvent.KEYCODE_CTRL_RIGHT:
      case KeyEvent.KEYCODE_META_LEFT: case KeyEvent.KEYCODE_META_RIGHT:
      case KeyEvent.KEYCODE_TAB: case KeyEvent.KEYCODE_ESCAPE:
        return true;
      default:
        return code >= KeyEvent.KEYCODE_F1 && code <= KeyEvent.KEYCODE_F12;
    }
  }

  /** The window of `frame` lost the focus: keys still down there are released (KEYUP). */
  static void releaseKeys(int frame) {
    for (int i = keysDown.size() - 1; i >= 0; --i) {
      if (keysDown.valueAt(i) != frame) continue;
      final int code = keysDown.keyAt(i);
      keysDown.removeAt(i);
      NeuiBridge.postInput(NeuiBridge.EV_KEY, frame, KeyEvent.ACTION_UP, code, 0, 0, 0, 0,
                           android.os.SystemClock.uptimeMillis(), 0, 0, 0, 0);
    }
  }

  static boolean forwardKey(KeyEvent e, int frame) {
    final int code = e.getKeyCode(), action = e.getAction();
    if (code == KeyEvent.KEYCODE_BACK
        || (action != KeyEvent.ACTION_DOWN && action != KeyEvent.ACTION_UP))
      return false;
    final int meta = e.getMetaState();
    final int unicode = e.getUnicodeChar(meta);
    if (frame == 0 || !NeuiBridge.started || !NeuiBridge.nativeKeyWanted(meta, code, unicode))
      return false;
    // A release whose press neui never saw (an input method took the press
    // and committed its character as text) is not forwarded: neui would hear
    // a KEYUP with no KEYDOWN. Taken all the same, as its press was.
    // Pairs stay whole both ways: a press neui already holds (its release
    // went missing) gets its KEYUP first; a release of a press neui never got
    // is taken but not forwarded.
    if (action == KeyEvent.ACTION_DOWN) {
      final int was = keysDown.get(code, 0);
      // A typematic repeat of a key released already (synthetically, when
      // its window lost the focus) must not start a second press: its real
      // release would be a second KEYUP.
      if (was == 0 && e.getRepeatCount() > 0) return true;
      if (was != 0 && e.getRepeatCount() == 0) {
        NeuiBridge.postInput(NeuiBridge.EV_KEY, was, KeyEvent.ACTION_UP, code, 0, 0, 0, 0,
                             e.getEventTime(), 0, 0, 0, 0);
      }
      keysDown.put(code, frame);
    } else {
      final int was = keysDown.get(code, 0);
      if (was == 0) return true;
      keysDown.delete(code);
      frame = was;   // the release goes where its press went
    }
    NeuiBridge.postInput(NeuiBridge.EV_KEY, frame, action, code, e.getRepeatCount(), unicode,
                         meta, 0, e.getEventTime(), 0, 0, 0, 0);
    return true;
  }

  // ---- Configuration -------------------------------------------------------------

  // The animator duration scale (Developer options, and Settings >
  // Accessibility > Remove animations, which sets it to 0) is neui's reduced
  // motion. A global setting with no configuration change of its own: watched
  // once per process.
  private static ContentObserver animatorObserver;

  private void watchAnimatorScale() {
    if (animatorObserver != null) return;
    final android.content.Context app = getApplicationContext();
    animatorObserver = new ContentObserver(NeuiBridge.ui) {
      @Override public void onChange(boolean selfChange) {
        // The same configuration every other path posts: the current
        // Activity's (its night mode / font scale can differ from the
        // application context's), the application's only between instances.
        NeuiActivity a = NeuiBridge.activity;
        NeuiBridge.postConfig(a != null ? a : app);
      }
    };
    app.getContentResolver().registerContentObserver(
        Settings.Global.getUriFor(Settings.Global.ANIMATOR_DURATION_SCALE), false, animatorObserver);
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

  // Visible / not visible: while stopped the neui thread holds its client
  // timers (as a suspended iOS app or a hidden browser tab does) and its
  // session clock (there is no surface to show it on). Counted over the
  // instances: a relaunch can start the new one before the old one stops.
  private static int startedInstances;

  @Override protected void onStart() {
    super.onStart();
    if (startedInstances++ == 0) NeuiBridge.post(NeuiBridge.EV_START, 0, 0, 0, 0, 0);
  }

  @Override protected void onStop() {
    if (--startedInstances == 0) NeuiBridge.post(NeuiBridge.EV_STOP, 0, 0, 0, 0, 0);
    super.onStop();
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
    int frame = view.target.frameId;   // volatile: the UI thread never waits on the frame lock
    if (frame != 0 && !hasFocus) releaseKeys(frame);
    if (frame != 0) NeuiBridge.post(NeuiBridge.EV_FOCUS, frame, hasFocus ? 1 : 0, 0, 0, 0);
  }

  @Override public void onConfigurationChanged(Configuration config) {
    super.onConfigurationChanged(config);
    // Density, night mode and font scale arrive here (a new size follows
    // through surfaceChanged); the neui thread applies whichever changed.
    applyBarAppearance(config);
    NeuiBridge.postConfig(this);
    // A dialog window keeps fitting the display (rotation, a size change).
    NeuiDialogs.relayout(this);
  }

  @Override protected void onDestroy() {
    if (Build.VERSION.SDK_INT >= 33 && backCallback != null)
      getOnBackInvokedDispatcher().unregisterOnBackInvokedCallback(
          (android.window.OnBackInvokedCallback) backCallback);
    instances.remove(this);
    if (NeuiBridge.activity == this)
      NeuiBridge.activity = instances.isEmpty() ? null : instances.get(instances.size() - 1);
    // This instance's dialog and message-box windows go with it (silently: a
    // window going is no close request); the next instance shows them again.
    NeuiDialogs.detachAll(this);
    // A document picker this instance started: its result comes to the next
    // instance, unless this one finishes for good - then it is "cancelled".
    NeuiFiles.detach(this);
    // finish() (by the app or the system; Back is a close request with a veto
    // while a frame is up, see onBack), and no other instance left to show the
    // frames: the session ends, the frames close without a veto. A recreation or the system reclaiming a stopped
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
