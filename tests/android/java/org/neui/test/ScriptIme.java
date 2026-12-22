package org.neui.test;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.inputmethodservice.InputMethodService;
import android.os.Build;
import android.os.SystemClock;
import android.util.Log;
import android.view.KeyEvent;
import android.view.View;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.ExtractedText;
import android.view.inputmethod.ExtractedTextRequest;
import android.view.inputmethod.InputConnection;

/**
 * A scripted input method for the text-input harness (TextHarness.java,
 * plans/android-host.md Stage 5). It runs in the harness APK's own process as
 * a real IME - bound by the system, talking to neui's InputConnection over
 * binder exactly as a keyboard does - and does what the harness tells it by
 * broadcast (action org.neui.test.IME_CMD, extras id / op / text / a / b):
 * commit, compose, region, finish, del, delcp, sel, action, key, ctx, read.
 * It logs to logcat (tag neui-ime) what the system and the editor tell it -
 * start / restart with the EditorInfo, selection updates, its window shown or
 * hidden - and "IME done <id> ..." after each command, with what a read saw.
 *
 * With `consume 1` it takes hardware keys the way Gboard was measured to:
 * printable keys typed as commitText, Ctrl+Z turned into a deleted character,
 * Backspace passed on but its release kept - so the harness can check that
 * neui's own key contract holds under such an IME.
 *
 * Its input view is a plain 240 dp panel, shown also when the device has a
 * hardware keyboard (onEvaluateInputViewShown), so the keyboard's window and
 * its inset are real on any image.
 */
public final class ScriptIme extends InputMethodService {
  static final String TAG = "neui-ime";
  static final String ACTION = "org.neui.test.IME_CMD";

  private BroadcastReceiver receiver;
  private boolean consume;   // take hardware keys as Gboard does (`consume 1`)

  @Override public boolean onKeyDown(int keyCode, KeyEvent e) {
    if (consume) {
      InputConnection ic = getCurrentInputConnection();
      if (ic != null && e.isCtrlPressed() && keyCode == KeyEvent.KEYCODE_Z) {
        log("IME consumed ctrl+z");
        ic.deleteSurroundingText(1, 0);
        return true;
      }
      final int ch = e.getUnicodeChar(e.getMetaState());
      if (ic != null && ch > 0 && !Character.isISOControl(ch) && !e.isCtrlPressed() && !e.isMetaPressed()) {
        log("IME consumed a key " + ch);
        ic.commitText(new String(Character.toChars(ch)), 1);
        return true;
      }
    }
    return super.onKeyDown(keyCode, e);
  }

  @Override public boolean onKeyUp(int keyCode, KeyEvent e) {
    if (consume) {
      if (keyCode == KeyEvent.KEYCODE_DEL) { log("IME consumed a Backspace release"); return true; }
      final int ch = e.getUnicodeChar(e.getMetaState());
      if (ch > 0 && !Character.isISOControl(ch) && !e.isCtrlPressed() && !e.isMetaPressed()) return true;
      if (e.isCtrlPressed() && keyCode == KeyEvent.KEYCODE_Z) return true;
    }
    return super.onKeyUp(keyCode, e);
  }

  private static void log(String s) { Log.i(TAG, s); }

  @Override public void onCreate() {
    super.onCreate();
    receiver = new BroadcastReceiver() {
      @Override public void onReceive(Context c, Intent i) { command(i); }
    };
    IntentFilter f = new IntentFilter(ACTION);
    if (Build.VERSION.SDK_INT >= 33) registerReceiver(receiver, f, Context.RECEIVER_EXPORTED);
    else registerReceiver(receiver, f);
    log("IME created");
  }

  @Override public void onDestroy() {
    if (receiver != null) unregisterReceiver(receiver);
    super.onDestroy();
  }

  @Override public boolean onEvaluateInputViewShown() {
    super.onEvaluateInputViewShown();
    return true;
  }

  @Override public boolean onEvaluateFullscreenMode() { return false; }

  @Override public View onCreateInputView() {
    // Exactly 240 dp tall (a plain View would take all the height it is offered).
    final int h = Math.round(240 * getResources().getDisplayMetrics().density);
    View v = new View(this) {
      @Override protected void onMeasure(int w, int hs) {
        setMeasuredDimension(View.MeasureSpec.getSize(w), h);
      }
    };
    v.setBackgroundColor(0xFF2E5AAC);
    return v;
  }

  @Override public void onStartInput(EditorInfo ei, boolean restarting) {
    super.onStartInput(ei, restarting);
    log(String.format("IME start pkg=%s type=0x%x opts=0x%x sel=%d,%d restarting=%b",
                      ei.packageName, ei.inputType, ei.imeOptions, ei.initialSelStart,
                      ei.initialSelEnd, restarting));
  }

  @Override public void onStartInputView(EditorInfo ei, boolean restarting) {
    super.onStartInputView(ei, restarting);
    log("IME view shown restarting=" + restarting);
  }

  @Override public void onFinishInputView(boolean finishingInput) {
    super.onFinishInputView(finishingInput);
    log("IME view hidden");
  }

  @Override public void onFinishInput() {
    super.onFinishInput();
    log("IME finish");
  }

  @Override public void onUpdateSelection(int oldSelStart, int oldSelEnd, int newSelStart, int newSelEnd,
                                          int candStart, int candEnd) {
    super.onUpdateSelection(oldSelStart, oldSelEnd, newSelStart, newSelEnd, candStart, candEnd);
    log(String.format("IME sel %d %d %d %d", newSelStart, newSelEnd, candStart, candEnd));
  }

  private static String q(CharSequence s) {
    return s == null ? "null" : "[" + s.toString().replace("\n", "\\n") + "]";
  }

  private void command(Intent i) {
    final int id = i.getIntExtra("id", 0);
    final String op = i.getStringExtra("op");
    final String text = i.getStringExtra("text");
    final int a = i.getIntExtra("a", 0), b = i.getIntExtra("b", 0);
    if ("consume".equals(op)) {
      consume = a != 0;
      log("IME done " + id + " consume=" + consume);
      return;
    }
    InputConnection ic = getCurrentInputConnection();
    if (ic == null || op == null) {
      log("IME done " + id + " noconn");
      return;
    }
    boolean r = true;
    String extra = "";
    switch (op) {
      case "commit":  r = ic.commitText(text, a == 0 ? 1 : a); break;
      case "compose": r = ic.setComposingText(text, a == 0 ? 1 : a); break;
      case "region":  r = ic.setComposingRegion(a, b); break;
      case "finish":  r = ic.finishComposingText(); break;
      case "del":     r = ic.deleteSurroundingText(a, b); break;
      case "delcp":   r = ic.deleteSurroundingTextInCodePoints(a, b); break;
      case "sel":     r = ic.setSelection(a, b); break;
      case "action":  r = ic.performEditorAction(a); break;
      case "ctx":     r = ic.performContextMenuAction(a); break;
      case "key": {
        long t = SystemClock.uptimeMillis();
        r = ic.sendKeyEvent(new KeyEvent(t, t, KeyEvent.ACTION_DOWN, a, 0, b))
            & ic.sendKeyEvent(new KeyEvent(t, t + 10, KeyEvent.ACTION_UP, a, 0, b));
        break;
      }
      case "batch": {
        // Several ops in one batch edit: "commit:x|del:1,0|..." (a, b after ':').
        ic.beginBatchEdit();
        for (String part : text.split("\\|")) {
          String[] kv = part.split(":", 2);
          String arg = kv.length > 1 ? kv[1] : "";
          switch (kv[0]) {
            case "commit":  ic.commitText(arg, 1); break;
            case "compose": ic.setComposingText(arg, 1); break;
            case "finish":  ic.finishComposingText(); break;
            case "del": {
              String[] n = arg.split(",");
              ic.deleteSurroundingText(Integer.parseInt(n[0]), Integer.parseInt(n[1]));
              break;
            }
            default: break;
          }
        }
        ic.endBatchEdit();
        break;
      }
      case "read": {
        CharSequence before = ic.getTextBeforeCursor(200, 0), after = ic.getTextAfterCursor(200, 0);
        CharSequence sel = ic.getSelectedText(0);
        ExtractedText et = ic.getExtractedText(new ExtractedTextRequest(), 0);
        extra = " before=" + q(before) + " after=" + q(after) + " selected=" + q(sel)
                + " ext=" + (et == null ? "null" : q(et.text) + " " + et.selectionStart + "," + et.selectionEnd);
        break;
      }
      case "hide": requestHideSelf(0); break;
      case "clipset": {
        // Another app's clip (this process is not the client's).
        android.content.ClipboardManager cm =
            (android.content.ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        cm.setPrimaryClip(android.content.ClipData.newPlainText("ime", text));
        break;
      }
      case "clipget": {
        android.content.ClipboardManager cm =
            (android.content.ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        android.content.ClipData cd = cm.getPrimaryClip();
        CharSequence t = cd != null && cd.getItemCount() > 0 ? cd.getItemAt(0).getText() : null;
        extra = " clip=" + q(t);
        break;
      }
      default: r = false; break;
    }
    log("IME done " + id + " " + r + extra);
  }
}
