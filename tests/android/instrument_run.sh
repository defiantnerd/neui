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
# user_rotation, font_scale, the night mode and the display-cutout emulation
# overlay - are snapshotted here and put back on every exit, also when the
# runner crashed or this script is interrupted (the harnesses restore them
# themselves too, but an in-process `finally` does not survive a native crash).
# A ctest timeout ends this script with SIGKILL, which no trap survives. The platform harness (AndroidSmoke) clears logcat.

set -uo pipefail

if [ $# -lt 2 ]; then
  echo "usage: ${0##*/} <package>/<runner class> <apk>... [-- -e key value ...]" >&2
  exit 127
fi
runner=$1
shift
apks=()
while [ $# -gt 0 ] && [ "$1" != "--" ]; do
  apks+=("$1")
  shift
done
[ $# -gt 0 ] && shift   # the --
if [ ${#apks[@]} -eq 0 ]; then   # (bash 3.2 calls "${apks[@]}" of an empty array unbound)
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
accel=$(setting accelerometer_rotation)
user=$(setting user_rotation)
font=$(setting font_scale)
# "Night mode: no" -> no (yes / auto / custom ...).
night=$(adb shell cmd uimode night </dev/null 2>/dev/null | tr -d '\r' | sed -n 's/.*: *//p')
# The display-cutout emulation overlay that is on, if any.
enabled_cutout() {
  adb shell cmd overlay list </dev/null 2>/dev/null | tr -d '\r' \
    | sed -n 's/^ *\[x\] *\(.*display\.cutout\.emulation.*\)$/\1/p' | head -n 1
}
cutout=$(enabled_cutout)
restore() {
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
  return 0
}
trap restore EXIT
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
