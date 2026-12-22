# Tier 1 unit tests - pure portable logic in hosts/shared/*.h.
#
# These link NOTHING (no host, no backend): every shared header is inline /
# header-only, so the test target only needs the public headers (include/)
# and the shared utility dir on the include path. This builds and runs on
# every platform, including the null-platform "Other" target / CI.
add_executable(neui_tests
  test_main.cpp
  test_grid_model.cpp
  test_grid_sort.cpp
  test_compound.cpp
  test_behavior.cpp
  test_attrs.cpp
  test_text_style.cpp
  test_disabled_dim.cpp
  test_edit_history.cpp
  test_text_edit.cpp
  test_tree.cpp
  test_scrollbar.cpp
  test_section_scroll.cpp
  test_shortcut_format.cpp
  test_clipboard_item.cpp
  test_asset_font.cpp
  test_asset_filmstrip.cpp
  test_painter_text.cpp
  test_timer_table.cpp
  test_cursor_kind.cpp
  test_relative_pointer.cpp
  test_file_dialog_model.cpp
  test_resource_provider.cpp
  test_image_filter.cpp
  test_filter_graph.cpp
  test_backend_util.cpp
  test_damage.cpp
  test_tabview.cpp
  test_mujson.cpp
  test_component_loader.cpp
  test_a11y_tree.cpp
  test_a11y_uia_map.cpp
  test_wheel_direction.cpp
  test_mouse_modifiers.cpp
  test_dnd_mac_ops.cpp
  test_popup_nav.cpp
  test_metrics.cpp
  test_ios_api.cpp
  test_shader_lang.cpp
  test_shader_exec.cpp
  test_shader_asset.cpp
  test_shader_layer.cpp
  test_shader_gpu.cpp
  test_shader_texture.cpp
  test_anim_clock.cpp
  test_paint_pacer.cpp
  test_keys_web.cpp
  test_keys_android.cpp
  test_input_android.cpp
  test_dialog_android.cpp
  test_ime_android.cpp
  test_patch_pool_android.cpp
  test_android_api.cpp
  test_touch_gesture.cpp
  # mujson lives in the core lib, but the suite links no library, so its TU is
  # compiled directly into the test executable (same pattern as the *.cpp above).
  ${PROJECT_SOURCE_DIR}/src/mujson.cpp)

target_include_directories(neui_tests PRIVATE
  ${PROJECT_SOURCE_DIR}/include
  ${PROJECT_SOURCE_DIR}/hosts/shared
  ${PROJECT_SOURCE_DIR}/src)

target_compile_features(neui_tests PRIVATE cxx_std_17)

# The .nsl shader compiler + executor is a library of its own (its compile
# flags must not leak into or come from the test TUs), so the suite links it.
# The QR encoder comes along because the compound paint walk
# (widget_paint_compound.h, test_shader_layer.cpp) has a QR layer.
target_link_libraries(neui_tests PRIVATE neui-shader neui-qrcodegen)
if(ANDROID)
  target_link_libraries(neui_tests PRIVATE log)   # shader_asset.h logs why a shader stays on the CPU
endif()

# iOS: the suite is a console-style program, but iOS only installs/launches app
# bundles - give it a deterministic bundle id so CI can install it on a booted
# simulator, launch it by id, and scrape the pass/fail summary from the console.
if(NEUI_IOS)
  set_target_properties(neui_tests PROPERTIES
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_GUI_IDENTIFIER "org.neui.tests"
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "org.neui.tests")

  # NEUI_API_IOS (include/neui/d/ios.h) is UIKit, so its implementation can only
  # be exercised on iOS. The suite has a plain main(), not UIApplicationMain, so
  # these cover the process-global queries and the session/frame bookkeeping -
  # everything that needs a window is exercised by examples/ios instead. This
  # is the one Tier-1 TU that links a framework; the rest still link nothing.
  target_sources(neui_tests PRIVATE test_ios_api_device.mm)
  set_source_files_properties(test_ios_api_device.mm PROPERTIES
    COMPILE_FLAGS "-fobjc-arc")
  target_link_libraries(neui_tests PRIVATE
    "-framework UIKit"
    "-framework Foundation"
    "-framework CoreGraphics")
endif()

add_test(NAME neui_tests COMMAND neui_tests)

# Shader executor benchmark (report only). Not on iOS (a plain console
# program; iOS only launches app bundles).
if(NOT NEUI_IOS)
  add_subdirectory(shader_bench)
endif()

# macOS-only: DAW-embedding harness (fake host NSWindow + NSView slot,
# embeds a PLUGWINDOW via NEUI_API_EMBED). Needs a GUI session, so it is
# built but NOT registered with ctest; run
# ./tests/<config>/neui_embed_smoke_macos manually.
if(APPLE AND NOT NEUI_IOS)
  add_executable(neui_embed_smoke_macos embed_smoke_macos.mm)
  target_include_directories(neui_embed_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_embed_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_embed_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # UI-zoom harness (NEUI_ATTR_UI_SCALE): asserts native sizing grows by the
  # zoom while the client's logical view doesn't, and that a CUSTOMDRAW gets
  # logical vs device-pixel dimensions per NEUI_ATTR_PAINT_DEVICE_PIXELS.
  # Realizes a real NSWindow, so built but NOT ctest-registered.
  add_executable(neui_zoom_smoke_macos zoom_smoke_macos.mm)
  target_include_directories(neui_zoom_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_zoom_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_zoom_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Text-field styling harness (NEUI_ATTR_TEXT_COLOR / _BACKGROUND / _BORDER_* /
  # _SELECTION_COLOR / NEUI_ATTR_FONT_FAMILY on INPUTBOX + MULTILINE): snapshots
  # real windows (xpl + CoreGraphics, and the macOS native host) and reads the
  # pixels back - colours, the family actually drawn, caret vs glyph positions,
  # the MULTILINE wrap re-flow on a family change. Realizes real NSWindows, so
  # built but NOT ctest-registered; NEUI_TEST_FONT_FILE adds a registered-family
  # check.
  add_executable(neui_text_style_smoke_macos text_style_smoke_macos.mm)
  target_include_directories(neui_text_style_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_text_style_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_text_style_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Disabled-dim harness (NEUI_ATTR_DISABLED_DIM): snapshots a real window (xpl
  # + CoreGraphics) and reads back a disabled CUSTOMDRAW compound's pixels -
  # layers on both sides of z = 0, a bitmap and a gradient layer, the default
  # 50 % and colour dims, an enabled child, and live changes that repaint
  # through a partial frame. Realizes a real NSWindow, so built but NOT
  # ctest-registered.
  add_executable(neui_disabled_dim_smoke_macos disabled_dim_smoke_macos.mm)
  target_include_directories(neui_disabled_dim_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_disabled_dim_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_disabled_dim_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Cursor harness (NEUI_ATTR_CURSOR): asserts inheritance up the widget tree,
  # live attr writes under the pointer, that -cursorUpdate: defeats AppKit's
  # cursor reset, and that the GRID's positional override neither breaks nor
  # leaks. Realizes a real NSWindow, so built but NOT ctest-registered.
  add_executable(neui_cursor_smoke_macos cursor_smoke_macos.mm)
  target_include_directories(neui_cursor_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_cursor_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_cursor_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Accessibility-declaration harness (NEUI_API_A11Y): asserts the interface is
  # present on the xpl host and NULL on the native macOS host (the documented
  # feature-detect trap), that every clearing path removes its key rather than
  # storing an empty value, that a degenerate min==max range and an out-of-range
  # or NaN normalized value are handled at the door, that set_state stores only
  # in-mask bits, and that cross-session handles are dropped. Shows no window, so
  # it needs no GUI session - but it links the host, so it cannot be Tier-1. Built
  # but NOT ctest-registered, for consistency with the other harnesses.
  add_executable(neui_a11y_smoke_macos a11y_smoke_macos.mm)
  target_include_directories(neui_a11y_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_a11y_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_a11y_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Accessibility ADAPTER harness: the other half of the a11y coverage. Where
  # test_a11y_tree.cpp feeds the portable model fabricated rows, this drives the
  # host adapter off a LIVE widget tree - roles from real widget types, list /
  # grid / tab sub-elements windowed to what is visible, pruning, OFFSCREEN,
  # combobox overlay geometry, and the slot-reuse generation guard. The load-
  # bearing check cross-validates a reported rectangle against the production
  # hit-test by posting a real click at its centre, so a systematically wrong
  # origin cannot pass by agreeing with itself. Links the host internals (it
  # calls a11y_build_tree_for_frame directly) and realizes two real NSWindows,
  # so built but NOT ctest-registered.
  add_executable(neui_a11y_tree_smoke_macos a11y_tree_smoke_macos.mm)
  target_include_directories(neui_a11y_tree_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/hosts/crossplatform
    ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_a11y_tree_smoke_macos PRIVATE cxx_std_17)
  # neui-macoshost is linked because neui_init() references its registration
  # wrapper unconditionally when it was compiled in - not because this harness
  # uses the native host (it asks for neui.host.crossplatform explicitly).
  target_link_libraries(neui_a11y_tree_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Accessibility PROVIDER harness: the third a11y layer, and the only one that
  # exercises what the OS actually calls. Talks to the frame's NSView through the
  # real NSAccessibility protocol (children / hit test / focused element / role /
  # label / value / frame / perform), never through the adapter API - so it tests
  # the property that matters: what VoiceOver asks for is what it gets. Two
  # checks carry the weight: an element's SCREEN rect is cross-validated by
  # posting a real click at its centre (an inverted Y-flip passes every other
  # assertion), and the in-paint guard is asserted by querying from inside a real
  # WIDGET_PAINT. Realizes two real NSWindows, so built but NOT ctest-registered.
  add_executable(neui_a11y_provider_smoke_macos a11y_provider_smoke_macos.mm)
  target_include_directories(neui_a11y_provider_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/hosts/crossplatform
    ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_a11y_provider_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_a11y_provider_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Focus-traversal harness: asserts TAB traversal is per FRAME (it used to
  # collect tab stops across every frame in the session, so tabbing off the last
  # control of one window moved the logical focus into another window while the
  # OS keyboard focus stayed put), that reverse traversal and wraparound also
  # stay in-frame, that a second frame cycles independently, and that a click
  # inside a chip-bearing SECTION's child still reports the child with correct
  # widget-local coordinates (guarding the shared child-origin helper). Realizes
  # two real NSWindows, so built but NOT ctest-registered.
  add_executable(neui_focus_smoke_macos focus_smoke_macos.mm)
  target_include_directories(neui_focus_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_focus_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_focus_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Modifier-key harness, both macOS hosts: Option / Command in the buttonmap of
  # real NSEvent mouse events, and the modifier keys reaching a focused widget as
  # KEYDOWN / KEYUP from real flagsChanged: events - the previous-flags diff that
  # AppKit forces on us, end to end. The portable translations are covered by
  # test_mouse_modifiers.cpp; this is the part that needs AppKit. Realizes real
  # NSWindows, so built but NOT ctest-registered.
  add_executable(neui_modifier_keys_smoke_macos modifier_keys_smoke_macos.mm)
  target_include_directories(neui_modifier_keys_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_modifier_keys_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_modifier_keys_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Modal-dialog LIFETIME harness, both macOS hosts. A blocking modal show polls
  # a flag for as long as the dialog is up, while the documented way out is for a
  # client callback to destroy the dialog WIDGET - which frees the memory the
  # pump is polling. Every host passed an interior pointer into its pump, so the
  # exit condition was read from freed memory: undefined behaviour that usually
  # works, because the freed byte still holds the value written to it. The
  # harness re-execs itself under GUARD MALLOC, which unmaps freed pages so the
  # read faults instead of returning a plausible value - MallocScribble is NOT
  # enough here, because the block is reused within microseconds in an AppKit
  # process and the buggy code passed every phase under it. A watchdog thread
  # covers the other failure shape (a pump that never comes back) so a hang is a
  # named failure rather than silence, and each host runs in its OWN PROCESS
  # (destroying a session leaves views that still paint - see
  # docs/deferred-issues.md). Covers client-destroy, user-close, re-entrant
  # destroy and slot reuse. Takes an optional argument: `xpl` / `native` for one
  # host, or `native-known-defect` to deliberately reproduce the open
  # third-sequential-dialog hang. Realizes real NSWindows and blocks in real
  # nested pumps, so built but NOT ctest-registered.
  add_executable(neui_modal_smoke_macos modal_smoke_macos.mm)
  target_include_directories(neui_modal_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_modal_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_modal_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Tree-model context-menu harness (NEUI_W_POPUPMENU + popup_tree_menu):
  # asserts a POPUPMENU never becomes the frame's menu bar (read from
  # [NSApp mainMenu]), that its ROOT rows are ordinary pickable rows with
  # working separators / checkmarks / command routing, that a pick routes to the
  # popup rather than a menu bar holding the same cmd id, that nothing leaks
  # through to the widget beneath, and that clear / empty / destroy while open
  # leave no invisible modal grab. Realizes a real NSWindow, so built but NOT
  # ctest-registered.
  add_executable(neui_popup_tree_smoke_macos popup_tree_smoke_macos.mm)
  target_include_directories(neui_popup_tree_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_popup_tree_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_popup_tree_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Popup-surface harness (NEUI_W_POPUPSURFACE / NEUI_API_POPUP): the feature's
  # whole claim is about a real OS window, so this asks AppKit rather than neui -
  # that the panel's rect genuinely leaves the owner frame, that it is in the
  # owner's -childWindows (z-order follows), that it can never become key, that
  # placement stays inside the monitor work area and flips near the edge, that a
  # cascade is flat-owned and unwinds deepest-first, and that destroying the owner
  # (whose subtree does NOT contain the surface) leaves no window behind.
  # Realizes real NSWindows, so built but NOT ctest-registered.
  add_executable(neui_popup_surface_smoke_macos popup_surface_smoke_macos.mm)
  target_include_directories(neui_popup_surface_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_popup_surface_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_popup_surface_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Drag-preview swap harness (NEUI_API_DND::update_drag_preview), both macOS
  # hosts: the appended slot is wired, and the call is refused when no drag of
  # the session is in flight. With `live xpl` / `live native` it also begins a
  # real NSDraggingSession (no button held, so the harness exits from a timer
  # inside the drag's pump) and reads the swap back off the session's own
  # dragging items; the on-screen refresh needs a real mouse and is not
  # asserted. Realizes real NSWindows, so built but NOT ctest-registered.
  add_executable(neui_dnd_preview_smoke_macos dnd_preview_smoke_macos.mm)
  target_include_directories(neui_dnd_preview_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR})
  target_compile_features(neui_dnd_preview_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_dnd_preview_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # File-dialog harness (NEUI_API_NOTIFY::open_file / save_file): asserts the
  # appended slots are wired on BOTH macOS hosts, that -1 (no dialog) stays
  # distinct from 0 (cancelled), that a cancelled panel delivers nothing, and
  # that a confirmed save panel returns AppKit's own path with the filter
  # extension completed. Runs real modal NSSavePanel / NSOpenPanel, so built
  # but NOT ctest-registered.
  add_executable(neui_file_dialog_smoke_macos file_dialog_smoke_macos.mm)
  target_include_directories(neui_file_dialog_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_file_dialog_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_file_dialog_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Custom MIMEs on the macOS pasteboard: MIME <-> UTI mapping, the clipboard and
  # drag-source write/read helpers on NAMED pasteboards (never the general one),
  # and - on both hosts - the drop-target registration for the types of the MIMEs
  # widgets accept plus a stand-in drag carrying only a custom type. Realizes real
  # NSWindows, so built but NOT ctest-registered; run
  # ./tests/<config>/neui_mime_pasteboard_smoke_macos manually. ARC, like the
  # hosts whose headers it includes.
  add_executable(neui_mime_pasteboard_smoke_macos mime_pasteboard_smoke_macos.mm)
  set_source_files_properties(mime_pasteboard_smoke_macos.mm PROPERTIES
    COMPILE_FLAGS "-fobjc-arc")
  target_include_directories(neui_mime_pasteboard_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_mime_pasteboard_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_mime_pasteboard_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit"
    "-framework UniformTypeIdentifiers" "-framework CoreServices")

  # Repaint throughput benchmark (wave 5 / Phase 0a): times one full-frame
  # repaint of an NxN CUSTOMDRAW mesh on the xpl host and reports it against a
  # 60 Hz budget, plus the single-widget-invalidate baseline that partial
  # repaint has to improve on. Realizes a real window, so built but NOT
  # ctest-registered; run ./tests/<config>/neui_repaint_bench.
  add_executable(neui_repaint_bench repaint_bench.cpp)
  target_include_directories(neui_repaint_bench PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_repaint_bench PRIVATE cxx_std_17)
  target_link_libraries(neui_repaint_bench PRIVATE
    neui neui-xplhost neui-macoshost "-framework AppKit")

  # Relative-pointer harness (NEUI_API_POINTER): asserts the begin/end state
  # machine, that MOUSE_MOVE coordinates are unbounded and widget-local, that
  # sub-pixel deltas accumulate, and that a session destroyed mid-drag leaves the
  # cursor re-associated. Realizes a real NSWindow and warps the pointer, so built
  # but NOT ctest-registered.
  add_executable(neui_pointer_smoke_macos pointer_smoke_macos.mm)
  target_include_directories(neui_pointer_smoke_macos PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_pointer_smoke_macos PRIVATE cxx_std_17)
  target_link_libraries(neui_pointer_smoke_macos PRIVATE
    neui neui-xplhost neui-macoshost
    "-framework AppKit" "-framework CoreGraphics")
endif()

# Windows-only: focus + modal-teardown harness. The counterpart to
# focus_smoke_macos.mm, and NOT a port of it: the portable focus logic lives in
# Session and is proven once on macOS, so this one targets the half win32 writes
# for itself - the WM_DESTROY teardown that calls Session::end_modal, which
# dispatches WIDGET_FOCUS to the client synchronously and so can have the widget
# freed underneath it. Drives client tree mutation from inside that dispatch on
# both routes out of a modal dialog (user close / client destroy) and on the
# owned-frame cascade a closing owner triggers. Realizes real HWNDs and blocks in
# real nested modal pumps, so it is built but NOT ctest-registered; run
# tests/<config>/neui_focus_smoke_win32.exe manually. A console target on
# purpose - the checks report on stdout.
if(WIN32)
  add_executable(neui_focus_smoke_win32 focus_smoke_win32.cpp)
  target_include_directories(neui_focus_smoke_win32 PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_focus_smoke_win32 PRIVATE cxx_std_17)
  # neui-win32host is linked because neui_init() references its registration
  # wrapper unconditionally once it is compiled in - not because this harness
  # uses the native host (it asks for neui.host.crossplatform explicitly, which
  # is the only host with the focus / modal code under test).
  # dbghelp backs the harness's own crash reporter: a memory-lifetime harness that
  # answered a fault with nothing but 0xC0000005 would name neither the phase nor
  # the frame, so it symbolizes the faulting stack itself.
  target_link_libraries(neui_focus_smoke_win32 PRIVATE
    neui neui-xplhost neui-win32host dbghelp)

  # UI Automation PROVIDER harness - the first execution of a11y_win32.cpp, which
  # shipped explicitly unverified. Every query goes through the real UIA CLIENT
  # stack (CUIAutomation) from a separate MTA thread while the UI thread pumps, so
  # ProviderOptions_UseComThreading is exercised the way an assistive technology
  # exercises it rather than the one arrangement no AT produces. Realizes a real
  # HWND and posts real input, so built but NOT ctest-registered; run
  # tests/<config>/neui_a11y_provider_smoke_win32.exe manually.
  add_executable(neui_a11y_provider_smoke_win32 a11y_provider_smoke_win32.cpp)
  target_include_directories(neui_a11y_provider_smoke_win32 PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_a11y_provider_smoke_win32 PRIVATE cxx_std_17)
  # ole32 for CoCreateInstance, oleaut32 for the BSTR helpers the client side
  # needs to read names and values back out.
  target_link_libraries(neui_a11y_provider_smoke_win32 PRIVATE
    neui neui-xplhost neui-win32host ole32 oleaut32)

  # Popup-surface harness - the counterpart to popup_surface_smoke_macos.mm, and
  # NOT a port of it. The win32 backing shipped written but NEVER COMPILED, so a
  # build only proves the API calls typecheck; this targets the half win32 writes
  # for itself and asks WIN32 rather than neui. That the popup is a real
  # top-level WS_POPUP whose rect leaves the owner, that GetWindow(GW_OWNER) is
  # the owner's GA_ROOT (win32's -childWindows, and what buys z-order-follows-
  # owner from the OS), that re-opening against a different frame really moves
  # ownership through GWLP_HWNDPARENT (the one call with no macOS counterpart),
  # and - the promise a DAW notices - that opening AND clicking the popup moves
  # neither the foreground window nor the thread's focus. Plus the three WndProc
  # branches only win32 has: WM_ACTIVATEAPP as the whole outside-press watch,
  # WM_MOVE owner-dismissal, and the PopupPlacingScope that keeps placing a
  # cascade level from reading as "the owner moved". Realizes real HWNDs and
  # posts real input, so built but NOT ctest-registered; run
  # tests/<config>/neui_popup_surface_smoke_win32.exe manually.
  add_executable(neui_popup_surface_smoke_win32 popup_surface_smoke_win32.cpp)
  target_include_directories(neui_popup_surface_smoke_win32 PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/hosts/crossplatform
    ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_popup_surface_smoke_win32 PRIVATE cxx_std_17)
  # neui-win32host is linked because neui_init() references its registration
  # wrapper unconditionally once it is compiled in - the harness itself asks for
  # neui.host.crossplatform explicitly (and asserts NEUI_API_POPUP is absent on
  # the native host, which is the documented feature-detect trap).
  target_link_libraries(neui_popup_surface_smoke_win32 PRIVATE
    neui neui-xplhost neui-win32host)
endif()

# Windows-only: DAW-embedding harness (fake host HWND slot, embeds a
# PLUGWINDOW via NEUI_API_EMBED and drives it from the fake DAW's own message
# pump). Also guards issue #29 - the first NEUI_EVENT_RESIZE must be in
# logical pixels. Needs a GUI session and only differs from an identity check
# on a scaled display, so it is built but NOT registered with ctest; run
# ./tests/<config>/neui_embed_smoke_win32 manually.
if(WIN32)
  add_executable(neui_embed_smoke_win32 embed_smoke_win32.cpp)
  target_include_directories(neui_embed_smoke_win32 PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_embed_smoke_win32 PRIVATE cxx_std_17)
  target_link_libraries(neui_embed_smoke_win32 PRIVATE
    neui neui-xplhost neui-win32host)
endif()

# Win32: the hosts linked into a DLL, as an audio plugin embedding a frame
# (NEUI_API_EMBED) links them. A DLL has no main(); WinMain, which calls it, is
# an object of its own (hosts/win32/winmain.cpp) that only an application's C
# runtime pulls in. Building the DLL is the check - it fails to link if WinMain
# comes back into an object every use of the host needs.
if(WIN32)
  add_library(neui_dll_link_check SHARED dll_link_check.cpp)
  target_include_directories(neui_dll_link_check PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_dll_link_check PRIVATE cxx_std_17)
  target_link_libraries(neui_dll_link_check PRIVATE
    neui neui-xplhost neui-win32host)
endif()

# Win32: two DLLs built on neui in one process, as a host loads two plugins.
# Each must register its window classes for its own module, with its own window
# procedure (hosts/shared/win32/window_class_win32.h), and the second must keep
# working once the first is unloaded. The DLLs are one source built twice; the
# harness gets their paths. It creates hidden windows only and posts no input.
if(WIN32)
  foreach(dll a b)
    add_library(neui_module_classes_${dll} SHARED module_classes_dll_win32.cpp)
    target_include_directories(neui_module_classes_${dll} PRIVATE
      ${PROJECT_SOURCE_DIR}/include)
    target_compile_features(neui_module_classes_${dll} PRIVATE cxx_std_17)
    target_link_libraries(neui_module_classes_${dll} PRIVATE
      neui neui-xplhost neui-win32host)
  endforeach()
  add_executable(neui_module_classes_win32 module_classes_win32.cpp)
  target_compile_features(neui_module_classes_win32 PRIVATE cxx_std_17)
  add_dependencies(neui_module_classes_win32 neui_module_classes_a neui_module_classes_b)
  add_test(NAME neui_module_classes_win32
           COMMAND neui_module_classes_win32
                   $<TARGET_FILE:neui_module_classes_a> $<TARGET_FILE:neui_module_classes_b>)
endif()

# Windows-only: .nsl programs on the GPU through the real D2D backend, held
# against the CPU executor with the fidelity contract. Runs on WARP where
# there is no GPU (CI), and reports SKIP without d3dcompiler_47.dll or a
# feature level 10_0 device.
if(WIN32 AND TARGET neui-backend-d2d)
  add_executable(neui_shader_gpu_smoke shader_gpu_smoke.cpp)
  target_include_directories(neui_shader_gpu_smoke PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/backends/d2d)
  target_compile_features(neui_shader_gpu_smoke PRIVATE cxx_std_17)
  target_link_libraries(neui_shader_gpu_smoke PRIVATE neui-shader neui-backend-d2d)
  add_test(NAME neui_shader_gpu_smoke COMMAND neui_shader_gpu_smoke)
endif()

# Web-only: the Canvas 2D backend's smoke test (the twin of neui_cairo_smoke
# below). Canvas 2D is a DOM API, so it is a page, not a ctest test: CI runs
# it headless with `node tests/web/run_page.mjs <build-dir>/tests
# neui_canvas2d_smoke.html` (Playwright + Chromium).
if(EMSCRIPTEN)
  add_executable(neui_canvas2d_smoke canvas2d_backend_smoke.cpp)
  set_target_properties(neui_canvas2d_smoke PROPERTIES SUFFIX ".html")
  target_include_directories(neui_canvas2d_smoke PRIVATE ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_canvas2d_smoke PRIVATE cxx_std_17)
  target_link_libraries(neui_canvas2d_smoke PRIVATE neui-backend-canvas2d)
endif()

# The Android input harness packs a generated test font
# (tests/android/make_test_font.py -> tests/android/assets/fonts/NeuiTestFont.ttf).
# Host-side, on every platform with Python 3: the script must still produce the
# checked-in bytes. Without an interpreter the test is not registered.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND)
  add_test(NAME neui_test_font_generator
           COMMAND "${CMAKE_COMMAND}"
                   "-DPYTHON=${Python3_EXECUTABLE}"
                   "-DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/android/make_test_font.py"
                   "-DREF=${CMAKE_CURRENT_SOURCE_DIR}/android/assets/fonts/NeuiTestFont.ttf"
                   "-DOUT=${CMAKE_CURRENT_BINARY_DIR}/neui_test_font_generated.ttf"
                   -P "${CMAKE_CURRENT_SOURCE_DIR}/android/check_test_font.cmake")
  set_tests_properties(neui_test_font_generator PROPERTIES TIMEOUT 60)
else()
  message(STATUS "neui: no Python 3 interpreter, neui_test_font_generator not registered")
endif()

# Android-only: the HWUI backend's smoke test (the twin of neui_cairo_smoke
# below) and the platform harness. Both need the Android framework, so each is
# an APK run as an Instrumentation by tests/android/instrument_run.sh, which
# installs it on the attached device or emulator and turns the result into an
# exit status - so `ctest` on an Android build runs them like neui_tests.
if(ANDROID)
  add_library(neui_hwui_smoke SHARED hwui_backend_smoke.cpp)
  target_include_directories(neui_hwui_smoke PRIVATE ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_hwui_smoke PRIVATE cxx_std_17)
  target_link_libraries(neui_hwui_smoke PRIVATE neui-backend-hwui log)
  neui_android_apk(neui_hwui_smoke LIBRARY neui_hwui_smoke
    PACKAGE org.neui.tests.hwui_smoke
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/android/HwuiSmokeManifest.xml.in"
    JAVA_SOURCES android/java/org/neui/test/HwuiSmoke.java)
  if(CMAKE_HOST_UNIX)
    add_test(NAME neui_hwui_smoke
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/instrument_run.sh"
                     org.neui.tests.hwui_smoke/org.neui.test.HwuiSmoke
                     "${CMAKE_BINARY_DIR}/apk/neui_hwui_smoke/neui_hwui_smoke.apk")
    set_tests_properties(neui_hwui_smoke PROPERTIES TIMEOUT 120)
  endif()

  # GPU shaders (Stage 8): AGSL through the HWUI backend vs the CPU executor,
  # read back from an ImageReader the frame's HardwareRenderer draws into.
  add_library(neui_shader_gpu_smoke SHARED shader_gpu_smoke_android.cpp)
  target_include_directories(neui_shader_gpu_smoke PRIVATE ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src
                             ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_shader_gpu_smoke PRIVATE cxx_std_17)
  target_link_libraries(neui_shader_gpu_smoke PRIVATE neui-backend-hwui neui-shader log)
  neui_android_apk(neui_shader_gpu_smoke LIBRARY neui_shader_gpu_smoke
    PACKAGE org.neui.tests.shader_gpu_smoke
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/android/ShaderGpuSmokeManifest.xml.in"
    JAVA_SOURCES android/java/org/neui/test/ShaderGpuSmoke.java android/java/org/neui/ShaderSmokeSurface.java)
  if(CMAKE_HOST_UNIX)
    # ON: the GPU-against-CPU pixel rows are printed, not asserted - for a GPU
    # whose exactness was never measured (CI's software-rendered emulator).
    # Never on by default; the run says so at its start.
    option(NEUI_ANDROID_SHADER_SMOKE_REPORT_ONLY
           "neui_shader_gpu_smoke_android: report GPU pixel differences instead of failing" OFF)
    set(neui_smoke_args "")
    if(NEUI_ANDROID_SHADER_SMOKE_REPORT_ONLY)
      set(neui_smoke_args -- -e report_only 1)
    endif()
    add_test(NAME neui_shader_gpu_smoke_android
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/instrument_run.sh"
                     org.neui.tests.shader_gpu_smoke/org.neui.test.ShaderGpuSmoke
                     "${CMAKE_BINARY_DIR}/apk/neui_shader_gpu_smoke/neui_shader_gpu_smoke.apk" ${neui_smoke_args})
    set_tests_properties(neui_shader_gpu_smoke_android PROPERTIES TIMEOUT 300)
  endif()

  # The app quitting by itself and relaunched right after: a test-only client
  # (tests/android/quit_client.cpp) and a script that watches the processes.
  add_library(neui_quit_client SHARED android/quit_client.cpp)
  target_link_libraries(neui_quit_client PRIVATE neui neui-xplhost)
  target_link_options(neui_quit_client PRIVATE "-Wl,-u,JNI_OnLoad")
  neui_android_apk(neui_quit_client LIBRARY neui_quit_client PACKAGE org.neui.tests.quit_client)
  if(CMAKE_HOST_UNIX)
    add_test(NAME neui_quit_relaunch
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/quit_relaunch.sh"
                     "${CMAKE_BINARY_DIR}/apk/neui_quit_client/neui_quit_client.apk")
    set_tests_properties(neui_quit_relaunch PROPERTIES RUN_SERIAL ON TIMEOUT 180)
  endif()

  # The input harness (Stage 3): a test-only client with one widget of each
  # kind the harness drives (tests/android/input_client.cpp), logging what neui
  # delivers, and an Instrumentation that injects real input and changes the
  # system around it (InputHarness.java); run once under run() and once with
  # the client's own pump_once loop. Back's accepted close ends the process,
  # which only a script can watch (back_quit.sh).
  add_library(neui_input_client SHARED android/input_client.cpp)
  target_link_libraries(neui_input_client PRIVATE neui neui-xplhost log)
  target_link_options(neui_input_client PRIVATE "-Wl,-u,JNI_OnLoad")
  neui_android_apk(neui_input_client LIBRARY neui_input_client PACKAGE org.neui.tests.input_client
    ASSETS "examples/myimage.png|myimage.png" "examples/myimage@2x.png|myimage@2x.png"
           "tests/android/assets/fonts/NeuiTestFont.ttf|fonts/NeuiTestFont.ttf")
  neui_android_apk(neui_input_harness NO_GLUE
    PACKAGE org.neui.tests.input_harness
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/android/InputHarnessManifest.xml.in"
    JAVA_SOURCES android/java/org/neui/test/InputHarness.java)
  if(CMAKE_HOST_UNIX)
    foreach(mode run pump)
      add_test(NAME neui_android_input_${mode}
               COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/instrument_run.sh"
                       org.neui.tests.input_harness/org.neui.test.InputHarness
                       "${CMAKE_BINARY_DIR}/apk/neui_input_client/neui_input_client.apk"
                       "${CMAKE_BINARY_DIR}/apk/neui_input_harness/neui_input_harness.apk"
                       -- -e mode ${mode})
      # It turns the screen, switches night mode and font scale: never
      # alongside another test that looks at the screen.
      set_tests_properties(neui_android_input_${mode} PROPERTIES RUN_SERIAL ON TIMEOUT 300)
    endforeach()
    add_test(NAME neui_android_back
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/back_quit.sh"
                     "${CMAKE_BINARY_DIR}/apk/neui_input_client/neui_input_client.apk")
    set_tests_properties(neui_android_back PROPERTIES RUN_SERIAL ON TIMEOUT 120)
    # The client closes its own window from a CLICK and from a menu item, by
    # touch and by mouse: the frame goes away inside the dispatch.
    add_test(NAME neui_android_close_from_handler
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/close_from_handler.sh"
                     "${CMAKE_BINARY_DIR}/apk/neui_input_client/neui_input_client.apk")
    set_tests_properties(neui_android_close_from_handler PROPERTIES RUN_SERIAL ON TIMEOUT 180)
  endif()

  # The blocking-UI harness (Stage 4): a test-only client with a modal and a
  # non-modal DIALOG, message boxes, popup menus and a knob
  # (tests/android/dialog_client.cpp), and an Instrumentation that drives them
  # and asks Android about the windows (DialogHarness.java). The cases whose
  # end is the process exiting (the owner destroyed from its dialog) are a
  # script (dialog_close.sh).
  add_library(neui_dialog_client SHARED android/dialog_client.cpp)
  target_link_libraries(neui_dialog_client PRIVATE neui neui-xplhost log)
  target_link_options(neui_dialog_client PRIVATE "-Wl,-u,JNI_OnLoad")
  neui_android_apk(neui_dialog_client LIBRARY neui_dialog_client PACKAGE org.neui.tests.dialog_client)
  neui_android_apk(neui_dialog_harness NO_GLUE
    PACKAGE org.neui.tests.dialog_harness
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/android/DialogHarnessManifest.xml.in"
    JAVA_SOURCES android/java/org/neui/test/DialogHarness.java)
  if(CMAKE_HOST_UNIX)
    foreach(mode run pump)
      add_test(NAME neui_android_dialog_${mode}
               COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/instrument_run.sh"
                       org.neui.tests.dialog_harness/org.neui.test.DialogHarness
                       "${CMAKE_BINARY_DIR}/apk/neui_dialog_client/neui_dialog_client.apk"
                       "${CMAKE_BINARY_DIR}/apk/neui_dialog_harness/neui_dialog_harness.apk"
                       -- -e mode ${mode})
      # It turns the screen and leaves the app: never alongside another test
      # that looks at the screen.
      set_tests_properties(neui_android_dialog_${mode} PROPERTIES RUN_SERIAL ON TIMEOUT 420)
    endforeach()
    add_test(NAME neui_android_dialog_close
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/dialog_close.sh"
                     "${CMAKE_BINARY_DIR}/apk/neui_dialog_client/neui_dialog_client.apk")
    set_tests_properties(neui_android_dialog_close PROPERTIES RUN_SERIAL ON TIMEOUT 180)
  endif()

  # The text-input harness (Stage 5): a test-only client with text fields of
  # every kind, a read-only field, an editable GRID and a modal DIALOG with a
  # field (tests/android/text_client.cpp), an Instrumentation that drives it
  # and asks Android about the keyboard and the clipboard (TextHarness.java),
  # and a scripted input method in the harness APK (ScriptIme.java, with the
  # method.xml resource an IME needs) that the harness selects for the run.
  add_library(neui_text_client SHARED android/text_client.cpp)
  target_link_libraries(neui_text_client PRIVATE neui neui-xplhost log)
  target_link_options(neui_text_client PRIVATE "-Wl,-u,JNI_OnLoad")
  neui_android_apk(neui_text_client LIBRARY neui_text_client PACKAGE org.neui.tests.text_client)
  neui_android_apk(neui_text_harness NO_GLUE
    PACKAGE org.neui.tests.text_harness
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/android/TextHarnessManifest.xml.in"
    RES android/res
    JAVA_SOURCES android/java/org/neui/test/TextHarness.java android/java/org/neui/test/ScriptIme.java)
  if(CMAKE_HOST_UNIX)
    add_test(NAME neui_android_text
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/instrument_run.sh"
                     org.neui.tests.text_harness/org.neui.test.TextHarness
                     "${CMAKE_BINARY_DIR}/apk/neui_text_client/neui_text_client.apk"
                     "${CMAKE_BINARY_DIR}/apk/neui_text_harness/neui_text_harness.apk")
    # It turns the screen, switches the input method and leaves the app:
    # never alongside another test that looks at the screen.
    set_tests_properties(neui_android_text PROPERTIES RUN_SERIAL ON TIMEOUT 420)
  endif()

  # The Stage 7 harness: a test-only client using NEUI_API_ANDROID, the file
  # dialogs and drag and drop (tests/android/app_client.cpp), an Instrumentation
  # that drives it and asks Android (AppHarness.java), and another app with a
  # document provider and a drag source (PeerManifest.xml.in). The keyboard
  # check borrows the text harness's scripted input method, so that APK is
  # installed too. The session ending under an open picker ends the process:
  # a script (files_end.sh).
  add_library(neui_app_client SHARED android/app_client.cpp)
  target_link_libraries(neui_app_client PRIVATE neui neui-xplhost log)
  target_link_options(neui_app_client PRIVATE "-Wl,-u,JNI_OnLoad")
  neui_android_apk(neui_app_client LIBRARY neui_app_client PACKAGE org.neui.tests.app_client)
  neui_android_apk(neui_app_harness NO_GLUE
    PACKAGE org.neui.tests.app_harness
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/android/AppHarnessManifest.xml.in"
    JAVA_SOURCES android/java/org/neui/test/AppHarness.java)
  neui_android_apk(neui_test_peer NO_GLUE
    PACKAGE org.neui.tests.peer
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/android/PeerManifest.xml.in"
    JAVA_SOURCES android/java/org/neui/test/peer/PeerDocs.java
                 android/java/org/neui/test/peer/PeerDragActivity.java)
  if(CMAKE_HOST_UNIX)
    add_test(NAME neui_android_app
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/instrument_run.sh"
                     org.neui.tests.app_harness/org.neui.test.AppHarness
                     "${CMAKE_BINARY_DIR}/apk/neui_app_client/neui_app_client.apk"
                     "${CMAKE_BINARY_DIR}/apk/neui_app_harness/neui_app_harness.apk"
                     "${CMAKE_BINARY_DIR}/apk/neui_test_peer/neui_test_peer.apk"
                     "${CMAKE_BINARY_DIR}/apk/neui_text_harness/neui_text_harness.apk")
    # It turns the screen, switches the input method, opens the system's
    # document picker and drags across apps: never alongside another test that
    # looks at the screen.
    set_tests_properties(neui_android_app PROPERTIES RUN_SERIAL ON TIMEOUT 420)
    add_test(NAME neui_android_files_end
             COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/files_end.sh"
                     "${CMAKE_BINARY_DIR}/apk/neui_app_client/neui_app_client.apk"
                     "${CMAKE_BINARY_DIR}/apk/neui_test_peer/neui_test_peer.apk")
    set_tests_properties(neui_android_files_end PROPERTIES RUN_SERIAL ON TIMEOUT 180)
  endif()

  # The partial-repaint harness (Stage 6): a test-only client whose widgets
  # paint only from values the harness sets (tests/android/repaint_client.cpp),
  # and an Instrumentation that compares every partial frame with a full
  # repaint of the same state by PixelCopy (RepaintHarness.java) - on the GPU,
  # in software, and with NEUI_DEBUG_FULL_REPAINT=1 against the GPU run's
  # images.
  add_library(neui_repaint_client SHARED android/repaint_client.cpp)
  target_link_libraries(neui_repaint_client PRIVATE neui neui-xplhost log)
  target_link_options(neui_repaint_client PRIVATE "-Wl,-u,JNI_OnLoad")
  # The harness runs in this client's process and keeps several surface-sized
  # bitmaps (10 MB each at 1080x2400): the default manifest plus largeHeap, or
  # an image with a 16 MB growth limit (CI's API 29 x86_64 one) throws
  # OutOfMemoryError at the first comparison.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NEUI_ANDROID_DEFAULT_MANIFEST}")
  file(READ "${NEUI_ANDROID_DEFAULT_MANIFEST}" _neui_repaint_manifest)
  string(REPLACE "android:hasCode=\"true\"" "android:hasCode=\"true\"\n               android:largeHeap=\"true\""
         _neui_repaint_manifest "${_neui_repaint_manifest}")
  if(NOT _neui_repaint_manifest MATCHES "largeHeap")
    message(FATAL_ERROR "the repaint client's manifest: no android:hasCode attribute to put largeHeap after")
  endif()
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/RepaintClientManifest.xml.in" "${_neui_repaint_manifest}")
  neui_android_apk(neui_repaint_client LIBRARY neui_repaint_client PACKAGE org.neui.tests.repaint_client
    MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/RepaintClientManifest.xml.in")
  neui_android_apk(neui_repaint_harness NO_GLUE
    PACKAGE org.neui.tests.repaint_harness
    MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/android/RepaintHarnessManifest.xml.in"
    JAVA_SOURCES android/java/org/neui/test/RepaintHarness.java)
  if(CMAKE_HOST_UNIX)
    # ON: on a software GPU (SwiftShader) the GPU run prints its pixel
    # comparisons instead of asserting them; the structural checks and the
    # software run, which is exact, still assert. For CI's API 36 image, where
    # the software GPU renders the same tree differently from frame to frame.
    # Never on by default; the run says so at its start. No effect on a real GPU.
    option(NEUI_ANDROID_REPAINT_GPU_REPORT_ONLY
           "neui_android_repaint_gpu: report GPU pixel differences on a software GPU instead of failing" OFF)
    foreach(mode gpu software fullrepaint)
      set(neui_repaint_args "")
      if(NEUI_ANDROID_REPAINT_GPU_REPORT_ONLY AND mode STREQUAL "gpu")
        set(neui_repaint_args -e gpu_pixels report)
      endif()
      add_test(NAME neui_android_repaint_${mode}
               COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/instrument_run.sh"
                       org.neui.tests.repaint_harness/org.neui.test.RepaintHarness
                       "${CMAKE_BINARY_DIR}/apk/neui_repaint_client/neui_repaint_client.apk"
                       "${CMAKE_BINARY_DIR}/apk/neui_repaint_harness/neui_repaint_harness.apk"
                       -- -e mode ${mode} ${neui_repaint_args})
      # It turns the screen and changes the font scale and the density:
      # never alongside another test that looks at the screen.
      set_tests_properties(neui_android_repaint_${mode} PROPERTIES RUN_SERIAL ON TIMEOUT 420)
    endforeach()
    # The full-repaint run compares with the images of the GPU run.
    set_tests_properties(neui_android_repaint_fullrepaint PROPERTIES DEPENDS neui_android_repaint_gpu)
  endif()

  # The platform harness drives neui_path_example on the device's screen
  # (PixelCopy, the screen, gfxinfo, Home + return, rotation). The expected
  # pixels are the example's own colours in dp: the even-odd ring's hole and
  # band, the inside of the leaf, and the canvas.
  if(NEUI_BUILD_EXAMPLES)
    set(NEUI_ANDROID_SMOKE_TARGET "${NEUI_ANDROID_PACKAGE_PREFIX}.neui_path_example")
    neui_android_apk(neui_android_smoke NO_GLUE
      PACKAGE org.neui.tests.android_smoke
      MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/android/AndroidSmokeManifest.xml.in"
      JAVA_SOURCES android/java/org/neui/test/AndroidSmoke.java)
    if(CMAKE_HOST_UNIX)
      add_test(NAME neui_android_smoke
               COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/instrument_run.sh"
                       org.neui.tests.android_smoke/org.neui.test.AndroidSmoke
                       "${CMAKE_BINARY_DIR}/apk/neui_path_example/neui_path_example.apk"
                       "${CMAKE_BINARY_DIR}/apk/neui_android_smoke/neui_android_smoke.apk"
                       -- -e expect "300,90,FF1E232B/300,49,FFF59E4E/80,90,FF4E9CF5/200,200,FF1E232B")
      # It turns the screen: never alongside another test that looks at it.
      set_tests_properties(neui_android_smoke PROPERTIES RUN_SERIAL ON TIMEOUT 180)
      # neui_example's About dialog (Stage 4): open, OK, reopen, Back.
      add_test(NAME neui_android_about
               COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/android/about_dialog.sh"
                       "${CMAKE_BINARY_DIR}/apk/neui_example/neui_example.apk")
      set_tests_properties(neui_android_about PROPERTIES RUN_SERIAL ON TIMEOUT 120)
    endif()
  endif()

  # neui_android_apk() called from a project that pulls neui in with
  # add_subdirectory(): configure-only (tests/android/subproject/), host side.
  # It passes the NDK's toolchain file on; a build configured without one
  # (CMake's own Android support) skips it rather than configure the
  # subproject for the host.
  if(NEUI_ANDROID_JAR AND NOT CMAKE_TOOLCHAIN_FILE)
    message(STATUS "neui: neui_android_subproject_configure not registered "
                   "(no CMAKE_TOOLCHAIN_FILE to hand to the subproject)")
  elseif(NEUI_ANDROID_JAR)
    get_filename_component(neui_sdk_dir "${NEUI_ANDROID_JAR}" DIRECTORY)
    get_filename_component(neui_sdk_dir "${neui_sdk_dir}" DIRECTORY)
    get_filename_component(neui_sdk_dir "${neui_sdk_dir}" DIRECTORY)
    add_test(NAME neui_android_subproject_configure
             COMMAND ${CMAKE_COMMAND} -S "${CMAKE_CURRENT_SOURCE_DIR}/android/subproject"
                     -B "${CMAKE_CURRENT_BINARY_DIR}/subproject" -G "${CMAKE_GENERATOR}"
                     "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}" "-DANDROID_ABI=${ANDROID_ABI}"
                     "-DANDROID_PLATFORM=${ANDROID_PLATFORM}" "-DANDROID_STL=${ANDROID_STL}"
                     "-DNEUI_SOURCE_DIR=${PROJECT_SOURCE_DIR}" "-DNEUI_ANDROID_SDK=${neui_sdk_dir}"
                     "-DNEUI_ANDROID_COMPILE_SDK=${NEUI_ANDROID_API}")
    set_tests_properties(neui_android_subproject_configure PROPERTIES TIMEOUT 120
                         PASS_REGULAR_EXPRESSION "subproject_app_apk configured")
  endif()

  # The timeouts above are about 3-4 times what a run takes on an arm64
  # emulator on an Apple-silicon Mac. A slower device (CI's x86_64 emulator
  # with software GL) scales them all: a ctest timeout is a SIGKILL, which
  # skips instrument_run.sh's restore of the device settings.
  set(NEUI_ANDROID_TEST_TIMEOUT_SCALE 1 CACHE STRING
      "Whole-number factor applied to the TIMEOUT of every Android device test (not the host-side ones)")
  if(NOT NEUI_ANDROID_TEST_TIMEOUT_SCALE MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "NEUI_ANDROID_TEST_TIMEOUT_SCALE must be a whole number >= 1, not "
                        "'${NEUI_ANDROID_TEST_TIMEOUT_SCALE}'")
  endif()
  if(NOT NEUI_ANDROID_TEST_TIMEOUT_SCALE EQUAL 1)
    get_property(neui_android_tests DIRECTORY PROPERTY TESTS)
    # Host-side checks run on this machine, not on the device: not scaled.
    list(REMOVE_ITEM neui_android_tests neui_test_font_generator neui_android_subproject_configure)
    foreach(t IN LISTS neui_android_tests)
      get_test_property(${t} TIMEOUT to)
      if(to)
        math(EXPR to "${to} * ${NEUI_ANDROID_TEST_TIMEOUT_SCALE}")
        set_tests_properties(${t} PROPERTIES TIMEOUT ${to})
      endif()
    endforeach()
  endif()
endif()

# Linux-only: Cairo software backend offscreen smoke test. Unlike neui_tests
# this links a real backend (neui-backend-cairo), so it is gated to the
# platforms where that backend is built (Emscripten sets UNIX too, but has
# neither Cairo nor X11, and the same goes for the Android NDK).
if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN AND NOT ANDROID)
  add_executable(neui_cairo_smoke cairo_backend_smoke.cpp)
  target_include_directories(neui_cairo_smoke PRIVATE ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_cairo_smoke PRIVATE cxx_std_17)
  target_link_libraries(neui_cairo_smoke PRIVATE neui-backend-cairo)
  add_test(NAME neui_cairo_smoke COMMAND neui_cairo_smoke)

  # Phase 3 embedding harness (fake DAW host). Needs a live X display, so it
  # is built but NOT registered with ctest (keeps headless `ctest` runs green);
  # run ./tests/neui_embed_smoke manually on an X desktop.
  add_executable(neui_embed_smoke embed_smoke.cpp)
  target_include_directories(neui_embed_smoke PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/hosts/crossplatform
    ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_embed_smoke PRIVATE cxx_std_17)
  target_link_libraries(neui_embed_smoke PRIVATE neui neui-xplhost neui-backend-cairo)

  # XDND foreign drop target (pure Xlib, links no neui). The companion to
  # neui_dnd_source_smoke's NEUI_DND_TARGET mode, which is the only way to run
  # the FOREIGN half of platform_dnd_begin_drag - dropping onto our own pane
  # short-circuits the wire protocol by design. Needs a live X display and two
  # processes, so it is built but NOT ctest-registered; see the file header.
  add_executable(neui_xdnd_probe_target xdnd_probe_target.cpp)
  target_compile_features(neui_xdnd_probe_target PRIVATE cxx_std_17)
  target_link_libraries(neui_xdnd_probe_target PRIVATE X11)

  # Popup-surface acceptance harness, X11. The counterpart to the win32 and
  # macOS ones, and like them it realizes real windows and asks the PLATFORM
  # (here: the X server, over a second connection) rather than asking neui to
  # confirm its own bookkeeping. Needs a live X display, so it is built but NOT
  # ctest-registered; run ./tests/neui_popup_surface_smoke_linux by hand.
  find_package(Threads REQUIRED)
  add_executable(neui_popup_surface_smoke_linux popup_surface_smoke_linux.cpp)
  target_include_directories(neui_popup_surface_smoke_linux PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/hosts/crossplatform
    ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_popup_surface_smoke_linux PRIVATE cxx_std_17)
  target_link_libraries(neui_popup_surface_smoke_linux PRIVATE
    neui neui-xplhost neui-backend-cairo X11 Threads::Threads)

  # Repaint benchmark, Linux/Cairo. Same source as the macOS build above - the
  # file is platform-neutral (it asks for neui.host.crossplatform and uses only
  # the public API). This is the backend where the answer could differ: Cairo is
  # a SOFTWARE renderer whose begin_frame clears the whole surface and whose
  # end_frame blits it via XShm, so its cost scales with PIXELS as well as with
  # widget count - unlike the GPU-backed CG path the macOS number came from.
  # Needs a live X display, so built but not ctest-registered; run
  # ./tests/neui_repaint_bench manually.
  add_executable(neui_repaint_bench repaint_bench.cpp)
  target_include_directories(neui_repaint_bench PRIVATE
    ${PROJECT_SOURCE_DIR}/include)
  target_compile_features(neui_repaint_bench PRIVATE cxx_std_17)
  target_link_libraries(neui_repaint_bench PRIVATE neui neui-xplhost)

  # XDND drag-source harness (internal-drag path). Needs a live X display AND
  # warps the pointer, so it is built but not ctest-registered; run
  # ./tests/neui_dnd_source_smoke manually.
  find_package(Threads REQUIRED)
  add_executable(neui_dnd_source_smoke dnd_source_smoke.cpp)
  target_include_directories(neui_dnd_source_smoke PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/hosts/crossplatform
    ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_dnd_source_smoke PRIVATE cxx_std_17)
  target_link_libraries(neui_dnd_source_smoke PRIVATE
    neui neui-xplhost neui-backend-cairo Threads::Threads)

  # Clipboard TARGETS regression (LP64 format-32 property read). Stands up a
  # foreign CLIPBOARD owner on a second X connection; needs a live X display,
  # so it is built but not ctest-registered. Header-only (clipboard_linux.h),
  # links no host/backend.
  add_executable(neui_clipboard_targets_smoke clipboard_targets_smoke.cpp)
  target_include_directories(neui_clipboard_targets_smoke PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_clipboard_targets_smoke PRIVATE cxx_std_17)
  find_package(X11 REQUIRED)
  target_link_libraries(neui_clipboard_targets_smoke PRIVATE
    ${X11_LIBRARIES} Threads::Threads)

  # INCR chunked-transfer round-trip (two ClipboardX11 instances over a ~1 MB
  # payload). Needs a live X display; built but not ctest-registered.
  add_executable(neui_incr_smoke incr_smoke.cpp)
  target_include_directories(neui_incr_smoke PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_incr_smoke PRIVATE cxx_std_17)
  target_link_libraries(neui_incr_smoke PRIVATE ${X11_LIBRARIES} Threads::Threads)

  # Message-box harness (drives modal boxes from a background thread). Needs a
  # live X display; built but not ctest-registered.
  add_executable(neui_notify_smoke notify_smoke.cpp)
  target_include_directories(neui_notify_smoke PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/hosts/crossplatform
    ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_notify_smoke PRIVATE cxx_std_17)
  target_link_libraries(neui_notify_smoke PRIVATE
    neui neui-xplhost neui-backend-cairo Threads::Threads)

  # In-frame menubar harness (drives synthetic clicks + accelerators at the
  # frame and asserts the activated item). Needs a live X display + cooperative
  # WM; built but not ctest-registered. Run ./tests/neui_menubar_smoke.
  add_executable(neui_menubar_smoke menubar_smoke.cpp)
  target_include_directories(neui_menubar_smoke PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/hosts/crossplatform
    ${PROJECT_SOURCE_DIR}/hosts/shared)
  target_compile_features(neui_menubar_smoke PRIVATE cxx_std_17)
  target_link_libraries(neui_menubar_smoke PRIVATE
    neui neui-xplhost neui-backend-cairo Threads::Threads)
endif()
