package org.neui.test;

import android.app.Activity;
import android.app.Instrumentation;
import android.os.Bundle;

/**
 * Runs tests/hwui_backend_smoke.cpp inside an app process, where
 * android.graphics is fully set up (a bare app_process is not: the default
 * Typeface aborts there). The report comes back as the instrumentation's
 * "stream" result, which `am instrument -w` prints; the result code is
 * RESULT_OK only when every check passed.
 */
public final class HwuiSmoke extends Instrumentation {
  static native String nativeRun();

  @Override public void onCreate(Bundle arguments) {
    super.onCreate(arguments);
    start();
  }

  @Override public void onStart() {
    super.onStart();
    Bundle result = new Bundle();
    int code = Activity.RESULT_CANCELED;
    try {
      System.loadLibrary("neui_hwui_smoke");
      String report = nativeRun();
      result.putString(REPORT_KEY_STREAMRESULT, report + "\n");
      if (report.trim().endsWith("SMOKE OK")) code = Activity.RESULT_OK;
    } catch (Throwable t) {
      result.putString(REPORT_KEY_STREAMRESULT, "SMOKE FAILED: " + t + "\n");
    }
    finish(code, result);
  }
}
