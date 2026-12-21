# Gradle-free APK packaging for Android builds (plans/android-host.md,
# decision 8; the pipeline Stage 0 proved, item 1):
#
#   NDK shared library  +  javac -> d8 (classes.dex)  +  aapt2 link (manifest,
#   assets)  ->  zip  ->  zipalign -P 16  ->  apksigner (a debug key generated
#   into the build directory with keytool)
#
# neui_android_apk(<name> ...) adds the target <name>_apk, building
# <build dir>/apk/<name>/<name>.apk. Nothing here names a machine: the SDK is
# found from ANDROID_HOME / ANDROID_SDK_ROOT or from the NDK's location, the
# JDK from JAVA_HOME or PATH, and the newest installed build-tools and
# platform are used unless the cache variables below pin them.

include_guard(GLOBAL)

set(NEUI_ANDROID_SDK "" CACHE PATH
    "Android SDK root (default: ANDROID_HOME, ANDROID_SDK_ROOT, or the SDK the NDK is installed in)")
set(NEUI_ANDROID_BUILD_TOOLS "" CACHE STRING
    "SDK build-tools version for d8 / aapt2 / zipalign / apksigner (default: the newest installed)")
set(NEUI_ANDROID_COMPILE_SDK "" CACHE STRING
    "API level whose android.jar compiles the Java glue (default: the newest installed platform)")
set(NEUI_ANDROID_TARGET_SDK "" CACHE STRING
    "targetSdkVersion of the APKs (default: the compile API level)")
# Package ids of the example APKs: <prefix>.<example name>. The final ids are
# an open owner decision (plans/android-host.md, "Owner decisions"); this is
# the one place to change them.
set(NEUI_ANDROID_PACKAGE_PREFIX "org.neui.examples" CACHE STRING
    "Package id prefix of the example APKs")
# Native libraries go into the APK stripped (llvm-strip --strip-unneeded: no
# debug info, no static symbol table), as Gradle does; the unstripped library
# stays in the build tree for ndk-stack / lldb. The NDK's toolchain file builds
# every configuration with -g, so an unstripped Release library is ten times
# its stripped size (Stage 9: neui_example 27.0 MB -> 2.5 MB). AUTO (the
# default) decides per configuration when the build is generated: a Debug
# configuration keeps its symbols in the APK, every other one (an empty
# CMAKE_BUILD_TYPE included) is stripped; ON / OFF force it.
set(NEUI_ANDROID_STRIP AUTO CACHE STRING
    "Strip native libraries packed into APKs: AUTO (all but Debug), ON or OFF")
set_property(CACHE NEUI_ANDROID_STRIP PROPERTY STRINGS AUTO ON OFF)

# What neui_android_apk() reads outside its own arguments. In the cache
# (INTERNAL, so rewritten at every configure) rather than as plain variables:
# a project that pulls neui in with add_subdirectory() calls the function from
# its own directory, where variables set here would not be visible.
get_filename_component(_neui_java "${CMAKE_CURRENT_LIST_DIR}/../hosts/shared/android/java" ABSOLUTE)
set(NEUI_ANDROID_JAVA_DIR "${_neui_java}" CACHE INTERNAL "")
# neui's own manifest template, the default for an APK that names none - found
# from this file, not from PROJECT_SOURCE_DIR, which is the caller's project
# when neui is pulled in with add_subdirectory().
get_filename_component(_neui_manifest
                       "${CMAKE_CURRENT_LIST_DIR}/../examples/android/AndroidManifest.xml.in" ABSOLUTE)
set(NEUI_ANDROID_DEFAULT_MANIFEST "${_neui_manifest}" CACHE INTERNAL "")
set(NEUI_ANDROID_WORK_DIR "${CMAKE_BINARY_DIR}/android" CACHE INTERNAL "")

# The highest version among the entries of `dir` that match `prefix`<version>.
function(_neui_android_newest out dir prefix)
  set(best "")
  file(GLOB entries LIST_DIRECTORIES true RELATIVE "${dir}" "${dir}/${prefix}*")
  foreach(e IN LISTS entries)
    string(LENGTH "${prefix}" n)
    string(SUBSTRING "${e}" ${n} -1 v)
    if(NOT v MATCHES "^[0-9][0-9.]*$")
      continue()
    endif()
    if(best STREQUAL "" OR v VERSION_GREATER best)
      set(best "${v}")
    endif()
  endforeach()
  set(${out} "${best}" PARENT_SCOPE)
endfunction()

# Finds every tool once, at the first neui_android_apk call, and stops the
# configure with a list of what is missing - a build that never packages an
# APK (NEUI_BUILD_EXAMPLES / NEUI_BUILD_TESTS off) does not need any of it.
function(_neui_android_find_tools)
  get_property(done GLOBAL PROPERTY NEUI_ANDROID_TOOLS_FOUND)
  if(done)
    return()
  endif()
  set(missing "")

  set(sdk "${NEUI_ANDROID_SDK}")
  if(NOT sdk AND DEFINED ENV{ANDROID_HOME})
    set(sdk "$ENV{ANDROID_HOME}")
  endif()
  if(NOT sdk AND DEFINED ENV{ANDROID_SDK_ROOT})
    set(sdk "$ENV{ANDROID_SDK_ROOT}")
  endif()
  if(NOT sdk)
    # <sdk>/ndk/<version> (the SDK manager's layout) or the legacy <sdk>/ndk-bundle.
    foreach(ndk IN ITEMS "${CMAKE_ANDROID_NDK}" "${ANDROID_NDK}")
      if(ndk)
        foreach(up IN ITEMS "${ndk}/../.." "${ndk}/..")
          get_filename_component(cand "${up}" ABSOLUTE)
          if(NOT sdk AND IS_DIRECTORY "${cand}/build-tools")
            set(sdk "${cand}")
          endif()
        endforeach()
      endif()
    endforeach()
  endif()
  if(NOT sdk OR NOT IS_DIRECTORY "${sdk}")
    list(APPEND missing "the Android SDK (set ANDROID_HOME or -DNEUI_ANDROID_SDK=<path>)")
  else()
    set(bt "${NEUI_ANDROID_BUILD_TOOLS}")
    if(NOT bt)
      _neui_android_newest(bt "${sdk}/build-tools" "")
    endif()
    set(btdir "${sdk}/build-tools/${bt}")
    if(NOT bt OR NOT IS_DIRECTORY "${btdir}")
      list(APPEND missing "SDK build-tools in ${sdk}/build-tools (install one with the SDK manager)")
    else()
      foreach(tool d8 aapt2 zipalign apksigner)
        string(TOUPPER "${tool}" up)
        unset(NEUI_ANDROID_${up} CACHE)
        find_program(NEUI_ANDROID_${up} NAMES ${tool} ${tool}.bat ${tool}.exe
                     PATHS "${btdir}" NO_DEFAULT_PATH)
        if(NOT NEUI_ANDROID_${up})
          list(APPEND missing "${tool} in ${btdir}")
        endif()
      endforeach()
    endif()

    set(api "${NEUI_ANDROID_COMPILE_SDK}")
    if(NOT api)
      _neui_android_newest(api "${sdk}/platforms" "android-")
    endif()
    set(jar "${sdk}/platforms/android-${api}/android.jar")
    if(NOT api OR NOT EXISTS "${jar}")
      list(APPEND missing "an SDK platform with android.jar in ${sdk}/platforms (install one with the SDK manager)")
    else()
      set(NEUI_ANDROID_JAR "${jar}" CACHE INTERNAL "")
      set(NEUI_ANDROID_API "${api}" CACHE INTERNAL "")
    endif()
  endif()

  set(jdk_hints "")
  if(DEFINED ENV{JAVA_HOME})
    set(jdk_hints "$ENV{JAVA_HOME}/bin")
  endif()
  find_program(NEUI_ANDROID_JAVAC NAMES javac HINTS ${jdk_hints})
  find_program(NEUI_ANDROID_KEYTOOL NAMES keytool HINTS ${jdk_hints})
  find_program(NEUI_ANDROID_ZIP NAMES zip)
  if(NOT NEUI_ANDROID_JAVAC)
    list(APPEND missing "javac (a JDK 11 or newer; set JAVA_HOME)")
  endif()
  if(NOT NEUI_ANDROID_KEYTOOL)
    list(APPEND missing "keytool (from the JDK; set JAVA_HOME)")
  endif()
  if(NOT NEUI_ANDROID_ZIP)
    list(APPEND missing "zip (Info-ZIP)")
  endif()

  if(missing)
    list(JOIN missing "\n  - " text)
    message(FATAL_ERROR "neui: cannot package Android APKs, missing:\n  - ${text}\n"
                        "Configure with -DNEUI_BUILD_EXAMPLES=OFF -DNEUI_BUILD_TESTS=OFF "
                        "to build the libraries only.")
  endif()
  message(STATUS "neui: APKs with build-tools ${bt}, android-${api}.jar")
  set_property(GLOBAL PROPERTY NEUI_ANDROID_TOOLS_FOUND ON)
  _neui_android_shared_steps()
endfunction()

# What every APK shares: the Java glue compiled once into a jar (classes for
# javac's classpath and d8's input) and a dex, and the debug signing key.
function(_neui_android_shared_steps)
  if(TARGET neui_android_glue)
    return()
  endif()
  set(w "${NEUI_ANDROID_WORK_DIR}")
  if(NOT IS_DIRECTORY "${NEUI_ANDROID_JAVA_DIR}")
    message(FATAL_ERROR "neui: the Java glue directory '${NEUI_ANDROID_JAVA_DIR}' is not there")
  endif()
  file(GLOB_RECURSE srcs "${NEUI_ANDROID_JAVA_DIR}/*.java")
  add_custom_command(
    OUTPUT "${w}/neui-glue.jar" "${w}/glue-dex/classes.dex"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${w}/glue-classes" "${w}/glue-dex"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${w}/glue-classes" "${w}/glue-dex"
    COMMAND "${NEUI_ANDROID_JAVAC}" -source 11 -target 11 -encoding UTF-8 -Xlint:-options
            -nowarn -classpath "${NEUI_ANDROID_JAR}" -d "${w}/glue-classes" ${srcs}
    COMMAND ${CMAKE_COMMAND} -E chdir "${w}/glue-classes"
            ${CMAKE_COMMAND} -E tar cf "${w}/neui-glue.jar" --format=zip .
    COMMAND "${NEUI_ANDROID_D8}" --lib "${NEUI_ANDROID_JAR}" --min-api ${NEUI_ANDROID_MIN_SDK}
            --output "${w}/glue-dex" "${w}/neui-glue.jar"
    DEPENDS ${srcs}
    COMMENT "neui: compiling the Android Java glue"
    VERBATIM)
  # The signing key is made at configure time, once per build directory, and
  # is not a build output: `ninja clean` must not replace it, or every APK
  # already installed from this build would refuse its update (a signature
  # mismatch).
  if(NOT EXISTS "${w}/debug.keystore")
    file(MAKE_DIRECTORY "${w}")
    execute_process(COMMAND "${NEUI_ANDROID_KEYTOOL}" -genkeypair -keystore "${w}/debug.keystore"
                            -storepass android -keypass android -alias neui -keyalg RSA
                            -keysize 2048 -validity 10000 -dname "CN=neui debug"
                    RESULT_VARIABLE r OUTPUT_QUIET ERROR_VARIABLE err)
    if(r)
      message(FATAL_ERROR "neui: keytool could not make a debug key: ${err}")
    endif()
  endif()
  add_custom_target(neui_android_glue DEPENDS "${w}/neui-glue.jar" "${w}/glue-dex/classes.dex")
endfunction()

# neui_android_apk(<name>
#   [LIBRARY <shared library target>]   native code; its file goes to lib/<abi>/
#   [PACKAGE <id>]                       default <NEUI_ANDROID_PACKAGE_PREFIX>.<name>
#   [LABEL <text>]                       default <name>
#   [MANIFEST <template>]                default examples/android/AndroidManifest.xml.in
#   [JAVA_SOURCES <file>...]             extra Java compiled against the glue
#   [NO_GLUE]                            leave the glue out of classes.dex (an
#                                        APK that instruments another one, which
#                                        has it already)
#   [ASSETS "<src under the source dir>|<path under assets/>"...]
#   [RES <directory>])                   Android resources (res/xml/...),
#                                        compiled with aapt2 - a test IME's
#                                        method.xml, say
#
# The manifest template sees @NEUI_APK_PACKAGE@, @NEUI_APK_LIBRARY@,
# @NEUI_APK_LABEL@, @NEUI_APK_MIN_SDK@ and @NEUI_APK_TARGET_SDK@.
function(neui_android_apk name)
  foreach(v NEUI_ANDROID_JAVA_DIR NEUI_ANDROID_WORK_DIR NEUI_ANDROID_DEFAULT_MANIFEST NEUI_ANDROID_MIN_SDK
            NEUI_ANDROID_ABI NEUI_ANDROID_PATHSEP)
    if("${${v}}" STREQUAL "")
      message(FATAL_ERROR "neui_android_apk(${name}): ${v} is empty - is cmake/NeuiAndroid.cmake included "
                          "(neui's top-level CMakeLists.txt does it on Android)?")
    endif()
  endforeach()
  cmake_parse_arguments(APK "NO_GLUE" "LIBRARY;PACKAGE;LABEL;MANIFEST;RES" "JAVA_SOURCES;ASSETS" ${ARGN})
  _neui_android_find_tools()
  set(w "${NEUI_ANDROID_WORK_DIR}")
  set(dir "${CMAKE_BINARY_DIR}/apk/${name}")
  set(stage "${dir}/stage")

  if(NOT APK_PACKAGE)
    string(MAKE_C_IDENTIFIER "${name}" id)
    set(APK_PACKAGE "${NEUI_ANDROID_PACKAGE_PREFIX}.${id}")
  endif()
  if(NOT APK_LABEL)
    set(APK_LABEL "${name}")
  endif()
  if(NOT APK_MANIFEST)
    set(APK_MANIFEST "${NEUI_ANDROID_DEFAULT_MANIFEST}")
  endif()
  set(NEUI_APK_PACKAGE "${APK_PACKAGE}")
  set(NEUI_APK_LIBRARY "${APK_LIBRARY}")
  set(NEUI_APK_LABEL "${APK_LABEL}")
  set(NEUI_APK_MIN_SDK "${NEUI_ANDROID_MIN_SDK}")
  set(NEUI_APK_TARGET_SDK "${NEUI_ANDROID_TARGET_SDK}")
  if(NOT NEUI_APK_TARGET_SDK)
    set(NEUI_APK_TARGET_SDK "${NEUI_ANDROID_API}")
  endif()
  configure_file("${APK_MANIFEST}" "${dir}/AndroidManifest.xml" @ONLY)

  set(deps neui_android_glue "${dir}/AndroidManifest.xml" "${w}/neui-glue.jar"
           "${w}/glue-dex/classes.dex")
  set(steps "")

  # classes.dex: the shared glue dex, or the glue plus this APK's own Java.
  if(APK_JAVA_SOURCES)
    set(srcs "")
    foreach(s IN LISTS APK_JAVA_SOURCES)
      get_filename_component(s "${s}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
      list(APPEND srcs "${s}")
    endforeach()
    list(APPEND deps ${srcs})
    if(APK_NO_GLUE)
      set(d8_inputs --classpath "${w}/neui-glue.jar" "${dir}/own.jar")
    else()
      set(d8_inputs "${w}/neui-glue.jar" "${dir}/own.jar")
    endif()
    list(APPEND steps
      COMMAND ${CMAKE_COMMAND} -E make_directory "${dir}/classes" "${dir}/dex"
      COMMAND "${NEUI_ANDROID_JAVAC}" -source 11 -target 11 -encoding UTF-8 -Xlint:-options
              -nowarn -classpath "${NEUI_ANDROID_JAR}${NEUI_ANDROID_PATHSEP}${w}/neui-glue.jar"
              -d "${dir}/classes" ${srcs}
      COMMAND ${CMAKE_COMMAND} -E chdir "${dir}/classes"
              ${CMAKE_COMMAND} -E tar cf "${dir}/own.jar" --format=zip .
      COMMAND "${NEUI_ANDROID_D8}" --lib "${NEUI_ANDROID_JAR}" --min-api ${NEUI_ANDROID_MIN_SDK}
              --output "${dir}/dex" ${d8_inputs}
      COMMAND ${CMAKE_COMMAND} -E copy "${dir}/dex/classes.dex" "${stage}/classes.dex")
  else()
    list(APPEND steps
      COMMAND ${CMAKE_COMMAND} -E copy "${w}/glue-dex/classes.dex" "${stage}/classes.dex")
  endif()

  set(zip_inputs classes.dex)
  if(APK_LIBRARY)
    list(APPEND deps ${APK_LIBRARY})
    list(APPEND steps
      COMMAND ${CMAKE_COMMAND} -E make_directory "${stage}/lib/${NEUI_ANDROID_ABI}"
      COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:${APK_LIBRARY}>"
              "${stage}/lib/${NEUI_ANDROID_ABI}/$<TARGET_FILE_NAME:${APK_LIBRARY}>")
    set(so "${stage}/lib/${NEUI_ANDROID_ABI}/$<TARGET_FILE_NAME:${APK_LIBRARY}>")
    string(TOUPPER "${NEUI_ANDROID_STRIP}" strip_mode)
    if(CMAKE_STRIP AND strip_mode STREQUAL "AUTO")
      # Decided per configuration: Debug touches the file (a no-op), every
      # other configuration strips it - one command of three words either way.
      list(APPEND steps
        COMMAND "$<IF:$<CONFIG:Debug>,${CMAKE_COMMAND},${CMAKE_STRIP}>"
                "$<IF:$<CONFIG:Debug>,-E,--strip-unneeded>" "$<IF:$<CONFIG:Debug>,touch_nocreate,-p>" "${so}")
    elseif(CMAKE_STRIP AND strip_mode)
      list(APPEND steps COMMAND "${CMAKE_STRIP}" --strip-unneeded "${so}")
    endif()
    list(APPEND zip_inputs lib)
    # 16 KB pages (Android 15+ devices may use them; the NDK's default too).
    target_link_options(${APK_LIBRARY} PRIVATE "-Wl,-z,max-page-size=16384")
  endif()

  set(assets_arg "")
  if(APK_ASSETS)
    set(assets_arg -A "${stage}/assets")
    list(APPEND steps COMMAND ${CMAKE_COMMAND} -E make_directory "${stage}/assets")
    foreach(pair IN LISTS APK_ASSETS)
      string(FIND "${pair}" "|" bar)
      if(bar LESS 0)
        message(FATAL_ERROR "neui_android_apk(${name}): asset '${pair}' is not \"<src>|<dst>\"")
      endif()
      string(SUBSTRING "${pair}" 0 ${bar} src)
      math(EXPR after "${bar} + 1")
      string(SUBSTRING "${pair}" ${after} -1 dst)
      set(src "${PROJECT_SOURCE_DIR}/${src}")
      if(IS_DIRECTORY "${src}")
        file(GLOB_RECURSE files "${src}/*")
        list(APPEND deps ${files})
        list(APPEND steps COMMAND ${CMAKE_COMMAND} -E copy_directory "${src}" "${stage}/assets/${dst}")
      else()
        list(APPEND deps "${src}")
        get_filename_component(dst_dir "${stage}/assets/${dst}" DIRECTORY)
        list(APPEND steps
          COMMAND ${CMAKE_COMMAND} -E make_directory "${dst_dir}"
          COMMAND ${CMAKE_COMMAND} -E copy "${src}" "${stage}/assets/${dst}")
      endif()
    endforeach()
  endif()

  set(res_arg "")
  if(APK_RES)
    get_filename_component(res_dir "${APK_RES}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    file(GLOB_RECURSE res_files "${res_dir}/*")
    list(APPEND deps ${res_files})
    list(APPEND steps
      COMMAND "${NEUI_ANDROID_AAPT2}" compile --dir "${res_dir}" -o "${dir}/res.zip")
    set(res_arg "${dir}/res.zip")
  endif()

  add_custom_command(
    OUTPUT "${dir}/${name}.apk"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${stage}" "${dir}/classes" "${dir}/dex"
            "${dir}/unaligned.apk" "${dir}/aligned.apk" "${dir}/res.zip"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${stage}"
    ${steps}
    COMMAND "${NEUI_ANDROID_AAPT2}" link -o "${dir}/unaligned.apk"
            --manifest "${dir}/AndroidManifest.xml" -I "${NEUI_ANDROID_JAR}" ${assets_arg} ${res_arg}
    COMMAND ${CMAKE_COMMAND} -E chdir "${stage}" "${NEUI_ANDROID_ZIP}" -qr "${dir}/unaligned.apk" ${zip_inputs}
    COMMAND "${NEUI_ANDROID_ZIPALIGN}" -f -P 16 4 "${dir}/unaligned.apk" "${dir}/aligned.apk"
    COMMAND "${NEUI_ANDROID_APKSIGNER}" sign --ks "${w}/debug.keystore" --ks-pass pass:android
            --key-pass pass:android --ks-key-alias neui --out "${dir}/${name}.apk" "${dir}/aligned.apk"
    DEPENDS ${deps}
    COMMENT "neui: packaging ${name}.apk"
    VERBATIM)
  add_custom_target(${name}_apk ALL DEPENDS "${dir}/${name}.apk")
  set_property(TARGET ${name}_apk PROPERTY NEUI_APK_FILE "${dir}/${name}.apk")
  set_property(TARGET ${name}_apk PROPERTY NEUI_APK_PACKAGE "${APK_PACKAGE}")
endfunction()

# The APKs' minSdkVersion: the API level the native code is built for.
if(ANDROID_PLATFORM_LEVEL)
  set(NEUI_ANDROID_MIN_SDK "${ANDROID_PLATFORM_LEVEL}" CACHE INTERNAL "")
elseif(CMAKE_SYSTEM_VERSION)
  set(NEUI_ANDROID_MIN_SDK "${CMAKE_SYSTEM_VERSION}" CACHE INTERNAL "")
else()
  set(NEUI_ANDROID_MIN_SDK 29 CACHE INTERNAL "")
endif()
# lib/<abi>/ in the APK: CMake's own Android support names the ABI
# CMAKE_ANDROID_ARCH_ABI, the NDK's toolchain file ANDROID_ABI.
if(CMAKE_ANDROID_ARCH_ABI)
  set(NEUI_ANDROID_ABI "${CMAKE_ANDROID_ARCH_ABI}" CACHE INTERNAL "")
else()
  set(NEUI_ANDROID_ABI "${ANDROID_ABI}" CACHE INTERNAL "")
endif()
if(CMAKE_HOST_WIN32)
  set(NEUI_ANDROID_PATHSEP "$<SEMICOLON>" CACHE INTERNAL "")
else()
  set(NEUI_ANDROID_PATHSEP ":" CACHE INTERNAL "")
endif()
