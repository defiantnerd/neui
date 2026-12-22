package org.neui;

import android.graphics.PixelFormat;
import android.hardware.HardwareBuffer;
import android.media.Image;
import android.media.ImageReader;
import android.os.SystemClock;

import java.nio.ByteBuffer;

/**
 * Test only (tests/shader_gpu_smoke_android.cpp): a NeuiSurfaceTarget drawing
 * into an ImageReader instead of a window, so a frame the HWUI backend
 * presents on the GPU - the production path: present / presentPatch, base and
 * patch nodes, HardwareRenderer.syncAndDraw - can be read back with its alpha
 * (the renderer is made translucent through the target's test hook). In the
 * org.neui package for the target's package-private surface calls.
 */
public final class ShaderSmokeSurface {
  public final NeuiSurfaceTarget target = new NeuiSurfaceTarget();
  private final ImageReader reader;
  public final int width, height;

  public ShaderSmokeSurface(int w, int h) {
    NeuiSurfaceTarget.testTranslucent = true;
    width = w;
    height = h;
    reader = ImageReader.newInstance(w, h, PixelFormat.RGBA_8888, 3,
        HardwareBuffer.USAGE_GPU_COLOR_OUTPUT | HardwareBuffer.USAGE_CPU_READ_OFTEN);
    target.surfaceChanged(reader.getSurface(), w, h);
  }

  /**
   * The newest frame's pixels as premultiplied RGBA rows of width * 4 bytes
   * into `out`, waiting up to 2 s for a frame; older queued frames are
   * dropped. False when none came.
   */
  public boolean read(byte[] out) {
    return readWithin(out, 2000);
  }

  /** read() waiting up to `ms` (the compile measurements: a cold compile can take seconds). */
  public boolean readWithin(byte[] out, long ms) {
    long end = SystemClock.uptimeMillis() + ms;
    Image img = null;
    while (img == null && SystemClock.uptimeMillis() < end) {
      img = reader.acquireLatestImage();
      if (img == null) SystemClock.sleep(2);
    }
    if (img == null) return false;
    try {
      Image.Plane p = img.getPlanes()[0];
      ByteBuffer b = p.getBuffer();
      int stride = p.getRowStride();
      for (int y = 0; y < height; ++y) {
        b.position(y * stride);
        b.get(out, y * width * 4, width * 4);
      }
    } finally {
      img.close();
    }
    return true;
  }

  /** Drops every frame queued so far (so the next read is a new one). */
  public void drain() {
    Image img;
    while ((img = reader.acquireLatestImage()) != null) img.close();
  }

  public void release() {
    target.releaseRenderer();
    target.surfaceDestroyed(reader.getSurface());
    reader.close();
    NeuiSurfaceTarget.testTranslucent = false;
  }

  public static long liveShaderPrograms() { return NeuiShaders.liveCount(); }

  /**
   * The warm-up experiment (NEUI_SMOKE_WARMUP): draws `agsl` once on a
   * throwaway HardwareRenderer over a 1 x 1 ImageReader - the way a program
   * could be compiled before its first real use - and returns how long the
   * calling thread was blocked, in ns. `floats` is the size of n_c.
   */
  public static long warm(String agsl, int floats, int samplers) {
    long t0 = System.nanoTime();
    android.graphics.RuntimeShader rs = new android.graphics.RuntimeShader(agsl);
    rs.setFloatUniform("n_c", new float[floats]);
    rs.setFloatUniform("n_k", Float.POSITIVE_INFINITY, Float.NaN);
    for (int k = 0; k < samplers; ++k) {
      android.graphics.Bitmap b = android.graphics.Bitmap.createBitmap(1, 1, android.graphics.Bitmap.Config.ARGB_8888);
      android.graphics.BitmapShader bs = new android.graphics.BitmapShader(b, android.graphics.Shader.TileMode.CLAMP,
          android.graphics.Shader.TileMode.CLAMP);
      bs.setFilterMode(android.graphics.BitmapShader.FILTER_MODE_NEAREST);
      rs.setInputBuffer("n_t" + k, bs);
      rs.setFloatUniform("n_ts" + k, 1f, 1f);
    }
    ImageReader r = ImageReader.newInstance(1, 1, PixelFormat.RGBA_8888, 2,
        HardwareBuffer.USAGE_GPU_COLOR_OUTPUT | HardwareBuffer.USAGE_CPU_READ_OFTEN);
    android.graphics.HardwareRenderer hr = new android.graphics.HardwareRenderer();
    android.graphics.RenderNode root = new android.graphics.RenderNode("warm");
    root.setPosition(0, 0, 1, 1);
    android.graphics.RecordingCanvas c = root.beginRecording(1, 1);
    android.graphics.Paint p = new android.graphics.Paint();
    p.setShader(rs);
    c.drawRect(0, 0, 1, 1, p);
    root.endRecording();
    hr.setContentRoot(root);
    hr.setSurface(r.getSurface());
    hr.createRenderRequest().setWaitForPresent(false).syncAndDraw();
    long dt = System.nanoTime() - t0;
    warmRenderers.add(new Object[] { hr, r });   // released by warmDone
    return dt;
  }
  private static final java.util.ArrayList<Object[]> warmRenderers = new java.util.ArrayList<>();

  public static void warmDone() {
    for (Object[] o : warmRenderers) {
      ((android.graphics.HardwareRenderer) o[0]).destroy();
      ((ImageReader) o[1]).close();
    }
    warmRenderers.clear();
  }
}
