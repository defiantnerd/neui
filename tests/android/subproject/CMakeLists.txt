# A project that pulls neui in with add_subdirectory() and packages its own
# APK with neui_android_apk() - the way an app uses neui on Android. Only
# configured, by the ctest entry neui_android_subproject_configure
# (tests/CMakeLists.txt): it proves the function works from a directory other
# than neui's own: its inputs are cache entries, so they are visible here (as
# directory-scoped variables they were empty, and the configure globbed the
# whole file system).
cmake_minimum_required(VERSION 3.15)
project(neui_android_subproject CXX)

if(NOT NEUI_SOURCE_DIR)
  message(FATAL_ERROR "configure with -DNEUI_SOURCE_DIR=<the neui checkout>")
endif()
add_subdirectory("${NEUI_SOURCE_DIR}" neui)

add_library(subproject_app SHARED app.cpp)
target_link_libraries(subproject_app PRIVATE neui)
target_link_options(subproject_app PRIVATE "-Wl,-u,JNI_OnLoad")
neui_android_apk(subproject_app LIBRARY subproject_app PACKAGE org.neui.tests.subproject)
if(NOT TARGET subproject_app_apk)
  message(FATAL_ERROR "neui_android_apk() made no subproject_app_apk target")
endif()
message(STATUS "neui subproject: subproject_app_apk configured")
