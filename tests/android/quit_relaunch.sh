#!/bin/bash
# The app quits by itself and the user relaunches it (plans/android-host.md,
# "Stage 2 results"): starts tests/android/quit_client.cpp with `quit`, waits
# until its main() returned, relaunches it after each gap and checks that a
# NEW process painted the frame and the old one is gone - not a black
# Activity left in the old, finished process. Needs its own process per run,
# which an in-process Instrumentation cannot watch, hence a script.
#
#   tests/android/quit_relaunch.sh <neui_quit_client.apk> [gap seconds...]
#
# Installs the APK (stays installed); clears logcat. Exit status: 0 when every
# gap passed, 1 when one failed, 127 when it could not run.

set -uo pipefail
if [ $# -lt 1 ]; then
  echo "usage: ${0##*/} <neui_quit_client.apk> [gap seconds...]" >&2
  exit 127
fi
apk=$1
shift
gaps=("$@")
[ ${#gaps[@]} -gt 0 ] || gaps=(0 0.1 0.2 0.3 0.5 1.0)
pkg=org.neui.tests.quit_client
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
# Polls logcat for a line (from a given pid, when given) for up to $3 seconds.
wait_log() {
  local pattern=$1 pid=$2 secs=$3 i=0
  while [ "$i" -lt $((secs * 10)) ]; do
    if adb logcat -d ${since:+-t "$since"} -v brief -s neui-quit:I neui:I </dev/null 2>/dev/null | tr -d '\r' \
         | grep -E "\(\s*${pid:-[0-9]+}\):.*$pattern" >/dev/null; then
      return 0
    fi
    sleep 0.1
    i=$((i + 1))
  done
  return 1
}

failed=0
for gap in "${gaps[@]}"; do
  adb shell am force-stop "$pkg" </dev/null
  clear_log
  adb shell am start -n "$comp" --esa neui.args quit </dev/null >/dev/null
  first=""
  for _ in $(seq 1 50); do first=$(pid_of); [ -n "$first" ] && break; sleep 0.1; done
  if ! wait_log 'main\(\) returned' "$first" 8; then
    echo "gap $gap: FAIL - main() did not return in the first process ($first)"
    failed=1
    continue
  fi
  sleep "$gap"
  adb shell am start -n "$comp" </dev/null >/dev/null
  ok=0
  for _ in $(seq 1 60); do
    now=$(pid_of)
    if [ -n "$now" ] && [ "$now" != "$first" ] && wait_log 'painted' "$now" 1; then ok=1; break; fi
    sleep 0.1
  done
  now=$(pid_of)
  restarted=$(adb logcat -d ${since:+-t "$since"} -s neui:I </dev/null 2>/dev/null | grep -c "restarting the app")
  if [ "$ok" = 1 ]; then
    echo "gap $gap: ok - process $first -> $now painted (restart path taken: $restarted)"
  else
    echo "gap $gap: FAIL - no new process painted (first $first, now ${now:-none})"
    failed=1
  fi
done
adb shell am force-stop "$pkg" </dev/null
exit $failed
