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
import java.io.FileInputStream;
import java.io.InputStreamReader;
import java.util.ArrayList;
import java.util.Locale;

/**
 * The Android platform harness (plans/android-host.md, "Verification"): runs in
 * the process of an example APK, as its Instrumentation, and asks ANDROID -
 * never neui - whether the example is on screen as it should be:
 *
 *  - PixelCopy of the example's SurfaceView holds the expected pixels
 *    (arguments: `-e expect "x,y,AARRGGBB/..."`, in dp from the frame's
 *    content origin - the surface is edge to edge, the content starts below
 *    the status bar - so one list serves every density and orientation), and the
 *    screen (UiAutomation.takeScreenshot) shows the same pixels there;
 *  - the surface is drawn by the GPU (see checkGpu for which evidence is
 *    used where), and no "drawing in software" was logged;
 *  - Home + return and a rotation to landscape and back: the pixels come
 *    back, equal to the first frame;
 *  - the Activity recreated (Activity.recreate, what the system does for a
 *    configuration change it does not hand over), and Back followed by a
 *    relaunch before the old instance is destroyed: the new instance shows
 *    the same frame, the process (and main()) goes on.
 *
 * It clears logcat at the start (it reads neui's own log lines back).
 *
 * Rotation is set through UiAutomation, and the two system settings it
 * changes (accelerometer_rotation, user_rotation) are put back afterwards,
 * also when a check fails. PASS / FAIL is the instrumentation result
 * (`am instrument -w` prints it; tests/android/instrument_run.sh turns it
 * into an exit status) and logcat (tag neui-harness).
 */
public final class AndroidSmoke extends Instrumentation {
  static final String TAG = "neui-harness";

  private final StringBuilder report = new StringBuilder();
  private int failures;
  private Bundle args;
  private HandlerThread copyThread;
  private Handler copyHandler;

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
    String accel = null, user = null;
    try {
      accel = shell("settings get system accelerometer_rotation").trim();
      user = shell("settings get system user_rotation").trim();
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
        say("restored accelerometer_rotation=" + accel + " user_rotation=" + user);
      } catch (Throwable t) {
        check(false, "restoring the rotation settings threw " + t);
      }
      copyThread.quitSafely();
    }
    say(failures == 0 ? "HARNESS PASS" : "HARNESS FAIL (" + failures + ")");
    Bundle result = new Bundle();
    result.putString(REPORT_KEY_STREAMRESULT, report.toString());
    finish(failures == 0 ? Activity.RESULT_OK : Activity.RESULT_CANCELED, result);
  }

  // ---- The run ---------------------------------------------------------------

  private static final class Expect {
    final float x, y;
    final int argb;
    Expect(float x, float y, int argb) { this.x = x; this.y = y; this.argb = argb; }
  }

  private void run() throws Exception {
    final String pkg = getTargetContext().getPackageName();
    ArrayList<Expect> expect = parseExpect(args.getString("expect", ""));
    check(!expect.isEmpty(), "expected pixels given (-e expect)");
    UiAutomation ua = getUiAutomation();
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    shell("logcat -c");

    Intent launch = new Intent(Intent.ACTION_MAIN);
    launch.setClassName(pkg, "org.neui.NeuiActivity");
    launch.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
    Activity activity = startActivitySync(launch);
    waitForIdleSync();

    // 1. The first frame.
    Bitmap first = waitForPixels(activity, expect, "launch, portrait");
    check(first != null, "launch: the expected pixels are on the surface (PixelCopy)");
    if (first == null) return;
    // The content's origin below the surface's top (status bar, cutout): a
    // later frame is only comparable at the same inset.
    final float firstTop = topInsetDp(activity);
    say(String.format(Locale.ROOT, "surface %dx%d px, density %.3f, top inset %.0f dp", first.getWidth(),
                      first.getHeight(), density(activity), firstTop));
    checkScreen(activity, first, "launch");
    checkGpu(pkg, activity);

    // 2. Home, then back to the app: the surface is destroyed and rebuilt.
    shell("input keyevent KEYCODE_HOME");
    check(waitFor(() -> !surfaceValid(activity), 5000), "home: the surface is gone");
    SystemClock.sleep(500);
    Intent back = new Intent(launch).addFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT);
    getContext().startActivity(back);
    waitForIdleSync();
    Bitmap again = waitForPixels(activity, expect, "after home + return");
    check(again != null, "home + return: the expected pixels are back");
    if (again != null) check(sameFrame(first, firstTop, again, activity), "home + return: the frame equals the first one");

    // 3. Landscape and back (configChanges: the same Activity, a new size).
    ua.setRotation(UiAutomation.ROTATION_FREEZE_90);
    check(waitFor(() -> surfaceSize(activity)[0] > surfaceSize(activity)[1], 5000),
          "rotation: the surface turned landscape");
    Bitmap land = waitForPixels(activity, expect, "landscape");
    check(land != null, "landscape: the expected pixels are on the surface");
    if (land != null) {
      say("landscape surface " + land.getWidth() + "x" + land.getHeight());
      checkScreen(activity, land, "landscape");
    }
    ua.setRotation(UiAutomation.ROTATION_FREEZE_0);
    check(waitFor(() -> surfaceSize(activity)[0] < surfaceSize(activity)[1], 5000),
          "rotation back: the surface is portrait again");
    Bitmap portrait = waitForPixels(activity, expect, "portrait again");
    check(portrait != null, "portrait again: the expected pixels are on the surface");
    if (portrait != null) check(sameFrame(first, firstTop, portrait, activity), "portrait again: the frame equals the first one");
    checkGpu(pkg, activity);
    String sw = shell("logcat -d -s neui:I");
    check(!sw.contains("drawing in software"), "no software fallback was logged");
    check(!activity.isDestroyed(), "the Activity survived home + rotation (not recreated)");
    final int pid = android.os.Process.myPid();

    // 4. The system recreates the Activity (a configuration change it does
    //    not hand over, a stopped instance reclaimed): the new instance's
    //    surface takes over the same frame, the app goes on.
    Instrumentation.ActivityMonitor mon = addMonitor("org.neui.NeuiActivity", null, false);
    final Activity old = activity;
    runOnMainSync(old::recreate);
    Activity fresh = waitForMonitorWithTimeout(mon, 5000);
    removeMonitor(mon);
    check(fresh != null && fresh != old, "recreate: a new Activity instance");
    if (fresh == null) return;
    waitForIdleSync();
    Bitmap rec = waitForPixels(fresh, expect, "after recreate");
    check(rec != null, "recreate: the expected pixels are on the new instance's surface");
    if (rec != null) check(sameFrame(first, firstTop, rec, fresh), "recreate: the frame equals the first one");
    check(waitFor(old::isDestroyed, 5000), "recreate: the old instance is destroyed");

    // 5. Back, and a relaunch before the old instance is destroyed: the new
    //    instance takes the session over (it used to show black for good).
    mon = addMonitor("org.neui.NeuiActivity", null, false);
    final Activity leaving = fresh;
    final Intent again2 = new Intent(launch);
    runOnMainSync(() -> {
      leaving.finish();
      leaving.startActivity(again2);
    });
    Activity relaunched = waitForMonitorWithTimeout(mon, 5000);
    removeMonitor(mon);
    check(relaunched != null && relaunched != leaving, "back + relaunch: a new Activity instance");
    if (relaunched == null) return;
    waitForIdleSync();
    check(waitFor(leaving::isDestroyed, 5000), "back + relaunch: the finished instance is destroyed");
    Bitmap rel = waitForPixels(relaunched, expect, "after back + relaunch");
    check(rel != null, "back + relaunch: the expected pixels are on the new instance's surface");
    if (rel != null) check(sameFrame(first, firstTop, rel, relaunched), "back + relaunch: the frame equals the first one");
    check(android.os.Process.myPid() == pid && !shell("logcat -d -s neui:I").contains("main() returned"),
          "back + relaunch: the session went on (main() did not return)");
    checkGpu(pkg, relaunched);
  }

  // ---- Platform questions ------------------------------------------------------

  // Is the surface drawn by the GPU? Three pieces of evidence, each from the
  // platform: the canvas neui records into says isHardwareAccelerated() (the
  // value HWUI's RecordingCanvas returned, read through the glue); the app's
  // HWUI pipeline is named in gfxinfo; and where gfxinfo lists gralloc
  // buffers (Android 12 and later), the SurfaceView's buffers carry
  // GRALLOC_USAGE_HW_RENDER (0x200) and none of the CPU read / write bits
  // (0xff) - Surface.lockCanvas buffers carry SW_WRITE_OFTEN instead. Older
  // releases have no buffer table in the app's dump, so that piece is
  // skipped there, and the report says which pieces were used.
  private void checkGpu(String pkg, Activity a) throws Exception {
    String info = shell("dumpsys gfxinfo " + pkg);
    check(info.contains("Pipeline=Skia"), "gfxinfo: HWUI's Skia pipeline is in use");
    Boolean hw = canvasHardware(a);
    check(hw != null && hw, "the canvas neui records into is hardware accelerated");
    int buffers = 0, gpu = 0;
    for (String line : info.split("\n")) {
      if (!line.contains("SurfaceView[") || !line.contains("|")) continue;
      String[] cols = line.split("\\|");
      if (cols.length < 6) continue;
      String usage = cols[5].replace("0x", "").trim();
      try {
        int u = Integer.parseInt(usage, 16);
        ++buffers;
        if ((u & 0x200) != 0 && (u & 0xff) == 0) ++gpu;
      } catch (NumberFormatException e) {
        // a header or another table
      }
    }
    if (buffers > 0) {
      say("gpu evidence: canvas + pipeline + " + buffers + " SurfaceView buffer(s), " + gpu + " GPU-rendered");
      check(gpu == buffers, "gfxinfo: the SurfaceView's buffers are GPU render targets");
    } else {
      say("gpu evidence: canvas + pipeline (this release lists no gralloc buffers in gfxinfo)");
    }
  }

  // NeuiSurfaceTarget.lastFrameHardware() of the Activity's view, by
  // reflection (this APK does not link the glue; the app's copy is the one
  // that runs). null when it cannot be read.
  private static Boolean canvasHardware(Activity a) {
    try {
      SurfaceView sv = surfaceView(a);
      java.lang.reflect.Field f = sv.getClass().getDeclaredField("target");
      f.setAccessible(true);
      Object t = f.get(sv);
      java.lang.reflect.Method m = t.getClass().getDeclaredMethod("lastFrameHardware");
      m.setAccessible(true);
      return (Boolean) m.invoke(t);
    } catch (ReflectiveOperationException | RuntimeException e) {
      Log.w(TAG, "lastFrameHardware: " + e);
      return null;
    }
  }

  // The screen shows what the surface holds at the surface's place. Retried
  // for a while: a rotation animates before the screen settles.
  private void checkScreen(Activity a, Bitmap surface, String phase) {
    long end = SystemClock.uptimeMillis() + 4000;
    int[] r = { 0, 0 };
    while (true) {
      r = compareScreen(a, surface);
      if ((r[0] > 100 && r[1] == r[0]) || SystemClock.uptimeMillis() > end) break;
      SystemClock.sleep(200);
    }
    say(phase + ": screen matches the surface at " + r[1] + " of " + r[0] + " samples");
    check(r[0] > 100 && r[1] == r[0], phase + ": the screen shows the surface's pixels");
    if (!(r[0] > 100 && r[1] == r[0])) {
      // Kept for the failure's diagnosis: what the screen and the surface showed.
      save(getUiAutomation().takeScreenshot(), phase + "-screen.png");
      save(surface, phase + "-surface.png");
    }
  }

  private void save(Bitmap b, String name) {
    java.io.File dir = getTargetContext().getExternalFilesDir(null);
    if (b == null || dir == null) return;
    java.io.File f = new java.io.File(dir, "smoke-" + name);
    try (java.io.FileOutputStream o = new java.io.FileOutputStream(f)) {
      b.compress(Bitmap.CompressFormat.PNG, 100, o);
      say("  saved " + f.getAbsolutePath());
    } catch (Exception e) {
      say("  could not save " + f + ": " + e);
    }
  }

  // {samples, matching}. The screenshot comes in the display's current
  // orientation on some releases and in its natural one on others; a
  // natural-orientation shot of a turned display is turned back first.
  private int[] compareScreen(Activity a, Bitmap surface) {
    Bitmap screen = getUiAutomation().takeScreenshot();
    if (screen == null) return new int[] { 0, 0 };
    SurfaceView sv = surfaceView(a);
    View root = a.getWindow().getDecorView();
    boolean windowLandscape = root.getWidth() > root.getHeight();
    boolean shotLandscape = screen.getWidth() > screen.getHeight();
    Bitmap[] candidates;
    if (windowLandscape == shotLandscape) {
      candidates = new Bitmap[] { screen };
    } else {
      candidates = new Bitmap[] { turned(screen, 90), turned(screen, 270) };
    }
    int[] loc = new int[2];
    sv.getLocationOnScreen(loc);
    // The surface is edge to edge: the system bars (and a cutout) are drawn
    // over its edges on the screen, so those parts are not compared.
    int[] bars = barsPx(a);
    int[] best = { 0, 0 };
    for (Bitmap shot : candidates) {
      int samples = 0, same = 0;
      for (int y = bars[1]; y < surface.getHeight() - bars[3]; y += 37) {
        for (int x = bars[0]; x < surface.getWidth() - bars[2]; x += 37) {
          int sx = loc[0] + x, sy = loc[1] + y;
          if (sx >= shot.getWidth() || sy >= shot.getHeight()) continue;
          ++samples;
          if (close(surface.getPixel(x, y), shot.getPixel(sx, sy), 3)) ++same;
        }
      }
      if (same > best[1] || best[0] == 0) best = new int[] { samples, same };
    }
    return best;
  }

  private static Bitmap turned(Bitmap b, int degrees) {
    android.graphics.Matrix m = new android.graphics.Matrix();
    m.postRotate(degrees);
    return Bitmap.createBitmap(b, 0, 0, b.getWidth(), b.getHeight(), m, false);
  }

  // ---- Helpers ---------------------------------------------------------------------

  interface Cond { boolean ok(); }

  private boolean waitFor(Cond c, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    while (SystemClock.uptimeMillis() < end) {
      try { if (c.ok()) return true; } catch (RuntimeException e) { /* view not ready */ }
      SystemClock.sleep(50);
    }
    return false;
  }

  // Polls PixelCopy until every expected pixel matches (neui paints on the
  // next vsync after the surface arrives); returns that frame, or null.
  private Bitmap waitForPixels(Activity a, ArrayList<Expect> expect, String phase) {
    long end = SystemClock.uptimeMillis() + 8000;
    String last = "no frame";
    while (SystemClock.uptimeMillis() < end) {
      Bitmap b = copy(a);
      if (b != null) {
        float d = density(a);
        float top = topInsetDp(a);
        StringBuilder bad = new StringBuilder();
        for (Expect e : expect) {
          int x = Math.round(e.x * d), y = Math.round((e.y + top) * d);
          int got = (x < b.getWidth() && y < b.getHeight()) ? b.getPixel(x, y) : 0;
          if (!close(got, e.argb, 3))
            bad.append(String.format(Locale.ROOT, " (%.0f,%.0f) %08x != %08x;", e.x, e.y, got, e.argb));
        }
        if (bad.length() == 0) {
          say(phase + ": " + expect.size() + " expected pixels match");
          return b;
        }
        last = bad.toString();
      }
      SystemClock.sleep(100);
    }
    say(phase + ": timed out:" + last);
    return null;
  }

  private Bitmap copy(Activity a) {
    final SurfaceView sv = surfaceView(a);
    if (sv == null || !surfaceValid(a)) return null;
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

  private static boolean surfaceValid(Activity a) {
    SurfaceView sv = surfaceView(a);
    return sv != null && sv.getHolder().getSurface().isValid();
  }

  private static int[] surfaceSize(Activity a) {
    SurfaceView sv = surfaceView(a);
    return sv == null ? new int[] { 0, 0 } : new int[] { sv.getWidth(), sv.getHeight() };
  }

  // The system bars + cutout over the window's edges, px: left, top, right, bottom.
  private static int[] barsPx(Activity a) {
    android.view.WindowInsets in = a.getWindow().getDecorView().getRootWindowInsets();
    if (in == null) return new int[] { 0, 0, 0, 0 };
    if (android.os.Build.VERSION.SDK_INT >= 30) {
      android.graphics.Insets i = in.getInsets(android.view.WindowInsets.Type.systemBars()
                                               | android.view.WindowInsets.Type.displayCutout());
      return new int[] { i.left, i.top, i.right, i.bottom };
    }
    int[] r = { in.getSystemWindowInsetLeft(), in.getSystemWindowInsetTop(),
                in.getSystemWindowInsetRight(), in.getSystemWindowInsetBottom() };
    android.view.DisplayCutout c = in.getDisplayCutout();
    if (c != null) {
      r[0] = Math.max(r[0], c.getSafeInsetLeft());  r[1] = Math.max(r[1], c.getSafeInsetTop());
      r[2] = Math.max(r[2], c.getSafeInsetRight()); r[3] = Math.max(r[3], c.getSafeInsetBottom());
    }
    return r;
  }

  // The frame is drawn edge to edge, its content below the status bar (and a
  // top cutout): the expected pixels are in dp from the content's origin, this
  // is how far below the surface's top that lies - the inset rounded up to
  // whole dp, as the platform layer does (android_px_to_dp_cover).
  private static float topInsetDp(Activity a) {
    android.view.WindowInsets in = a.getWindow().getDecorView().getRootWindowInsets();
    if (in == null) return 0f;
    int px;
    if (android.os.Build.VERSION.SDK_INT >= 30) {
      px = in.getInsets(android.view.WindowInsets.Type.systemBars()
                        | android.view.WindowInsets.Type.displayCutout()).top;
    } else {
      px = in.getSystemWindowInsetTop();
      android.view.DisplayCutout c = in.getDisplayCutout();
      if (c != null) px = Math.max(px, c.getSafeInsetTop());
    }
    return px <= 0 ? 0f : (float) Math.ceil(px / density(a) - 1e-3);
  }

  private static float density(Activity a) {
    return a.getResources().getDisplayMetrics().density;
  }

  private static boolean close(int a, int b, int tol) {
    for (int s = 0; s < 32; s += 8) {
      int d = ((a >>> s) & 0xff) - ((b >>> s) & 0xff);
      if (d > tol || d < -tol) return false;
    }
    return true;
  }

  // The frame equals the first one - unless the content's top inset changed
  // (a display cutout or status bar that came or went, e.g. left behind by
  // another test), which shifts every pixel and is reported as what it is.
  private boolean sameFrame(Bitmap first, float firstTop, Bitmap now, Activity a) {
    float top = topInsetDp(a);
    if (top != firstTop) {
      say(String.format(Locale.ROOT, "  the top inset changed: %.0f dp -> %.0f dp (not a pixel mismatch: "
                        + "the system's insets changed under the test)", firstTop, top));
      return false;
    }
    return sameImage(first, now);
  }

  // Same size, and equal but for a few antialiased edge pixels.
  private boolean sameImage(Bitmap x, Bitmap y) {
    if (x.getWidth() != y.getWidth() || x.getHeight() != y.getHeight()) {
      say("  sizes differ: " + x.getWidth() + "x" + x.getHeight() + " vs " + y.getWidth() + "x" + y.getHeight());
      return false;
    }
    int w = x.getWidth(), h = x.getHeight();
    int[] a = new int[w], b = new int[w];
    long diff = 0;
    for (int r = 0; r < h; ++r) {
      x.getPixels(a, 0, w, 0, r, w, 1);
      y.getPixels(b, 0, w, 0, r, w, 1);
      for (int i = 0; i < w; ++i) if (!close(a[i], b[i], 2)) ++diff;
    }
    say("  " + diff + " of " + ((long) w * h) + " pixels differ");
    if (diff * 1000 > (long) w * h) {
      save(x, "differ-" + (++saved) + "-expected.png");
      save(y, "differ-" + saved + "-got.png");
    }
    return diff * 1000 <= (long) w * h;   // at most 0.1 %
  }

  private int saved;

  private static ArrayList<Expect> parseExpect(String s) {
    ArrayList<Expect> out = new ArrayList<>();
    for (String part : s.split("[;/]")) {
      String[] f = part.trim().split(",");
      if (f.length != 3) continue;
      out.add(new Expect(Float.parseFloat(f[0]), Float.parseFloat(f[1]),
                         (int) Long.parseLong(f[2].trim(), 16)));
    }
    return out;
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
