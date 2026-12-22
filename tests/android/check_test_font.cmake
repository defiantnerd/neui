# ctest neui_test_font_generator: tests/android/make_test_font.py must still
# write exactly the font in tests/android/assets/fonts/NeuiTestFont.ttf, so the
# checked-in binary is what the script says it is.
#
#   cmake -DPYTHON=<python3> -DSCRIPT=<make_test_font.py> -DREF=<ttf> -DOUT=<tmp ttf>
#         -P tests/android/check_test_font.cmake
#
# Registered only where configure found Python 3 (tests/CMakeLists.txt).
execute_process(COMMAND "${PYTHON}" "${SCRIPT}" "${OUT}" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "make_test_font.py failed (${rc})")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${OUT}" "${REF}" RESULT_VARIABLE diff)
file(REMOVE "${OUT}")
if(NOT diff EQUAL 0)
  message(FATAL_ERROR "the generated font differs from ${REF}: regenerate it with make_test_font.py")
endif()
message("the generated font equals ${REF}")
