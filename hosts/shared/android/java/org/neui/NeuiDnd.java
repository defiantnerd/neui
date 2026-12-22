package org.neui;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipDescription;
import android.graphics.Bitmap;
import android.net.Uri;
import android.util.Log;
import android.util.SparseArray;
import android.view.DragAndDropPermissions;
import android.view.DragEvent;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;

import java.nio.ByteBuffer;
import java.util.concurrent.ConcurrentHashMap;

/**
 * Drag and drop on Android (plans/android-host.md, Stage 7).
 *
 * Drops from other apps: every {@link NeuiSurfaceView} answers Android's drag
 * events for its frame while that frame is a drop target (the neui thread
 * registers it). Enter / location / exit / drop become EV_DND records; the
 * documents of a drop are copied on the neui thread under the permission
 * Activity.requestDragAndDropPermissions grants here, which is released once
 * the neui thread is done. A drop must be accepted or refused at once on the
 * UI thread, which never waits on neui: the answer is the verdict the neui
 * thread gave for the last location it was told about (a few ms old).
 *
 * In-app drags (NEUI_API_DND::begin_drag) are the neui thread's own: it takes
 * over the pointer stream the drag was started from. Their preview image is an
 * ImageView over the frame's view that the UI thread moves with the pointer
 * itself - no round trip.
 */
final class NeuiDnd {
  private NeuiDnd() {}

  static final String TAG = "neui";

  // EV_DND kinds (platform_android.cpp).
  static final int ENTER = 1, LOCATION = 2, EXIT = 3, DROP = 4, ENDED = 5;

  /** Frames that are drop targets (written on the neui thread). */
  private static final ConcurrentHashMap<Integer, Boolean> targets = new ConcurrentHashMap<>();
  /** The neui thread's answer to the last location per frame (NEUI_DND_ACTION_*). */
  private static final ConcurrentHashMap<Integer, Integer> verdicts = new ConcurrentHashMap<>();
  /** The permissions of drops whose documents the neui thread is still copying (UI thread). */
  private static final SparseArray<DragAndDropPermissions> held = new SparseArray<>();
  private static int nextDrop = 1;   // UI thread

  // ---- Called on the neui thread --------------------------------------------------

  static void setTarget(int frame, boolean on) {
    if (on) targets.put(frame, Boolean.TRUE);
    else { targets.remove(frame); verdicts.remove(frame); }
  }

  static void verdict(int frame, int action) {
    verdicts.put(frame, action);
  }

  /** The drop's documents are copied: its permission goes. */
  static void release(int dropId) {
    if (dropId == 0) return;
    NeuiBridge.ui.post(() -> {
      DragAndDropPermissions p = held.get(dropId);
      held.remove(dropId);
      if (p != null) {
        try { p.release(); } catch (RuntimeException e) { Log.w(TAG, "releasing drop permissions: " + e); }
      }
    });
  }

  // ---- Drag events (UI thread, NeuiSurfaceView.onDragEvent) -------------------------

  static boolean onDragEvent(NeuiSurfaceView v, DragEvent e) {
    final int frame = v.target.frameId;
    if (frame == 0 || !targets.containsKey(frame) || NeuiBridge.ending) return false;
    final float x = e.getX(), y = e.getY();
    switch (e.getAction()) {
      case DragEvent.ACTION_DRAG_STARTED:
        return true;   // this view wants the drag's events
      case DragEvent.ACTION_DRAG_ENTERED:
        verdicts.put(frame, 0);
        NeuiBridge.postDnd(frame, ENTER, x, y, 0, mimes(e.getClipDescription()), null, null, null);
        return true;
      case DragEvent.ACTION_DRAG_LOCATION:
        NeuiBridge.postDnd(frame, LOCATION, x, y, 0, null, null, null, null);
        return true;
      case DragEvent.ACTION_DRAG_EXITED:
        NeuiBridge.postDnd(frame, EXIT, x, y, 0, null, null, null, null);
        return true;
      case DragEvent.ACTION_DROP: {
        Integer act = verdicts.get(frame);
        if (act == null || act == 0) {
          NeuiBridge.postDnd(frame, EXIT, x, y, 0, null, null, null, null);
          return false;
        }
        ClipData clip = e.getClipData();
        StringBuilder text = new StringBuilder(), uris = new StringBuilder();
        String html = null;
        if (clip != null) {
          for (int k = 0; k < clip.getItemCount(); ++k) {
            ClipData.Item it = clip.getItemAt(k);
            Uri u = it.getUri();
            if (u != null) uris.append(u.toString()).append('\n');
            CharSequence t = it.getText();   // an item may carry text beside its URI
            if (t != null) {
              if (text.length() > 0) text.append('\n');
              text.append(t);
            }
            if (html == null && it.getHtmlText() != null) html = it.getHtmlText();
          }
        }
        int id = 0;
        if (uris.length() > 0 && v.getContext() instanceof Activity) {
          // The grant for another app's content URIs, for as long as the neui
          // thread copies them (released by release()).
          DragAndDropPermissions p = ((Activity) v.getContext()).requestDragAndDropPermissions(e);
          if (p != null) {
            id = nextDrop++;
            held.put(id, p);
          }
        }
        NeuiBridge.postDnd(frame, DROP, x, y, id, mimes(e.getClipDescription()),
                           clip != null && text.length() > 0 ? text.toString() : null, html,
                           uris.length() > 0 ? uris.toString() : null);
        return true;
      }
      case DragEvent.ACTION_DRAG_ENDED:
        NeuiBridge.postDnd(frame, ENDED, x, y, 0, null, null, null, null);
        return true;
      default:
        return false;
    }
  }

  private static String mimes(ClipDescription d) {
    if (d == null) return "";
    StringBuilder sb = new StringBuilder();
    for (int k = 0; k < d.getMimeTypeCount(); ++k) sb.append(d.getMimeType(k)).append('\n');
    return sb.toString();
  }

  // ---- In-app drag preview (UI thread) --------------------------------------------------

  private static ImageView preview;   // over the view of `previewFrame`
  private static int previewFrame;
  private static float hotX, hotY;     // px from the image's top-left

  /**
   * Called on the neui thread: show `rgba` (premultiplied RGBA, w x h px of
   * the bitmap, drawn wPx x hPx on screen) over frame `frame`'s view, its hot
   * spot (px on screen, -1 = centre) at the pointer. Null pixels: no preview
   * (the old one goes).
   */
  static void showPreview(int frame, byte[] rgba, int w, int h, int wPx, int hPx, float hx, float hy) {
    Bitmap b = null;
    if (rgba != null && w > 0 && h > 0) {
      try {
        b = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        b.copyPixelsFromBuffer(ByteBuffer.wrap(rgba));
      } catch (RuntimeException e) {
        Log.w(TAG, "drag preview: " + e);
        b = null;
      }
    }
    final Bitmap bmp = b;
    NeuiBridge.ui.post(() -> {
      hidePreviewNow();
      if (bmp == null) return;
      NeuiSurfaceView v = viewOf(frame);
      if (v == null || !(v.getParent() instanceof ViewGroup)) return;
      ImageView iv = new ImageView(v.getContext());
      iv.setImageBitmap(bmp);
      iv.setScaleType(ImageView.ScaleType.FIT_XY);
      iv.setAlpha(0.8f);
      FrameLayout.LayoutParams lp = new FrameLayout.LayoutParams(wPx, hPx);
      lp.gravity = android.view.Gravity.TOP | android.view.Gravity.START;
      ((ViewGroup) v.getParent()).addView(iv, lp);
      preview = iv;
      previewFrame = frame;
      hotX = hx >= 0 ? hx : wPx / 2f;
      hotY = hy >= 0 ? hy : hPx / 2f;
      movePreview(v, v.lastX, v.lastY);
    });
  }

  static void hidePreview() {
    NeuiBridge.ui.post(NeuiDnd::hidePreviewNow);
  }

  private static void hidePreviewNow() {
    ImageView iv = preview;
    preview = null;
    previewFrame = 0;
    if (iv != null && iv.getParent() instanceof ViewGroup) ((ViewGroup) iv.getParent()).removeView(iv);
  }

  /**
   * The pointer moved over `v` (view px): the preview follows. UI thread.
   * Placed by its layout margins, NOT by a translation: the window over a
   * SurfaceView is composited with a transparent-region hint built from the
   * views' LAYOUT bounds (View.gatherTransparentRegion), so a view moved by
   * translation into the SurfaceView's hole is drawn but cut away by the
   * compositor - the first version's preview never showed on screen.
   */
  static void movePreview(NeuiSurfaceView v, float x, float y) {
    ImageView iv = preview;
    if (iv == null || v.target.frameId != previewFrame) return;
    if (!(iv.getLayoutParams() instanceof FrameLayout.LayoutParams)) return;
    FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) iv.getLayoutParams();
    final int l = Math.round(v.getX() + x - hotX), t = Math.round(v.getY() + y - hotY);
    if (lp.leftMargin == l && lp.topMargin == t) return;
    lp.leftMargin = l;
    lp.topMargin = t;
    iv.setLayoutParams(lp);
  }

  private static NeuiSurfaceView viewOf(int frame) {
    NeuiActivity a = NeuiBridge.activity;
    NeuiSurfaceView v = a != null ? a.surfaceView() : null;
    if (v != null && v.target.frameId == frame) return v;
    return NeuiDialogs.viewFor(frame);
  }
}
