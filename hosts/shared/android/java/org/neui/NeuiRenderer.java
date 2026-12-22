package org.neui;

import android.graphics.Bitmap;
import android.graphics.BlendMode;
import android.graphics.BlendModeColorFilter;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.DashPathEffect;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PorterDuff;
import android.graphics.RadialGradient;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.fonts.Font;
import android.graphics.fonts.FontFamily;
import android.graphics.fonts.FontStyle;
import android.os.Build;
import android.util.Log;
import android.util.SparseArray;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Locale;

/**
 * The Java half of the HWUI render backend (backends/hwui/hwui_backend.cpp):
 * replays a frame's command buffer into a Canvas, and owns what the ops refer
 * to by number - bitmaps and fonts.
 *
 * The opcodes and their operand layout are defined by the C++ encoder; this
 * file must read them in the same order. Floats travel as their raw bits in
 * the int stream, text as UTF-16 in a separate char array.
 *
 * Only the drawing thread calls in here (the neui thread in an app), so
 * nothing is synchronised.
 */
public final class NeuiRenderer {
  private NeuiRenderer() {}

  static final String TAG = "neui";

  static final int OP_SAVE = 1, OP_RESTORE = 2, OP_TRANSLATE = 3, OP_ROTATE = 4, OP_SCALE = 5,
      OP_CLIP_RECT = 6, OP_CLEAR = 7, OP_FILL_RECT = 8, OP_STROKE_RECT = 9, OP_TEXT = 10,
      OP_PATH = 11, OP_FILL_PATH = 12, OP_STROKE_STYLE = 13, OP_STROKE_PATH = 14,
      OP_GRADIENT = 15, OP_FILL_RECT_SHADER = 16, OP_FILL_PATH_SHADER = 17,
      OP_STROKE_PATH_SHADER = 18, OP_BITMAP = 19, OP_RUNTIME_SHADER = 20;
  static final int V_MOVE = 1, V_LINE = 2, V_QUAD = 3, V_CUBIC = 4, V_CLOSE = 5;

  // ---- Bitmaps --------------------------------------------------------------
  // Slot 0 is never used, so id 0 means "none" on the native side. A released
  // bitmap is only dropped, never recycled: a display list already synced to
  // the RenderThread keeps its own reference (Stage 0, item 5).
  private static final ArrayList<Bitmap> bitmaps = new ArrayList<>();
  // Free ids as a plain int stack: an ArrayList<Integer> boxed every id above
  // 127, an allocation per bitmap made and released (a CPU shader image per
  // animated frame).
  private static int[] freeBitmapIds = new int[16];
  private static int freeBitmapCount;
  static { bitmaps.add(null); }

  static Bitmap createBitmap(int w, int h) {
    Bitmap b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
    b.setPremultiplied(true);
    return b;
  }

  static int registerBitmap(Bitmap b) {
    if (freeBitmapCount > 0) {
      int id = freeBitmapIds[--freeBitmapCount];
      bitmaps.set(id, b);
      return id;
    }
    bitmaps.add(b);
    return bitmaps.size() - 1;
  }

  static void releaseBitmap(int id) {
    if (id <= 0 || id >= bitmaps.size() || bitmaps.get(id) == null) return;
    bitmaps.set(id, null);
    if (freeBitmapCount == freeBitmapIds.length)
      freeBitmapIds = java.util.Arrays.copyOf(freeBitmapIds, freeBitmapCount * 2);
    freeBitmapIds[freeBitmapCount++] = id;
    if (shadersUsed) NeuiShaders.forgetBitmap(id);
  }

  static Bitmap bitmapById(int id) {
    return id > 0 && id < bitmaps.size() ? bitmaps.get(id) : null;
  }

  // ---- GPU shader programs (Stage 8) -----------------------------------------
  // AGSL through RuntimeShader, API 33+ only: org.neui.NeuiShaders is never
  // loaded below that (the native side does not ask there).
  private static boolean shadersUsed;

  /** A RuntimeShader from AGSL text: its id, 0 when it does not compile. */
  static int createShader(String src) {
    if (Build.VERSION.SDK_INT < 33) return 0;
    shadersUsed = true;
    return NeuiShaders.create(src);
  }

  static void releaseShader(int id) {
    if (shadersUsed) NeuiShaders.release(id);
  }

  /**
   * The device-px translation of the canvas a replay starts on (a patch node
   * draws in surface coordinates through translate(-bx, -by)). A shader op
   * draws in device px, so it goes back to this with setMatrix + translate.
   */
  static int originX, originY;

  /**
   * Set when a replay met a shader op on a canvas that is not hardware
   * accelerated (the frame was recorded for the GPU and went to software:
   * the fallback switched in between). The op draws nothing; the target
   * reports the frame dropped, and the next one is recorded with the CPU
   * executor's images.
   */
  static boolean shaderMissed;

  // Programs whose draw failed on a hardware canvas (NeuiShaders.draw): the
  // native side takes them after the frame and keeps them on the CPU.
  private static final int[] NO_FAILURES = new int[0];
  private static int[] failedShaders = NO_FAILURES;

  private static void noteFailedShader(int id) {
    for (int f : failedShaders) if (f == id) return;
    failedShaders = java.util.Arrays.copyOf(failedShaders, failedShaders.length + 1);
    failedShaders[failedShaders.length - 1] = id;
  }

  /** A sampler's bitmap id that was gone at a replay: the frame is not drawn. */
  static void noteMissingBitmap(int id) {
    shaderMissed = true;
    noteFailedShader(-id);
  }

  /**
   * The programs that failed since the last call (hwui_backend.cpp), and as
   * negative numbers the bitmap ids that were gone.
   */
  static int[] takeFailedShaders() {
    int[] f = failedShaders;
    failedShaders = NO_FAILURES;   // no allocation in a frame where nothing failed
    return f;
  }

  /** The largest sampler bitmap side the GPU path takes (0 below API 33). */
  static int maxShaderBitmapSide() {
    return Build.VERSION.SDK_INT >= 33 ? NeuiShaders.maxBitmapSide() : 0;
  }

  // ---- Fonts ----------------------------------------------------------------
  // A font id names (family, weight, italic); ids are never reused (the native
  // side re-defines fonts under new ids when the set of client fonts changes).
  private static final SparseArray<Typeface> fonts = new SparseArray<>();

  // Client fonts, by lower-case family: every face registered under it, so a
  // Regular and a Bold of one family resolve as one family.
  private static final HashMap<String, ArrayList<Font>> clientFamilies = new HashMap<>();
  private static final SparseArray<Object[]> clientTokens = new SparseArray<>();   // token -> {key, Font}
  private static int nextToken = 1;

  static void defineFont(int id, String family, int weight, boolean italic) {
    fonts.put(id, resolve(family, weight, italic));
  }

  /** The native side no longer uses ids below `floor` (the font set changed). */
  static void dropFontsBelow(int floor) {
    for (int i = fonts.size() - 1; i >= 0; --i)
      if (fonts.keyAt(i) < floor) fonts.removeAt(i);
  }

  private static Typeface resolve(String family, int weight, boolean italic) {
    if (weight < 1) weight = 400;
    if (weight > 1000) weight = 1000;
    if (family != null && !family.isEmpty()) {
      ArrayList<Font> faces = clientFamilies.get(family.toLowerCase(Locale.ROOT));
      if (faces != null && !faces.isEmpty()) {
        try {
          // FontFamily.Builder.addFont throws on a second face with the same
          // weight + slant, which would lose the whole family: the newest
          // registration of a style wins, older ones are left out.
          FontFamily.Builder fb = null;
          ArrayList<FontStyle> styles = new ArrayList<>();
          for (int i = faces.size() - 1; i >= 0; --i) {
            Font f = faces.get(i);
            boolean dup = false;
            for (FontStyle st : styles) if (st.equals(f.getStyle())) dup = true;
            if (dup) continue;
            styles.add(f.getStyle());
            if (fb == null) fb = new FontFamily.Builder(f);
            else fb.addFont(f);
          }
          return new Typeface.CustomFallbackBuilder(fb.build())
              .setStyle(new FontStyle(weight, italic ? FontStyle.FONT_SLANT_ITALIC
                                                     : FontStyle.FONT_SLANT_UPRIGHT))
              .setSystemFallback("sans-serif")
              .build();
        } catch (RuntimeException e) {
          Log.w(TAG, "client font family '" + family + "' failed: " + e);
        }
      }
    }
    // A family Android does not know resolves to the default, as an unknown
    // family does on the desktop backends.
    Typeface base = (family == null || family.isEmpty())
        ? Typeface.DEFAULT : Typeface.create(family, Typeface.NORMAL);
    return Typeface.create(base, weight, italic);
  }

  // Linear metrics: text is laid out at its logical size and drawn under the
  // display scale, so advances must not be hinted (rounded) at the logical
  // size - measuring and drawing then agree at every density.
  static final int TEXT_FLAGS = Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG | Paint.LINEAR_TEXT_FLAG;
  private static final Paint measurePaint = new Paint(TEXT_FLAGS);

  private static Paint fontPaint(Paint p, int id, float size) {
    Typeface tf = fonts.get(id);
    p.setTypeface(tf != null ? tf : Typeface.DEFAULT);
    p.setTextSize(size);
    return p;
  }

  // getRunAdvance, not measureText: measureText rounds its result up to a
  // whole logical px, which would put a caret up to a pixel off the glyphs.
  static float measure(int id, float size, char[] text, int len) {
    return fontPaint(measurePaint, id, size).getRunAdvance(text, 0, len, 0, len, false, len);
  }

  /** out[0] = ascent (positive, above the baseline), out[1] = descent. */
  static void metrics(int id, float size, float[] out) {
    Paint.FontMetrics fm = fontPaint(measurePaint, id, size).getFontMetrics();
    out[0] = -fm.ascent;
    out[1] = fm.descent;
  }

  /** A client font from its bytes (Stage 0, item 7b); 0 = not a usable font. */
  static int registerFont(byte[] data, String family) {
    try {
      ByteBuffer buf = ByteBuffer.allocateDirect(data.length);
      buf.put(data);
      buf.rewind();
      Font font = new Font.Builder(buf).build();
      String key = family.toLowerCase(Locale.ROOT);
      ArrayList<Font> faces = clientFamilies.get(key);
      if (faces == null) { faces = new ArrayList<>(); clientFamilies.put(key, faces); }
      faces.add(font);
      int token = nextToken++;
      clientTokens.put(token, new Object[] { key, font });
      return token;
    } catch (Exception e) {
      Log.w(TAG, "registerFont '" + family + "' failed: " + e);
      return 0;
    }
  }

  static void unregisterFont(int token) {
    Object[] entry = clientTokens.get(token);
    if (entry == null) return;
    clientTokens.remove(token);
    ArrayList<Font> faces = clientFamilies.get((String) entry[0]);
    if (faces == null) return;
    faces.remove(entry[1]);
    if (faces.isEmpty()) clientFamilies.remove((String) entry[0]);
  }

  // ---- Replay -----------------------------------------------------------------

  private static final Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
  private static final Paint stroke = new Paint(Paint.ANTI_ALIAS_FLAG);
  private static final Paint textPaint = new Paint(TEXT_FLAGS);
  private static final Paint bitmapPaint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
  private static final Path path = new Path();
  private static final RectF rectF = new RectF();
  private static final Rect rect = new Rect();
  private static Shader shader;
  // Keyed by the tint itself; a SparseArray does not box the key.
  private static final SparseArray<BlendModeColorFilter> tints = new SparseArray<>();

  static {
    fill.setStyle(Paint.Style.FILL);
    stroke.setStyle(Paint.Style.STROKE);
    textPaint.setStyle(Paint.Style.FILL);
  }

  private static float f(int bits) { return Float.intBitsToFloat(bits); }

  private static final Paint.Cap[] CAPS = { Paint.Cap.BUTT, Paint.Cap.ROUND, Paint.Cap.SQUARE };
  private static final Paint.Join[] JOINS = { Paint.Join.MITER, Paint.Join.ROUND, Paint.Join.BEVEL };
  private static final Shader.TileMode[] TILES =
      { Shader.TileMode.CLAMP, Shader.TileMode.REPEAT, Shader.TileMode.MIRROR };

  /**
   * Replays ops[0..n) into c. Returns false on an op it does not know or one
   * that runs past n (a truncated buffer): it stops there, without reading
   * the stale ints beyond n as counts for an allocation.
   */
  static boolean replay(Canvas c, int[] ops, int n, char[] text) {
    if (n < 0 || n > ops.length) return false;
    try {
      return replayOps(c, ops, n, text);
    } catch (IndexOutOfBoundsException e) {
      Log.e(TAG, "replay: malformed command buffer: " + e);
      return false;
    }
  }

  // A count read from the buffer that cannot fit in what is left of it.
  private static boolean badCount(int count, int per, int i, int n) {
    return count < 0 || (long) count * per > (long) (n - i);
  }

  // The fixed operands of each op (variable parts are checked where read);
  // -1 = not an op.
  private static final int[] OPERANDS = {
    -1, 0, 0, 2, 1, 2, 4, 1, 5, 6, 7, 1, 2, 5, 1, 8, 4, 1, 0, 12, 6,
  };

  private static boolean replayOps(Canvas c, int[] ops, int n, char[] text) {
    int i = 0;
    while (i < n) {
      final int op = ops[i++];
      if (op <= 0 || op >= OPERANDS.length || OPERANDS[op] < 0 || OPERANDS[op] > n - i) {
        Log.e(TAG, "replay: bad or truncated op " + op + " at " + (i - 1));
        return false;
      }
      switch (op) {
        case OP_SAVE: c.save(); break;
        case OP_RESTORE: c.restore(); break;
        case OP_TRANSLATE: c.translate(f(ops[i]), f(ops[i + 1])); i += 2; break;
        case OP_ROTATE: c.rotate(f(ops[i])); i += 1; break;
        case OP_SCALE: c.scale(f(ops[i]), f(ops[i + 1])); i += 2; break;
        case OP_CLIP_RECT: {
          float x = f(ops[i]), y = f(ops[i + 1]);
          c.clipRect(x, y, x + f(ops[i + 2]), y + f(ops[i + 3]));
          i += 4;
          break;
        }
        case OP_CLEAR: c.drawColor(ops[i++], PorterDuff.Mode.SRC); break;
        case OP_FILL_RECT: {
          float x = f(ops[i]), y = f(ops[i + 1]);
          fill.setShader(null);
          fill.setColor(ops[i + 4]);
          c.drawRect(x, y, x + f(ops[i + 2]), y + f(ops[i + 3]), fill);
          i += 5;
          break;
        }
        case OP_STROKE_RECT: {
          float x = f(ops[i]), y = f(ops[i + 1]);
          stroke.setShader(null);
          stroke.setPathEffect(null);
          stroke.setStrokeCap(Paint.Cap.BUTT);
          stroke.setStrokeJoin(Paint.Join.MITER);
          stroke.setStrokeMiter(4f);
          stroke.setStrokeWidth(f(ops[i + 4]));
          stroke.setColor(ops[i + 5]);
          c.drawRect(x, y, x + f(ops[i + 2]), y + f(ops[i + 3]), stroke);
          i += 6;
          break;
        }
        case OP_TEXT: {
          if (ops[i + 5] < 0 || ops[i + 6] < 0 || (long) ops[i + 5] + ops[i + 6] > text.length) return false;
          fontPaint(textPaint, ops[i + 2], f(ops[i + 3]));
          textPaint.setColor(ops[i + 4]);
          c.drawText(text, ops[i + 5], ops[i + 6], f(ops[i]), f(ops[i + 1]), textPaint);
          i += 7;
          break;
        }
        case OP_PATH: {
          path.rewind();
          int verbs = ops[i++];
          if (badCount(verbs, 1, i, n)) return false;
          for (int v = 0; v < verbs; ++v) {
            if (i >= n) return false;
            int need = ops[i] == V_MOVE || ops[i] == V_LINE ? 2 : ops[i] == V_QUAD ? 4
                     : ops[i] == V_CUBIC ? 6 : 0;
            if (need > n - i - 1) return false;
            switch (ops[i++]) {
              case V_MOVE: path.moveTo(f(ops[i]), f(ops[i + 1])); i += 2; break;
              case V_LINE: path.lineTo(f(ops[i]), f(ops[i + 1])); i += 2; break;
              case V_QUAD: path.quadTo(f(ops[i]), f(ops[i + 1]), f(ops[i + 2]), f(ops[i + 3])); i += 4; break;
              case V_CUBIC:
                path.cubicTo(f(ops[i]), f(ops[i + 1]), f(ops[i + 2]), f(ops[i + 3]),
                             f(ops[i + 4]), f(ops[i + 5]));
                i += 6;
                break;
              case V_CLOSE: path.close(); break;
              default: return false;
            }
          }
          break;
        }
        case OP_FILL_PATH:
          fill.setShader(null);
          fill.setColor(ops[i]);
          path.setFillType(ops[i + 1] != 0 ? Path.FillType.EVEN_ODD : Path.FillType.WINDING);
          c.drawPath(path, fill);
          i += 2;
          break;
        case OP_STROKE_STYLE: {
          stroke.setStrokeWidth(f(ops[i]));
          int cap = ops[i + 1], join = ops[i + 2];
          stroke.setStrokeCap(CAPS[cap >= 0 && cap < 3 ? cap : 0]);
          stroke.setStrokeJoin(JOINS[join >= 0 && join < 3 ? join : 0]);
          stroke.setStrokeMiter(f(ops[i + 3]));
          int nd = ops[i + 4];
          i += 5;
          if (badCount(nd, 1, i, n - 1)) return false;
          if (nd > 0) {
            stroke.setPathEffect(dash(ops, i, nd));
          } else {
            stroke.setPathEffect(null);
          }
          i += nd + 1;
          break;
        }
        case OP_STROKE_PATH:
          stroke.setShader(null);
          stroke.setColor(ops[i++]);
          path.setFillType(Path.FillType.WINDING);
          c.drawPath(path, stroke);
          break;
        case OP_GRADIENT: i = gradient(ops, i, n); if (i < 0) return false; break;
        case OP_FILL_RECT_SHADER: {
          float x = f(ops[i]), y = f(ops[i + 1]);
          fill.setColor(Color.BLACK);
          fill.setShader(shader);
          if (shader != null) c.drawRect(x, y, x + f(ops[i + 2]), y + f(ops[i + 3]), fill);
          fill.setShader(null);
          i += 4;
          break;
        }
        case OP_FILL_PATH_SHADER:
          fill.setColor(Color.BLACK);
          fill.setShader(shader);
          path.setFillType(ops[i++] != 0 ? Path.FillType.EVEN_ODD : Path.FillType.WINDING);
          if (shader != null) c.drawPath(path, fill);
          fill.setShader(null);
          break;
        case OP_STROKE_PATH_SHADER:
          stroke.setColor(Color.BLACK);
          stroke.setShader(shader);
          path.setFillType(Path.FillType.WINDING);
          if (shader != null) c.drawPath(path, stroke);
          stroke.setShader(null);
          break;
        case OP_BITMAP: i = bitmap(c, ops, i); break;
        case OP_RUNTIME_SHADER: {
          // id, x, y, w, h, count, count floats, samplers, 3 ints per sampler.
          int count = ops[i + 5];
          if (badCount(count, 1, i + 6, n - 1)) return false;
          int samplers = ops[i + 6 + count];
          if (samplers < 0 || samplers > 4 || badCount(samplers, 3, i + 7 + count, n)) return false;
          if (!c.isHardwareAccelerated() || !shadersUsed) shaderMissed = true;
          else if (!NeuiShaders.draw(c, ops, i, originX, originY)) {
            shaderMissed = true;
            noteFailedShader(ops[i]);
          }
          i += 7 + count + samplers * 3;
          break;
        }
        default:
          Log.e(TAG, "replay: unknown op " + op + " at " + (i - 1));
          return false;
      }
      if (i > n) {   // the op's operands ran past the end of the frame
        Log.e(TAG, "replay: op " + op + " runs past the end of the buffer");
        return false;
      }
    }
    return true;
  }

  // The dash effect for nd lengths at ops[i] and the phase after them: the
  // last one made is reused while the pattern repeats (a dashed outline
  // redrawn every frame allocated two objects per stroke).
  private static int[] lastDash = new int[0];
  private static DashPathEffect lastDashEffect;

  private static DashPathEffect dash(int[] ops, int i, int nd) {
    boolean same = lastDashEffect != null && lastDash.length == nd + 1;
    for (int k = 0; same && k <= nd; ++k) same = lastDash[k] == ops[i + k];
    if (same) return lastDashEffect;
    float[] d = new float[nd];
    for (int k = 0; k < nd; ++k) d[k] = f(ops[i + k]);
    lastDash = java.util.Arrays.copyOfRange(ops, i, i + nd + 1);
    lastDashEffect = new DashPathEffect(d, f(ops[i + nd]));
    return lastDashEffect;
  }

  // kind, start xy, end xy, radius, extend, count, then count x (offset, argb).
  // Returns the index after the op, or -1 when it runs past n.
  private static int gradient(int[] ops, int i, int n) {
    int kind = ops[i];
    float sx = f(ops[i + 1]), sy = f(ops[i + 2]), ex = f(ops[i + 3]), ey = f(ops[i + 4]);
    float r = f(ops[i + 5]);
    int extend = ops[i + 6], count = ops[i + 7];
    i += 8;
    if (count < 2 || badCount(count, 2, i, n)) return -1;
    float[] pos = new float[count];
    int[] colors = new int[count];
    for (int k = 0; k < count; ++k) {
      pos[k] = f(ops[i + k * 2]);
      colors[k] = ops[i + k * 2 + 1];
    }
    i += count * 2;
    Shader.TileMode tile = TILES[extend >= 0 && extend < 3 ? extend : 0];
    if (kind == 0) {
      shader = new LinearGradient(sx, sy, ex, ey, colors, pos, tile);
    } else if (sx == ex && sy == ey || Build.VERSION.SDK_INT < 31) {
      // API 29 / 30 have no two-point form: the focal point is dropped there.
      shader = new RadialGradient(sx, sy, r, colors, pos, tile);
    } else {
      // The focal point (end) is the inner circle of radius 0, the centre
      // (start) carries the outer one - Canvas 2D's createRadialGradient.
      long[] packed = new long[count];
      for (int k = 0; k < count; ++k) packed[k] = Color.pack(colors[k]);
      shader = new RadialGradient(ex, ey, 0f, sx, sy, r, packed, pos, tile);
    }
    return i;
  }

  // id, src xywh (bitmap px), dst xywh, alpha, tinted, tint (opaque ARGB).
  private static int bitmap(Canvas c, int[] ops, int i) {
    Bitmap b = ops[i] > 0 && ops[i] < bitmaps.size() ? bitmaps.get(ops[i]) : null;
    float sx = f(ops[i + 1]), sy = f(ops[i + 2]), sw = f(ops[i + 3]), sh = f(ops[i + 4]);
    float dx = f(ops[i + 5]), dy = f(ops[i + 6]), dw = f(ops[i + 7]), dh = f(ops[i + 8]);
    float alpha = f(ops[i + 9]);
    boolean tinted = ops[i + 10] != 0;
    int tint = ops[i + 11];
    i += 12;
    if (b == null) return i;
    bitmapPaint.setAlpha(Math.max(0, Math.min(255, Math.round(alpha * 255f))));
    if (tinted) {
      // Multiplicative tint: RGB times the tint inside the bitmap's own
      // alpha; the tint's alpha is already in `alpha`.
      BlendModeColorFilter cf = tints.get(tint);
      if (cf == null) {
        if (tints.size() > 256) tints.clear();
        cf = new BlendModeColorFilter(tint, BlendMode.MODULATE);
        tints.put(tint, cf);
      }
      bitmapPaint.setColorFilter(cf);
    } else {
      bitmapPaint.setColorFilter(null);
    }
    rectF.set(dx, dy, dx + dw, dy + dh);
    if (isWhole(sx) && isWhole(sy) && isWhole(sw) && isWhole(sh)) {
      rect.set(Math.round(sx), Math.round(sy), Math.round(sx + sw), Math.round(sy + sh));
      c.drawBitmap(b, rect, rectF, bitmapPaint);
    } else {
      // A fractional source region: map it onto the destination and clip.
      c.save();
      c.clipRect(rectF);
      c.translate(dx, dy);
      c.scale(dw / sw, dh / sh);
      c.translate(-sx, -sy);
      c.drawBitmap(b, 0f, 0f, bitmapPaint);
      c.restore();
    }
    return i;
  }

  private static boolean isWhole(float v) { return Math.abs(v - Math.round(v)) < 1e-3f; }

  /** An off-screen frame: a software Canvas over the context's Bitmap. */
  static boolean replayToBitmap(Bitmap target, int[] ops, int n, char[] text) {
    Canvas c = new Canvas(target);
    return replay(c, ops, n, text);
  }
}
