package org.neui.test;

import android.app.Activity;
import android.app.Instrumentation;
import android.os.Build;
import android.os.Bundle;

import org.neui.ShaderSmokeSurface;

/**
 * Runs tests/shader_gpu_smoke_android.cpp (GPU shaders through AGSL vs the
 * CPU executor) inside an app process, on this instrumentation's own thread -
 * a thread that is not the UI thread, as the neui thread is not. The report
 * comes back as the "stream" result; RESULT_OK only when every check passed.
 * Below API 33 there is no RuntimeShader: the run checks only that the
 * backend declines every program, and says SKIP.
 */
public final class ShaderGpuSmoke extends Instrumentation {
  static native String nativeRun(ShaderSmokeSurface surface, int sdk);

  @Override public void onCreate(Bundle arguments) {
    super.onCreate(arguments);
    // -e diag 1: print the CPU's raw outputs at the first mismatching pixels.
    if (arguments != null && arguments.getString("diag") != null) {
      try { android.system.Os.setenv("NEUI_SMOKE_DIAG", "1", true); } catch (Exception e) { }
    }
    // -e compile 1: the cold-compile table instead (report only).
    if (arguments != null && arguments.getString("compile") != null) {
      try { android.system.Os.setenv("NEUI_SMOKE_COMPILE", "1", true); } catch (Exception e) { }
    }
    // -e warmup 1: the warm-up experiment instead (report only).
    if (arguments != null && arguments.getString("warmup") != null) {
      try { android.system.Os.setenv("NEUI_SMOKE_WARMUP", "1", true); } catch (Exception e) { }
    }
    // -e opcal 1: the op-cost calibration table instead (report only).
    if (arguments != null && arguments.getString("opcal") != null) {
      try { android.system.Os.setenv("NEUI_SMOKE_OPCAL", "1", true); } catch (Exception e) { }
    }
    // -e sweep <kind>: with opcal, one shape at many sizes.
    if (arguments != null && arguments.getString("sweep") != null) {
      try { android.system.Os.setenv("NEUI_SMOKE_SWEEP", arguments.getString("sweep"), true); } catch (Exception e) { }
    }
    // -e limit 1: with opcal, every shape at the largest size under the limit.
    if (arguments != null && arguments.getString("limit") != null) {
      try { android.system.Os.setenv("NEUI_SMOKE_LIMIT", "1", true); } catch (Exception e) { }
    }
    // -e seed <n>: the compile table's programs with the text of an earlier
    // run (to see whether the device's shader cache keeps them).
    if (arguments != null && arguments.getString("seed") != null) {
      try { android.system.Os.setenv("NEUI_SMOKE_SEED", arguments.getString("seed"), true); } catch (Exception e) { }
    }
    // -e gen_only 1: only the generated-expression check; -e gen_seed <n> /
    // -e gen_count <n>: its seed and program count.
    String[][] gen = { { "gen_only", "NEUI_SMOKE_GEN_ONLY" }, { "gen_seed", "NEUI_SMOKE_GEN_SEED" },
                       { "gen_count", "NEUI_SMOKE_GEN_COUNT" }, { "report_only", "NEUI_SMOKE_REPORT_ONLY" } };
    for (String[] g : gen) {
      if (arguments != null && arguments.getString(g[0]) != null) {
        try { android.system.Os.setenv(g[1], arguments.getString(g[0]), true); } catch (Exception e) { }
      }
    }
    // -e experiment <device path>: probe an AGSL file instead (diagnostics).
    if (arguments != null && arguments.getString("experiment") != null) {
      try {
        android.system.Os.setenv("NEUI_SMOKE_EXPERIMENT", arguments.getString("experiment"), true);
      } catch (Exception e) { }
    }
    start();
  }

  @Override public void onStart() {
    super.onStart();
    Bundle result = new Bundle();
    int code = Activity.RESULT_CANCELED;
    ShaderSmokeSurface s = null;
    try {
      System.loadLibrary("neui_shader_gpu_smoke");
      s = new ShaderSmokeSurface(320, 240);
      String report = nativeRun(s, Build.VERSION.SDK_INT);
      result.putString(REPORT_KEY_STREAMRESULT, report + "\n");
      String last = report.trim();
      last = last.substring(last.lastIndexOf('\n') + 1);
      if (last.startsWith("SMOKE OK")) code = Activity.RESULT_OK;
    } catch (Throwable t) {
      result.putString(REPORT_KEY_STREAMRESULT, "SMOKE FAILED: " + t + "\n");
    } finally {
      if (s != null) s.release();
    }
    finish(code, result);
  }
}
