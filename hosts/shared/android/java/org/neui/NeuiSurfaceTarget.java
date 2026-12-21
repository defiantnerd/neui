package org.neui;

import android.graphics.Bitmap;
import android.graphics.BlendMode;
import android.graphics.Canvas;
import android.graphics.HardwareRenderer;
import android.graphics.Paint;
import android.graphics.RecordingCanvas;
import android.graphics.Rect;
import android.graphics.RenderNode;
import android.os.Debug;
import android.system.Os;
import android.util.Log;
import android.view.Surface;

/**
 * One frame's drawing surface: the Surface the UI thread hands over, and the
 * HardwareRenderer + RenderNodes the neui thread draws it with.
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
 *
 * Partial repaint (Stage 6, plans/android-host.md decision 3). On the GPU the
 * content is a fixed tree, root = { base, patch[0..MAX_PATCHES-1] }: a full
 * frame ({@link #present}) re-records base and empties every patch; a partial
 * frame ({@link #presentPatch}) records only the damage into one patch node -
 * positioned at the damage's bounds, clipped to its rects, cleared there and
 * the host's culled ops replayed - which HWUI draws over base and the patches
 * below it, so only that node changes. Which node, and which nodes to empty,
 * the native side decides (hosts/shared/android/patch_pool_android.h). On the
 * software path every frame is replayed into a bitmap the size of the surface
 * that this target keeps (so it always holds the whole current frame), and
 * Surface.lockCanvas(dirty) gets the damage's bounds, or the larger rect it
 * hands back, copied from it.
 *
 * Partial frames rely on the retained content: what the surface shows is the
 * last full frame plus every presented patch since. {@link #canPatch} vouches
 * for that and names it by a generation; any change that could break it - a
 * new surface, a size change, a rebind, a switch between GPU and software, a
 * frame that was recorded and then not presented - invalidates it, and the
 * next frame is full.
 */
public final class NeuiSurfaceTarget {
  static final String TAG = "neui";

  // backends/hwui/hwui_backend.h PresentStatus.
  static final int PRESENT_OK = 0, PRESENT_NO_SURFACE = 1, PRESENT_FAILED = 2, PRESENT_DROPPED = 3;

  /** Patch nodes per target: neui_detail::k_patch_slots_max (patch_pool_android.h). */
  static final int MAX_PATCHES = 32;

  /** Set from the intent extra NEUI_ANDROID_RENDER=software before the first frame. */
  static volatile boolean forceSoftware;

  /** HardwareRenderers alive in the process (the device tests read it, Stage 4). */
  static final java.util.concurrent.atomic.AtomicInteger liveRenderers =
      new java.util.concurrent.atomic.AtomicInteger();

  /**
   * Test hook (tests/android, by reflection; never set by the glue): the next
   * this many frames are recorded and then reported dropped without being
   * drawn - what SYNC_FRAME_DROPPED does to a recorded frame.
   */
  static volatile int testDropRecorded;

  /**
   * Test hooks (tests/android RepaintHarness, by reflection; never set by the
   * glue). testTrackRects: every presented partial frame appends its damage
   * rects to {@link #trackedRects} (the harness clears it per step).
   * testFreshTree: the next full frame builds a new tree (new root, base and
   * patch nodes), so a full frame can be compared with one drawn from a tree
   * that never held a patch.
   */
  static volatile boolean testTrackRects, testFreshTree;

  /**
   * Test hook (tests/android ShaderGpuSmoke; never set by the glue): the
   * renderer is made translucent, so a frame drawn into an ImageReader keeps
   * its alpha and can be compared byte for byte, premultiplied.
   */
  static volatile boolean testTranslucent;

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
  private RenderNode root, base;
  private final RenderNode[] patches = new RenderNode[MAX_PATCHES];
  private final boolean[] patchLive = new boolean[MAX_PATCHES];
  private boolean software, loggedSoftware;
  private int lostInARow;
  // Bumped for every new native surface (guarded by lock); a fallback to
  // software holds for the generation it happened in.
  private int generation, softwareGeneration = -1;
  private volatile boolean lastHardware;

  // The software path's copy of the whole frame (neui thread).
  private Bitmap backing, scratch;
  private Canvas backingCanvas, scratchCanvas;
  private final Rect part = new Rect();
  private final Paint blit = new Paint();
  private final Rect dirty = new Rect();

  // The retained content (guarded by lock): valid while the surface shows the
  // last full frame plus every patch presented since, on the surface
  // generation, size and path recorded here. retainedGen names it for the
  // native side (canPatch -> presentPatch).
  // retainedValid is written by the neui thread only (also outside the lock,
  // to drop it without waiting - see loseRetained); volatile for that.
  private volatile boolean retainedValid;
  private boolean retainedSoftware;
  private int retainedGen, retainedSurfaceGen, retainedW, retainedH;

  // Counters for the device tests and NEUI_DEBUG_PAINT_STATS (neui thread
  // writes, the harness reads by reflection). Nanoseconds; "ops" in ints of
  // the command buffer (its text half is counted natively, tag neui-paint).
  volatile long statFull, statPartial, statPatchRefused, statPatchesEmptied;
  volatile long statOpsFull, statOpsPartial;
  volatile long statReplayNsFull, statReplayNsPartial, statDrawNsFull, statDrawNsPartial;
  volatile int lastKind;   // 1 = full, 2 = partial (last frame presented)
  volatile int lastSlot = -1;
  // Test only (testTrackRects): the damage rects (x, y, w, h, device px) of
  // every partial frame presented since the harness last cleared it.
  volatile int[] trackedRects;
  private long statsLogNs;
  private long[] statsLogged = new long[12];
  // NEUI_DEBUG_PAINT_STATS also counts what the neui thread allocates on the
  // Java heap between two presented frames (client code, JNI calls and the
  // replay alike: ART's per-thread allocation counter) and the GCs per
  // second. Counting is on only with the switch.
  private long allocObjs, allocBytes;
  private int allocCount0 = -1, allocSize0;
  private long gcCount0 = -1;
  // Read at the first frame, not at class load: the intent's NEUI_* extras
  // become environment variables in NeuiActivity.onCreate, possibly after
  // this class was loaded.
  private static int statsLog = -1;

  public NeuiSurfaceTarget() {
    blit.setBlendMode(BlendMode.SRC);   // a copy: the backing's pixels replace the buffer's
  }

  private static boolean flag(String name) {
    String v = Os.getenv(name);
    return v != null && !v.isEmpty() && !v.startsWith("0");
  }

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

  // Caller holds the lock: the path the next frame takes.
  private boolean softwareNowLocked() {
    return forceSoftware || (software && softwareGeneration == generation);
  }

  /** canPatch's flag: the frame goes to the software path (patches cost nothing there). */
  static final int PATCH_SOFTWARE = 1 << 30;

  /**
   * The generation of the retained content when a partial frame of a
   * `w` x `h` px surface can be drawn over it now (| PATCH_SOFTWARE on the
   * software path), else -1 (the native side paints a full frame). Called by
   * set_frame_damage.
   */
  int canPatch(int w, int h) {
    synchronized (lock) {
      if (!retainedValid || !valid || surface == null || destroyPending) return -1;
      if (width != w || height != h || retainedW != w || retainedH != h) return -1;
      if (retainedSurfaceGen != generation) return -1;
      boolean sw = softwareNowLocked();
      if (sw != retainedSoftware) return -1;
      if (sw ? backing == null : (renderer == null || rebind || boundSurface != surface)) return -1;
      return sw ? (retainedGen | PATCH_SOFTWARE) : retainedGen;
    }
  }

  // Caller holds the lock.
  private void retainLocked(int surfaceGen, int w, int h, boolean sw) {
    retainedValid = true;
    retainedGen = (retainedGen + 1) & 0x3fffffff;
    retainedSurfaceGen = surfaceGen;
    retainedW = w;
    retainedH = h;
    retainedSoftware = sw;
  }

  // No lock: only this (the neui) thread ever sets retainedValid, and a
  // surfaceDestroyed may be waiting for the lock (destroyPending) - the
  // Stage 0 rule is to back off then, not to queue behind it.
  private void loseRetained() {
    retainedValid = false;
  }

  private void trackRects(int[] patch, int nr) {
    if (!testTrackRects) return;
    int[] old = trackedRects;
    int n0 = old == null ? 0 : old.length;
    int[] t = old == null ? new int[nr * 4] : java.util.Arrays.copyOf(old, n0 + nr * 4);
    System.arraycopy(patch, 8, t, n0, nr * 4);
    trackedRects = t;
  }

  // The root lists base and every patch node once; what changes per frame is
  // the nodes' own display lists.
  private void ensureTree(int w, int h) {
    if (root != null) return;
    root = new RenderNode("neui");
    base = new RenderNode("neui-base");
    for (int i = 0; i < MAX_PATCHES; ++i) {
      patches[i] = new RenderNode("neui-patch");
      patchLive[i] = false;
    }
    RecordingCanvas rc = root.beginRecording(w, h);
    try {
      rc.drawRenderNode(base);
      for (RenderNode p : patches) rc.drawRenderNode(p);
    } finally {
      root.endRecording();
    }
  }

  /** Draws one full frame: the command buffer from hwui_backend.cpp. */
  int present(int[] ops, int n, char[] text, long vsyncNanos) {
    // A surfaceDestroyed is waiting for the lock - possibly for an older
    // view's Surface, which this frame does not draw into. Retry at the next
    // vsync: when it is the current surface, the next present sees !valid
    // and its EV_SURFACE_LOST record follows anyway.
    if (destroyPending) { loseRetained(); return PRESENT_DROPPED; }
    int w, h, gen;
    boolean sw;
    synchronized (lock) {
      retainedValid = false;   // base is about to change
      if (software && softwareGeneration != generation) {
        software = false;   // a new native surface: the GPU path again
        lostInARow = 0;
      }
      if (!valid) return PRESENT_NO_SURFACE;
      w = width;
      h = height;
      gen = generation;
      sw = softwareNowLocked();
      if (sw) {
        if (renderer != null) dropRendererLocked();   // the GPU producer goes first
        return presentSoftwareLocked(ops, n, text, null, gen);
      }
    }
    // The GPU path again: the software path's bitmaps are not needed.
    freeSoftwareBitmaps();
    boolean newTree = false;
    if (testFreshTree && root != null) {
      testFreshTree = false;
      root = null;   // the old nodes go with it (HWUI keeps what it still draws)
    }
    if (root == null) newTree = true;
    ensureTree(w, h);
    // Recorded outside the lock: a RenderNode is not tied to the surface.
    long t0 = System.nanoTime();
    boolean ok;
    NeuiRenderer.shaderMissed = false;
    try {
      RecordingCanvas c = base.beginRecording(w, h);
      try {
        ok = NeuiRenderer.replay(c, ops, n, text);
        lastHardware = c.isHardwareAccelerated();
      } finally {
        base.endRecording();
      }
    } catch (RuntimeException e) {
      Log.w(TAG, "recording a frame failed", e);
      ok = false;
    }
    long t1 = System.nanoTime();
    int emptied = 0;
    for (int i = 0; i < MAX_PATCHES; ++i) {
      if (!patchLive[i]) continue;
      patches[i].discardDisplayList();
      patchLive[i] = false;
      ++emptied;
    }
    if (NeuiRenderer.shaderMissed) {
      // A shader draw could not be recorded (NeuiShaders.draw): the frame is
      // incomplete, so it is not synced - nothing incomplete reaches the
      // screen. Reported dropped: the next frame is full, and the native side
      // keeps the program that failed on the CPU from then on.
      NeuiRenderer.shaderMissed = false;
      return PRESENT_DROPPED;
    }
    if (testDropRecorded > 0) { --testDropRecorded; return PRESENT_DROPPED; }
    if (destroyPending) return PRESENT_DROPPED;
    synchronized (lock) {
      if (!valid || surface == null) return PRESENT_NO_SURFACE;
      try {
        if (renderer == null) {
          renderer = new HardwareRenderer();
          if (testTranslucent) renderer.setOpaque(false);
          liveRenderers.incrementAndGet();
          renderer.setContentRoot(root);
          rebind = true;
        } else if (newTree) {
          renderer.setContentRoot(root);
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
        return presentSoftwareLocked(ops, n, text, null, generation);
      }
      // Base takes the surface's size as it is NOW, like root, not the size
      // it was recorded for: a rotation that lands between the two would
      // otherwise clip this frame to the old size and leave the rest of the
      // surface undrawn until the next frame (the size change's own full
      // frame follows at once; the device smoke test caught the one in
      // between, 1320 empty rows after a rotation). The recorded size is
      // what canPatch compares, so no partial frame is drawn over this one.
      base.setPosition(0, 0, width, height);
      root.setPosition(0, 0, width, height);
      int sync = syncLocked(vsyncNanos);
      if (sync == -1) {
        Log.w(TAG, "HWUI keeps losing a valid surface, drawing in software");
        dropRendererLocked();
        software = true;
        softwareGeneration = generation;
        return presentSoftwareLocked(ops, n, text, null, generation);
      }
      if (sync != PRESENT_OK) return sync;
      if (!ok) return PRESENT_FAILED;
      // The tree now holds exactly this frame. A size or surface that changed
      // while it was recorded is caught by canPatch (gen, w, h are the ones
      // it was recorded for).
      retainLocked(gen, w, h, false);
    }
    long t2 = System.nanoTime();
    noteFrame(false, -1, n, t1 - t0, t2 - t1, emptied);
    return PRESENT_OK;
  }

  // Caller holds the lock and has a renderer bound to `surface`. PRESENT_OK,
  // PRESENT_NO_SURFACE, PRESENT_DROPPED, or -1: HWUI keeps losing a surface
  // that says it is valid (the caller falls back to software).
  private int syncLocked(long vsyncNanos) {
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
      return -1;
    }
    lostInARow = 0;
    if ((sync & HardwareRenderer.SYNC_CONTEXT_IS_STOPPED) != 0) return PRESENT_NO_SURFACE;
    // Dropped (HWUI skipped the frame): the platform paints it again.
    if ((sync & HardwareRenderer.SYNC_FRAME_DROPPED) != 0) return PRESENT_DROPPED;
    return PRESENT_OK;
  }

  /**
   * Draws one partial frame over the retained content. `patch` (from
   * hwui_backend.cpp upload_patch): slot, empty mask, generation, bounds x, y,
   * w, h, rect count, then x, y, w, h per rect - device px. Anything that
   * makes the retained content doubtful returns PRESENT_DROPPED, and the
   * platform paints a full frame at the next vsync.
   */
  int presentPatch(int[] ops, int n, char[] text, long vsyncNanos, int[] patch, int plen) {
    if (destroyPending) { loseRetained(); return PRESENT_DROPPED; }
    if (plen < 8 || patch[7] < 1 || plen < 8 + patch[7] * 4) { loseRetained(); return PRESENT_FAILED; }
    final int slot = patch[0], mask = patch[1], gen = patch[2] & ~PATCH_SOFTWARE;
    final int bx = patch[3], by = patch[4], bw = patch[5], bh = patch[6], nr = patch[7];
    if (slot < 0 || slot >= MAX_PATCHES || bw <= 0 || bh <= 0) { loseRetained(); return PRESENT_FAILED; }
    synchronized (lock) {
      if (!valid || surface == null) { retainedValid = false; return PRESENT_NO_SURFACE; }
      if (!retainedValid || retainedGen != gen || retainedSurfaceGen != generation
          || retainedW != width || retainedH != height || softwareNowLocked() != retainedSoftware) {
        retainedValid = false;
        ++statPatchRefused;
        return PRESENT_DROPPED;
      }
      if (retainedSoftware) return presentSoftwareLocked(ops, n, text, patch, generation);
      if (renderer == null || rebind || boundSurface != surface) {
        retainedValid = false;
        ++statPatchRefused;
        return PRESENT_DROPPED;
      }
    }
    // Recorded outside the lock, as a full frame. The node sits at the
    // damage's bounds; its content is drawn in surface coordinates (an
    // integer translation, exact) and clipped to the rects.
    RenderNode node = patches[slot];
    // Live from here on: whatever the recording leaves in the node (also
    // after a throw) is drawn above base until a full frame empties it.
    patchLive[slot] = true;
    node.setPosition(bx, by, bx + bw, by + bh);
    long t0 = System.nanoTime();
    boolean ok;
    try {
      RecordingCanvas c = node.beginRecording(bw, bh);
      try {
        c.translate(-bx, -by);
        NeuiRenderer.originX = -bx;
        NeuiRenderer.originY = -by;
        NeuiRenderer.shaderMissed = false;
        try {
          ok = replayClipped(c, ops, n, text, patch, nr);
        } finally {
          NeuiRenderer.originX = 0;
          NeuiRenderer.originY = 0;
        }
        lastHardware = c.isHardwareAccelerated();
      } finally {
        node.endRecording();
      }
    } catch (RuntimeException e) {
      Log.w(TAG, "recording a partial frame failed", e);
      ok = false;
    }
    long t1 = System.nanoTime();
    if (!ok) { loseRetained(); return PRESENT_FAILED; }
    if (NeuiRenderer.shaderMissed) {
      // As in present: an incomplete patch is not synced.
      NeuiRenderer.shaderMissed = false;
      loseRetained();
      return PRESENT_DROPPED;
    }
    int emptied = 0;
    for (int i = 0; i < MAX_PATCHES; ++i) {
      if (i == slot || (mask & (1 << i)) == 0 || !patchLive[i]) continue;
      patches[i].discardDisplayList();
      patchLive[i] = false;
      ++emptied;
    }
    if (testDropRecorded > 0) { --testDropRecorded; loseRetained(); return PRESENT_DROPPED; }
    if (destroyPending) { loseRetained(); return PRESENT_DROPPED; }
    synchronized (lock) {
      // The tree changed: from here on only a presented frame keeps it valid.
      retainedValid = false;
      if (!valid || surface == null) return PRESENT_NO_SURFACE;
      if (renderer == null || rebind || boundSurface != surface || generation != retainedSurfaceGen
          || width != retainedW || height != retainedH) {
        ++statPatchRefused;
        return PRESENT_DROPPED;
      }
      int sync = syncLocked(vsyncNanos);
      if (sync == -1) {
        // The next frame is full; it goes to software.
        Log.w(TAG, "HWUI keeps losing a valid surface, drawing in software");
        dropRendererLocked();
        software = true;
        softwareGeneration = generation;
        return PRESENT_DROPPED;
      }
      if (sync != PRESENT_OK) return sync;
      if (!ok) return PRESENT_FAILED;
      retainedValid = true;   // same generation: base + this patch
    }
    long t2 = System.nanoTime();
    trackRects(patch, nr);
    noteFrame(true, slot, n, t1 - t0, t2 - t1, emptied);
    return PRESENT_OK;
  }

  // The frame replayed once per damage rect (device px, surface
  // coordinates), each time clipped to that one rect. Not one clipPath over
  // their union: with a clip that is not a rect, Skia's GPU backend
  // antialiased the draws differently from a full frame (measured: the
  // partially covered pixel column of a fill's edge came out as background,
  // 946 px in one frame of two rects; most likely the stencil clip putting
  // the pass into multisampling). A rect clip is a scissor; with it the GPU
  // run matches full repaints up to the GPU's own frame-to-frame noise (Stage
  // 6 results). The clear at the start of the frame makes a pixel two rects
  // share (outward rounding) come out the same from either pass.
  private static boolean replayClipped(Canvas c, int[] ops, int n, char[] text, int[] patch, int nr) {
    boolean ok = true;
    for (int k = 0; k < nr; ++k) {
      int o = 8 + k * 4;
      int save = c.save();
      try {
        c.clipRect(patch[o], patch[o + 1], patch[o] + patch[o + 2], patch[o + 1] + patch[o + 3]);
        ok &= NeuiRenderer.replay(c, ops, n, text);
      } finally {
        c.restoreToCount(save);
      }
    }
    return ok;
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
    retainedValid = false;   // the next frame may take the other path
  }

  /**
   * The software path. Caller holds the lock and has checked `valid`. The
   * frame is replayed into `backing` (the whole current frame, kept between
   * frames; a partial frame by way of `scratch`, see below) and copied to the
   * Surface: all of it for a full frame (`patch` ==
   * null); for a partial one only the rect lockCanvas hands back - the
   * damage's bounds, or more when the Surface cannot keep the rest (a new
   * buffer), which the backing covers either way.
   */
  private int presentSoftwareLocked(int[] ops, int n, char[] text, int[] patch, int gen) {
    if (!loggedSoftware) {
      Log.i(TAG, "drawing in software (Surface.lockCanvas)");
      loggedSoftware = true;
    }
    final int w = width, h = height;
    retainedValid = false;
    if (patch == null && (backing == null || backing.getWidth() != w || backing.getHeight() != h)) {
      freeSoftwareBitmaps();
      try {
        backing = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        backingCanvas = new Canvas(backing);
      } catch (RuntimeException e) {
        Log.w(TAG, "software backing " + w + "x" + h + " failed: " + e);
        return PRESENT_FAILED;
      }
    }
    if (backing == null || backing.getWidth() != w || backing.getHeight() != h) {
      ++statPatchRefused;
      return PRESENT_DROPPED;
    }
    long t0 = System.nanoTime();
    boolean ok;
    NeuiRenderer.shaderMissed = false;
    if (patch == null) {
      int save = backingCanvas.save();
      try {
        ok = NeuiRenderer.replay(backingCanvas, ops, n, text);
      } finally {
        backingCanvas.restoreToCount(save);
      }
    } else {
      // Not clipped to the damage: Skia's raster path filler picks its
      // antialiasing method by whether the clip contains the path (measured:
      // an arc stroke cut by a damage rect came out up to 25 levels off at
      // its edge, 78 px). So the partial frame - the host's culled ops, which
      // reach every pixel of the damage - is replayed unclipped into a
      // scratch bitmap, and only the damage rects are copied into the backing.
      if (scratch == null || scratch.getWidth() != w || scratch.getHeight() != h) {
        if (scratch != null) scratch.recycle();
        scratch = null;
        scratchCanvas = null;
        try {
          scratch = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
          scratchCanvas = new Canvas(scratch);
        } catch (RuntimeException e) {
          Log.w(TAG, "software scratch " + w + "x" + h + " failed: " + e);
          return PRESENT_FAILED;
        }
      }
      int save = scratchCanvas.save();
      try {
        ok = NeuiRenderer.replay(scratchCanvas, ops, n, text);
      } finally {
        scratchCanvas.restoreToCount(save);
      }
      for (int k = 0; k < patch[7]; ++k) {
        int o = 8 + k * 4;
        part.set(patch[o], patch[o + 1], patch[o] + patch[o + 2], patch[o + 1] + patch[o + 3]);
        backingCanvas.drawBitmap(scratch, part, part, blit);
      }
    }
    long t1 = System.nanoTime();
    if (NeuiRenderer.shaderMissed) {
      // Recorded for the GPU, replayed in software (the fallback came in
      // between): its GPU shaders are missing, so the frame is not posted at
      // all. Reported dropped - the next frame is full, with the CPU
      // executor's images. (The backing holds the incomplete frame, but the
      // retained content is already invalid, so it is replaced in full.)
      NeuiRenderer.shaderMissed = false;
      return PRESENT_DROPPED;
    }
    Canvas c;
    try {
      if (patch != null) {
        dirty.set(patch[3], patch[4], patch[3] + patch[5], patch[4] + patch[6]);
        c = surface.lockCanvas(dirty);   // may grow `dirty`
      } else {
        dirty.set(0, 0, w, h);
        c = surface.lockCanvas(null);
      }
    } catch (RuntimeException e) {
      Log.w(TAG, "lockCanvas failed: " + e);
      return PRESENT_FAILED;
    }
    try {
      c.drawBitmap(backing, dirty, dirty, blit);
      lastHardware = c.isHardwareAccelerated();
    } finally {
      surface.unlockCanvasAndPost(c);
    }
    if (!ok) return PRESENT_FAILED;
    if (patch == null) retainLocked(gen, w, h, true);
    else {
      retainedValid = true;
      trackRects(patch, patch[7]);
    }
    long t2 = System.nanoTime();
    noteFrame(patch != null, patch != null ? patch[0] : -1, n, t1 - t0, t2 - t1, 0);
    return PRESENT_OK;
  }

  // The first frame the process presents: one log line with the time since
  // the process started (cold start to first frame, Stage 9).
  private static boolean firstFrameLogged;

  private void noteFrame(boolean partial, int slot, int n, long replayNs, long drawNs, int emptied) {
    if (!firstFrameLogged) {
      firstFrameLogged = true;
      Log.i(TAG, "first frame presented " + (android.os.SystemClock.elapsedRealtime()
          - android.os.Process.getStartElapsedRealtime()) + " ms after the process started");
    }
    if (partial) {
      ++statPartial;
      statOpsPartial += n;
      statReplayNsPartial += replayNs;
      statDrawNsPartial += drawNs;
    } else {
      ++statFull;
      statOpsFull += n;
      statReplayNsFull += replayNs;
      statDrawNsFull += drawNs;
    }
    statPatchesEmptied += emptied;
    lastKind = partial ? 2 : 1;
    lastSlot = slot;
    if (statsLog < 0) statsLog = flag("NEUI_DEBUG_PAINT_STATS") ? 1 : 0;
    if (statsLog == 1) {
      countAllocations();
      statsLog();
      // Whatever the log line allocated is not the next frame's.
      allocCount0 = Debug.getThreadAllocCount();
      allocSize0 = Debug.getThreadAllocSize();
    }
  }

  @SuppressWarnings("deprecation")   // ART still counts; the only per-thread counter
  private void countAllocations() {
    if (allocCount0 < 0) {
      Debug.startAllocCounting();
      allocCount0 = Debug.getThreadAllocCount();
      allocSize0 = Debug.getThreadAllocSize();
      return;
    }
    allocObjs += Debug.getThreadAllocCount() - allocCount0;
    allocBytes += Debug.getThreadAllocSize() - allocSize0;
  }

  private static long gcCount() {
    try {
      return Long.parseLong(Debug.getRuntimeStat("art.gc.gc-count"));
    } catch (RuntimeException e) {
      return -1;
    }
  }

  private void statsLog() {
    long now = System.nanoTime();
    if (statsLogNs == 0) {
      statsLogNs = now;
      snapshot(statsLogged);
      allocObjs = allocBytes = 0;
      gcCount0 = gcCount();
      return;
    }
    if (now - statsLogNs < 1_000_000_000L) return;
    long[] cur = new long[statsLogged.length];
    snapshot(cur);
    long full = cur[0] - statsLogged[0], part = cur[1] - statsLogged[1];
    long gc = gcCount();
    Log.i("neui-paint", String.format(java.util.Locale.ROOT,
        "frame %d: %d full (avg %.0f ints, replay %.2f ms, draw %.2f ms), "
        + "%d partial (avg %.0f ints, replay %.2f ms, draw %.2f ms), %d patches emptied, %d refused at present; "
        + "java heap on the neui thread: %.1f objects / %.0f B per frame; %d GC",
        frameId, full, avg(cur[4] - statsLogged[4], full), ms(cur[6] - statsLogged[6], full),
        ms(cur[8] - statsLogged[8], full), part, avg(cur[5] - statsLogged[5], part),
        ms(cur[7] - statsLogged[7], part), ms(cur[9] - statsLogged[9], part),
        cur[3] - statsLogged[3], cur[2] - statsLogged[2],
        avg(allocObjs, full + part), avg(allocBytes, full + part), gc - gcCount0));
    statsLogged = cur;
    statsLogNs = now;
    allocObjs = allocBytes = 0;
    gcCount0 = gc;
  }

  private void snapshot(long[] out) {
    out[0] = statFull; out[1] = statPartial; out[2] = statPatchRefused; out[3] = statPatchesEmptied;
    out[4] = statOpsFull; out[5] = statOpsPartial; out[6] = statReplayNsFull; out[7] = statReplayNsPartial;
    out[8] = statDrawNsFull; out[9] = statDrawNsPartial;
  }

  private static double avg(long sum, long n) { return n > 0 ? (double) sum / n : 0; }
  private static double ms(long ns, long n) { return n > 0 ? ns / 1e6 / n : 0; }

  boolean lastFrameHardware() {
    return lastHardware;
  }

  /**
   * Whether the frame being recorded goes to the GPU path, so its shader
   * draws may be RuntimeShaders (Stage 8). Asked by the native side once a
   * frame, at its first shader draw; the software path (forced, or the
   * fallback) gets the CPU executor's images. A fallback that happens after
   * the answer is caught at the replay (NeuiRenderer.shaderMissed), and so
   * is a stale read here: no lock (the neui thread writes `software`, and a
   * new surface generation only ever turns the GPU path back on), so this
   * costs nothing against a surfaceDestroyed waiting for the lock.
   */
  boolean shadersOnGpu() {
    return !(forceSoftware || (software && softwareGeneration == generation));
  }

  /** The frame's render context is going: drop the renderer, keep the surface. */
  void releaseRenderer() {
    synchronized (lock) {
      dropRendererLocked();
    }
    root = null;
    base = null;
    for (int i = 0; i < MAX_PATCHES; ++i) { patches[i] = null; patchLive[i] = false; }
    freeSoftwareBitmaps();
  }

  // The software path's two surface-sized bitmaps. Only ever drawn into
  // software canvases, synchronously (no display list holds them), so they
  // can be recycled at once.
  private void freeSoftwareBitmaps() {
    if (backing != null) backing.recycle();
    if (scratch != null) scratch.recycle();
    backing = null;
    backingCanvas = null;
    scratch = null;
    scratchCanvas = null;
  }
}
