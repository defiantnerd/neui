package org.neui.test;

import android.app.Activity;
import android.app.Instrumentation;
import android.app.UiAutomation;
import android.content.Intent;
import android.graphics.Rect;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.accessibility.AccessibilityNodeInfo;

import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.zip.CRC32;

/**
 * The Android Stage 7 harness (plans/android-host.md): runs in the process of
 * the test-only client tests/android/app_client.cpp and checks NEUI_API_ANDROID,
 * the file dialogs and drag and drop - asking ANDROID where the claim is about
 * Android: the window manager for FLAG_KEEP_SCREEN_ON (`dumpsys window`), the
 * Activity for its requested orientation, the display for its rotation, the
 * window's insets for the system bars and the keyboard, the system document
 * picker (DocumentsUI, driven through accessibility and real taps) for the
 * file dialogs, the document provider (through ContentResolver, with the grant
 * the picker gave the client) for the bytes written, the view tree for the
 * drag preview, and a global drag started by another app (PeerDragActivity)
 * for a drop from outside. What neui delivered comes from the client's log
 * (tag neui-ev), as in the other harnesses.
 *
 * The documents live in the test provider of another app (org.neui.tests.peer,
 * PeerDocs); the client's pickers start in its root. The keyboard check selects
 * the scripted input method of the text harness APK (ScriptIme) and puts the
 * previous one back. Settings it changes (rotation, input method) are
 * snapshotted and restored in a finally; tests/android/instrument_run.sh
 * restores them again on exit.
 */
public final class AppHarness extends Instrumentation {
  static final String TAG = "neui-harness";
  static final String PKG = "org.neui.tests.app_client";
  static final String PEER = "org.neui.tests.peer";
  static final String DOCS = "org.neui.tests.peer.docs";
  static final String SEED_BIN = "Grüße 1.bin";
  static final String IME_ID = "org.neui.tests.text_harness/org.neui.test.ScriptIme";

  // The client's layout (app_client.cpp), logical px below its client origin.
  static final float[] KEEP = { 10, 10, 110, 40 }, LAND = { 130, 10, 110, 40 }, ANY = { 250, 10, 110, 40 };
  static final float[] BARS = { 10, 60, 110, 40 }, OPEN = { 130, 60, 110, 40 }, OPEN_TXT = { 250, 60, 110, 40 };
  static final float[] SAVE = { 10, 110, 110, 40 }, SAVE_C = { 130, 110, 110, 40 }, REWRITE = { 250, 110, 110, 40 };
  static final float[] OPEN_MULTI = { 10, 160, 110, 40 }, FIELD = { 130, 160, 230, 40 };
  static final float[] MODE = { 10, 210, 110, 40 }, READRW = { 130, 210, 110, 40 }, WRITEAB = { 250, 210, 110, 40 };
  static final float[] RELEASE = { 10, 260, 110, 40 }, SAVE_R = { 130, 260, 110, 40 };
  static final String SEED_DROP = "drop only.bin";
  static final float[] SOURCE = { 10, 420, 170, 150 }, TARGET = { 190, 420, 170, 150 };
  // The chips inside SOURCE (10 + i * 45, 150 x 35).
  static float[] chip(int i) { return new float[] { SOURCE[0] + 10, SOURCE[1] + 10 + i * 45, 150, 35 }; }

  private final StringBuilder report = new StringBuilder();
  private int failures;
  private Activity activity;
  private float density;
  private int clientX, clientY;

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
    start();
  }

  @Override public void onStart() {
    super.onStart();
    String accel = null, user = null, imeWas = null, imeEnabled = null, immersive = null;
    try {
      accel = shell("settings get system accelerometer_rotation").trim();
      user = shell("settings get system user_rotation").trim();
      imeWas = shell("settings get secure default_input_method").trim();
      imeEnabled = shell("settings get secure enabled_input_methods").trim();
      immersive = shell("settings get secure immersive_mode_confirmations").trim();
      say("snapshot: accelerometer_rotation=" + accel + " user_rotation=" + user + " ime=" + imeWas);
      run();
    } catch (Throwable t) {
      check(false, "harness threw " + t);
      Log.e(TAG, "harness", t);
    } finally {
      try {
        shell("am force-stop " + PEER);
        getUiAutomation().setRotation(UiAutomation.ROTATION_UNFREEZE);
        if (accel != null && !accel.isEmpty() && !accel.equals("null"))
          shell("settings put system accelerometer_rotation " + accel);
        if (user != null && !user.isEmpty() && !user.equals("null"))
          shell("settings put system user_rotation " + user);
        if (imeWas != null && !imeWas.isEmpty() && !imeWas.equals("null") && !imeWas.equals(IME_ID))
          shell("ime set " + imeWas);
        shell("ime disable " + IME_ID);
        if (imeEnabled != null && !imeEnabled.isEmpty() && !imeEnabled.equals("null"))
          shell("settings put secure enabled_input_methods " + imeEnabled);
        // "Got it" on the full-screen notice is remembered per app in this setting.
        if (immersive == null || immersive.isEmpty() || immersive.equals("null"))
          shell("settings delete secure immersive_mode_confirmations");
        else
          shell("settings put secure immersive_mode_confirmations " + immersive);
        say("restored the rotation and the input method ("
            + shell("settings get secure default_input_method").trim() + ")");
      } catch (Throwable t) {
        check(false, "restoring the settings threw " + t);
      }
    }
    say(failures == 0 ? "HARNESS PASS" : "HARNESS FAIL (" + failures + ")");
    Bundle result = new Bundle();
    result.putString(REPORT_KEY_STREAMRESULT, report.toString());
    finish(failures == 0 ? Activity.RESULT_OK : Activity.RESULT_CANCELED, result);
  }

  // ---- The run ---------------------------------------------------------------------

  private void run() throws Exception {
    UiAutomation ua = getUiAutomation();
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    resetDocs();
    shell("logcat -c");
    Intent launch = new Intent(Intent.ACTION_MAIN);
    launch.setClassName(PKG, "org.neui.NeuiActivity");
    launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
    activity = startActivitySync(launch);
    waitForIdleSync();
    density = activity.getResources().getDisplayMetrics().density;
    // A touch stream an earlier run left down (a client gone mid-drag) makes
    // the dispatcher refuse every injected DOWN: cancel it. Refused,
    // harmlessly, when there is none.
    getUiAutomation().injectInputEvent(cancelEvent(SystemClock.uptimeMillis()), true);
    check(waitLog("SHOWN", 8000) != null, "the client showed its frame");
    // The client origin once the insets are known (a CLIENT line from a RESIZE).
    String client = waitLogMatching("CLIENT win ", l -> { int[] c = ints(l, 2); return c != null && c[1] > 0; }, 5000);
    if (client == null) { check(false, "the client reported its client rect below the status bar"); return; }
    int[] v = ints(client, 2);
    clientX = v[0];
    clientY = v[1];
    say("client origin " + clientX + "," + clientY + " dp, density " + density);
    SystemClock.sleep(800);

    sdk();
    earlySetter();
    keepScreenOn();
    orientation();
    systemBars();
    keyboardInset();

    openRoundTrip();
    readWithoutWriting();
    cancel();
    mimeFilter();
    saveWriteBack();
    saveCommit();
    writeThenCommitAnother();
    rewriteOpened();
    releaseDocument();
    saveThenRelease();
    saveThenReleaseFails();
    recreateWhilePicking();
    openMultiple();

    inAppDrag();
    nestedLoopsFromDrop();
    dragOutAndCancel();
    mouseDrag();
    longPressStillRight();
    externalDrop();

    idleCpu();
  }

  // ---- NEUI_API_ANDROID ------------------------------------------------------------------

  private void sdk() {
    String l = log("SDK ");
    check(l != null && l.equals("SDK " + Build.VERSION.SDK_INT),
          "sdk_int is Build.VERSION.SDK_INT (" + l + ", " + Build.VERSION.SDK_INT + ")");
  }

  // A frame-scoped setter called before show() (the client asks for either
  // portrait first thing): applied - the Activity has the request.
  private void earlySetter() {
    String l = log("EARLY ");
    check("EARLY 5".equals(l), "before show: set_supported_orientations took ALL_PORTRAIT (" + l + ")");
    check(waitFor(() -> currentActivity().getRequestedOrientation() == 12, 3000),
          "before show: the Activity's requested orientation is SCREEN_ORIENTATION_USER_PORTRAIT ("
          + currentActivity().getRequestedOrientation() + ")");
  }

  private boolean keepFlagInWm() {
    String b = windowBlock(PKG + "/org.neui.NeuiActivity");
    return b.contains("KEEP_SCREEN_ON");
  }

  private boolean keepFlagOnWindow(Activity a) {
    final boolean[] r = { false };
    runOnMainSync(() -> r[0] = (a.getWindow().getAttributes().flags
                                & WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) != 0);
    return r[0];
  }

  private void keepScreenOn() throws Exception {
    check(!keepFlagInWm(), "keep-screen-on: the window starts without FLAG_KEEP_SCREEN_ON");
    clearLog();
    tapAt(center(KEEP));
    check(waitLog("KEEP 1", 3000) != null, "keep-screen-on: the client holds it (keep_screen_on = 1)");
    check(waitFor(this::keepFlagInWm, 3000), "keep-screen-on: the window manager has FLAG_KEEP_SCREEN_ON on the window");
    check(keepFlagOnWindow(currentActivity()), "keep-screen-on: the Activity's window attributes have it");
    // An Activity instance the system makes again keeps it.
    Activity before = currentActivity();
    runOnMainSync(before::recreate);
    check(waitFor(() -> currentActivity() != before && currentActivity() != null, 5000), "keep-screen-on: recreated");
    waitForIdleSync();
    check(waitFor(() -> keepFlagOnWindow(currentActivity()), 3000) && waitFor(this::keepFlagInWm, 3000),
          "keep-screen-on: a recreated Activity's window has it too");
    activity = currentActivity();
    SystemClock.sleep(800);
    clearLog();
    tapAt(center(KEEP));
    check(waitLog("KEEP 0", 3000) != null, "keep-screen-on: released");
    check(waitFor(() -> !keepFlagInWm(), 3000), "keep-screen-on: the window manager has the flag cleared");
  }

  @SuppressWarnings("deprecation")
  private int rotation() {
    final int[] r = { -1 };
    runOnMainSync(() -> {
      Activity a = currentActivity();
      r[0] = (Build.VERSION.SDK_INT >= 30 ? a.getDisplay() : a.getWindowManager().getDefaultDisplay()).getRotation();
    });
    return r[0];
  }

  private void orientation() throws Exception {
    clearLog();
    tapAt(center(LAND));
    String o = waitLog("ORIENT ", 3000);
    check(o != null && o.startsWith("ORIENT 2 "), "orientation: supported_orientations = LANDSCAPE (" + o + ")");
    check(waitFor(() -> currentActivity().getRequestedOrientation() == 0, 3000),
          "orientation: the Activity's requested orientation is SCREEN_ORIENTATION_LANDSCAPE ("
          + currentActivity().getRequestedOrientation() + ")");
    check(waitFor(() -> rotation() == 1, 5000), "orientation: the display turned to ROTATION_90 (" + rotation() + ")");
    String env = waitLogMatching("ENV ", l -> l.contains("orient=2"), 5000);
    check(env != null && (ints(env, 1)[0] & 2) != 0,
          "orientation: ENVIRONMENT_CHANGED with ORIENTATION, orientation() = LANDSCAPE (" + env + ")");
    SystemClock.sleep(800);
    takeClientOrigin(l -> true);   // the turn can move it (see takeClientOrigin)
    clearLog();
    tapAt(center(ANY));
    o = waitLog("ORIENT ", 3000);
    check(o != null && o.startsWith("ORIENT 15 "), "orientation: back to ALL (" + o + ")");
    check(waitFor(() -> currentActivity().getRequestedOrientation() == -1, 3000),
          "orientation: the requested orientation is UNSPECIFIED again");
    check(waitFor(() -> rotation() == 0, 5000), "orientation: the display is back at ROTATION_0 (frozen there)");
    env = waitLogMatching("ENV ", l -> l.contains("orient=1"), 5000);
    check(env != null, "orientation: ENVIRONMENT_CHANGED back to PORTRAIT (" + env + ")");
    waitLogMatching("CLIENT win ", l -> { int[] v = ints(l, 2); return v != null && v[2] < v[3]; }, 3000);
    takeClientOrigin(l -> { int[] v = ints(l, 2); return v != null && v[2] < v[3]; });
    SystemClock.sleep(600);
    // A turn by 180 degrees changes no size: only the event says so.
    clearLog();
    getUiAutomation().setRotation(UiAutomation.ROTATION_FREEZE_180);
    if (waitFor(() -> rotation() == 2, 4000)) {
      env = waitLogMatching("ENV ", l -> l.contains("orient=4"), 4000);
      check(env != null, "orientation: a 180-degree turn is ENVIRONMENT_CHANGED, REVERSE_PORTRAIT (" + env + ")");
    } else {
      say("note: this image does not turn to 180 degrees (rotation " + rotation() + "); that case is not run");
    }
    getUiAutomation().setRotation(UiAutomation.ROTATION_FREEZE_0);
    waitFor(() -> rotation() == 0, 4000);
    SystemClock.sleep(800);
  }

  private Boolean statusBarVisible() {
    if (Build.VERSION.SDK_INT < 30) return null;   // no per-type visibility below API 30
    final Boolean[] r = { null };
    runOnMainSync(() -> {
      WindowInsets wi = currentActivity().getWindow().getDecorView().getRootWindowInsets();
      if (wi != null) r[0] = wi.isVisible(WindowInsets.Type.statusBars());
    });
    return r[0];
  }

  // The system's one-time "viewing full screen" notice (ImmersiveModeConfirmation)
  // takes the focus the first time an app hides the bars: "Got it".
  private void dismissImmersiveNotice() {
    if (!waitFor(() -> focusedWindow().contains("ImmersiveModeConfirmation"), 1500)) return;
    AccessibilityNodeInfo ok = null;
    try {
      AccessibilityNodeInfo root = getUiAutomation().getRootInActiveWindow();
      if (root != null) for (AccessibilityNodeInfo n : root.findAccessibilityNodeInfosByText("Got it")) ok = n;
    } catch (RuntimeException e) { /* none */ }
    say("note: the system's full-screen notice came up; " + (ok != null ? "pressing 'Got it'" : "no button found"));
    if (ok != null) tapNode(ok);
    waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000);
  }

  // The client origin from the client's last CLIENT line that `p` accepts. A
  // turn can move it: an image whose status bar hides in landscape has it at
  // the menubar band (24 dp) there, below the status bar in portrait.
  private void takeClientOrigin(LinePred p) {
    String last = null;
    for (String l : events()) if (l.startsWith("CLIENT win ") && p.ok(l)) last = l;
    int[] v = last != null ? ints(last, 2) : null;
    if (v == null) return;
    if (v[0] != clientX || v[1] != clientY) say("client origin now " + v[0] + "," + v[1] + " dp");
    clientX = v[0];
    clientY = v[1];
  }

  // The client origin as the client last reported it (a RESIZE moves it).
  private boolean newClientY(int want) {
    String l = waitLogMatching("CLIENT win ", c -> { int[] v = ints(c, 2); return v != null && v[1] == want; }, 3000);
    if (l != null) clientY = want;
    return l != null;
  }

  private void systemBars() throws Exception {
    if (Build.VERSION.SDK_INT < 30) { say("note: bars - Android below 30 has no insets visibility to ask; not run"); return; }
    check(Boolean.TRUE.equals(statusBarVisible()), "bars: the status bar starts visible");
    // The system's one-time "viewing full screen" notice would take the focus
    // (and the next taps): marked as seen for the run, put back in the finally.
    shell("settings put secure immersive_mode_confirmations confirmed");
    final int top0 = clientY;
    clearLog();
    tapAt(center(BARS));
    check(waitLog("BARS 1", 3000) != null, "bars: system_bars_hidden = 1");
    check(waitFor(() -> Boolean.FALSE.equals(statusBarVisible()), 3000), "bars: the window's insets say the status bar is hidden");
    // A display cutout at the top stays when the bars hide (the pixel_6
    // profile's API 36 image has one as tall as its status bar): the top
    // inset falls to the cutout's, as Android itself reports it.
    final int cut = cutoutTopDp();
    String safe = waitLogMatching("METRICS SAFE", l -> { int[] v = ints(l, 2); return v != null && v[1] == cut; }, 3000);
    check(safe != null, "bars: safe_area_insets' top is the cutout's " + cut + " dp with the bars hidden (" + safe + ")");
    if (cut == top0)
      check(clientYOnly(top0), "bars: the client origin stays below the cutout (" + top0 + " dp)");
    else
      check(newClientY(cut), "bars: the content moves up into the status bar's place (RESIZE, client origin " + cut + ")");
    dismissImmersiveNotice();
    SystemClock.sleep(500);
    clearLog();
    tapAt(center(BARS));
    check(waitLog("BARS 0", 3000) != null, "bars: shown again");
    check(waitFor(() -> Boolean.TRUE.equals(statusBarVisible()), 3000), "bars: the status bar is visible again");
    safe = waitLogMatching("METRICS SAFE", l -> { int[] v = ints(l, 2); return v != null && v[1] == top0; }, 3000);
    check(safe != null, "bars: safe_area_insets' top is back to " + top0 + " (" + safe + ")");
    if (cut == top0)
      check(clientYOnly(top0), "bars: the client origin is still below the status bar");
    else
      check(newClientY(top0), "bars: the client origin is back below the status bar");
    SystemClock.sleep(500);
  }

  // Android's own display cutout at the top of the Activity's window, in dp
  // rounded up as neui rounds an inset; 0 without one.
  private int cutoutTopDp() {
    final int[] r = { 0 };
    runOnMainSync(() -> {
      WindowInsets wi = currentActivity().getWindow().getDecorView().getRootWindowInsets();
      if (wi != null && wi.getDisplayCutout() != null)
        r[0] = (int) Math.ceil(wi.getDisplayCutout().getSafeInsetTop() / density - 0.01f);
    });
    return r[0];
  }

  // No CLIENT line since the last clear puts the client origin anywhere but `y`.
  private boolean clientYOnly(int y) {
    SystemClock.sleep(500);
    for (String l : events()) {
      if (!l.startsWith("CLIENT win ")) continue;
      int[] v = ints(l, 2);
      if (v == null || v[1] != y) return false;
    }
    return clientY == y;
  }

  private int imeInsetDp() {
    final int[] r = { -1 };
    runOnMainSync(() -> {
      WindowInsets wi = currentActivity().getWindow().getDecorView().getRootWindowInsets();
      if (wi != null) r[0] = (int) Math.ceil(wi.getInsets(WindowInsets.Type.ime()).bottom / density - 0.01f);
    });
    return r[0];
  }

  private void keyboardInset() throws Exception {
    if (Build.VERSION.SDK_INT < 30) { say("note: keyboard - no ime() inset below API 30 to compare with; not run"); return; }
    shell("ime enable " + IME_ID);
    shell("ime set " + IME_ID);
    if (!waitFor(() -> sh("settings get secure default_input_method").trim().equals(IME_ID), 5000)) {
      check(false, "keyboard: the scripted input method is selected (is the text harness APK installed?)");
      return;
    }
    SystemClock.sleep(500);
    clearLog();
    tapAt(center(FIELD));
    check(waitFor(() -> imeInsetDp() > 100, 5000), "keyboard: the input method's window is up (ime inset "
          + imeInsetDp() + " dp)");
    final int want = imeInsetDp();
    String env = waitLogMatching("ENV ", l -> l.contains("kb=" + want), 4000);
    check(env != null && (ints(env, 1)[0] & 1) != 0,
          "keyboard: ENVIRONMENT_CHANGED with KEYBOARD, keyboard_inset() = the ime() inset " + want + " dp (" + env + ")");
    SystemClock.sleep(400);
    clearLog();
    tapAt(center(SOURCE));   // the focus leaves the text field: the keyboard goes
    check(waitFor(() -> imeInsetDp() == 0, 5000), "keyboard: down again");
    env = waitLogMatching("ENV ", l -> l.contains("kb=0"), 4000);
    check(env != null, "keyboard: keyboard_inset() = 0 again (" + env + ")");
    shell("ime disable " + IME_ID);
    SystemClock.sleep(500);
  }

  // ---- File dialogs -------------------------------------------------------------------------

  private void resetDocs() throws Exception {
    String r = shell("am broadcast -n org.neui.tests.peer/org.neui.test.peer.PeerDocs$Reset");
    say("reset the test documents: " + r.trim());
  }

  private boolean pickerUp() {
    return focusedWindow().contains("documentsui");
  }

  private AccessibilityNodeInfo node(String text, boolean exact) {
    try {
      AccessibilityNodeInfo root = getUiAutomation().getRootInActiveWindow();
      if (root == null) return null;
      for (AccessibilityNodeInfo n : root.findAccessibilityNodeInfosByText(text)) {
        CharSequence t = n.getText();
        if (t == null || !n.isVisibleToUser()) continue;
        if (exact ? t.toString().equals(text) : t.toString().equalsIgnoreCase(text)) return n;
      }
    } catch (RuntimeException e) { /* not ready */ }
    return null;
  }

  private AccessibilityNodeInfo waitNode(String text, boolean exact, long ms) {
    final AccessibilityNodeInfo[] out = { null };
    waitFor(() -> (out[0] = node(text, exact)) != null, ms);
    return out[0];
  }

  private void tapNode(AccessibilityNodeInfo n) {
    Rect r = new Rect();
    n.getBoundsInScreen(r);
    tapAt(new float[] { r.exactCenterX(), r.exactCenterY() });
  }

  // A document row in the picker, tapped once its place has settled (the
  // list animates in); a tap that did not close the picker within 2 s is
  // repeated once, and said so - the picker's own timing, not neui's.
  private boolean pickDocument(String name, String what) {
    AccessibilityNodeInfo n = waitNode(name, true, 5000);
    if (n == null) return false;
    Rect a = new Rect(), b = new Rect();
    for (int k = 0; k < 20; ++k) {
      n.getBoundsInScreen(a);
      SystemClock.sleep(150);
      AccessibilityNodeInfo m = node(name, true);
      if (m == null) continue;
      m.getBoundsInScreen(b);
      n = m;
      if (a.equals(b)) break;
    }
    tapNode(n);
    if (waitFor(() -> !pickerUp(), 2000)) return true;
    AccessibilityNodeInfo again = node(name, true);
    if (again == null) return true;
    say("  note: " + what + ": the picker kept its window after the tap; tapping '" + name + "' again");
    tapNode(again);
    return true;
  }

  // The row of a document in the picker is enabled when its type passes the
  // filter: the node or its clickable ancestor.
  private boolean rowEnabled(AccessibilityNodeInfo n) {
    for (AccessibilityNodeInfo p = n; p != null; p = p.getParent())
      if (p.isClickable() || p.isCheckable()) return p.isEnabled();
    return n.isEnabled();
  }

  private boolean openPicker(float[] button, String what) {
    if (pickerUp()) {   // a picker the previous step left (its failure is reported there)
      back();
      waitFor(() -> !pickerUp(), 3000);
      SystemClock.sleep(500);
    }
    clearLogQuiet();
    tapAt(center(button));
    boolean up = waitFor(this::pickerUp, 6000);
    check(up, what + ": the system document picker is up (" + focusedWindow() + ")");
    return up;
  }

  private byte[] readUri(String uri) {
    try (InputStream in = getTargetContext().getContentResolver().openInputStream(Uri.parse(uri))) {
      ByteArrayOutputStream out = new ByteArrayOutputStream();
      byte[] buf = new byte[65536];
      for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
      return out.toByteArray();
    } catch (IOException | RuntimeException e) {
      say("  (reading " + uri + ": " + e + ")");
      return null;
    }
  }

  private static String crc(byte[] b) {
    CRC32 c = new CRC32();
    c.update(b);
    return String.format(Locale.ROOT, "%08x", c.getValue());
  }

  private static byte[] pattern(int seed, int len) {
    byte[] b = new byte[len];
    for (int i = 0; i < len; ++i) b[i] = (byte) (((i * 131) + ((i >>> 8) * 7) + seed) ^ (i >>> 3));
    return b;
  }

  private String openedLine;   // the newest OPENED line (the rewrite step writes that document)

  private void openRoundTrip() throws Exception {
    if (!openPicker(OPEN, "open")) return;
    check(waitNode("neui test docs", true, 5000) != null, "open: the picker starts in the test provider's root (initial_dir)");
    boolean listed = pickDocument(SEED_BIN, "open");
    check(listed, "open: the picker lists '" + SEED_BIN + "'");
    if (!listed) { back(); waitLog("OPEN -> ", 3000); return; }
    String done = waitLog("OPEN -> ", 6000);
    check("OPEN -> 1".equals(done), "open: open_file returned 1 (" + done + ")");
    openedLine = log("OPENED ");
    String want = "OPENED 70001 " + crc(pattern(3, 70001)) + " ";
    check(openedLine != null && openedLine.startsWith(want),
          "open: the client read the document's bytes from the path, length and CRC equal (" + openedLine + ")");
    check(openedLine != null && openedLine.contains("content://" + DOCS + "/document/")
          && openedLine.endsWith("/" + SEED_BIN) && openedLine.contains("/cache/neui-docs/"),
          "open: document_uri() is the document's URI, the path a file named as the document in the cache");
    check(waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000), "open: the client's window has the focus again");
    SystemClock.sleep(500);
  }

  private void cancel() throws Exception {
    if (!openPicker(OPEN, "cancel")) return;
    waitNode(SEED_BIN, true, 5000);
    back();
    String done = waitLog("OPEN -> ", 5000);
    check("OPEN -> 0".equals(done), "cancel: Back in the picker - open_file returned 0 (" + done + ")");
    check(log("OPENED ") == null, "cancel: no path was delivered");
    waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000);
    SystemClock.sleep(500);
  }

  private void mimeFilter() throws Exception {
    if (!openPicker(OPEN_TXT, "filter")) return;
    AccessibilityNodeInfo txt = waitNode("notes.txt", true, 5000);
    check(txt != null && rowEnabled(txt), "filter '*.txt': the picker offers notes.txt");
    // The binary document does not pass text/plain: a tap on it picks nothing
    // (the picker shows it greyed, or not at all).
    AccessibilityNodeInfo bin = waitNode(SEED_BIN, true, 2000);
    if (bin != null) {
      SystemClock.sleep(500);
      tapNode(bin);
      SystemClock.sleep(1200);
    }
    check(pickerUp() && log("OPEN -> ") == null,
          "filter '*.txt' (text/plain): '" + SEED_BIN + "' cannot be picked (" + (bin == null ? "not listed" : "tapped, nothing picked") + ")");
    if (txt == null || !pickDocument("notes.txt", "filter")) { back(); waitLog("OPEN -> ", 3000); return; }
    String done = waitLog("OPEN -> ", 6000);
    String l = log("OPENED ");
    check("OPEN -> 1".equals(done) && l != null && l.startsWith("OPENED 11 "),
          "filter: notes.txt opened (" + l + ")");
    if (l != null) openedLine = l;   // the newest opened path: the rewrite step writes it back
    waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000);
    SystemClock.sleep(500);
  }

  // The picker's SAVE button with `name` in its name field.
  private boolean pressSave(String name, String what) {
    AccessibilityNodeInfo field = waitNode(name, true, 5000);
    check(field != null, what + ": the picker suggests the name '" + name + "' (save title, extension completed)");
    AccessibilityNodeInfo save = waitNode("Save", false, 5000);
    check(save != null, what + ": the picker's Save button is found");
    if (save == null) return false;
    tapNode(save);
    return true;
  }

  private void saveWriteBack() throws Exception {
    if (!openPicker(SAVE, "save")) return;
    waitNode("neui test docs", true, 5000);
    if (!pressSave("saved.bin", "save")) { back(); waitLog("SAVE -> ", 3000); return; }
    String done = waitLog("SAVE -> ", 6000);
    check("SAVE -> 1".equals(done), "save: save_file returned 1 (" + done + ")");
    String saved = log("SAVED ");
    check(saved != null && saved.contains(" 1 100000 " + crc(pattern(7, 100000))),
          "save: the client wrote 100000 bytes to the path (" + saved + ")");
    String[] w = saved != null ? saved.split(" ") : new String[0];
    String uri = w.length > 2 ? w[2] : "";
    check(uri.startsWith("content://" + DOCS + "/document/saved"), "save: document_uri() is the created document (" + uri + ")");
    // No commit: the write-back follows the client's fclose at the next loop turn.
    String env = waitLogMatching("ENV ", l -> l.contains("savestate=1"), 5000);
    check(env != null && (ints(env, 1)[0] & 4) != 0,
          "save: ENVIRONMENT_CHANGED with DOCUMENT, document_state() = WRITTEN, with no call (" + env + ")");
    byte[] b = readUri(uri);
    check(b != null && b.length == 100000 && crc(b).equals(crc(pattern(7, 100000))),
          "save: the document holds exactly the bytes the client wrote (read through the provider: "
          + (b == null ? "null" : b.length + " bytes " + crc(b)) + ")");
    waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000);
    SystemClock.sleep(500);
  }

  private void saveCommit() throws Exception {
    if (!openPicker(SAVE_C, "commit")) return;
    waitNode("neui test docs", true, 5000);
    if (!pressSave("committed.bin", "commit")) { back(); waitLog("SAVE -> ", 3000); return; }
    String done = waitLog("SAVE -> ", 6000);
    check("SAVE -> 1".equals(done), "commit: save_file returned 1 (" + done + ")");
    String c = log("COMMIT ");
    check("COMMIT 1 state=1".equals(c), "commit: commit_document() = 1, document_state() = WRITTEN at once (" + c + ")");
    String saved = log("SAVED ");
    String uri = saved != null && saved.split(" ").length > 2 ? saved.split(" ")[2] : "";
    byte[] b = readUri(uri);
    check(b != null && crc(b).equals(crc(pattern(7, 100000))), "commit: the document holds the bytes");
    SystemClock.sleep(1200);
    check(count(events(), "ENV ") == 0, "commit: the committed write is not copied a second time (no DOCUMENT event)");
    waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000);
  }

  private void rewriteOpened() throws Exception {
    if (openedLine == null) { check(false, "rewrite: no opened document to write back"); return; }
    String uri = openedLine.split(" ")[3];
    // The provider refuses mode "wt" this time (a FileNotFoundException, as
    // some do): the write-back falls back to "w".
    shell("am broadcast -n org.neui.tests.peer/org.neui.test.peer.PeerDocs$Reset --ez refuse_wt true --ez flags_only true");
    clearLog();
    tapAt(center(REWRITE));
    String r = waitLog("REWROTE ", 3000);
    check(r != null && r.contains(" 1 "), "rewrite: the client wrote a temporary file and renamed it onto the opened path (" + r + ")");
    String env = waitLogMatching("ENV ", l -> l.contains("docstate=1"), 5000);
    check(env != null, "rewrite: the opened path's write-back reached its document (" + env + ")");
    byte[] b = readUri(uri);
    check(b != null && b.length == 5000 && crc(b).equals(crc(pattern(9, 5000))),
          "rewrite: open, edit, save to the same path - the document holds the new bytes ("
          + (b == null ? "null" : b.length + " bytes") + ")");
    String nl = sh("logcat -d -v raw -s neui:W");
    check(nl.contains("refuses mode wt"), "rewrite: the provider refused \"wt\", the write-back used \"w\" (logged)");
    shell("am broadcast -n org.neui.tests.peer/org.neui.test.peer.PeerDocs$Reset --ez flags_only true");
    resetDocs();
  }

  // r+ / read / close changes nothing: no write-back, no provider write, no event.
  private void readWithoutWriting() throws Exception {
    clearLog();
    tapAt(center(READRW));
    String r = waitLog("READRW ", 3000);
    check("READRW 70001".equals(r), "read r+: the client opened the opened path \"r+b\", read it, closed it (" + r + ")");
    SystemClock.sleep(1500);
    String peer = sh("logcat -d -v raw -s neui-peer:I");
    check(count(events(), "ENV ") == 0 && !peer.contains("open " + SEED_BIN + " w"),
          "read r+: nothing is written back (no DOCUMENT event, the provider opened nothing for writing)");
  }

  // A real change to one path, then commit_document of another in the same
  // handler: the first is still written back at the next loop turn.
  private void writeThenCommitAnother() throws Exception {
    if (openedLine == null) { check(false, "write + commit: no opened document"); return; }
    String uri = openedLine.split(" ")[3];
    clearLog();
    tapAt(center(WRITEAB));
    String r = waitLog("WROTEAB ", 3000);
    check(r != null && r.startsWith("WROTEAB 1 1 "), "write + commit: the client wrote one path and committed another (" + r + ")");
    check(waitFor(() -> { byte[] b = readUri(uri); return b != null && crc(b).equals(crc(pattern(11, 3000))); }, 3000),
          "write + commit: the first path reached its document within 3 s, with no other event to wake the loop");
    String env = waitLogMatching("ENV ", l -> l.contains("docstate=1"), 2000);
    check(env != null, "write + commit: its DOCUMENT event (" + env + ")");
  }

  // A save callback that writes, fcloses and calls release_document at once,
  // before the host has heard of the close: the document still gets the bytes.
  private void saveThenRelease() throws Exception {
    if (!openPicker(SAVE_R, "save + release")) return;
    waitNode("neui test docs", true, 5000);
    if (!pressSave("released.bin", "save + release")) { back(); waitLog("SAVER -> ", 3000); return; }
    String done = waitLog("SAVER -> ", 6000);
    String r = log("RELEASED ");
    check("SAVER -> 1".equals(done) && r != null && r.startsWith("RELEASED 1 written=1 exists=0 linked=0 "),
          "save + release: release_document right after the fclose returned 1, the cache copy and the link went (" + r + ")");
    String uri = r != null ? r.substring(r.lastIndexOf(' ') + 1) : "";
    byte[] b = readUri(uri);
    check(b != null && b.length == 100000 && crc(b).equals(crc(pattern(7, 100000))),
          "save + release: the document holds the 100000 bytes (" + (b == null ? "null" : b.length + " bytes") + ")");
    waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000);
    SystemClock.sleep(500);
  }

  // The provider refuses every write: release returns 0 and keeps the link and
  // the file; with writes allowed again a release writes the kept bytes.
  private void saveThenReleaseFails() throws Exception {
    shell("am broadcast -n org.neui.tests.peer/org.neui.test.peer.PeerDocs$Reset --ez refuse_write true --ez flags_only true");
    try {
      if (!openPicker(SAVE_R, "failed release")) return;
      waitNode("neui test docs", true, 5000);
      if (!pressSave("released.bin", "failed release")) { back(); waitLog("SAVER -> ", 3000); return; }
      waitLog("SAVER -> ", 6000);
      String r = log("RELEASED ");
      check(r != null && r.startsWith("RELEASED 0 written=1 exists=1 linked=1 "),
            "failed release: release_document returned 0, the file and the link stay (" + r + ")");
      String uri = r != null ? r.substring(r.lastIndexOf(' ') + 1) : "";
      shell("am broadcast -n org.neui.tests.peer/org.neui.test.peer.PeerDocs$Reset --ez flags_only true");
      waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000);
      SystemClock.sleep(500);
      clearLog();
      tapAt(center(RELEASE));
      String rr = waitLog("RELEASE ", 3000);
      check("RELEASE 1 gone=1 uri=null again=-1".equals(rr), "failed release: a later release succeeds (" + rr + ")");
      byte[] b = readUri(uri);
      check(b != null && b.length == 100000 && crc(b).equals(crc(pattern(7, 100000))),
            "failed release: the kept bytes reached the document then (" + (b == null ? "null" : b.length + " bytes") + ")");
    } finally {
      shell("am broadcast -n org.neui.tests.peer/org.neui.test.peer.PeerDocs$Reset --ez flags_only true");
    }
  }

  private void releaseDocument() throws Exception {
    clearLog();
    tapAt(center(RELEASE));
    String r = waitLog("RELEASE ", 3000);
    check("RELEASE 1 gone=1 uri=null again=-1".equals(r),
          "release: the link, the cache copy and the URI go; a second release says -1 (" + r + ")");
  }

  private void recreateWhilePicking() throws Exception {
    if (!openPicker(OPEN, "recreate")) return;
    waitNode(SEED_BIN, true, 5000);   // listed before the recreation
    Activity before = currentActivity();
    runOnMainSync(before::recreate);
    SystemClock.sleep(1500);
    check(pickerUp(), "recreate: the picker stays up while the client's Activity is recreated under it");
    if (!pickDocument(SEED_BIN, "recreate")) {
      check(false, "recreate: the document is listed");
      back();
      waitLog("OPEN -> ", 3000);
      return;
    }
    String done = waitLog("OPEN -> ", 8000);
    String l = log("OPENED ");
    check("OPEN -> 1".equals(done) && l != null && l.startsWith("OPENED 70001 " + crc(pattern(3, 70001))),
          "recreate: the pick reaches the recreated instance, open_file returns the document (" + done + ", " + l + ")");
    check(waitFor(() -> currentActivity() != null && currentActivity() != before, 3000), "recreate: a new instance");
    activity = currentActivity();
    waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000);
    SystemClock.sleep(800);
  }

  // NEUI_FD_MULTISELECT: the picker's selection mode (a long press selects, a tap
  // adds, "Select" confirms) - two documents, two callbacks, two paths.
  private void openMultiple() throws Exception {
    if (!openPicker(OPEN_MULTI, "multiple")) return;
    AccessibilityNodeInfo bin = waitNode(SEED_BIN, true, 5000);
    if (bin == null) { check(false, "multiple: the documents are listed"); back(); waitLog("OPEN -> ", 3000); return; }
    SystemClock.sleep(700);
    bin = node(SEED_BIN, true);
    Rect r = new Rect();
    bin.getBoundsInScreen(r);
    long t0 = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, r.exactCenterX(), r.exactCenterY(), t0, t0);
    SystemClock.sleep(900);
    touch(MotionEvent.ACTION_UP, r.exactCenterX(), r.exactCenterY(), t0, SystemClock.uptimeMillis());
    check(waitNode("1 selected", true, 3000) != null, "multiple: a long press selects the first document");
    AccessibilityNodeInfo txt = waitNode("notes.txt", true, 3000);
    if (txt != null) tapNode(txt);
    check(waitNode("2 selected", true, 3000) != null, "multiple: a tap adds the second");
    // Case-blind: below API 30 the action's all-caps transformation reaches
    // accessibility ("SELECT").
    AccessibilityNodeInfo sel = waitNode("Select", false, 3000);
    check(sel != null, "multiple: the picker's Select button is found");
    if (sel == null) { back(); back(); waitLog("OPEN -> ", 3000); return; }
    tapNode(sel);
    String done = waitLog("OPEN -> ", 6000);
    List<String> ev = events();
    check("OPEN -> 2".equals(done), "multiple: open_file returned 2 (" + done + ")");
    check(count(ev, "OPENED 70001 " + crc(pattern(3, 70001))) == 1 && count(ev, "OPENED 11 ") == 1,
          "multiple: one callback per document, each path with that document's bytes");
    waitFor(() -> focusedWindow().contains("NeuiActivity"), 3000);
    SystemClock.sleep(500);
  }

  // ---- Drag and drop ----------------------------------------------------------------------

  // The composited screen (UiAutomation): what the user sees, the window over
  // the SurfaceView included - the view tree alone said "shown" while the
  // first version's preview never reached the screen.
  private android.graphics.Bitmap screen() {
    return getUiAutomation().takeScreenshot();
  }

  // The mean brightness of a 9 x 9 px patch at `p` (screen px).
  private static int brightness(android.graphics.Bitmap b, float[] p) {
    if (b == null) return -1;
    int sum = 0, n = 0;
    for (int dy = -4; dy <= 4; ++dy)
      for (int dx = -4; dx <= 4; ++dx) {
        int x = Math.round(p[0]) + dx, y = Math.round(p[1]) + dy;
        if (x < 0 || y < 0 || x >= b.getWidth() || y >= b.getHeight()) continue;
        int c = b.getPixel(x, y);
        sum += (((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255)) / 3;
        ++n;
      }
    return n > 0 ? sum / n : -1;
  }

  // A finger from `a` to `b` in `steps` moves, `ms` apart; `up` = release at b.
  private long dragTouch(float[] a, float[] b, int steps, int ms, boolean up) {
    long t0 = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, a[0], a[1], t0, t0);
    long t = t0;
    for (int i = 1; i <= steps; ++i) {
      SystemClock.sleep(ms);
      t = SystemClock.uptimeMillis();
      touch(MotionEvent.ACTION_MOVE, a[0] + (b[0] - a[0]) * i / steps, a[1] + (b[1] - a[1]) * i / steps, t0, t);
    }
    if (up) touch(MotionEvent.ACTION_UP, b[0], b[1], t0, t + 20);
    return t0;
  }

  private void inAppDrag() throws Exception {
    clearLog();
    float[] a = center(chip(0)), b = center(TARGET);
    long t0 = dragTouch(a, b, 12, 25, false);
    check(waitLog("DRAG start 0", 2000) != null, "drag: the client's begin_drag started past 5 px");
    // The preview (the client's: white, 40 x 24 dp, centred on the pointer)
    // on the screen at the pointer, over the dark target pane - and following
    // the pointer to a point 40 dp right and down.
    SystemClock.sleep(400);
    android.graphics.Bitmap s1 = screen();
    float[] c = toScreen(TARGET[0] + TARGET[2] / 2f + 40, TARGET[1] + TARGET[3] / 2f + 40);
    int atB = brightness(s1, b), atC = brightness(s1, c);
    check(atB > 170 && atC >= 0 && atC < 100,
          "drag: the preview is on the screen at the pointer (brightness " + atB + " there, " + atC + " beside it)");
    for (int i = 1; i <= 4; ++i) {
      SystemClock.sleep(25);
      touch(MotionEvent.ACTION_MOVE, b[0] + (c[0] - b[0]) * i / 4, b[1] + (c[1] - b[1]) * i / 4, t0, SystemClock.uptimeMillis());
    }
    SystemClock.sleep(400);
    android.graphics.Bitmap s2 = screen();
    int atB2 = brightness(s2, b), atC2 = brightness(s2, c);
    check(atC2 > 170 && atB2 >= 0 && atB2 < 100,
          "drag: the preview followed the pointer (" + atC2 + " at the new point, " + atB2 + " at the old)");
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_UP, c[0], c[1], t0, t);
    String r = waitLog("DRAG -> ", 3000);
    check("DRAG -> 1".equals(r), "drag: begin_drag returned COPY (" + r + ")");
    List<String> ev = events();
    check(order(ev, "DRAG start 0", "DND ENTER target", "DND MOVE target", "DND DROP target", "DROP text=chip one", "DRAG -> 1"),
          "drag: ENTER, MOVE, DROP on the target in that order, the payload's text in the drop");
    String drop = first(ev, "DND DROP target");
    check(drop != null && fmtsOf(drop).contains("text/plain;charset=utf-8") && fmtsOf(drop).contains("application/x-neui-chip")
          && fmtsOf(drop).size() == 2, "drag: the drop offers the item's formats (" + drop + ")");
    check(drop != null && drop.contains(" sugg=1 "), "drag: suggested COPY (no modifier)");
    check(count(ev, "DND LEAVE target") == 0, "drag: no LEAVE on a drop");
    check(count(afterLine(ev, "DRAG start 0"), "EV UP source") == 0,
          "drag: the source gets no MOUSE_BUTTON_UP (the release went to the drag, as on the desktop)");
    SystemClock.sleep(500);
    int gone = brightness(screen(), c);
    check(gone >= 0 && gone < 100, "drag: the preview is gone from the screen after the drop (" + gone + ")");
    SystemClock.sleep(400);
  }

  // ---- Nested loops from the target's handlers (the client's Mode button) ------

  private Rect windowFrame(String title) {
    java.util.regex.Matcher m = java.util.regex.Pattern
        .compile(" (?:mF|f)rame=\\[(-?\\d+),(-?\\d+)\\]\\[(-?\\d+),(-?\\d+)\\]").matcher(windowBlock(title));
    if (!m.find()) return null;
    return new Rect(Integer.parseInt(m.group(1)), Integer.parseInt(m.group(2)),
                    Integer.parseInt(m.group(3)), Integer.parseInt(m.group(4)));
  }

  private Rect waitWindow(String title, long ms) {
    final Rect[] r = { null };
    waitFor(() -> (r[0] = windowFrame(title)) != null, ms);
    return r[0];
  }

  private boolean setMode(int want) throws Exception {
    for (int k = 0; k < 4; ++k) {
      clearLog();
      tapAt(center(MODE));
      String m = waitLog("MODE ", 2000);
      if (("MODE " + want).equals(m)) { SystemClock.sleep(300); return true; }
      SystemClock.sleep(300);
    }
    return false;
  }

  // The dialog's window is up, focused and on screen, its enter animation
  // over: a tap during the animation is the window manager's to drop.
  private Rect dialogReady() {
    Rect fr = waitWindow("neui-dd", 4000);
    if (fr == null) return null;
    waitFor(() -> focusedWindow().contains("neui-dd"), 3000);
    waitFor(() -> { String b = windowBlock("neui-dd"); return b.contains("isOnScreen=true") && b.contains("isVisible=true"); }, 3000);
    SystemClock.sleep(700);
    return windowFrame("neui-dd");
  }

  // The dialog's OK (10, 10, 100 x 44 dp in a window with no band).
  private float[] dialogOk(Rect fr) {
    return new float[] { fr.left + 60 * density, fr.top + 32 * density };
  }

  private void nestedLoopsFromDrop() throws Exception {
    // 1. A modal dialog opened from the DROP handler takes its first tap.
    check(setMode(1), "nested: mode 1 (a modal dialog from DROP)");
    clearLog();
    dragTouch(center(chip(0)), center(TARGET), 10, 25, true);
    Rect fr = dialogReady();
    check(fr != null && waitLog("DLG open drop", 2000) != null, "drop + modal: the DROP handler opened a modal dialog");
    if (fr != null) {
      tapAt(dialogOk(fr));
      check(waitLog("DLG returned", 2000) != null, "drop + modal: the dialog's OK works on the first tap");
      check("DRAG -> 1".equals(waitLog("DRAG -> ", 3000)), "drop + modal: the drop's result comes after (COPY)");
      check(order(events(), "DND DROP target", "DLG open drop", "DLG returned", "DRAG -> 1"),
            "drop + modal: DROP, the dialog, its end, begin_drag returns");
    }
    if (!waitFor(() -> windowFrame("neui-dd") == null, 3000)) {
      check(false, "drop + modal: the dialog is gone");
      back();
      waitFor(() -> windowFrame("neui-dd") == null, 3000);
    }
    SystemClock.sleep(500);
    // 1b. The same dialog closed by Back: Back reaches the dialog, not a drag.
    clearLog();
    dragTouch(center(chip(1)), center(TARGET), 10, 25, true);
    check(waitLog("DLG open drop", 4000) != null, "drop + modal: a second drop opens the dialog again");
    fr = dialogReady();
    if (fr != null) {
      back();
      check(waitLog("DLG returned", 3000) != null, "drop + modal: Back closes the dialog");
      check("DRAG -> 1".equals(waitLog("DRAG -> ", 3000)), "drop + modal: the drop still counts (Back was the dialog's)");
    } else {
      check(false, "drop + modal: the dialog opens a second time");
    }
    waitFor(() -> windowFrame("neui-dd") == null, 3000);
    SystemClock.sleep(500);
    // 2. A nested loop inside ENTER ends the drag: LEAVE after it, NONE.
    check(setMode(2), "nested: mode 2 (a modal dialog from ENTER)");
    clearLog();
    float[] b = center(TARGET);
    long t0 = dragTouch(center(chip(0)), b, 10, 25, false);
    check(waitLog("DLG open enter", 4000) != null, "enter + modal: the ENTER handler opened a modal dialog");
    touch(MotionEvent.ACTION_UP, b[0], b[1], t0, SystemClock.uptimeMillis());   // the finger lifts meanwhile
    fr = dialogReady();
    if (fr != null) {
      tapAt(dialogOk(fr));
      check(waitLog("DLG returned", 2000) != null, "enter + modal: the dialog's OK works on the first tap");
    }
    String r = waitLog("DRAG -> ", 3000);
    List<String> ev = events();
    check("DRAG -> 0".equals(r) && count(ev, "DND DROP") == 0, "enter + modal: the drag ended, NONE, no drop (" + r + ")");
    check(order(ev, "DLG open enter", "DLG returned", "DND LEAVE target", "DRAG -> 0"),
          "enter + modal: the target hears LEAVE when its handler returns");
    waitFor(() -> windowFrame("neui-dd") == null, 3000);
    SystemClock.sleep(500);
    // 3. popup_menu from the DROP handler, on the source's frame: its first tap picks.
    check(setMode(3), "nested: mode 3 (popup_menu from DROP)");
    clearLog();
    dragTouch(center(chip(2)), b, 10, 25, true);
    SystemClock.sleep(700);
    tapAt(toScreen(TARGET[0] + 60, TARGET[1] + 40 + 4 + 11));
    String pr = waitLog("POPUP ", 3000);
    check("POPUP 1".equals(pr), "drop + popup_menu: the first tap picks 'One' (" + pr + ")");
    check("DRAG -> 1".equals(waitLog("DRAG -> ", 3000)), "drop + popup_menu: the drop's result after it");
    SystemClock.sleep(500);
    // 4. A modal dialog opened by a timer in the middle of a drag (outside any
    //    DnD dispatch): the drag ends, the target hears LEAVE at once, the
    //    dialog takes its taps.
    check(setMode(4), "nested: mode 4 (a modal dialog from a timer mid-drag)");
    clearLog();
    t0 = dragTouch(center(chip(1)), b, 10, 25, false);
    check(waitLog("DLG open timer", 3000) != null, "timer + modal: the timer opened a modal dialog during the drag");
    // The finger is still down. A drag still owning the pointer would take
    // Back for itself (it cancels a drag) and leave the dialog open; ended,
    // the drag leaves Back to the dialog, which closes.
    touch(MotionEvent.ACTION_MOVE, b[0] + 5, b[1] + 5, t0, SystemClock.uptimeMillis());
    fr = dialogReady();
    back();
    check(waitLog("DLG returned", 3000) != null,
          "timer + modal: with the finger still down, Back reaches the dialog (the drag ended as its loop began)");
    touch(MotionEvent.ACTION_UP, b[0], b[1], t0, SystemClock.uptimeMillis());   // the finger lifts
    if (log("DLG returned") == null) { back(); waitLog("DLG returned", 3000); }   // clean up a failure
    r = waitLog("DRAG -> ", 3000);
    ev = events();
    check("DRAG -> 0".equals(r) && count(ev, "DND DROP") == 0, "timer + modal: the drag ended, NONE, no drop (" + r + ")");
    // "DLG open" is logged before show(); show() enters the nested loop, which
    // ends the drag first: LEAVE comes between the two, before the dialog closes.
    check(order(ev, "DND ENTER target", "DLG open timer", "DND LEAVE target", "DLG returned", "DRAG -> 0"),
          "timer + modal: ENTER, the dialog, LEAVE, the dialog's end, NONE");
    waitFor(() -> windowFrame("neui-dd") == null, 3000);
    SystemClock.sleep(500);
    check(setMode(0), "nested: back to mode 0");
  }

  private void dragOutAndCancel() throws Exception {
    // Into the target and out again, released outside: LEAVE, NONE.
    clearLog();
    float[] a = center(chip(1)), b = center(TARGET);
    float[] out = toScreen(185, 300);
    long t0 = dragTouch(a, b, 10, 25, false);
    long t = SystemClock.uptimeMillis();
    for (int i = 1; i <= 6; ++i) {
      SystemClock.sleep(25);
      t = SystemClock.uptimeMillis();
      touch(MotionEvent.ACTION_MOVE, b[0] + (out[0] - b[0]) * i / 6, b[1] + (out[1] - b[1]) * i / 6, t0, t);
    }
    touch(MotionEvent.ACTION_UP, out[0], out[1], t0, t + 20);
    String r = waitLog("DRAG -> ", 3000);
    List<String> ev = events();
    check(order(ev, "DND ENTER target", "DND LEAVE target"), "drag out: ENTER then LEAVE on the target");
    check(count(ev, "DND DROP target") == 0, "drag out: no drop on the target");
    check(r != null && !r.equals("DRAG -> 1") && !r.equals("DRAG -> 2"), "drag out: begin_drag returned no action on the target (" + r + ")");
    SystemClock.sleep(400);
    // Cancelled over the target (ACTION_CANCEL): LEAVE, NONE.
    clearLog();
    t0 = dragTouch(center(chip(2)), b, 10, 25, false);
    waitLog("DND MOVE target", 2000);
    touch(MotionEvent.ACTION_CANCEL, b[0], b[1], t0, SystemClock.uptimeMillis());
    r = waitLog("DRAG -> ", 3000);
    ev = events();
    check("DRAG -> 0".equals(r), "cancel: begin_drag returned NONE (" + r + ")");
    check(order(ev, "DND ENTER target", "DND LEAVE target") && count(ev, "DND DROP") == 0,
          "cancel: LEAVE on the target, no drop");
    SystemClock.sleep(400);
    // Escape on a hardware keyboard cancels it; the finger's release after
    // that is the end of a stream nobody owns any more (no click, no drag).
    clearLog();
    t0 = dragTouch(center(chip(0)), b, 10, 25, false);
    waitLog("DND MOVE target", 2000);
    long tk = SystemClock.uptimeMillis();
    inject(new KeyEvent(tk, tk, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_ESCAPE, 0));
    inject(new KeyEvent(tk, tk + 30, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_ESCAPE, 0));
    r = waitLog("DRAG -> ", 3000);
    touch(MotionEvent.ACTION_UP, b[0], b[1], t0, SystemClock.uptimeMillis());
    SystemClock.sleep(500);
    ev = events();
    check("DRAG -> 0".equals(r), "escape: begin_drag returned NONE (" + r + ")");
    check(order(ev, "DND ENTER target", "DND LEAVE target") && count(ev, "DND DROP") == 0
          && count(afterLine(ev, "DRAG -> "), "EV ") == 0,
          "escape: LEAVE, no drop, and the finger's later release reaches no widget");
    SystemClock.sleep(400);
  }

  private void mouseDrag() throws Exception {
    clearLog();
    float[] a = center(chip(0)), b = center(TARGET);
    long t0 = SystemClock.uptimeMillis();
    int shift = KeyEvent.META_SHIFT_ON | KeyEvent.META_SHIFT_LEFT_ON;
    mouseEvent(MotionEvent.ACTION_DOWN, a[0], a[1], MotionEvent.BUTTON_PRIMARY, 0, t0, t0);
    long t = t0;
    for (int i = 1; i <= 10; ++i) {
      SystemClock.sleep(25);
      t = SystemClock.uptimeMillis();
      mouseEvent(MotionEvent.ACTION_MOVE, a[0] + (b[0] - a[0]) * i / 10, a[1] + (b[1] - a[1]) * i / 10,
                 MotionEvent.BUTTON_PRIMARY, i > 6 ? shift : 0, t0, t);
    }
    mouseEvent(MotionEvent.ACTION_UP, b[0], b[1], 0, shift, t0, t + 20);
    String r = waitLog("DRAG -> ", 3000);
    List<String> ev = events();
    check("DRAG -> 2".equals(r), "mouse: a mouse drag with Shift held at the drop returned MOVE (" + r + ")");
    check(order(ev, "DRAG start 0", "DND ENTER target", "DND DROP target", "DROP text=chip one"),
          "mouse: ENTER and DROP on the target");
    String drop = first(ev, "DND DROP target");
    check(drop != null && drop.contains(" sugg=2 "), "mouse: Shift suggests MOVE (" + drop + ")");
    check(count(afterLine(ev, "DRAG -> "), "EV UP source") == 0 && count(afterLine(ev, "DRAG -> "), "EV CLICK") == 0,
          "mouse: the release after the drag is no second release or click");
    SystemClock.sleep(400);
    // The pointer is the desktop path again: a plain click on Keep clicks.
    clearLog();
    float[] k = center(KEEP);
    t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_DOWN, k[0], k[1], MotionEvent.BUTTON_PRIMARY, 0, t, t);
    mouseEvent(MotionEvent.ACTION_UP, k[0], k[1], 0, 0, t, t + 40);
    check(waitLog("KEEP 1", 2000) != null, "mouse: a click after the drag works as before");
    SystemClock.sleep(600);   // not a double click
    t = SystemClock.uptimeMillis();
    mouseEvent(MotionEvent.ACTION_DOWN, k[0], k[1], MotionEvent.BUTTON_PRIMARY, 0, t, t);
    mouseEvent(MotionEvent.ACTION_UP, k[0], k[1], 0, 0, t, t + 40);
    waitLog("KEEP 0", 2000);
  }

  private void longPressStillRight() throws Exception {
    clearLog();
    float[] p = center(TARGET);
    long t0 = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, p[0], p[1], t0, t0);
    SystemClock.sleep(800);
    touch(MotionEvent.ACTION_UP, p[0], p[1], t0, SystemClock.uptimeMillis());
    SystemClock.sleep(500);
    List<String> ev = events();
    check(order(ev, "EV RDOWN target", "EV RUP target"), "long press: still RBUTTON_DOWN / UP (" + ev + ")");
    check(count(ev, "DRAG start") == 0 && count(ev, "DND ") == 0, "long press: no drag");
    // A long press on a chip, then moving: the press became the right click, no drag.
    clearLog();
    float[] c = center(chip(1));
    t0 = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, c[0], c[1], t0, t0);
    SystemClock.sleep(800);
    long t = SystemClock.uptimeMillis();
    for (int i = 1; i <= 6; ++i) touch(MotionEvent.ACTION_MOVE, c[0] + i * 10, c[1] + i * 20, t0, t + i * 20);
    touch(MotionEvent.ACTION_UP, c[0] + 60, c[1] + 120, t0, t + 160);
    SystemClock.sleep(500);
    ev = events();
    check(count(ev, "EV RDOWN source") == 1 && count(ev, "DRAG start") == 0,
          "long press on a chip: the right click, and the moves after it start no drag (" + ev + ")");
  }

  private void externalDrop() throws Exception {
    resetDocs();
    // The other app's drag source is an overlay window (see PeerDragActivity):
    // allowed through appops for the run, put back afterwards.
    String opWas = sh("appops get " + PEER + " SYSTEM_ALERT_WINDOW").trim();
    shell("appops set " + PEER + " SYSTEM_ALERT_WINDOW allow");
    try {
      externalDropWithOverlay();
    } finally {
      Intent rm = new Intent().setClassName(PEER, "org.neui.test.peer.PeerDragActivity")
          .putExtra("remove", true).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
      getContext().startActivity(rm);
      SystemClock.sleep(800);
      // Back to what it was (instrument_run.sh restores it too, for a crash).
      String mode = "default";
      java.util.regex.Matcher m = java.util.regex.Pattern.compile("SYSTEM_ALERT_WINDOW: *([a-z_]+)").matcher(opWas);
      if (m.find()) mode = m.group(1);
      shell("appops set " + PEER + " SYSTEM_ALERT_WINDOW " + mode);
      say("appops SYSTEM_ALERT_WINDOW of the peer: was '" + opWas + "', now '"
          + sh("appops get " + PEER + " SYSTEM_ALERT_WINDOW").trim() + "'");
      shell("am force-stop " + PEER);
      waitFor(() -> focusedWindow().contains("NeuiActivity"), 5000);
      SystemClock.sleep(800);
    }
  }

  private void externalDropWithOverlay() throws Exception {
    clearLog();
    Intent i = new Intent().setClassName(PEER, "org.neui.test.peer.PeerDragActivity");
    i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
    getContext().startActivity(i);
    boolean up = waitFor(() -> sh("logcat -d -s neui-peer:I").contains("drag source up")
                               && windowBlock("neui-peer-overlay").contains("isOnScreen=true"), 6000);
    check(up, "external: the other app's drag source (an overlay window) is up");
    if (!up) return;
    check(waitFor(() -> focusedWindow().contains("NeuiActivity"), 4000),
          "external: the client is the focused app under it (" + focusedWindow() + ")");
    SystemClock.sleep(800);
    int h = displayHeight();
    float[] a = { displayWidth() / 2f, h / 6f };
    float[] b = center(TARGET);
    check(b[1] > h / 3f + 20, "external: the client's target pane is below the source window");
    long t0 = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, a[0], a[1], t0, t0);
    SystemClock.sleep(50);
    touch(MotionEvent.ACTION_MOVE, a[0], a[1] + 30, t0, SystemClock.uptimeMillis());   // starts its drag
    boolean started = waitFor(() -> sh("logcat -d -s neui-peer:I").contains("drag started true"), 3000);
    check(started, "external: the other app started a global drag");
    long t = t0;
    for (int k = 1; k <= 20; ++k) {
      SystemClock.sleep(30);
      t = SystemClock.uptimeMillis();
      touch(MotionEvent.ACTION_MOVE, a[0] + (b[0] - a[0]) * k / 20, a[1] + (b[1] - a[1]) * k / 20, t0, t);
    }
    SystemClock.sleep(300);
    touch(MotionEvent.ACTION_MOVE, b[0] + 2, b[1] + 2, t0, SystemClock.uptimeMillis());
    SystemClock.sleep(300);
    touch(MotionEvent.ACTION_UP, b[0] + 2, b[1] + 2, t0, SystemClock.uptimeMillis());
    String drop = waitLog("DROP text=", 6000);
    List<String> ev = events();
    check(order(ev, "DND ENTER target", "DND MOVE target", "DND DROP target"), "external: ENTER, MOVE, DROP on the target");
    String enter = first(ev, "DND ENTER target");
    check(enter != null && fmtsOf(enter).contains("text/plain;charset=utf-8") && fmtsOf(enter).contains("text/uri-list")
          && fmtsOf(enter).contains("application/octet-stream") && fmtsOf(enter).size() == 3,
          "external: the drag offers its ClipDescription's types as neui formats (" + enter + ")");
    String c5 = crc(pattern(5, 4097));
    check(drop != null && drop.startsWith("DROP text=peer text files=1 file 4097 " + c5 + " " + SEED_DROP),
          "external: the drop has the text, and the other app's document - one no picker ever granted - copied "
          + "into the cache under its name with the same bytes (" + drop + ")");
    check(drop != null && drop.contains("octet 4097 " + c5), "external: the document's bytes also under its own type");
  }

  // The formats of a DND line ("... fmts=a,b,c").
  private static List<String> fmtsOf(String line) {
    int i = line.indexOf("fmts=");
    List<String> out = new ArrayList<>();
    if (i < 0) return out;
    for (String f : line.substring(i + 5).trim().split(",")) if (!f.isEmpty()) out.add(f);
    return out;
  }

  // ---- Idle CPU ------------------------------------------------------------------------------

  private void idleCpu() {
    SystemClock.sleep(1500);
    long[] a = neuiTicks();
    SystemClock.sleep(5000);
    long[] b = neuiTicks();
    say("idle: neui thread " + (b[0] - a[0]) + " ticks, RenderThreads " + (b[1] - a[1]) + " in 5 s");
    check(a[2] == 1 && b[0] - a[0] <= 1 && b[1] - a[1] <= 1, "idle: the neui thread and RenderThread sleep after all of it");
  }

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
        long ticks = Long.parseLong(f[11]) + Long.parseLong(f[12]);
        if (comm.equals("neui")) { neui += ticks; ++nNeui; }
        else if (comm.equals("RenderThread")) { render += ticks; ++nRender; }
      } catch (IOException | RuntimeException e) { /* the thread ended */ }
    }
    return new long[] { neui, render, nNeui, nRender };
  }

  // ---- Injection ------------------------------------------------------------------------------

  private float[] center(float[] r) {
    return toScreen(r[0] + r[2] / 2f, r[1] + r[3] / 2f);
  }

  private float[] toScreen(float dpx, float dpy) {
    int[] loc = new int[2];
    SurfaceView sv = surfaceView(currentActivity());
    if (sv != null) sv.getLocationOnScreen(loc);
    return new float[] { loc[0] + (dpx + clientX) * density, loc[1] + (dpy + clientY) * density };
  }

  private boolean inject(android.view.InputEvent e) {
    boolean ok = getUiAutomation().injectInputEvent(e, true);
    if (!ok) say("  (injection refused: " + e + ")");
    return ok;
  }

  private void touch(int action, float x, float y, long down, long t) {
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
    inject(e);
    e.recycle();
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

  private void tapAt(float[] p) {
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, p[0], p[1], t, t);
    touch(MotionEvent.ACTION_UP, p[0], p[1], t, t + 60);
  }

  private void back() {
    getUiAutomation().performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK);
  }

  private int displayWidth() { return currentActivity().getResources().getDisplayMetrics().widthPixels; }
  private int displayHeight() { return currentActivity().getResources().getDisplayMetrics().heightPixels; }

  // ---- Android's own state ----------------------------------------------------------------------

  private Activity currentActivity() {
    try {
      Class<?> c = Class.forName("org.neui.NeuiBridge", true, activity.getClassLoader());
      java.lang.reflect.Field f = c.getDeclaredField("activity");
      f.setAccessible(true);
      Activity a = (Activity) f.get(null);
      return a != null ? a : activity;
    } catch (ReflectiveOperationException e) {
      return activity;
    }
  }

  private static SurfaceView findSurface(View v) {
    if (v instanceof SurfaceView) return (SurfaceView) v;
    if (v instanceof ViewGroup) {
      ViewGroup g = (ViewGroup) v;
      for (int i = 0; i < g.getChildCount(); ++i) {
        SurfaceView s = findSurface(g.getChildAt(i));
        if (s != null) return s;
      }
    }
    return null;
  }

  private static SurfaceView surfaceView(Activity a) {
    return a != null ? findSurface(a.getWindow().getDecorView()) : null;
  }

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

  private String focusedWindow() {
    try {
      for (String l : shell("dumpsys window").split("\n")) {
        String t = l.trim();
        if (t.startsWith("mCurrentFocus=")) return t;
      }
    } catch (Exception e) { /* none */ }
    return "";
  }

  // ---- The client's log -------------------------------------------------------------------------

  private void clearLog() throws Exception {
    shell("logcat -c");
  }

  private void clearLogQuiet() {
    try { clearLog(); } catch (Exception e) { /* next read shows it */ }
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
    String last = null;
    for (String l : events()) if (l.startsWith(prefix)) last = l;
    return last;
  }

  private static String first(List<String> ev, String prefix) {
    for (String l : ev) if (l.startsWith(prefix)) return l;
    return null;
  }

  private static List<String> afterLine(List<String> ev, String prefix) {
    List<String> out = new ArrayList<>();
    boolean seen = false;
    for (String l : ev) {
      if (seen) out.add(l);
      else if (l.startsWith(prefix)) seen = true;
    }
    return out;
  }

  interface LinePred { boolean ok(String l); }

  private String waitLogMatching(String prefix, LinePred p, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    while (SystemClock.uptimeMillis() < end) {
      for (String l : events()) if (l.startsWith(prefix) && p.ok(l)) return l;
      SystemClock.sleep(100);
    }
    say("  (timed out waiting for \"" + prefix + "...\"; got " + events() + ")");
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

  // The integers of a log line from word `from` on (key=value words give their value).
  private static int[] ints(String line, int from) {
    if (line == null) return null;
    String[] w = line.trim().split(" +");
    ArrayList<Integer> out = new ArrayList<>();
    for (int i = from; i < w.length; ++i) {
      String s = w[i];
      int eq = s.indexOf('=');
      if (eq >= 0) s = s.substring(eq + 1);
      try { out.add((int) Long.parseLong(s)); } catch (NumberFormatException e) { /* a name */ }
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

  private String sh(String cmd) {
    try { return shell(cmd); } catch (Exception e) { return ""; }
  }

  private static MotionEvent cancelEvent(long t) {
    MotionEvent.PointerProperties[] pp = { new MotionEvent.PointerProperties() };
    pp[0].id = 0;
    pp[0].toolType = MotionEvent.TOOL_TYPE_FINGER;
    MotionEvent.PointerCoords[] pc = { new MotionEvent.PointerCoords() };
    return MotionEvent.obtain(t, t, MotionEvent.ACTION_CANCEL, 1, pp, pc, 0, 0, 1f, 1f, 0, 0,
                              InputDevice.SOURCE_TOUCHSCREEN, 0);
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
