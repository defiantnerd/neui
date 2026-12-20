#!/bin/bash
# Installs what the Android build of neui needs on a Mac (plans/android-host.md):
# a JDK, Google's Android CLI, and through it the SDK platform, build-tools,
# NDK, emulator and one emulator system image.
#
#   tests/android/setup_toolchain_macos.sh
#
# Needs Homebrew. Run it in a terminal: the JDK install asks for your
# password, and the Android CLI may ask you to accept Google's SDK licences.
# Safe to run again; installed parts are skipped or updated.
#
# Each package is the newest stable one the Android CLI offers. To pin one,
# set it before running, in the CLI's own package syntax:
#   NEUI_ANDROID_NDK=ndk/<version>
#   NEUI_ANDROID_BUILD_TOOLS=build-tools/<version>
#   NEUI_ANDROID_SYSTEM_IMAGE=system-images/android-<api>/google_apis/<abi>
#   NEUI_ANDROID_PLATFORM=platforms/android-<api>
# NEUI_ANDROID_NO_EMULATOR=1 skips the emulator, its system image and the
# virtual device (several GB).

set -euo pipefail

say()  { printf '\n== %s\n' "$*"; }
fail() { printf '\nerror: %s\n' "$*" >&2; exit 1; }

[ "$(uname -s)" = "Darwin" ] || fail "this script is for macOS."
command -v brew >/dev/null || fail "Homebrew is required (https://brew.sh)."

case "$(uname -m)" in
  arm64)  abi="arm64-v8a" ;;
  x86_64) abi="x86_64" ;;
  *)      fail "unknown machine type $(uname -m)." ;;
esac

# --- JDK (javac for the Java glue; d8 and apksigner run on it) -------------
if /usr/libexec/java_home >/dev/null 2>&1; then
  say "JDK present: $(/usr/libexec/java_home)"
else
  say "Installing a JDK (Temurin 21)"
  brew install --cask temurin@21
fi

# --- Android CLI -----------------------------------------------------------
if command -v android >/dev/null; then
  say "Android CLI present: $(command -v android)"
else
  say "Installing the Android CLI"
  brew tap android/tap
  brew install android-cli
  command -v android >/dev/null || fail "'android' is not on PATH after the install."
fi
android update || true

# --- Pick packages -----------------------------------------------------------
# The newest stable package whose path matches a pattern. The CLI's listing
# format is not relied on: any whole token of the right shape counts (whole,
# so that the release candidate build-tools/38.0.0-rc1 is not read as 38.0.0).
# Prints nothing - and still succeeds - when the CLI fails or nothing matches:
# under `set -e -o pipefail` a failing grep (exit 1 on no match) would end the
# script silently in the command substitution, before the callers' own
# "no NDK found" messages.
newest() {  # newest <glob for the CLI> <regex for the package path>
  { android sdk list --all "$1" 2>/dev/null || true; } | tr -s '[:space:]' '\n' |
    { grep -xE "$2" || true; } | sort -uV | tail -1
}

ndk="${NEUI_ANDROID_NDK:-$(newest 'ndk/*' 'ndk/[0-9]+(\.[0-9]+)+')}"
build_tools="${NEUI_ANDROID_BUILD_TOOLS:-$(newest 'build-tools/*' 'build-tools/[0-9]+(\.[0-9]+)+')}"
[ -n "$ndk" ]         || fail "no NDK found in 'android sdk list --all \"ndk/*\"'; set NEUI_ANDROID_NDK."
[ -n "$build_tools" ] || fail "no build-tools found; set NEUI_ANDROID_BUILD_TOOLS."

packages=(platform-tools "$build_tools" "$ndk")

if [ -z "${NEUI_ANDROID_NO_EMULATOR:-}" ]; then
  # The platform follows the system image, so the emulator runs the API level
  # the examples are compiled against.
  image="${NEUI_ANDROID_SYSTEM_IMAGE:-$(newest 'system-images/*' \
    "system-images/android-[0-9]+/google_apis/$abi")}"
  [ -n "$image" ] || fail "no google_apis $abi system image found; set NEUI_ANDROID_SYSTEM_IMAGE."
  api="$(printf '%s' "$image" | sed -E 's|system-images/android-([0-9]+)/.*|\1|')"
  platform="${NEUI_ANDROID_PLATFORM:-platforms/android-$api}"
  packages+=(emulator "$platform" "$image")
else
  platform="${NEUI_ANDROID_PLATFORM:-$(newest 'platforms/*' 'platforms/android-[0-9]+')}"
  [ -n "$platform" ] || fail "no platform found; set NEUI_ANDROID_PLATFORM."
  packages+=("$platform")
fi

say "Installing: ${packages[*]}"
android sdk install "${packages[@]}"

# --- Virtual device ----------------------------------------------------------
if [ -z "${NEUI_ANDROID_NO_EMULATOR:-}" ]; then
  # The listing goes into a variable first: `android ... | grep -q` under pipefail
  # can fail on a SIGPIPE to the writer when grep -q exits early, and a failing
  # listing (no device yet) is no reason to stop.
  devices="$(android emulator list 2>/dev/null || true)"
  case "$devices" in
    *medium_phone*)
      say "Virtual device medium_phone present" ;;
    *)
      say "Creating the virtual device medium_phone"
      android emulator create medium_phone ;;
  esac
fi

# --- Report ------------------------------------------------------------------
say "Done"
android info || true
cat <<EOF

Installed: ${packages[*]}

The SDK location is the "sdk:" line of the 'android info' output above. If
ANDROID_HOME is already set, the Android CLI installs there; make sure it is
the directory you mean. The neui build reads two environment variables; add
them to your shell profile:

  export ANDROID_HOME=<sdk location>
  export ANDROID_NDK_HOME=\$ANDROID_HOME/$ndk
  export PATH=\$PATH:\$ANDROID_HOME/platform-tools

Start the emulator with:   android emulator start medium_phone
Then check the device:     adb devices
EOF
