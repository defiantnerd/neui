// The Android entry point of a neui application: JNI_OnLoad registers the
// natives of org.neui.NeuiBridge, and NeuiActivity's first onCreate starts the
// neui thread, which calls the client's main(int, char**) - the counterpart of
// hosts/win32/winmain.cpp (plans/android-host.md, decision 4).
//
// An object of its own, pulled out of neui-xplhost only where the link asks
// for JNI_OnLoad: neui_link_example adds `-u JNI_OnLoad` to an app's shared
// library. A library that embeds neui some other way (a plugin with its own
// JNI_OnLoad) never gets it, and never needs a main().

#include <jni.h>
#include <pthread.h>
#include <android/log.h>

#include <string>
#include <vector>

#include "../../backends/hwui/hwui_backend.h"
#include "../shared/android/dialog_android.h"
#include "../shared/android/input_android.h"

// The client's main, called on the neui thread.
int main(int argc, char** argv);

namespace xpl_host
{
  // platform_android.cpp
  bool android_jni_init(JNIEnv* env);
  void android_set_assets(JNIEnv* env, jobject asset_manager);
  void android_post(int type, int frame, float a, float b, float c, float d);
  void android_post_input(int type, int frame, const int32_t i[6], int64_t t,
                          float a, float b, float c, float d);
  void android_main_returned(int code);
}

namespace
{
  JavaVM* g_vm = nullptr;
  std::vector<std::string>* g_args = nullptr;

  void* neui_thread(void*)
  {
    JNIEnv* env = nullptr;
    JavaVMAttachArgs attach = { JNI_VERSION_1_6, "neui", nullptr };
    if (g_vm->AttachCurrentThread(&env, &attach) != JNI_OK) {
      __android_log_print(ANDROID_LOG_ERROR, "neui", "cannot attach the neui thread to the VM");
      return nullptr;
    }
    std::vector<char*> argv;
    for (auto& a : *g_args) argv.push_back(&a[0]);
    argv.push_back(nullptr);
    const int code = main(static_cast<int>(g_args->size()), argv.data());
    xpl_host::android_main_returned(code);
    g_vm->DetachCurrentThread();
    return nullptr;
  }

  void JNICALL native_start(JNIEnv* env, jclass, jobjectArray args, jobject assets)
  {
    if (g_args) return;   // once per process
    xpl_host::android_set_assets(env, assets);
    g_args = new std::vector<std::string>();
    const jsize n = args ? env->GetArrayLength(args) : 0;
    for (jsize i = 0; i < n; ++i) {
      auto s = static_cast<jstring>(env->GetObjectArrayElement(args, i));
      const char* c = s ? env->GetStringUTFChars(s, nullptr) : nullptr;
      g_args->emplace_back(c ? c : "");
      if (c) env->ReleaseStringUTFChars(s, c);
      if (s) env->DeleteLocalRef(s);
    }
    if (g_args->empty()) g_args->emplace_back("neui");
    // A desktop main thread's stack, not a pthread's default: paint recursion,
    // mujson's depth cap and the .nsl compiler all go deep.
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8u * 1024u * 1024u);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t t;
    if (pthread_create(&t, &attr, neui_thread, nullptr) != 0)
      __android_log_print(ANDROID_LOG_ERROR, "neui", "cannot start the neui thread");
    pthread_attr_destroy(&attr);
  }

  void JNICALL native_post(JNIEnv*, jclass, jint type, jint frame, jfloat a, jfloat b,
                           jfloat c, jfloat d)
  {
    xpl_host::android_post(type, frame, a, b, c, d);
  }

  void JNICALL native_post_input(JNIEnv*, jclass, jint type, jint frame, jint i0, jint i1,
                                 jint i2, jint i3, jint i4, jint i5, jlong t, jfloat a,
                                 jfloat b, jfloat c, jfloat d)
  {
    const int32_t i[6] = { i0, i1, i2, i3, i4, i5 };
    xpl_host::android_post_input(type, frame, i, t, a, b, c, d);
  }

  // UI thread, inside Activity.dispatchKeyEvent: a pure function, no neui state.
  jboolean JNICALL native_key_wanted(JNIEnv*, jclass, jint meta, jint keycode, jint unicode)
  {
    return neui_detail::android_key_wanted(static_cast<uint32_t>(meta), keycode,
                                           static_cast<uint32_t>(unicode)) ? JNI_TRUE : JNI_FALSE;
  }

  // UI thread, when a DIALOG's window is sized: a pure function, no neui state.
  jintArray JNICALL native_dialog_size(JNIEnv* env, jclass, jint w_dp, jint h_dp, jfloat density,
                                       jint avail_w, jint avail_h)
  {
    const auto r = neui_detail::android_dialog_size(w_dp, h_dp, density, avail_w, avail_h);
    jintArray out = env->NewIntArray(2);
    if (!out) return nullptr;
    const jint v[2] = { r.w_px, r.h_px };
    env->SetIntArrayRegion(out, 0, 2, v);
    return out;
  }
}

// Runs on the UI thread, inside System.loadLibrary: the one place where the
// app's classes can be found by name, so every class the native side needs is
// looked up here.
extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*)
{
  g_vm = vm;
  JNIEnv* env = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
  jclass bridge = env->FindClass("org/neui/NeuiBridge");
  if (!bridge) return JNI_ERR;
  static const JNINativeMethod methods[] = {
    { "nativeStart",     "([Ljava/lang/String;Landroid/content/res/AssetManager;)V",
                         reinterpret_cast<void*>(native_start) },
    { "nativePost",      "(IIFFFF)V",           reinterpret_cast<void*>(native_post) },
    { "nativePostInput", "(IIIIIIIIJFFFF)V",    reinterpret_cast<void*>(native_post_input) },
    { "nativeKeyWanted", "(III)Z",              reinterpret_cast<void*>(native_key_wanted) },
    { "nativeDialogSize", "(IIFII)[I",          reinterpret_cast<void*>(native_dialog_size) },
  };
  if (env->RegisterNatives(bridge, methods, sizeof methods / sizeof methods[0]) != JNI_OK)
    return JNI_ERR;
  env->DeleteLocalRef(bridge);
  if (!neui_hwui_backend::jni_init(env) || !xpl_host::android_jni_init(env)) return JNI_ERR;
  return JNI_VERSION_1_6;
}
