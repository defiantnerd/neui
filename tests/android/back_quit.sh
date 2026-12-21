#!/bin/bash
# Back as a close request (plans/android-host.md, Stage 3): starts the test-only
# client tests/android/input_client.cpp, sends the system Back twice and checks
# that the first APP_QUIT was delivered and vetoed (the app stays), the second
# allowed (run() returns, main() returns, the process exits). The process
# ending is what an in-process Instrumentation cannot watch, hence a script.
#
#   tests/android/back_quit.sh <neui_input_client.apk>
#
# Installs the APK (stays installed); clears logcat. Exit status: 0 on pass, 1
# on a failure, 127 when it could not run.

set -uo pipefail
if [ $# -lt 1 ]; then
  echo "usage: ${0##*/} <neui_input_client.apk>" >&2
  exit 127
fi
apk=$1
pkg=org.neui.tests.input_client
comp=$pkg/org.neui.NeuiActivity

command -v adb >/dev/null || { echo "${0##*/}: adb is not on PATH" >&2; exit 127; }
# `logcat -c` is no barrier on every release: Android 10's logd keeps the last
# few seconds of the buffer through it. So a clear also notes the device's
# time, and every `logcat -d` after it asks only for the lines since then.
since=
clear_log() {
  adb logcat -c </dev/null
  since=$(adb shell date +%s.%3N </dev/null 2>/dev/null | tr -d '\r')
}
if ! log=$(adb install -r "$apk" </dev/null 2>&1); then
  if printf '%s\n' "$log" | grep -q INSTALL_FAILED_UPDATE_INCOMPATIBLE; then
    adb uninstall "$pkg" </dev/null >/dev/null 2>&1
    log=$(adb install -r "$apk" </dev/null 2>&1) || { echo "$log" >&2; exit 127; }
  else
    echo "$log" >&2
    exit 127
  fi
fi

pid_of() { adb shell pidof "$pkg" </dev/null 2>/dev/null | tr -d '\r'; }
wait_log() {   # pattern, seconds
  local i=0
  while [ "$i" -lt $(($2 * 10)) ]; do
    adb logcat -d ${since:+-t "$since"} -v raw -s neui-ev:I neui:I </dev/null 2>/dev/null | tr -d '\r' | grep -E "$1" >/dev/null \
      && return 0
    sleep 0.1
    i=$((i + 1))
  done
  return 1
}

failed=0
check() { if [ "$1" = 0 ]; then echo "ok:   $2"; else echo "FAIL: $2"; failed=1; fi; }

adb shell am force-stop "$pkg" </dev/null
clear_log
adb shell am start -n "$comp" </dev/null >/dev/null
wait_log '^SHOWN' 10; check $? "the client showed its frame"
sleep 1
pid=$(pid_of)
adb shell input keyevent KEYCODE_BACK </dev/null
wait_log '^QUIT veto' 5; check $? "first Back: APP_QUIT delivered and vetoed"
sleep 1
now=$(pid_of)
[ -n "$now" ] && [ "$now" = "$pid" ]; check $? "first Back: the app is still running ($pid)"
adb shell input keyevent KEYCODE_BACK </dev/null
wait_log '^QUIT allow' 5; check $? "second Back: APP_QUIT allowed"
wait_log '^RUN RETURNED' 5; check $? "second Back: run() returned"
wait_log 'main\(\) returned 0' 5; check $? "second Back: main() returned 0"
gone=1
for _ in $(seq 1 50); do [ -z "$(pid_of)" ] && { gone=0; break; }; sleep 0.1; done
check $gone "second Back: the process exited"
adb shell am force-stop "$pkg" </dev/null
exit $failed
