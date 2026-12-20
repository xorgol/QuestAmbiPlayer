#!/usr/bin/env bash
# Prepare a 360 video for AmbiPlayer on Meta Quest:
#   1. Ingests local files or downloads 360 videos from YouTube with spatial audio.
#   2. Handles projection geometry (auto-converts YouTube EAC to 2:1 Equirectangular).
#   3. Extracts / converts spatial audio to an AmbiX sidecar ("<name>.ambix.wav"):
#        - AmbiX 1st, 2nd, and 3rd order (4, 9, 16 ch, +2 head-locked)
#        - FB360 / Two Big Ears TBE (8 ch, 4+4 split, 10 ch) via Farina inverse matrix
#        - 1st-order FuMa via --fuma
#   4. Pushes video and sidecar to /sdcard/Movies/AmbiPlayer on connected Quest.
set -euo pipefail

# ==============================================================================
# Constants & Enums
# ==============================================================================

readonly DEFAULT_DEVICE_DIR="/sdcard/Movies/AmbiPlayer"
readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly DEFAULT_STAGING_DIR="${SCRIPT_DIR}/staging"
readonly SIDECAR_SUFFIX=".ambix.wav"

# Audio codecs and target sample rate (Quest AAudio + Resonance Audio)
readonly CODEC_AMBIX_PASSTHROUGH="pcm_s24le"
readonly CODEC_TBE_DECODE="pcm_f32le"
readonly TARGET_AUDIO_SAMPLE_RATE=48000
readonly AMBIX_CHECK_SCRIPT="${SCRIPT_DIR}/ambix_check.py"

# Audio channel constants
readonly CHANNELS_FUMA_1ST_ORDER=4
readonly CHANNELS_TBE_SPLIT=4
readonly CHANNELS_TBE_8CH=8
readonly CHANNELS_TBE_WITH_HEADLOCKED=10
readonly CHANNELS_HEADLOCKED_STEREO=2
readonly SQRT_2="1.414214"
readonly SILENCE_THRESHOLD_DB=-80

# Video geometry and container constants
readonly EXT_MP4="mp4"
readonly EXT_MKV="mkv"
readonly TARGET_EQUIRECT_WIDTH=3840
readonly TARGET_EQUIRECT_HEIGHT=1920
readonly TARGET_HEVC_BITRATE="25M"

# Angelo Farina TBE -> AmbiX inverse matrix:
# TBE1=.488704W, TBE2=-.488603Y, TBE3=.488603X, TBE4=.488603Z,
# TBE5=-.630783U, TBE6=-.630783V, TBE7=-.630783T, TBE8=.630783S
# Output channels: c0..c8 = W Y Z X V T R S U (R channel is silent)
readonly MATRIX_TBE_TO_AMBIX="c0=2.046229*c0|c1=-2.046652*c1|c2=2.046652*c3|c3=2.046652*c2|c4=-1.585331*c5|c5=-1.585331*c6|c6=0*c0|c7=1.585331*c7|c8=-1.585331*c4"
readonly MATRIX_TBE_TO_AMBIX_HL="${MATRIX_TBE_TO_AMBIX}|c9=c8|c10=c9"

# ==============================================================================
# Helper Functions: Tool Discovery
# ==============================================================================

find_binary() {
  local binary_name="$1"
  shift

  if command -v "$binary_name" >/dev/null 2>&1; then
    command -v "$binary_name"
    return 0
  fi

  local path_candidate
  for path_candidate in "$@"; do
    if [[ -n "$path_candidate" && -x "$path_candidate" ]]; then
      echo "$path_candidate"
      return 0
    fi
  done

  return 1
}

find_adb() {
  find_binary "adb" \
    "${ANDROID_HOME:-}/platform-tools/adb" \
    "${ANDROID_SDK_ROOT:-}/platform-tools/adb" \
    "${HOME}/Library/Android/sdk/platform-tools/adb" \
    "/opt/homebrew/bin/adb" \
    "/usr/local/bin/adb"
}

find_ffmpeg() {
  find_binary "ffmpeg" \
    "/opt/homebrew/bin/ffmpeg" \
    "/usr/local/bin/ffmpeg" \
    "/usr/bin/ffmpeg"
}

find_ffprobe() {
  find_binary "ffprobe" \
    "/opt/homebrew/bin/ffprobe" \
    "/usr/local/bin/ffprobe" \
    "/usr/bin/ffprobe"
}

find_ytdlp() {
  find_binary "yt-dlp" \
    "/opt/homebrew/bin/yt-dlp" \
    "/usr/local/bin/yt-dlp" \
    "${HOME}/.local/bin/yt-dlp" \
    "/Library/Frameworks/Python.framework/Versions/Current/bin/yt-dlp"
}

# Determine best hardware/software HEVC encoder available in ffmpeg
detect_hevc_encoder() {
  local ffmpeg_bin="$1"
  local encoders_list
  encoders_list="$("$ffmpeg_bin" -encoders 2>/dev/null || true)"

  if echo "$encoders_list" | grep -q "hevc_videotoolbox"; then
    echo "hevc_videotoolbox"
    return 0
  fi

  if echo "$encoders_list" | grep -q "libx265"; then
    echo "libx265"
    return 0
  fi

  if echo "$encoders_list" | grep -q "libx264"; then
    echo "libx264"
    return 0
  fi

  return 1
}

# Print CLI usage guide
show_usage() {
  cat << 'EOF'
Usage: prepare_video.sh [OPTIONS] <FILE_OR_YOUTUBE_URL>

Prepares a 360 video with spatial audio and uploads it to Meta Quest AmbiPlayer.

Arguments:
  <FILE_OR_YOUTUBE_URL>       Path to local 360 video (.mp4, .mkv, .mov)
                              OR a YouTube 360 URL (e.g. https://youtu.be/...)

Options:
  --format <auto|ambix|tbe>   Spatial audio format (default: auto)
                              - auto:  detect AmbiX vs FB360 TBE
                              - ambix: force standard AmbiX (ACN / SN3D)
                              - tbe:   force FB360 TBE -> AmbiX conversion
  --projection <auto|eac|erp> Projection geometry handling (default: auto)
                              - auto:  auto-detect EAC (16:9) vs 2:1 Equirectangular
                              - eac:   force convert EAC cubemap -> 2:1 Equirectangular
                              - erp:   force equirectangular pass-through (no re-encode)
  --eac                       Shorthand for --projection eac
  --audio <AUDIO_FILE>        Separate spatial audio file to pair with the video
                              (.wav, .rf64, .w64, .flac, .ogg, .opus, .m4a, etc.)
  --name <OUTPUT_NAME>        Custom output base name on the Quest headset
  --track <N>                 0-based audio track index to use for AmbiX
  --fuma                      Convert 1st-order FuMa to AmbiX (WYZX + 3dB W gain)
  --check                     Run ambix_check.py on the generated sidecar
  --no-push                   Only prepare local staging files; skip adb upload
  --serial <SERIAL>           Target specific ADB device serial
  --staging-dir <DIR>         Custom staging output directory
  -h, --help                  Show this help documentation

Examples:
  # Local AmbiX 360 video (copies video stream, extracts AmbiX sidecar, pushes to Quest):
  ./prepare_video.sh my_concert_360.mp4

  # Separate video + separate AmbiX audio file with custom output name:
  ./prepare_video.sh --audio mix_3o.wav --name Concert_360 video_only.mp4

  # Local FB360 TBE video (converts 8ch/10ch TBE to 2nd-order AmbiX):
  ./prepare_video.sh orchestra_tbe_360.mp4

  # YouTube 360 video with spatial audio (downloads 4K + 4ch ambisonics, converts EAC):
  ./prepare_video.sh https://www.youtube.com/watch?v=jVC_oIjJetI

  # Process locally with verification check (no push):
  ./prepare_video.sh --no-push --check sample_360.mp4
EOF
}

# ==============================================================================
# Argument Parsing
# ==============================================================================

format="auto"
projection="auto"
separate_audio=""
output_name=""
audio_track=""
convert_fuma=0
run_check=0
push_to_device=1
serial=""
staging_dir="$DEFAULT_STAGING_DIR"

while [[ $# -gt 1 ]]; do
  case "$1" in
    --format)
      format="$2"
      shift 2
      ;;
    --projection)
      projection="$2"
      shift 2
      ;;
    --eac)
      projection="eac"
      shift
      ;;
    --audio)
      separate_audio="$2"
      shift 2
      ;;
    --name)
      output_name="$2"
      shift 2
      ;;
    --track)
      audio_track="$2"
      shift 2
      ;;
    --fuma)
      convert_fuma=1
      shift
      ;;
    --check)
      run_check=1
      shift
      ;;
    --no-push)
      push_to_device=0
      shift
      ;;
    --serial|-s)
      serial="$2"
      shift 2
      ;;
    --staging-dir)
      staging_dir="$2"
      shift 2
      ;;
    --help|-h)
      show_usage
      exit 0
      ;;
    *)
      echo "Error: Unknown option $1" >&2
      echo "Run '$0 --help' for usage." >&2
      exit 2
      ;;
  esac
done

if [[ $# -ne 1 || "$1" == "-h" || "$1" == "--help" ]]; then
  show_usage
  exit 0
fi

readonly raw_input="$1"

# ==============================================================================
# Dependency Verification
# ==============================================================================

FFMPEG_BIN="$(find_ffmpeg || true)"
FFPROBE_BIN="$(find_ffprobe || true)"
ADB_BIN="$(find_adb || true)"
YTDLP_BIN="$(find_ytdlp || true)"

if [[ -z "$FFMPEG_BIN" || -z "$FFPROBE_BIN" ]]; then
  echo "Error: ffmpeg and ffprobe are required but were not found in PATH." >&2
  echo "Please install ffmpeg:" >&2
  echo "  macOS (Homebrew): brew install ffmpeg" >&2
  echo "  Ubuntu / Debian:  sudo apt-get install ffmpeg" >&2
  exit 1
fi

mkdir -p "$staging_dir"

# ==============================================================================
# Input Ingestion (Local File vs YouTube URL)
# ==============================================================================

local_input=""

if [[ "$raw_input" =~ ^https?:// ]] || [[ "$raw_input" =~ ^www\. ]] || [[ "$raw_input" =~ youtube\.com ]] || [[ "$raw_input" =~ youtu\.be ]]; then
  if [[ -z "$YTDLP_BIN" ]]; then
    echo "Error: 'yt-dlp' is required to download YouTube 360 videos." >&2
    echo "Please install yt-dlp:" >&2
    echo "  macOS (Homebrew): brew install yt-dlp" >&2
    echo "  Python / pip:     pip install yt-dlp" >&2
    exit 1
  fi

  echo "Detected YouTube URL: $raw_input"
  echo "Downloading 360 video and native Ambisonics audio stream..."

  # Format 338 is YouTube's 4-channel ambisonic quad audio stream.
  # player_client=web_embedded is required for YouTube to expose itag 338.
  download_template="${staging_dir}/%(title).80s_360.%(ext)s"
  
  "$YTDLP_BIN" \
    --restrict-filenames \
    --extractor-args "youtube:player_client=web_embedded" \
    -f "313+338/315+338/bestvideo[ext=mp4]+338/bestvideo+338/bestvideo+bestaudio/best" \
    --merge-output-format mkv \
    -o "$download_template" \
    "$raw_input"

  # Find the most recently downloaded file matching the template
  local_input="$(ls -t "${staging_dir}"/*_360.mkv "${staging_dir}"/*_360.mp4 2>/dev/null | head -n 1 || true)"
  if [[ -z "$local_input" || ! -f "$local_input" ]]; then
    echo "Error: Failed to locate downloaded YouTube file in $staging_dir" >&2
    exit 1
  fi

  echo "Downloaded source: $local_input"
  
  # Default YouTube 360 projection to EAC auto-conversion if not explicitly overridden
  if [[ "$projection" == "auto" ]]; then
    projection="eac"
  fi
else
  local_input="$raw_input"
fi

if [[ ! -f "$local_input" ]]; then
  echo "Error: Input file does not exist: $local_input" >&2
  exit 1
fi

readonly input_path="$(cd "$(dirname "$local_input")" && pwd)/$(basename "$local_input")"
readonly input_filename="$(basename "$input_path")"
readonly input_stem="${input_filename%.*}"
readonly input_ext="$(echo "${input_filename##*.}" | tr '[:upper:]' '[:lower:]')"

# Sanitize optional custom output base name (strips directory prefix and special chars)
if [[ -n "$output_name" ]]; then
  output_name_base="$(basename "$output_name")"
  output_name_base="${output_name_base%.*}"
  output_stem="$(echo "$output_name_base" | sed 's/[^A-Za-z0-9._-]/_/g')"
  if [[ -z "$output_stem" ]]; then
    echo "Error: Invalid --name value: $output_name" >&2
    exit 1
  fi
else
  output_stem="$input_stem"
fi
readonly output_stem

# Resolve optional separate audio file; default to probing embedded audio in the video
if [[ -n "$separate_audio" ]]; then
  if [[ ! -f "$separate_audio" ]]; then
    echo "Error: Audio file does not exist: $separate_audio" >&2
    exit 1
  fi
  readonly audio_input_path="$(cd "$(dirname "$separate_audio")" && pwd)/$(basename "$separate_audio")"
  readonly audio_input_filename="$(basename "$audio_input_path")"
  echo "Using separate audio source: $audio_input_filename"
else
  readonly audio_input_path="$input_path"
  readonly audio_input_filename="$input_filename"
fi

readonly sidecar_path="${staging_dir}/${output_stem}${SIDECAR_SUFFIX}"

# ==============================================================================
# Audio Track Inspection & Extraction
# ==============================================================================

# Helper to check peak audio volume in dB for silence detection
get_audio_peak_db() {
  local track_index="$1"
  "$FFMPEG_BIN" -hide_banner -i "$audio_input_path" -map "0:a:${track_index}" -af volumedetect -f null - 2>&1 \
    | sed -n 's/.*max_volume: \(-*[0-9.]*\) dB.*/\1/p'
}

is_track_silent() {
  local track_index="$1"
  local peak_db
  peak_db="$(get_audio_peak_db "$track_index")"
  
  if [[ -z "$peak_db" ]]; then
    return 0
  fi
  
  local peak_int="${peak_db%.*}"
  if [[ -n "$peak_int" ]] && (( peak_int <= SILENCE_THRESHOLD_DB )); then
    return 0
  fi
  return 1
}

echo "Probing audio streams in $audio_input_filename..."
audio_channels_raw="$("$FFPROBE_BIN" -v error -select_streams a -show_entries stream=channels -of csv=p=0 "$audio_input_path" || true)"

has_sidecar_already=0
if [[ -z "$audio_channels_raw" ]]; then
  if [[ -n "$separate_audio" ]]; then
    echo "Error: No audio streams found in separate audio file: $audio_input_filename" >&2
    exit 1
  fi

  existing_local_sidecar="${input_path%.*}${SIDECAR_SUFFIX}"
  existing_staging_sidecar="${staging_dir}/${input_stem}${SIDECAR_SUFFIX}"

  if [[ -f "$existing_local_sidecar" ]]; then
    echo "Notice: Container has no audio streams, but found sidecar: $existing_local_sidecar"
    if [[ "$existing_local_sidecar" != "$sidecar_path" ]]; then
      cp -f "$existing_local_sidecar" "$sidecar_path"
    fi
    has_sidecar_already=1
  elif [[ -f "$existing_staging_sidecar" ]]; then
    echo "Notice: Using existing sidecar found in staging: $existing_staging_sidecar"
    if [[ "$existing_staging_sidecar" != "$sidecar_path" ]]; then
      cp -f "$existing_staging_sidecar" "$sidecar_path"
    fi
    has_sidecar_already=1
  else
    echo "Error: No audio streams found in $input_filename and no sidecar ($SIDECAR_SUFFIX) found." >&2
    exit 1
  fi
fi

if (( ! has_sidecar_already )); then

# Convert probe output into bash array of channel counts
channel_counts=()
while IFS= read -r line; do
  [[ -n "$line" ]] && channel_counts+=("$line")
done <<< "$audio_channels_raw"

echo "Detected audio streams (${#channel_counts[@]} track(s)): channels = ${channel_counts[*]}"

# Resolve audio layout
layout=""
if [[ "$format" != "ambix" ]]; then
  if (( ${#channel_counts[@]} >= 2 && channel_counts[0] == CHANNELS_TBE_SPLIT && channel_counts[1] == CHANNELS_TBE_SPLIT )); then
    layout="tbe_split"
  elif (( channel_counts[0] == CHANNELS_TBE_8CH )); then
    layout="tbe_8"
  elif (( channel_counts[0] == CHANNELS_TBE_WITH_HEADLOCKED )); then
    layout="tbe_10"
  fi
fi

if [[ "$format" == "tbe" && -z "$layout" ]]; then
  echo "Error: --format tbe requested but no TBE layout was detected (expected 4+4, 8, or 10 channels)" >&2
  exit 1
fi

if [[ -z "$layout" ]]; then
  layout="ambix"
fi

# Build audio extraction arguments
extract_audio_args=()

case "$layout" in
  tbe_split)
    # Check if a 3rd track has head-locked stereo and is non-silent
    if (( ${#channel_counts[@]} >= 3 && channel_counts[2] == CHANNELS_HEADLOCKED_STEREO )) && ! is_track_silent 2; then
      echo "Layout: TBE split 4+4 + head-locked stereo -> AmbiX 2nd order + head-locked (11 ch)"
      extract_audio_args=(-filter_complex "[0:a:0][0:a:1][0:a:2]amerge=inputs=3,pan=ambisonic 2+FL+FR|${MATRIX_TBE_TO_AMBIX_HL}[out]" -map "[out]")
    else
      echo "Layout: TBE split 4+4 -> AmbiX 2nd order (9 ch)"
      extract_audio_args=(-filter_complex "[0:a:0][0:a:1]amerge=inputs=2,pan=ambisonic 2|${MATRIX_TBE_TO_AMBIX}[out]" -map "[out]")
    fi
    extract_audio_args+=(-c:a "$CODEC_TBE_DECODE")
    ;;

  tbe_8)
    echo "Layout: TBE 8ch -> AmbiX 2nd order (9 ch)"
    extract_audio_args=(-map 0:a:0 -af "pan=ambisonic 2|${MATRIX_TBE_TO_AMBIX}" -c:a "$CODEC_TBE_DECODE")
    ;;

  tbe_10)
    echo "Layout: TBE 10ch (8ch TBE + 2ch head-locked) -> AmbiX 2nd order + head-locked (11 ch)"
    extract_audio_args=(-map 0:a:0 -af "pan=ambisonic 2+FL+FR|${MATRIX_TBE_TO_AMBIX_HL}" -c:a "$CODEC_TBE_DECODE")
    ;;

  ambix)
    # Auto-select the first audio track matching standard ambisonics channel counts
    if [[ -z "$audio_track" ]]; then
      track_idx=0
      for count in "${channel_counts[@]}"; do
        if [[ "$count" =~ ^(4|9|16|6|11|18)$ ]]; then
          audio_track="$track_idx"
          break
        fi
        track_idx=$((track_idx + 1))
      done
    fi

    if [[ -z "$audio_track" ]]; then
      echo "Error: No audio track found with standard AmbiX channel counts (4, 9, 16, 6, 11, 18)." >&2
      exit 1
    fi

    track_channels="${channel_counts[$audio_track]}"
    echo "Layout: AmbiX audio track $audio_track ($track_channels channels)"
    extract_audio_args=(-map "0:a:${audio_track}")

    if (( convert_fuma )); then
      if (( track_channels != CHANNELS_FUMA_1ST_ORDER )); then
        echo "Error: --fuma only supports 1st-order 4-channel audio" >&2
        exit 1
      fi
      echo "Converting FuMa -> AmbiX (WYZX order with +3dB W gain)"
      extract_audio_args+=(-af "pan=4.0|c0=${SQRT_2}*c0|c1=c2|c2=c3|c3=c1")
    fi

    extract_audio_args+=(-c:a "$CODEC_AMBIX_PASSTHROUGH")
    ;;
esac

# Generate AmbiX sidecar WAV file normalized to 48 kHz (temp file prevents in-place truncation)
readonly sidecar_tmp_path="${sidecar_path}.tmp.wav"
echo "Extracting spatial audio sidecar (${TARGET_AUDIO_SAMPLE_RATE} Hz) to: $sidecar_path"
"$FFMPEG_BIN" -hide_banner -loglevel error -y -i "$audio_input_path" "${extract_audio_args[@]}" -ar "$TARGET_AUDIO_SAMPLE_RATE" -rf64 auto "$sidecar_tmp_path"
mv -f "$sidecar_tmp_path" "$sidecar_path"
echo "Sidecar generated successfully."
fi

# Optional spatial audio quality verification
if (( run_check )); then
  if command -v python3 >/dev/null 2>&1 && [[ -f "$AMBIX_CHECK_SCRIPT" ]]; then
    echo ""
    echo "Running spatial audio check (ambix_check.py)..."
    python3 "$AMBIX_CHECK_SCRIPT" "$sidecar_path" 30 5 || echo "Warning: ambix_check.py reported an error." >&2
  else
    echo "Warning: --check requested, but python3 or ambix_check.py was not found." >&2
  fi
fi

# ==============================================================================
# Video Geometry & Stream Packaging
# ==============================================================================

# Check video dimensions and aspect ratio
video_width="$("$FFPROBE_BIN" -v error -select_streams v:0 -show_entries stream=width -of default=noprint_wrappers=1:nokey=1 "$input_path" 2>/dev/null | head -n 1 || true)"
video_height="$("$FFPROBE_BIN" -v error -select_streams v:0 -show_entries stream=height -of default=noprint_wrappers=1:nokey=1 "$input_path" 2>/dev/null | head -n 1 || true)"

echo "Video stream resolution: ${video_width}x${video_height}"

# Determine whether projection conversion is required
needs_eac_conversion=0
if [[ "$projection" == "eac" ]]; then
  needs_eac_conversion=1
elif [[ "$projection" == "auto" ]]; then
  # If aspect ratio is 16:9 (width * 9 == height * 16), it is likely EAC packed cube faces
  if [[ -n "$video_width" && -n "$video_height" ]]; then
    if (( video_width * 9 == video_height * 16 )); then
      echo "Aspect ratio is 16:9 (common for YouTube EAC cube projection)."
      needs_eac_conversion=1
    fi
  fi
fi

# Determine output container: EAC re-encode always outputs faststart MP4; MKV stream-copy stays MKV
if (( needs_eac_conversion )) || [[ "$input_ext" != "$EXT_MKV" ]]; then
  readonly video_out_ext="$EXT_MP4"
else
  readonly video_out_ext="$EXT_MKV"
fi
readonly video_out_path="${staging_dir}/${output_stem}.${video_out_ext}"
readonly video_tmp_path="${video_out_path}.tmp.${video_out_ext}"

if (( needs_eac_conversion )); then
  echo "Applying projection conversion: EAC (Equi-Angular Cubemap) -> 2:1 Equirectangular (${TARGET_EQUIRECT_WIDTH}x${TARGET_EQUIRECT_HEIGHT})..."

  chosen_encoder="$(detect_hevc_encoder "$FFMPEG_BIN" || true)"
  encoder_args=()

  case "$chosen_encoder" in
    hevc_videotoolbox)
      echo "Using Apple Silicon hardware encoder: hevc_videotoolbox"
      encoder_args=(-c:v hevc_videotoolbox -b:v "$TARGET_HEVC_BITRATE" -tag:v hvc1)
      ;;
    libx265)
      echo "Using software HEVC encoder: libx265"
      encoder_args=(-c:v libx265 -crf 18 -preset fast -tag:v hvc1)
      ;;
    libx264)
      echo "Using software H.264 encoder: libx264"
      encoder_args=(-c:v libx264 -crf 18 -preset fast)
      ;;
    *)
      echo "Error: No suitable video encoder found in ffmpeg." >&2
      exit 1
      ;;
  esac

  "$FFMPEG_BIN" -hide_banner -loglevel warning -y \
    -i "$input_path" \
    -vf "v360=eac:equirect:w=${TARGET_EQUIRECT_WIDTH}:h=${TARGET_EQUIRECT_HEIGHT}" \
    "${encoder_args[@]}" \
    -an -movflags +faststart \
    "$video_tmp_path"

else
  echo "Equirectangular projection confirmed (no re-encode needed). Packaging video-only container..."
  local_mux_flags=()
  if [[ "$video_out_ext" == "$EXT_MP4" ]]; then
    local_mux_flags=(-movflags +faststart)
  fi

  "$FFMPEG_BIN" -hide_banner -loglevel error -y \
    -i "$input_path" \
    -map 0:v:0 \
    -c:v copy \
    -an "${local_mux_flags[@]}" \
    "$video_tmp_path"
fi

mv -f "$video_tmp_path" "$video_out_path"
echo "Video prepared: $video_out_path"

# ==============================================================================
# Headset Push via ADB
# ==============================================================================

if (( ! push_to_device )); then
  echo ""
  echo "Skipping push to device (--no-push requested)."
  echo "Files ready in staging:"
  echo "  Video:   $video_out_path"
  echo "  Sidecar: $sidecar_path"
  exit 0
fi

if [[ -z "$ADB_BIN" ]]; then
  echo ""
  echo "Warning: 'adb' executable not found. Video and sidecar are saved in staging:"
  echo "  Video:   $video_out_path"
  echo "  Sidecar: $sidecar_path"
  echo "Install adb or run manual push when ready."
  exit 0
fi

adb_cmd=("$ADB_BIN")
if [[ -n "$serial" ]]; then
  adb_cmd+=(-s "$serial")
fi

# Verify connected device
connected_devices="$("${adb_cmd[@]}" devices 2>/dev/null | sed '1d' | grep -v '^[[:space:]]*$' || true)"

if [[ -z "$connected_devices" ]] || echo "$connected_devices" | grep -q "unauthorized"; then
  echo ""
  echo "Notice: No authorized Meta Quest headset connected."
  echo "Prepared files are stored in local staging:"
  echo "  Video:   $video_out_path"
  echo "  Sidecar: $sidecar_path"
  echo ""
  echo "When your headset is connected via USB, upload them using:"
  echo "  ${ADB_BIN} shell mkdir -p ${DEFAULT_DEVICE_DIR}"
  echo "  ${ADB_BIN} push \"${video_out_path}\" ${DEFAULT_DEVICE_DIR}/"
  echo "  ${ADB_BIN} push \"${sidecar_path}\" ${DEFAULT_DEVICE_DIR}/"
  exit 0
fi

echo ""
echo "Uploading files to Meta Quest (${DEFAULT_DEVICE_DIR})..."
"${adb_cmd[@]}" shell mkdir -p "$DEFAULT_DEVICE_DIR"
"${adb_cmd[@]}" push "$video_out_path" "${DEFAULT_DEVICE_DIR}/$(basename "$video_out_path")"
"${adb_cmd[@]}" push "$sidecar_path" "${DEFAULT_DEVICE_DIR}/$(basename "$sidecar_path")"

echo ""
echo "=========================================================="
echo " Video and Ambisonics sidecar uploaded successfully!"
echo "   Video:   ${DEFAULT_DEVICE_DIR}/$(basename "$video_out_path")"
echo "   Sidecar: ${DEFAULT_DEVICE_DIR}/$(basename "$sidecar_path")"
echo "=========================================================="
echo "Put on your Quest headset and open AmbiPlayer to play."
