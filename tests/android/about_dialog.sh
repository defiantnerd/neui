#!/bin/bash
# neui_example's About dialog on Android (plans/android-host.md, Stage 4):
# Help > About opens a modal DIALOG - an android.app.Dialog window of its own,
# which the window manager is asked about (`dumpsys window`: that a window
# titled "About" exists, dims what is behind it and has the focus) - its OK
# button closes it from its own CLICK handler, it opens again, Back closes it
# (a close request the example allows: the window goes, the widgets stay until
# About is opened again, which destroys them), and it opens a third time. The
# app is alive afterwards, with no fatal signal and no leaked window.
#
#   tests/android/about_dialog.sh <neui_example.apk>
#
# Installs the APK (stays installed); clears logcat. Exit status: 0 on pass, 1
# on a failure, 127 when it could not run.

set -uo pipefail
if [ $# -lt 1 ]; then
  echo "usage: ${0##*/} <neui_example.apk>" >&2
  exit 127
fi
apk=$1
pkg=org.neui.examples.neui_example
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
windows() { adb shell dumpsys window windows </dev/null 2>/dev/null | tr -d '\r'; }
# The frame of the window titled $1 as "l t r b" (px), empty when it has none.
# (`frame=[...]`, `mFrame=[...]` on Android 10.)
window_frame() {
  windows | awk -v t=" $1}:" '
    /^  Window #/ { inwin = (substr($0, length($0) - length(t) + 1) == t) }
    inwin && / (mF|f)rame=\[/ {
      s = $0; sub(/.* (mF|f)rame=\[/, "", s); gsub(/\]\[/, ",", s); sub(/\].*/, "", s)
      split(s, v, ","); print v[1], v[2], v[3], v[4]; exit
    }'
}
window_block() {
  windows | awk -v t=" $1}:" '
    /^  Window #/ { inwin = (substr($0, length($0) - length(t) + 1) == t) }
    inwin { print }'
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
wait_frame() {   # title, seconds; prints the frame
  local i=0 fr=""
  while [ "$i" -lt $(($2 * 10)) ]; do
    fr=$(window_frame "$1"); [ -n "$fr" ] && { echo "$fr"; return 0; }
    sleep 0.1; i=$((i + 1))
  done
  return 1
}
stable_frame() {   # title; prints the frame once two reads 0.3 s apart agree (max 3 s)
  local i=0 a b
  a=$(window_frame "$1")
  while [ "$i" -lt 10 ]; do
    sleep 0.3
    b=$(window_frame "$1")
    [ "$a" = "$b" ] && { echo "$b"; return 0; }
    a=$b; i=$((i + 1))
  done
  echo "$b"
  return 1
}
wait_gone() {   # title, seconds
  local i=0
  while [ "$i" -lt $(($2 * 10)) ]; do
    [ -z "$(window_frame "$1")" ] && return 0
    sleep 0.1; i=$((i + 1))
  done
  return 1
}

failed=0
check() { if [ "$1" = 0 ]; then echo "ok:   $2"; else echo "FAIL: $2"; failed=1; fi; }

dens=$(adb shell wm density </dev/null | tr -d '\r' | awk -F': ' '{v=$2} END {print v}')
scale=$(awk -v d="$dens" 'BEGIN {printf "%.4f", d / 160}')
px() { awk -v v="$1" -v s="$scale" 'BEGIN {printf "%d", v * s + 0.5}'; }
# The example's status-bar inset in dp (the band is below it).
top=$(adb shell dumpsys window </dev/null 2>/dev/null | tr -d '\r' \
      | sed -n 's/.*statusBars.*frame=\[[0-9]*,[0-9]*\]\[[0-9]*,\([0-9]*\)\].*/\1/p' | head -n 1)
[ -n "$top" ] || top=$(px 24)

open_about() {   # Help in the band, then About in its dropdown
  adb shell input tap "$(px 105)" $((top + $(px 12))) </dev/null
  sleep 0.6
  adb shell input tap "$(px 110)" $((top + $(px 39))) </dev/null
}

adb shell am force-stop "$pkg" </dev/null
clear_log
adb shell am start -n "$comp" </dev/null >/dev/null
sleep 4
pid=$(pid_of)
[ -n "$pid" ]; check $? "neui_example is running"

for round in 1 2; do
  open_about
  fr=$(wait_frame About 5); check $? "round $round: Help > About opens a window titled 'About' ($fr)"
  [ -n "$fr" ] || break
  window_block About | grep -q DIM_BEHIND; check $? "round $round: the About window dims what is behind it (modal)"
  wait_focus About 3; check $? "round $round: the About window has the focus"
  w=$(( $(echo "$fr" | awk '{print $3 - $1}') ))
  [ "$w" -eq "$(px 336)" ]; check $? "round $round: it is 336 dp wide ($w px)"
  # The window manager can report the window before it reached its place
  # (seen once: a frame 410 px above the centred one): tap where it settles.
  fr=$(stable_frame About)
  read -r l t _ _ <<<"$fr"
  # OK: (116, 64) 80 x 28 in the dialog (no menubar: the client is the window).
  adb shell input tap $((l + $(px 156))) $((t + $(px 78))) </dev/null
  wait_gone About 5; check $? "round $round: OK closes it (its own CLICK handler destroys it)"
  sleep 0.5
done

open_about
fr=$(wait_frame About 5); check $? "Back: About is open again"
wait_focus About 3
sleep 0.5
adb shell input keyevent KEYCODE_BACK </dev/null
wait_gone About 5; check $? "Back closes the About dialog"
sleep 0.5
[ -n "$(window_frame "$pkg/org.neui.NeuiActivity")" ]; check $? "Back closed the dialog, not the app"
open_about
fr=$(wait_frame About 5); check $? "About opens again after a Back close (the left-over widgets are destroyed)"
wait_focus About 3
sleep 0.5
if [ -n "$fr" ]; then
  fr=$(stable_frame About)
  read -r l t _ _ <<<"$fr"
  adb shell input tap $((l + $(px 156))) $((t + $(px 78))) </dev/null
  wait_gone About 5; check $? "and its OK closes it"
fi
[ "$(pid_of)" = "$pid" ]; check $? "the same process ($pid) is still running"
adb logcat -d ${since:+-t "$since"} </dev/null 2>/dev/null | tr -d '\r' | grep -E "Fatal signal|>>> $pkg <<<|has leaked window" >/dev/null
[ $? -ne 0 ]; check $? "no fatal signal, no leaked window"
adb shell am force-stop "$pkg" </dev/null
exit $failed
