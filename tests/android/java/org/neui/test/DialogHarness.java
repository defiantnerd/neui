package org.neui.test;

import android.app.Activity;
import android.app.Instrumentation;
import android.app.UiAutomation;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.Rect;
import android.os.Bundle;
import android.os.Debug;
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
import android.view.accessibility.AccessibilityNodeInfo;

import java.io.BufferedInputStream;
import java.io.BufferedReader;
import java.io.DataInputStream;
import java.io.EOFException;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * The Android blocking-UI harness (plans/android-host.md, Stage 4): runs in the
 * process of the test-only client tests/android/dialog_client.cpp, opens its
 * DIALOG frames, message boxes and popup menus with real injected input, and
 * asks ANDROID where the claim is about a window: the window manager for which
 * windows exist, their frames, their flags and which one has the focus
 * (`dumpsys window`); gfxinfo for the dialog surface's GPU buffers; PixelCopy
 * for what a dialog's surface shows; accessibility for the AlertDialog's
 * buttons; an ART heap dump (hprof) for JNI global references and the
 * renderer / dialog objects alive after 20 open / close cycles. What neui
 * delivered comes from the client's log (tag neui-ev), as in InputHarness.
 *
 * Arguments: `-e mode run` (default, everything) or `-e mode pump` (the client
 * runs its own pump_once loop; the modal / popup / message-box basics run
 * nested in it).
 *
 * Settings it changes (rotation) are snapshotted and put back in a finally;
 * tests/android/instrument_run.sh restores them again on exit.
 */
public final class DialogHarness extends Instrumentation {
  static final String TAG = "neui-harness";
  static final String PKG = "org.neui.tests.dialog_client";

  private final StringBuilder report = new StringBuilder();
  private int failures;
  private Bundle args;
  private HandlerThread copyThread;
  private Handler copyHandler;
  private Activity activity;
  private float density;
  private int clientX, clientY;   // dp: the main frame's client origin (status bar + band)
  private int clientW;            // dp: its width
  private int[] itemIds;          // the popup_tree_menu's item ids (the client's ITEMS line)

  // ---- The client's layout (dialog_client.cpp), dp below each client origin ----
  static final float[] BTN_MODAL    = { 10, 10, 150, 44 };
  static final float[] BTN_MODELESS = { 170, 10, 150, 44 };
  static final float[] BTN_YNC      = { 10, 64, 110, 44 };
  static final float[] BTN_YN       = { 130, 64, 110, 44 };
  static final float[] BTN_OKBOX    = { 250, 64, 110, 44 };
  static final float[] BTN_POPUP    = { 10, 118, 150, 44 };
  static final float[] BTN_TREE     = { 170, 118, 150, 44 };
  static final float[] KNOB         = { 10, 180, 100, 100 };
  static final float[] PROBE        = { 130, 600, 200, 60 };
  static final float[] BTN_BIG      = { 10, 300, 150, 44 };
  static final float[] BTN_DELAYED  = { 170, 300, 150, 44 };
  // d1 (320 x 300, a MENUBAR: client origin 24 dp below the window's top)
  static final float D1_BAND = 24;
  static final float[] D1_OK     = { 10, 10, 140, 44 };
  static final float[] D1_NESTED = { 170, 10, 140, 44 };
  static final float[] D1_KILL   = { 10, 64, 140, 44 };
  static final float[] D1_KEEP   = { 170, 64, 140, 44 };
  static final float[] D1_MSG    = { 10, 118, 140, 44 };
  static final float[] D1_COMBO  = { 170, 118, 140, 30 };
  // d2 (240 x 150) and d3 (260 x 120): no band
  static final float[] D2_OK   = { 10, 10, 100, 44 };
  static final float[] D2_KILL = { 120, 10, 110, 44 };
  static final float[] D3_CLOSE = { 10, 10, 140, 44 };
  // Popup menus (host.cpp): rows of 22 dp from 4 dp below the menu's top.
  static final float ROW = 22, PAD = 4;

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
    String accel = null, user = null;
    try {
      accel = shell("settings get system accelerometer_rotation").trim();
      user = shell("settings get system user_rotation").trim();
      say("snapshot: accelerometer_rotation=" + accel + " user_rotation=" + user);
      run();
    } catch (Throwable t) {
      check(false, "harness threw " + t);
      Log.e(TAG, "harness", t);
    } finally {
      try {
        getUiAutomation().setRotation(UiAutomation.ROTATION_UNFREEZE);
        if (accel != null && !accel.isEmpty() && !accel.equals("null"))
          shell("settings put system accelerometer_rotation " + accel);
        if (user != null && !user.isEmpty() && !user.equals("null"))
          shell("settings put system user_rotation " + user);
        say("restored the rotation settings");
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
    check(waitFor(activity::hasWindowFocus, 5000), "the Activity's window has the focus");
    long tc = SystemClock.uptimeMillis();
    getUiAutomation().injectInputEvent(cancelEvent(tc), true);
    check(waitLog("SHOWN", 8000) != null, "the client showed its frame");
    String client = waitLog("CLIENT win ", 8000);
    check(client != null, "the client reported its client rect");
    if (client == null) return;
    int[] v = ints(client, 2);
    clientX = v[0];
    clientY = v[1];
    clientW = v[2];
    say("client origin " + clientX + "," + clientY + " dp, density " + density);
    itemIds = ints(log("ITEMS "), 1);
    SystemClock.sleep(800);

    modalOpenClose(mode.equals("pump") ? "pump_once loop" : "run()");
    popupMenu();
    messageBoxes(mode.equals("pump"));
    if (mode.equals("pump")) return;
    if (mode.equals("cycles")) { cycles(); cycles(); cycles(); return; }   // diagnosis: the cycles alone, three times

    closeByMouse();
    ownerGetsNoInput();
    dialogFromDialog();
    ownerOfNestedDestroyed();
    backOnOrphanedDialog();
    modalOpensDuringPress();
    nonModal();
    knobReset();
    treePopup();
    backOrder();
    menusInsideModal();
    rotationAndHome();
    bigDialog();
    recreation();
    idleCpu();
    cycles();
  }

  // ---- Modal dialog: open / close / reopen -----------------------------------------

  private void modalOpenClose(String phase) throws Exception {
    for (int round = 1; round <= 2; ++round) {
      clearLog();
      tapAt(center(BTN_MODAL));
      check(waitLog("OPEN d1", 3000) != null, phase + " round " + round + ": the About-style modal dialog opens");
      Rect fr = waitWindow("neui-d1", 3000);
      check(fr != null, phase + " round " + round + ": the window manager has a window 'neui-d1'");
      if (fr == null) return;
      int ew = Math.round(320 * density), eh = Math.round(300 * density);
      check(Math.abs(fr.width() - ew) <= 1 && Math.abs(fr.height() - eh) <= 1,
            "dialog window " + fr.width() + "x" + fr.height() + " px = 320 x 300 dp (" + ew + "x" + eh + ")");
      String attrs = windowBlock("neui-d1");
      check(attrs.contains("DIM_BEHIND") && !attrs.contains("NOT_TOUCH_MODAL"),
            "the modal dialog's window dims and is touch-modal");
      check(waitFor(() -> focusedWindow().contains("neui-d1"), 3000),
            "the dialog's window has the focus (" + focusedWindow() + ")");
      check(log("SHOWN d1 returned") == null, "modal show blocks while the dialog is up");
      if (round == 1) dialogPixelsAndGpu("neui-d1");
      clearLog();
      tapAt(inDialog(fr, D1_OK, D1_BAND));
      check(waitLog("SHOWN d1 returned", 3000) != null, phase + ": OK closes it from its own CLICK, show returns");
      check(order(events(), "EV CLICK d1_ok", "CLOSING d1 from OK", "DESTROY d1", "SHOWN d1 returned"),
            "close from its own OK: CLICK, destroy, show returns");
      check(waitFor(() -> windowFrame("neui-d1") == null, 3000), "the dialog's window is gone");
      check(waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000),
            "the Activity's window has the focus again");
      // The main window takes input again.
      clearLog();
      tapAt(center(PROBE));
      check(waitLog("EV CLICK probe", 3000) != null, "after the dialog: the owner takes input again");
    }
  }

  // PixelCopy of the dialog's own surface shows what neui drew there (the OK
  // button's border is darker than the dialog's background), and its buffers
  // are GPU render targets (gfxinfo), its canvas hardware accelerated.
  private void dialogPixelsAndGpu(String title) throws Exception {
    SystemClock.sleep(300);
    SurfaceView sv = dialogSurface(title);
    check(sv != null, "the dialog's SurfaceView is found");
    if (sv == null) return;
    Bitmap b = copy(sv);
    check(b != null, "PixelCopy of the dialog's surface");
    if (b == null) return;
    check(b.getWidth() == Math.round(320 * density), "the dialog's surface is the frame's width");
    HashSet<Integer> colours = new HashSet<>();
    for (int y = 0; y < b.getHeight(); y += 3)
      for (int x = 0; x < b.getWidth(); x += 3) colours.add(b.getPixel(x, y));
    say("dialog surface: " + colours.size() + " distinct colours");
    check(colours.size() > 8, "the dialog's surface shows neui's widgets (menubar, buttons, text)");
    int bg = b.getPixel(b.getWidth() - 4, b.getHeight() - 4);
    int border = b.getPixel(Math.round(10 * density) + 1, Math.round((D1_BAND + 10 + 22) * density));
    check(bg != border, String.format(Locale.ROOT, "the OK button's border (%08x) is drawn over the background (%08x)", border, bg));
    String info = shell("dumpsys gfxinfo " + PKG);
    int buffers = 0, gpu = 0;
    for (String line : info.split("\n")) {
      if (!line.contains("SurfaceView[" + title + "]") || !line.contains("|")) continue;
      String[] cols = line.split("\\|");
      if (cols.length < 6) continue;
      try {
        int u = Integer.parseInt(cols[5].replace("0x", "").trim(), 16);
        ++buffers;
        if ((u & 0x200) != 0 && (u & 0xff) == 0) ++gpu;
      } catch (NumberFormatException e) { /* not a row */ }
    }
    if (buffers > 0) {
      check(gpu == buffers, "gfxinfo: the dialog surface's " + buffers + " buffer(s) are GPU render targets");
    } else {
      say("gfxinfo lists no buffers for the dialog's surface on this release: buffer check skipped");
    }
    Boolean hw = canvasHardware(sv);
    check(hw != null && hw, "the canvas neui records the dialog into is hardware accelerated");
    check(windowBlock(title).contains("HARDWARE_ACCELERATED"), "the dialog's window is hardware accelerated (window manager)");
  }

  // ---- A mouse click on OK ---------------------------------------------------------

  private void closeByMouse() throws Exception {
    clearLog();
    tapAt(center(BTN_MODAL));
    Rect fr = waitWindow("neui-d1", 3000);
    check(fr != null, "mouse: the dialog opens");
    if (fr == null) return;
    SystemClock.sleep(300);
    float[] p = inDialog(fr, D1_OK, D1_BAND);
    long t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_DOWN, p[0], p[1], MotionEvent.BUTTON_PRIMARY, 0, t, t);
    mouseEvent(MotionEvent.ACTION_UP, p[0], p[1], 0, 0, t, t + 40);
    check(waitLog("SHOWN d1 returned", 3000) != null, "mouse: OK closes the dialog from its own CLICK");
    check(waitFor(() -> windowFrame("neui-d1") == null, 3000), "mouse: its window is gone");
  }

  // ---- The owner gets no input while the dialog is modal --------------------------

  private void ownerGetsNoInput() throws Exception {
    clearLog();
    tapAt(center(BTN_MODAL));
    Rect fr = waitWindow("neui-d1", 3000);
    if (fr == null) { check(false, "owner input: the dialog opens"); return; }
    SystemClock.sleep(400);
    clearLog();
    // A real tap on the owner, outside the dialog: the window manager keeps it.
    tapAt(center(PROBE));
    // Records for the owner's frame posted straight to the glue, as if they
    // had been queued before the dialog opened: neui drops them.
    float[] p = center(PROBE);
    int[] loc = new int[2];
    surfaceView(activity).getLocationOnScreen(loc);
    long t = SystemClock.uptimeMillis();
    postTouch(mainFrameId(), MotionEvent.ACTION_DOWN, p[0] - loc[0], p[1] - loc[1], t, true);
    postTouch(mainFrameId(), MotionEvent.ACTION_UP, p[0] - loc[0], p[1] - loc[1], t + 50, false);
    // The owner's accelerator (Ctrl+S) while the dialog has the focus.
    int ctrl = KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON;
    key(KeyEvent.KEYCODE_S, ctrl);
    SystemClock.sleep(800);
    List<String> ev = events();
    check(count(ev, "EV DOWN probe") == 0 && count(ev, "EV CLICK probe") == 0,
          "while modal: the owner's widgets get no input (real tap and queued records)");
    check(count(ev, "MENU save") == 0, "while modal: the owner's accelerator (Ctrl+S) does not fire");
    // The dialog's own accelerator does.
    clearLog();
    key(KeyEvent.KEYCODE_P, ctrl);
    check(waitLog("MENU ping", 3000) != null, "while modal: the dialog's own accelerator (Ctrl+P) fires");
    clearLog();
    tapAt(inDialog(fr, D1_OK, D1_BAND));
    check(waitLog("SHOWN d1 returned", 3000) != null, "owner input: the dialog closes");
    // A key goes to the window that has the focus: the closing dialog's until
    // the window manager hands it back.
    waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000);
    clearLog();
    key(KeyEvent.KEYCODE_S, ctrl);
    check(waitLog("MENU save", 3000) != null, "after the dialog: the owner's accelerator fires again");
  }

  // ---- A dialog opened from a dialog ------------------------------------------------

  private void dialogFromDialog() throws Exception {
    clearLog();
    tapAt(center(BTN_MODAL));
    Rect d1 = waitWindow("neui-d1", 3000);
    if (d1 == null) { check(false, "nested: d1 opens"); return; }
    SystemClock.sleep(300);
    tapAt(inDialog(d1, D1_NESTED, D1_BAND));
    Rect d2 = waitWindow("neui-d2", 3000);
    check(d2 != null, "nested: d1's Nested opens a second modal dialog (window 'neui-d2')");
    if (d2 == null) return;
    check(windowFrame("neui-d1") != null, "nested: d1's window stays under it");
    check(waitFor(() -> focusedWindow().contains("neui-d2"), 3000), "nested: d2 has the focus");
    SystemClock.sleep(300);
    // d1 gets no input while d2 is modal over it (a record straight to d1).
    clearLog();
    tapAt(inDialog(d2, D2_OK, 0));
    check(waitLog("SHOWN d2 returned", 3000) != null, "nested: d2's OK closes d2, its show returns");
    check(log("SHOWN d1 returned") == null, "nested: d1 is still up");
    check(waitFor(() -> windowFrame("neui-d2") == null, 3000) && windowFrame("neui-d1") != null,
          "nested: d2's window is gone, d1's is there");
    check(waitFor(() -> focusedWindow().contains("neui-d1"), 3000), "nested: the focus is back on d1");
    clearLog();
    back();
    check(waitLog("SHOWN d1 returned", 3000) != null, "nested: Back closes d1 (QUIT allowed), its show returns");
    check(order(events(), "QUIT d1 allow", "SHOWN d1 returned"), "nested: d1's APP_QUIT came first");
    check(waitFor(() -> windowFrame("neui-d1") == null, 3000), "nested: no dialog window left");
  }

  // d2 destroys its own owner d1 while d2's modal show runs.
  private void ownerOfNestedDestroyed() throws Exception {
    clearLog();
    tapAt(center(BTN_MODAL));
    Rect d1 = waitWindow("neui-d1", 3000);
    if (d1 == null) { check(false, "owner destroyed: d1 opens"); return; }
    SystemClock.sleep(300);
    tapAt(inDialog(d1, D1_NESTED, D1_BAND));
    Rect d2 = waitWindow("neui-d2", 3000);
    if (d2 == null) { check(false, "owner destroyed: d2 opens"); return; }
    SystemClock.sleep(300);
    tapAt(inDialog(d2, D2_KILL, 0));
    check(waitLog("CLOSING d1 from d2", 3000) != null, "owner destroyed: d2's handler destroys d1");
    check(waitFor(() -> windowFrame("neui-d1") == null, 3000), "owner destroyed: d1's window goes");
    check(windowFrame("neui-d2") != null, "owner destroyed: d2 stays up");
    Rect d2b = windowFrame("neui-d2");
    if (d2b != null) tapAt(inDialog(d2b, D2_OK, 0));
    check(waitLog("SHOWN d1 returned", 3000) != null, "owner destroyed: d2 closes, both shows return");
    check(order(events(), "CLOSING d1 from d2", "CLOSING d2 from OK", "SHOWN d2 returned", "SHOWN d1 returned"),
          "owner destroyed: the inner show returns first");
    check(waitFor(() -> windowFrame("neui-d2") == null, 3000), "owner destroyed: no dialog window left");
    clearLog();
    tapAt(center(PROBE));
    check(waitLog("EV CLICK probe", 3000) != null, "owner destroyed: the main window takes input again");
  }

  // Back on a modal dialog whose owner is already gone (d2's handler destroyed
  // d1): the close request must still end d2's modal show, and with it d1's.
  private void backOnOrphanedDialog() throws Exception {
    clearLog();
    tapAt(center(BTN_MODAL));
    Rect d1 = waitWindow("neui-d1", 3000);
    if (d1 == null) { check(false, "orphaned: d1 opens"); return; }
    SystemClock.sleep(300);
    tapAt(inDialog(d1, D1_NESTED, D1_BAND));
    Rect d2 = waitWindow("neui-d2", 3000);
    if (d2 == null) { check(false, "orphaned: d2 opens"); return; }
    SystemClock.sleep(300);
    tapAt(inDialog(d2, D2_KILL, 0));
    check(waitLog("CLOSING d1 from d2", 3000) != null, "orphaned: d2's handler destroys its owner d1");
    waitFor(() -> windowFrame("neui-d1") == null, 3000);
    waitFor(() -> focusedWindow().contains("neui-d2"), 3000);
    SystemClock.sleep(300);
    back();
    check(waitLog("QUIT d2 allow", 3000) != null, "orphaned: Back is d2's close request");
    check(waitLog("SHOWN d1 returned", 3000) != null && log("SHOWN d2 returned") != null,
          "orphaned: d2's show returns, then d1's (the owner being gone does not keep it blocked)");
    check(waitFor(() -> windowFrame("neui-d2") == null, 3000), "orphaned: no dialog window left");
    clearLog();
    tapAt(center(PROBE));
    check(waitLog("EV CLICK probe", 3000) != null, "orphaned: the main window takes input again");
  }

  // A modal dialog opened by a timer while a finger holds the knob: the press
  // ends there (UP, GESTURE_END) - its release goes to the blocked owner and is
  // dropped - and the long press armed by that DOWN does not fire later.
  private void modalOpensDuringPress() throws Exception {
    clearLog();
    tapAt(center(BTN_DELAYED));
    float[] c = toScreen(KNOB[0] + KNOB[2] / 2 + 30, KNOB[1] + KNOB[3] / 2);
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, c[0], c[1], t, t);
    // A short drag, then the finger rests: the knob's grab (GESTURE_BEGIN) is
    // open when the dialog comes.
    for (int i = 1; i <= 3; ++i) {
      SystemClock.sleep(16);
      touch(MotionEvent.ACTION_MOVE, c[0], c[1] + i * 8, t, SystemClock.uptimeMillis());
    }
    String opened = waitLog("OPEN d1", 3000);
    check(opened != null, "a timer opens the modal dialog while the knob is held");
    SystemClock.sleep(900);   // past the long-press time, finger still down
    touch(MotionEvent.ACTION_UP, c[0], c[1] + 24, t, SystemClock.uptimeMillis());
    SystemClock.sleep(400);
    List<String> ev = events();
    check(order(ev, "EV DOWN knob", "GESTURE begin knob", "OPEN d1") &&
          order(ev, "OPEN d1", "EV UP knob", "GESTURE end knob"),
          "the dialog opening ends the held press: UP and GESTURE_END after it opened");
    check(count(ev, "GESTURE end knob") == 1, "exactly one GESTURE_END");
    check(count(ev, "EV RDOWN") == 0, "the long press armed before the dialog does not fire");
    Rect fr = windowFrame("neui-d1");
    if (fr != null) tapAt(inDialog(fr, D1_OK, D1_BAND));
    check(waitLog("SHOWN d1 returned", 3000) != null, "the timer's dialog closes");
    SystemClock.sleep(300);
  }

  // ---- A non-modal dialog -----------------------------------------------------------

  private void nonModal() throws Exception {
    clearLog();
    tapAt(center(BTN_MODELESS));
    check(waitLog("SHOWN d3 returned", 3000) != null, "non-modal: show returns at once");
    Rect d3 = waitWindow("neui-d3", 3000);
    check(d3 != null, "non-modal: its window is there");
    if (d3 == null) return;
    String attrs = windowBlock("neui-d3");
    check(attrs.contains("NOT_TOUCH_MODAL") && !attrs.contains("DIM_BEHIND"),
          "non-modal: the window lets touches outside through and does not dim");
    SystemClock.sleep(300);
    clearLog();
    tapAt(center(PROBE));
    check(waitLog("EV CLICK probe", 3000) != null, "non-modal: the owner takes input while it is up");
    clearLog();
    tapAt(inDialog(d3, D3_CLOSE, 0));
    check(waitLog("CLOSING d3 from Close", 3000) != null, "non-modal: its Close button destroys it");
    check(waitFor(() -> windowFrame("neui-d3") == null, 3000), "non-modal: its window is gone");
  }

  // ---- Popup menus ------------------------------------------------------------------

  private void popupMenu() throws Exception {
    // Pick: "Two" is the third entry (after "One" and a separator): 3.
    float ax = BTN_POPUP[0] + 20, ay = BTN_POPUP[1] + 40;
    clearLog();
    tapAt(center(BTN_POPUP));
    SystemClock.sleep(400);
    check(log("POPUP") == null, "popup_menu blocks while the menu is up");
    tapAt(toScreen(ax + 40, ay + PAD + ROW + 7 + ROW / 2));
    String r = waitLog("POPUP ", 3000);
    check("POPUP 3".equals(r), "popup_menu: a tap on 'Two' returns 3 (" + r + ")");
    // Dismissed by a tap outside: 0, and the tap does not reach what is under it.
    SystemClock.sleep(300);
    clearLog();
    tapAt(center(BTN_POPUP));
    SystemClock.sleep(400);
    tapAt(center(PROBE));
    r = waitLog("POPUP ", 3000);
    check("POPUP 0".equals(r), "popup_menu: a tap outside dismisses it, 0 (" + r + ")");
    SystemClock.sleep(300);
    check(count(events(), "EV DOWN probe") == 0, "popup_menu: the dismissing tap does not press what is under it");
    // Dismissed by Back: 0, nothing else closes.
    clearLog();
    tapAt(center(BTN_POPUP));
    SystemClock.sleep(400);
    back();
    r = waitLog("POPUP ", 3000);
    check("POPUP 0".equals(r), "popup_menu: Back dismisses it, 0 (" + r + ")");
    SystemClock.sleep(300);
    check(log("QUIT") == null, "popup_menu: that Back closes nothing else");
  }

  private void knobReset() throws Exception {
    clearLog();
    float gx = KNOB[0] + KNOB[2] / 2 + 30, gy = KNOB[1] + KNOB[3] / 2;
    float[] c = toScreen(gx, gy);
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, c[0], c[1], t, t);
    SystemClock.sleep(900);
    touch(MotionEvent.ACTION_UP, c[0], c[1], t, SystemClock.uptimeMillis());
    check(waitLog("EV RDOWN knob", 3000) != null, "knob long press: RBUTTON_DOWN");
    SystemClock.sleep(400);
    // The reset menu opened at the press point: its one row.
    tapAt(toScreen(gx + 40, gy + PAD + ROW / 2));
    String v = waitLog("VALUE knob", 3000);
    check(v != null && v.endsWith(" 0.500"), "knob long press: 'Reset to default' resets it to 0.5 (" + v + ")");
    // The desktop way (plans/how-to-port.md section 12): a mouse right click
    // on the knob, a left click on the menu's row. A wheel notch first moves
    // the knob off its default.
    SystemClock.sleep(400);
    clearLog();
    t = SystemClock.uptimeMillis();
    mouseScroll(c[0], c[1], 1f, t);
    check(waitLog("VALUE knob", 3000) != null, "mouse: a wheel notch moves the knob");
    SystemClock.sleep(400);
    clearLog();
    t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_DOWN, c[0], c[1], MotionEvent.BUTTON_SECONDARY, 0, t, t);
    mouseEvent(MotionEvent.ACTION_UP, c[0], c[1], 0, 0, t, t + 40);
    check(waitLog("EV RDOWN knob", 3000) != null, "mouse right click on the knob: RBUTTON_DOWN");
    SystemClock.sleep(400);
    float[] row = toScreen(gx + 40, gy + PAD + ROW / 2);
    t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_DOWN, row[0], row[1], MotionEvent.BUTTON_PRIMARY, 0, t, t);
    mouseEvent(MotionEvent.ACTION_UP, row[0], row[1], 0, 0, t, t + 40);
    v = waitLog("VALUE knob", 3000);
    check(v != null && v.endsWith(" 0.500"), "mouse: the right-click menu's 'Reset to default' resets the knob (" + v + ")");
    SystemClock.sleep(300);
    check(count(events(), "EV DOWN") == 0, "mouse: the menu's click reaches no widget under it");
  }

  private void mouseScroll(float x, float y, float v, long t) {
    MotionEvent.PointerProperties[] pp = { new MotionEvent.PointerProperties() };
    pp[0].id = 0;
    pp[0].toolType = MotionEvent.TOOL_TYPE_MOUSE;
    MotionEvent.PointerCoords[] pc = { new MotionEvent.PointerCoords() };
    pc[0].x = x;
    pc[0].y = y;
    pc[0].setAxisValue(MotionEvent.AXIS_VSCROLL, v);
    MotionEvent e = MotionEvent.obtain(t, t, MotionEvent.ACTION_SCROLL, 1, pp, pc, 0, 0, 1f, 1f, 0, 0,
                                       InputDevice.SOURCE_MOUSE, 0);
    inject(e);
    e.recycle();
  }

  private void treePopup() throws Exception {
    int[] ids = itemIds;
    if (ids == null || ids.length < 4) { check(false, "tree popup: the client logged its item ids"); return; }
    float ax = BTN_TREE[0] + 20, ay = BTN_TREE[1] + 40;
    clearLog();
    tapAt(center(BTN_TREE));
    check(waitLog("TREEPOP 1", 3000) != null, "popup_tree_menu opens (asynchronous: returns at once)");
    SystemClock.sleep(300);
    tapAt(toScreen(ax + 40, ay + PAD + ROW / 2));   // Alpha
    String it = waitLog("ITEM popmenu", 3000);
    check(("ITEM popmenu " + ids[0]).equals(it), "popup_tree_menu: a tap on Alpha selects it (" + it + ")");
    // A submenu: Beta opens it, Beta one is picked.
    SystemClock.sleep(300);
    clearLog();
    tapAt(center(BTN_TREE));
    waitLog("TREEPOP 1", 3000);
    SystemClock.sleep(300);
    tapAt(toScreen(ax + 40, ay + PAD + ROW + ROW / 2));   // Beta: opens its submenu
    SystemClock.sleep(300);
    check(log("ITEM popmenu") == null, "popup_tree_menu: a submenu row opens it, picks nothing");
    // Beta one: its column opens right of the menu (140 dp, the minimum
    // width), or left of it when it would leave the frame (host.cpp,
    // mb_build_columns).
    float sx = ax + 140 + 140 <= clientW ? ax + 140 + 40 : ax - 140 + 40;
    tapAt(toScreen(sx, ay + ROW + PAD + ROW / 2));
    it = waitLog("ITEM popmenu", 3000);
    check(("ITEM popmenu " + ids[2]).equals(it), "popup_tree_menu: the submenu's row is picked (" + it + ")");
  }

  // ---- Message boxes ---------------------------------------------------------------

  private void messageBoxes(boolean brief) throws Exception {
    // Yes / No / Cancel: each button, then Back (= Cancel) and a tap outside.
    String[][] cases = brief ? new String[][] { { "Yes", "6" }, { "BACK", "2" } }
                             : new String[][] { { "Yes", "6" }, { "No", "7" }, { "Cancel", "2" },
                                                { "BACK", "2" }, { "OUTSIDE", "2" } };
    for (String[] c : cases) {
      clearLog();
      tapAt(center(BTN_YNC));
      check(waitFor(() -> node("Yes") != null, 4000), "message box (Y/N/C) is up for '" + c[0] + "'");
      check(log("MSGBOX") == null, "message_box blocks while the box is up");
      if (c[0].equals("BACK")) back();
      else if (c[0].equals("OUTSIDE")) tapAt(toScreen(200, 20));
      else press(c[0]);
      String r = waitLog("MSGBOX ", 3000);
      check(("MSGBOX " + c[1]).equals(r), "message box: " + c[0] + " returns " + c[1] + " (" + r + ")");
      SystemClock.sleep(300);
    }
    if (brief) return;
    // Yes / No has no Cancel: Back returns 0; a tap outside does nothing.
    clearLog();
    tapAt(center(BTN_YN));
    check(waitFor(() -> node("Yes") != null, 4000), "message box (Y/N) is up");
    tapAt(toScreen(200, 20));
    SystemClock.sleep(600);
    check(log("MSGBOX") == null && node("Yes") != null, "Y/N: a tap outside does not dismiss it");
    back();
    String r = waitLog("MSGBOX ", 3000);
    check("MSGBOX 0".equals(r), "Y/N: Back dismisses it with 0 (no cancel button) (" + r + ")");
    // A sole OK: Back returns OK.
    SystemClock.sleep(300);
    clearLog();
    tapAt(center(BTN_OKBOX));
    check(waitFor(() -> node("OK") != null, 4000), "message box (OK) is up");
    back();
    r = waitLog("MSGBOX ", 3000);
    check("MSGBOX 1".equals(r), "OK box: Back returns OK (" + r + ")");
    SystemClock.sleep(300);
    // The owner takes no input while the box is up.
    clearLog();
    tapAt(center(BTN_YNC));
    waitFor(() -> node("Yes") != null, 4000);
    int[] loc = new int[2];
    surfaceView(activity).getLocationOnScreen(loc);
    float[] p = center(PROBE);
    long t = SystemClock.uptimeMillis();
    postTouch(mainFrameId(), MotionEvent.ACTION_DOWN, p[0] - loc[0], p[1] - loc[1], t, true);
    postTouch(mainFrameId(), MotionEvent.ACTION_UP, p[0] - loc[0], p[1] - loc[1], t + 50, false);
    SystemClock.sleep(500);
    check(count(events(), "EV DOWN probe") == 0, "while a message box is up: the owner's input is dropped");
    press("No");
    check("MSGBOX 7".equals(waitLog("MSGBOX ", 3000)), "the box still answers afterwards (No = 7)");
    SystemClock.sleep(300);
    // A Back that reaches the main window while a box waits (the box's window
    // not focused yet): it cancels the box, it is no close request. The
    // record goes straight to the glue, as NeuiActivity posts it.
    clearLog();
    tapAt(center(BTN_YNC));
    waitFor(() -> node("Yes") != null, 4000);
    postRecord(9 /* EV_BACK */, mainFrameId());
    String rb = waitLog("MSGBOX ", 3000);
    check("MSGBOX 2".equals(rb), "Back at the main window while a box waits: the box returns Cancel (" + rb + ")");
    SystemClock.sleep(400);
    check(log("QUIT") == null && node("Yes") == null, "... no close request, and the box's window is gone");
  }

  // ---- Back -------------------------------------------------------------------------

  private void backOrder() throws Exception {
    // Nothing open: the main frame's close request (the client vetoes).
    clearLog();
    back();
    check(waitLog("QUIT win veto", 3000) != null, "Back with nothing open: the main frame's close request");
    // A modal dialog with its combo list open: Back closes the list, then the
    // dialog (its veto applies while 'Keep' is checked).
    clearLog();
    tapAt(center(BTN_MODAL));
    Rect d1 = waitWindow("neui-d1", 3000);
    if (d1 == null) { check(false, "back order: d1 opens"); return; }
    SystemClock.sleep(300);
    tapAt(inDialog(d1, D1_COMBO, D1_BAND));
    SystemClock.sleep(400);
    back();
    SystemClock.sleep(500);
    check(log("QUIT") == null && windowFrame("neui-d1") != null, "Back with a combo list open in the dialog: only the list closes");
    // The dialog's menubar menu.
    tapAt(dialogPoint(d1, 20, 12));   // File in d1's band
    SystemClock.sleep(400);
    back();
    SystemClock.sleep(500);
    check(log("QUIT") == null && windowFrame("neui-d1") != null, "Back with the dialog's menubar menu open: only the menu closes");
    // A message box over the dialog: Back answers the box (Cancel), the dialog stays.
    tapAt(inDialog(d1, D1_MSG, D1_BAND));
    check(waitFor(() -> node("Cancel") != null, 4000), "a message box over the dialog is up");
    back();
    check("MSGBOX 2".equals(waitLog("MSGBOX ", 3000)), "Back with a message box up: the box is dismissed (Cancel)");
    SystemClock.sleep(400);
    check(log("QUIT") == null && windowFrame("neui-d1") != null, "... and the dialog under it stays");
    // The veto: Keep checked, Back keeps the dialog.
    clearLog();
    tapAt(inDialog(d1, D1_KEEP, D1_BAND));
    check(waitLog("CHECK d1_keep 1", 3000) != null, "d1's Keep is checked");
    back();
    check(waitLog("QUIT d1 veto", 3000) != null, "Back with a modal dialog up: its close request (vetoed)");
    SystemClock.sleep(400);
    check(windowFrame("neui-d1") != null && log("SHOWN d1 returned") == null, "vetoed: the dialog stays, show still blocks");
    check(log("QUIT win") == null, "the main frame got no close request");
    tapAt(inDialog(d1, D1_KEEP, D1_BAND));
    waitLog("CHECK d1_keep 0", 3000);
    clearLog();
    back();
    check(waitLog("SHOWN d1 returned", 3000) != null && log("QUIT d1 allow") != null,
          "allowed: Back closes the dialog, its show returns");
    check(waitFor(() -> windowFrame("neui-d1") == null, 3000), "its window is gone");
  }

  // ---- Menus inside and outside a modal ------------------------------------------

  private void menusInsideModal() throws Exception {
    // Outside: the main frame's menubar by touch, File > Save.
    clearLog();
    tapAt(toScreen(20, -12));
    SystemClock.sleep(300);
    tapAt(toScreen(40, 12));
    check(waitLog("MENU save", 3000) != null, "outside a modal: File > Save by touch");
    clearLog();
    tapAt(center(BTN_MODAL));
    Rect d1 = waitWindow("neui-d1", 3000);
    if (d1 == null) { check(false, "menus: d1 opens"); return; }
    SystemClock.sleep(300);
    // Inside: d1's own menubar by touch.
    clearLog();
    tapAt(dialogPoint(d1, 20, 12));
    SystemClock.sleep(300);
    tapAt(dialogPoint(d1, 40, D1_BAND + PAD + ROW / 2));
    check(waitLog("MENU ping", 3000) != null, "inside the modal: its File > Ping by touch");
    // By keyboard: open by touch, Down to Ping, Enter.
    clearLog();
    tapAt(dialogPoint(d1, 20, 12));
    SystemClock.sleep(300);
    key(KeyEvent.KEYCODE_DPAD_DOWN, 0);
    key(KeyEvent.KEYCODE_ENTER, 0);
    check(waitLog("MENU ping", 3000) != null, "inside the modal: the menu by keyboard (Down, Enter)");
    // The combo box inside the modal: a row commits.
    clearLog();
    tapAt(inDialog(d1, D1_COMBO, D1_BAND));
    SystemClock.sleep(400);
    tapAt(dialogPoint(d1, D1_COMBO[0] + 30, D1_BAND + D1_COMBO[1] + D1_COMBO[3] + 40));
    check(waitLog("ITEM d1_combo", 3000) != null, "inside the modal: a combo list row commits");
    clearLog();
    tapAt(inDialog(d1, D1_OK, D1_BAND));
    check(waitLog("SHOWN d1 returned", 3000) != null, "menus: the dialog closes");
  }

  // ---- Rotation, Home, recreation -----------------------------------------------------

  private void rotationAndHome() throws Exception {
    UiAutomation ua = getUiAutomation();
    // A modal dialog.
    clearLog();
    tapAt(center(BTN_MODAL));
    if (waitWindow("neui-d1", 3000) == null) { check(false, "rotation: d1 opens"); return; }
    SystemClock.sleep(400);
    ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
    check(waitFor(() -> { Rect f = windowFrame("neui-d1"); return f != null && displayWidth() > displayHeight(); }, 6000),
          "rotation with a dialog open: its window is there in landscape");
    check(windowCount("neui-d1") == 1, "rotation: exactly one dialog window");
    SystemClock.sleep(600);
    Rect fr = windowFrame("neui-d1");
    check(fr != null && fr.left >= 0 && fr.top >= 0 && fr.right <= displayWidth() && fr.bottom <= displayHeight(),
          "rotation: the dialog fits the landscape display (" + fr + ")");
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    check(waitFor(() -> displayWidth() < displayHeight() && windowFrame("neui-d1") != null, 6000),
          "rotation back: the dialog is still there");
    SystemClock.sleep(600);
    home();
    check(waitFor(() -> !windowShown("neui-d1"), 5000), "Home with a dialog open: its window is hidden");
    SystemClock.sleep(600);
    bringBack();
    check(waitFor(() -> windowShown("neui-d1"), 5000), "back from Home: the dialog's window is shown again");
    check(windowCount("neui-d1") == 1, "back from Home: exactly one dialog window");
    SystemClock.sleep(600);
    SurfaceView sv = dialogSurface("neui-d1");
    Bitmap b = sv != null ? copy(sv) : null;
    check(b != null && distinct(b) > 8, "back from Home: the dialog's surface is painted again");
    check(log("SHOWN d1 returned") == null, "Home / rotation did not end the modal show");
    Rect fr2 = windowFrame("neui-d1");
    if (fr2 != null) tapAt(inDialog(fr2, D1_OK, D1_BAND));
    check(waitLog("SHOWN d1 returned", 3000) != null, "after rotation and Home: OK still closes the dialog");

    // A popup menu: a menu closes with nothing picked when its window loses
    // the focus - Home does that, and so does a rotation on this image (the
    // window manager takes the focus away for the rotation's transition).
    SystemClock.sleep(400);
    clearLog();
    tapAt(center(BTN_POPUP));
    SystemClock.sleep(400);
    ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
    waitFor(() -> displayWidth() > displayHeight(), 6000);
    SystemClock.sleep(800);
    String rot = log("POPUP");
    say("rotation with a popup menu open: " + (rot == null ? "the menu stays" : "it closed (" + rot + ")"));
    check(rot == null || rot.equals("POPUP 0"), "rotation with a popup menu open: nothing is picked");
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    waitFor(() -> displayWidth() < displayHeight(), 6000);
    SystemClock.sleep(800);
    if (rot != null) {   // open it again for Home
      clearLog();
      tapAt(center(BTN_POPUP));
      SystemClock.sleep(400);
      check(log("POPUP") == null, "the popup menu is up again");
    }
    home();
    String r = waitLog("POPUP ", 4000);
    check("POPUP 0".equals(r), "Home with a popup menu open: it closes, 0 (" + r + ")");
    bringBack();
    SystemClock.sleep(800);
    clearLog();
    tapAt(center(PROBE));
    check(waitLog("EV CLICK probe", 3000) != null, "back from Home: the frame takes input");

    // A message box: rotation and Home keep it; it still answers.
    clearLog();
    tapAt(center(BTN_YNC));
    check(waitFor(() -> node("Yes") != null, 4000), "rotation: a message box is up");
    ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
    waitFor(() -> displayWidth() > displayHeight(), 6000);
    SystemClock.sleep(800);
    check(node("Yes") != null && log("MSGBOX") == null, "rotation with a message box: it stays up");
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    waitFor(() -> displayWidth() < displayHeight(), 6000);
    SystemClock.sleep(800);
    home();
    SystemClock.sleep(1000);
    check(log("MSGBOX") == null, "Home with a message box: no result");
    bringBack();
    check(waitFor(() -> node("No") != null, 5000), "back from Home: the message box is shown again");
    press("No");
    r = waitLog("MSGBOX ", 3000);
    check("MSGBOX 7".equals(r), "after rotation and Home: the box answers No = 7 (" + r + ")");
    SystemClock.sleep(400);
  }

  // A dialog asked for 600 x 1200 dp: its window is clamped to the display
  // (a margin kept), the frame hears its real size as a RESIZE, and again
  // when the display turns.
  private void bigDialog() throws Exception {
    UiAutomation ua = getUiAutomation();
    clearLog();
    tapAt(center(BTN_BIG));
    Rect fr = waitWindow("neui-big", 3000);
    check(fr != null, "big dialog: its window is there");
    if (fr == null) return;
    String rz = waitLog("RESIZE big ", 3000);
    int[] v = ints(rz, 2);
    check(v != null && v[0] < 600 && v[1] < 1200, "big dialog: the frame gets a RESIZE to its clamped size (" + rz + ")");
    int dw = displayWidth(), dh = displayHeight();
    check(fr.left > 0 && fr.top > 0 && fr.right < dw && fr.bottom < dh,
          "big dialog: the window lies inside the display, a margin kept (" + fr + " in " + dw + "x" + dh + ")");
    check(v != null && Math.abs(v[0] * density - fr.width()) <= density + 1 && Math.abs(v[1] * density - fr.height()) <= density + 1,
          "big dialog: the RESIZE matches the window's size (" + fr.width() + "x" + fr.height() + " px)");
    clearLog();
    ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
    String rl = waitLogMatching("RESIZE big ", l -> { int[] x = ints(l, 2); return x != null && x[0] > x[1]; }, 6000);
    check(rl != null, "big dialog, landscape: a RESIZE to the landscape clamp (" + rl + ")");
    SystemClock.sleep(600);
    Rect fl = windowFrame("neui-big");
    check(fl != null && fl.right <= displayWidth() && fl.bottom <= displayHeight(),
          "big dialog, landscape: the window fits (" + fl + ")");
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    check(waitLogMatching("RESIZE big ", l -> { int[] x = ints(l, 2); return x != null && x[0] < x[1]; }, 6000) != null,
          "big dialog, back to portrait: a RESIZE again");
    SystemClock.sleep(600);
    Rect fp = windowFrame("neui-big");
    clearLog();
    if (fp != null) tapAt(dialogPoint(fp, 80, 32));
    check(waitLog("SHOWN big returned", 3000) != null, "big dialog: its OK closes it");
    SystemClock.sleep(400);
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

  // Activity.recreate(): the instance goes, the neui frames stay; the dialog
  // and the message box are made again on the new instance, exactly once.
  private void recreation() throws Exception {
    clearLog();
    tapAt(center(BTN_MODAL));
    if (waitWindow("neui-d1", 3000) == null) { check(false, "recreate: d1 opens"); return; }
    SystemClock.sleep(400);
    final Activity old = activity;
    runOnMainSync(old::recreate);
    check(waitFor(() -> currentActivity() != null && currentActivity() != old, 6000), "recreate: a new Activity instance");
    activity = currentActivity();
    check(waitFor(() -> windowShown("neui-d1"), 5000), "recreate: the dialog is shown on the new instance");
    SystemClock.sleep(800);
    check(windowCount("neui-d1") == 1, "recreate: exactly one dialog window (" + windowCount("neui-d1") + ")");
    check(log("SHOWN d1 returned") == null, "recreate: the modal show did not end");
    SurfaceView sv = dialogSurface("neui-d1");
    Bitmap b = sv != null ? copy(sv) : null;
    check(b != null && distinct(b) > 8, "recreate: the dialog's surface is painted on the new instance");
    // A message box over it, recreated as well.
    Rect fr = windowFrame("neui-d1");
    if (fr != null) tapAt(inDialog(fr, D1_MSG, D1_BAND));
    check(waitFor(() -> node("Cancel") != null, 4000), "recreate: a message box over the dialog");
    final Activity old2 = activity;
    runOnMainSync(old2::recreate);
    check(waitFor(() -> currentActivity() != null && currentActivity() != old2, 6000), "recreate again: a new instance");
    activity = currentActivity();
    check(waitFor(() -> node("Cancel") != null, 5000), "recreate: the message box is made again");
    check(log("MSGBOX") == null, "recreate: no result from the recreation");
    press("OK");
    check("MSGBOX 1".equals(waitLog("MSGBOX ", 3000)), "recreate: the remade box answers (OK = 1)");
    SystemClock.sleep(400);
    fr = windowFrame("neui-d1");
    check(fr != null && windowCount("neui-d1") == 1, "recreate: the dialog is still there, once");
    if (fr != null) tapAt(inDialog(fr, D1_OK, D1_BAND));
    check(waitLog("SHOWN d1 returned", 3000) != null, "recreate: OK closes the remade dialog");
    check(waitFor(() -> windowFrame("neui-d1") == null, 3000), "recreate: no dialog window left");
    SystemClock.sleep(600);
  }

  // ---- Idle CPU ---------------------------------------------------------------------

  private void idleCpu() throws Exception {
    SystemClock.sleep(1500);
    long[] a = neuiTicks();
    check(a[2] == 1 && a[3] >= 1, "idle: the neui thread and a RenderThread are found by name (" + a[2] + ", " + a[3] + ")");
    SystemClock.sleep(5000);
    long[] b = neuiTicks();
    say("idle, no dialog: neui thread " + (b[0] - a[0]) + " ticks, RenderThreads " + (b[1] - a[1]) + " in 5 s");
    check(b[0] - a[0] <= 1 && b[1] - a[1] <= 1, "idle with no dialog: the neui thread and RenderThread sleep");
    clearLog();
    tapAt(center(BTN_MODAL));
    if (waitWindow("neui-d1", 3000) == null) { check(false, "idle: d1 opens"); return; }
    SystemClock.sleep(1500);
    a = neuiTicks();
    SystemClock.sleep(5000);
    b = neuiTicks();
    say("idle, modal dialog open: neui thread " + (b[0] - a[0]) + " ticks, RenderThreads " + (b[1] - a[1]) + " in 5 s");
    check(b[0] - a[0] <= 1 && b[1] - a[1] <= 1, "idle with a modal dialog open: the nested loop sleeps");
    Rect fr = windowFrame("neui-d1");
    if (fr != null) tapAt(inDialog(fr, D1_OK, D1_BAND));
    waitLog("SHOWN d1 returned", 3000);
  }

  // utime + stime of the threads named "neui" and "RenderThread" (all of
  // them), and how many there are of each.
  private long[] neuiTicks() {
    long neui = 0, render = 0, nNeui = 0, nRender = 0;
    File[] tasks = new File("/proc/self/task").listFiles();
    if (tasks == null) return new long[] { 0, 0, 0, 0 };
    for (File t : tasks) {
      try (BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(new File(t, "stat"))))) {
        String s = r.readLine();
        int open = s.indexOf('('), close = s.lastIndexOf(')');
        String comm = s.substring(open + 1, close);
        String[] f = s.substring(close + 2).split(" ");
        long ticks = Long.parseLong(f[11]) + Long.parseLong(f[12]);   // fields 14, 15
        if (comm.equals("neui")) { neui += ticks; ++nNeui; }
        else if (comm.equals("RenderThread")) { render += ticks; ++nRender; }
      } catch (IOException | RuntimeException e) { /* the thread ended */ }
    }
    return new long[] { neui, render, nNeui, nRender };
  }

  // ---- 20 open / close cycles ------------------------------------------------------

  private void cycles() throws Exception {
    // Five cycles first: what the first dialogs warm up (classes, caches the
    // framework keeps) is not a leak.
    for (int i = 0; i < 5; ++i) {
      clearLog();
      tapAt(center(BTN_MODAL));
      Rect fr = waitWindow("neui-d1", 3000);
      if (fr == null) { check(false, "warm-up cycle " + i + ": d1 opens"); return; }
      SystemClock.sleep(250);
      tapAt(inDialog(fr, D1_OK, D1_BAND));
      if (waitLog("SHOWN d1 returned", 3000) == null) { check(false, "warm-up cycle " + i + ": d1 closes"); return; }
      waitFor(() -> windowFrame("neui-d1") == null, 3000);
    }
    SystemClock.sleep(500);
    int w0 = appWindowCount();
    HeapCounts h0 = heapCounts();
    int r0 = liveRenderers();
    say("before the cycles (20 dialogs, then 20 message boxes): " + w0 + " app windows, " + r0 + " live renderers, " + h0);
    for (int i = 0; i < 20; ++i) {
      clearLog();
      tapAt(center(BTN_MODAL));
      Rect fr = waitWindow("neui-d1", 3000);
      if (fr == null) { check(false, "cycle " + i + ": d1 opens"); return; }
      SystemClock.sleep(250);
      tapAt(inDialog(fr, D1_OK, D1_BAND));
      if (waitLog("SHOWN d1 returned", 3000) == null) { check(false, "cycle " + i + ": d1 closes"); return; }
      waitFor(() -> windowFrame("neui-d1") == null, 3000);
    }
    // Message boxes too: 20 Yes / No / Cancel boxes, answered.
    for (int i = 0; i < 20; ++i) {
      clearLog();
      // The previous box's window may still be on its way out when its node
      // is gone: a tap sent before the Activity has the focus back is lost.
      waitFor(activity::hasWindowFocus, 3000);
      tapAt(center(BTN_YNC));
      if (!waitFor(() -> node("Cancel") != null, 4000)) { check(false, "box cycle " + i + ": the box is up"); return; }
      press("Cancel");
      if (waitLog("MSGBOX ", 3000) == null) { check(false, "box cycle " + i + ": it answers"); return; }
      waitFor(() -> node("Cancel") == null, 3000);
    }
    SystemClock.sleep(1000);
    int w1 = appWindowCount();
    HeapCounts h1 = heapCounts();
    int r1 = liveRenderers();
    say("after 20 cycles: " + w1 + " app windows, " + r1 + " live renderers, " + h1);
    check(w1 == w0, "20 cycles: no window left behind (window manager: " + w0 + " -> " + w1 + ")");
    check(r1 == r0, "20 cycles: no HardwareRenderer left alive (" + r0 + " -> " + r1 + ")");
    check(h1.renderers <= h0.renderers, "20 cycles: heap: HardwareRenderer objects " + h0.renderers + " -> " + h1.renderers);
    check(h1.frameDialogs <= h0.frameDialogs, "20 cycles: heap: dialog windows " + h0.frameDialogs + " -> " + h1.frameDialogs);
    check(h1.targets <= h0.targets, "20 cycles: heap: surface targets " + h0.targets + " -> " + h1.targets);
    for (Map.Entry<String, Integer> e : h1.jniByClass.entrySet()) {
      Integer before = h0.jniByClass.get(e.getKey());
      int d = e.getValue() - (before == null ? 0 : before);
      if (d != 0) say("  JNI globals to " + e.getKey() + ": " + (before == null ? 0 : before) + " -> " + e.getValue());
    }
    // Each window's IWindow binder (ViewRootImpl$W) stays a JNI global until
    // the window manager drops its proxy - the system's lag, not ours: a plain
    // android.app.Dialog opened and closed as often is the control.
    for (int i = 0; i < 20; ++i) {
      final android.app.Dialog[] d = { null };
      runOnMainSync(() -> {
        d[0] = new android.app.Dialog(activity);
        android.widget.TextView tv = new android.widget.TextView(activity);
        tv.setText("control");
        d[0].setContentView(tv);
        d[0].setTitle("neui-control");
        d[0].show();
      });
      waitWindow("neui-control", 3000);
      runOnMainSync(() -> d[0].dismiss());
      waitFor(() -> windowFrame("neui-control") == null, 3000);
    }
    SystemClock.sleep(1000);
    HeapCounts h2 = heapCounts();
    int neuiBinder = h1.binderGlobals - h0.binderGlobals, plainBinder = h2.binderGlobals - h1.binderGlobals;
    int neuiOther = (h1.jniGlobals - h1.binderGlobals) - (h0.jniGlobals - h0.binderGlobals);
    say("20 cycles: JNI globals " + h0.jniGlobals + " -> " + h1.jniGlobals + "; to Binder stubs "
        + (neuiBinder >= 0 ? "+" : "") + neuiBinder + " (a plain Dialog opened 20 times: "
        + (plainBinder >= 0 ? "+" : "") + plainBinder + "), to everything else " + (neuiOther >= 0 ? "+" : "") + neuiOther);
    check(neuiOther <= 2, "20 cycles: no growth in JNI global references besides the system-held binder stubs ("
        + neuiOther + ")");
  }

  private int liveRenderers() {
    try {
      Class<?> c = Class.forName("org.neui.NeuiSurfaceTarget", true, activity.getClassLoader());
      java.lang.reflect.Field f = c.getDeclaredField("liveRenderers");
      f.setAccessible(true);
      return ((java.util.concurrent.atomic.AtomicInteger) f.get(null)).get();
    } catch (ReflectiveOperationException e) {
      return -1;
    }
  }

  private int appWindowCount() throws Exception {
    int n = 0;
    for (String l : shell("dumpsys window windows").split("\n"))
      if (l.startsWith("  Window #") && (l.contains(PKG) || l.contains(" neui-"))) ++n;
    return n;
  }

  static final class HeapCounts {
    int jniGlobals, renderers, frameDialogs, targets;
    // What the JNI global references point at, by class (diagnosis of growth).
    final HashMap<String, Integer> jniByClass = new HashMap<>();
    final HashSet<Long> jniIds = new HashSet<>();
    final HashMap<Long, Long> jniObjClass = new HashMap<>();   // object id -> class id
    final HashMap<Long, Long> superOf = new HashMap<>();       // class id -> super class id
    // JNI globals to android.os.Binder objects: binder stubs another process
    // (the window manager) holds a proxy to; freed when that process lets go.
    int binderGlobals;
    int count(String cls) {
      Integer c = jniByClass.get(cls);
      return c == null ? 0 : c;
    }
    @Override public String toString() {
      return "heap: " + jniGlobals + " JNI globals, " + renderers + " HardwareRenderer, " + frameDialogs
          + " FrameDialog, " + targets + " NeuiSurfaceTarget";
    }
  }

  // An ART heap dump of this process, read back: JNI global roots, and the
  // instances of the classes the dialogs are made of. (runFinalization is
  // deprecated for removal, but it is what lets finalizer-held objects go
  // before the dump.)
  @SuppressWarnings("removal")
  private HeapCounts heapCounts() throws Exception {
    for (int i = 0; i < 3; ++i) {
      Runtime.getRuntime().gc();
      System.runFinalization();
      SystemClock.sleep(100);
    }
    File f = new File(getTargetContext().getCacheDir(), "dialog_harness.hprof");
    Debug.dumpHprofData(f.getAbsolutePath());
    HeapCounts h = new HeapCounts();
    try (DataInputStream in = new DataInputStream(new BufferedInputStream(new FileInputStream(f), 1 << 16))) {
      while (in.readByte() != 0) { /* the format string */ }
      final int idSize = in.readInt();
      in.readLong();
      HashMap<Long, String> strings = new HashMap<>();
      HashMap<Long, Long> classNames = new HashMap<>();   // class object id -> name string id
      HashMap<Long, Integer> instances = new HashMap<>();  // class object id -> count
      while (true) {
        int tag;
        try { tag = in.readUnsignedByte(); } catch (EOFException e) { break; }
        in.readInt();
        long len = in.readInt() & 0xffffffffL;
        if (tag == 0x01) {
          long id = readId(in, idSize);
          byte[] b = new byte[(int) (len - idSize)];
          in.readFully(b);
          strings.put(id, new String(b, "UTF-8"));
        } else if (tag == 0x02) {
          in.readInt();
          long cls = readId(in, idSize);
          in.readInt();
          long name = readId(in, idSize);
          classNames.put(cls, name);
        } else if (tag == 0x0C || tag == 0x1C) {
          heapSegment(in, len, idSize, h, instances);
        } else {
          skip(in, len);
        }
      }
      for (long obj : h.jniIds) {
        Long cls = h.jniObjClass.get(obj);
        Long nameId = cls != null ? classNames.get(cls) : null;
        String name = nameId != null ? strings.get(nameId) : (classNames.containsKey(obj) ? "<class>" : "<other>");
        if (name == null) name = "<unnamed>";
        for (Long k = cls; k != null && k != 0; k = h.superOf.get(k)) {
          Long n = classNames.get(k);
          if (n != null && "android.os.Binder".equals(strings.get(n))) { ++h.binderGlobals; break; }
        }
        Integer c = h.jniByClass.get(name);
        h.jniByClass.put(name, c == null ? 1 : c + 1);
      }
      h.jniIds.clear();
      h.jniObjClass.clear();
      for (Map.Entry<Long, Integer> e : instances.entrySet()) {
        Long nameId = classNames.get(e.getKey());
        String name = nameId != null ? strings.get(nameId) : null;
        if (name == null) continue;
        if (name.equals("android.graphics.HardwareRenderer")) h.renderers += e.getValue();
        else if (name.equals("org.neui.NeuiDialogs$FrameDialog")) h.frameDialogs += e.getValue();
        else if (name.equals("org.neui.NeuiSurfaceTarget")) h.targets += e.getValue();
      }
    } finally {
      f.delete();
    }
    return h;
  }

  private static long readId(DataInputStream in, int idSize) throws IOException {
    return idSize == 8 ? in.readLong() : (in.readInt() & 0xffffffffL);
  }

  private static void skip(DataInputStream in, long n) throws IOException {
    while (n > 0) {
      int s = in.skipBytes((int) Math.min(n, Integer.MAX_VALUE));
      if (s <= 0) { in.readByte(); s = 1; }
      n -= s;
    }
  }

  private static int typeSize(int type, int idSize) {
    switch (type) {
      case 2: return idSize;
      case 4: case 8: return 1;
      case 5: case 9: return 2;
      case 6: case 10: return 4;
      case 7: case 11: return 8;
      default: throw new IllegalStateException("hprof: basic type " + type);
    }
  }

  private static void heapSegment(DataInputStream in, long len, int idSize, HeapCounts h,
                                  HashMap<Long, Integer> instances) throws IOException {
    long left = len;
    final int u4 = 4;
    while (left > 0) {
      int sub = in.readUnsignedByte();
      left -= 1;
      long n;
      switch (sub) {
        case 0x01: h.jniIds.add(readId(in, idSize)); readId(in, idSize); left -= 2L * idSize; ++h.jniGlobals; break;   // ROOT_JNI_GLOBAL
        case 0x02: case 0x03: case 0x08: case 0x8e:
          skip(in, idSize + 2L * u4); left -= idSize + 2L * u4; break;
        case 0x04: case 0x06:
          skip(in, idSize + (long) u4); left -= idSize + (long) u4; break;
        case 0x05: case 0x07: case 0x89: case 0x8a: case 0x8b: case 0x8c: case 0x8d: case 0x90: case 0xff:
          skip(in, idSize); left -= idSize; break;
        case 0xfe: skip(in, u4 + (long) idSize); left -= u4 + (long) idSize; break;
        case 0x20: {   // CLASS_DUMP
          long used = 0;
          long cid = readId(in, idSize);
          in.readInt();
          h.superOf.put(cid, readId(in, idSize));
          skip(in, 5L * idSize + u4); used += idSize + u4 + 6L * idSize + u4;
          int cp = in.readUnsignedShort(); used += 2;
          for (int i = 0; i < cp; ++i) {
            in.readUnsignedShort();
            int t = in.readUnsignedByte();
            int s = typeSize(t, idSize);
            skip(in, s);
            used += 3 + s;
          }
          int st = in.readUnsignedShort(); used += 2;
          for (int i = 0; i < st; ++i) {
            skip(in, idSize);
            int t = in.readUnsignedByte();
            int s = typeSize(t, idSize);
            skip(in, s);
            used += idSize + 1 + s;
          }
          int fi = in.readUnsignedShort(); used += 2;
          skip(in, (long) fi * (idSize + 1)); used += (long) fi * (idSize + 1);
          left -= used;
          break;
        }
        case 0x21: {   // INSTANCE_DUMP
          long obj = readId(in, idSize);
          in.readInt();
          long cls = readId(in, idSize);
          h.jniObjClass.put(obj, cls);
          n = in.readInt() & 0xffffffffL;
          skip(in, n);
          left -= 2L * idSize + 8 + n;
          Integer c = instances.get(cls);
          instances.put(cls, c == null ? 1 : c + 1);
          break;
        }
        case 0x22: {   // OBJ_ARRAY_DUMP
          readId(in, idSize);
          in.readInt();
          n = in.readInt() & 0xffffffffL;
          readId(in, idSize);
          skip(in, n * idSize);
          left -= 2L * idSize + 8 + n * idSize;
          break;
        }
        case 0x23: {   // PRIM_ARRAY_DUMP
          readId(in, idSize);
          in.readInt();
          n = in.readInt() & 0xffffffffL;
          int t = in.readUnsignedByte();
          long bytes = n * typeSize(t, idSize);
          skip(in, bytes);
          left -= idSize + 9 + bytes;
          break;
        }
        case 0xc3: {   // PRIMITIVE_ARRAY_NODATA
          readId(in, idSize);
          in.readInt();
          in.readInt();
          in.readUnsignedByte();
          left -= idSize + 9;
          break;
        }
        default:
          throw new IllegalStateException("hprof: sub-record 0x" + Integer.toHexString(sub));
      }
    }
  }

  // ---- Window manager --------------------------------------------------------------

  // A window's frame: "frame=[l,t][r,b]", "mFrame=" on Android 10.
  private static final Pattern FRAME = Pattern.compile(" (?:mF|f)rame=\\[(-?\\d+),(-?\\d+)\\]\\[(-?\\d+),(-?\\d+)\\]");

  // The `dumpsys window windows` block of the window titled `title`, "" if none.
  private String windowBlock(String title) {
    try {
      String all = shell("dumpsys window windows");
      String head = " " + title + "}:";
      int i = -1;
      for (int at = all.indexOf("  Window #"); at >= 0; at = all.indexOf("  Window #", at + 1)) {
        int eol = all.indexOf('\n', at);
        if (eol > 0 && all.substring(at, eol).endsWith(head)) { i = at; break; }
      }
      if (i < 0) return "";
      int next = all.indexOf("  Window #", i + 1);
      return next > 0 ? all.substring(i, next) : all.substring(i);
    } catch (Exception e) {
      return "";
    }
  }

  private Rect windowFrame(String title) {
    String b = windowBlock(title);
    if (b.isEmpty()) return null;
    Matcher m = FRAME.matcher(b);
    if (!m.find()) return null;
    return new Rect(Integer.parseInt(m.group(1)), Integer.parseInt(m.group(2)),
                    Integer.parseInt(m.group(3)), Integer.parseInt(m.group(4)));
  }

  private boolean windowShown(String title) {
    String b = windowBlock(title);
    return b.contains("isOnScreen=true") && b.contains("isVisible=true");
  }

  private int windowCount(String title) {
    int n = 0;
    try {
      for (String l : shell("dumpsys window windows").split("\n"))
        if (l.startsWith("  Window #") && l.endsWith(" " + title + "}:")) ++n;
    } catch (Exception e) { /* none */ }
    return n;
  }

  private Rect waitWindow(String title, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    while (SystemClock.uptimeMillis() < end) {
      Rect r = windowFrame(title);
      if (r != null && r.width() > 0 && windowShown(title)) return r;
      SystemClock.sleep(100);
    }
    return null;
  }

  private String focusedWindow() {
    try {
      for (String l : shell("dumpsys window").split("\n")) {
        String t = l.trim();
        if (t.startsWith("mCurrentFocus=")) return t;
      }
    } catch (Exception e) { /* none */ }
    return "";
  }

  private int displayWidth() {
    return activity.getResources().getDisplayMetrics().widthPixels;
  }

  private int displayHeight() {
    return activity.getResources().getDisplayMetrics().heightPixels;
  }

  // ---- Accessibility: the AlertDialog's buttons -----------------------------------

  private AccessibilityNodeInfo node(String text) {
    try {
      AccessibilityNodeInfo root = getUiAutomation().getRootInActiveWindow();
      if (root == null) return null;
      // Case-blind: below API 30 a button's all-caps transformation reaches
      // accessibility ("YES" for "Yes").
      for (AccessibilityNodeInfo n : root.findAccessibilityNodeInfosByText(text)) {
        CharSequence t = n.getText();
        if (t != null && t.toString().equalsIgnoreCase(text) && n.isVisibleToUser()) return n;
      }
    } catch (RuntimeException e) { /* not ready */ }
    return null;
  }

  // A real tap on the button's centre (not an accessibility click).
  private void press(String text) {
    AccessibilityNodeInfo n = node(text);
    check(n != null, "the box's '" + text + "' button is found");
    if (n == null) return;
    Rect r = new Rect();
    n.getBoundsInScreen(r);
    tapAt(new float[] { r.exactCenterX(), r.exactCenterY() });
  }

  // ---- Injection --------------------------------------------------------------------

  private float[] center(float[] r) {
    return toScreen(r[0] + r[2] / 2f, r[1] + r[3] / 2f);
  }

  private float[] toScreen(float dpx, float dpy) {
    int[] loc = new int[2];
    surfaceView(activity).getLocationOnScreen(loc);
    return new float[] { loc[0] + (dpx + clientX) * density, loc[1] + (dpy + clientY) * density };
  }

  // A widget's centre in a dialog whose window frame is `fr` (the window is
  // the dialog's surface; its client origin is `band` dp below the top).
  private float[] inDialog(Rect fr, float[] w, float band) {
    return dialogPoint(fr, w[0] + w[2] / 2f, band + w[1] + w[3] / 2f);
  }

  private float[] dialogPoint(Rect fr, float dpx, float dpy) {
    return new float[] { fr.left + dpx * density, fr.top + dpy * density };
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

  // A tap. When the dispatcher refuses its UP, the DOWN went to a window that
  // left between the two (Android 10, a dialog or box still on its way out
  // right after it closed: the tap's point was under it): the stream is
  // cancelled and the tap made once more, said in the report.
  private void tapAt(float[] p) {
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, p[0], p[1], t, t);
    if (touch(MotionEvent.ACTION_UP, p[0], p[1], t, t + 60)) return;
    getUiAutomation().injectInputEvent(cancelEvent(SystemClock.uptimeMillis()), true);
    say("  (the tap at " + p[0] + "," + p[1] + " lost its UP: tapped again)");
    SystemClock.sleep(300);
    t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, p[0], p[1], t, t);
    touch(MotionEvent.ACTION_UP, p[0], p[1], t, t + 60);
  }

  private void mouseEvent(int action, float x, float y, int buttons, int meta, long down, long t) {
    MotionEvent.PointerProperties[] pp = { new MotionEvent.PointerProperties() };
    pp[0].id = 0;
    pp[0].toolType = MotionEvent.TOOL_TYPE_MOUSE;
    MotionEvent.PointerCoords[] pc = { new MotionEvent.PointerCoords() };
    pc[0].x = x;
    pc[0].y = y;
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

  private void back() {
    getUiAutomation().performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK);
  }

  private void home() throws Exception {
    shell("input keyevent KEYCODE_HOME");
  }

  private void bringBack() {
    Intent back = new Intent(Intent.ACTION_MAIN).setClassName(PKG, "org.neui.NeuiActivity")
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
    getContext().startActivity(back);
    waitForIdleSync();
    // Android 10 holds a start from the background for up to 5 s after Home
    // ("Activity start request ... stopped", the app-switch delay), while the
    // old surface may still be valid: wait for the Activity to be resumed.
    waitFor(() -> resumedIsClient(), 10000);
    waitFor(() -> surfaceValid(activity), 5000);
  }

  private boolean resumedIsClient() {
    try {
      for (String l : shell("dumpsys activity activities").split("\n"))
        if (l.contains("ResumedActivity") && l.contains(PKG + "/")) return true;
    } catch (Exception e) { /* none */ }
    return false;
  }

  // The current NeuiActivity instance (NeuiBridge.activity, by reflection).
  private Activity currentActivity() {
    try {
      Class<?> c = Class.forName("org.neui.NeuiBridge", true, activity.getClassLoader());
      java.lang.reflect.Field f = c.getDeclaredField("activity");
      f.setAccessible(true);
      return (Activity) f.get(null);
    } catch (ReflectiveOperationException e) {
      return null;
    }
  }

  private int mainFrameId() throws Exception {
    SurfaceView sv = surfaceView(activity);
    java.lang.reflect.Field tf = sv.getClass().getDeclaredField("target");
    tf.setAccessible(true);
    Object target = tf.get(sv);
    java.lang.reflect.Field ff = target.getClass().getDeclaredField("frameId");
    ff.setAccessible(true);
    return ff.getInt(target);
  }

  // One plain record (EV_BACK ...) for `frame`, through the glue's NeuiBridge.post.
  private void postRecord(int type, int frame) throws Exception {
    Class<?> bridge = Class.forName("org.neui.NeuiBridge", true, activity.getClassLoader());
    java.lang.reflect.Method post = bridge.getDeclaredMethod("post", int.class, int.class,
        float.class, float.class, float.class, float.class);
    post.setAccessible(true);
    post.invoke(null, type, frame, 0f, 0f, 0f, 0f);
  }

  // One EV_TOUCH record for `frame`, through the glue's NeuiBridge.postInput.
  private void postTouch(int frame, int action, float x, float y, long t, boolean newStream) throws Exception {
    Class<?> bridge = Class.forName("org.neui.NeuiBridge", true, activity.getClassLoader());
    java.lang.reflect.Method post = bridge.getDeclaredMethod("postInput", int.class, int.class,
        int.class, int.class, int.class, int.class, int.class, int.class, long.class,
        float.class, float.class, float.class, float.class);
    post.setAccessible(true);
    final int EV_TOUCH = 20;
    post.invoke(null, EV_TOUCH, frame, action, 0, MotionEvent.TOOL_TYPE_FINGER, 0, 0,
                newStream ? 1 : 0, t, x, y, 0f, 0f);
  }

  // ---- Surfaces --------------------------------------------------------------------

  // The SurfaceView of the dialog window titled `title`: the window manager
  // names the dialog's window, the view comes from the glue's own list of open
  // windows (by reflection: this APK does not link the glue).
  private SurfaceView dialogSurface(String title) {
    final SurfaceView[] out = { null };
    runOnMainSync(() -> {
      try {
        Class<?> c = Class.forName("org.neui.NeuiDialogs", true, activity.getClassLoader());
        java.lang.reflect.Field ef = c.getDeclaredField("entries");
        ef.setAccessible(true);
        for (Object e : (List<?>) ef.get(null)) {
          java.lang.reflect.Field df;
          try { df = e.getClass().getDeclaredField("dialog"); } catch (NoSuchFieldException x) { continue; }
          df.setAccessible(true);
          Object d = df.get(e);
          if (!(d instanceof android.app.Dialog)) continue;
          android.app.Dialog dlg = (android.app.Dialog) d;
          if (dlg.getWindow() == null || !title.contentEquals(dlg.getWindow().getAttributes().getTitle())) continue;
          out[0] = find(dlg.getWindow().getDecorView());
        }
      } catch (ReflectiveOperationException e) {
        Log.w(TAG, "dialog surface: " + e);
      }
    });
    return out[0];
  }

  private Boolean canvasHardware(SurfaceView sv) {
    try {
      java.lang.reflect.Field tf = sv.getClass().getDeclaredField("target");
      tf.setAccessible(true);
      Object t = tf.get(sv);
      java.lang.reflect.Method m = t.getClass().getDeclaredMethod("lastFrameHardware");
      m.setAccessible(true);
      return (Boolean) m.invoke(t);
    } catch (ReflectiveOperationException e) {
      return null;
    }
  }

  private static int distinct(Bitmap b) {
    HashSet<Integer> c = new HashSet<>();
    for (int y = 0; y < b.getHeight(); y += 3)
      for (int x = 0; x < b.getWidth(); x += 3) c.add(b.getPixel(x, y));
    return c.size();
  }

  private Bitmap copy(SurfaceView sv) {
    if (sv == null || !sv.getHolder().getSurface().isValid()) return null;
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

  // ---- The client's log ----------------------------------------------------------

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

  private String log(String prefix) {
    for (String l : events()) if (l.startsWith(prefix)) return l;
    return null;
  }

  private String waitLog(String prefix, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    while (SystemClock.uptimeMillis() < end) {
      String l = log(prefix);
      if (l != null) return l;
      SystemClock.sleep(100);
    }
    say("  (timed out waiting for \"" + prefix + "\"; got " + events() + ")");
    // With times and threads, for a failure that needs explaining later.
    try {
      String[] t = shell("logcat -d -v threadtime -s neui-ev:I neui:I").split("\n");
      for (int i = Math.max(0, t.length - 25); i < t.length; ++i) say("    " + t[i]);
    } catch (Exception e) { /* no log */ }
    return null;
  }

  private static int count(List<String> ev, String prefix) {
    int n = 0;
    for (String l : ev) if (l.startsWith(prefix)) ++n;
    return n;
  }

  private boolean order(List<String> ev, String... prefixes) {
    int i = 0;
    for (String l : ev) if (i < prefixes.length && l.startsWith(prefixes[i])) ++i;
    if (i < prefixes.length) say("  order: missing \"" + prefixes[i] + "\" in " + ev);
    return i == prefixes.length;
  }

  private static int[] ints(String line, int from) {
    if (line == null) return null;
    String[] w = line.trim().split(" +");
    ArrayList<Integer> out = new ArrayList<>();
    for (int i = from; i < w.length; ++i) {
      try { out.add((int) Long.parseLong(w[i])); } catch (NumberFormatException e) { /* a name */ }
    }
    if (out.isEmpty()) return null;
    int[] r = new int[out.size()];
    for (int i = 0; i < r.length; ++i) r[i] = out.get(i);
    return r;
  }

  interface Cond { boolean ok(); }

  private boolean waitFor(Cond c, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    while (SystemClock.uptimeMillis() < end) {
      try { if (c.ok()) return true; } catch (RuntimeException e) { /* not ready */ }
      SystemClock.sleep(50);
    }
    return false;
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
