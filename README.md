# QuestAmbiPlayer (`AmbiPlayer 360`)

A native **OpenXR** 360° video player for **Meta Quest** (**Quest 2, Quest Pro, Quest 3, and Quest 3S**) with real-time, head-tracked **Ambisonics binaural spatial audio** powered by **Google Resonance Audio** and **AAudio**.

---

## Features & Supported Formats

| Component | Supported Formats & Capabilities |
|---|---|
| **Headsets** | Meta Quest 2, Quest Pro, Quest 3, Quest 3S (`arm64-v8a`) |
| **Video** | 2:1 Equirectangular `.mp4`, `.mov`, `.mkv` hardware-decoded via Android NDK `AMediaCodec` and rendered onto an OpenXR `XrCompositionLayerEquirect2KHR` layer |
| **YouTube 360 Projection** | Automatic detection & conversion of 16:9 **EAC (Equi-Angular Cubemap)** streams to 2:1 Equirectangular (`3840×1920` HEVC) via `tools/prepare_video.sh` |
| **AmbiX Audio** | **1st order** (4 ch), **2nd order** (9 ch), **3rd order** (16 ch) ACN/SN3D, each optionally **+2 head-locked stereo** channels (6, 11, or 18 ch) |
| **FB360 / TBE Audio** | 4+4 split tracks, 8-channel, or 10-channel (with head-locked stereo) Two Big Ears audio automatically decoded to 2nd-order AmbiX (9 or 11 ch) via Angelo Farina's inverse matrix |
| **Legacy FuMa** | 1st-order 4-channel FuMa (`WXYZ`) converted to AmbiX (`WYZX` with `+3 dB` W gain) via `--fuma` |

---

## Tutorial: Setup, Video Preparation & Playback

Follow these steps to install **AmbiPlayer 360** on a Meta Quest headset and upload your own 360° ambisonic videos.

### Step 1 — Install Host Tools

You need **`adb`** (Android Debug Bridge) and **`ffmpeg` / `ffprobe`** on your computer, plus **`yt-dlp`** if you want to ingest YouTube 360 URLs directly:

- **macOS (Homebrew):**
  ```bash
  brew install android-platform-tools ffmpeg yt-dlp
  ```
- **Ubuntu / Debian:**
  ```bash
  sudo apt-get update && sudo apt-get install -y adb ffmpeg
  pip install yt-dlp
  ```
- **Windows:**
  Run commands inside **WSL (Ubuntu)** with Windows USB/ADB passthrough, or install Android Platform Tools, FFmpeg, and `yt-dlp` via `winget` / Chocolatey and push files using `adb`.

---

### Step 2 — Enable Developer Mode & Connect Your Quest

1. Open the **Meta Horizon** app on your phone.
2. Go to **Menu → Devices**, select your Quest headset, open **Headset Settings → Developer Mode**, and turn it **ON**.
3. Connect the Quest to your computer with a **USB-C data cable**.
4. Put on the headset and click **Always allow from this computer** on the *"Allow USB debugging?"* prompt.
5. Verify the connection from your terminal (status must read `device`, not `unauthorized`):
   ```bash
   adb devices
   ```

---

### Step 3 — Install `AmbiPlayer 360` on Your Quest

1. Clone this repository:
   ```bash
   git clone https://github.com/xorgol/QuestAmbiPlayer.git
   cd QuestAmbiPlayer
   ```
2. Download the prebuilt `AmbiPlayer.apk` from the [**GitHub Releases**](https://github.com/xorgol/QuestAmbiPlayer/releases) page into the `QuestAmbiPlayer/` directory *(or build it from source — see [Building From Source](#building-from-source) below)*.
3. Run the installer script:
   ```bash
   ./install_app.sh
   ```
   This checks ADB authorization, installs `AmbiPlayer.apk` onto the headset, and creates `/sdcard/Movies/AmbiPlayer`.
4. **First launch permission:** In your headset, open **App Library**, filter the top-right dropdown by **Unknown Sources**, and launch **AmbiPlayer 360**. Grant storage permission when prompted so the app can read `/sdcard/Movies/AmbiPlayer`.

---

### Step 4 — Prepare & Upload 360° Ambisonic Videos

`AmbiPlayer 360` pairs each video inside `/sdcard/Movies/AmbiPlayer/` with a multichannel WAV sidecar of the same base name:

```text
/sdcard/Movies/AmbiPlayer/
├── my_concert_360.mp4
└── my_concert_360.ambix.wav
```

Separating the audio into an uncompressed PCM/RF64 WAV sidecar ensures reliable high-channel-count streaming into Resonance Audio while keeping hardware video decoding fast and synchronized to the AAudio playback clock. Use `tools/prepare_video.sh` to create both files cleanly and push them automatically.

#### Case A — Local AmbiX 360° Video (1st / 2nd / 3rd order)
```bash
./tools/prepare_video.sh path/to/my_concert_360.mp4
```
- Extracts the AmbiX track to `<name>.ambix.wav`.
- Repackages a clean video-only `.mp4` (with `faststart` index) or `.mkv` stream copy (no video re-encode).
- Pushes both files to `/sdcard/Movies/AmbiPlayer/`.

#### Case B — Local Facebook 360 / TBE Video
```bash
./tools/prepare_video.sh path/to/opera_fb360.mp4
```
- Detects 4+4 split tracks, 8-channel, or 10-channel TBE layouts automatically (dropping silent dummy head-locked tracks).
- Converts to 2nd-order AmbiX (9 ch, or 11 ch with active head-locked stereo) using Angelo Farina's inverse matrix.

#### Case C — YouTube 360° Video URL (with Spatial Audio)
```bash
./tools/prepare_video.sh "https://www.youtube.com/watch?v=jVC_oIjJetI"
```
- Uses `yt-dlp` with `youtube:player_client=web_embedded` to fetch the highest-resolution 360 stream alongside YouTube's native 4-channel Ambisonics audio (`itag 338`).
- Automatically detects YouTube's 16:9 **EAC (Equi-Angular Cubemap)** projection and converts it via `ffmpeg` (`v360=eac:equirect:w=3840:h=1920`) using Apple Silicon hardware acceleration (`hevc_videotoolbox`) or `libx265`/`libx264`.
- Extracts the `.ambix.wav` sidecar and pushes both files to the Quest.

#### Case D — Legacy 1st-Order FuMa Audio
```bash
./tools/prepare_video.sh --fuma path/to/legacy_fuma_360.mp4
```

#### Case E — Prepare Offline Without a Headset Connected
```bash
./tools/prepare_video.sh --no-push path/to/video_360.mp4
```
Prepared files are saved in `tools/staging/`. Upload them later with:
```bash
adb push tools/staging/video_360.mp4 /sdcard/Movies/AmbiPlayer/
adb push tools/staging/video_360.ambix.wav /sdcard/Movies/AmbiPlayer/
```

#### Options Reference (`prepare_video.sh`)
| Flag | Description |
|---|---|
| `--format auto\|ambix\|tbe` | Override audio layout detection (default: `auto`) |
| `--projection auto\|eac\|erp` | `auto` converts 16:9 EAC streams; `eac` forces EAC → 2:1 Equirectangular; `erp` forces stream copy |
| `--eac` | Shorthand for `--projection eac` |
| `--track <N>` | 0-based audio stream index to extract for AmbiX |
| `--fuma` | Convert 1st-order 4-ch FuMa (`WXYZ`) → AmbiX (`WYZX`, `+3 dB` W gain) |
| `--no-push` | Skip `adb push` and leave files in `tools/staging/` |
| `--serial <SERIAL>` | Target a specific ADB device serial |
| `--staging-dir <DIR>` | Override staging output directory |

---

### Step 5 — Verify Spatial Audio with `ambix_check.py`

Before or after uploading, you can sanity-check any `.ambix.wav` sidecar to confirm channel orientation and SN3D gain balance:

```bash
./tools/ambix_check.py tools/staging/my_concert_360.ambix.wav 30 5
```
This analyses the first `30` seconds in `5`-second windows and prints:
- **Active intensity direction** (`azimuth` and `elevation` from `W*X`, `W*Y`, `W*Z`; `+X` front, `+Y` left, `+Z` up).
- **Order-1 / Order-2 energy relative to W** (in a diffuse field with SN3D normalization, sums per order should be near `1.0`; for TBE sources, the `R` / ACN 6 channel is intentionally silent).
- **Per-channel dB levels relative to W** (`W, Y, Z, X, V, T, R, S, U`).

---

### Step 6 — Play & Navigate in VR

1. Put on your Quest and open **App Library → Unknown Sources → AmbiPlayer 360**.
2. In the 2D panel list, files paired with a `.ambix.wav` sidecar show `[AmbiX]` (videos without a sidecar still play silently and show `[no ambisonics]`).
3. Click any entry with your controller trigger to enter immersive OpenXR playback.

#### VR Controller Bindings
| Input | Action |
|---|---|
| **Left or Right Trigger** | Play / Pause |
| **Left or Right Thumbstick (flick Left / Right)** | Seek `-10 s` / `+10 s` |
| **A (Right) / X (Left)** | Recenter forward yaw to your current head orientation |
| **B (Right) / Y (Left)** | Cleanly exit playback back to the 2D video list |

---

## Building From Source

### Prerequisites
- **JDK 17 or 21** (e.g., `export JAVA_HOME=/opt/homebrew/opt/openjdk@21` on macOS)
- **Android SDK** (`compileSdk = 34`, `minSdk = 29`, `targetSdk = 32`)
- **Android NDK `27.2.12479018`** and **CMake `3.22.1`**
- **Git** (to fetch third-party C++ dependencies)

### Build Steps
1. Fetch the exact tested C++ dependencies (**Google Resonance Audio**, **Eigen 3.4.0**, **PFFFT**) into `third_party/`:
   ```bash
   ./setup_deps.sh
   ```
   *(Eigen is pinned to tag `3.4.0`, as newer Eigen `master` revisions break Resonance Audio compilation.)*
2. Point Gradle to your Android SDK via `ANDROID_HOME` or create a local `local.properties` file:
   ```properties
   sdk.dir=/path/to/Android/sdk
   ```
3. Build the debug APK:
   ```bash
   ./gradlew assembleDebug
   ```
4. Install directly onto your connected Quest:
   ```bash
   ./install_app.sh --apk app/build/outputs/apk/debug/app-debug.apk
   ```

---

## Architecture & Project Layout

```text
QuestAmbiPlayer/
├── install_app.sh                 # ADB installer & /sdcard/Movies/AmbiPlayer setup
├── setup_deps.sh                  # Clones Resonance Audio, Eigen 3.4.0, and PFFFT
├── LICENSE                        # GNU GPL v3.0
├── THIRD_PARTY_NOTICES.md         # Attributions for Resonance Audio, SADIE, OpenXR, Eigen, PFFFT
├── app/
│   ├── build.gradle.kts           # Android / NDK 27 / OpenXR prefab build config
│   └── src/main/
│       ├── AndroidManifest.xml    # 2D launcher + isolated `:xr` PlayerActivity
│       ├── java/com/quest360/ambiplayer/
│       │   ├── FileListActivity.kt   # 2D media browser & permission prompt
│       │   └── PlayerActivity.kt     # NativeActivity subclass passing video/audio paths
│       └── cpp/
│           ├── CMakeLists.txt        # Builds libambiplayer.so + ResonanceAudioStatic
│           ├── main.cpp              # android_main loop, async media open, transport controls
│           ├── XrApp.h / .cpp        # OpenXR session, Equirect2 layer, Touch controller input
│           ├── VideoPlayer.h / .cpp  # NDK AMediaExtractor / AMediaCodec frame pacing
│           ├── VideoBlitter.h / .cpp # GLES3 SurfaceTexture -> XR swapchain blit
│           ├── AudioEngine.h / .cpp  # Resonance Audio BinauralSurroundRenderer + AAudio clock
│           ├── WavReader.h / .cpp    # Multichannel PCM / IEEE-float WAV & RF64 reader
│           ├── HeadPose.h            # Lock-free shared head quaternion between XR & audio
│           └── Log.h                 # Android logcat macros
└── tools/
    ├── prepare_video.sh           # Ingestion, YouTube/EAC conversion, TBE/AmbiX extraction & push
    └── ambix_check.py             # Directional intensity & SN3D energy verifier
```

> **Tip for automated testing over ADB:** `PlayerActivity` is exported, so you can also launch a video directly from the command line:
> ```bash
> adb shell am start -n com.quest360.ambiplayer/.PlayerActivity \
>   --es video_path /sdcard/Movies/AmbiPlayer/my_video.mp4 \
>   --es audio_path /sdcard/Movies/AmbiPlayer/my_video.ambix.wav
> ```

---

## Troubleshooting

- **`adb: no devices/emulators found` or `unauthorized`:** Ensure Developer Mode is enabled in the Meta Horizon mobile app, use a USB-C data cable, and accept the **Allow USB debugging** prompt inside the headset.
- **360° video looks split into cube tiles or has warped seams:** The source video is likely in YouTube **EAC (Equi-Angular Cubemap)** projection rather than 2:1 Equirectangular. Re-run `./tools/prepare_video.sh --eac <video>` to reproject it.
- **Brief *"App not responding"* popup when switching videos:** Always exit playback cleanly using the **B** (right) or **Y** (left) controller button before selecting another video from the list.
- **Video plays silently (`[no ambisonics]` in the list):** Verify that `<name>.ambix.wav` sits in `/sdcard/Movies/AmbiPlayer/` with the exact same base filename as the video file.

---

## License & Acknowledgments

This project is licensed under the **GNU General Public License v3.0** — see [`LICENSE`](LICENSE) for full terms and [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) for third-party licenses and attributions.
