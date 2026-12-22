package org.neui;

import android.graphics.Bitmap;
import android.graphics.BitmapShader;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RuntimeShader;
import android.graphics.Shader;
import android.util.Log;
import android.util.SparseArray;

/**
 * GPU shader programs for the HWUI backend (plans/android-host.md, Stage 8):
 * a .nsl program as AGSL (src/shader/nsl.h, emit_agsl) in an
 * android.graphics.RuntimeShader. API 33+ only; NeuiRenderer never touches
 * this class below that.
 *
 * One RuntimeShader per program, made once; each draw sets its uniforms and
 * draws a rect in device px. Paint.setShader takes an immutable snapshot of
 * the shader with the uniforms it has at that moment (Skia's shader object),
 * which the display list keeps: two draws of one program in one frame each
 * keep their own values, and a recorded node outlives the program's release.
 *
 * Samplers read raw premultiplied bytes: a BitmapShader with nearest
 * filtering, bound with setInputBuffer (no colour management, no
 * premultiplication); the AGSL evaluates it at texel centres only, after
 * applying neui's edge modes itself.
 *
 * Only the drawing thread calls in here.
 */
final class NeuiShaders {
  private NeuiShaders() {}

  static final String TAG = "neui";

  private static final class Program {
    final RuntimeShader shader;
    float[] constants = new float[0];
    Program(RuntimeShader s) { shader = s; }
  }

  private static final SparseArray<Program> programs = new SparseArray<>();
  private static int nextId = 1;
  private static final SparseArray<BitmapShader> bitmapShaders = new SparseArray<>();
  private static BitmapShader unbound;
  private static final String[] TEX = { "n_t0", "n_t1", "n_t2", "n_t3" };
  private static final String[] TEX_SIZE = { "n_ts0", "n_ts1", "n_ts2", "n_ts3" };
  // Whole device px: no antialiasing, no dithering, no filtering.
  private static final Paint paint = new Paint();
  static {
    paint.setAntiAlias(false);
    paint.setDither(false);
    paint.setFilterBitmap(false);
  }

  static int create(String src) {
    long t0 = System.nanoTime();
    RuntimeShader rs;
    try {
      rs = new RuntimeShader(src);
    } catch (RuntimeException e) {
      Log.e(TAG, "AGSL program does not compile, drawing it on the CPU: " + e.getMessage());
      return 0;
    }
    long dt = System.nanoTime() - t0;
    Log.i(TAG, String.format(java.util.Locale.ROOT, "AGSL program %d: %d chars, RuntimeShader made in %.2f ms",
                             nextId, src.length(), dt / 1e6));
    int id = nextId++;
    programs.put(id, new Program(rs));
    return id;
  }

  static void release(int id) {
    programs.remove(id);
  }

  /** Programs alive (the device test checks releases). */
  static int liveCount() { return programs.size(); }

  static void forgetBitmap(int id) {
    bitmapShaders.remove(id);
  }

  private static BitmapShader shaderFor(int bitmapId) {
    if (bitmapId > 0) {
      BitmapShader bs = bitmapShaders.get(bitmapId);
      if (bs != null) return bs;
      Bitmap b = NeuiRenderer.bitmapById(bitmapId);
      if (b != null) {
        bs = new BitmapShader(b, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP);
        bs.setFilterMode(BitmapShader.FILTER_MODE_NEAREST);
        bitmapShaders.put(bitmapId, bs);
        return bs;
      }
    }
    if (unbound == null) {
      Bitmap b = Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888);
      b.eraseColor(0);
      unbound = new BitmapShader(b, Shader.TileMode.CLAMP, Shader.TileMode.CLAMP);
      unbound.setFilterMode(BitmapShader.FILTER_MODE_NEAREST);
    }
    return unbound;
  }

  /**
   * The op at ops[i] (after the opcode), as NeuiRenderer read its counts.
   * False when it could not be drawn (an unknown program, uniforms or an
   * input refused, anything the canvas threw): the caller reports the frame
   * as not drawn, and the native side keeps the program on the CPU from then
   * on (NeuiRenderer.takeFailedShaders). A sampler bitmap that is gone is
   * noted instead (noteMissingBitmap): the frame is not drawn either, but the
   * program stays on the GPU.
   */
  static boolean draw(Canvas c, int[] ops, int i, int originX, int originY) {
    Program p = programs.get(ops[i]);
    if (p == null) {
      Log.e(TAG, "AGSL program " + ops[i] + " is not known here: not drawn");
      return false;
    }
    int x = ops[i + 1], y = ops[i + 2], w = ops[i + 3], h = ops[i + 4], count = ops[i + 5];
    if (p.constants.length != count) p.constants = new float[count];
    for (int k = 0; k < count; ++k) p.constants[k] = Float.intBitsToFloat(ops[i + 6 + k]);
    int j = i + 6 + count;
    int samplers = ops[j++];
    RuntimeShader rs = p.shader;
    int save = -1;
    try {
      rs.setFloatUniform("n_c", p.constants);
      rs.setFloatUniform("n_k", Float.POSITIVE_INFINITY, Float.NaN);
      for (int k = 0; k < samplers; ++k, j += 3) {
        if (ops[j] > 0 && NeuiRenderer.bitmapById(ops[j]) == null) {
          // Not the program's fault: the frame is redrawn, the native side
          // forgets that bitmap's upload (and makes it again), the program
          // stays on the GPU.
          Log.w(TAG, "AGSL program " + ops[i] + ": sampler " + k + "'s bitmap is gone: frame redrawn");
          NeuiRenderer.noteMissingBitmap(ops[j]);
          return true;
        }
        rs.setInputBuffer(TEX[k], shaderFor(ops[j]));
        rs.setFloatUniform(TEX_SIZE[k], (float) ops[j + 1], (float) ops[j + 2]);
      }
      paint.setShader(rs);
      save = c.save();
      c.setMatrix(null);
      c.translate(originX + x, originY + y);
      c.drawRect(0f, 0f, w, h, paint);
      return true;
    } catch (RuntimeException e) {
      Log.e(TAG, "AGSL program " + ops[i] + " not drawn: " + e);
      return false;
    } finally {
      if (save >= 0) c.restoreToCount(save);
      paint.setShader(null);
    }
  }

  /**
   * The largest bitmap side the hardware canvas takes (HWUI's limit, from a
   * RecordingCanvas); a sampler's bitmap over it keeps the draw on the CPU.
   */
  static int maxBitmapSide() {
    if (maxSide == 0) {
      android.graphics.RenderNode n = new android.graphics.RenderNode("neui-probe");
      android.graphics.RecordingCanvas rc = n.beginRecording(1, 1);
      try {
        maxSide = Math.min(rc.getMaximumBitmapWidth(), rc.getMaximumBitmapHeight());
      } finally {
        n.endRecording();
      }
    }
    return maxSide;
  }
  private static int maxSide;
}
