cmake_minimum_required(VERSION 3.15)

add_library(neui-xplhost
  host.cpp
  widgets.cpp
  asset_manager.cpp
  a11y_adapter.cpp
)

target_include_directories(neui-xplhost
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
          ${PROJECT_SOURCE_DIR}/hosts/shared
  PUBLIC  ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(neui-xplhost PRIVATE neui neui-qrcodegen)

if(WIN32 AND NEUI_WITH_LVGL)
  # LVGL host prototype (plans/lvgl-host-approach-c.md): the xpl host is
  # built with the LVGL platform layer + backend instead of the native
  # Win32/D2D pairing. The registered host id stays neui.host.crossplatform;
  # backend + platform are paired per build, exactly like Linux.
  target_sources(neui-xplhost PRIVATE platform_lvgl.cpp)
  target_compile_definitions(neui-xplhost PRIVATE NEUI_PLATFORM_LVGL=1 NEUI_NO_SHADERS=1)
  target_include_directories(neui-xplhost SYSTEM PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/stb)
  # windowsapp.lib as in the native-Win32 branch below: host.cpp compiles the
  # C++/WinRT theme provider on every _WIN32 build, LVGL or not.
  target_link_libraries(neui-xplhost PRIVATE neui-backend-lvgl windowsapp)
elseif(WIN32)
  # a11y_win32.cpp is the UI Automation provider (NEUI_API_A11Y); its own TU so
  # the COM machinery stays out of the platform layer, mirroring a11y_macos.mm.
  target_sources(neui-xplhost PRIVATE platform_win32.cpp a11y_win32.cpp)
  # windowsapp.lib supplies RoGetActivationFactory / RoOriginateLanguageException
  # required by the C++/WinRT projection used in theme_provider_win32.h.
  # ole32 / shell32: CoCreateInstance + SHCreateItemFromParsingName for the
  # IFileDialog file dialogs (file_dialog_win32.h).
  # uiautomationcore: UiaReturnRawElementProvider / UiaRaise*Event /
  # UiaHostProviderFromHwnd for the accessibility provider. oleaut32: SysAllocString
  # + the SAFEARRAY helpers a UIA provider has to hand back.
  target_link_libraries(neui-xplhost PRIVATE neui-backend-d2d windowsapp
                                             ole32 shell32
                                             uiautomationcore oleaut32)
elseif(NEUI_IOS)
  # iOS uses the same shared CoreGraphics backend as macOS, but the UIKit
  # platform layer instead of the AppKit one. This branch MUST come before the
  # generic APPLE branch since iOS also matches APPLE.
  target_sources(neui-xplhost PRIVATE platform_ios.mm)
  # host.cpp is compiled on every platform, so the NEUI_API_IOS lines in its
  # get_interface / ~Session need a gate. NEUI_IOS is a CMake variable only -
  # there is no NEUI_IOS preprocessor define - so mint one here, mirroring
  # NEUI_PLATFORM_LVGL above.
  target_compile_definitions(neui-xplhost PRIVATE NEUI_PLATFORM_IOS=1)
  set_source_files_properties(platform_ios.mm PROPERTIES
    COMPILE_FLAGS "-fobjc-arc"
  )
  target_link_libraries(neui-xplhost PRIVATE neui-backend-cg
    "-framework UIKit"
    "-framework Foundation"
    "-framework CoreGraphics"
    "-framework QuartzCore"
  )
elseif(APPLE)
  # a11y_macos.mm is the NSAccessibility provider (NEUI_API_A11Y); separate TU
  # from the platform layer so the provider does not pull in window / input /
  # drag machinery it has no use for.
  target_sources(neui-xplhost PRIVATE platform_macos.mm a11y_macos.mm)
  set_source_files_properties(platform_macos.mm a11y_macos.mm PROPERTIES
    COMPILE_FLAGS "-fobjc-arc"
  )
  target_link_libraries(neui-xplhost PRIVATE neui-backend-cg
    "-framework AppKit"
    "-framework Foundation"
    "-framework CoreGraphics"
    # UTType, for the NSOpenPanel / NSSavePanel type filters in
    # hosts/shared/macos/file_dialog_macos.h (macOS 11+; guarded at runtime).
    "-framework UniformTypeIdentifiers"
    # UTTypeCreatePreferredIdentifierForTag, the pre-macOS-11 half of the
    # MIME <-> pasteboard type mapping in hosts/shared/macos/pasteboard_mime_macos.h.
    "-framework CoreServices"
  )
elseif(EMSCRIPTEN)
  # Web (plans/wasm-host.md). MUST come before the UNIX branch: Emscripten's
  # toolchain sets UNIX too. Canvas 2D backend + the browser platform layer;
  # shaders run on the CPU executor.
  target_sources(neui-xplhost PRIVATE platform_web.cpp)
  target_compile_definitions(neui-xplhost PRIVATE NEUI_PLATFORM_WEB=1)
  target_include_directories(neui-xplhost SYSTEM PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/stb)
  target_link_libraries(neui-xplhost PRIVATE neui-backend-canvas2d)
  # The flavour's stack switching goes on every program that links the host
  # (and only those: neui_tests never suspends, so it runs on any node).
  # neui_web_service is the loop for clients that never call run() (an
  # embedded PLUGWINDOW): it suspends, so JSPI must wrap it like main.
  if(NEUI_WEB_FLAVOR STREQUAL "jspi")
    target_compile_definitions(neui-xplhost PRIVATE NEUI_WEB_JSPI=1)
    target_link_options(neui-xplhost INTERFACE "-sJSPI" "-Wno-experimental"
      "-sJSPI_EXPORTS=neui_web_service")
  else()
    target_link_options(neui-xplhost INTERFACE "-sASYNCIFY"
      "-sASYNCIFY_STACK_SIZE=${NEUI_WEB_ASYNCIFY_STACK}")
  endif()
elseif(ANDROID)
  # Android (plans/android-host.md). MUST come before the UNIX branch: the
  # NDK toolchain sets UNIX too. The HWUI backend (GPU) + the platform layer
  # that runs the client's main() on a native thread; shaders run on the CPU
  # executor and are drawn as bitmaps. android_main.cpp is the app entry
  # (JNI_OnLoad); an app's link pulls it in with `-u JNI_OnLoad`
  # (neui_link_example), as WinMain is pulled from neui-win32host.
  target_sources(neui-xplhost PRIVATE platform_android.cpp android_main.cpp)
  target_compile_definitions(neui-xplhost PRIVATE NEUI_PLATFORM_ANDROID=1)
  target_include_directories(neui-xplhost SYSTEM PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/stb)
  # android: ALooper / AChoreographer.
  target_link_libraries(neui-xplhost PRIVATE neui-backend-hwui android log)
elseif(UNIX)
  # Linux (and other X11 Unixes): Cairo software backend + X11 platform layer.
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(CAIRO      REQUIRED cairo)
  pkg_check_modules(FONTCONFIG REQUIRED fontconfig)
  find_package(X11 REQUIRED)
  find_package(Freetype REQUIRED)

  target_sources(neui-xplhost PRIVATE platform_linux.cpp)
  # Third-party headers (vendored stb + Cairo/X11 system libs) are marked
  # SYSTEM so their own -Wconversion / -Wsign-conversion noise stays out of
  # consumer builds that compile neui under stricter flags than neui itself
  # uses. stb_image.h in particular emits hundreds of conversion warnings.
  target_include_directories(neui-xplhost SYSTEM PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/stb
    ${CAIRO_INCLUDE_DIRS}
    ${X11_INCLUDE_DIR})
  target_link_libraries(neui-xplhost PRIVATE
    neui-backend-cairo
    X11::X11
    X11::Xext            # XShm
    ${CAIRO_LIBRARIES}
    ${FONTCONFIG_LIBRARIES}
    Freetype::Freetype)

  # XInput2 smooth scroll is an optional enhancement: if libXi (dev) is present
  # the host mines XI2 scroll valuators for pixel-precise / kinetic scrolling;
  # otherwise it falls back to classic core Button 4-7 stepped scrolling. Build
  # never hard-depends on libXi-dev.
  pkg_check_modules(XI xi)
  if(XI_FOUND)
    target_compile_definitions(neui-xplhost PRIVATE NEUI_HAS_XI2=1)
    target_include_directories(neui-xplhost PRIVATE ${XI_INCLUDE_DIRS})
    target_link_libraries(neui-xplhost PRIVATE ${XI_LIBRARIES})
    message(STATUS "neui: XInput2 smooth scroll enabled (libXi found)")
  else()
    message(STATUS "neui: libXi not found - XInput2 smooth scroll disabled "
                   "(core Button 4-7 stepped scroll fallback). Install libxi-dev to enable.")
  endif()

  # Optional: system dark/light tracking via the XDG desktop portal over D-Bus.
  # Present -> NEUI_ATTR_THEME_MODE=AUTO follows the system color-scheme live;
  # absent -> the host keeps its default palette (no system tracking).
  pkg_check_modules(DBUS dbus-1)
  if(DBUS_FOUND)
    target_compile_definitions(neui-xplhost PRIVATE NEUI_HAS_DBUS=1)
    target_include_directories(neui-xplhost PRIVATE ${DBUS_INCLUDE_DIRS})
    target_link_libraries(neui-xplhost PRIVATE ${DBUS_LIBRARIES})
    message(STATUS "neui: system dark-mode tracking enabled (libdbus-1 found)")
  else()
    message(STATUS "neui: libdbus-1 not found - system dark-mode tracking disabled. "
                   "Install libdbus-1-dev to enable.")
  endif()
else()
  target_sources(neui-xplhost PRIVATE platform_null.cpp)
  target_link_libraries(neui-xplhost PRIVATE neui-backend-null)
  # The null backend draws nothing, so no shader interface (never hand one out inert).
  target_compile_definitions(neui-xplhost PRIVATE NEUI_NO_SHADERS=1)
endif()
