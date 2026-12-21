#!/bin/bash
# A client that closes its own (only) window from inside an event handler
# (plans/android-host.md, Stage 3 review): the button's CLICK and a menu item
# (File > Save, wired as "exit" by the test-only client), each reached by
# touch and by mouse. The frame is torn down inside the dispatch that
# delivered the event; the platform layer must not touch it afterwards. The
# app must then end cleanly - run() and main() return, the process exits, no
# fatal signal. The process ending is what an in-process Instrumentation
# cannot watch, hence a script.
#
#   tests/android/close_from_handler.sh <neui_input_client.apk>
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
logs() { adb logcat -d ${since:+-t "$since"} -v raw -s neui-ev:I neui:I </dev/null 2>/dev/null | tr -d '\r'; }
wait_log() {   # pattern, seconds
  local i=0
  while [ "$i" -lt $(($2 * 10)) ]; do
    logs | grep -E "$1" >/dev/null && return 0
    sleep 0.1
    i=$((i + 1))
  done
  return 1
}

failed=0
check() { if [ "$1" = 0 ]; then echo "ok:   $2"; else echo "FAIL: $2"; failed=1; fi; }

# px per dp from the display's density (an override wins).
dens=$(adb shell wm density </dev/null | tr -d '\r' | awk -F': ' '{v=$2} END {print v}')
scale=$(awk -v d="$dens" 'BEGIN {printf "%.4f", d / 160}')
px() { awk -v v="$1" -v s="$scale" 'BEGIN {printf "%d", v * s + 0.5}'; }

run_case() {   # name, client argument, source ("" = touchscreen, "mouse"), taps as "x,y" in dp from the client origin
  local name=$1 arg=$2 src=$3
  shift 3
  adb shell am force-stop "$pkg" </dev/null
  clear_log
  adb shell am start -n "$comp" --esa neui.args "$arg" </dev/null >/dev/null
  if ! wait_log '^SHOWN' 10 || ! wait_log '^CLIENT ' 5; then
    check 1 "$name: the client showed its frame"
    return
  fi
  sleep 1
  local cy pid
  cy=$(logs | grep '^CLIENT ' | tail -n 1 | awk '{print $3}')
  pid=$(pid_of)
  for p in "$@"; do
    local x=${p%,*} y=${p#*,}
    adb shell input $src tap "$(px "$x")" "$(px $((y + cy)))" </dev/null
    sleep 0.5
  done
  wait_log '^CLOSING' 5;            check $? "$name: the handler closed the window"
  wait_log '^RUN RETURNED' 5;       check $? "$name: run() returned"
  wait_log 'main\(\) returned 0' 5; check $? "$name: main() returned 0"
  local gone=1
  for _ in $(seq 1 50); do [ -z "$(pid_of)" ] && { gone=0; break; }; sleep 0.1; done
  check $gone "$name: the process exited"
  adb logcat -d ${since:+-t "$since"} </dev/null 2>/dev/null | tr -d '\r' | grep -E "Fatal signal|>>> $pkg <<<" >/dev/null
  [ $? -ne 0 ]; check $? "$name: no fatal signal in process $pid"
}

# Button centre (85, 32); File in the band (20, -12); Save in its dropdown (40, 12).
run_case "touch CLICK"  close_click ""    "85,32"
run_case "mouse CLICK"  close_click mouse "85,32"
run_case "touch menu"   close_menu  ""    "20,-12" "40,12"
run_case "mouse menu"   close_menu  mouse "20,-12" "40,12"
adb shell am force-stop "$pkg" </dev/null
exit $failed
