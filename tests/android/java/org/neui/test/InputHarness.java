package org.neui.test;

import android.app.Activity;
import android.app.Instrumentation;
import android.app.UiAutomation;
import android.content.Intent;
import android.graphics.Bitmap;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.PixelCopy;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;

import java.io.BufferedReader;
import java.io.FileInputStream;
import java.io.InputStreamReader;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;

/**
 * The Android input harness (plans/android-host.md, Stage 3): runs in the
 * process of the test-only client tests/android/input_client.cpp, injects real
 * input through UiAutomation (touch, mouse, wheel, keys, Back) and changes the
 * system the way a user would (night mode, font scale, rotation, a display
 * cutout, Home), and asserts on what neui DELIVERED - the client logs every
 * event it receives to logcat (tag neui-ev) - and on what is on the surface
 * (PixelCopy). The client's layout is mirrored below in dp.
 *
 * Arguments: `-e mode run` (default) or `-e mode pump`: the client runs its
 * own pump_once loop; then only the timer / clock checks run.
 *
 * Every system setting it changes is snapshotted first and put back in a
 * finally (rotation, night mode, font scale, the cutout overlay);
 * tests/android/instrument_run.sh restores the rotation again on exit.
 */
public final class InputHarness extends Instrumentation {
  static final String TAG = "neui-harness";
  static final String PKG = "org.neui.tests.input_client";

  private final StringBuilder report = new StringBuilder();
  private int failures;
  private Bundle args;
  private HandlerThread copyThread;
  private Handler copyHandler;

  // ---- The client's layout (input_client.cpp), dp below the client origin ----
  static final float[] BTN    = { 10, 10, 150, 44 };
  static final float[] CHK    = { 280, 10, 110, 44 };
  static final float[] KNOB   = { 10, 70, 100, 100 };
  static final float[] SLIDER = { 130, 100, 200, 40 };
  static final float[] INPUT  = { 10, 180, 300, 40 };
  static final float[] SEC    = { 10, 230, 300, 200 };
  static final float[] GRID   = { 10, 440, 300, 200 };
  static final float[] IMG    = { 320, 230, 70, 70 };
  static final float[] COMBO  = { 320, 310, 80, 30 };
  static final float[] BTN2   = { 170, 10, 100, 44 };

  private Activity activity;
  private volatile String startInsets;   // the client's first INSETS line (portrait)
  private float density;
  private int clientX, clientY;   // dp: the client origin in the frame (status bar + band)
  private int[] viewOnScreen = new int[2];

  private void say(String s) {
    Log.i(TAG, s);
    report.append(s).append('\n');
  }

  private void check(boolean ok, String what) {
    if (!ok) ++failures;
    say((ok ? "ok:   " : "FAIL: ") + what);
  }

  @Override public void onCreate(Bundle arguments) {
    super.onCreate(arguments);
    args = arguments;
    start();
  }

  @Override public void onStart() {
    super.onStart();
    copyThread = new HandlerThread("neui-harness-copy");
    copyThread.start();
    copyHandler = new Handler(copyThread.getLooper());
    String accel = null, user = null, night = null, font = null, cutout = null;
    try {
      accel = shell("settings get system accelerometer_rotation").trim();
      user = shell("settings get system user_rotation").trim();
      night = nightMode();
      font = shell("settings get system font_scale").trim();
      cutout = enabledCutout();
      say("snapshot: accelerometer_rotation=" + accel + " user_rotation=" + user + " night=" + night
          + " font_scale=" + font + " cutout=" + (cutout.isEmpty() ? "none" : cutout));
      run();
    } catch (Throwable t) {
      check(false, "harness threw " + t);
      Log.e(TAG, "harness", t);
    } finally {
      try {
        // The cutout first, while the rotation is still frozen (see
        // restoreCutoutAndWait), then everything else.
        restoreCutoutAndWait(cutout);
        getUiAutomation().setRotation(UiAutomation.ROTATION_UNFREEZE);
        if (accel != null && !accel.isEmpty() && !accel.equals("null"))
          shell("settings put system accelerometer_rotation " + accel);
        if (user != null && !user.isEmpty() && !user.equals("null"))
          shell("settings put system user_rotation " + user);
        if (night != null) shell("cmd uimode night " + night);
        if (font != null && !font.isEmpty() && !font.equals("null"))
          shell("settings put system font_scale " + font);
        else
          shell("settings delete system font_scale");
        say("restored the rotation, night mode, font scale and cutout settings");
      } catch (Throwable t) {
        check(false, "restoring the settings threw " + t);
      }
      copyThread.quitSafely();
    }
    say(failures == 0 ? "HARNESS PASS" : "HARNESS FAIL (" + failures + ")");
    Bundle result = new Bundle();
    result.putString(REPORT_KEY_STREAMRESULT, report.toString());
    finish(failures == 0 ? Activity.RESULT_OK : Activity.RESULT_CANCELED, result);
  }

  // ---- The run ---------------------------------------------------------------

  private void run() throws Exception {
    final String mode = args.getString("mode", "run");
    UiAutomation ua = getUiAutomation();
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    shell("logcat -c");

    Intent launch = new Intent(Intent.ACTION_MAIN);
    launch.setClassName(PKG, "org.neui.NeuiActivity");
    launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
    if (mode.equals("pump")) launch.putExtra("neui.args", new String[] { "pump" });
    activity = startActivitySync(launch);
    waitForIdleSync();
    density = activity.getResources().getDisplayMetrics().density;
    // The system refuses injected input until the window has the focus
    // (right after the launch transition it can refuse a first DOWN).
    check(waitFor(activity::hasWindowFocus, 5000), "the Activity's window has the focus");
    // A touch stream an earlier run left down (a test killed mid-gesture)
    // makes the dispatcher refuse every injected DOWN: cancel it. Refused,
    // harmlessly, when there is none.
    long tc = SystemClock.uptimeMillis();
    getUiAutomation().injectInputEvent(cancelEvent(tc), true);
    check(waitLog("SHOWN", 8000) != null, "the client showed its frame");
    String client = waitLog("CLIENT ", 8000);
    check(client != null, "the client reported its client rect");
    if (client == null) return;
    parseClient(client);
    // A frame painted (the image needs a paint to decode); then settle.
    SystemClock.sleep(800);

    if (mode.equals("pump")) {
      timersAndClock("pump_once loop");
      return;
    }
    insetsPortrait();
    image();
    font();
    tap();
    doubleTap();
    knobDrag();
    knobDragOff();
    sliderCancel();
    longPress();
    sectionSwipe();
    gridSwipe();
    gridTap();
    tapReleasedElsewhere();
    combo();
    staleGestureUnderOverlay();
    mouse();
    wheel();
    keys();
    pauseMidDrag();
    back();
    timersAndClock("run()");
    nightSwitch();
    fontScale();
    rotationAndCutout();
  }

  // ---- The checks ----------------------------------------------------------------

  private void insetsPortrait() throws Exception {
    String ins = lastLog("INSETS ");
    startInsets = ins;
    say("portrait: " + lastLog("CLIENT ") + " / " + ins);
    check(clientY > 0, "edge to edge: the client origin is below the status bar (" + clientY + " dp)");
    int[] in = ints(ins, 1);
    check(in != null && in[1] == clientY,
          "safe_area_insets top equals the client origin (status bar + menubar band)");
    // The surface covers the window: its top is the screen's top.
    SurfaceView sv = surfaceView(activity);
    int[] loc = new int[2];
    sv.getLocationOnScreen(loc);
    check(loc[1] == 0 && sv.getHeight() == activity.getWindow().getDecorView().getHeight(),
          "the surface covers the whole window, under the status bar (top " + loc[1] + ")");
  }

  private void image() {
    Bitmap b = copy(activity);
    check(b != null, "PixelCopy of the surface");
    if (b == null) return;
    int x0 = Math.round((IMG[0] + clientX) * density), y0 = Math.round((IMG[1] + clientY) * density);
    int w = Math.round(IMG[2] * density), h = Math.round(IMG[3] * density);
    HashSet<Integer> colours = new HashSet<>();
    for (int y = y0; y < y0 + h && y < b.getHeight(); y += 2)
      for (int x = x0; x < x0 + w && x < b.getWidth(); x += 2) colours.add(b.getPixel(x, y));
    say("image: " + colours.size() + " distinct colours in the IMAGE widget");
    check(colours.size() > 200, "the IMAGE widget shows myimage.png from the APK's assets");
  }

  private void font() throws Exception {
    // Logged by the client before SHOWN (the harness cleared logcat first).
    String fam = waitLog("FONT ", 3000), w = waitLog("FONTW ", 3000);
    check(fam != null && fam.equals("FONT [Neui Test Font]"),
          "a font by relative path loads from the APK's assets (" + fam + ")");
    int[] wv = ints(w, 1);
    check(wv != null && wv[0] == 80, "its glyphs measure as packed: \"AAAA\" at 20 px = 80 (" + w + ")");
  }

  // A touch that goes down on one button and is lifted on another (past the
  // slop, nothing scrollable under it) is no tap on either.
  private void tapReleasedElsewhere() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    float[] a = center(BTN), b = center(BTN2);
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, a[0], a[1], t, t);
    for (int i = 1; i <= 5; ++i) {
      SystemClock.sleep(16);
      touch(MotionEvent.ACTION_MOVE, a[0] + (b[0] - a[0]) * i / 5f, a[1], t, SystemClock.uptimeMillis());
    }
    touch(MotionEvent.ACTION_UP, b[0], b[1], t, SystemClock.uptimeMillis());
    SystemClock.sleep(500);
    List<String> ev = events();
    check(count(ev, "EV DOWN") == 0 && count(ev, "EV CLICK") == 0,
          "down on one button, lifted on another: no press, no click (" + ev.size() + " events)");
  }

  // The open combo list takes the touch stream: a swipe in it selects
  // nothing, a tap on a row commits that row.
  private void combo() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    tapAt(center(COMBO));
    SystemClock.sleep(300);
    float[] row = toScreen(COMBO[0] + 20, COMBO[1] + COMBO[3] + 120);
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, row[0], row[1], t, t);
    for (int i = 1; i <= 6; ++i) {
      SystemClock.sleep(16);
      touch(MotionEvent.ACTION_MOVE, row[0], row[1] - i * 30, t, SystemClock.uptimeMillis());
    }
    touch(MotionEvent.ACTION_UP, row[0], row[1] - 180, t, SystemClock.uptimeMillis());
    SystemClock.sleep(300);
    check(count(events(), "ITEM combo") == 0, "a swipe in the open combo list selects nothing");
    tapAt(toScreen(COMBO[0] + 20, COMBO[1] + COMBO[3] + 40));
    String item = waitLog("ITEM combo", 3000);
    check(item != null, "a tap on a row of the open combo list commits it (" + item + ")");
    SystemClock.sleep(300);
  }

  // A touch stream whose UP was lost (a knob still held) and a new stream
  // that goes down on an overlay (the menubar band): the held press must
  // still end (UP, GESTURE_END), the band opens its menu. The system's input
  // dispatcher refuses an injected DOWN while a stream of the same device is
  // still down, so the lost UP is made where it would be lost - the records
  // go straight to the glue (NeuiBridge.postInput, by reflection: this APK
  // does not link the glue), as NeuiSurfaceView would post them.
  private void staleGestureUnderOverlay() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    float[] k = knobGrip(), band = toScreen(20, -12);
    int[] loc = new int[2];
    surfaceView(activity).getLocationOnScreen(loc);
    long t1 = SystemClock.uptimeMillis();
    postTouch(MotionEvent.ACTION_DOWN, k[0] - loc[0], k[1] - loc[1], t1, true);
    SystemClock.sleep(80);
    long t2 = SystemClock.uptimeMillis();
    postTouch(MotionEvent.ACTION_DOWN, band[0] - loc[0], band[1] - loc[1], t2, true);
    postTouch(MotionEvent.ACTION_UP, band[0] - loc[0], band[1] - loc[1], t2 + 40, false);
    List<String> ev = waitEvents("GESTURE end knob", 3000);
    check(order(ev, "EV DOWN knob", "GESTURE begin knob", "EV UP knob", "GESTURE end knob"),
          "a lost UP under an overlay DOWN: the held knob gets its UP and GESTURE_END");
    check(count(ev, "GESTURE begin knob") == 1 && count(ev, "GESTURE end knob") == 1,
          "a lost UP under an overlay DOWN: begin / end balanced");
    // The band took the new stream and opened its menu; a tap outside closes it.
    tapAt(toScreen(380, 700));
    SystemClock.sleep(300);
  }

  // One EV_TOUCH record for the client's frame, through the glue's own
  // NeuiBridge.postInput (px relative to the surface).
  private void postTouch(int action, float x, float y, long t, boolean newStream) throws Exception {
    ClassLoader cl = activity.getClassLoader();
    Class<?> bridge = Class.forName("org.neui.NeuiBridge", true, cl);
    java.lang.reflect.Method post = bridge.getDeclaredMethod("postInput", int.class, int.class,
        int.class, int.class, int.class, int.class, int.class, int.class, long.class,
        float.class, float.class, float.class, float.class);
    post.setAccessible(true);
    SurfaceView sv = surfaceView(activity);
    java.lang.reflect.Field tf = sv.getClass().getDeclaredField("target");
    tf.setAccessible(true);
    Object target = tf.get(sv);
    java.lang.reflect.Field ff = target.getClass().getDeclaredField("frameId");
    ff.setAccessible(true);
    int frame = ff.getInt(target);
    final int EV_TOUCH = 20;
    post.invoke(null, EV_TOUCH, frame, action, 0, MotionEvent.TOOL_TYPE_FINGER, 0, 0,
                newStream ? 1 : 0, t, x, y, 0f, 0f);
  }

  // Pause in the middle of a knob drag (Home): the grab ends (GESTURE_END),
  // exactly once.
  private void pauseMidDrag() throws Exception {
    // The keyboard of the text field the previous step left must be down
    // before Home: Home while its hide is still in flight leaves the window's
    // IME back animation controller set (the platform's), and the first Back
    // later goes to it - the second-Back fallback in back(). The knob press
    // below would move the focus away from the field and start that hide
    // right before Home, so the focus leaves the field first (the image).
    tapAt(center(IMG));
    boolean down = waitFor(() -> {
      try { return !shell("dumpsys input_method").contains("mInputShown=true"); }
      catch (Exception e) { return false; }
    }, 3000);
    if (!down) say("  (the keyboard was still up before the Home step)");
    SystemClock.sleep(500);
    clearLog();
    float[] c = knobGrip();
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, c[0], c[1], t, t);
    for (int i = 1; i <= 4; ++i) {
      SystemClock.sleep(16);
      touch(MotionEvent.ACTION_MOVE, c[0], c[1] + i * 10, t, SystemClock.uptimeMillis());
    }
    shell("input keyevent KEYCODE_HOME");
    List<String> ev = waitEvents("GESTURE end knob", 5000);
    SystemClock.sleep(500);
    ev = events();
    check(count(ev, "GESTURE begin knob") == 1 && count(ev, "GESTURE end knob") == 1,
          "Home mid-drag: the knob's GESTURE_BEGIN gets exactly one GESTURE_END");
    check(count(ev, "EV CLICK") == 0, "Home mid-drag: no CLICK");
    Intent back = new Intent(Intent.ACTION_MAIN).setClassName(PKG, "org.neui.NeuiActivity")
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
    getContext().startActivity(back);
    waitForIdleSync();
    check(waitFor(() -> surfaceValid(activity), 5000), "back after Home mid-drag: the surface is there");
    SystemClock.sleep(500);
  }

  private void tap() throws Exception {
    clearLog();
    tapAt(center(BTN));
    List<String> ev = waitEvents("EV CLICK btn", 3000);
    check(order(ev, "EV DOWN btn", "EV UP btn", "EV CLICK btn"), "tap: DOWN, UP, CLICK on the button");
    String down = find(ev, "EV DOWN btn");
    check(down != null && (ints(down, 5)[0] & 1) != 0, "tap: the DOWN carries LBUTTON");
    check(count(ev, "EV DOWN") == 1 && count(ev, "EV CLICK") == 1, "tap: one press, one click");
  }

  private void doubleTap() throws Exception {
    SystemClock.sleep(500);   // not a double tap with the tap before
    clearLog();
    float[] c = center(CHK);
    tapAt(c);
    SystemClock.sleep(120);
    tapAt(c);
    List<String> ev = waitEvents("EV CLICK chk", 3000);
    SystemClock.sleep(300);
    ev = events();
    check(order(ev, "EV DOWN chk", "EV UP chk", "EV CLICK chk", "EV DBLCLICK chk", "EV UP chk",
                "EV CLICK chk"),
          "double tap: DOWN UP CLICK DBLCLICK UP CLICK");
  }

  private void knobDrag() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    float[] c = knobGrip();
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, c[0], c[1], t, t);
    // Down from the right of the centre: clockwise, so the value rises.
    for (int i = 1; i <= 12; ++i) {
      SystemClock.sleep(16);
      touch(MotionEvent.ACTION_MOVE, c[0], c[1] + i * 12, t, SystemClock.uptimeMillis());
    }
    touch(MotionEvent.ACTION_UP, c[0], c[1] + 144, t, SystemClock.uptimeMillis());
    List<String> ev = waitEvents("GESTURE end knob", 3000);
    check(order(ev, "EV DOWN knob", "GESTURE begin knob", "VALUE knob", "GESTURE end knob"),
          "knob drag: DOWN, GESTURE_BEGIN, VALUE_CHANGED, GESTURE_END");
    check(count(ev, "GESTURE begin knob") == 1 && count(ev, "GESTURE end knob") == 1,
          "knob drag: begin / end balanced");
    String last = lastOf(ev, "VALUE knob");
    float v = last != null ? Float.parseFloat(last.split(" ")[2]) : 0.5f;
    say("knob value after the drag: " + v);
    check(v > 0.55f, "knob drag clockwise: the value rises");
    check(count(ev, "EV MOVE knob") >= 10, "knob drag: the moves reach the knob (no slop on it)");
    // Double tap: the knob resets to its default (0.5).
    SystemClock.sleep(500);
    clearLog();
    tapAt(c);
    SystemClock.sleep(100);
    tapAt(c);
    ev = waitEvents("VALUE knob", 3000);
    SystemClock.sleep(300);
    ev = events();
    String reset = lastOf(ev, "VALUE knob");
    check(contains(ev, "EV DBLCLICK knob") && reset != null && reset.endsWith(" 0.500"),
          "double tap on the knob: DBLCLICK resets it to the default (" + reset + ")");
  }

  private void knobDragOff() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    float[] c = knobGrip();
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, c[0], c[1], t, t);
    for (int i = 1; i <= 10; ++i) {
      SystemClock.sleep(16);
      touch(MotionEvent.ACTION_MOVE, c[0] + i * 40, c[1] + i * 25, t, SystemClock.uptimeMillis());
    }
    touch(MotionEvent.ACTION_UP, c[0] + 400, c[1] + 250, t, SystemClock.uptimeMillis());
    List<String> ev = waitEvents("GESTURE end knob", 3000);
    check(count(ev, "GESTURE begin knob") == 1 && count(ev, "GESTURE end knob") == 1,
          "knob drag released off the knob: GESTURE_END still comes (the UP goes to the press)");
    check(count(ev, "EV CLICK") == 0, "knob drag released off the knob: no CLICK");
  }

  private void sliderCancel() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    float[] c = center(SLIDER);
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, c[0], c[1], t, t);
    for (int i = 1; i <= 5; ++i) {
      SystemClock.sleep(16);
      touch(MotionEvent.ACTION_MOVE, c[0] + i * 20, c[1], t, SystemClock.uptimeMillis());
    }
    touch(MotionEvent.ACTION_CANCEL, c[0] + 100, c[1], t, SystemClock.uptimeMillis());
    List<String> ev = waitEvents("GESTURE end slider", 3000);
    check(order(ev, "EV DOWN slider", "GESTURE begin slider", "GESTURE end slider"),
          "ACTION_CANCEL mid-drag: the slider's GESTURE_BEGIN gets its GESTURE_END");
    check(count(ev, "EV CLICK slider") == 0, "ACTION_CANCEL mid-drag: no CLICK");
  }

  private void longPress() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    shell("logcat -c");
    float[] c = knobGrip();
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, c[0], c[1], t, t);
    SystemClock.sleep(900);
    touch(MotionEvent.ACTION_UP, c[0], c[1], t, SystemClock.uptimeMillis());
    // The long press is a right click: RBUTTON_DOWN opens the knob's reset
    // menu at the press point (a blocking popup_menu, Stage 4); its RBUTTON_UP
    // follows once the menu has closed. The menu's one row, "Reset to
    // default", resets the knob to 0.5.
    List<String> ev = waitEvents("EV RDOWN knob", 3000);
    SystemClock.sleep(400);
    check(count(events(), "EV RUP knob") == 0, "long press: the reset menu is up (the RBUTTON_DOWN handler blocks)");
    float[] row = { c[0] + 40 * density, c[1] + 15 * density };
    tapAt(row);
    waitEvents("EV RUP knob", 3000);
    SystemClock.sleep(200);
    ev = events();
    check(order(ev, "EV DOWN knob", "GESTURE begin knob", "EV UP knob", "GESTURE end knob",
                "EV RDOWN knob", "VALUE knob", "EV RUP knob"),
          "long press on the knob: the left press ends (UP, GESTURE_END), then RBUTTON DOWN, the menu's pick, UP");
    String rdown = find(ev, "EV RDOWN knob");
    check(rdown != null && (ints(rdown, 5)[0] & 2) != 0, "long press: RBUTTON_DOWN carries RBUTTON");
    check(count(ev, "EV CLICK") == 0, "long press: no CLICK on release");
    String reset = lastOf(ev, "VALUE knob");
    check(reset != null && reset.endsWith(" 0.500"),
          "long press: the knob's reset menu resets it to its default (" + reset + ")");
    check(count(ev, "EV DOWN") == 1, "long press: the menu's tap reaches no widget under it");
  }

  private void sectionSwipe() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    float[] c = center(SEC);
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, c[0], c[1] + 150, t, t);
    for (int i = 1; i <= 10; ++i) {
      SystemClock.sleep(10);
      touch(MotionEvent.ACTION_MOVE, c[0], c[1] + 150 - i * 40, t, SystemClock.uptimeMillis());
    }
    touch(MotionEvent.ACTION_UP, c[0], c[1] + 150 - 400, t, SystemClock.uptimeMillis());
    List<String> atUp = events();
    SystemClock.sleep(1500);
    List<String> ev = events();
    int yAtUp = lastScroll(atUp), yEnd = lastScroll(ev);
    say("section swipe: scroll_y " + yAtUp + " at the release, " + yEnd + " after the glide");
    check(yAtUp > 50, "swipe up on the scrolling SECTION scrolls it down");
    check(yEnd > yAtUp + 20, "the SECTION keeps gliding after the release (momentum)");
    check(count(ev, "EV DOWN") == 0 && count(ev, "EV CLICK") == 0, "the swipe pressed nothing");
  }

  private void gridSwipe() throws Exception {
    SystemClock.sleep(800);
    clearLog();
    Bitmap before = copy(activity);
    float[] c = center(GRID);
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, c[0], c[1] + 150, t, t);
    for (int i = 1; i <= 10; ++i) {
      SystemClock.sleep(10);
      touch(MotionEvent.ACTION_MOVE, c[0], c[1] + 150 - i * 30, t, SystemClock.uptimeMillis());
    }
    touch(MotionEvent.ACTION_UP, c[0], c[1] + 150 - 300, t, SystemClock.uptimeMillis());
    Bitmap atUp = copy(activity);
    SystemClock.sleep(1500);
    Bitmap after = copy(activity);
    List<String> ev = events();
    check(count(ev, "GRIDROW") == 0, "grid swipe: no row selected by the swipe");
    long d1 = diffRegion(before, atUp, GRID), d2 = diffRegion(atUp, after, GRID);
    say("grid swipe: " + d1 + " px changed by the drag, " + d2 + " more by the glide");
    check(d1 > 1000, "grid swipe: the rows moved");
    check(d2 > 1000, "grid swipe: the grid kept gliding after the release");
  }

  private void gridTap() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    tapAt(center(GRID));
    check(waitLog("GRIDROW grid", 3000) != null, "grid tap: a row is selected");
  }

  private void mouse() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    float[] b = center(BTN), k = center(CHK);
    long t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_HOVER_ENTER, b[0], b[1], 0, 0, t, t, 0, 0);
    for (int i = 0; i <= 8; ++i)
      mouseEvent(MotionEvent.ACTION_HOVER_MOVE, b[0] + (k[0] - b[0]) * i / 8f, b[1], 0, 0, t,
                 SystemClock.uptimeMillis(), 0, 0);
    List<String> ev = waitEvents("EV ENTER chk", 3000);
    check(order(ev, "EV ENTER btn", "EV LEAVE btn", "EV ENTER chk"), "mouse hover: ENTER / LEAVE follow the pointer");
    check(count(ev, "EV HOVER btn") > 0, "mouse hover: MOUSE_MOVE with no button");
    // The cursor: over the text field the I-beam (PointerIcon.TYPE_TEXT, 1008),
    // as the view will resolve it for the mouse.
    float[] in = center(INPUT);
    mouseEvent(MotionEvent.ACTION_HOVER_MOVE, in[0], in[1], 0, 0, t, SystemClock.uptimeMillis(), 0, 0);
    check(waitFor(() -> pointerIconType() == 1008, 3000),
          "mouse over the text field: the I-beam pointer icon (" + pointerIconType() + ")");
    mouseEvent(MotionEvent.ACTION_HOVER_MOVE, b[0], b[1], 0, 0, t, SystemClock.uptimeMillis(), 0, 0);
    check(waitFor(() -> pointerIconType() == 1000, 3000),
          "mouse back over the button: the arrow (" + pointerIconType() + ")");
    clearLog();
    t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_DOWN, b[0], b[1], MotionEvent.BUTTON_PRIMARY, 0, t, t, 0, 0);
    mouseEvent(MotionEvent.ACTION_UP, b[0], b[1], 0, 0, t, SystemClock.uptimeMillis(), 0, 0);
    ev = waitEvents("EV CLICK btn", 3000);
    check(order(ev, "EV DOWN btn", "EV UP btn", "EV CLICK btn"), "mouse click: DOWN UP CLICK");
    String d = find(ev, "EV DOWN btn");
    check(d != null && (ints(d, 5)[0] & 1) != 0, "mouse click: LBUTTON in the DOWN's buttonmap");
    clearLog();
    float[] kn = center(KNOB);
    t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_DOWN, kn[0], kn[1], MotionEvent.BUTTON_SECONDARY, 0, t, t, 0, 0);
    mouseEvent(MotionEvent.ACTION_UP, kn[0], kn[1], 0, 0, t, SystemClock.uptimeMillis(), 0, 0);
    ev = waitEvents("EV RUP knob", 3000);
    String r = find(ev, "EV RDOWN knob");
    check(r != null && (ints(r, 5)[0] & 2) != 0, "mouse right click: RBUTTON_DOWN with RBUTTON");
    // The right click opened the knob's reset menu (Stage 4): Esc closes it.
    key(KeyEvent.KEYCODE_ESCAPE, 0);
    SystemClock.sleep(300);
    // Ctrl held: the buttonmap carries CONTROL. (After a pause: a second left
    // press within 400 ms at the same spot would be a double click.)
    SystemClock.sleep(500);
    clearLog();
    t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_DOWN, b[0], b[1], MotionEvent.BUTTON_PRIMARY,
               KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON, t, t, 0, 0);
    mouseEvent(MotionEvent.ACTION_UP, b[0], b[1], 0, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON,
               t, SystemClock.uptimeMillis(), 0, 0);
    ev = waitEvents("EV CLICK btn", 3000);
    d = find(ev, "EV DOWN btn");
    say("mouse click with Ctrl: " + d);
    check(d != null && (ints(d, 5)[0] & 0x8) != 0, "mouse click with Ctrl: CONTROL in the buttonmap");
  }

  private void wheel() throws Exception {
    SystemClock.sleep(500);
    clearLog();
    float[] s = center(SEC);
    long t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_SCROLL, s[0], s[1], 0, 0, t, t, -1f, 0f);   // one notch down
    SystemClock.sleep(600);
    List<String> ev = events();
    int y = lastScroll(ev);
    check(y > 0, "wheel down over the SECTION scrolls it (" + y + ")");
    clearLog();
    float[] k = center(KNOB);
    t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_SCROLL, k[0], k[1], 0, 0, t, t, 1f, 0f);    // one notch up
    ev = waitEvents("EV WHEEL knob", 3000);
    String w = find(ev, "EV WHEEL knob");
    int[] wi = ints(w, 5);   // buttonmap delta horizontal flipped
    check(w != null && wi[1] == 1 && wi[2] == 0 && wi[3] == 0,
          "wheel up over the knob: delta +1, vertical, is_flipped 0 (" + w + ")");
    check(count(ev, "VALUE knob") >= 1, "wheel over the knob changes its value");
    clearLog();
    t = SystemClock.uptimeMillis();
    int shift = KeyEvent.META_SHIFT_ON | KeyEvent.META_SHIFT_LEFT_ON;
    mouseEvent(MotionEvent.ACTION_SCROLL, k[0], k[1], 0, shift, t, t, 1f, 0f);
    ev = waitEvents("EV WHEEL knob", 3000);
    w = find(ev, "EV WHEEL knob");
    wi = ints(w, 5);
    check(w != null && wi[1] == -1 && wi[2] == 1 && (wi[0] & 0x4) != 0,
          "Shift + wheel up: horizontal, negated, SHIFT in the buttonmap (" + w + ")");
  }

  private void keys() throws Exception {
    SystemClock.sleep(300);
    clearLog();
    tapAt(center(INPUT));
    check(waitLog("FOCUS input 1", 3000) != null, "tap on the text field focuses it");
    clearLog();
    key(KeyEvent.KEYCODE_A, 0);
    List<String> ev = waitEvents("KEY CHAR input 97", 3000);
    SystemClock.sleep(300);
    ev = events();
    // A text field is the input method's editor (Stage 5), and Android hands
    // a hardware key to the input method first: one that types it itself
    // (Gboard does) commits the character - a KEYCHAR, no KEYDOWN / KEYUP -
    // one that passes it on leaves the key path. One 'a' either way.
    final boolean keyPath = contains(ev, "KEY DOWN input 65 0");
    check(count(ev, "KEY CHAR input 97") == 1
          && (keyPath ? order(ev, "KEY DOWN input 65 0", "KEY CHAR input 97 0", "KEY UP input 65 0")
                      : count(ev, "KEY UP input 65") == 0),
          "a key: KEYDOWN, KEYCHAR 'a', KEYUP - or its KEYCHAR alone when the input method typed it; one 'a' ("
          + (keyPath ? "the key path" : "through the input method") + ")");
    say("PATH: a hardware letter in the text field came " + (keyPath ? "on the key path" : "through the input method"));
    clearLog();
    // Shift on its own: a key with the state after it, no KEYCHAR.
    int sh = KeyEvent.META_SHIFT_ON | KeyEvent.META_SHIFT_LEFT_ON;
    long t = SystemClock.uptimeMillis();
    inject(new KeyEvent(t, t, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_SHIFT_LEFT, 0, sh));
    inject(new KeyEvent(t, t + 30, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_SHIFT_LEFT, 1, sh));   // a repeat
    inject(new KeyEvent(t, t + 60, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_SHIFT_LEFT, 0, 0));
    ev = waitEvents("KEY UP input 16", 3000);
    check(order(ev, "KEY DOWN input 16 1", "KEY UP input 16 0"), "Shift alone: KEYDOWN (SHIFT) then KEYUP (none)");
    check(count(ev, "KEY DOWN input 16") == 1, "Shift alone: its typematic repeat is dropped");
    check(count(ev, "KEY CHAR") == 0, "Shift alone: no KEYCHAR");
    clearLog();
    // Ctrl+S: the menubar accelerator, and no 's' typed.
    int ctrl = KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON;
    t = SystemClock.uptimeMillis();
    inject(new KeyEvent(t, t, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_CTRL_LEFT, 0, ctrl));
    inject(new KeyEvent(t, t + 10, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_S, 0, ctrl));
    inject(new KeyEvent(t, t + 20, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_S, 0, ctrl));
    inject(new KeyEvent(t, t + 30, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_CTRL_LEFT, 0, 0));
    String menu = waitLog("MENU save", 3000);
    ev = events();
    check(menu != null, "Ctrl+S: the menubar accelerator fires its item");
    check(count(ev, "KEY CHAR") == 0, "Ctrl+S: no KEYCHAR");
    clearLog();
    // Tab moves the focus on.
    key(KeyEvent.KEYCODE_TAB, 0);
    String f = waitLogMatching("FOCUS input 0", l -> true, 3000);
    ev = events();
    if (f == null) {
      // Where did it go? The platform layer's and the input pipeline's view.
      say("  Tab did not reach neui; logcat:");
      for (String l : shell("logcat -d -v threadtime -s neui:I neui-ev:I InputMethodManager:* ImeTracker:* "
                            + "InputDispatcher:* ViewRootImpl:*").split("\n"))
        if (!l.contains("TICK") && !l.contains("ANIM")) say("    " + l);
    }
    check(f != null, "Tab: the focus leaves the text field");
    check(count(ev, "KEY DOWN input 9") == 0, "Tab is traversal, not a KEYDOWN");
    clearLog();
    // A key Android keeps for itself: volume - no event in neui.
    key(KeyEvent.KEYCODE_VOLUME_UP, 0);
    SystemClock.sleep(400);
    check(count(events(), "KEY ") == 0, "volume up is left to Android");

    // Editing keys reach the focused text field: type, Backspace, Home, End,
    // Ctrl+A (the text after each key is what the client read back).
    clearLog();
    tapAt(center(INPUT));
    waitLog("FOCUS input 1", 3000);
    // Empty it first: it still holds the 'a' typed above.
    key(KeyEvent.KEYCODE_A, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    key(KeyEvent.KEYCODE_DEL, 0);
    for (int code : new int[] { KeyEvent.KEYCODE_A, KeyEvent.KEYCODE_B, KeyEvent.KEYCODE_C,
                                KeyEvent.KEYCODE_DEL, KeyEvent.KEYCODE_MOVE_HOME, KeyEvent.KEYCODE_X,
                                KeyEvent.KEYCODE_MOVE_END, KeyEvent.KEYCODE_Y })
      key(code, 0);
    check(waitLog("TEXT [xaby]", 3000) != null,
          "typing, Backspace, Home and End edit the text field (" + lastLog("TEXT ") + ")");
    key(KeyEvent.KEYCODE_A, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    key(KeyEvent.KEYCODE_Z, 0);
    check(waitLog("TEXT [z]", 3000) != null,
          "Ctrl+A selects all, the next key replaces it (" + lastLog("TEXT ") + ")");

    // The in-frame menubar by touch: tap File in the band (below the status
    // bar), then Save in its dropdown.
    clearLog();
    tapAt(toScreen(20, -12));
    SystemClock.sleep(300);
    tapAt(toScreen(40, 12));
    check(waitLog("MENU save", 3000) != null, "menubar by touch: File > Save fires its item");
  }

  private void back() throws Exception {
    // With the text field focused its input method is up, and Back would
    // first close the keyboard (Android's order, Stage 5): the focus goes to
    // the image first, until the keyboard has stayed down for a moment (after
    // the Home + return just before, the system may bring it back on its
    // own). A drag Home left down is cancelled first: the dispatcher refuses
    // a new injected DOWN until it is.
    waitFor(activity::hasWindowFocus, 3000);
    getUiAutomation().injectInputEvent(cancelEvent(SystemClock.uptimeMillis()), true);
    Cond down = () -> {
      try { return !shell("dumpsys input_method").contains("mInputShown=true"); }
      catch (Exception e) { return false; }
    };
    for (int i = 0; i < 4; ++i) {
      SystemClock.sleep(300);
      tapAt(center(IMG));
      if (waitFor(down, 2000)) {
        SystemClock.sleep(800);
        if (down.ok()) break;
      }
    }
    clearLog();
    getUiAutomation().performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK);
    boolean vetoed = waitLog("QUIT veto", 3000) != null;
    if (!vetoed && shell("logcat -d -s ImeTracker:*").contains("fromUser true")) {
      // The input method's back callback was still registered from the
      // keyboard that just went (seen with Gboard on this image, about one
      // run in six): it took this Back. Android's order, not neui's - the
      // next Back is the app's.
      say("FALLBACK: the first Back went to the input method (its back callback outlived the keyboard); Back again");
      getUiAutomation().performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK);
      vetoed = waitLog("QUIT veto", 3000) != null;
    }
    if (!vetoed) {
      say("  Back brought no APP_QUIT; keyboard shown: "
          + shell("dumpsys input_method").contains("mInputShown=true") + "; log:");
      for (String l : shell("logcat -d -v threadtime -s neui:I neui-ev:I ImeTracker:* CoreBackPreview:*")
                          .split("\n"))
        if (!l.contains("TICK") && !l.contains("ANIM")) say("    " + l);
    }
    check(vetoed, "Back: APP_QUIT delivered, the client vetoes it");
    SystemClock.sleep(500);
    check(!activity.isFinishing() && !activity.isDestroyed(), "Back vetoed: the Activity stays");
  }

  private void timersAndClock(String phase) throws Exception {
    SystemClock.sleep(300);
    int t0 = lastInt("TICK "), a0 = lastInt("ANIM ");
    SystemClock.sleep(2000);
    int t1 = lastInt("TICK "), a1 = lastInt("ANIM ");
    say(phase + ": " + (t1 - t0) + " timer ticks (50 ms) and " + (a1 - a0) + " clock paints in 2 s");
    check(t1 - t0 >= 30 && t1 - t0 <= 42, phase + ": the 50 ms client timer ticks about 20 times a second");
    check(a1 - a0 >= 30 && a1 - a0 <= 130, phase + ": the animation clock repaints its widget");
    // Stopped (Home): no ticks; back: no catch-up burst.
    shell("input keyevent KEYCODE_HOME");
    check(waitFor(() -> !surfaceValid(activity), 5000), phase + ": home: the surface is gone");
    SystemClock.sleep(400);
    int s0 = lastInt("TICK "), sa0 = lastInt("ANIM ");
    SystemClock.sleep(2000);
    int s1 = lastInt("TICK "), sa1 = lastInt("ANIM ");
    say(phase + ": stopped: " + (s1 - s0) + " ticks, " + (sa1 - sa0) + " clock paints in 2 s");
    check(s1 - s0 <= 1, phase + ": no client-timer ticks while stopped");
    check(sa1 - sa0 == 0, phase + ": no clock paints while stopped");
    Intent back = new Intent(Intent.ACTION_MAIN).setClassName(PKG, "org.neui.NeuiActivity")
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
    getContext().startActivity(back);
    waitForIdleSync();
    check(waitFor(() -> surfaceValid(activity), 5000), phase + ": back: the surface is there again");
    // The window is measured, not assumed: reading the log takes its own time
    // on a slow emulator, and 150 ms that really were 250 hold two more ticks.
    long u0 = SystemClock.uptimeMillis();
    int r0 = lastInt("TICK ");
    SystemClock.sleep(150);
    int r1 = lastInt("TICK ");
    long burstMs = SystemClock.uptimeMillis() - u0;
    // The rate is measured as at the start (2 s, the same bounds), after a
    // second for the surface to come back: in that first second a 2-core
    // software-GL emulator delivered 12-13 of the 20 ticks while it rebuilt
    // the surface, and 40 in 2 s before the Home.
    SystemClock.sleep(1000);
    int r2 = lastInt("TICK "), ra2 = lastInt("ANIM ");
    SystemClock.sleep(2000);
    int r3 = lastInt("TICK ");
    say(phase + ": resumed: " + (r1 - r0) + " ticks in the first " + burstMs + " ms, " + (r2 - r1) + " in the next second, "
        + (r3 - r2) + " in the 2 s after");
    // One tick per 50 ms plus two; a catch-up after 2.4 s stopped would be 48.
    check(r1 - r0 <= burstMs / 50 + 2, phase + ": no catch-up burst after resuming");
    check(r3 - r2 >= 30 && r3 - r2 <= 42, phase + ": the timer ticks again, about 20 times a second");
    check(ra2 > sa1, phase + ": the clock runs again");
  }

  private void nightSwitch() throws Exception {
    String was = nightMode();
    float[] px = { 395, 700 };   // frame background, right of the grid
    int before = pixelAt(px);
    String other = was.equals("yes") ? "no" : "yes";
    shell("cmd uimode night " + other);
    if (!nightMode().equals(other)) {
      // The API 29 `default` image locks day / night (`dumpsys uimode`:
      // mNightModeLocked=true): the command changes nothing.
      say("SKIP: night mode switch: the system keeps night mode '" + nightMode() + "' (locked on this image: "
          + shell("dumpsys uimode").contains("mNightModeLocked=true") + ")");
      return;
    }
    boolean changed = waitFor(() -> pixelAt(px) != before, 5000);
    int after = pixelAt(px);
    say(String.format(Locale.ROOT, "night mode %s -> %s: background %08x -> %08x", was, other, before, after));
    check(changed, "night mode switch: the frame repaints with the other palette");
    check(isDark(after) != isDark(before), "night mode switch: light <-> dark");
    shell("cmd uimode night " + was);
    check(waitFor(() -> pixelAt(px) == before, 5000), "night mode back: the first palette returns");
  }

  private void fontScale() throws Exception {
    clearLog();
    shell("settings put system font_scale 1.3");
    check(waitLog("METRICS 1.300", 5000) != null, "font scale 1.3: METRICS_CHANGED with ui_scale 1.3");
    clearLog();
    shell("settings put system font_scale 1.0");
    check(waitLog("METRICS 1.000", 5000) != null, "font scale back: METRICS_CHANGED with ui_scale 1.0");
  }

  private void rotationAndCutout() throws Exception {
    UiAutomation ua = getUiAutomation();
    clearLog();
    ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
    String r = waitLogMatching("RESIZE ", l -> { int[] v = ints(l, 1); return v != null && v[0] > v[1]; }, 6000);
    check(r != null, "rotation: RESIZE to landscape (" + r + ")");
    SystemClock.sleep(800);
    say("landscape: " + lastLog("CLIENT ") + " / " + lastLog("INSETS "));
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    if (waitLogMatching("RESIZE ", l -> { int[] v = ints(l, 1); return v != null && v[0] < v[1]; }, 4000) == null) {
      // Android 10 can drop a turn, as below: ask once more, and say so.
      say("rotation back: no RESIZE to portrait after 4 s (user_rotation "
          + shell("settings get system user_rotation").trim() + "): turning again");
      ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
      SystemClock.sleep(500);
      ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    }
    check(waitLogMatching("RESIZE ", l -> { int[] v = ints(l, 1); return v != null && v[0] < v[1]; }, 6000) != null,
          "rotation back: RESIZE to portrait");
    SystemClock.sleep(800);
    // A display cutout (the emulator's "tall" emulation overlay): a taller top
    // inset in portrait, a side inset in landscape.
    String tallPkg = "com.android.internal.display.cutout.emulation.tall";
    if (!shell("cmd overlay list").contains(tallPkg)) {
      say("no cutout emulation overlay on this image: cutout checks skipped");
      return;
    }
    int topBefore = ints(lastLog("INSETS "), 1)[1];
    final int sysBefore = systemTopPx();
    clearLog();
    shell("cmd overlay enable-exclusive --category " + tallPkg);
    // The emulated cutout makes the top inset taller only where it reaches
    // below the status bar and any cutout the display already has: Android's
    // own top inset says whether it does (the pixel_6 profile's API 36 image
    // has a cutout of its own, its status bar 49 dp, as tall as the tall one).
    final int[] sysSeen = { -1 };   // the last top inset Android reported (none while it relays out)
    if (!waitFor(() -> { int t = systemTopPx(); if (t >= 0) sysSeen[0] = t; return t > sysBefore; }, 8000)) {
      if (sysBefore < 0 || sysSeen[0] < 0)
        check(false, "cutout: Android's own top inset can be read (" + sysBefore + ", " + sysSeen[0] + ")");
      else
        say("SKIP: cutout: the emulated cutout leaves Android's own top inset at " + sysSeen[0]
            + " px (was " + sysBefore + "): no taller top inset to report");
    } else {
      String m = waitLogMatching("INSETS ", l -> { int[] v = ints(l, 1); return v != null && v[1] > topBefore; }, 8000);
      check(m != null, "cutout: METRICS_CHANGED with a taller top inset (" + m + ", was " + topBefore + ")");
    }
    clearLog();
    ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
    if (waitLogMatching("RESIZE ", l -> { int[] v = ints(l, 1); return v != null && v[0] > v[1]; }, 4000) == null) {
      // Android 10 can drop a turn asked for while it still applies the
      // overlay (its user_rotation is written back): ask once more.
      say("cutout in landscape: no RESIZE to landscape after 4 s (user_rotation "
          + shell("settings get system user_rotation").trim() + "): turning again");
      ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
      SystemClock.sleep(500);
      ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
    }
    String side = waitLogMatching("INSETS ", l -> { int[] v = ints(l, 1); return v != null && (v[0] > 0 || v[2] > 0); }, 8000);
    check(side != null, "cutout in landscape: a side inset is reported (" + side + ")");
    String cl = lastLog("CLIENT ");
    int[] c = ints(cl, 1);
    check(c != null && c[0] == 0, "cutout in landscape: reported, not subtracted (client x " + (c != null ? c[0] : -1) + ")");
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    SystemClock.sleep(800);
  }

  // The view's PointerIcon as a TYPE_* (NeuiSurfaceView.pointerIcon, read by
  // reflection: this APK does not link the glue). PointerIcon.getType is
  // hidden, so the icon is compared with the system icon of each type it may
  // be. -1 when it cannot be read or is none of them.
  private int pointerIconType() {
    try {
      SurfaceView sv = surfaceView(activity);
      java.lang.reflect.Field f = sv.getClass().getDeclaredField("pointerIcon");
      f.setAccessible(true);
      Object icon = f.get(sv);
      if (icon == null) return -1;
      for (int type : new int[] { 1000, 1002, 1008 })
        if (android.view.PointerIcon.getSystemIcon(activity, type).equals(icon)) return type;
      return -1;
    } catch (ReflectiveOperationException | RuntimeException e) {
      Log.w(TAG, "pointer icon: " + e);
      return -1;
    }
  }

  // Android's own top inset of the Activity's window in px: the status bar or
  // the display cutout, whichever reaches lower. -1 when there are none yet.
  @SuppressWarnings("deprecation")
  private int systemTopPx() {
    final int[] top = { -1 };
    runOnMainSync(() -> {
      android.view.WindowInsets wi = activity.getWindow().getDecorView().getRootWindowInsets();
      if (wi == null) return;
      int t = wi.getSystemWindowInsetTop();
      android.view.DisplayCutout dc = wi.getDisplayCutout();
      if (dc != null) t = Math.max(t, dc.getSafeInsetTop());
      top[0] = t;
    });
    return top[0];
  }

  // ---- Settings ------------------------------------------------------------------

  private String nightMode() throws Exception {
    String s = shell("cmd uimode night").trim();   // "Night mode: no|yes|auto|custom"
    int i = s.lastIndexOf(':');
    return i >= 0 ? s.substring(i + 1).trim() : "no";
  }

  private String enabledCutout() throws Exception {
    for (String line : shell("cmd overlay list").split("\n")) {
      String l = line.trim();
      if (l.startsWith("[x]") && l.contains("display.cutout.emulation")) return l.substring(3).trim();
    }
    return "";
  }

  // Puts the cutout overlay back and waits until the CLIENT sees the insets
  // it started with. The display reports the change at once, but the window
  // manager can keep the old cutout for the app windows until the next
  // display change - the next test then launched under a cutout that was no
  // longer configured (seen once: neui_android_smoke's frame shifted by the
  // cutout's height, until its first rotation dropped it). So: wait for the
  // client's own INSETS line; if it does not come back, turn the display once
  // (90 and back, still frozen) to make the window manager recompute.
  private void restoreCutoutAndWait(String was) throws Exception {
    restoreCutout(was);
    if (startInsets == null || activity == null) return;
    UiAutomation ua = getUiAutomation();
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    boolean back = waitFor(() -> startInsets.equals(lastLog("INSETS ")), 3000);
    if (!back) {
      say("the client's insets did not come back by themselves: turning the display once");
      ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
      SystemClock.sleep(1500);
      ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
      back = waitFor(() -> startInsets.equals(lastLog("INSETS ")), 8000);
    }
    check(back, "after restoring: the client's insets are back at the start's (" + startInsets
          + ", now " + lastLog("INSETS ") + ")");
  }

  private void restoreCutout(String was) throws Exception {
    String now = enabledCutout();
    if (now.equals(was == null ? "" : was)) return;
    if (!now.isEmpty()) shell("cmd overlay disable " + now);
    if (was != null && !was.isEmpty()) shell("cmd overlay enable " + was);
  }

  // ---- Injection ----------------------------------------------------------------

  private float[] center(float[] r) {
    return toScreen(r[0] + r[2] / 2f, r[1] + r[3] / 2f);
  }

  // Where a knob is grabbed: right of its centre. A rotational knob ignores a
  // press in its central dead zone (KnobWidget), so a press there starts no
  // drag - the knob's rule, the same with a mouse.
  private float[] knobGrip() {
    return toScreen(KNOB[0] + KNOB[2] / 2f + 30f, KNOB[1] + KNOB[3] / 2f);
  }

  private float[] toScreen(float dpx, float dpy) {
    SurfaceView sv = surfaceView(activity);
    sv.getLocationOnScreen(viewOnScreen);
    return new float[] { viewOnScreen[0] + (dpx + clientX) * density,
                         viewOnScreen[1] + (dpy + clientY) * density };
  }

  private boolean inject(android.view.InputEvent e) {
    boolean ok = getUiAutomation().injectInputEvent(e, true);
    if (!ok) say("  (injection refused: " + e + ")");
    return ok;
  }

  private boolean touch(int action, float x, float y, long down, long t) {
    MotionEvent.PointerProperties[] pp = { new MotionEvent.PointerProperties() };
    pp[0].id = 0;
    pp[0].toolType = MotionEvent.TOOL_TYPE_FINGER;
    MotionEvent.PointerCoords[] pc = { new MotionEvent.PointerCoords() };
    pc[0].x = x;
    pc[0].y = y;
    pc[0].pressure = 1f;
    pc[0].size = 1f;
    MotionEvent e = MotionEvent.obtain(down, t, action, 1, pp, pc, 0, 0, 1f, 1f, 0, 0,
                                       InputDevice.SOURCE_TOUCHSCREEN, 0);
    boolean ok = inject(e);
    e.recycle();
    return ok;
  }

  private static MotionEvent cancelEvent(long t) {
    MotionEvent.PointerProperties[] pp = { new MotionEvent.PointerProperties() };
    pp[0].id = 0;
    pp[0].toolType = MotionEvent.TOOL_TYPE_FINGER;
    MotionEvent.PointerCoords[] pc = { new MotionEvent.PointerCoords() };
    return MotionEvent.obtain(t, t, MotionEvent.ACTION_CANCEL, 1, pp, pc, 0, 0, 1f, 1f, 0, 0,
                              InputDevice.SOURCE_TOUCHSCREEN, 0);
  }

  private void tapAt(float[] p) {
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, p[0], p[1], t, t);
    touch(MotionEvent.ACTION_UP, p[0], p[1], t, t + 60);
  }

  private void mouseEvent(int action, float x, float y, int buttons, int meta, long down, long t,
                          float vscroll, float hscroll) {
    MotionEvent.PointerProperties[] pp = { new MotionEvent.PointerProperties() };
    pp[0].id = 0;
    pp[0].toolType = MotionEvent.TOOL_TYPE_MOUSE;
    MotionEvent.PointerCoords[] pc = { new MotionEvent.PointerCoords() };
    pc[0].x = x;
    pc[0].y = y;
    pc[0].setAxisValue(MotionEvent.AXIS_VSCROLL, vscroll);
    pc[0].setAxisValue(MotionEvent.AXIS_HSCROLL, hscroll);
    MotionEvent e = MotionEvent.obtain(down, t, action, 1, pp, pc, meta, buttons, 1f, 1f, 0, 0,
                                       InputDevice.SOURCE_MOUSE, 0);
    inject(e);
    e.recycle();
  }

  private void key(int code, int meta) {
    long t = SystemClock.uptimeMillis();
    inject(new KeyEvent(t, t, KeyEvent.ACTION_DOWN, code, 0, meta));
    inject(new KeyEvent(t, t + 20, KeyEvent.ACTION_UP, code, 0, meta));
  }

  // ---- The client's log ----------------------------------------------------------

  private void parseClient(String line) {
    int[] v = ints(line, 1);
    clientX = v[0];
    clientY = v[1];
    say("client origin " + clientX + "," + clientY + " dp, density " + density);
  }

  private void clearLog() throws Exception {
    shell("logcat -c");
  }

  private List<String> events() {
    ArrayList<String> out = new ArrayList<>();
    try {
      for (String line : shell("logcat -d -v raw -s neui-ev:I").split("\n")) {
        String l = line.trim();
        if (!l.isEmpty() && !l.startsWith("-----")) out.add(l);
      }
    } catch (Exception e) {
      Log.w(TAG, "logcat: " + e);
    }
    return out;
  }

  private List<String> waitEvents(String prefix, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    List<String> ev = events();
    while (!contains(ev, prefix) && SystemClock.uptimeMillis() < end) {
      SystemClock.sleep(50);
      ev = events();
    }
    if (!contains(ev, prefix)) say("  (timed out waiting for \"" + prefix + "\"; got " + ev + ")");
    return ev;
  }

  interface LinePred { boolean ok(String line); }

  private String waitLogMatching(String prefix, LinePred p, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    while (SystemClock.uptimeMillis() < end) {
      for (String l : events()) if (l.startsWith(prefix) && p.ok(l)) return l;
      SystemClock.sleep(100);
    }
    return null;
  }

  private String waitLog(String prefix, long ms) {
    return waitLogMatching(prefix, l -> true, ms);
  }

  private String lastLog(String prefix) {
    return lastOf(events(), prefix);
  }

  private int lastInt(String prefix) {
    String l = lastLog(prefix);
    if (l == null) return 0;
    int[] v = ints(l, 1);
    return v != null ? v[0] : 0;
  }

  private int lastScroll(List<String> ev) {
    String l = lastOf(ev, "SCROLL sec");
    if (l == null) return 0;
    int[] v = ints(l, 2);
    return v != null ? v[1] : 0;
  }

  private static boolean contains(List<String> ev, String prefix) {
    return find(ev, prefix) != null;
  }

  private static String find(List<String> ev, String prefix) {
    for (String l : ev) if (l.startsWith(prefix)) return l;
    return null;
  }

  private static String lastOf(List<String> ev, String prefix) {
    String last = null;
    for (String l : ev) if (l.startsWith(prefix)) last = l;
    return last;
  }

  private static int count(List<String> ev, String prefix) {
    int n = 0;
    for (String l : ev) if (l.startsWith(prefix)) ++n;
    return n;
  }

  // The prefixes appear in this order (others may come between).
  private boolean order(List<String> ev, String... prefixes) {
    int i = 0;
    for (String l : ev) if (i < prefixes.length && l.startsWith(prefixes[i])) ++i;
    if (i < prefixes.length) say("  order: missing \"" + prefixes[i] + "\" in " + ev);
    return i == prefixes.length;
  }

  // The numbers of a log line from its word `from` on (0 = the first word),
  // as ints; words that are not numbers (names) are skipped.
  private static int[] ints(String line, int from) {
    if (line == null) return null;
    String[] w = line.trim().split(" +");
    ArrayList<Integer> out = new ArrayList<>();
    for (int i = from; i < w.length; ++i) {
      try { out.add((int) Float.parseFloat(w[i])); } catch (NumberFormatException e) { /* a name */ }
    }
    if (out.isEmpty()) return null;
    int[] r = new int[out.size()];
    for (int i = 0; i < r.length; ++i) r[i] = out.get(i);
    return r;
  }

  // ---- Pixels ------------------------------------------------------------------

  private int pixelAt(float[] dp) {
    Bitmap b = copy(activity);
    if (b == null) return 0;
    int x = Math.round((dp[0] + clientX) * density), y = Math.round((dp[1] + clientY) * density);
    return (x < b.getWidth() && y < b.getHeight()) ? b.getPixel(x, y) : 0;
  }

  private static boolean isDark(int argb) {
    int r = (argb >> 16) & 0xff, g = (argb >> 8) & 0xff, b = argb & 0xff;
    return r + g + b < 3 * 128;
  }

  private long diffRegion(Bitmap a, Bitmap b, float[] r) {
    if (a == null || b == null) return 0;
    int x0 = Math.round((r[0] + clientX) * density), y0 = Math.round((r[1] + clientY) * density);
    int w = Math.round(r[2] * density), h = Math.round(r[3] * density);
    long n = 0;
    for (int y = y0; y < y0 + h && y < a.getHeight() && y < b.getHeight(); ++y)
      for (int x = x0; x < x0 + w && x < a.getWidth() && x < b.getWidth(); ++x)
        if (a.getPixel(x, y) != b.getPixel(x, y)) ++n;
    return n;
  }

  interface Cond { boolean ok(); }

  private boolean waitFor(Cond c, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    while (SystemClock.uptimeMillis() < end) {
      try { if (c.ok()) return true; } catch (RuntimeException e) { /* view not ready */ }
      SystemClock.sleep(50);
    }
    return false;
  }

  private Bitmap copy(Activity a) {
    final SurfaceView sv = surfaceView(a);
    if (sv == null || !surfaceValid(a)) return null;
    int w = sv.getWidth(), h = sv.getHeight();
    if (w <= 0 || h <= 0) return null;
    final Bitmap b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
    final int[] res = { -1 };
    final Object lock = new Object();
    PixelCopy.request(sv, b, r -> { synchronized (lock) { res[0] = r; lock.notifyAll(); } }, copyHandler);
    synchronized (lock) {
      long end = SystemClock.uptimeMillis() + 3000;
      while (res[0] == -1 && SystemClock.uptimeMillis() < end) {
        try { lock.wait(100); } catch (InterruptedException e) { return null; }
      }
    }
    return res[0] == PixelCopy.SUCCESS ? b : null;
  }

  private static SurfaceView find(View v) {
    if (v instanceof SurfaceView) return (SurfaceView) v;
    if (v instanceof ViewGroup) {
      ViewGroup g = (ViewGroup) v;
      for (int i = 0; i < g.getChildCount(); ++i) {
        SurfaceView s = find(g.getChildAt(i));
        if (s != null) return s;
      }
    }
    return null;
  }

  private static SurfaceView surfaceView(Activity a) {
    return find(a.getWindow().getDecorView());
  }

  private static boolean surfaceValid(Activity a) {
    SurfaceView sv = surfaceView(a);
    return sv != null && sv.getHolder().getSurface().isValid();
  }

  // `logcat -c` is no barrier on every release: Android 10's logd keeps the
  // last few seconds of the buffer through it. So a clear also notes the time,
  // and every `logcat -d` after it asks only for the lines logged since then
  // (`-t <epoch seconds>`, read on the device's clock like the log's own).
  private volatile String logSince = "";

  private String shell(String cmd) throws Exception {
    if (cmd.startsWith("logcat -d ")) cmd = "logcat -d " + logSince + cmd.substring(10);
    final boolean clear = cmd.equals("logcat -c");
    ParcelFileDescriptor pfd = getUiAutomation().executeShellCommand(cmd);
    StringBuilder sb = new StringBuilder();
    try (BufferedReader r = new BufferedReader(new InputStreamReader(
             new FileInputStream(pfd.getFileDescriptor())))) {
      String line;
      while ((line = r.readLine()) != null) sb.append(line).append('\n');
    } finally {
      pfd.close();
    }
    if (clear) {
      long now = System.currentTimeMillis();
      logSince = String.format(java.util.Locale.ROOT, "-t %d.%03d ", now / 1000, now % 1000);
    }
    return sb.toString();
  }
}
