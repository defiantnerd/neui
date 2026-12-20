package org.neui;

import android.content.Context;
import android.view.SurfaceHolder;
import android.view.SurfaceView;

/**
 * The view an APPWINDOW draws into: a SurfaceView, so the neui thread can draw
 * its Surface through a HardwareRenderer of its own without ever touching the
 * view hierarchy (Stage 0, item 2). The surface callbacks arrive on the UI
 * thread and go to the frame's {@link NeuiSurfaceTarget}, which outlives this
 * view (an Activity recreated by the system makes a new view for the same
 * target).
 */
public final class NeuiSurfaceView extends SurfaceView implements SurfaceHolder.Callback {
  final NeuiSurfaceTarget target;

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
}
