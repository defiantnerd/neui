package org.neui;

import android.graphics.Canvas;
import android.graphics.HardwareRenderer;
import android.graphics.RecordingCanvas;
import android.graphics.RenderNode;
import android.util.Log;
import android.view.Surface;

/**
 * One frame's drawing surface: the Surface the UI thread hands over, and the
 * HardwareRenderer + RenderNode the neui thread draws it with.
 *
 * It belongs to the frame, not to a view: NeuiBridge keeps the APPWINDOW's,
 * NeuiDialogs a DIALOG's (each DIALOG has its own, so its own renderer), and
 * every NeuiSurfaceView (one per Activity instance) reports into it. An Activity
 * recreated by the system, or a new instance started while the old one is
 * still finishing, hands its new Surface to the same target, and the frame
 * simply goes on drawing there. Callbacks from an older view's Surface are
 * told apart by identity: they only matter while that Surface is the one in
 * use or the one the renderer is bound to.
 *
 * The rules come from Stage 0 (plans/android-host.md, "Stage 0 results",
 * item 2b and "Changes to the plan"):
 *  - One lock per target, held around binding + syncAndDraw only - never
 *    while client code paints and never across a wait.
 *  - surfaceDestroyed raises {@link #destroyPending} before it locks, and the
 *    neui thread backs off while it is set: the monitor is unfair, and a
 *    render loop re-taking it back to back starved the UI thread for up to
 *    1.45 s.
 *  - syncAndDraw is only ever called with a surface bound (an unbound or a
 *    taken surface is a SIGABRT inside HWUI), and a Surface is bound to
 *    exactly one HardwareRenderer: there is one renderer per target, it is
 *    moved from Surface to Surface with setSurface, and a Surface that goes
 *    away is unbound before surfaceDestroyed returns.
 *
 * The HardwareRenderer is the GPU path. The software path (Surface.lockCanvas,
 * the same replay) is taken when the renderer cannot be created or bound, when
 * HWUI reports a lost surface {@link #LOST_SURFACE_LIMIT} frames in a row for
 * a Surface that says it is valid (an EGL failure; fewer are retried at the
 * next vsync), or when the debug switch NEUI_ANDROID_RENDER=software asks for
 * it (see {@link NeuiActivity}). The renderer is destroyed first, so a Surface
 * is never held by a GPU producer and a CPU one at once. Falling back is per
 * surface: the next native surface (after a surfaceDestroyed, or another
 * view's Surface) tries the GPU again - a Surface that once had the CPU
 * producer never gets the GPU one.
 */
public final class NeuiSurfaceTarget {
  static final String TAG = "neui";

  // backends/hwui/hwui_backend.h PresentStatus.
  static final int PRESENT_OK = 0, PRESENT_NO_SURFACE = 1, PRESENT_FAILED = 2, PRESENT_DROPPED = 3;

  /** Set from the intent extra NEUI_ANDROID_RENDER=software before the first frame. */
  static volatile boolean forceSoftware;

  /** HardwareRenderers alive in the process (the device tests read it, Stage 4). */
  static final java.util.concurrent.atomic.AtomicInteger liveRenderers =
      new java.util.concurrent.atomic.AtomicInteger();

  // HWUI reporting a lost surface this many frames in a row, while the
  // Surface itself says it is valid, is taken as a GPU path that does not work.
  private static final int LOST_SURFACE_LIMIT = 3;

  final Object lock = new Object();
  volatile boolean destroyPending;

  // Guarded by lock. Written by the UI thread, read by the neui thread.
  private Surface surface;       // the Surface to draw into (the newest view's)
  private Surface boundSurface;  // the Surface the renderer is bound to, or null
  private int width, height;
  private boolean valid, rebind;

  /**
   * The neui frame bound to this target (0 = none). Records carry it. Written
   * under the lock; volatile because input records read it without the lock -
   * the neui thread holds the lock across syncAndDraw, and the UI thread must
   * never wait for that (a record for a frame that just went away is dropped
   * on the neui side).
   */
  volatile int frameId;

  // neui thread only (releaseRenderer and present take the lock for the
  // parts the UI thread can race with).
  private HardwareRenderer renderer;
  private RenderNode root;
  private boolean software, loggedSoftware;
  private int lostInARow;
  // Bumped for every new native surface (guarded by lock); a fallback to
  // software holds for the generation it happened in.
  private int generation, softwareGeneration = -1;
  private volatile boolean lastHardware;

  // ---- UI thread -----------------------------------------------------------
  // Records are posted under the lock, so their order matches the order the
  // state changed in, also against attachFrame on the neui thread.

  void surfaceChanged(Surface s, int w, int h) {
    synchronized (lock) {
      if (s != surface) ++generation;
      surface = s;
      width = w;
      height = h;
      valid = s != null && s.isValid();
      rebind = true;
      if (frameId != 0) {
        if (valid) NeuiBridge.post(NeuiBridge.EV_SURFACE, frameId, w, h, NeuiBridge.density(), 0);
        else NeuiBridge.post(NeuiBridge.EV_SURFACE_LOST, frameId, 0, 0, 0, 0);
      }
    }
  }

  void surfaceDestroyed(Surface s) {
    destroyPending = true;
    synchronized (lock) {
      destroyPending = false;
      // Unbind it if the renderer still draws there - also when a newer view
      // already took over and the rebind has not happened yet.
      if (renderer != null && s == boundSurface) {
        renderer.setSurface(null);
        boundSurface = null;
        rebind = true;
      }
      if (s == surface) {
        valid = false;
        surface = null;
        ++generation;
        if (frameId != 0) NeuiBridge.post(NeuiBridge.EV_SURFACE_LOST, frameId, 0, 0, 0, 0);
      }
    }
  }

  // ---- neui thread -------------------------------------------------------------

  /**
   * Binds the target to a neui frame (false: it already serves one). When it
   * has a surface, an EV_SURFACE record for the frame follows at once.
   */
  boolean attach(int frame) {
    synchronized (lock) {
      if (frameId != 0) return false;
      frameId = frame;
      if (valid) NeuiBridge.post(NeuiBridge.EV_SURFACE, frame, width, height, NeuiBridge.density(), 0);
      return true;
    }
  }

  void detach() {
    synchronized (lock) { frameId = 0; }
  }

  /** Draws one frame: the command buffer from hwui_backend.cpp. */
  int present(int[] ops, int n, char[] text, long vsyncNanos) {
    // A surfaceDestroyed is waiting for the lock - possibly for an older
    // view's Surface, which this frame does not draw into. Retry at the next
    // vsync: when it is the current surface, the next present sees !valid
    // and its EV_SURFACE_LOST record follows anyway.
    if (destroyPending) return PRESENT_DROPPED;
    synchronized (lock) {
      if (software && softwareGeneration != generation) {
        software = false;   // a new native surface: the GPU path again
        lostInARow = 0;
      }
    }
    if (!software && !forceSoftware) {
      int w, h;
      synchronized (lock) {
        if (!valid) return PRESENT_NO_SURFACE;
        w = width;
        h = height;
      }
      if (root == null) root = new RenderNode("neui");
      // Recorded outside the lock: a RenderNode is not tied to the surface.
      RecordingCanvas c = root.beginRecording(w, h);
      boolean ok;
      try {
        ok = NeuiRenderer.replay(c, ops, n, text);
        lastHardware = c.isHardwareAccelerated();
      } finally {
        root.endRecording();
      }
      if (destroyPending) return PRESENT_DROPPED;
      synchronized (lock) {
        if (!valid || surface == null) return PRESENT_NO_SURFACE;
        try {
          if (renderer == null) {
            renderer = new HardwareRenderer();
            liveRenderers.incrementAndGet();
            renderer.setContentRoot(root);
            rebind = true;
          }
          if (rebind || boundSurface != surface) {
            renderer.setSurface(surface);
            boundSurface = surface;
            rebind = false;
          }
        } catch (RuntimeException e) {
          Log.w(TAG, "HardwareRenderer unavailable, drawing in software: " + e);
          dropRendererLocked();
          software = true;
          softwareGeneration = generation;
          return presentSoftware(ops, n, text);
        }
        root.setPosition(0, 0, width, height);
        HardwareRenderer.FrameRenderRequest req = renderer.createRenderRequest();
        req.setVsyncTime(vsyncNanos != 0 ? vsyncNanos : System.nanoTime());
        int sync = req.syncAndDraw();
        if ((sync & HardwareRenderer.SYNC_LOST_SURFACE_REWARD_IF_FOUND) != 0) {
          // The Surface is really going: its EV_SURFACE_LOST record follows.
          if (!surface.isValid()) return PRESENT_NO_SURFACE;
          // A Surface that says it is valid but HWUI cannot draw into: once
          // is a race, every time an EGL failure. Retry at the next vsync
          // until the limit, then draw this very frame in software.
          if (++lostInARow < LOST_SURFACE_LIMIT) return PRESENT_DROPPED;
          Log.w(TAG, "HWUI keeps losing a valid surface, drawing in software");
          dropRendererLocked();
          software = true;
          softwareGeneration = generation;
          return presentSoftware(ops, n, text);
        }
        lostInARow = 0;
        if ((sync & HardwareRenderer.SYNC_CONTEXT_IS_STOPPED) != 0) return PRESENT_NO_SURFACE;
        // Dropped (HWUI skipped the frame): the platform paints it again.
        if ((sync & HardwareRenderer.SYNC_FRAME_DROPPED) != 0) return PRESENT_DROPPED;
      }
      return ok ? PRESENT_OK : PRESENT_FAILED;
    }
    synchronized (lock) {
      if (!valid || surface == null) return PRESENT_NO_SURFACE;
      if (renderer != null) dropRendererLocked();   // the GPU producer goes first
      return presentSoftware(ops, n, text);
    }
  }

  // Caller holds the lock.
  private void dropRendererLocked() {
    if (renderer != null) {
      renderer.destroy();
      liveRenderers.decrementAndGet();
    }
    renderer = null;
    boundSurface = null;
    rebind = true;
  }

  // Caller holds the lock and has checked `valid`.
  private int presentSoftware(int[] ops, int n, char[] text) {
    if (!loggedSoftware) {
      Log.i(TAG, "drawing in software (Surface.lockCanvas)");
      loggedSoftware = true;
    }
    Canvas c;
    try {
      c = surface.lockCanvas(null);
    } catch (RuntimeException e) {
      Log.w(TAG, "lockCanvas failed: " + e);
      return PRESENT_FAILED;
    }
    boolean ok;
    try {
      ok = NeuiRenderer.replay(c, ops, n, text);
      lastHardware = c.isHardwareAccelerated();
    } finally {
      surface.unlockCanvasAndPost(c);
    }
    return ok ? PRESENT_OK : PRESENT_FAILED;
  }

  boolean lastFrameHardware() {
    return lastHardware;
  }

  /** The frame's render context is going: drop the renderer, keep the surface. */
  void releaseRenderer() {
    synchronized (lock) {
      dropRendererLocked();
    }
    root = null;
  }
}
