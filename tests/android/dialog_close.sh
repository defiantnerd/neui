#!/bin/bash
# Two ways the app ends while blocking UI is up (plans/android-host.md,
# Stage 4), each of which must end the process cleanly.
#
# 1. The owner of a modal DIALOG destroyed from inside the dialog's own CLICK
# handler (plans/android-host.md, Stage 4): the test-only client
# (tests/android/dialog_client.cpp) opens its modal dialog "neui-d1" and the
# dialog's "Kill owner" button destroys the main window - the only APPWINDOW -
# while the dialog's modal show is running. The nested loop must end, show
# must return, run() and main() return and the process exits, with no fatal
# signal - by touch and by mouse. The process ending is what an in-process
# Instrumentation cannot watch, hence a script. The window manager is asked
# where the dialog's window is (`dumpsys window`).
#
# 2. The app's task removed (`am stack remove`, as swiping it away in the
# recents screen does) while the client's APP_QUIT handler asks a message box
# (argv quit_box) - with nothing open, and with a message box already open.
# The last Activity finishes, nothing can show or answer a box any more:
# message_box must return 0 at once, run() and main() return, the process
# exits.
#
#   tests/android/dialog_close.sh <neui_dialog_client.apk>
#
# Installs the APK (stays installed); clears logcat. Exit status: 0 on pass, 1
# on a failure, 127 when it could not run.

set -uo pipefail
if [ $# -lt 1 ]; then
  echo "usage: ${0##*/} <neui_dialog_client.apk>" >&2
  exit 127
fi
apk=$1
pkg=org.neui.tests.dialog_client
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
# The frame of the window titled $1 as "l t r b" (px), empty when it has none.
# (`frame=[...]`, `mFrame=[...]` on Android 10.)
window_frame() {
  adb shell dumpsys window windows </dev/null 2>/dev/null | tr -d '\r' | awk -v t=" $1}:" '
    /^  Window #/ { inwin = (substr($0, length($0) - length(t) + 1) == t) }
    inwin && / (mF|f)rame=\[/ {
      s = $0; sub(/.* (mF|f)rame=\[/, "", s); gsub(/\]\[/, ",", s); sub(/\].*/, "", s)
      split(s, v, ","); print v[1], v[2], v[3], v[4]; exit
    }'
}

focused() { adb shell dumpsys window </dev/null 2>/dev/null | tr -d '\r' | awk '/mCurrentFocus=/ && !d { print; d = 1 }'; }
wait_focus() {   # title, seconds
  local i=0
  while [ "$i" -lt $(($2 * 10)) ]; do
    [[ "$(focused)" == *" $1}"* ]] && return 0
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

run_case() {   # name, source ("" = touchscreen, "mouse")
  local name=$1 src=$2
  adb shell am force-stop "$pkg" </dev/null
  clear_log
  adb shell am start -n "$comp" </dev/null >/dev/null
  if ! wait_log '^SHOWN$' 10 || ! wait_log '^CLIENT win ' 5; then
    check 1 "$name: the client showed its frame"
    return
  fi
  sleep 1
  local cy pid fr
  cy=$(logs | grep '^CLIENT win ' | tail -n 1 | awk '{print $4}')
  pid=$(pid_of)
  # "Modal" (centre 85, 32 below the client origin).
  adb shell input $src tap "$(px 85)" "$(px $((32 + cy)))" </dev/null
  wait_log '^OPEN d1' 5; check $? "$name: the modal dialog opened"
  fr=""
  for _ in $(seq 1 30); do fr=$(window_frame neui-d1); [ -n "$fr" ] && break; sleep 0.1; done
  [ -n "$fr" ]; check $? "$name: the window manager has the dialog's window ($fr)"
  [ -n "$fr" ] || return
  wait_focus neui-d1 5; check $? "$name: the dialog's window has the focus"
  # The frame as it settles: the first read can be "0 0 0 0" (the window is
  # listed before its first layout; a tap there goes to 0,0) or, as in
  # about_dialog.sh, a transient position.
  local a b i=0
  a=$(window_frame neui-d1)
  while [ "$i" -lt 15 ]; do
    sleep 0.3
    b=$(window_frame neui-d1)
    [ -n "$b" ] && [ "$b" = "$a" ] && [ "$b" != "0 0 0 0" ] && break
    a=$b; i=$((i + 1))
  done
  fr=$b
  # "Kill owner": centre (80, 86) below the dialog's client origin, which is
  # its menubar band (24 dp) below the window's top.
  local l t
  read -r l t _ _ <<<"$fr"
  adb shell input $src tap $((l + $(px 80))) $((t + $(px $((86 + 24))))) </dev/null
  wait_log '^CLOSING win from d1' 5; check $? "$name: the dialog's handler destroyed its owner"
  wait_log '^SHOWN d1 returned' 5;   check $? "$name: the dialog's modal show returned"
  wait_log '^RUN RETURNED' 5;        check $? "$name: run() returned"
  wait_log 'main\(\) returned 0' 5;  check $? "$name: main() returned 0"
  local gone=1
  for _ in $(seq 1 50); do [ -z "$(pid_of)" ] && { gone=0; break; }; sleep 0.1; done
  check $gone "$name: the process exited"
  adb logcat -d ${since:+-t "$since"} </dev/null 2>/dev/null | tr -d '\r' | grep -E "Fatal signal|>>> $pkg <<<|has leaked window" >/dev/null
  [ $? -ne 0 ]; check $? "$name: no fatal signal, no leaked window in process $pid"
}

# The task removed while the client is up; `with_box`: a message box is open
# then (the Y/N/C button, centre 65, 86).
quit_case() {   # name, with_box (0/1)
  local name=$1 with_box=$2
  adb shell am force-stop "$pkg" </dev/null
  clear_log
  adb shell am start -n "$comp" --esa neui.args quit_box </dev/null >/dev/null
  if ! wait_log '^SHOWN$' 10 || ! wait_log '^CLIENT win ' 5; then
    check 1 "$name: the client showed its frame"
    return
  fi
  sleep 1
  local cy pid tid
  cy=$(logs | grep '^CLIENT win ' | tail -n 1 | awk '{print $4}')
  pid=$(pid_of)
  if [ "$with_box" = 1 ]; then
    adb shell input tap "$(px 65)" "$(px $((86 + cy)))" </dev/null
    # The AlertDialog's window carries the Activity's title: a second window
    # of the app.
    local i=0 up=1
    while [ "$i" -lt 50 ]; do
      [ "$(adb shell dumpsys window windows </dev/null 2>/dev/null | tr -d '\r' \
           | grep -c "^  Window #.* $pkg/org.neui.NeuiActivity}:")" -ge 2 ] && { up=0; break; }
      sleep 0.1; i=$((i + 1))
    done
    check $up "$name: a message box is up (a second window of the app)"
    sleep 0.3
  fi
  tid=$(task_id)
  [ -n "$tid" ]; check $? "$name: the app's task is listed ($tid)"
  adb shell am stack remove "$(stack_id)" </dev/null >/dev/null 2>&1
  if [ "$with_box" = 1 ]; then
    wait_log '^MSGBOX 0' 5; check $? "$name: the open box returns 0"
  fi
  wait_log '^QUITBOX asking' 5;     check $? "$name: APP_QUIT's handler asks a message box"
  # Waited for, not counted once: the handler's box returns 0 right after
  # QUITBOX is logged, and a count read in between saw one line too few.
  local n=0 i=0
  while [ "$i" -lt 50 ]; do
    n=$(logs | grep -c '^MSGBOX 0')
    [ "$n" -ge $((1 + with_box)) ] && break
    sleep 0.1; i=$((i + 1))
  done
  [ "$n" -ge $((1 + with_box)) ]; check $? "$name: that box returns 0 at once ($n x MSGBOX 0)"
  wait_log '^RUN RETURNED' 5;       check $? "$name: run() returned"
  wait_log 'main\(\) returned 0' 5; check $? "$name: main() returned 0"
  local gone=1
  for _ in $(seq 1 50); do [ -z "$(pid_of)" ] && { gone=0; break; }; sleep 0.1; done
  check $gone "$name: the process exited"
  adb logcat -d ${since:+-t "$since"} </dev/null 2>/dev/null | tr -d '\r' | grep -E "Fatal signal|>>> $pkg <<<|has leaked window" >/dev/null
  [ $? -ne 0 ]; check $? "$name: no fatal signal, no leaked window in process $pid"
}

run_case "touch" ""
run_case "mouse" mouse
quit_case "task removed" 0
quit_case "task removed, box open" 1
adb shell am force-stop "$pkg" </dev/null
exit $failed
