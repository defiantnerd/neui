#!/bin/bash
# The app ends - or its process dies - while the system's document picker is
# open (plans/android-host.md, Stage 7). The neui thread waits for the picker
# in its nested loop; neither case may leave it waiting forever.
#
# 1. The app's task removed (`am stack remove`, as swiping it away in the
#    recents screen does) while the picker of the test-only client
#    (tests/android/app_client.cpp, its "Open" button) is up: the last
#    Activity finishes, EV_DESTROY ends the nested loop - open_file returns 0,
#    run() and main() return, the process exits, the picker goes with the
#    task.
# 2. The client's process killed while the picker is up (`am kill`: the
#    system reclaiming a background app), then a document picked: Android
#    starts a new process for the result, whose main() never asked for it -
#    the result is dropped and the app comes up as after any launch, no crash.
# The process ending is what an in-process Instrumentation cannot watch, hence
# a script.
#
#   tests/android/files_end.sh <neui_app_client.apk> <neui_test_peer.apk>
#
# Installs the APKs (they stay installed); clears logcat. Exit status: 0 on
# pass, 1 on a failure, 127 when it could not run.

set -uo pipefail
if [ $# -lt 2 ]; then
  echo "usage: ${0##*/} <neui_app_client.apk> <neui_test_peer.apk>" >&2
  exit 127
fi
pkg=org.neui.tests.app_client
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
for apk in "$1" "$2"; do
  if ! log=$(adb install -r "$apk" </dev/null 2>&1); then
    if printf '%s\n' "$log" | grep -q INSTALL_FAILED_UPDATE_INCOMPATIBLE; then
      p=$(printf '%s\n' "$log" | sed -n 's/.*[Pp]ackage \([A-Za-z0-9_.]*\) signatures.*/\1/p' | head -n 1)
      [ -n "$p" ] && adb uninstall "$p" </dev/null >/dev/null 2>&1
      log=$(adb install -r "$apk" </dev/null 2>&1) || { echo "$log" >&2; exit 127; }
    else
      echo "$log" >&2
      exit 127
    fi
  fi
done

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
focused() { adb shell dumpsys window </dev/null 2>/dev/null | tr -d '\r' | awk '/mCurrentFocus=/ && !d { print; d = 1 }'; }
wait_focus() {   # substring, seconds
  local i=0
  while [ "$i" -lt $(($2 * 10)) ]; do
    [[ "$(focused)" == *"$1"* ]] && return 0
    sleep 0.1; i=$((i + 1))
  done
  return 1
}
# The stack (Android 10) or root task (later) that holds the app's task:
# `am stack remove` takes that id, and on Android 10 it is not the task's.
stack_id() {
  adb shell am stack list </dev/null 2>/dev/null | tr -d '\r' | awk -v p=" $pkg/" '
    /^(Stack|RootTask) id=/ { s = $2; sub(/^id=/, "", s) }
    /taskId=[0-9]*: / && index($0, p) { print s; exit }'
}
task_id() {
  adb shell am stack list </dev/null 2>/dev/null | tr -d '\r' \
    | sed -n "s/.*taskId=\([0-9]*\): $pkg\/.*/\1/p" | head -n 1
}

failed=0
check() { if [ "$1" = 0 ]; then echo "ok:   $2"; else echo "FAIL: $2"; failed=1; fi; }

dens=$(adb shell wm density </dev/null | tr -d '\r' | awk -F': ' '{v=$2} END {print v}')
scale=$(awk -v d="$dens" 'BEGIN {printf "%.4f", d / 160}')
px() { awk -v v="$1" -v s="$scale" 'BEGIN {printf "%d", v * s + 0.5}'; }

# Starts the client and opens its picker ("Open": centre 185, 80 below the
# client origin). The pid, in $pid.
open_picker() {   # name
  adb shell am force-stop "$pkg" </dev/null
  adb shell "am broadcast -n 'org.neui.tests.peer/org.neui.test.peer.PeerDocs\$Reset'" </dev/null >/dev/null 2>&1
  clear_log
  adb shell am start -n "$comp" </dev/null >/dev/null
  if ! wait_log '^SHOWN$' 10 || ! wait_log '^CLIENT win ' 5; then
    check 1 "$1: the client showed its frame"
    return 1
  fi
  sleep 1
  local cy
  cy=$(logs | grep '^CLIENT win ' | tail -n 1 | awk '{print $4}')
  pid=$(pid_of)
  adb shell input tap "$(px 185)" "$(px $((80 + cy)))" </dev/null
  wait_focus documentsui 8; check $? "$1: the document picker is up ($(focused))"
  sleep 1
}

no_crash() {   # name, pid
  adb logcat -d ${since:+-t "$since"} </dev/null 2>/dev/null | tr -d '\r' | grep -E "Fatal signal|FATAL EXCEPTION|has leaked window" >/dev/null
  [ $? -ne 0 ]; check $? "$1: no fatal signal, exception or leaked window (process $2)"
}

# 1. The task removed under the picker.
pid=""
if open_picker "task removed"; then
  tid=$(task_id)
  [ -n "$tid" ]; check $? "task removed: the app's task is listed ($tid)"
  adb shell am stack list </dev/null 2>/dev/null | tr -d '\r' | grep -A3 "taskId=$tid:" | grep -q documentsui
  in_task=$?
  echo "note: the picker is $( [ $in_task = 0 ] && echo in || echo not in ) the app's task"
  adb shell am stack remove "$(stack_id)" </dev/null >/dev/null 2>&1
  wait_log '^OPEN -> 0$' 8;         check $? "task removed: open_file returns 0"
  wait_log '^RUN RETURNED' 5;       check $? "task removed: run() returned"
  wait_log 'main\(\) returned 0' 5; check $? "task removed: main() returned 0"
  gone=1
  for _ in $(seq 1 50); do [ -z "$(pid_of)" ] && { gone=0; break; }; sleep 0.1; done
  check $gone "task removed: the process exited"
  sleep 1
  [[ "$(focused)" != *documentsui* ]]; check $? "task removed: no picker left focused ($(focused))"
  no_crash "task removed" "$pid"
fi

# 2. The process killed under the picker, then a document picked.
adb shell input keyevent KEYCODE_HOME </dev/null
sleep 1
pid=""
if open_picker "process killed"; then
  old=$pid
  # am kill only ends a process the system already counts as in the
  # background, which a slow emulator gets to late: asked again until it does.
  dead=1
  for i in $(seq 1 100); do
    [ $((i % 10)) = 1 ] && adb shell am kill "$pkg" </dev/null
    [ "$(pid_of)" != "$old" ] && { dead=0; break; }
    sleep 0.1
  done
  check $dead "process killed: am kill ended the client's process under the picker"
  # Pick the seeded document by its row.
  adb shell uiautomator dump /sdcard/neui-files-end.xml </dev/null >/dev/null 2>&1
  b=$(adb shell cat /sdcard/neui-files-end.xml </dev/null 2>/dev/null | tr '<' '\n' \
      | grep 'text="notes.txt"' | sed -n 's/.*bounds="\[\([0-9]*\),\([0-9]*\)\]\[\([0-9]*\),\([0-9]*\)\]".*/\1 \2 \3 \4/p' | head -n 1)
  adb shell rm -f /sdcard/neui-files-end.xml </dev/null >/dev/null 2>&1
  if [ -n "$b" ]; then
    read -r l t r bt <<<"$b"
    clear_log
    adb shell input tap $(((l + r) / 2)) $(((t + bt) / 2)) </dev/null
    wait_log '^SHOWN$' 10; check $? "process killed: a new process comes up with the frame after the pick"
    newpid=$(pid_of)
    [ -n "$newpid" ] && [ "$newpid" != "$old" ]; check $? "process killed: it is a new process ($old -> $newpid)"
    sleep 1
    logs | grep -E '^OPENED |^OPEN -> ' >/dev/null
    [ $? -ne 0 ]; check $? "process killed: the result is dropped (no open_file is waiting in the new process)"
    wait_focus "$pkg" 5; check $? "process killed: the app's window has the focus"
    no_crash "process killed" "$newpid"
  else
    check 1 "process killed: the picker lists notes.txt"
  fi
fi
adb shell am force-stop "$pkg" </dev/null
# The provider's process (started by the reset broadcast and the picker).
adb shell am force-stop org.neui.tests.peer </dev/null
exit $failed
