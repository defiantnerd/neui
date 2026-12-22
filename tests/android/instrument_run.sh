#!/bin/bash
# Installs APKs on a device or emulator and runs an Instrumentation in them,
# handing back PASS / FAIL as the exit status (plans/android-host.md). ctest
# runs the Android test APKs this way (tests/CMakeLists.txt): the HWUI backend
# smoke test and the platform harness.
#
#   tests/android/instrument_run.sh <package>/<runner class> <apk>... [-- -e key value ...]
#
# Every APK is installed (replacing an older one); `am instrument -w -r` runs
# the runner; its report (the "stream" result) and the result code are passed
# through. ANDROID_SERIAL picks
# the device when several are attached.
#
# Exit status: 0 when the instrumentation finished with RESULT_OK (-1); 1 when
# it reported a failure, crashed or did not finish; 127 when it could not be
# run at all (no adb, no device, an install failed).
#
# What it leaves behind on the device: the APKs stay installed (nothing is
# uninstalled, except an installed copy signed with another key, which is
# replaced - see below). The settings a harness changes - accelerometer_rotation,
# user_rotation, font_scale, the display density, the night mode, the display-cutout emulation
# overlay, the input method (the text harness selects a scripted one) and the
# full-screen notice's remembered "Got it" (immersive_mode_confirmations), and
# the Stage 7 peer app's SYSTEM_ALERT_WINDOW app-op (its overlay is removed) -
# are snapshotted here and put back on every exit, also when the
# runner crashed or this script is interrupted (the harnesses restore them
# themselves too, but an in-process `finally` does not survive a native crash).
# A ctest timeout ends this script with SIGKILL, which no trap survives. So
# the snapshot is also kept in a file on this machine for as long as a run is
# in flight: ~/.cache/neui-instrument-run/<device serial>.state (a directory
# only this user can read; the file is sourced only when this user owns it),
# with the pid of the run. The next run (or `instrument_run.sh --restore`)
# finds a killed run's file and puts its settings back before taking its own
# snapshot. A file whose run is still alive means a second run on the same
# device: refused (the runs would fight over the device's settings). A stale
# file is restored whenever the next run starts - also over settings changed
# deliberately since the killed run; `instrument_run.sh --forget` drops it
# without restoring. (On a throwaway CI emulator a leftover does not matter.)
# The platform harness (AndroidSmoke) clears logcat.

set -uo pipefail

restore_only=0
forget=0
if [ "${1:-}" = "--restore" ]; then
  restore_only=1
  shift
elif [ "${1:-}" = "--forget" ]; then
  restore_only=1
  forget=1
  shift
elif [ $# -lt 2 ]; then
  echo "usage: ${0##*/} <package>/<runner class> <apk>... [-- -e key value ...]" >&2
  echo "       ${0##*/} --restore   (put back what a killed run left changed)" >&2
  echo "       ${0##*/} --forget    (drop a killed run's snapshot without restoring)" >&2
  exit 127
fi
runner=${1:-}
[ $# -gt 0 ] && shift
apks=()
while [ $# -gt 0 ] && [ "$1" != "--" ]; do
  apks+=("$1")
  shift
done
[ $# -gt 0 ] && shift   # the --
if [ $restore_only = 0 ] && [ ${#apks[@]} -eq 0 ]; then   # (bash 3.2 calls "${apks[@]}" of an empty array unbound)
  echo "usage: ${0##*/} <package>/<runner class> <apk>... [-- -e key value ...]" >&2
  exit 127
fi
command -v adb >/dev/null \
  || { echo "${0##*/}: adb is not on PATH (install the Android SDK platform-tools)" >&2; exit 127; }

setting() { adb shell settings get system "$1" </dev/null 2>/dev/null | tr -d '\r'; }
if ! adb get-state </dev/null >/dev/null 2>&1; then
  echo "${0##*/}: no device or emulator attached ('adb devices')" >&2
  exit 127
fi
# Helpers (device queries).
enabled_cutout() {
  adb shell cmd overlay list </dev/null 2>/dev/null | tr -d '\r' \
    | sed -n 's/^ *\[x\] *\(.*display\.cutout\.emulation.*\)$/\1/p' | head -n 1
}
secure() { adb shell settings get secure "$1" </dev/null 2>/dev/null | tr -d '\r'; }
# $1 single-quoted for the device's shell.
quote_dev() { local q="'" e="'\\''"; printf "'%s'" "${1//$q/$e}"; }
peer_op() {
  adb shell appops get "$peer" SYSTEM_ALERT_WINDOW </dev/null 2>/dev/null | tr -d '\r' \
    | sed -n 's/^SYSTEM_ALERT_WINDOW: *\([a-z_]*\).*/\1/p' | head -n 1
}
density_override() {
  adb shell wm density </dev/null 2>/dev/null | tr -d '\r' | sed -n 's/^Override density: *//p'
}
peer=org.neui.tests.peer
test_ime=org.neui.tests.text_harness/org.neui.test.ScriptIme
# The settings a harness may change, as they are now.
snapshot() {
  accel=$(setting accelerometer_rotation)
  user=$(setting user_rotation)
  font=$(setting font_scale)
  # "Night mode: no" -> no (yes / auto / custom ...).
  night=$(adb shell cmd uimode night </dev/null 2>/dev/null | tr -d '\r' | sed -n 's/.*: *//p')
  # The display-cutout emulation overlay that is on, if any.
  cutout=$(enabled_cutout)
  # A text-harness run that was killed (SIGKILL: no trap) leaves its scripted
  # input method selected: put the system's own back first, so that is what
  # gets snapshotted and restored.
  if [ "$(secure default_input_method)" = "$test_ime" ]; then
    # Only the test IME goes: disable it and select the first method left
    # enabled (`ime reset` would reset the whole enabled set).
    adb shell ime disable "$test_ime" </dev/null >/dev/null 2>&1
    first=$(secure enabled_input_methods | cut -d: -f1 | cut -d';' -f1)
    echo "${0##*/}: the scripted test IME was left selected; selecting ${first:-nothing}" >&2
    [ -n "$first" ] && [ "$first" != null ] && adb shell ime set "$first" </dev/null >/dev/null 2>&1
  fi
  ime_default=$(secure default_input_method)
  ime_enabled=$(secure enabled_input_methods)
  # The system's one-time full-screen notice remembers "Got it" per app here
  # (the Stage 7 harness hides the system bars and presses it).
  immersive=$(secure immersive_mode_confirmations)
  # The Stage 7 harness lets its peer app draw an overlay (appops) and puts it
  # back; a crash would leave the grant - and the overlay window - behind.
  peer_mode=$(peer_op)
  # The display density override, if any ("Override density: N"; none = the
  # physical one). The repaint harness changes it.
  density=$(density_override)
}
restore() {
  local d
  d=$(density_override)
  if [ "$d" != "$density" ]; then
    if [ -n "$density" ]; then
      adb shell wm density "$density" </dev/null >/dev/null 2>&1
    else
      adb shell wm density reset </dev/null >/dev/null 2>&1
    fi
  fi
  [ -n "$accel" ] && [ "$accel" != null ] \
    && adb shell settings put system accelerometer_rotation "$accel" </dev/null >/dev/null 2>&1
  [ -n "$user" ] && [ "$user" != null ] \
    && adb shell settings put system user_rotation "$user" </dev/null >/dev/null 2>&1
  # Font scale and night mode only when a harness left them changed (a
  # write is a configuration change for every running app).
  if [ "$(setting font_scale)" != "$font" ]; then
    if [ -n "$font" ] && [ "$font" != null ]; then
      adb shell settings put system font_scale "$font" </dev/null >/dev/null 2>&1
    else
      adb shell settings delete system font_scale </dev/null >/dev/null 2>&1
    fi
  fi
  local now
  now=$(adb shell cmd uimode night </dev/null 2>/dev/null | tr -d '\r' | sed -n 's/.*: *//p')
  [ -n "$night" ] && [ "$now" != "$night" ] \
    && adb shell cmd uimode night "$night" </dev/null >/dev/null 2>&1
  now=$(enabled_cutout)
  if [ "$now" != "$cutout" ]; then
    [ -n "$now" ] && adb shell cmd overlay disable "$now" </dev/null >/dev/null 2>&1
    [ -n "$cutout" ] && adb shell cmd overlay enable "$cutout" </dev/null >/dev/null 2>&1
    # No wait here: whether the change has reached the app windows can only
    # be seen from inside an app (InputHarness waits on its client's insets);
    # this is the fallback for a harness that crashed before doing that.
  fi
  if [ -n "$ime_default" ] && [ "$ime_default" != null ] && [ "$(secure default_input_method)" != "$ime_default" ]; then
    adb shell ime set "$ime_default" </dev/null >/dev/null 2>&1
  fi
  if [ "$(secure immersive_mode_confirmations)" != "$immersive" ]; then
    if [ -n "$immersive" ] && [ "$immersive" != null ]; then
      adb shell "settings put secure immersive_mode_confirmations $(quote_dev "$immersive")" </dev/null >/dev/null 2>&1
    else
      adb shell settings delete secure immersive_mode_confirmations </dev/null >/dev/null 2>&1
    fi
  fi
  local pm
  pm=$(peer_op)
  if [ -n "$pm" ] && [ "$pm" != "${peer_mode:-default}" ]; then
    adb shell appops set "$peer" SYSTEM_ALERT_WINDOW "${peer_mode:-default}" </dev/null >/dev/null 2>&1
  fi
  # Its overlay window (and its provider's process) go with it.
  adb shell pm path "$peer" </dev/null 2>/dev/null | grep -q package: \
    && adb shell am force-stop "$peer" </dev/null >/dev/null 2>&1
  if [ -n "$ime_enabled" ] && [ "$ime_enabled" != null ] && [ "$(secure enabled_input_methods)" != "$ime_enabled" ]; then
    # One quoted word for the device's shell: the list holds ';' (subtypes).
    adb shell "settings put secure enabled_input_methods $(quote_dev "$ime_enabled")" </dev/null >/dev/null 2>&1
  fi
  return 0
}
serial=$(adb get-serialno </dev/null 2>/dev/null | tr -d '\r' | tr -cd 'A-Za-z0-9._-')
state_dir="${HOME:-/nonexistent}/.cache/neui-instrument-run"
mkdir -p "$state_dir" 2>/dev/null && chmod 700 "$state_dir" 2>/dev/null
state_file="$state_dir/${serial:-device}.state"
if [ -f "$state_file" ]; then
  if [ ! -O "$state_file" ]; then
    echo "${0##*/}: $state_file is not this user's; not reading it" >&2
    exit 127
  fi
  other=$(sed -n 's/^state_pid=\([0-9]*\)$/\1/p' "$state_file" | head -n 1)
  # --forget skips this: a pid can be reused by an unrelated process.
  if [ $forget != 1 ] && [ -n "$other" ] && [ "$other" != $$ ] && kill -0 "$other" 2>/dev/null; then
    echo "${0##*/}: another run (pid $other) is using this device; not starting a second one" >&2
    exit 127
  fi
  if [ $forget = 1 ]; then
    echo "${0##*/}: dropping a killed run's snapshot without restoring it" >&2
  else
    echo "${0##*/}: a run before this one was killed; putting back the settings it found" >&2
    ( set +u; . "$state_file"; restore )
  fi
  rm -f "$state_file"
fi
[ $restore_only = 1 ] && exit 0
snapshot
( umask 077
  { declare -p accel user font night cutout ime_default ime_enabled immersive peer_mode density
    echo "state_pid=$$"; } 2>/dev/null > "$state_file" )
trap 'restore; rm -f "$state_file"' EXIT
trap 'exit 130' INT TERM

for apk in "${apks[@]}"; do
  [ -f "$apk" ] || { echo "${0##*/}: no such file: $apk" >&2; exit 127; }
  if ! log=$(adb install -r "$apk" </dev/null 2>&1); then
    # An installed copy signed with another key (another build directory's
    # debug key) refuses the update: replace it. Keyed on the error code; the
    # package comes from whichever wording this release uses ("Existing
    # package X signatures do not match ..." / "Package X signatures do not
    # match previously installed version ...").
    pkg=""
    if printf '%s\n' "$log" | grep -q 'INSTALL_FAILED_UPDATE_INCOMPATIBLE'; then
      pkg=$(printf '%s\n' "$log" | sed -n 's/.*[Pp]ackage \([A-Za-z0-9_.]*\) signatures.*/\1/p' | head -n 1)
      [ -n "$pkg" ] || echo "${0##*/}: an incompatible copy is installed, but its package name is not in the message" >&2
    fi
    if [ -n "$pkg" ]; then
      echo "${0##*/}: $pkg is installed with another signing key; uninstalling it" >&2
      adb uninstall "$pkg" </dev/null >/dev/null 2>&1
      log=$(adb install -r "$apk" </dev/null 2>&1) && continue
    fi
    echo "$log" >&2
    echo "${0##*/}: installing $apk failed (the reason is above)" >&2
    exit 127
  fi
done

# The extra arguments as one remote command line, each single-quoted for the
# device's shell (adb joins its arguments with plain spaces).
sq="'"
sq_escaped="'\\''"
quote() { printf "'%s'" "${1//$sq/$sq_escaped}"; }
cmd="am instrument -w -r"
for a in "$@"; do
  cmd="$cmd $(quote "$a")"
done
cmd="$cmd $(quote "$runner")"

out=$(adb shell "$cmd" </dev/null 2>&1 | tr -d '\r')
printf '%s\n' "$out"
if printf '%s\n' "$out" | grep -q '^INSTRUMENTATION_CODE: -1$'; then
  exit 0
fi
echo "${0##*/}: $runner did not pass" >&2
exit 1
