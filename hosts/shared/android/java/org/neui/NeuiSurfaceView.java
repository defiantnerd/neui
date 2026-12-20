package org.neui;

import android.content.Context;
import android.view.InputDevice;
import android.view.MotionEvent;
import android.view.PointerIcon;
import android.view.SurfaceHolder;
import android.view.SurfaceView;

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
 */
public final class NeuiSurfaceView extends SurfaceView implements SurfaceHolder.Callback {
  final NeuiSurfaceTarget target;
  private PointerIcon pointerIcon;

  public NeuiSurfaceView(Context context, NeuiSurfaceTarget target) {
    super(context);
    this.target = target;
    getHolder().addCallback(this);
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
