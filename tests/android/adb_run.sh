#!/bin/bash
# Runs a command-line executable built for Android on a device or emulator and
# hands back its exit status (plans/android-host.md). It is the ctest emulator
# of an Android build (CMAKE_CROSSCOMPILING_EMULATOR, set in the top-level
# CMakeLists.txt), so `ctest` on an Android build directory runs the tests on
# the attached device, as the web build runs them under node.
#
#   tests/android/adb_run.sh <host path of the executable> [args...]
#
# ANDROID_SERIAL picks the device when several are attached (adb reads it
# itself). The binary is pushed under a name of its own, so tests that ctest
# runs in parallel do not overwrite each other, and removed afterwards.
#
# Exit status: the executable's; 127 when it could not be run at all (no adb,
# no such file, no device, push failed); 255 when it ran but its status never
# came back (the connection dropped); 130 when ended by INT or TERM.
#
# Limits - what a signal does and does not clean up:
#   - INT / TERM: the local adb is stopped, the remote processes whose command
#     line contains the pushed path (that is, the test itself) are stopped with
#     `pkill -f`, and the pushed binary and the local temp directory are removed.
#     Processes the test forked under another name are NOT stopped and can keep
#     running on the device; there is no process-group killing.
#   - KILL (which is what ctest's own timeout sends) cannot be trapped: it leaves
#     both the pushed binary in /data/local/tmp on the device and the local temp
#     directory (the status file) behind, and does not stop the remote test.

set -euo pipefail

if [ $# -lt 1 ]; then
  echo "usage: ${0##*/} <executable> [args...]" >&2
  exit 127
fi

exe=$1
shift

[ -f "$exe" ] || { echo "${0##*/}: no such file: $exe" >&2; exit 127; }
command -v adb >/dev/null \
  || { echo "${0##*/}: adb is not on PATH (install the Android SDK platform-tools)" >&2; exit 127; }

remote_dir=/data/local/tmp
remote="$remote_dir/neui_ctest_$$_${exe##*/}"

# Always remove the pushed binary - also when this script is ended with INT or
# TERM, in which case the local adb and the remote process are stopped too, or
# they would keep running after the test is reported failed (see the limits at
# the top: KILL, and children under another name). adb reads /dev/null, so it
# never swallows ctest's stdin.
adb_pid=     # the background `adb shell` and its output filter, once started
filter_pid=
workdir=
cleanup() {
  adb shell "rm -f '$remote'" </dev/null >/dev/null 2>&1 || true
  [ -z "$workdir" ] || rm -rf "$workdir"
}
interrupted() {
  # The local adb first, so no local process is orphaned; then the test on the
  # device, which closing the connection does not reliably stop.
  [ -z "$adb_pid" ]    || kill "$adb_pid"    2>/dev/null || true
  [ -z "$filter_pid" ] || kill "$filter_pid" 2>/dev/null || true
  adb shell "pkill -f '$remote'" </dev/null >/dev/null 2>&1 || true
  exit 130   # the EXIT trap runs cleanup
}
trap cleanup EXIT
trap interrupted INT TERM

if ! push_log=$(adb push "$exe" "$remote" </dev/null 2>&1); then
  echo "$push_log" >&2
  echo "${0##*/}: pushing $exe failed (is a device or emulator attached? 'adb devices')" >&2
  exit 127
fi

# The remote command as one string: adb joins separate arguments with plain
# spaces, so each one is single-quoted here for the device's shell.
sq="'"
sq_escaped="'\\''"
quote() { printf "'%s'" "${1//$sq/$sq_escaped}"; }
cmd="chmod 755 $(quote "$remote") && cd $remote_dir && $(quote "$remote")"
for a in "$@"; do
  cmd="$cmd $(quote "$a")"
done

# Modern adb forwards the remote exit status, older ones always return 0, so
# the status is also echoed as a sentinel and parsed back out of the stream.
# The sentinel can follow output that has no trailing newline, hence the match
# anywhere in a line. awk flushes each line, so a long test streams.
sentinel=__NEUI_ADB_EXIT__
workdir=$(mktemp -d "${TMPDIR:-/tmp}/neui_adb_run.XXXXXX")
statusfile=$workdir/status
fifo=$workdir/output
mkfifo "$fifo"
: >"$statusfile"

# Both run in the background, so that a signal is handled at once (bash runs a
# trap only when its foreground command has ended, which for a hung test is
# never) - and as two jobs joined by a FIFO instead of one pipeline, so that
# each has a pid of its own for `interrupted` to kill. adb's end of the FIFO
# closing is the filter's end of input.
adb shell "$cmd; echo ${sentinel}\$?" </dev/null >"$fifo" 2>&1 &
adb_pid=$!
awk -v tag="$sentinel" -v out="$statusfile" '
      { sub(/\r$/, "") }
      (i = index($0, tag)) > 0 {
        if (i > 1) { print substr($0, 1, i - 1); fflush() }
        print substr($0, i + length(tag)) > out
        close(out)
        next
      }
      { print; fflush() }' <"$fifo" &
filter_pid=$!
wait "$adb_pid" || true
wait "$filter_pid" || true   # every line of output is out before the status is read

status=$(tr -dc '0-9' <"$statusfile")
if [ -n "$status" ]; then
  exit "$status"
fi

echo "${0##*/}: no exit status came back from the device (connection lost?)" >&2
exit 255
