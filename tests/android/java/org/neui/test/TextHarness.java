package org.neui.test;

import android.app.Activity;
import android.app.Instrumentation;
import android.app.UiAutomation;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.graphics.Rect;
import android.os.Build;
import android.os.Bundle;
import android.os.Debug;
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
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * The Android text-input harness (plans/android-host.md, Stage 5): runs in the
 * process of the test-only client tests/android/text_client.cpp and asks
 * Android, not neui, where the claim is about Android.
 *
 * The input method is ScriptIme (in this APK, its own process): a real IME the
 * system binds to neui's InputConnection, driven by broadcast, which logs what
 * the editor tells it (tag neui-ime: the EditorInfo at each start / restart,
 * selection updates, its window shown / hidden) and what its reads see. The
 * harness selects it for the run and puts the previous input method back
 * afterwards (instrument_run.sh does too, should this process crash). Whether
 * the keyboard is up is asked of the window's insets (ime() visible, API 30+)
 * and of `dumpsys input_method`; clipboard contents of ClipboardManager -
 * from this process (the app's own uid) and from the IME's process (another
 * app; an input method may read the clipboard while it serves a field).
 *
 * The client logs (tag neui-ev) each text field's text whenever it changes,
 * the focus, keys, insets and its clipboard reads; the platform layer logs
 * its IME bookkeeping (tag neui, with NEUI_ANDROID_IME_LOG=1).
 */
public final class TextHarness extends Instrumentation {
  static final String TAG = "neui-harness";
  static final String PKG = "org.neui.tests.text_client";
  static final String IME_PKG = "org.neui.tests.text_harness";
  static final String IME_ID = IME_PKG + "/org.neui.test.ScriptIme";

  // The client's layout (text_client.cpp), dp below the client origin.
  static final float[] IN     = { 10, 10, 300, 40 };
  static final float[] ML     = { 10, 60, 300, 110 };
  static final float[] BTN    = { 10, 180, 140, 40 };
  static final float[] DLGBTN = { 160, 180, 150, 40 };
  static final float[] RO     = { 10, 230, 300, 40 };
  static final float[] GRID   = { 10, 280, 300, 150 };
  static final float[] LOW    = { 10, 720, 300, 40 };
  // In the dialog (no menubar: its client origin is the window's top).
  static final float[] DIN    = { 10, 10, 280, 40 };
  static final float[] DOK    = { 10, 60, 100, 40 };

  // InputType / EditorInfo values the client's fields must announce.
  static final int TYPE_SINGLE = 0x80001, TYPE_MULTI = 0xA0001;
  static final int OPTS_SINGLE = 0x12000006, OPTS_MULTI = 0x52000000;

  private final StringBuilder report = new StringBuilder();
  private int failures;
  private Activity activity;
  private float density;
  private int clientX, clientY;
  private int imeSeq;

  private void say(String s) {
    Log.i(TAG, s);
    report.append(s).append('\n');
  }

  private void check(boolean ok, String what) {
    if (!ok) ++failures;
    say((ok ? "ok:   " : "FAIL: ") + what);
  }

  private Bundle args;

  @Override public void onCreate(Bundle arguments) {
    super.onCreate(arguments);
    args = arguments;
    start();
  }

  interface Step { void run() throws Exception; }

  // `-e only name,name`: only those steps (for diagnosis); all by default.
  private void step(String name, Step s) throws Exception {
    String only = args != null ? args.getString("only") : null;
    if (only != null && !("," + only + ",").contains("," + name + ",")) return;
    say("-- " + name);
    s.run();
  }

  @Override public void onStart() {
    super.onStart();
    String accel = null, user = null, imeWas = null, imeEnabled = null;
    try {
      accel = shell("settings get system accelerometer_rotation").trim();
      user = shell("settings get system user_rotation").trim();
      imeWas = shell("settings get secure default_input_method").trim();
      imeEnabled = shell("settings get secure enabled_input_methods").trim();
      say("snapshot: accelerometer_rotation=" + accel + " user_rotation=" + user + " ime=" + imeWas);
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
        shell("cmd statusbar collapse");
        if (imeWas != null && !imeWas.isEmpty() && !imeWas.equals("null")) shell("ime set " + imeWas);
        shell("ime disable " + IME_ID);
        if (imeEnabled != null && !imeEnabled.isEmpty() && !imeEnabled.equals("null"))
          shell("settings put secure enabled_input_methods " + imeEnabled);
        say("restored the rotation and the input method (" + shell("settings get secure default_input_method").trim() + ")");
        runOnMainSync(() -> {   // leave no test text on the clipboard
          if (Build.VERSION.SDK_INT >= 28) clipboardManager().clearPrimaryClip();
        });
      } catch (Throwable t) {
        check(false, "restoring the settings threw " + t);
      }
    }
    say(failures == 0 ? "HARNESS PASS" : "HARNESS FAIL (" + failures + ")");
    Bundle result = new Bundle();
    result.putString(REPORT_KEY_STREAMRESULT, report.toString());
    finish(failures == 0 ? Activity.RESULT_OK : Activity.RESULT_CANCELED, result);
  }

  // ---- The run ---------------------------------------------------------------

  private void run() throws Exception {
    UiAutomation ua = getUiAutomation();
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    shell("ime enable " + IME_ID);
    shell("ime set " + IME_ID);
    check(waitFor(() -> sh("settings get secure default_input_method").trim().equals(IME_ID), 5000),
          "the scripted IME is the current input method");
    shell("logcat -c");
    Intent launch = new Intent(Intent.ACTION_MAIN);
    launch.setClassName(PKG, "org.neui.NeuiActivity");
    launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
    launch.putExtra("NEUI_ANDROID_IME_LOG", "1");
    activity = startActivitySync(launch);
    waitForIdleSync();
    density = activity.getResources().getDisplayMetrics().density;
    check(waitFor(activity::hasWindowFocus, 5000), "the Activity's window has the focus");
    getUiAutomation().injectInputEvent(cancelEvent(SystemClock.uptimeMillis()), true);
    check(waitLog("SHOWN", 8000) != null, "the client showed its frame");
    // The client rect once the surface's size is known (RESIZE); the first
    // CLIENT line is the create size, before the status bar's inset.
    check(waitLog("RESIZE ", 8000) != null, "the frame got its size");
    SystemClock.sleep(300);
    String client = lastLog("CLIENT ");
    check(client != null, "the client reported its client rect");
    if (client == null) return;
    int[] c = ints(client, 1);
    clientX = c[0];
    clientY = c[1];
    say("client origin " + clientX + "," + clientY + " dp, density " + density);
    SystemClock.sleep(800);
    // The scripted IME's process starts when the system first binds it: one
    // round trip through a text field, so every step finds it running.
    boolean served = false;
    for (int i = 0; i < 3 && !served; ++i) {
      tapAt(center(BTN));
      tapAt(center(IN));
      served = waitLogMatching("IME start pkg=" + PKG + " type=0x80001", l -> true, 6000) != null;
    }
    check(served, "the scripted IME serves the client");
    tapAt(center(BTN));
    waitFor(() -> !imeVisible(), 4000);
    SystemClock.sleep(300);

    step("keyboard", this::keyboardShowHide);
    step("typing", this::typing);
    step("composition", this::composition);
    step("delete", this::deleteSurrounding);
    step("selection", this::selection);
    step("enter", this::enterKeys);
    step("hardware", this::hardwareTyping);
    step("stale", this::staleEdit);
    step("focus", this::focusChangeDuringComposition);
    step("grid", this::readOnlyAndGrid);
    step("clipboard", this::clipboard);
    step("clipnofocus", this::clipboardWithoutFocus);
    step("pan", this::keyboardInsetAndPan);
    step("dialog", this::dialog);
    step("modal", this::modalOpensWhileComposing);
    step("lifecycle", this::rotationHomeRecreate);
    step("refocus", this::refocusWithoutTap);
    step("nested", this::nestedLoopInKeychar);
    step("keys", this::keysUnderConsumingIme);
    step("tall", this::tallDialog);
    step("idle", this::idleCpu);
    step("cycles", this::cycles);
  }

  // ---- Keyboard up / down --------------------------------------------------------

  private void keyboardShowHide() throws Exception {
    clearLog();
    tapAt(center(BTN));
    SystemClock.sleep(1000);
    check(!imeVisible(), "a tap on a button brings up no keyboard");
    tapAt(center(IN));
    check(waitFor(this::imeVisible, 4000), "a tap on the INPUTBOX brings up the soft keyboard (ime() inset visible)");
    check(sh("dumpsys input_method").contains("mInputShown=true"), "dumpsys input_method: mInputShown=true");
    String st = waitLog("IME start pkg=" + PKG + " type=0x80001", 3000);
    check(st != null && st.contains("opts=0x12000006"),
          "INPUTBOX EditorInfo: text, no suggestions; Done, no fullscreen, no extract UI (" + st + ")");
    check(waitLog("IME view shown", 3000) != null, "the IME's window is shown");
    clearLog();
    tapAt(center(BTN));
    check(waitFor(() -> !imeVisible(), 4000), "focus leaving text hides the keyboard");
    check(waitLog("IME view hidden", 3000) != null, "the IME's window is hidden");
    clearLog();
    tapAt(center(ML));
    check(waitFor(this::imeVisible, 4000), "a tap on the MULTILINE brings up the keyboard");
    st = waitLog("IME start pkg=" + PKG + " type=0xa0001", 3000);
    check(st != null && st.contains("opts=0x52000000"),
          "MULTILINE EditorInfo: multi line, no action key, no fullscreen / extract UI (" + st + ")");
    clearLog();
    tapAt(center(IN));
    check(waitLog("IME start pkg=" + PKG + " type=0x80001", 3000) != null,
          "text to text: the IME restarts on the INPUTBOX");
    SystemClock.sleep(500);
    check(imeVisible(), "text to text: the keyboard stays up");
  }

  // ---- Typing through commitText -------------------------------------------------

  private void typing() throws Exception {
    clearLog();
    for (String ch : new String[] { "h", "e", "l", "l", "o" }) ime("commit", ch, 1, 0);
    check(textIs("in", "hello", 3000), "commitText per character types into the INPUTBOX");
    check(count(events(), "KEY CHAR in 104") == 1, "the client sees each character as a KEYCHAR");
    String r = ime("read", null, 0, 0);
    check(r != null && r.contains("before=[hello]") && r.contains("after=[]") && r.contains("ext=[hello] 5,5"),
          "the IME reads back what it typed (getTextBeforeCursor / AfterCursor / getExtractedText): " + r);
  }

  // ---- Composition ---------------------------------------------------------------

  private void composition() throws Exception {
    // A caret move ends the typing run first (typing coalesces into one undo
    // step on every platform).
    ime("sel", null, 0, 0);
    ime("sel", null, 5, 5);
    clearLog();
    ime("compose", "k", 1, 0);
    ime("compose", "ka", 1, 0);
    SystemClock.sleep(500);
    check(count(events(), "TEXT in") == 0, "while composing, the committed text is unchanged (the composition is an overlay)");
    String r = ime("read", null, 0, 0);
    check(r != null && r.contains("before=[helloka]"), "the IME sees its composition in the text: " + r);
    check(waitLogMatching("IME sel", l -> l.endsWith(" 5 7"), 3000) != null,
          "the IME is told its composing region (onUpdateSelection candidates 5..7)");
    ime("compose", "\u304b\u306a", 1, 0);
    ime("commit", "\u5bb6", 1, 0);
    check(textIs("in", "hello\u5bb6", 3000), "commitText replaces the composition with the result");
    clearLog();
    key(KeyEvent.KEYCODE_Z, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    check(textIs("in", "hello", 3000), "Ctrl+Z removes the whole composition: one undo unit");
    // A change from the neui side reaches the IME in place - the mirror takes
    // the text, the IME a selection update - not as a restart.
    check(waitLogMatching("IME sel 5 5 -1 -1", l -> true, 3000) != null && lastLog("IME start") == null,
          "undo (a change from the neui side): the IME hears a selection update, no restart");
    String rd = ime("read", null, 0, 0);
    check(rd != null && rd.contains("before=[hello]"), "and its mirror has the undone text: " + rd);
    key(KeyEvent.KEYCODE_Z, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    check(textIs("in", "", 3000), "a second Ctrl+Z removes the typing run");
    // An empty composition finishes without text; finishComposingText commits as is.
    waitRestart();
    ime("compose", "ab", 1, 0);
    ime("finish", null, 0, 0);
    check(textIs("in", "ab", 3000), "finishComposingText commits the composition as it is");
    // setComposingRegion over a word: the committed text stays whole for a
    // polling client until the IME changes the word; the change is one undo
    // unit back to the word.
    replaceAll("one two");
    ime("sel", null, 0, 0);
    ime("sel", null, 7, 7);
    clearLog();
    ime("region", null, 4, 7);
    SystemClock.sleep(500);
    check(count(events(), "TEXT in") == 0, "a composing region over a word leaves the field's text whole");
    ime("compose", "2", 1, 0);
    ime("finish", null, 0, 0);
    check(textIs("in", "one 2", 3000), "the IME replaces the word through the region");
    key(KeyEvent.KEYCODE_Z, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    check(textIs("in", "one two", 3000), "Ctrl+Z brings the word back: one undo unit");
    waitRestart();
    // A composition whose caret the IME puts before it (newCursorPosition -1,
    // as CJK IMEs do): it lands without a resync, the IME is not restarted.
    clearLog();
    ime("compose", "ab", -1, 0);
    SystemClock.sleep(500);
    List<String> cev = events();
    check(count(cev, "ime: widget") == 0 && count(cev, "IME start") == 0,
          "a composition with the caret before it: no resync, no restart");
    String cr = ime("read", null, 0, 0);
    // (newCursorPosition -1: one character before the composition's start.)
    check(cr != null && cr.contains("before=[one tw]") && cr.contains("after=[oab]"),
          "the IME keeps its own caret outside the composition: " + cr);
    ime("finish", null, 0, 0);
    check(textIs("in", "one twoab", 3000), "and it commits as composed");
  }

  // ---- Deleting ------------------------------------------------------------------

  private void deleteSurrounding() throws Exception {
    replaceAll("a\ud83d\ude00bc");
    ime("sel", null, 3, 3);   // after the emoji (two UTF-16 units)
    clearLog();
    ime("delcp", null, 1, 0);
    check(textIs("in", "abc", 3000), "deleteSurroundingTextInCodePoints(1, 0) removes the emoji before the caret");
    check(count(events(), "KEY DOWN in 8") == 1, "one character before the caret is the Backspace key");
    ime("commit", "\ud83d\ude00", 1, 0);
    check(textIs("in", "a\ud83d\ude00bc", 3000), "an emoji (a surrogate pair) commits whole");
    ime("del", null, 2, 0);
    check(textIs("in", "abc", 3000), "deleteSurroundingText(2, 0) across the surrogate pair removes it whole");
    ime("del", null, 0, 1);
    check(textIs("in", "ac", 3000), "deleteSurroundingText(0, 1) deletes after the caret");
    // Autocorrect: delete what it remembers, commit the correction, in one batch.
    replaceAll("teh ");
    ime("batch", "del:4,0|commit:the ", 0, 0);
    check(textIs("in", "the ", 3000), "autocorrect as delete + commit in one batch edit");
    // Backspace from the IME (sendKeyEvent): edits the mirror like any edit.
    ime("key", null, KeyEvent.KEYCODE_DEL, 0);
    check(textIs("in", "the", 3000), "the IME's Backspace key (sendKeyEvent DEL)");
    String r = ime("read", null, 0, 0);
    check(r != null && r.contains("before=[the]"), "a read right after the IME's Backspace already sees it: " + r);
  }

  private void selection() throws Exception {
    replaceAll("abcd");
    ime("sel", null, 1, 3);
    String r = ime("read", null, 0, 0);
    check(r != null && r.contains("selected=[bc]"), "setSelection: the IME reads the selection back: " + r);
    ime("commit", "Z", 1, 0);
    check(textIs("in", "aZd", 3000), "setSelection then commitText replaces the selection in neui");
  }

  // ---- Enter ---------------------------------------------------------------------

  private void enterKeys() throws Exception {
    replaceAll("one");
    clearLog();
    ime("action", null, 6 /* IME_ACTION_DONE */, 0);
    check(waitLog("KEY DOWN in 13", 3000) != null, "INPUTBOX: the action key is the field's Enter (KEYDOWN RETURN)");
    ime("key", null, KeyEvent.KEYCODE_ENTER, 0);
    SystemClock.sleep(400);
    check(count(events(), "KEY DOWN in 13") == 2 && lastText("in").equals("one"),
          "INPUTBOX: the IME's Enter key is the field's Enter, no newline (" + lastText("in") + ")");
    tapAt(center(ML));
    waitLog("IME start pkg=" + PKG + " type=0xa0001", 3000);
    waitRestart();
    ime("commit", "ab", 1, 0);
    ime("key", null, KeyEvent.KEYCODE_ENTER, 0);
    ime("commit", "c", 1, 0);
    check(textIs("ml", "ab\\nc", 3000), "MULTILINE: the IME's Enter key is a new line");
    ime("action", null, 0, 0);
    check(textIs("ml", "ab\\nc\\n", 3000), "MULTILINE: an editor action is a new line too");
    String r = ime("read", null, 0, 0);
    check(r != null && r.contains("before=[ab\\nc\\n]"), "MULTILINE: the IME reads the lines back: " + r);
    tapAt(center(IN));
    waitLog("IME start pkg=" + PKG + " type=0x80001", 3000);
    waitRestart();
  }

  // ---- Hardware keys -------------------------------------------------------------

  private void hardwareTyping() throws Exception {
    tapAt(center(IN));
    waitRestart();
    replaceAll("");
    clearLog();
    for (int code : new int[] { KeyEvent.KEYCODE_Q, KeyEvent.KEYCODE_W }) key(code, 0);
    check(textIs("in", "qw", 3000), "hardware keys type with an IME connected");
    SystemClock.sleep(300);
    List<String> ev = events();
    check(count(ev, "KEY CHAR in 113") == 1 && count(ev, "KEY CHAR in 119") == 1,
          "hardware keys: one KEYCHAR each, no double insert");
    check(order(ev, "KEY DOWN in 81", "KEY CHAR in 113", "KEY UP in 81"), "hardware keys: KEYDOWN, KEYCHAR, KEYUP");
    check(waitLogMatching("IME sel 2 2", l -> true, 3000) != null && lastLog("IME start") == null,
          "text typed from the neui side: a selection update to the IME, no restart");
    waitRestart();
    ime("commit", "e", 1, 0);
    check(textIs("in", "qwe", 3000), "the IME types on after hardware keys");
    // New text with the same caret (set_text "prog" over "abcd", caret 4):
    // updateSelection's numbers do not change, so the IME is restarted.
    replaceAll("abcd");
    clearLog();
    key(KeyEvent.KEYCODE_F4, 0);
    check(textIs("in", "prog", 3000), "set_text from the client");
    check(waitLogMatching("IME start pkg=" + PKG, l -> l.contains("restarting=true"), 3000) != null,
          "new text with an unchanged selection restarts the IME (updateSelection would not tell it)");
    waitRestart();
    String r = ime("read", null, 0, 0);
    check(r != null && r.contains("before=[prog]"), "and the IME reads the new text: " + r);
  }

  // An edit made in an older epoch, or for another widget, is dropped.
  private void staleEdit() throws Exception {
    tapAt(center(IN));
    waitRestart();
    replaceAll("keep");
    Object conn = connection();
    check(conn != null, "the view has a connection");
    if (conn == null) return;
    int widget = intField(conn, "widget"), epoch = intField(conn, "epoch"), frame = intField(conn, "frame");
    clearLog();
    postIme(frame, widget, epoch - 1, 1, "STALE", 5, 5, -1, -1);
    check(waitLog("ime: stale edit dropped", 3000) != null, "an edit from an older epoch is dropped (logged)");
    postIme(frame, widget + 1, epoch, 1, "OTHER", 5, 5, -1, -1);
    SystemClock.sleep(600);
    check(count(events(), "ime: stale edit dropped") == 2, "an edit for another widget is dropped");
    check(lastText("in").equals("keep"), "the field is unchanged (" + lastText("in") + ")");
    // A stale edit that only types at the caret is applied there (the text
    // changed under it - a hardware key - but "a letter here" still holds).
    ime("sel", null, 0, 0);
    SystemClock.sleep(300);
    clearLog();
    postIme(frame, widget, epoch - 1, 1, "keepZ", 5, 5, -1, -1, 1, "Z");
    check(waitLog("ime: stale edit", 3000) != null && textIs("in", "Zkeep", 3000),
          "a stale typed character lands at the caret, not where the old mirror had it (" + lastText("in") + ")");
    // The same state edit in the current epoch applies as it is (control;
    // it bypasses the mirror, so the field is reset from the neui side after).
    SystemClock.sleep(500);
    conn = connection();
    epoch = conn != null ? intField(conn, "epoch") : epoch;
    postIme(frame, widget, epoch, 1, "ZkeepX", 6, 6, -1, -1);
    check(textIs("in", "ZkeepX", 3000), "a state edit in the current epoch applies (control)");
    key(KeyEvent.KEYCODE_F8, 0);   // the client empties the fields (set_text): the IME restarts
    waitLog("CLEARED", 3000);
    waitRestart();
    replaceAll("keep");
  }

  // ---- Focus change while composing ----------------------------------------------

  private void focusChangeDuringComposition() throws Exception {
    replaceAll("in");
    tapAt(center(ML));
    waitLog("IME start pkg=" + PKG + " type=0xa0001", 3000);
    waitRestart();
    replaceAll("");
    tapAt(center(IN));
    waitLog("IME start pkg=" + PKG + " type=0x80001", 3000);
    waitRestart();
    ime("sel", null, 2, 2);
    ime("compose", "zz", 1, 0);
    SystemClock.sleep(300);
    clearLog();
    tapAt(center(ML));
    check(waitLog("IME start pkg=" + PKG + " type=0xa0001", 3000) != null, "focus moved: the IME restarts on the MULTILINE");
    check(textIs("in", "inzz", 3000), "the composition is finished (committed) in the field the focus left");
    waitRestart();
    ime("commit", "m", 1, 0);
    check(textIs("ml", "m", 3000), "the next IME edit goes to the new widget");
    SystemClock.sleep(300);
    check(lastText("in").equals("inzz"), "and not to the old one (" + lastText("in") + ")");
    String r = ime("read", null, 0, 0);
    check(r != null && r.contains("before=[m]"), "the IME's view is the new widget's: " + r);
  }

  // ---- Read-only, GRID -------------------------------------------------------------

  private void readOnlyAndGrid() throws Exception {
    tapAt(center(BTN));
    waitFor(() -> !imeVisible(), 3000);
    clearLog();
    tapAt(center(RO));
    SystemClock.sleep(1200);
    check(!imeVisible(), "a read-only INPUTBOX brings up no soft keyboard");
    String st = lastLog("IME start pkg=" + PKG);
    check(st != null && st.contains("type=0x0 "), "read-only: EditorInfo TYPE_NULL (keys only) (" + st + ")");
    // A read-only INPUTBOX takes no typing, Backspace or paste (shared fix).
    key(KeyEvent.KEYCODE_Q, 0);
    key(KeyEvent.KEYCODE_DEL, 0);
    key(KeyEvent.KEYCODE_V, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    SystemClock.sleep(500);
    check(lastText("ro").equals("") && count(events(), "TEXT ro") == 0,
          "a read-only INPUTBOX refuses typing, Backspace and paste (" + lastText("ro") + ")");
    // GRID: a double tap on an editable cell opens the in-place editor.
    clearLog();
    float[] cell = toScreen(GRID[0] + 60 + 60, GRID[1] + 24 + 11);
    long t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, cell[0], cell[1], t, t);
    touch(MotionEvent.ACTION_UP, cell[0], cell[1], t, t + 50);
    SystemClock.sleep(120);
    t = SystemClock.uptimeMillis();
    touch(MotionEvent.ACTION_DOWN, cell[0], cell[1], t, t);
    touch(MotionEvent.ACTION_UP, cell[0], cell[1], t, t + 50);
    check(waitLog("CELLEDIT begin 0 1", 3000) != null, "a double tap opens the GRID cell editor");
    check(waitFor(this::imeVisible, 4000), "the GRID cell editor brings up the keyboard");
    st = waitLog("IME start pkg=" + PKG + " type=0x80001", 3000);
    check(st != null, "the cell editor is a single-line editor (" + st + ")");
    waitRestart();
    String r = ime("read", null, 0, 0);
    check(r != null && r.contains("ext=[Item 0] 0,6"), "the IME reads the cell's text, all selected: " + r);
    ime("commit", "Cell", 1, 0);
    ime("compose", "x", 1, 0);
    ime("finish", null, 0, 0);
    ime("action", null, 6, 0);
    check(waitLog("CELLEDIT changed 0 1", 3000) != null, "the action key commits the cell edit");
    check(textIs("cell", "Cellx", 3000), "the GRID cell holds what was typed (a composition is plain text there)");
    check(waitFor(() -> !imeVisible(), 4000), "the editor closed: the keyboard goes");
  }

  // ---- Clipboard ---------------------------------------------------------------------

  private void clipboard() throws Exception {
    tapAt(center(IN));
    waitFor(this::imeVisible, 4000);
    waitRestart();
    replaceAll("copy me");
    clearLog();
    ime("ctx", null, android.R.id.selectAll, 0);
    check(waitLogMatching("IME sel", l -> l.startsWith("IME sel 0 7"), 3000) != null, "the IME's select all");
    ime("ctx", null, android.R.id.copy, 0);
    check(waitFor(() -> "copy me".equals(clipText()), 3000),
          "the IME's copy: ClipboardManager holds the selection (" + clipText() + ")");
    String g = ime("clipget", null, 0, 0);
    check(g != null && g.contains("clip=[copy me]"), "another app (the IME's process) reads it: " + g);
    setClip("from harness");
    ime("ctx", null, android.R.id.paste, 0);
    check(textIs("in", "from harness", 3000), "the IME's paste: what the harness put on the clipboard");
    waitRestart();
    ime("clipset", "from ime", 0, 0);
    key(KeyEvent.KEYCODE_A, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    key(KeyEvent.KEYCODE_V, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    check(textIs("in", "from ime", 3000), "Ctrl+A, Ctrl+V: another app's clip pasted");
    key(KeyEvent.KEYCODE_A, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    key(KeyEvent.KEYCODE_X, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    check(textIs("in", "", 3000), "Ctrl+A, Ctrl+X: cut empties the field");
    check(waitFor(() -> "from ime".equals(clipText()), 3000), "cut: ClipboardManager holds the cut text");
    waitRestart();
    replaceAll("cut this");
    ime("ctx", null, android.R.id.selectAll, 0);
    waitLogMatching("IME sel", l -> l.startsWith("IME sel 0 8"), 3000);
    ime("ctx", null, android.R.id.cut, 0);
    check(textIs("in", "", 3000), "the IME's cut empties the field");
    check(waitFor(() -> "cut this".equals(clipText()), 3000), "the IME's cut: ClipboardManager holds it");
    waitRestart();
    ime("commit", "hw", 1, 0);
    key(KeyEvent.KEYCODE_A, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    key(KeyEvent.KEYCODE_C, KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON);
    check(waitFor(() -> "hw".equals(clipText()), 3000), "Ctrl+C copies the selection");
    key(KeyEvent.KEYCODE_Y, 0);
    check(textIs("in", "y", 3000), "select all: the next key replaces everything");
    clearLog();
    key(KeyEvent.KEYCODE_F2, 0);
    check(waitLog("CLIPSET 1", 3000) != null && waitFor(() -> "neui-copy".equals(clipText()), 3000),
          "the clipboard API's set_text reaches ClipboardManager");
    key(KeyEvent.KEYCODE_F1, 0);
    String cl = waitLog("CLIP ", 3000);
    check(cl != null && cl.startsWith("CLIP 10 [neui-copy] now has=1"), "get_text reads it back, has_text says so: " + cl);
    key(KeyEvent.KEYCODE_F6, 0);
    String item = waitLog("ITEM ", 3000);
    check(item != null && item.equals("ITEM write=1 1 1 1 [3 010203]"),
          "a data item with text, HTML and a custom MIME comes back whole from neui's own clip: " + item);
    String html = clipHtml();
    check("<b>item</b>".equals(html) && "item-text".equals(clipText()),
          "other apps see its text and HTML through ClipData (" + clipText() + " / " + html + ")");
    setClip("foreign");
    clearLog();
    key(KeyEvent.KEYCODE_F1, 0);
    cl = waitLog("CLIP ", 3000);
    check(cl != null && cl.startsWith("CLIP 8 [foreign]"), "a clip neui did not write is read as its text: " + cl);
  }

  private void clipboardWithoutFocus() throws Exception {
    setClip("secret");
    clearLog();
    key(KeyEvent.KEYCODE_F3, 0);   // the client reads the clipboard 2 s later
    shell("cmd statusbar expand-notifications");
    boolean lost = waitFor(() -> !activity.hasWindowFocus(), 3000);
    check(lost, "the notification shade takes the window focus");
    String cl = waitLog("CLIP ", 5000);
    check(cl != null && cl.startsWith("CLIP 0 [] later has=0"),
          "a read without the input focus is empty (has_text false, get_text 0), not an error: " + cl);
    check(sh("logcat -d -s ClipboardService:*").contains("Denying clipboard access"),
          "Android denied the read (ClipboardService: Denying clipboard access)");
    shell("cmd statusbar collapse");
    check(waitFor(() -> activity.hasWindowFocus(), 4000), "the focus comes back");
    SystemClock.sleep(1500);   // the shade's closing animation takes touches while it runs
    clearLog();
    key(KeyEvent.KEYCODE_F1, 0);
    cl = waitLog("CLIP ", 3000);
    check(cl != null && cl.startsWith("CLIP 7 [secret]"), "with the focus back the read works: " + cl);
  }

  // ---- The keyboard's inset and the pan ----------------------------------------

  private void keyboardInsetAndPan() throws Exception {
    tapAt(center(BTN));
    if (!waitFor(() -> !imeVisible(), 3000)) {
      say("  (the keyboard is still up after a tap on the button)");
      String[] t = shell("logcat -d -v threadtime -s neui-ev:I neui:I neui-ime:I ImeTracker:I").split("\n");
      for (int i = Math.max(0, t.length - 30); i < t.length; ++i) say("    " + t[i]);
    }
    SystemClock.sleep(500);
    String before = lastLog("INSETS ");
    clearLog();
    tapAt(center(LOW));
    check(waitFor(this::imeVisible, 4000), "the low field brings up the keyboard");
    String ins = waitLogMatching("INSETS ", l -> { int[] v = ints(l, 1); return v != null && v[3] >= 200; }, 4000);
    check(ins != null, "safe_area_insets reports the keyboard at the bottom, with METRICS_CHANGED (" + before + " -> " + ins + ")");
    SystemClock.sleep(600);
    final float[] ty = { 0 };
    final int[] imeTop = { 0 };
    runOnMainSync(() -> {
      SurfaceView sv = surfaceView(activity);
      ty[0] = sv.getTranslationY();
      if (Build.VERSION.SDK_INT >= 30) {
        WindowInsets wi = activity.getWindow().getDecorView().getRootWindowInsets();
        imeTop[0] = activity.getWindow().getDecorView().getHeight()
                    - (wi != null ? wi.getInsets(WindowInsets.Type.ime()).bottom : 0);
      }
    });
    float[] low = toScreen(LOW[0], LOW[1] + LOW[3]);   // includes the translation
    say("pan: translationY " + ty[0] + " px, the field's bottom at " + low[1] + ", the keyboard's top at " + imeTop[0]);
    check(ty[0] < 0, "the view pans up");
    check(shadeVisible(), "while panned, a band covers the status bar (no content drawn under it)");
    check(Build.VERSION.SDK_INT < 30 || low[1] <= imeTop[0], "the focused field is above the keyboard");
    ime("commit", "low", 1, 0);
    check(textIs("low", "low", 3000), "typing into the panned field");
    clearLog();
    tapAt(center(BTN));
    check(waitFor(() -> !imeVisible(), 4000), "a tap elsewhere: the keyboard goes");
    check(waitFor(() -> {
      final float[] t2 = { 1 };
      runOnMainSync(() -> t2[0] = surfaceView(activity).getTranslationY());
      return t2[0] == 0f;
    }, 3000), "the pan goes with it");
    check(!shadeVisible(), "and the band with it");
    String back = waitLogMatching("INSETS ", l -> { int[] v = ints(l, 1); return v != null && v[3] < 100; }, 4000);
    check(back != null, "the bottom inset comes back (" + back + ")");
  }

  // ---- A dialog --------------------------------------------------------------------

  private void dialog() throws Exception {
    final String mainText = lastText("in");
    clearLog();
    tapAt(center(DLGBTN));
    Rect fr = waitWindow("neui-text-dlg", 4000);
    check(fr != null, "the dialog opens");
    if (fr == null) return;
    SystemClock.sleep(400);
    tapAt(dialogPoint(fr, DIN[0] + DIN[2] / 2f, DIN[1] + DIN[3] / 2f));
    check(waitFor(() -> sh("dumpsys input_method").contains("mInputShown=true"), 4000),
          "a tap on the dialog's INPUTBOX brings up the keyboard (dumpsys)");
    String st = waitLog("IME start pkg=" + PKG + " type=0x80001", 3000);
    check(st != null, "the IME connects to the dialog's field (" + st + ")");
    waitRestart();
    for (String ch : new String[] { "d", "l", "g" }) ime("commit", ch, 1, 0);
    check(textIs("din", "dlg", 3000), "typing into the dialog's field");
    check(lastText("in").equals(mainText), "the main window's field is untouched (" + lastText("in") + ")");
    clearLog();
    Rect now = waitWindow("neui-text-dlg", 2000);   // moved clear of the keyboard?
    say("dialog window " + fr + " -> " + now + " with the keyboard up");
    if (now != null) fr = now;
    tapAt(dialogPoint(fr, DOK[0] + DOK[2] / 2f, DOK[1] + DOK[3] / 2f));
    check(waitLog("DIALOG shown returned", 3000) != null, "OK closes the dialog");
    check(waitFor(() -> !sh("dumpsys input_method").contains("mInputShown=true"), 4000),
          "with the dialog gone, the keyboard is down");
  }

  // A modal dialog opens (from a timer) while a composition is in flight in
  // the main window: the composition is committed there, the IME follows
  // the dialog, nothing typed afterwards lands in the main window.
  private void modalOpensWhileComposing() throws Exception {
    tapAt(center(IN));
    waitFor(this::imeVisible, 4000);
    waitRestart();
    replaceAll("base");
    key(KeyEvent.KEYCODE_F7, 0);   // the dialog opens 1.5 s from now
    waitRestart();
    ime("compose", "mo", 1, 0);
    check(waitLog("DIALOG open", 4000) != null, "the timer opens the modal dialog");
    Rect fr = waitWindow("neui-text-dlg", 4000);
    check(textIs("in", "basemo", 3000), "the composition in flight is committed in the main window");
    SystemClock.sleep(800);
    ime("commit", "Q", 1, 0);
    SystemClock.sleep(800);
    check(lastText("in").equals("basemo"), "an IME edit after the dialog opened does not reach the main window ("
          + lastText("in") + ")");
    if (fr != null) {
      tapAt(dialogPoint(fr, DIN[0] + DIN[2] / 2f, DIN[1] + DIN[3] / 2f));
      waitLog("IME start pkg=" + PKG + " type=0x80001", 3000);
      waitRestart();
      ime("commit", "w", 1, 0);
      // (Client timers wait while a dialog opened from one is up, so the
      // client's text watcher is still; the KEYCHAR shows where it went.)
      check(waitLog("KEY CHAR din 119", 3000) != null, "the dialog's field takes the IME");
      // The window manager may have moved the dialog clear of the keyboard.
      Rect now = waitWindow("neui-text-dlg", 2000);
      if (now != null) fr = now;
      tapAt(dialogPoint(fr, DOK[0] + DOK[2] / 2f, DOK[1] + DOK[3] / 2f));
      check(waitLog("DIALOG shown returned", 3000) != null, "the dialog closes");
    }
    tapAt(center(BTN));
    check(waitFor(() -> !imeVisible(), 4000), "no keyboard left up afterwards");
  }

  // ---- Rotation, Home, recreation ----------------------------------------------

  private void rotationHomeRecreate() throws Exception {
    UiAutomation ua = getUiAutomation();
    tapAt(center(IN));
    waitFor(this::imeVisible, 4000);
    waitRestart();
    replaceAll("r");
    ime("compose", "ot", 1, 0);
    ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
    SystemClock.sleep(2500);
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    SystemClock.sleep(2500);
    ime("finish", null, 0, 0);
    check(textIs("in", "rot", 3000), "rotation with a composition: committed once, nothing lost or doubled");
    tapAt(center(IN));
    waitRestart();
    ime("commit", "1", 1, 0);
    check(textIs("in", "rot1", 3000), "after rotation the IME types on");

    ime("compose", "hh", 1, 0);
    SystemClock.sleep(300);
    shell("input keyevent KEYCODE_HOME");
    SystemClock.sleep(1500);
    check(textIs("in", "rot1hh", 3000), "Home with a composition: it is committed");
    bringBack();
    SystemClock.sleep(1000);
    tapAt(center(BTN));
    check(waitFor(() -> !imeVisible(), 4000), "after Home + return no keyboard is stuck up");
    tapAt(center(IN));
    check(waitFor(this::imeVisible, 4000), "and a tap brings it up again");
    waitRestart();
    ime("commit", "2", 1, 0);
    check(textIs("in", "rot1hh2", 3000), "after Home + return the IME types on");

    ime("compose", "cc", 1, 0);
    SystemClock.sleep(300);
    final Activity old = activity;
    runOnMainSync(old::recreate);
    check(waitFor(() -> { Activity a = currentActivity(); return a != null && a != old && a.hasWindowFocus(); }, 6000),
          "Activity.recreate(): a new instance has the focus");
    activity = currentActivity();
    SystemClock.sleep(800);
    check(textIs("in", "rot1hh2cc", 3000), "recreation with a composition: it is committed once");
    tapAt(center(IN));
    check(waitFor(this::imeVisible, 4000), "after recreation a tap brings the keyboard up on the new view");
    waitRestart();
    ime("commit", "3", 1, 0);
    check(textIs("in", "rot1hh2cc3", 3000), "after recreation the IME types into the field");
  }

  // ---- The window coming back, with no composition and no new tap --------------

  // The system makes a new connection on its own when the window gets the
  // focus back; it must start from the field as it is, not from an older
  // published state (an older mirror once wiped the field this way).
  private void refocusWithoutTap() throws Exception {
    tapAt(center(IN));
    waitFor(this::imeVisible, 4000);
    waitRestart();
    replaceAll("hello");
    ime("commit", "1", 1, 0);
    check(textIs("in", "hello1", 3000), "typed before leaving");
    shell("input keyevent KEYCODE_HOME");
    SystemClock.sleep(1500);
    bringBack();
    SystemClock.sleep(1200);
    ime("commit", "x", 1, 0);
    check(textIs("in", "hello1x", 3000), "Home + return, no tap: the next IME edit types on (" + lastText("in") + ")");
    // A message box takes the window focus and gives it back.
    clearLog();
    key(KeyEvent.KEYCODE_F9, 0);
    check(waitFor(() -> !activity.hasWindowFocus(), 4000), "a message box takes the focus");
    SystemClock.sleep(600);
    getUiAutomation().performGlobalAction(android.accessibilityservice.AccessibilityService.GLOBAL_ACTION_BACK);
    check(waitLog("MSGBOX ", 4000) != null, "Back answers the box");
    waitFor(activity::hasWindowFocus, 4000);
    SystemClock.sleep(800);
    ime("commit", "y", 1, 0);
    check(textIs("in", "hello1xy", 3000), "after a message box, no tap: the IME types on (" + lastText("in") + ")");
    // A rotation and back.
    getUiAutomation().setRotation(UiAutomation.ROTATION_FREEZE_90);
    SystemClock.sleep(2500);
    getUiAutomation().setRotation(UiAutomation.ROTATION_FREEZE_0);
    SystemClock.sleep(2500);
    ime("commit", "z", 1, 0);
    check(textIs("in", "hello1xyz", 3000), "after a rotation, no tap: the IME types on (" + lastText("in") + ")");
  }

  // A KEYCHAR handler that runs a nested loop (a modal dialog) while the IME's
  // character is being applied: afterwards the IME must have neui's text.
  private void nestedLoopInKeychar() throws Exception {
    tapAt(center(IN));
    waitFor(this::imeVisible, 4000);
    waitRestart();
    replaceAll("m");
    clearLog();
    ime("commit", "~", 1, 0);
    check(waitLog("DIALOG open", 4000) != null, "the '~' KEYCHAR opens a modal dialog from its handler");
    Rect fr = waitWindow("neui-text-dlg", 4000);
    if (fr == null) { check(false, "the dialog's window"); return; }
    // The keyboard can come back for the main window's field while the dialog
    // opens, and the window manager then moves the dialog: tap where it is
    // once it stays put.
    fr = settledWindow("neui-text-dlg", fr);
    tapAt(dialogPoint(fr, DOK[0] + DOK[2] / 2f, DOK[1] + DOK[3] / 2f));
    check(waitLog("DIALOG shown returned", 4000) != null, "the dialog closes");
    check(textIs("in", "m~", 3000), "the '~' goes in after the nested loop");
    waitFor(activity::hasWindowFocus, 3000);
    SystemClock.sleep(800);
    ime("commit", "z", 1, 0);
    check(textIs("in", "m~z", 3000), "the next IME edit keeps it (" + lastText("in") + ")");
  }

  // Hardware keys under an IME that takes keys as Gboard does: Ctrl+Z is
  // neui's undo, Backspace's KEYDOWN / KEYUP stay a pair, a letter comes as
  // the IME's commit.
  private void keysUnderConsumingIme() throws Exception {
    tapAt(center(IN));
    waitFor(this::imeVisible, 4000);
    waitRestart();
    replaceAll("abc");
    ime("sel", null, 0, 0);
    ime("sel", null, 3, 3);   // a caret move ends the typing run
    ime("consume", null, 1, 0);
    clearLog();
    key(KeyEvent.KEYCODE_D, 0);
    check(textIs("in", "abcd", 3000), "a letter the IME takes arrives as its commit");
    List<String> ev = events();
    check(count(ev, "KEY CHAR in 100") == 1 && count(ev, "KEY DOWN in 68") == 0 && count(ev, "KEY UP in 68") == 0,
          "that letter: one KEYCHAR, no KEYDOWN / KEYUP (no half pair)");
    clearLog();
    final int ctrl = KeyEvent.META_CTRL_ON | KeyEvent.META_CTRL_LEFT_ON;
    long t = SystemClock.uptimeMillis();
    inject(new KeyEvent(t, t, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_CTRL_LEFT, 0, ctrl, KeyEvent.KEYCODE_UNKNOWN,
                        0, 0, InputDevice.SOURCE_KEYBOARD));
    inject(new KeyEvent(t, t + 10, KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_Z, 0, ctrl, KeyEvent.KEYCODE_UNKNOWN,
                        0, 0, InputDevice.SOURCE_KEYBOARD));
    inject(new KeyEvent(t, t + 20, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_Z, 0, ctrl, KeyEvent.KEYCODE_UNKNOWN,
                        0, 0, InputDevice.SOURCE_KEYBOARD));
    inject(new KeyEvent(t, t + 30, KeyEvent.ACTION_UP, KeyEvent.KEYCODE_CTRL_LEFT, 0, 0, KeyEvent.KEYCODE_UNKNOWN,
                        0, 0, InputDevice.SOURCE_KEYBOARD));
    check(textIs("in", "abc", 3000), "Ctrl+Z is neui's undo under an IME that would delete a character");
    ev = events();
    check(count(ev, "IME consumed ctrl+z") == 0, "the IME never saw the Ctrl+Z");
    check(order(ev, "KEY DOWN in 17", "KEY DOWN in 90", "KEY UP in 90", "KEY UP in 17"),
          "Ctrl, Z: KEYDOWN / KEYUP pairs in order");
    clearLog();
    key(KeyEvent.KEYCODE_DEL, 0);
    check(textIs("in", "ab", 3000), "Backspace under that IME");
    SystemClock.sleep(300);
    ev = events();
    check(count(ev, "KEY DOWN in 8") == 1 && count(ev, "KEY UP in 8") == 1,
          "Backspace: KEYDOWN and KEYUP, a whole pair (the IME would keep the release)");
    check(count(ev, "IME consumed a Backspace release") == 0, "the release went to neui first");
    // Tab, right after a chord: traversal, never with the IME.
    clearLog();
    key(KeyEvent.KEYCODE_A, ctrl);
    key(KeyEvent.KEYCODE_TAB, 0);
    check(waitLog("FOCUS in 0", 3000) != null, "Tab right after Ctrl+A moves the focus on");
    ime("consume", null, 0, 0);
  }

  // A dialog tall enough that the keyboard covers its field: the window pans
  // to the caret (the view's focused rect).
  private void tallDialog() throws Exception {
    tapAt(center(BTN));
    waitFor(() -> !imeVisible(), 4000);
    clearLog();
    key(KeyEvent.KEYCODE_F10, 0);
    Rect fr = waitWindow("neui-text-tall", 4000);
    check(fr != null, "the tall dialog opens");
    if (fr == null) return;
    SystemClock.sleep(500);
    tapAt(dialogPoint(fr, 10 + 140, 620 + 20));
    check(waitFor(() -> sh("dumpsys input_method").contains("mInputShown=true"), 4000), "its low field brings up the keyboard");
    SystemClock.sleep(1200);
    final int[] loc = new int[2];
    final int[] imeTop = { 0 };
    final boolean[] found = { false };
    runOnMainSync(() -> {
      SurfaceView sv = dialogView();
      if (sv != null) {
        sv.getLocationOnScreen(loc);
        found[0] = true;
        if (Build.VERSION.SDK_INT >= 30) {
          // The keyboard's top: ScriptIme's window is 240 dp tall at the
          // bottom of the display.
          imeTop[0] = activity.getWindowManager().getCurrentWindowMetrics().getBounds().height()
                      - Math.round(240 * density);
        }
      }
    });
    check(found[0], "the dialog's view");
    // The caret line of the field (INPUTBOX: 2 px inside its top and bottom).
    final float caretBottom = loc[1] + (620 + 40 - 2) * density;
    say("tall dialog: window " + fr + ", view top " + loc[1] + ", caret bottom " + caretBottom + ", keyboard top "
        + imeTop[0]);
    check(loc[1] < fr.top, "the system pans the dialog's window (its view moved up from " + fr.top + ")");
    check(Build.VERSION.SDK_INT < 30 || caretBottom <= imeTop[0], "the dialog's caret is above the keyboard");
    waitRestart();
    ime("commit", "t", 1, 0);
    check(textIs("tin", "t", 3000), "typing into it");
    // OK, at the dialog's top, where the view is now - unless the pan put it
    // above the display (API 29: view top -84 px) or under the status bar
    // (a 49 dp one: OK's centre at 121 px): then the keyboard goes first and
    // the window pans back.
    float okY = loc[1] + (10 + 20) * density;
    if (okY < statusBarPx()) {
      say("tall dialog: OK at y " + okY + " is not on the touchable screen with the keyboard up: hiding the keyboard");
      ime("hide", null, 0, 0);
      check(waitFor(() -> !imeVisible(), 4000), "the keyboard goes");
      SystemClock.sleep(800);
      runOnMainSync(() -> { SurfaceView sv = dialogView(); if (sv != null) sv.getLocationOnScreen(loc); });
      okY = loc[1] + (10 + 20) * density;
    }
    tapAt(new float[] { loc[0] + (10 + 50) * density, okY });
    check(waitLog("TALL shown returned", 4000) != null, "OK closes it");
  }

  // The window's frame once two reads 300 ms apart agree (at most 3 s).
  private Rect settledWindow(String title, Rect fr) {
    long end = SystemClock.uptimeMillis() + 3000;
    while (SystemClock.uptimeMillis() < end) {
      SystemClock.sleep(300);
      Rect now = waitWindow(title, 1000);
      if (now == null) return fr;
      if (now.equals(fr)) return now;
      fr = now;
    }
    return fr;
  }

  private boolean shadeVisible() {
    final boolean[] v = { false };
    runOnMainSync(() -> {
      try {
        java.lang.reflect.Field f = activity.getClass().getDeclaredField("shade");
        f.setAccessible(true);
        View sh = (View) f.get(activity);
        v[0] = sh != null && sh.getVisibility() == View.VISIBLE && sh.getHeight() > 0;
      } catch (ReflectiveOperationException e) { /* none */ }
    });
    return v[0];
  }

  // The tall dialog's NeuiSurfaceView (NeuiDialogs' entries, by reflection).
  private SurfaceView dialogView() {
    try {
      Class<?> d = Class.forName("org.neui.NeuiDialogs", true, activity.getClassLoader());
      java.lang.reflect.Field ef = d.getDeclaredField("entries");
      ef.setAccessible(true);
      for (Object e : (List<?>) ef.get(null)) {
        try {
          java.lang.reflect.Field df = e.getClass().getDeclaredField("dialog");
          df.setAccessible(true);
          Object dlg = df.get(e);
          if (dlg == null) continue;
          java.lang.reflect.Field vf = dlg.getClass().getDeclaredField("view");
          vf.setAccessible(true);
          return (SurfaceView) vf.get(dlg);
        } catch (NoSuchFieldException x) { /* a message box entry */ }
      }
    } catch (ReflectiveOperationException e) { /* none */ }
    return null;
  }

  // ---- Idle, cycles ------------------------------------------------------------------

  private void idleCpu() throws Exception {
    tapAt(center(IN));
    waitFor(this::imeVisible, 4000);
    clearLog();
    key(KeyEvent.KEYCODE_F5, 0);   // the client's text watcher off
    check(waitLog("WATCH 0", 3000) != null, "the client's watcher is off");
    SystemClock.sleep(1500);
    long[] a = neuiTicks();
    SystemClock.sleep(5000);
    long[] b = neuiTicks();
    say("idle with the keyboard up and the caret in a field: neui thread " + (b[0] - a[0])
        + " ticks, RenderThread " + (b[1] - a[1]) + " in 5 s");
    check(a[2] == 1 && b[0] - a[0] <= 1 && b[1] - a[1] <= 1, "idle with the keyboard up: no CPU (the caret does not blink)");
    key(KeyEvent.KEYCODE_F5, 0);
    waitLog("WATCH 1", 3000);
  }

  private void cycles() throws Exception {
    for (int i = 0; i < 5; ++i) cycle();
    SystemClock.sleep(500);
    int c0 = liveConnections();
    HeapCounts h0 = heapCounts();
    say("before 20 focus cycles: " + c0 + " live connections, " + h0);
    for (int i = 0; i < 20; ++i) {
      if (!cycle()) { check(false, "focus cycle " + i + " completes"); return; }
    }
    SystemClock.sleep(1000);
    int c1 = liveConnections();
    HeapCounts h1 = heapCounts();
    say("after 20 focus cycles: " + c1 + " live connections, " + h1);
    check(c1 <= c0 + 1, "20 focus in / out cycles: InputConnections do not pile up (" + c0 + " -> " + c1 + ")");
    for (Map.Entry<String, Integer> e : h1.jniByClass.entrySet()) {
      Integer before = h0.jniByClass.get(e.getKey());
      int d = e.getValue() - (before == null ? 0 : before);
      if (d != 0) say("  JNI globals to " + e.getKey() + ": " + (before == null ? 0 : before) + " -> " + e.getValue());
    }
    int other = (h1.jniGlobals - h1.binderGlobals) - (h0.jniGlobals - h0.binderGlobals);
    say("20 cycles: JNI globals " + h0.jniGlobals + " -> " + h1.jniGlobals + ", besides Binder stubs "
        + (other >= 0 ? "+" : "") + other);
    check(other <= 2, "20 focus cycles: no growth in JNI global references besides Binder stubs (" + other + ")");
  }

  private boolean cycle() throws Exception {
    clearLog();
    tapAt(center(IN));
    if (!waitFor(this::imeVisible, 4000)) {
      say("focus cycle: the keyboard did not come up within 4 s of the tap on the field; "
          + sh("dumpsys input_method").replaceAll("(?s).*(mInputShown=\\w+).*", "$1") + "; last log lines:");
      dumpLogTail();
      return false;
    }
    tapAt(center(BTN));
    if (waitFor(() -> !imeVisible(), 4000)) return true;
    say("focus cycle: the keyboard did not go down within 4 s of the tap on the button; last log lines:");
    dumpLogTail();
    return false;
  }

  private int liveConnections() throws Exception {
    for (int i = 0; i < 3; ++i) {
      Runtime.getRuntime().gc();
      SystemClock.sleep(100);
    }
    Class<?> c = Class.forName("org.neui.NeuiInputConnection", true, activity.getClassLoader());
    java.lang.reflect.Field f = c.getDeclaredField("live");
    f.setAccessible(true);
    return ((Map<?, ?>) f.get(null)).size();
  }

  // ---- The scripted IME ------------------------------------------------------------

  // One command to ScriptIme; the "IME done <id> ..." line it logs (null on a timeout).
  private String ime(String op, String text, int a, int b) throws Exception {
    final int id = ++imeSeq;
    Intent i = new Intent("org.neui.test.IME_CMD").setPackage(IME_PKG);
    i.putExtra("id", id).putExtra("op", op).putExtra("a", a).putExtra("b", b);
    if (text != null) i.putExtra("text", text);
    getContext().sendBroadcast(i);
    String done = waitLog("IME done " + id + " ", 4000);
    // The edit crosses to the app's UI thread and then to the neui thread:
    // give it a moment before the next command reads anything.
    SystemClock.sleep(120);
    return done;
  }

  // Waits until a neui-side change has reached the IME (its restart), so the
  // next IME edit is made in the new epoch.
  private void waitRestart() {
    SystemClock.sleep(400);
  }

  // The field's whole text replaced through the IME (select all, commit).
  private void replaceAll(String text) throws Exception {
    ime("ctx", null, android.R.id.selectAll, 0);
    if (text.isEmpty()) ime("key", null, KeyEvent.KEYCODE_DEL, 0);
    else ime("commit", text, 1, 0);
    String want = text.replace("\n", "\\n");
    if (!textIsAny(want, 3000)) say("  (replaceAll: the field did not become [" + want + "])");
  }

  private Object connection() throws Exception {
    final Object[] c = { null };
    runOnMainSync(() -> {
      try {
        SurfaceView sv = surfaceView(activity);
        java.lang.reflect.Field f = sv.getClass().getDeclaredField("conn");
        f.setAccessible(true);
        c[0] = f.get(sv);
      } catch (ReflectiveOperationException e) { /* none */ }
    });
    return c[0];
  }

  private static int intField(Object o, String name) throws Exception {
    java.lang.reflect.Field f = o.getClass().getDeclaredField(name);
    f.setAccessible(true);
    return f.getInt(o);
  }

  private void postIme(int frame, int widget, int epoch, int kind, String text, int a, int c, int cs, int ce)
      throws Exception {
    postIme(frame, widget, epoch, kind, text, a, c, cs, ce, 0, null);
  }

  // rel: NeuiInputConnection.REL_* (1 = the text typed at the caret).
  private void postIme(int frame, int widget, int epoch, int kind, String text, int a, int c, int cs, int ce,
                       int rel, String relText) throws Exception {
    Class<?> bridge = Class.forName("org.neui.NeuiBridge", true, activity.getClassLoader());
    java.lang.reflect.Method post = bridge.getDeclaredMethod("postIme", int.class, int.class, int.class,
        int.class, String.class, int.class, int.class, int.class, int.class, int.class, String.class,
        int.class, int.class);
    post.setAccessible(true);
    post.invoke(null, frame, widget, epoch, kind, text, a, c, cs, ce, rel, relText, 0, 0);
  }

  // ---- Android's answers ------------------------------------------------------------

  // The bottom of the status bar (or of the cutout) in screen px: a tap above
  // it reaches the status bar, not the app.
  @SuppressWarnings("deprecation")
  private int statusBarPx() {
    final int[] top = { 0 };
    runOnMainSync(() -> {
      WindowInsets wi = activity.getWindow().getDecorView().getRootWindowInsets();
      if (wi == null) return;
      top[0] = wi.getSystemWindowInsetTop();
      if (wi.getDisplayCutout() != null) top[0] = Math.max(top[0], wi.getDisplayCutout().getSafeInsetTop());
    });
    return top[0];
  }

  private boolean imeVisible() {
    if (Build.VERSION.SDK_INT < 30) return sh("dumpsys input_method").contains("mInputShown=true");
    final boolean[] v = { false };
    runOnMainSync(() -> {
      Activity a = activity;
      WindowInsets wi = a != null ? a.getWindow().getDecorView().getRootWindowInsets() : null;
      v[0] = wi != null && wi.isVisible(WindowInsets.Type.ime());
    });
    return v[0];
  }

  private ClipboardManager clipboardManager() {
    return (ClipboardManager) getTargetContext().getSystemService(Context.CLIPBOARD_SERVICE);
  }

  private String clipText() {
    final String[] t = { null };
    runOnMainSync(() -> {
      ClipData cd = clipboardManager().getPrimaryClip();
      if (cd != null && cd.getItemCount() > 0 && cd.getItemAt(0).getText() != null)
        t[0] = cd.getItemAt(0).getText().toString();
    });
    return t[0];
  }

  private String clipHtml() {
    final String[] t = { null };
    runOnMainSync(() -> {
      ClipData cd = clipboardManager().getPrimaryClip();
      if (cd != null && cd.getItemCount() > 0) t[0] = cd.getItemAt(0).getHtmlText();
    });
    return t[0];
  }

  private void setClip(String text) {
    runOnMainSync(() -> clipboardManager().setPrimaryClip(ClipData.newPlainText("harness", text)));
  }

  // ---- The client's log ------------------------------------------------------------

  // The newest TEXT line of `name` holds `want` (newlines as \n).
  private boolean textIs(String name, String want, long ms) {
    boolean ok = waitFor(() -> lastText(name).equals(want), ms);
    if (!ok) {
      say("  (" + name + " holds [" + lastText(name) + "], wanted [" + want + "])");
      try {
        String[] t = shell("logcat -d -v threadtime -s neui-ev:I neui:I neui-ime:I").split("\n");
        for (int i = Math.max(0, t.length - 20); i < t.length; ++i) say("    " + t[i]);
      } catch (Exception e) { /* no log */ }
    }
    return ok;
  }

  private boolean textIsAny(String want, long ms) {
    return waitFor(() -> lastText("in").equals(want) || lastText("ml").equals(want)
                         || lastText("din").equals(want) || lastText("low").equals(want), ms);
  }

  // ---- Threads -----------------------------------------------------------------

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

  // ---- The heap ---------------------------------------------------------------------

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
    File f = new File(getTargetContext().getCacheDir(), "text_harness.hprof");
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

  // ---- Window manager ---------------------------------------------------------------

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

  // ---- Input -----------------------------------------------------------------------

  private float[] center(float[] r) {
    return toScreen(r[0] + r[2] / 2f, r[1] + r[3] / 2f);
  }

  // dp below the client origin -> screen px (the view's translation included).
  private float[] toScreen(float dpx, float dpy) {
    final int[] loc = new int[2];
    final float[] ty = { 0 };
    runOnMainSync(() -> {
      SurfaceView sv = surfaceView(activity);
      sv.getLocationOnScreen(loc);
    });
    return new float[] { loc[0] + (dpx + clientX) * density, loc[1] + (dpy + clientY) * density + ty[0] };
  }

  private float[] dialogPoint(Rect fr, float dpx, float dpy) {
    return new float[] { fr.left + dpx * density, fr.top + dpy * density };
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
    SystemClock.sleep(250);   // past the double-tap window: the next tap is a tap of its own
  }

  private void key(int code, int meta) {
    long t = SystemClock.uptimeMillis();
    inject(new KeyEvent(t, t, KeyEvent.ACTION_DOWN, code, 0, meta, KeyEvent.KEYCODE_UNKNOWN, 0, 0,
                        InputDevice.SOURCE_KEYBOARD));
    inject(new KeyEvent(t, t + 20, KeyEvent.ACTION_UP, code, 0, meta, KeyEvent.KEYCODE_UNKNOWN, 0, 0,
                        InputDevice.SOURCE_KEYBOARD));
    SystemClock.sleep(60);
  }

  private void bringBack() {
    Intent back = new Intent(Intent.ACTION_MAIN).setClassName(PKG, "org.neui.NeuiActivity")
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
    getContext().startActivity(back);
    waitForIdleSync();
    waitFor(() -> activity.hasWindowFocus(), 5000);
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

  // ---- Logs ----------------------------------------------------------------------------

  // Every field's newest text, kept across clearLog (the client logs a change once).
  private final HashMap<String, String> texts = new HashMap<>();

  // Diagnostics for a failed wait: the last lines the client, the input
  // connection and the scripted IME logged, with times.
  private void dumpLogTail() {
    try {
      String[] l = shell("logcat -d -v time -s neui-ev:I neui-ime:I neui:I ScriptIme:I InputMethodManager:I ImeTracker:I")
          .split("\n");
      for (int i = Math.max(0, l.length - 25); i < l.length; ++i) say("  " + l[i]);
    } catch (Exception e) {
      say("  (no log: " + e + ")");
    }
  }

  private void clearLog() throws Exception {
    events();   // what is still unread
    shell("logcat -c");
  }

  private List<String> events() {
    ArrayList<String> out = new ArrayList<>();
    try {
      for (String line : shell("logcat -d -v raw -s neui-ev:I neui-ime:I neui:I").split("\n")) {
        String l = line.trim();
        if (l.isEmpty() || l.startsWith("-----")) continue;
        out.add(l);
        if (l.startsWith("TEXT ")) {
          int sp = l.indexOf(' ', 5), a = l.indexOf('['), b = l.lastIndexOf(']');
          if (sp > 0 && a > sp && b > a) texts.put(l.substring(5, sp), l.substring(a + 1, b));
        }
      }
    } catch (Exception e) {
      Log.w(TAG, "logcat: " + e);
    }
    return out;
  }

  private String lastLog(String prefix) {
    String last = null;
    for (String l : events()) if (l.startsWith(prefix)) last = l;
    return last;
  }

  private String lastText(String name) {
    events();
    String t = texts.get(name);
    return t != null ? t : "";
  }

  interface LinePred { boolean ok(String line); }

  private String waitLogMatching(String prefix, LinePred p, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    while (SystemClock.uptimeMillis() < end) {
      for (String l : events()) if (l.startsWith(prefix) && p.ok(l)) return l;
      SystemClock.sleep(80);
    }
    return null;
  }

  private String waitLog(String prefix, long ms) {
    String l = waitLogMatching(prefix, x -> true, ms);
    if (l == null) {
      say("  (timed out waiting for \"" + prefix + "\")");
      try {
        String[] t = shell("logcat -d -v threadtime -s neui-ev:I neui:I neui-ime:I").split("\n");
        for (int i = Math.max(0, t.length - 20); i < t.length; ++i) say("    " + t[i]);
      } catch (Exception e) { /* no log */ }
    }
    return l;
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

  interface Cond { boolean ok() throws Exception; }

  private boolean waitFor(Cond c, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    while (SystemClock.uptimeMillis() < end) {
      try { if (c.ok()) return true; } catch (Exception e) { /* not ready */ }
      SystemClock.sleep(50);
    }
    return false;
  }

  private String sh(String cmd) {
    try { return shell(cmd); } catch (Exception e) { return ""; }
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
