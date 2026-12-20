cmake_minimum_required(VERSION 3.15)

# Android rendering backend for the crossplatform host (plans/android-host.md):
# android.graphics.Canvas through HWUI on the GPU, a software Canvas(Bitmap)
# for off-screen contexts. Its Java half (org.neui.NeuiRenderer /
# NeuiSurfaceTarget) lives with the rest of the Java glue in
# hosts/shared/android/java and is compiled into each APK by
# cmake/NeuiAndroid.cmake.
if(NOT ANDROID)
  return()
endif()

add_library(neui-backend-hwui hwui_backend.cpp)

target_include_directories(neui-backend-hwui
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
  PUBLIC  ${PROJECT_SOURCE_DIR}/include
)

# jnigraphics: AndroidBitmap_* (bitmap pixels in and out); log: errors from
# the JNI glue.
target_link_libraries(neui-backend-hwui PUBLIC jnigraphics log)
