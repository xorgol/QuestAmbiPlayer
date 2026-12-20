#!/usr/bin/env bash
# Install QuestAmbiPlayer on a connected Meta Quest headset via ADB.
#
# Usage: ./install_app.sh [--serial <SERIAL>] [--apk <PATH>]
set -euo pipefail

# Constants
readonly DEFAULT_DEVICE_DIR="/sdcard/Movies/AmbiPlayer"
readonly RELEASES_URL="https://github.com/xorgol/QuestAmbiPlayer/releases"
readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly DEFAULT_APK_PATH="${SCRIPT_DIR}/AmbiPlayer.apk"
readonly FALLBACK_APK_PATH="${SCRIPT_DIR}/app/build/outputs/apk/debug/app-debug.apk"

# Resolve ADB executable across standard locations
find_adb() {
  if command -v adb >/dev/null 2>&1; then
    command -v adb
    return 0
  fi

  local candidate
  local -a candidates=(
    "${ANDROID_HOME:-}/platform-tools/adb"
    "${ANDROID_SDK_ROOT:-}/platform-tools/adb"
    "${HOME}/Library/Android/sdk/platform-tools/adb"
    "/opt/homebrew/bin/adb"
    "/usr/local/bin/adb"
    "/usr/bin/adb"
  )

  for candidate in "${candidates[@]}"; do
    if [[ -n "$candidate" && -x "$candidate" ]]; then
      echo "$candidate"
      return 0
    fi
  done

  return 1
}

# Parse command line options
serial=""
apk_path=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --serial|-s)
      serial="$2"
      shift 2
      ;;
    --apk|-a)
      apk_path="$2"
      shift 2
      ;;
    --help|-h)
      echo "Usage: $0 [--serial <SERIAL>] [--apk <PATH>]"
      echo ""
      echo "Options:"
      echo "  -s, --serial <SERIAL>   Target specific ADB device serial"
      echo "  -a, --apk <PATH>        Path to custom APK file"
      echo "  -h, --help              Show this help message"
      exit 0
      ;;
    *)
      echo "Error: Unknown option $1" >&2
      echo "Run '$0 --help' for usage." >&2
      exit 2
      ;;
  esac
done

# Step 1: Locate ADB
ADB_BIN="$(find_adb || true)"
if [[ -z "$ADB_BIN" ]]; then
  echo "Error: 'adb' (Android Debug Bridge) was not found on your system." >&2
  echo "" >&2
  echo "Please install Android Platform Tools:" >&2
  echo "  macOS (Homebrew): brew install android-platform-tools" >&2
  echo "  Ubuntu / Debian:  sudo apt-get install adb" >&2
  echo "  Windows / Manual: https://developer.android.com/tools/releases/platform-tools" >&2
  exit 1
fi

# Step 2: Locate APK
if [[ -z "$apk_path" ]]; then
  if [[ -f "$DEFAULT_APK_PATH" ]]; then
    apk_path="$DEFAULT_APK_PATH"
  elif [[ -f "$FALLBACK_APK_PATH" ]]; then
    apk_path="$FALLBACK_APK_PATH"
  else
    echo "Error: AmbiPlayer APK not found at:" >&2
    echo "  - $DEFAULT_APK_PATH" >&2
    echo "  - $FALLBACK_APK_PATH" >&2
    echo "" >&2
    echo "Either:" >&2
    echo "  1. Download AmbiPlayer.apk from ${RELEASES_URL} into ${SCRIPT_DIR}/" >&2
    echo "  2. Build from source: ./setup_deps.sh && ./gradlew assembleDebug" >&2
    echo "  3. Pass a custom path via: --apk <path>" >&2
    exit 1
  fi
fi

if [[ ! -f "$apk_path" ]]; then
  echo "Error: Specified APK file does not exist: $apk_path" >&2
  exit 1
fi

# Step 3: Build ADB command line with optional serial
ADB_CMD=("$ADB_BIN")
if [[ -n "$serial" ]]; then
  ADB_CMD+=(-s "$serial")
fi

# Step 4: Verify device connection
echo "Checking for connected Meta Quest device..."
devices_output="$("${ADB_CMD[@]}" devices | sed '1d' | grep -v '^[[:space:]]*$' || true)"

if [[ -z "$devices_output" ]]; then
  echo "" >&2
  echo "Error: No Android / Quest device detected." >&2
  echo "" >&2
  echo "Troubleshooting steps:" >&2
  echo "  1. Connect your Meta Quest headset to this computer via a USB-C data cable." >&2
  echo "  2. Ensure Developer Mode is enabled on your headset:" >&2
  echo "     - Open Meta Horizon mobile app on your phone." >&2
  echo "     - Go to Settings -> Devices -> Headset Settings -> Developer Mode -> Turn ON." >&2
  echo "  3. Put on the headset and click 'Always allow from this computer' on the USB prompt." >&2
  echo "  4. Run '${ADB_BIN} devices' to verify the device is listed as 'device'." >&2
  exit 1
fi

if echo "$devices_output" | grep -q "unauthorized"; then
  echo "" >&2
  echo "Warning: Device is unauthorized." >&2
  echo "Put on your Meta Quest headset and accept the 'Allow USB debugging' prompt." >&2
  exit 1
fi

device_count="$(echo "$devices_output" | wc -l | tr -d ' ')"
echo "Found $device_count device(s):"
echo "$devices_output"
echo ""

# Step 5: Install APK
echo "Installing $(basename "$apk_path") onto Quest..."
"${ADB_CMD[@]}" install -r "$apk_path"

# Step 6: Create media directory
echo "Creating media directory: $DEFAULT_DEVICE_DIR"
"${ADB_CMD[@]}" shell mkdir -p "$DEFAULT_DEVICE_DIR"

echo ""
echo "=========================================================="
echo " AmbiPlayer installation completed successfully!"
echo "=========================================================="
echo ""
echo "Next steps:"
echo "  1. Prepare and push 360 videos to the headset:"
echo "     ./tools/prepare_video.sh <video_or_youtube_url>"
echo ""
echo "  2. Launch E-MUSE AmbiPlayer 360 in VR:"
echo "     - Put on your headset."
echo "     - Open the App Library."
echo "     - Select 'Unknown Sources' in the top-right category dropdown."
echo "     - Launch 'E-MUSE AmbiPlayer 360'."
echo ""
