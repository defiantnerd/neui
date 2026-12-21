package org.neui;

import android.content.Context;
import android.os.Build;
import android.text.InputType;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.PointerIcon;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;

/**
 * The view an APPWINDOW draws into: a SurfaceView, so the neui thread can draw
 * its Surface through a HardwareRenderer of its own without ever touching the
 * view hierarchy (Stage 0, item 2). The surface callbacks arrive on the UI
 * thread and go to the frame's {@link NeuiSurfaceTarget}, which outlives this
 * view (an Activity recreated by the system makes a new view for the same
 * target).
 *
 * Pointer input is forwarded raw, one record per sample (historical samples
 * included, each with its own time), and classified on the neui thread
 * (platform_android.cpp): a finger or stylus goes through the touch classifier
 * (hosts/shared/touch_gesture.h), a mouse takes the desktop path. Nothing is
 * decided here, so the UI thread never waits on neui. The view covers the
 * whole window (edge to edge), so its coordinates are the frame's, in px.
 *
 * Text input (Stage 5): the view is the IME's editor while its frame has a
 * focused text widget (NeuiIme publishes it); the connection is a
 * {@link NeuiInputConnection} over a mirror of that widget. The Activity's
 * view pans up (a translation, as the system's adjustPan moves a window) so
 * the caret stays above the soft keyboard; the frame keeps its size.
 */
public final class NeuiSurfaceView extends SurfaceView implements SurfaceHolder.Callback {
  final NeuiSurfaceTarget target;
  private PointerIcon pointerIcon;
  /**
   * The connections made for this view, newest last. The system may create
   * more than one for one start and hand the IME any of them, so a selection
   * change goes to every one still open; none is closed from here (the system
   * deactivates what it replaces, and an edit from an outdated mirror carries
   * an old epoch that the neui thread drops).
   */
  final java.util.ArrayList<java.lang.ref.WeakReference<NeuiInputConnection>> conns = new java.util.ArrayList<>();
  /** The newest connection (the harness reads it). */
  NeuiInputConnection conn;
  /** The soft keyboard's height over this view, px (the Activity's view only). */
  int imeBottom;
  boolean pans;   // the Activity's view: pans to keep the caret visible
  /** The newest pointer position over this view, px (an in-app drag's preview starts there). */
  float lastX, lastY;
  private int shadeTop;   // the status bar's height, px, as last read

  public NeuiSurfaceView(Context context, NeuiSurfaceTarget target) {
    super(context);
    this.target = target;
    getHolder().addCallback(this);
    // The IME serves the focused view: this one is focusable, also in touch
    // mode, and takes the focus of its window.
    setFocusable(true);
    setFocusableInTouchMode(true);
    if (Build.VERSION.SDK_INT >= 26) setDefaultFocusHighlightEnabled(false);
  }

  @Override protected void onAttachedToWindow() {
    super.onAttachedToWindow();
    requestFocus();
  }

  // ---- Text input ------------------------------------------------------------------

  @Override public boolean onCheckIsTextEditor() {
    NeuiIme.State s = NeuiIme.state(target.frameId);
    return s != null && s.active();
  }

  @Override public InputConnection onCreateInputConnection(EditorInfo out) {
    NeuiIme.State s = NeuiIme.state(target.frameId);
    if (s == null || !s.active()) {
      out.inputType = InputType.TYPE_NULL;
      return null;
    }
    out.inputType = s.inputType;
    out.imeOptions = s.imeOptions;
    out.initialSelStart = Math.min(s.selA, s.selC);
    out.initialSelEnd = Math.max(s.selA, s.selC);
    if (Build.VERSION.SDK_INT >= 30) out.setInitialSurroundingText(s.text);
    NeuiInputConnection c = new NeuiInputConnection(this, s);
    conn = c;
    for (int i = conns.size() - 1; i >= 0; --i) {
      NeuiInputConnection o = conns.get(i).get();
      if (o == null || o.dead) conns.remove(i);
    }
    conns.add(new java.lang.ref.WeakReference<>(c));
    return c;
  }

  /** The neui thread published this frame's text target (NeuiIme.publish). */
  void imeState(NeuiIme.State s) {
    InputMethodManager imm = NeuiIme.imm(getContext());
    if (!s.active()) {
      conn = null;
      if (imm != null) imm.restartInput(this);   // no editor any more
      updatePan();
      return;
    }
    boolean adopted = false;
    if (s.change == NeuiIme.CHANGE_SELECTION || s.change == NeuiIme.CHANGE_TEXT) {
      // The same widget changed from the neui side (a key, a tap, set_text,
      // undo, a paste): every open mirror of it takes the new text and
      // selection in place and the IME is told where the selection is now -
      // what a TextView does; no restart per keystroke.
      boolean any = false, silent = false;
      for (java.lang.ref.WeakReference<NeuiInputConnection> r : conns) {
        NeuiInputConnection o = r.get();
        if (o == null || o.dead || o.widget != s.widget) continue;
        // updateSelection does nothing when its four numbers did not change:
        // new text with the same selection and region (an uppercase filter,
        // set_text of the same length, undo keeping the caret offset) would
        // never reach the IME.
        if (o == conn && o.sameNumbers(s) && !o.sameText(s)) silent = true;
        o.adopt(s);
        any = true;
      }
      adopted = any && !silent;
      if (adopted && imm != null)
        imm.updateSelection(this, Math.min(s.selA, s.selC), Math.max(s.selA, s.selC), s.compS, s.compE);
    }
    if (!adopted && s.change != NeuiIme.CHANGE_NONE) {
      // Another widget, another EditorInfo, no mirror of this widget open, or
      // new text the IME would not hear of through updateSelection:
      // the IME starts over with a connection (and mirror) made from this
      // state; an edit still in flight from an old mirror carries the old
      // epoch and is dropped.
      if (!hasFocus()) requestFocus();
      if (imm != null) imm.restartInput(this);
    }
    updatePan();
  }

  void imeKeyboard(boolean show) {
    InputMethodManager imm = NeuiIme.imm(getContext());
    if (imm == null) return;
    if (show) {
      if (!hasFocus()) requestFocus();
      imm.showSoftInput(this, 0);
    } else {
      imm.hideSoftInputFromWindow(getWindowToken(), 0);
    }
  }

  void imeCaret() { updatePan(); }

  /**
   * Keys neui takes before the input method (NeuiActivity.takesBeforeIme):
   * while no composition runs, the keys that are never text - Ctrl / Meta
   * chords and those modifiers themselves, Tab, Escape, F-keys - so that
   * Ctrl+Z is neui's undo and not the IME's; and always the release of a
   * key whose press neui was given, so its KEYUP is never lost to the IME.
   * Everything else goes to the input method first, as Android has it.
   */
  @Override public boolean dispatchKeyEventPreIme(android.view.KeyEvent e) {
    NeuiInputConnection c = conn;
    final boolean composing = c != null && !c.dead && c.composingNow();
    if (NeuiActivity.takesBeforeIme(e, composing) && NeuiActivity.forwardKey(e, target.frameId)) return true;
    return super.dispatchKeyEventPreIme(e);
  }

  /**
   * The Activity's view moves up by as much as the caret needs to be 16 dp
   * above the soft keyboard - never more than the keyboard's height, and
   * never so far that the caret line goes under the status bar - and back
   * when the keyboard or the text target goes. The frame does not resize:
   * neui clients do not lay out again on RESIZE, so a smaller frame would only
   * clip; the keyboard's height is reported through safe_area_insets instead.
   * (The caret is the neui thread's: a widget with none - the GRID's cell
   * editor, a scrolled-out MULTILINE caret - gives its top line.)
   */
  @SuppressWarnings("deprecation")
  void updatePan() {
    float ty = 0f;
    if (pans && imeBottom > 0) {
      NeuiIme.State s = NeuiIme.state(target.frameId);
      int[] c = NeuiIme.caretOf(target.frameId);
      if (s != null && s.active() && c != null) {
        int margin = Math.round(16f * getResources().getDisplayMetrics().density);
        int visible = getHeight() - imeBottom;
        int need = c[1] + c[2] + margin - visible;
        int top = 0;
        android.view.WindowInsets wi = getRootWindowInsets();
        if (wi != null) {
          top = Build.VERSION.SDK_INT >= 30
              ? wi.getInsets(android.view.WindowInsets.Type.statusBars()
                             | android.view.WindowInsets.Type.displayCutout()).top
              : wi.getStableInsetTop();
        }
        int room = Math.max(0, c[1] - top);   // the caret line stays below the status bar
        if (need > 0) ty = -Math.min(Math.min(imeBottom, need), room);
        shadeTop = top;
      }
    }
    if (getTranslationY() != ty) setTranslationY(ty);
    // While panned, the content moved up must not show under the status bar:
    // the Activity covers that band (NeuiActivity.panShade).
    if (getContext() instanceof NeuiActivity) ((NeuiActivity) getContext()).panShade(ty < 0f ? shadeTop : 0);
  }

  /**
   * The caret as this view's focused rectangle: what the system's adjustPan
   * brings above the keyboard. A DIALOG's window pans that way (its view does
   * not pan itself); the Activity's window does not pan (adjustResize, edge to
   * edge) and its view pans in updatePan.
   */
  @Override public void getFocusedRect(android.graphics.Rect r) {
    NeuiIme.State s = NeuiIme.state(target.frameId);
    int[] c = NeuiIme.caretOf(target.frameId);
    if (s != null && s.active() && c != null) r.set(c[0], c[1], c[0] + 1, c[1] + c[2]);
    else super.getFocusedRect(r);
  }

  @Override public void surfaceCreated(SurfaceHolder holder) {
    // surfaceChanged always follows with the size.
  }

  @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
    target.surfaceChanged(holder.getSurface(), width, height);
  }

  @Override public void surfaceDestroyed(SurfaceHolder holder) {
    target.surfaceDestroyed(holder.getSurface());
  }

  // ---- Pointer input -------------------------------------------------------------

  private static boolean isMouse(MotionEvent e, int index) {
    return e.getToolType(index) == MotionEvent.TOOL_TYPE_MOUSE;
  }

  /** Finger, stylus, eraser (and a touch tool the device does not name): a contact. */
  @Override public boolean onTouchEvent(MotionEvent e) {
    final int frame = target.frameId;
    final int action = e.getActionMasked();
    lastX = e.getX();
    lastY = e.getY();
    NeuiDnd.movePreview(this, lastX, lastY);   // an in-app drag's preview follows the pointer
    if (isMouse(e, e.getActionIndex())) {
      postMouse(NeuiBridge.EV_MOUSE, frame, e, action, 0);
      return true;
    }
    final int meta = e.getMetaState(), buttons = e.getButtonState();
    switch (action) {
      case MotionEvent.ACTION_DOWN:
      case MotionEvent.ACTION_POINTER_DOWN:
      case MotionEvent.ACTION_UP:
      case MotionEvent.ACTION_POINTER_UP: {
        int i = e.getActionIndex();
        NeuiBridge.postInput(NeuiBridge.EV_TOUCH, frame, action, e.getPointerId(i), e.getToolType(i),
                             buttons, meta, action == MotionEvent.ACTION_DOWN ? 1 : 0,
                             e.getEventTime(), e.getX(i), e.getY(i), 0, 0);
        break;
      }
      case MotionEvent.ACTION_MOVE: {
        // The batched samples first, oldest first, each at its own time.
        final int n = e.getPointerCount(), h = e.getHistorySize();
        for (int k = 0; k < h; ++k)
          for (int i = 0; i < n; ++i)
            NeuiBridge.postInput(NeuiBridge.EV_TOUCH, frame, action, e.getPointerId(i), e.getToolType(i),
                                 buttons, meta, 0, e.getHistoricalEventTime(k),
                                 e.getHistoricalX(i, k), e.getHistoricalY(i, k), 0, 0);
        for (int i = 0; i < n; ++i)
          NeuiBridge.postInput(NeuiBridge.EV_TOUCH, frame, action, e.getPointerId(i), e.getToolType(i),
                               buttons, meta, 0, e.getEventTime(), e.getX(i), e.getY(i), 0, 0);
        break;
      }
      case MotionEvent.ACTION_CANCEL:
        NeuiBridge.postInput(NeuiBridge.EV_TOUCH, frame, action, e.getPointerId(0), e.getToolType(0),
                             buttons, meta, 0, e.getEventTime(), e.getX(0), e.getY(0), 0, 0);
        break;
      default:
        break;
    }
    return true;
  }

  /**
   * A drag from another app (or the system) over this view: the frame's drop
   * target hears of it (NeuiDnd), while the frame is one.
   */
  @Override public boolean onDragEvent(android.view.DragEvent e) {
    return NeuiDnd.onDragEvent(this, e);
  }

  /** A mouse (or a stylus / trackpad) moving with no button down. */
  @Override public boolean onHoverEvent(MotionEvent e) {
    final int action = e.getActionMasked();
    if (action != MotionEvent.ACTION_HOVER_ENTER && action != MotionEvent.ACTION_HOVER_MOVE
        && action != MotionEvent.ACTION_HOVER_EXIT)
      return false;
    final int frame = target.frameId;
    final int h = action == MotionEvent.ACTION_HOVER_MOVE ? e.getHistorySize() : 0;
    for (int k = 0; k < h; ++k)
      NeuiBridge.postInput(NeuiBridge.EV_HOVER, frame, action, 0, e.getToolType(0), e.getButtonState(),
                           e.getMetaState(), 0, e.getHistoricalEventTime(k),
                           e.getHistoricalX(0, k), e.getHistoricalY(0, k), 0, 0);
    NeuiBridge.postInput(NeuiBridge.EV_HOVER, frame, action, 0, e.getToolType(0), e.getButtonState(),
                         e.getMetaState(), 0, e.getEventTime(), e.getX(), e.getY(), 0, 0);
    return true;
  }

  /** The wheel, and a mouse's extra buttons pressed while another is held. */
  @Override public boolean onGenericMotionEvent(MotionEvent e) {
    if (!e.isFromSource(InputDevice.SOURCE_CLASS_POINTER)) return super.onGenericMotionEvent(e);
    final int frame = target.frameId;
    final int action = e.getActionMasked();
    switch (action) {
      case MotionEvent.ACTION_SCROLL:
        NeuiBridge.postInput(NeuiBridge.EV_SCROLL, frame, action, 0, e.getToolType(0), e.getButtonState(),
                             e.getMetaState(), 0, e.getEventTime(), e.getX(), e.getY(),
                             e.getAxisValue(MotionEvent.AXIS_VSCROLL),
                             e.getAxisValue(MotionEvent.AXIS_HSCROLL));
        return true;
      case MotionEvent.ACTION_BUTTON_PRESS:
      case MotionEvent.ACTION_BUTTON_RELEASE:
        postMouse(NeuiBridge.EV_MOUSE, frame, e, action, e.getActionButton());
        return true;
      default:
        return super.onGenericMotionEvent(e);
    }
  }

  private static void postMouse(int type, int frame, MotionEvent e, int action, int actionButton) {
    if (action == MotionEvent.ACTION_MOVE) {
      final int h = e.getHistorySize();
      for (int k = 0; k < h; ++k)
        NeuiBridge.postInput(type, frame, action, actionButton, e.getToolType(0), e.getButtonState(),
                             e.getMetaState(), 0, e.getHistoricalEventTime(k),
                             e.getHistoricalX(0, k), e.getHistoricalY(0, k), 0, 0);
    }
    NeuiBridge.postInput(type, frame, action, actionButton, e.getToolType(0), e.getButtonState(),
                         e.getMetaState(), 0, e.getEventTime(), e.getX(), e.getY(), 0, 0);
  }

  // ---- Cursor ------------------------------------------------------------------------

  void setPointerIconType(int type) {
    pointerIcon = PointerIcon.getSystemIcon(getContext(), type);
    setPointerIcon(pointerIcon);
  }

  @Override public PointerIcon onResolvePointerIcon(MotionEvent e, int pointerIndex) {
    return pointerIcon != null ? pointerIcon : super.onResolvePointerIcon(e, pointerIndex);
  }
}
