package org.neui.test.peer;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipDescription;
import android.content.Context;
import android.graphics.Color;
import android.graphics.PixelFormat;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.provider.Settings;
import android.util.Log;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;

/**
 * The other app of the Android Stage 7 harness's external drop (AppHarness).
 * It puts an overlay window (TYPE_APPLICATION_OVERLAY; the harness grants
 * SYSTEM_ALERT_WINDOW through appops) over the top third of the screen and
 * moves its own task to the back, so the neui client stays the resumed app
 * below the overlay - a drag from a translucent Activity of another task never
 * reached the client's window on the image this was written on (the window
 * manager sent it no location at all). The overlay's view starts a global drag
 * once a finger pressed on it moves (as an app's own drag detection does). The
 * drag carries a text item and the content URI of PeerDocs' "drop only.bin" (never picked by any step,
 * so the client has no grant for it but the drop's),
 * readable by the app it is dropped on (DRAG_FLAG_GLOBAL_URI_READ: the drop
 * target must ask for the permission). Started again with the extra "remove"
 * it takes the overlay away.
 */
public final class PeerDragActivity extends Activity {
  static final String TAG = "neui-peer";
  public static final String TEXT = "peer text";
  private static View overlay;   // the application's, outliving this Activity

  @Override protected void onCreate(Bundle state) {
    super.onCreate(state);
    final Context app = getApplicationContext();
    WindowManager wm = app.getSystemService(WindowManager.class);
    if (overlay != null) {
      try { wm.removeView(overlay); } catch (RuntimeException e) { /* gone */ }
      overlay = null;
    }
    if (getIntent() != null && getIntent().getBooleanExtra("remove", false)) {
      Log.i(TAG, "drag source removed");
      finish();
      return;
    }
    if (!Settings.canDrawOverlays(this)) {
      Log.w(TAG, "drag source: no SYSTEM_ALERT_WINDOW");
      finish();
      return;
    }
    View v = new View(app) {
      private float downY;
      private boolean dragging;
      @Override public boolean onTouchEvent(MotionEvent e) {
        if (e.getActionMasked() == MotionEvent.ACTION_DOWN) { downY = e.getY(); dragging = false; }
        if (e.getActionMasked() == MotionEvent.ACTION_MOVE && !dragging && Math.abs(e.getY() - downY) > 8f) {
          dragging = true;
          beginPeerDrag(this);
        }
        return true;
      }
    };
    v.setBackgroundColor(Color.rgb(0xc0, 0x80, 0x20));
    WindowManager.LayoutParams lp = new WindowManager.LayoutParams(
        WindowManager.LayoutParams.MATCH_PARENT, getResources().getDisplayMetrics().heightPixels / 3,
        WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY,
        WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE | WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL,
        PixelFormat.OPAQUE);
    lp.gravity = Gravity.TOP;
    lp.setTitle("neui-peer-overlay");
    wm.addView(v, lp);
    overlay = v;
    Log.i(TAG, "drag source up");
    moveTaskToBack(true);
    finish();
  }

  static void beginPeerDrag(View v) {
    Uri doc = DocumentsContract.buildDocumentUri(PeerDocs.AUTHORITY, PeerDocs.SEED_DROP);
    ClipData clip = new ClipData(new ClipDescription("neui peer",
        new String[] { ClipDescription.MIMETYPE_TEXT_PLAIN, "application/octet-stream" }),
        new ClipData.Item(TEXT));
    clip.addItem(new ClipData.Item(doc));
    boolean ok = v.startDragAndDrop(clip, new View.DragShadowBuilder(v), null,
                                    View.DRAG_FLAG_GLOBAL | View.DRAG_FLAG_GLOBAL_URI_READ);
    Log.i(TAG, "drag started " + ok);
  }
}
