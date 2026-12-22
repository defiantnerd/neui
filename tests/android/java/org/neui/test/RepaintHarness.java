package org.neui.test;

import android.app.Activity;
import android.app.Instrumentation;
import android.app.UiAutomation;
import android.content.Intent;
import android.graphics.Bitmap;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.ParcelFileDescriptor;
import android.os.SystemClock;
import android.util.Log;
import android.view.PixelCopy;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.zip.CRC32;

/**
 * The Android partial-repaint harness (plans/android-host.md, Stage 6): runs in
 * the process of the test-only client tests/android/repaint_client.cpp, changes
 * one thing at a time through the client's command file, and asks ANDROID what
 * the surface shows: after each frame PixelCopy of the SurfaceView, then a full
 * repaint of the same state requested, then PixelCopy again - the two must be
 * identical, every pixel. Whether a frame really was partial comes from the
 * glue's own counters (org.neui.NeuiSurfaceTarget, by reflection: this APK does
 * not link the glue), which count base records and patch records.
 *
 * Covered: one cell at the frame's corner, the same cell again and again (the
 * patch slot reused), the right and bottom edges, two rects in one frame,
 * damage under and of a half-transparent overlay, a label's text and a knob,
 * chains of partial frames compared only at their end (patches stacked,
 * ordered by overlap, covered ones emptied, the pool's bounds forcing a full
 * frame in the middle), every cell on its own, a frame recorded
 * and then dropped (the glue's test hook) followed by a full one, Home + return
 * mid-sequence (surface loss), font scale 1.3, density 320, landscape, and a
 * non-modal DIALOG's own surface and tree.
 *
 * Arguments: `-e mode gpu` (default), `software` (the client launched with
 * NEUI_ANDROID_RENDER=software: Surface.lockCanvas) or `fullrepaint`
 * (NEUI_DEBUG_FULL_REPAINT=1: no partial frame may happen; the full repaints'
 * CRCs must equal those of the last `gpu` run, which wrote them to the client's
 * external files directory).
 *
 * Settings it changes (rotation, font scale, density) are snapshotted and put
 * back in a finally; tests/android/instrument_run.sh restores them again.
 */
public final class RepaintHarness extends Instrumentation {
  static final String TAG = "neui-harness";
  static final String PKG = "org.neui.tests.repaint_client";

  private final StringBuilder report = new StringBuilder();
  private int failures;
  private Bundle args;
  private String mode;
  private HandlerThread copyThread;
  private Handler copyHandler;
  private Activity activity;
  private File cmdFile;
  private int seq;
  private int compared, identical, partialSteps;
  private final ArrayList<String> crcs = new ArrayList<>();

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
    args = arguments;
    start();
  }

  @Override public void onStart() {
    super.onStart();
    copyThread = new HandlerThread("neui-harness-copy");
    copyThread.start();
    copyHandler = new Handler(copyThread.getLooper());
    String accel = null, user = null, font = null, density = null;
    try {
      accel = shell("settings get system accelerometer_rotation").trim();
      user = shell("settings get system user_rotation").trim();
      font = shell("settings get system font_scale").trim();
      density = densityOverride();
      densityOverrideOrNone = density;
      say("snapshot: accelerometer_rotation=" + accel + " user_rotation=" + user + " font_scale=" + font
          + " density override=" + (density.isEmpty() ? "none" : density));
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
        if (font != null && !font.equals(shell("settings get system font_scale").trim())) {
          if (font.isEmpty() || font.equals("null")) shell("settings delete system font_scale");
          else shell("settings put system font_scale " + font);
        }
        if (density != null && !density.equals(densityOverride()))
          shell(density.isEmpty() ? "wm density reset" : "wm density " + density);
        say("restored the settings");
      } catch (Throwable t) {
        check(false, "restoring the settings threw " + t);
      }
      copyThread.quitSafely();
    }
    say(failures == 0 ? "HARNESS PASS" : "HARNESS FAIL (" + failures + ")");
    Bundle result = new Bundle();
    result.putString(REPORT_KEY_STREAMRESULT, report.toString());
    finish(failures == 0 ? Activity.RESULT_OK : Activity.RESULT_CANCELED, result);
  }

  private String densityOverride() throws Exception {
    for (String l : shell("wm density").split("\n"))
      if (l.startsWith("Override density:")) return l.substring("Override density:".length()).trim();
    return "";
  }

  // ---- The run ---------------------------------------------------------------

  private void run() throws Exception {
    mode = args.getString("mode", "gpu");
    say("mode " + mode);
    String gles = "";
    for (String l : shell("dumpsys SurfaceFlinger").split("\n"))
      if (l.trim().startsWith("GLES:")) { gles = l.trim(); break; }
    // Only on request (-e gpu_pixels report): by default they assert everywhere.
    gpuPixelsReportOnly = mode.equals("gpu") && gles.contains("SwiftShader")
        && "report".equals(args.getString("gpu_pixels", ""));
    if (gpuPixelsReportOnly)
      say("NOTE: the GPU is SwiftShader (" + gles + "): GPU pixel comparisons are reported, not asserted");
    else if (mode.equals("gpu") && gles.contains("SwiftShader"))
      say("NOTE: the GPU is SwiftShader (" + gles + "): GPU pixel comparisons assert (-e gpu_pixels report to only report)");
    UiAutomation ua = getUiAutomation();
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    shell("logcat -c");
    cmdFile = new File(getTargetContext().getFilesDir(), "repaint-cmd");
    cmdFile.delete();
    Intent launch = new Intent(Intent.ACTION_MAIN);
    launch.setClassName(PKG, "org.neui.NeuiActivity");
    launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
    launch.putExtra("neui.args", new String[] { cmdFile.getAbsolutePath() });
    if (mode.equals("software")) launch.putExtra("NEUI_ANDROID_RENDER", "software");
    if (mode.equals("fullrepaint")) launch.putExtra("NEUI_DEBUG_FULL_REPAINT", "1");
    activity = startActivitySync(launch);
    waitForIdleSync();
    check(waitFor(() -> surfaceValid(activity), 5000), "the client's surface is up");
    check(waitFor(() -> stat(mainTarget(), "statFull") > 0, 8000), "the client painted its first frame");
    SystemClock.sleep(600);
    Object t = mainTarget();
    settle(t);   // the start's frames (insets, a RESIZE) are over before the first step
    say("first frame: hardware canvas " + call(t, "lastFrameHardware"));
    if (mode.equals("software"))
      check(Boolean.FALSE.equals(call(t, "lastFrameHardware")), "software mode: the canvas is not hardware accelerated");
    else
      check(Boolean.TRUE.equals(call(t, "lastFrameHardware")), "the canvas is hardware accelerated");

    setStaticBool("testTrackRects", true);
    long full0 = stat(t, "statFull"), part0 = stat(t, "statPartial");
    basics();
    chains();
    poolFill();
    freshTree("after every cell in turn");
    droppedFrame();
    freshTree("after the dropped frame");
    surfaceLoss();
    fontScale();
    density();
    landscape();
    dialog();
    freshTree("at the end");

    t = mainTarget();
    long full = stat(t, "statFull") - full0, part = stat(t, "statPartial") - part0;
    say(String.format(Locale.ROOT, "main frame: %d full, %d partial frames presented; %d patches emptied, %d refused at present",
        full, part, stat(t, "statPatchesEmptied"), stat(t, "statPatchRefused")));
    say(String.format(Locale.ROOT,
        "per frame: full %.0f ints, replay %.3f ms, draw %.3f ms; partial %.0f ints, replay %.3f ms, draw %.3f ms",
        avg(stat(t, "statOpsFull"), stat(t, "statFull")), ms(stat(t, "statReplayNsFull"), stat(t, "statFull")),
        ms(stat(t, "statDrawNsFull"), stat(t, "statFull")),
        avg(stat(t, "statOpsPartial"), stat(t, "statPartial")), ms(stat(t, "statReplayNsPartial"), stat(t, "statPartial")),
        ms(stat(t, "statDrawNsPartial"), stat(t, "statPartial"))));
    if (!strict()) judgePending();
    pixelCheck(compared > 0 && identical == compared, "every partial frame equals its full repaint ("
          + identical + " of " + compared + (strict() ? ", exactly" : ", up to the GPU's own noise") + ")");
    if (mode.equals("fullrepaint")) {
      check(part == 0, "NEUI_DEBUG_FULL_REPAINT=1: no partial frame (" + part + ")");
      crossCheck();
    } else {
      check(partialSteps >= 20, "the steps were partial frames (" + partialSteps + " steps)");
      writeCrcs();
    }
  }

  // ---- Steps -------------------------------------------------------------------

  // One command, its frame copied; then a full repaint of the same state,
  // copied; the two compared. `expectPartial`: the frame must have been a
  // partial one (a patch record), else it is only reported.
  private void step(String what, String cmd, boolean expectPartial) throws Exception {
    stepOn(what, cmd, expectPartial, mainTarget(), () -> surfaceView(currentActivity()));
  }

  interface SvSource { SurfaceView get(); }

  private void stepOn(String what, String cmd, boolean expectPartial, Object target, SvSource sv)
      throws Exception {
    checkPrevBase(target);
    long f0 = stat(target, "statFull"), p0 = stat(target, "statPartial");
    clearRects(target);
    send(cmd);
    boolean painted = waitFor(() -> stat(target, "statFull") + stat(target, "statPartial") > f0 + p0, 3000);
    settle(target);
    long f1 = stat(target, "statFull"), p1 = stat(target, "statPartial");
    boolean partial = p1 > p0 && f1 == f0;
    if (partial) ++partialSteps;
    int[] rects = p1 > p0 ? rectsOf(target) : null;   // every partial frame of the step
    Bitmap a = copy(sv.get());
    if (!painted || a == null) {
      check(false, what + ": a frame was painted and copied (painted " + painted + ")");
      return;
    }
    if (expectPartial && !mode.equals("fullrepaint"))
      check(partial, what + ": a partial frame (" + (p1 - p0) + " partial, " + (f1 - f0) + " full)");
    else
      say("  " + what + ": " + (p1 - p0) + " partial, " + (f1 - f0) + " full");
    send("full");
    check(waitFor(() -> stat(target, "statFull") > f1, 3000), what + ": the full repaint was painted");
    settle(target);
    Bitmap b = copy(sv.get());
    if (b == null) { check(false, what + ": PixelCopy of the full repaint"); return; }
    ++compared;
    final String surf = (target == mainTarget() ? "main " : "dialog ") + a.getWidth() + "x" + a.getHeight();
    outsideDamage(what, surf, a, b, rects, f1 == f0);
    int[] d = diff(a, b);
    if (d[0] == 0) {
      ++identical;
      say("ok:   " + what + ": identical to a full repaint (" + a.getWidth() + "x" + a.getHeight() + ")");
    } else if (strict()) {
      check(false, String.format(Locale.ROOT, "%s: %d px differ from a full repaint, first at %d,%d (%08x vs %08x)",
          what, d[0], d[1], d[2], d[3], d[4]));
      explain(a, b, prevFull);
      save(a, "fail-" + seq + "-partial.png");
      save(b, "fail-" + seq + "-full.png");
    } else {
      // Judged at the end, against all the noise the run has seen.
      say(String.format(Locale.ROOT, "  %s: %d px differ from a full repaint, first at %d,%d (%08x vs %08x)",
          what, d[0], d[1], d[2], d[3], d[4]));
      explain(a, b, prevFull);
      pending.add(new Pending(what, surf, diffPixels(a, b), a, b));
    }
    crcs.add(what + " " + crc(b));
    keepPrev(b, surf, target);
  }

  private Bitmap prevFull;
  private String prevSurf = "";
  private Object prevTarget;
  private long prevFrames;

  // The last full repaint's copy is the base the outside-damage check compares
  // with; it holds only while its target presents nothing else before the
  // next step (a slow emulator relaid the frame out between two steps once:
  // the window's insets changed, 550617 px moved).
  private void keepPrev(Bitmap b, String surf, Object target) {
    prevFull = b;
    prevSurf = surf;
    prevTarget = target;
    prevFrames = frames(target);
  }

  private void checkPrevBase(Object target) {
    if (prevFull == null || (prevTarget == target && frames(target) == prevFrames)) return;
    // (Another target's copy is no base either; outsideDamage compares
    // surfaces too, so only this case needs saying.)
    if (prevTarget == target)
      say("  (frames since the last full repaint's copy: no base for this step's outside-damage check)");
    prevFull = null;
  }

  private static long frames(Object target) {
    return stat(target, "statFull") + stat(target, "statPartial");
  }

  // Software rendering is exact: no pixel may differ. On the GPU (HWUI over
  // Skia) the same display list is not always rasterised to the same pixels:
  // Skia batches and reorders the draws of a whole frame, and a draw merged
  // with others is computed differently (vertices transformed on the CPU,
  // other coverage arithmetic). So a pixel whose content did not change can
  // still come out differently from frame to frame. Such pixels are collected
  // as `noise` (per surface: which pixels differed outside a frame's damage);
  // a GPU step passes when every pixel it differs in is one of them.
  private boolean strict() { return mode.equals("software"); }

  // SwiftShader (the emulator's software GPU, CI's renderer): its noise is
  // beyond the model below. Measured on API 36 (Vulkan SwiftShader under
  // ANGLE): full repaints of unchanged content differ in up to 12400 px,
  // a partial frame changes 9000-12700 px outside its damage by one level,
  // and a path cut by a patch's clip gets other edge coverage (474 px, up to
  // 69 levels, along the half-transparent overlay's border) - where the
  // host-GPU image and API 29's SwiftShader stay within the model. With
  // -e gpu_pixels report the GPU pixel comparisons are reported there, not
  // asserted; every structural check (partial frames taken, full repaints
  // painted) still asserts. Without it they assert.
  private boolean gpuPixelsReportOnly;

  private void pixelCheck(boolean ok, String what) {
    if (ok || !gpuPixelsReportOnly) { check(ok, what); return; }
    say("REPORT (SwiftShader): " + what);
  }

  static final class Pending {
    final String what, surf;
    final int[] px;      // differing pixel indices
    final Bitmap a, b;
    Pending(String what, String surf, int[] px, Bitmap a, Bitmap b) {
      this.what = what; this.surf = surf; this.px = px; this.a = a; this.b = b;
    }
  }
  private final ArrayList<Pending> pending = new ArrayList<>();
  private final java.util.HashMap<String, java.util.HashSet<Integer>> noise = new java.util.HashMap<>();

  private static int[] rectsOf(Object target) {
    try {
      java.lang.reflect.Field f = target.getClass().getDeclaredField("trackedRects");
      f.setAccessible(true);
      return (int[]) f.get(target);
    } catch (ReflectiveOperationException e) {
      return null;
    }
  }

  private static boolean insideRects(int x, int y, int[] rects) {
    for (int k = 0; k + 3 < rects.length; k += 4)
      if (x >= rects[k] && x < rects[k] + rects[k + 2] && y >= rects[k + 1] && y < rects[k + 1] + rects[k + 3])
        return true;
    return false;
  }

  // Pixel indices where x and y differ outside `rects`.
  private static ArrayList<Integer> differOutside(Bitmap x, Bitmap y, int[] rects) {
    ArrayList<Integer> out = new ArrayList<>();
    int w = x.getWidth(), h = x.getHeight();
    if (y.getWidth() != w || y.getHeight() != h) return out;
    int[] px = new int[w * h], py = new int[w * h];
    x.getPixels(px, 0, w, 0, 0, w, h);
    y.getPixels(py, 0, w, 0, 0, w, h);
    for (int i = 0; i < px.length; ++i)
      if (px[i] != py[i] && !insideRects(i % w, i / w, rects)) out.add(i);
    return out;
  }

  // At most this many pixels of a partial frame may differ, outside the
  // step's damage, from the full repaint before it (GPU only; the software
  // path must not differ at all). Measured: 0-4 px per step, 6 per run.
  static final int OUTSIDE_BOUND = 8;

  // Outside the damage of the step's partial frames (`rects`, all of them)
  // nothing changed since the previous full repaint `prevFull`:
  //  - the full repaint `b` differing from `prevFull` there is the GPU
  //    drawing the same content differently (two full frames: nothing of
  //    the patch logic is involved) - collected as noise, unbounded;
  //  - the partial frame `a` differing from `prevFull` there is what the
  //    patches put outside their damage. A few pixels are the same GPU
  //    noise (collected, up to OUTSIDE_BOUND); more is a failure of its own,
  //    whatever the comparison with `b` says.
  // `onlyPartial`: the step had no full frame of its own (else `a` is a full
  // frame and nothing here applies).
  private void outsideDamage(String what, String surf, Bitmap a, Bitmap b, int[] rects, boolean onlyPartial) {
    if (rects == null || !onlyPartial || prevFull == null || !prevSurf.equals(surf)) return;
    java.util.HashSet<Integer> set = noise.computeIfAbsent(surf, k -> new java.util.HashSet<>());
    ArrayList<Integer> nb = differOutside(prevFull, b, rects);
    set.addAll(nb);
    ArrayList<Integer> na = differOutside(prevFull, a, rects);
    int bound = strict() ? 0 : OUTSIDE_BOUND;
    if (na.size() > bound) {
      int w = a.getWidth(), first = na.get(0);
      pixelCheck(false, String.format(Locale.ROOT,
          "%s: the partial frame changed %d px outside its damage (at most %d allowed), first at %d,%d",
          what, na.size(), bound, first % w, first / w));
      save(a, "outside-" + seq + "-partial.png");
      save(prevFull, "outside-" + seq + "-before.png");
    } else {
      set.addAll(na);
    }
    if (!na.isEmpty() || !nb.isEmpty())
      say("  outside the damage: " + na.size() + " px (partial), " + nb.size() + " px (full repaint)");
  }

  private void clearRects(Object target) {
    try {
      java.lang.reflect.Field f = target.getClass().getDeclaredField("trackedRects");
      f.setAccessible(true);
      f.set(target, null);
    } catch (ReflectiveOperationException e) {
      throw new IllegalStateException(e);
    }
  }

  // A full frame from a tree that never held a patch (the glue's
  // testFreshTree hook) against the full repaint just before it, same state.
  // A full frame that left stale patches drawn above base differs here even
  // though each partial frame matched the full repaint that followed it.
  private void freshTree(String what) throws Exception {
    Object target = mainTarget();
    if (prevFull == null) {
      check(false, "fresh tree " + what + ": no full repaint to compare with");
      return;
    }
    Bitmap before = prevFull;
    String surf = "main " + before.getWidth() + "x" + before.getHeight();
    long f0 = stat(target, "statFull");
    setStaticBool("testFreshTree", true);
    send("full");
    check(waitFor(() -> stat(target, "statFull") > f0, 3000), "fresh tree " + what + ": a full frame");
    settle(target);
    Bitmap fresh = copy(surfaceView(currentActivity()));
    if (fresh == null) { check(false, "fresh tree " + what + ": PixelCopy"); return; }
    ++compared;
    int[] d = diff(before, fresh);
    if (d[0] == 0) {
      ++identical;
      say("ok:   fresh tree " + what + ": a full frame equals one from a tree that never held a patch");
    } else if (strict()) {
      check(false, String.format(Locale.ROOT, "fresh tree %s: %d px differ, first at %d,%d (%08x vs %08x)",
          what, d[0], d[1], d[2], d[3], d[4]));
    } else {
      say(String.format(Locale.ROOT, "  fresh tree %s: %d px differ, first at %d,%d (%08x vs %08x)",
          what, d[0], d[1], d[2], d[3], d[4]));
      pending.add(new Pending("fresh tree " + what, surf, diffPixels(before, fresh), before, fresh));
      save(before, "fresh-" + seq + "-before.png");
      save(fresh, "fresh-" + seq + "-fresh.png");
    }
    keepPrev(fresh, prevSurf, mainTarget());
  }

  private void setStaticBool(String field, boolean v) throws Exception {
    Class<?> c = Class.forName("org.neui.NeuiSurfaceTarget", true, activity.getClassLoader());
    java.lang.reflect.Field f = c.getDeclaredField(field);
    f.setAccessible(true);
    f.setBoolean(null, v);
  }

  private static int[] diffPixels(Bitmap a, Bitmap b) {
    int w = a.getWidth(), h = a.getHeight();
    if (b.getWidth() != w || b.getHeight() != h) return new int[] { -1 };
    int[] pa = new int[w * h], pb = new int[w * h];
    a.getPixels(pa, 0, w, 0, 0, w, h);
    b.getPixels(pb, 0, w, 0, 0, w, h);
    int n = 0;
    for (int i = 0; i < pa.length; ++i) if (pa[i] != pb[i]) ++n;
    int[] out = new int[n];
    n = 0;
    for (int i = 0; i < pa.length; ++i) if (pa[i] != pb[i]) out[n++] = i;
    return out;
  }

  // The GPU steps that differed, against the noise seen over the whole run.
  private void judgePending() {
    int total = 0;
    for (java.util.HashSet<Integer> s : noise.values()) total += s.size();
    say("GPU noise: " + total + " px (over " + noise.size() + " surface layouts) differed between renderings of unchanged content");
    for (Pending p : pending) {
      java.util.HashSet<Integer> set = noise.get(p.surf);
      int unexplained = 0, first = -1, maxd = 0, rounding = 0;
      for (int i : p.px) {
        int d = 256;
        if (i >= 0) {
          int w = p.a.getWidth();
          int ca = p.a.getPixel(i % w, i / w), cb = p.b.getPixel(i % w, i / w);
          d = 0;
          for (int sh = 0; sh < 32; sh += 8) d = Math.max(d, Math.abs(((ca >>> sh) & 255) - ((cb >>> sh) & 255)));
          maxd = Math.max(maxd, d);
        }
        if (i >= 0 && set != null && set.contains(i)) continue;
        // A few levels in a channel: rounding (an edge pixel at exactly half
        // coverage came out 148 / 149; a rotated rect's edge, whose angle
        // changes with the cell's value, so the same pixel is never sampled
        // as noise twice, came out 2-4 levels apart), not content - a stale
        // or missing pixel is off by far more.
        if (d <= 4) { ++rounding; continue; }
        ++unexplained;
        if (first < 0) first = i;
      }
      if (unexplained == 0) ++identical;
      pixelCheck(unexplained == 0, String.format(Locale.ROOT,
          "%s: the %d px that differ (at most %d levels) differ between renderings of unchanged content too, "
          + "or by at most 4 levels (%d); unexplained: %d",
          p.what, p.px.length, maxd, rounding, unexplained));
      if (unexplained > 0 && first >= 0) {
        int w = p.a.getWidth();
        say(String.format(Locale.ROOT, "    first unexplained at %d,%d", first % w, first / w));
        save(p.a, "fail-" + p.what.replace(' ', '_').replace(':', '_') + "-partial.png");
        save(p.b, "fail-" + p.what.replace(' ', '_').replace(':', '_') + "-full.png");
      }
    }
  }

  // For a failing step: each differing pixel with what the previous full
  // repaint (of the state before this step) had there. A pixel the partial
  // frame shows as the previous full repaint did, while this full repaint
  // shows something else, lies in content this step did not change.
  private void explain(Bitmap a, Bitmap b, Bitmap prev) {
    int w = a.getWidth(), h = a.getHeight();
    if (b.getWidth() != w || b.getHeight() != h) return;
    boolean havePrev = prev != null && prev.getWidth() == w && prev.getHeight() == h;
    int listed = 0, asPrev = 0, total = 0;
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        int pa = a.getPixel(x, y), pb = b.getPixel(x, y);
        if (pa == pb) continue;
        ++total;
        int pp = havePrev ? prev.getPixel(x, y) : 0;
        if (havePrev && pa == pp) ++asPrev;
        if (listed++ < 6)
          say(String.format(Locale.ROOT, "    %d,%d partial %08x full %08x previous full %s", x, y, pa, pb,
                            havePrev ? String.format(Locale.ROOT, "%08x", pp) : "-"));
      }
    }
    if (havePrev) {
      int changed = 0;
      for (int y = 0; y < h; y += 1)
        for (int x = 0; x < w; x += 1)
          if (prev.getPixel(x, y) != b.getPixel(x, y)) ++changed;
      say("    " + asPrev + " of " + total + " show what the previous full repaint showed; the two full repaints differ in "
          + changed + " px");
    }
  }

  private void basics() throws Exception {
    step("corner cell", "set 0 20", true);
    step("the same cell again", "set 0 21", true);
    step("and again", "set 0 22", true);
    step("right edge", "set 2 30", true);
    step("bottom edge", "set 12 40", true);
    step("two rects in one frame", "multi 1 50 10 51", true);
    step("a cell under the glass", "set 4 60", true);
    step("its neighbour under the glass", "set 5 61", true);
    step("the glass itself", "glass 3", true);
    step("the first one again", "set 4 62", true);
    step("a label's text", "label label 1", true);
    step("a knob", "knob 70", true);
    step("four neighbours", "multi 3 1 4 2 5 3 6 4", true);
  }

  // Several partial frames in a row, compared only at the end: the patches
  // stack (live at once, newer above older where they overlap, covered ones
  // emptied), which a single step after a full repaint never does.
  private void chains() throws Exception {
    chain("chain: overlapping damage under the glass",
          "set 4 200", "glass 5", "set 5 201", "set 4 202", "glass 6", "set 5 203");
    chain("chain: a cell, a larger damage covering it, inside it again (may go full)",
          "set 4 204", "multi 3 205 4 206 5 207 6 208", "set 4 209", "set 3 210");
    chain("chain: the same cell many times", "set 0 211", "set 0 212", "set 0 213", "set 0 214",
          "set 0 215", "set 0 216");
    chain("chain: every cell in turn (the pool's bounds force full frames)",
          "set 0 220", "set 1 221", "set 2 222", "set 3 223", "set 4 224", "set 5 225", "set 6 226",
          "set 7 227", "set 8 228", "set 9 229", "set 10 230", "set 11 231", "set 12 232",
          "label label 3", "knob 20", "glass 7");
    chain("chain: edges and two rects", "set 12 233", "set 2 234", "multi 0 235 11 236", "set 12 237");
  }

  private int maxLive;

  private int livePatches(Object target) {
    try {
      java.lang.reflect.Field f = target.getClass().getDeclaredField("patchLive");
      f.setAccessible(true);
      boolean[] a = (boolean[]) f.get(target);
      int n = 0;
      for (boolean b : a) if (b) ++n;
      return n;
    } catch (ReflectiveOperationException e) {
      return -1;
    }
  }

  private void chain(String what, String... cmds) throws Exception {
    Object target = mainTarget();
    checkPrevBase(target);
    long p0 = stat(target, "statPartial"), f0 = stat(target, "statFull");
    maxLive = 0;
    clearRects(target);
    for (String c : cmds) {
      long n0 = stat(target, "statFull") + stat(target, "statPartial");
      send(c);
      if (!waitFor(() -> stat(target, "statFull") + stat(target, "statPartial") > n0, 3000)) {
        check(false, what + ": a frame for '" + c + "'");
        return;
      }
      settle(target);
      maxLive = Math.max(maxLive, livePatches(target));
    }
    long parts = stat(target, "statPartial") - p0, fulls = stat(target, "statFull") - f0;
    say("  " + what + ": " + cmds.length + " changes, " + parts + " partial + " + fulls
        + " full frames, up to " + maxLive + " live patches");
    if (!mode.equals("fullrepaint")) check(parts >= 2, what + ": partial frames in the chain (" + parts + ")");
    if (!mode.equals("fullrepaint") && !mode.equals("software"))
      check(maxLive >= 2 || what.contains("same cell") || what.contains("may go full"),
            what + ": patches stacked (" + maxLive + " live at once)");
    Bitmap a = copy(surfaceView(currentActivity()));
    long fb = stat(target, "statFull");
    send("full");
    check(waitFor(() -> stat(target, "statFull") > fb, 3000), what + ": the full repaint was painted");
    settle(target);
    Bitmap b = copy(surfaceView(currentActivity()));
    if (a == null || b == null) { check(false, what + ": PixelCopy"); return; }
    ++compared;
    final String surf = "main " + a.getWidth() + "x" + a.getHeight();
    outsideDamage(what, surf, a, b, parts > 0 ? rectsOf(target) : null, fulls == 0);
    int[] d = diff(a, b);
    if (d[0] == 0) {
      ++identical;
      say("ok:   " + what + ": identical to a full repaint");
    } else if (strict()) {
      check(false, String.format(Locale.ROOT, "%s: %d px differ from a full repaint, first at %d,%d (%08x vs %08x)",
          what, d[0], d[1], d[2], d[3], d[4]));
      save(a, "fail-" + seq + "-partial.png");
      save(b, "fail-" + seq + "-full.png");
    } else {
      say(String.format(Locale.ROOT, "  %s: %d px differ from a full repaint, first at %d,%d (%08x vs %08x)",
          what, d[0], d[1], d[2], d[3], d[4]));
      pending.add(new Pending(what, surf, diffPixels(a, b), a, b));
      if (d[0] > 8) {
        save(a, "chain-" + seq + "-partial.png");
        save(b, "chain-" + seq + "-full.png");
      }
    }
    crcs.add(what + " " + crc(b));
    keepPrev(b, surf, target);
  }

  // Every cell in turn, each compared on its own (so each partial frame lands
  // on a fresh base: the stacking is what chains() covers).
  private void poolFill() throws Exception {
    for (int round = 0; round < 3; ++round)
      for (int i = 0; i < 12; ++i)
        step("pool: cell " + i + " round " + round, "set " + i + " " + (100 + round * 12 + i), false);
  }

  // A frame recorded into its node and then not drawn (the glue's test hook:
  // what SYNC_FRAME_DROPPED does). The platform paints again in full.
  private void droppedFrame() throws Exception {
    Object t = mainTarget();
    long f0 = stat(t, "statFull");
    setStatic("testDropRecorded", 1);
    prevFull = null;
    step("a dropped partial frame, then the repaint", "set 7 80", false);
    check(stat(t, "statFull") > f0, "dropped: the next frame presented is a full one");
    step("partial again after it", "set 7 81", true);
  }

  private void surfaceLoss() throws Exception {
    step("before Home", "set 8 90", true);
    shell("input keyevent KEYCODE_HOME");
    prevFull = null;
    // Gone for real: no longer the resumed Activity, and no surface. (On a
    // one-core emulator the surface went, came back and went again before
    // the Activity stopped.)
    check(waitFor(() -> !surfaceValid(activity) && !resumedIsClient(), 8000), "Home: the surface went");
    // A change while there is no surface: painted when it is back.
    send("set 8 91");
    SystemClock.sleep(400);
    Intent back = new Intent(Intent.ACTION_MAIN).setClassName(PKG, "org.neui.NeuiActivity")
        .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
    getContext().startActivity(back);
    waitForIdleSync();
    // Back for real before the next step: the resumed Activity, with the
    // window focus and a surface, and the glue's retained content presented on
    // that very surface (a full frame on its generation). A surface that is
    // valid for a moment is not enough: on a slow emulator the Activity went
    // away once more after it, and the step then caught that return's full
    // frames (1 or 2 of them instead of its partial one).
    check(waitFor(() -> backForReal(), 10000), "return: the client is resumed and focused, with a surface");
    final Object rt = mainTarget();
    check(waitFor(() -> retainedOnSurface(rt), 5000), "return: a full frame repaints the new surface");
    settle(rt);
    check(backForReal() && retainedOnSurface(rt), "return: still back after the frames settled");
    step("after return", "set 8 92", true);
    step("after return, again", "set 9 93", true);
  }

  private void fontScale() throws Exception {
    shell("settings put system font_scale 1.3");
    prevFull = null;
    SystemClock.sleep(1200);
    step("font scale 1.3: a label", "label label 2", true);
    step("font scale 1.3: a cell", "set 9 94", true);
    shell("settings put system font_scale 1.0");
    prevFull = null;
    SystemClock.sleep(1200);
  }

  private void density() throws Exception {
    shell("wm density 320");
    prevFull = null;
    check(waitFor(() -> Math.abs(currentActivity().getResources().getDisplayMetrics().densityDpi - 320) == 0, 6000),
          "density 320 reached the Activity");
    SystemClock.sleep(1500);
    step("density 320: a cell", "set 1 95", true);
    step("density 320: the edge cell", "set 12 96", true);
    step("density 320: under the glass", "set 4 97", true);
    String before = densityOverrideOrNone;
    shell(before.isEmpty() ? "wm density reset" : "wm density " + before);
    prevFull = null;
    SystemClock.sleep(1500);
    step("density back: a cell", "set 1 98", true);
  }

  private String densityOverrideOrNone = "";

  private void landscape() throws Exception {
    getUiAutomation().setRotation(UiAutomation.ROTATION_FREEZE_90);
    prevFull = null;
    SystemClock.sleep(1500);
    step("landscape: a cell", "set 3 99", true);
    step("landscape: the edge cell", "set 12 100", true);
    step("landscape: another cell", "set 7 103", true);
    step("landscape: the edge cell again", "set 12 104", true);
    getUiAutomation().setRotation(UiAutomation.ROTATION_FREEZE_0);
    prevFull = null;
    SystemClock.sleep(1500);
    step("portrait again", "set 3 101", true);
  }

  // A non-modal DIALOG: its own surface, renderer and tree.
  private void dialog() throws Exception {
    send("dlg");
    prevFull = null;
    check(waitFor(() -> dialogSurface() != null && dialogSurface().getHolder().getSurface().isValid(), 5000),
          "the dialog's surface is up");
    SystemClock.sleep(800);
    SurfaceView dsv = dialogSurface();
    if (dsv == null) return;
    Object dt = targetOf(dsv);
    check(dt != null && dt != mainTarget(), "the dialog has a target of its own");
    for (int v = 1; v <= 3; ++v)
      stepOn("dialog cell " + v, "dset " + v, true, dt, this::dialogSurface);
    // The main frame while the dialog is up.
    step("main frame under the dialog", "set 6 102", true);
  }

  // ---- Cross-run check (fullrepaint mode) ------------------------------------------

  private File crcFile(String m) {
    File dir = getTargetContext().getExternalFilesDir(null);
    return new File(dir != null ? dir : getTargetContext().getFilesDir(), "repaint-crc-" + m + ".txt");
  }

  private void writeCrcs() throws Exception {
    try (FileOutputStream o = new FileOutputStream(crcFile(mode))) {
      for (String c : crcs) o.write((c + "\n").getBytes(StandardCharsets.UTF_8));
    }
  }

  private void crossCheck() throws Exception {
    File f = crcFile("gpu");
    if (!f.exists()) {
      check(false, "NEUI_DEBUG_FULL_REPAINT=1: the gpu run's CRCs are on the device (run neui_android_repaint_gpu first)");
      return;
    }
    ArrayList<String> ref = new ArrayList<>();
    try (BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(f), StandardCharsets.UTF_8))) {
      String l;
      while ((l = r.readLine()) != null) if (!l.isEmpty()) ref.add(l);
    }
    int same = 0, n = Math.min(ref.size(), crcs.size());
    for (int i = 0; i < n; ++i) {
      if (ref.get(i).equals(crcs.get(i))) ++same;
      else say("  differs from the gpu run: " + crcs.get(i) + " vs " + ref.get(i));
    }
    check(ref.size() == crcs.size() && same == n,
          "NEUI_DEBUG_FULL_REPAINT=1 paints what the partial (gpu) run painted (" + same + " of " + ref.size() + " states)");
  }

  // ---- Commands ------------------------------------------------------------------

  private void send(String cmd) throws Exception {
    ++seq;
    File tmp = new File(cmdFile.getParentFile(), "repaint-cmd.tmp");
    try (FileOutputStream o = new FileOutputStream(tmp)) {
      o.write((seq + " " + cmd + "\n").getBytes(StandardCharsets.UTF_8));
    }
    if (!tmp.renameTo(cmdFile)) throw new IllegalStateException("cannot write " + cmdFile);
  }

  // Until no frame has been presented for 150 ms (and at least 120 ms after
  // the last one, for PixelCopy to see the newest buffer).
  private void settle(Object target) {
    long last = stat(target, "statFull") + stat(target, "statPartial");
    long since = SystemClock.uptimeMillis();
    long end = since + 3000;
    while (SystemClock.uptimeMillis() < end) {
      SystemClock.sleep(30);
      long now = stat(target, "statFull") + stat(target, "statPartial");
      if (now != last) { last = now; since = SystemClock.uptimeMillis(); }
      else if (SystemClock.uptimeMillis() - since >= 150) return;
    }
  }

  // ---- Glue state (reflection) ------------------------------------------------------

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

  private Object mainTarget() {
    return targetOf(surfaceView(currentActivity()));
  }

  private static Object targetOf(SurfaceView sv) {
    if (sv == null) return null;
    try {
      java.lang.reflect.Field tf = sv.getClass().getDeclaredField("target");
      tf.setAccessible(true);
      return tf.get(sv);
    } catch (ReflectiveOperationException e) {
      return null;
    }
  }

  private static long stat(Object target, String field) {
    if (target == null) return 0;
    try {
      java.lang.reflect.Field f = target.getClass().getDeclaredField(field);
      f.setAccessible(true);
      return ((Number) f.get(target)).longValue();
    } catch (ReflectiveOperationException e) {
      throw new IllegalStateException("no field " + field, e);
    }
  }

  private static Object call(Object target, String method) {
    try {
      java.lang.reflect.Method m = target.getClass().getDeclaredMethod(method);
      m.setAccessible(true);
      return m.invoke(target);
    } catch (ReflectiveOperationException e) {
      return null;
    }
  }

  private void setStatic(String field, int v) throws Exception {
    Class<?> c = Class.forName("org.neui.NeuiSurfaceTarget", true, activity.getClassLoader());
    java.lang.reflect.Field f = c.getDeclaredField(field);
    f.setAccessible(true);
    f.setInt(null, v);
  }

  private SurfaceView dialogSurface() {
    final SurfaceView[] out = { null };
    runOnMainSync(() -> {
      try {
        Class<?> c = Class.forName("org.neui.NeuiDialogs", true, activity.getClassLoader());
        java.lang.reflect.Field ef = c.getDeclaredField("entries");
        ef.setAccessible(true);
        for (Object e : (List<?>) ef.get(null)) {
          java.lang.reflect.Field df;
          try { df = e.getClass().getDeclaredField("dialog"); } catch (NoSuchFieldException x) { continue; }
          df.setAccessible(true);
          Object d = df.get(e);
          if (!(d instanceof android.app.Dialog)) continue;
          android.app.Dialog dlg = (android.app.Dialog) d;
          if (dlg.getWindow() == null) continue;
          out[0] = find(dlg.getWindow().getDecorView());
        }
      } catch (ReflectiveOperationException e) {
        Log.w(TAG, "dialog surface: " + e);
      }
    });
    return out[0];
  }

  // ---- Pixels ------------------------------------------------------------------------

  private Bitmap copy(SurfaceView sv) {
    if (sv == null || !sv.getHolder().getSurface().isValid()) return null;
    int w = sv.getWidth(), h = sv.getHeight();
    if (w <= 0 || h <= 0) return null;
    final Bitmap b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
    final int[] res = { -1 };
    final Object lock = new Object();
    PixelCopy.request(sv, b, r -> { synchronized (lock) { res[0] = r; lock.notifyAll(); } }, copyHandler);
    synchronized (lock) {
      long end = SystemClock.uptimeMillis() + 3000;
      while (res[0] == -1 && SystemClock.uptimeMillis() < end) {
        try { lock.wait(100); } catch (InterruptedException e) { return null; }
      }
    }
    return res[0] == PixelCopy.SUCCESS ? b : null;
  }

  // { count, x, y, a, b } of the first differing pixel.
  private static int[] diff(Bitmap a, Bitmap b) {
    if (a.getWidth() != b.getWidth() || a.getHeight() != b.getHeight())
      return new int[] { a.getWidth() * a.getHeight(), -1, -1, 0, 0 };
    int w = a.getWidth(), h = a.getHeight();
    int[] pa = new int[w * h], pb = new int[w * h];
    a.getPixels(pa, 0, w, 0, 0, w, h);
    b.getPixels(pb, 0, w, 0, 0, w, h);
    int n = 0, fx = -1, fy = -1, va = 0, vb = 0;
    for (int i = 0; i < pa.length; ++i) {
      if (pa[i] == pb[i]) continue;
      if (n++ == 0) { fx = i % w; fy = i / w; va = pa[i]; vb = pb[i]; }
    }
    return new int[] { n, fx, fy, va, vb };
  }

  private static String crc(Bitmap b) {
    int w = b.getWidth(), h = b.getHeight();
    int[] px = new int[w * h];
    b.getPixels(px, 0, w, 0, 0, w, h);
    CRC32 c = new CRC32();
    byte[] row = new byte[w * 4];
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        int v = px[y * w + x];
        row[x * 4] = (byte) v; row[x * 4 + 1] = (byte) (v >> 8);
        row[x * 4 + 2] = (byte) (v >> 16); row[x * 4 + 3] = (byte) (v >> 24);
      }
      c.update(row);
    }
    return w + "x" + h + ":" + Long.toHexString(c.getValue());
  }

  private void save(Bitmap b, String name) {
    File dir = getTargetContext().getExternalFilesDir(null);
    if (dir == null) return;
    File f = new File(dir, mode + "-" + name);
    try (FileOutputStream o = new FileOutputStream(f)) {
      b.compress(Bitmap.CompressFormat.PNG, 100, o);
      say("  saved " + f.getAbsolutePath());
    } catch (Exception e) {
      say("  could not save " + f + ": " + e);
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
    return a == null ? null : find(a.getWindow().getDecorView());
  }

  private boolean backForReal() {
    Activity a = currentActivity();
    return a != null && resumedIsClient() && a.hasWindowFocus() && surfaceValid(a);
  }

  private boolean resumedIsClient() {
    try {
      for (String l : shell("dumpsys activity activities").split("\n"))
        if (l.contains("ResumedActivity") && l.contains(PKG + "/")) return true;
    } catch (Exception e) { /* none */ }
    return false;
  }

  // The glue holds content presented on its current surface (a full frame on
  // that surface's generation, and every frame since presented).
  private static boolean retainedOnSurface(Object target) {
    if (target == null) return false;
    try {
      Class<?> c = target.getClass();
      java.lang.reflect.Field v = c.getDeclaredField("retainedValid"), rg = c.getDeclaredField("retainedSurfaceGen"),
                              g = c.getDeclaredField("generation");
      v.setAccessible(true); rg.setAccessible(true); g.setAccessible(true);
      return v.getBoolean(target) && rg.getInt(target) == g.getInt(target);
    } catch (ReflectiveOperationException e) {
      throw new IllegalStateException("retained state", e);
    }
  }

  private static boolean surfaceValid(Activity a) {
    SurfaceView sv = surfaceView(a);
    return sv != null && sv.getHolder().getSurface().isValid();
  }

  private static double avg(long sum, long n) { return n > 0 ? (double) sum / n : 0; }
  private static double ms(long ns, long n) { return n > 0 ? ns / 1e6 / n : 0; }

  interface Cond { boolean ok(); }

  private boolean waitFor(Cond c, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    while (SystemClock.uptimeMillis() < end) {
      try { if (c.ok()) return true; } catch (RuntimeException e) { /* not ready */ }
      SystemClock.sleep(20);
    }
    return false;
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
