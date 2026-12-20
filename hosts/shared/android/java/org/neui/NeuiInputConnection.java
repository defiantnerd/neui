package org.neui;

import android.text.Editable;
import android.text.Selection;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.ExtractedText;
import android.view.inputmethod.ExtractedTextRequest;
import android.view.inputmethod.InputMethodManager;

import java.util.Collections;
import java.util.Map;
import java.util.WeakHashMap;

/**
 * The InputConnection of a neui text widget (plans/android-host.md, Stage 5;
 * the model is in hosts/shared/android/ime_android.h).
 *
 * The IME calls arrive on the UI thread, which never waits on the neui thread,
 * yet an IME reads back what it just wrote (commitText, then
 * getTextBeforeCursor). So the connection edits a MIRROR of the widget - an
 * Editable that BaseInputConnection, Android's own implementation, edits
 * exactly as it edits a TextView's - and after every edit (at the end of a
 * batch) posts the mirror's new state to the neui thread, stamped with the
 * widget and the epoch the mirror was made in. The neui thread applies it to
 * the widget; it drops an edit from an older epoch, and when the widget does
 * not end up where the mirror is, or the text changes from the neui side, it
 * publishes a new epoch that replaces the mirror ({@link NeuiSurfaceView#imeState}).
 *
 * Keys the IME sends: Backspace / Delete and printable keys edit the mirror
 * like any other IME edit (so a following read sees them); Enter is a new
 * line in a MULTILINE and the field's own Enter elsewhere (as
 * performEditorAction); every other key goes to the view, i.e. to the
 * Activity's key path, as a hardware key does.
 *
 * Not offered: cursor anchor info (requestCursorUpdates), commitContent
 * (images from the keyboard), correction / completion hints.
 */
final class NeuiInputConnection extends BaseInputConnection {
  static final int EDIT_STATE = 1, EDIT_ACTION = 2, EDIT_COMMAND = 3;
  // What an edit means relative to the caret (ime_android.h, ImeRelKind), so
  // that one the neui side finds stale still lands where the caret is now.
  static final int REL_NONE = 0, REL_INSERT = 1, REL_DELETE = 2, REL_KEY_BACK = 3, REL_KEY_DELETE = 4;
  // NEUI_CMD_* (include/neui/d/commands.h).
  static final int CMD_CUT = 3, CMD_COPY = 4, CMD_PASTE = 5, CMD_SELECT_ALL = 6;

  /** Connections not yet collected (the harness counts them after a GC). */
  static final Map<NeuiInputConnection, Boolean> live =
      Collections.synchronizedMap(new WeakHashMap<>());

  final NeuiSurfaceView view;
  final int frame, widget;
  final boolean multiline;
  int epoch;
  boolean dead;   // replaced (restartInput) or the target went: edits are ignored
  private final Editable mirror;
  private int batch;
  private int extractToken = -1;   // getExtractedText with GET_EXTRACTED_TEXT_MONITOR
  // The edits of the current outermost batch: how many, and the relative
  // meaning of the one edit when there is just one.
  private int ops, rel = REL_NONE, relBefore, relAfter;
  private String relText;
  // What was last posted / adopted, to post only a change.
  private String lastText;
  private int lastA, lastC, lastCs, lastCe;

  NeuiInputConnection(NeuiSurfaceView view, NeuiIme.State s) {
    super(view, true);
    this.view = view;
    frame = s.frame;
    widget = s.widget;
    multiline = s.multiline();
    epoch = s.epoch;
    mirror = Editable.Factory.getInstance().newEditable(s.text);
    applySelection(s);
    remember();
    live.put(this, Boolean.TRUE);
    if (LOG) android.util.Log.i(NeuiBridge.TAG, "ime(java): new connection " + System.identityHashCode(this)
                                + " epoch " + epoch);
  }

  @Override public Editable getEditable() { return mirror; }

  private void applySelection(NeuiIme.State s) {
    final int n = mirror.length();
    Selection.setSelection(mirror, clamp(s.selA, n), clamp(s.selC, n));
    // The composing region through BaseInputConnection's own call: it is the
    // only one whose span the next setComposingText / commitText replaces.
    // Inside a batch, so nothing is posted back.
    ++batch;
    if (s.compS >= 0 && s.compE > s.compS) super.setComposingRegion(clamp(s.compS, n), clamp(s.compE, n));
    else removeComposingSpans(mirror);
    --batch;
  }

  private static int clamp(int v, int n) { return v < 0 ? 0 : Math.min(v, n); }

  private void remember() {
    lastText = mirror.toString();
    lastA = Selection.getSelectionStart(mirror);
    lastC = Selection.getSelectionEnd(mirror);
    lastCs = getComposingSpanStart(mirror);
    lastCe = getComposingSpanEnd(mirror);
  }

  /** The neui side changed the widget: the mirror takes its text and selection in place. */
  void adopt(NeuiIme.State s) {
    epoch = s.epoch;
    ++batch;
    if (!s.text.contentEquals(mirror)) mirror.replace(0, mirror.length(), s.text);
    --batch;
    applySelection(s);
    remember();
    if (extractToken >= 0) {
      InputMethodManager imm = NeuiIme.imm(view.getContext());
      if (imm != null) imm.updateExtractedText(view, extractToken, extracted());
    }
  }

  String mirrorText() { return mirror.toString(); }

  /** The mirror has `s`'s selection and composing region (the four updateSelection numbers). */
  boolean sameNumbers(NeuiIme.State s) {
    final int a = Selection.getSelectionStart(mirror), c = Selection.getSelectionEnd(mirror);
    final int cs = getComposingSpanStart(mirror), ce = getComposingSpanEnd(mirror);
    final int ncs = s.compS >= 0 && s.compE > s.compS ? s.compS : -1;
    final int nce = ncs >= 0 ? s.compE : -1;
    return Math.min(a, c) == Math.min(s.selA, s.selC) && Math.max(a, c) == Math.max(s.selA, s.selC)
           && cs == ncs && ce == nce;
  }

  boolean sameText(NeuiIme.State s) { return s.text.contentEquals(mirror); }

  // ---- Posting ---------------------------------------------------------------------

  // NEUI_ANDROID_IME_LOG=1 (an intent extra, NeuiActivity): log what the
  // connection does (tag neui) - the test harness turns it on.
  static final boolean LOG = "1".equals(System.getenv("NEUI_ANDROID_IME_LOG"));

  // At the end of the outermost batch: the mirror's state, if it changed, to
  // the neui thread, and the IME told where the selection now is (as a
  // TextView does after an edit).
  private void flush() {
    if (LOG) android.util.Log.i(NeuiBridge.TAG, "ime(java): flush dead=" + dead + " batch=" + batch
                                + " epoch=" + epoch + " text=" + mirror.length());
    if (dead || batch > 0) return;
    final String text = mirror.toString();
    final int a = Selection.getSelectionStart(mirror), c = Selection.getSelectionEnd(mirror);
    final int cs = getComposingSpanStart(mirror), ce = getComposingSpanEnd(mirror);
    if (text.equals(lastText) && a == lastA && c == lastC && cs == lastCs && ce == lastCe) return;
    final boolean textChanged = !text.equals(lastText);
    lastText = text; lastA = a; lastC = c; lastCs = cs; lastCe = ce;
    final boolean one = ops == 1;
    NeuiBridge.postIme(frame, widget, epoch, EDIT_STATE, text, a, c, cs, ce, one ? rel : REL_NONE,
                       one ? relText : null, relBefore, relAfter);
    // The frame's newest state is this mirror now: a connection the system
    // creates on its own (the window getting the focus back) starts from it,
    // not from the last state the neui side published.
    NeuiIme.noteMirror(frame, widget, epoch, text, a, c, cs, ce);
    ops = 0;
    rel = REL_NONE;
    relText = null;
    InputMethodManager imm = NeuiIme.imm(view.getContext());
    if (imm != null) {
      imm.updateSelection(view, Math.min(a, c), Math.max(a, c), cs, ce);
      if (textChanged && extractToken >= 0) imm.updateExtractedText(view, extractToken, extracted());
    }
  }

  private void post(int kind, int arg) {
    NeuiBridge.postIme(frame, widget, epoch, kind, null, arg, 0, 0, 0, REL_NONE, null, 0, 0);
  }

  // One edit of the current batch, and what it means relative to the caret
  // (REL_NONE: only its resulting state means anything).
  private void op(int relKind, String text, int before, int after) {
    if (batch == 0) ops = 0;
    ++ops;
    rel = relKind;
    relText = text;
    relBefore = before;
    relAfter = after;
  }

  boolean composingNow() { return getComposingSpanStart(mirror) >= 0; }

  private boolean caretCollapsed() {
    return Selection.getSelectionStart(mirror) == Selection.getSelectionEnd(mirror);
  }

  @Override public boolean beginBatchEdit() {
    if (dead) return false;
    ++batch;
    return true;
  }

  @Override public boolean endBatchEdit() {
    if (batch > 0) --batch;
    flush();
    return batch > 0;
  }

  // ---- Edits: Android's own, on the mirror; then posted ---------------------------

  @Override public boolean commitText(CharSequence text, int newCursorPosition) {
    if (LOG) android.util.Log.i(NeuiBridge.TAG, "ime(java): commitText dead=" + dead + " on " + System.identityHashCode(this));
    if (dead) return false;
    // Plain typing - no composition, the caret after the text - is relative.
    op(!composingNow() && newCursorPosition == 1 && text != null ? REL_INSERT : REL_NONE,
       text != null ? text.toString() : null, 0, 0);
    ++batch;
    boolean r = super.commitText(text, newCursorPosition);
    return end(r);
  }

  @Override public boolean setComposingText(CharSequence text, int newCursorPosition) {
    if (dead) return false;
    op(REL_NONE, null, 0, 0);
    ++batch;
    boolean r = super.setComposingText(text, newCursorPosition);
    return end(r);
  }

  @Override public boolean setComposingRegion(int start, int end) {
    if (dead) return false;
    op(REL_NONE, null, 0, 0);
    ++batch;
    boolean r = super.setComposingRegion(start, end);
    return end(r);
  }

  @Override public boolean finishComposingText() {
    if (dead) return false;
    op(REL_NONE, null, 0, 0);
    ++batch;
    boolean r = super.finishComposingText();
    return end(r);
  }

  @Override public boolean deleteSurroundingText(int beforeLength, int afterLength) {
    if (dead) return false;
    // Around a caret, in code points (the units neui's keys delete in).
    int before = -1, after = -1;
    if (!composingNow() && caretCollapsed() && beforeLength >= 0 && afterLength >= 0) {
      int c = Selection.getSelectionStart(mirror), n = mirror.length();
      before = Character.codePointCount(mirror, Math.max(0, c - beforeLength), c);
      after = Character.codePointCount(mirror, c, Math.min(n, c + afterLength));
    }
    op(before >= 0 ? REL_DELETE : REL_NONE, null, before, after);
    ++batch;
    boolean r = super.deleteSurroundingText(beforeLength, afterLength);
    return end(r);
  }

  @Override public boolean deleteSurroundingTextInCodePoints(int beforeLength, int afterLength) {
    if (dead) return false;
    // Around a caret (as many as there are: the delete stops at the ends).
    int before = -1, after = -1;
    if (!composingNow() && caretCollapsed() && beforeLength >= 0 && afterLength >= 0) {
      int c = Selection.getSelectionStart(mirror), n = mirror.length();
      before = Math.min(beforeLength, Character.codePointCount(mirror, 0, c));
      after = Math.min(afterLength, Character.codePointCount(mirror, c, n));
    }
    op(before >= 0 ? REL_DELETE : REL_NONE, null, before, after);
    ++batch;
    boolean r = super.deleteSurroundingTextInCodePoints(beforeLength, afterLength);
    return end(r);
  }

  @Override public boolean setSelection(int start, int end) {
    if (dead) return false;
    op(REL_NONE, null, 0, 0);
    ++batch;
    boolean r = super.setSelection(start, end);
    return end(r);
  }

  private boolean end(boolean r) {
    --batch;
    flush();
    return r;
  }

  @Override public boolean performEditorAction(int actionCode) {
    if (dead) return false;
    if (multiline) return commitText("\n", 1);
    finishComposingText();   // a composition is committed before the field's Enter
    post(EDIT_ACTION, actionCode);
    return true;
  }

  // Select all and the deleting half of cut are edits of the mirror like
  // any other (so the IME's next edit is made against them); copy, and the
  // copying half of cut, go to the widget, which puts its selection on the
  // clipboard; paste goes to the widget too, which reads the clipboard - a
  // change from the neui side, which the mirror adopts (a new epoch).
  @Override public boolean performContextMenuAction(int id) {
    if (dead) return false;
    if (id == android.R.id.selectAll) {
      finishComposingText();
      return setSelection(0, mirror.length());
    }
    if (id == android.R.id.copy || id == android.R.id.cut) {
      finishComposingText();
      post(EDIT_COMMAND, CMD_COPY);
      if (id == android.R.id.cut) {
        int a = Selection.getSelectionStart(mirror), c = Selection.getSelectionEnd(mirror);
        if (a >= 0 && c >= 0 && a != c) {
          op(REL_NONE, null, 0, 0);
          ++batch;
          mirror.delete(Math.min(a, c), Math.max(a, c));
          end(true);
        }
      }
      return true;
    }
    if (id == android.R.id.paste || id == android.R.id.pasteAsPlainText) {
      finishComposingText();
      post(EDIT_COMMAND, CMD_PASTE);
      return true;
    }
    return false;
  }

  @Override public boolean sendKeyEvent(KeyEvent e) {
    if (dead) return false;
    final int code = e.getKeyCode(), action = e.getAction();
    final boolean plain = (e.getMetaState() & (KeyEvent.META_CTRL_ON | KeyEvent.META_ALT_ON
                                              | KeyEvent.META_META_ON)) == 0;
    if (action == KeyEvent.ACTION_MULTIPLE && code == KeyEvent.KEYCODE_UNKNOWN) {
      String chars = e.getCharacters();
      return chars == null || commitText(chars, 1);
    }
    if (plain && (code == KeyEvent.KEYCODE_DEL || code == KeyEvent.KEYCODE_FORWARD_DEL)) {
      if (action == KeyEvent.ACTION_DOWN) {
        op(composingNow() ? REL_NONE : code == KeyEvent.KEYCODE_DEL ? REL_KEY_BACK : REL_KEY_DELETE,
           null, 0, 0);
        ++batch;
        deleteKey(code == KeyEvent.KEYCODE_DEL);
        end(true);
      }
      return true;
    }
    if (plain && (code == KeyEvent.KEYCODE_ENTER || code == KeyEvent.KEYCODE_NUMPAD_ENTER)) {
      if (action == KeyEvent.ACTION_DOWN) {
        if (multiline) commitText("\n", 1);
        else { finishComposingText(); post(EDIT_ACTION, 0); }
      }
      return true;
    }
    if (plain) {
      final int ch = e.getUnicodeChar(e.getMetaState());
      if (ch > 0 && (ch & KeyCharacterMap.COMBINING_ACCENT) == 0 && !Character.isISOControl(ch)) {
        if (action == KeyEvent.ACTION_DOWN) commitText(new String(Character.toChars(ch)), 1);
        return true;
      }
    }
    return super.sendKeyEvent(e);   // to the view: the Activity's key path
  }

  // Backspace / Delete on the mirror: the selection, else one code point.
  private void deleteKey(boolean back) {
    int a = Selection.getSelectionStart(mirror), c = Selection.getSelectionEnd(mirror);
    if (a < 0 || c < 0) return;
    int lo = Math.min(a, c), hi = Math.max(a, c);
    if (lo == hi) {
      if (back) {
        if (lo == 0) return;
        lo -= Character.charCount(Character.codePointBefore(mirror, lo));
      } else {
        if (hi >= mirror.length()) return;
        hi += Character.charCount(Character.codePointAt(mirror, hi));
      }
    }
    mirror.delete(lo, hi);
  }

  @Override public ExtractedText getExtractedText(ExtractedTextRequest request, int flags) {
    if (dead) return null;
    if ((flags & GET_EXTRACTED_TEXT_MONITOR) != 0) extractToken = request != null ? request.token : 0;
    return extracted();
  }

  private ExtractedText extracted() {
    ExtractedText et = new ExtractedText();
    et.text = mirror.toString();
    et.startOffset = 0;
    et.partialStartOffset = -1;
    et.partialEndOffset = -1;
    et.selectionStart = Selection.getSelectionStart(mirror);
    et.selectionEnd = Selection.getSelectionEnd(mirror);
    et.flags = multiline ? 0 : ExtractedText.FLAG_SINGLE_LINE;
    return et;
  }

  @Override public boolean requestCursorUpdates(int cursorUpdateMode) { return false; }

  @Override public void closeConnection() {
    // The IME let go (it was restarted, the window lost the focus). Android's
    // own implementation finishes the composition, which is posted as an edit
    // like any other - stale and dropped when the epoch has moved on.
    if (LOG) android.util.Log.i(NeuiBridge.TAG, "ime(java): closeConnection " + System.identityHashCode(this));
    super.closeConnection();
    dead = true;
  }
}
