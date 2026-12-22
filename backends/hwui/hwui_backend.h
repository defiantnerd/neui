#pragma once
#include <jni.h>
#include <cstdint>
#include <neui/neui.h>

// Android rendering backend - implements neui_render_backend_t on top of
// android.graphics.Canvas (plans/android-host.md, decision 2).
//
// Every draw call is encoded into a native command buffer; end_frame hands
// the whole frame to Java in ONE call (org.neui.NeuiRenderer), which replays
// it into the RecordingCanvas of a RenderNode that a HardwareRenderer bound to
// the frame's Surface draws on the GPU (HWUI). Off-screen contexts replay the
// same buffer into a software Canvas(Bitmap), so a surface and a window draw
// through one code path. Measuring text is the one synchronous crossing, and
// sits behind a C++ cache.
//
// Window contexts: create_context's native_handle is a JNI global reference
// to the frame's org.neui.NeuiSurfaceTarget (the platform layer owns it and
// keeps it alive for the context's lifetime). width / height are the
// surface's physical pixels, as on the other backends.
//
// Threads: one thread draws (the neui thread in an app). The JavaVM and the
// Java classes are taken in jni_init, which must run on a thread that can see
// the app's class loader (JNI_OnLoad) - a pthread attached later cannot find
// app classes by name.

namespace neui_hwui_backend
{
  // Caches the VM, the org.neui classes and their method ids. Call once from
  // JNI_OnLoad (or any thread that loaded the app's classes) before the first
  // backend call. Returns false when a class or method is missing (the Java
  // glue is not in the APK), in which case every context creation fails.
  bool jni_init(JNIEnv* env);

  // Returns a pointer to the HWUI backend's neui_render_backend_t.
  neui_render_backend_t* get_backend();

  // The exact display density (physical px per logical px, 1 logical px =
  // 1 dp) for a window context. update_dpi takes an integer DPI, but Android
  // densities are fractional (2.625, 2.75); the platform passes the real
  // value through here after update_dpi. Takes effect at the next begin_frame.
  void set_scale(neui_render_ctx_t ctx, float scale);

  // The vsync time (CLOCK_MONOTONIC ns) of the frame the next end_frame
  // presents, from AChoreographer; 0 = now. HWUI uses it for animation timing
  // and frame pacing.
  void set_vsync_time(int64_t vsync_ns);

  // What the last end_frame of a window context did with its frame.
  enum PresentStatus : int
  {
    present_ok          = 0,   // drawn and handed to the GPU (or posted, software)
    present_no_surface  = 1,   // no Surface bound (paused, being destroyed): dropped
    present_failed      = 2,   // the Java side threw or the replay failed: dropped
    present_dropped     = 3,   // HWUI skipped the frame (SYNC_FRAME_DROPPED): paint it again
  };
  PresentStatus last_present_status(neui_render_ctx_t ctx);

  // A Java String from UTF-8 (a local reference), built with NewString over
  // UTF-16 so that client text that is not modified UTF-8 (an embedded NUL, a
  // 4-byte sequence, malformed bytes - each becomes U+FFFD) cannot abort the
  // VM under CheckJNI as NewStringUTF would.
  jstring new_jstring(JNIEnv* env, const char* utf8);

  // Whether the last presented frame of a window context was recorded into a
  // hardware-accelerated canvas, as the canvas itself reports it.
  bool last_frame_hardware(neui_render_ctx_t ctx);
}
