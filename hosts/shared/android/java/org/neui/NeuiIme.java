package org.neui;

import android.content.Context;
import android.view.inputmethod.InputMethodManager;

import java.util.HashMap;

/**
 * The neui side's text input, as the UI thread sees it (plans/android-host.md,
 * Stage 5; the model is described in hosts/shared/android/ime_android.h).
 *
 * The neui thread publishes, for each frame, its focused text widget: the
 * text with the composition inside it, the selection and composing region in
 * UTF-16 units, the epoch, and the EditorInfo it needs ({@link #publish});
 * where its caret is ({@link #caret}); and whether the soft keyboard should be
 * up ({@link #keyboard}). Each of those only posts to the UI thread, which
 * keeps the newest state per frame and hands it to the frame's view
 * ({@link NeuiSurfaceView#imeState}). Nothing here waits on the neui thread,
 * and the neui thread waits on nothing here.
 */
final class NeuiIme {
  private NeuiIme() {}

  // What changed (ime_android.h, ImeChange).
  static final int CHANGE_NONE = 0, CHANGE_TARGET = 1, CHANGE_TEXT = 2, CHANGE_SELECTION = 3;

  /** A frame's text target as the neui thread published it. Immutable. */
  static final class State {
    final int frame, widget, epoch, change;
    final String text;
    final int selA, selC, compS, compE;   // UTF-16 units; comp -1 = none
    final int inputType, imeOptions;

    State(int frame, int widget, int epoch, int change, String text, int selA, int selC, int compS,
          int compE, int inputType, int imeOptions) {
      this.frame = frame; this.widget = widget; this.epoch = epoch; this.change = change;
      this.text = text != null ? text : ""; this.selA = selA; this.selC = selC;
      this.compS = compS; this.compE = compE; this.inputType = inputType; this.imeOptions = imeOptions;
    }

    boolean active() { return widget != 0; }
    boolean multiline() { return (inputType & android.text.InputType.TYPE_TEXT_FLAG_MULTI_LINE) != 0; }
  }

  // UI thread only.
  private static final HashMap<Integer, State> states = new HashMap<>();
  private static final HashMap<Integer, int[]> carets = new HashMap<>();

  static State state(int frame) { return states.get(frame); }
  static int[] caretOf(int frame) { return carets.get(frame); }

  static InputMethodManager imm(Context c) {
    return c != null ? (InputMethodManager) c.getSystemService(Context.INPUT_METHOD_SERVICE) : null;
  }

  // ---- Called on the neui thread ---------------------------------------------

  static void publish(int frame, int widget, int epoch, int change, String text, int selA, int selC,
                      int compS, int compE, int inputType, int imeOptions) {
    final State s = new State(frame, widget, epoch, change, text, selA, selC, compS, compE, inputType,
                              imeOptions);
    NeuiBridge.ui.post(() -> {
      if (s.active()) states.put(frame, s);
      else { states.remove(frame); carets.remove(frame); }
      NeuiSurfaceView v = viewFor(frame);
      if (v != null) v.imeState(s);
    });
  }

  /** The caret in px of the frame's view (x, y, height; -1 = no text target). */
  static void caret(int frame, int x, int y, int h) {
    NeuiBridge.ui.post(() -> {
      if (h < 0) carets.remove(frame);
      else carets.put(frame, new int[] { x, y, h });
      NeuiSurfaceView v = viewFor(frame);
      if (v != null) v.imeCaret();
    });
  }

  /** Up after a touch or click on the text widget; down when the focus left text. */
  static void keyboard(int frame, boolean show) {
    NeuiBridge.ui.post(() -> {
      NeuiSurfaceView v = viewFor(frame);
      if (v != null) v.imeKeyboard(show);
    });
  }

  // ---- UI thread -------------------------------------------------------------------

  /**
   * A mirror of the frame's text target posted its new state (an IME edit):
   * it is the newest state of that widget in that epoch, so a connection made
   * from now on starts from it. A state for another widget or epoch is left.
   */
  static void noteMirror(int frame, int widget, int epoch, String text, int a, int c, int cs, int ce) {
    State old = states.get(frame);
    if (old == null || old.widget != widget || old.epoch != epoch) return;
    states.put(frame, new State(frame, widget, epoch, CHANGE_NONE, text, a, c, cs, ce, old.inputType,
                                old.imeOptions));
  }

  /** The view frame `frame` draws into now: the Activity's or a dialog's. */
  static NeuiSurfaceView viewFor(int frame) {
    NeuiActivity a = NeuiBridge.activity;
    NeuiSurfaceView v = a != null ? a.surfaceView() : null;
    if (v != null && v.target.frameId == frame) return v;
    return NeuiDialogs.viewFor(frame);
  }
}
