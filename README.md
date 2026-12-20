<p align="left">
  <a href="https://e-muse.it">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="assets/emuse-logo-white.svg">
      <source media="(prefers-color-scheme: light)" srcset="assets/emuse-logo-black.svg">
      <img alt="E-MUSE" src="assets/emuse-logo-black.svg" height="40">
    </picture>
  </a>
</p>

# QuestAmbiPlayer (`E-MUSE AmbiPlayer 360`)

Developed by [**E-MUSE**](https://e-muse.it) — a native **OpenXR** 360° video player for **Meta Quest** (**Quest 2, Quest Pro, Quest 3, and Quest 3S**) with real-time, head-tracked **Ambisonics binaural spatial audio** powered by **Google Resonance Audio** and **AAudio**, plus a local **Operator Console Web UI** for preparing media, uploading over ADB, launching videos remotely, and controlling playback live.

![E-MUSE AmbiPlayer 360 Operator Console](assets/screenshot-operator-console.png)
*E-MUSE AmbiPlayer 360 Operator Console — live Quest playback control, 360° head-orientation compass, Quest media library, and Ambisonics preparation pipeline.*

---

## Features & Supported Formats

| Component | Supported Formats & Capabilities |
|---|---|
| **Headsets** | Meta Quest 2, Quest Pro, Quest 3, Quest 3S (`arm64-v8a`) |
| **Video** | 2:1 Equirectangular `.mp4`, `.mov`, `.mkv` hardware-decoded via Android NDK `AMediaCodec` and rendered onto an OpenXR `XrCompositionLayerEquirect2KHR` layer |
| **YouTube 360 Projection** | Automatic detection & conversion of 16:9 **EAC (Equi-Angular Cubemap)** streams to 2:1 Equirectangular (`3840×1920` HEVC) via `tools/prepare_video.sh` |
| **AmbiX Audio** | **1st order** (4 ch), **2nd order** (9 ch), **3rd order** (16 ch) ACN/SN3D, each optionally **+2 head-locked stereo** channels (6, 11, or 18 ch), embedded in the video or supplied as a **separate audio file** (normalized to 48 kHz) |
| **FB360 / TBE Audio** | 4+4 split tracks, 8-channel, or 10-channel (with head-locked stereo) Two Big Ears audio automatically decoded to 2nd-order AmbiX (9 or 11 ch) via Angelo Farina's inverse matrix |
| **Legacy FuMa** | 1st-order 4-channel FuMa (`WXYZ`) converted to AmbiX (`WYZX` with `+3 dB` W gain) via `--fuma` |
| **Operator Console** | Local zero-dependency Python 3 web UI (`./launch_ui.sh`) for media preparation, Quest library management, remote launch (including **Cue Paused**), live playback transport, head-pose compass, and **Wireless ADB** switching |

---

## Tutorial: Setup, Operator Console & Playback

### Step 1 — Install Host Tools

You need **`adb`** (Android Debug Bridge), **`ffmpeg` / `ffprobe`**, and **`python3`** on your computer, plus **`yt-dlp`** if you want to ingest YouTube 360 URLs directly:

- **macOS (Homebrew):**
  ```bash
  brew install android-platform-tools ffmpeg yt-dlp python3
  ```
- **Ubuntu / Debian:**
  ```bash
  sudo apt-get update && sudo apt-get install -y adb ffmpeg python3
  pip install yt-dlp
  ```
- **Windows:**
  Run commands inside **WSL (Ubuntu)** with Windows USB/ADB passthrough, or install Android Platform Tools, FFmpeg, Python 3, and `yt-dlp` via `winget` / Chocolatey.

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
3. Run the installer script *(or click **Install APK** inside the Operator Console)*:
   ```bash
   ./install_app.sh
   ```
   This checks ADB authorization, installs `AmbiPlayer.apk` onto the headset, and creates `/sdcard/Movies/AmbiPlayer`.
4. **First launch permission:** In your headset, open **App Library**, filter the top-right dropdown by **Unknown Sources**, and launch **E-MUSE AmbiPlayer 360**. Grant storage permission when prompted so the app can read `/sdcard/Movies/AmbiPlayer`.

---

### Step 4 — Operator Console UI (Recommended)

Launch the local web-based **Operator Console** (uses only the Python 3 standard library — no `pip install` needed):

```bash
./launch_ui.sh
```

This opens **`http://127.0.0.1:8760`** in your browser and provides everything an operator needs in one screen:

#### 1. Prepare & Upload 360° Media
Switch between the three source tabs on the right panel:
- **Video + Embedded Audio:** Select a single 360° video containing AmbiX, FB360 TBE, or FuMa audio.
- **Separate Video + Audio:** Pick an independent 360° video file (`.mp4`, `.mov`, `.mkv`) **and** a separate spatial audio file (`.wav`, `.rf64`, `.w64`, `.flac`, `.ogg`, `.opus`, `.m4a`, etc.). Audio is automatically normalized to **48 kHz** for Quest AAudio + Resonance Audio.
- **YouTube 360 URL:** Paste a YouTube 360° link to download high-resolution video + native 4-channel Ambisonics (`itag 338`) and auto-convert EAC projection to 2:1 Equirectangular.

Click **Browse…** to pick local files directly from disk (no browser upload copy of multi-GB files), click **Inspect** to preview resolution, EAC detection, and audio channel layouts via `ffprobe`, optionally enter a custom **Output Name**, keep **Run `ambix_check.py`** checked, and click **Prepare & Upload**.

![Separate 360° Video and Spatial Audio Preparation](assets/screenshot-separate-audio.png)
*Pairing a separate 360° video with a 3rd-order AmbiX WAV mix, automatic 48 kHz normalization, `ambix_check.py` verification, and Quest upload.*

#### 2. Manage Quest Library & Launch Remotely
- Lists every video in `/sdcard/Movies/AmbiPlayer` with total pair size and `[AmbiX]` / `[No Audio]` badges.
- **Launch App:** Opens the 2D file browser remotely on the headset.
- **Play / Cue:** Launches any video directly into VR — **Play** starts immediately, while **Cue** opens it **paused** so an operator can put the headset on a viewer and press **Play** when ready.
- **Delete:** Removes both the video and its matching `.ambix.wav` sidecar from the headset.
- **Force Stop:** Stops the app remotely if needed.

#### 3. Live Playback Control & Head Tracking
While a video is active on the Quest, the Operator Console connects to the player's native remote control socket (`localabstract:ambiplayer_ctrl`) forwarded over ADB:
- **Play / Pause**, **−10s / +10s**, interactive **timeline scrub bar**, live `MM:SS / MM:SS` timecode.
- **Recenter:** Resets the viewer's forward yaw for both picture and spatial audio.
- **Exit to Menu:** Cleanly exits the OpenXR player session back to the 2D menu.
- **360° Head Orientation Compass:** Live yaw/pitch/roll readout showing where the viewer is looking.

#### 4. Tether-Free Wireless ADB
With the headset plugged in via USB and connected to the same Wi-Fi network as your computer, click **Wi-Fi ADB** in the top bar. The console runs `adb tcpip 5555` and connects to `<quest-ip>:5555` so you can unplug the cable and continue controlling playback remotely.

---

### Step 5 — Command-Line Workflow (`tools/prepare_video.sh`)

You can also run the media preparation pipeline directly from the command line. `AmbiPlayer 360` pairs each video inside `/sdcard/Movies/AmbiPlayer/` with a multichannel WAV sidecar of the same base name:

```text
/sdcard/Movies/AmbiPlayer/
├── my_concert_360.mp4
└── my_concert_360.ambix.wav
```

#### Case A — Local AmbiX 360° Video (1st / 2nd / 3rd order)
```bash
./tools/prepare_video.sh path/to/my_concert_360.mp4
```

#### Case B — Separate Video + Separate Spatial Audio File
```bash
./tools/prepare_video.sh \
  --audio path/to/mix_3rd_order.wav \
  --name Concert_Hall_360 \
  --check \
  path/to/video_only_360.mp4
```
- Pairs the video-only stream with the separate spatial audio file under a shared output name (`Concert_Hall_360.mp4` + `Concert_Hall_360.ambix.wav`).
- Resamples audio to `48000 Hz` if needed and runs `ambix_check.py`.

#### Case C — Local Facebook 360 / TBE Video
```bash
./tools/prepare_video.sh path/to/opera_fb360.mp4
```
- Detects 4+4 split tracks, 8-channel, or 10-channel TBE layouts automatically (dropping silent dummy head-locked tracks).
- Converts to 2nd-order AmbiX (9 ch, or 11 ch with active head-locked stereo) using Angelo Farina's inverse matrix.

#### Case D — YouTube 360° Video URL (with Spatial Audio)
```bash
./tools/prepare_video.sh "https://www.youtube.com/watch?v=jVC_oIjJetI"
```
- Uses `yt-dlp` with `youtube:player_client=web_embedded` to fetch the highest-resolution 360 stream alongside YouTube's native 4-channel Ambisonics audio (`itag 338`).
- Automatically detects YouTube's 16:9 **EAC (Equi-Angular Cubemap)** projection and converts it via `ffmpeg` (`v360=eac:equirect:w=3840:h=1920`) using Apple Silicon hardware acceleration (`hevc_videotoolbox`) or `libx265`/`libx264`.

#### Case E — Legacy 1st-Order FuMa Audio
```bash
./tools/prepare_video.sh --fuma path/to/legacy_fuma_360.mp4
```

#### Case F — Prepare Offline Without a Headset Connected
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
| `--audio <AUDIO_FILE>` | Separate spatial audio file to pair with the input video |
| `--name <OUTPUT_NAME>` | Custom sanitized base name for the output video + `.ambix.wav` pair |
| `--format auto\|ambix\|tbe` | Override audio layout detection (default: `auto`) |
| `--projection auto\|eac\|erp` | `auto` converts 16:9 EAC streams; `eac` forces EAC → 2:1 Equirectangular; `erp` forces stream copy |
| `--eac` | Shorthand for `--projection eac` |
| `--track <N>` | 0-based audio stream index to extract for AmbiX |
| `--fuma` | Convert 1st-order 4-ch FuMa (`WXYZ`) → AmbiX (`WYZX`, `+3 dB` W gain) |
| `--check` | Run `tools/ambix_check.py` on the generated sidecar |
| `--no-push` | Skip `adb push` and leave files in `tools/staging/` |
| `--serial <SERIAL>` | Target a specific ADB device serial |
| `--staging-dir <DIR>` | Override staging output directory |

---

### Step 6 — Verify Spatial Audio with `ambix_check.py`

You can also run the spatial audio sanity checker standalone on any `.ambix.wav` sidecar:

```bash
./tools/ambix_check.py tools/staging/my_concert_360.ambix.wav 30 5
```
This analyses the first `30` seconds in `5`-second windows and prints:
- **Active intensity direction** (`azimuth` and `elevation` from `W*X`, `W*Y`, `W*Z`; `+X` front, `+Y` left, `+Z` up).
- **Order-1 / Order-2 energy relative to W** (in a diffuse field with SN3D normalization, sums per order should be near `1.0`; for TBE sources, the `R` / ACN 6 channel is intentionally silent).
- **Per-channel dB levels relative to W** (`W, Y, Z, X, V, T, R, S, U`).

---

### Step 7 — Play & Navigate in VR

1. Put on your Quest and open **App Library → Unknown Sources → E-MUSE AmbiPlayer 360** (or launch directly from the Operator Console).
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
- **JDK 17 or 21** (e.g., `-Dorg.gradle.java.home=/opt/homebrew/opt/openjdk@21` or `JAVA_HOME=/opt/homebrew/opt/openjdk@21`)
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
├── assets/                        # Official E-MUSE SVG brand logos, mark & README screenshots
├── install_app.sh                 # ADB installer & /sdcard/Movies/AmbiPlayer setup
├── launch_ui.sh                   # Starts the local Operator Console web UI
├── setup_deps.sh                  # Clones Resonance Audio, Eigen 3.4.0, and PFFFT
├── LICENSE                        # GNU GPL v3.0
├── THIRD_PARTY_NOTICES.md         # Attributions for Resonance Audio, SADIE, OpenXR, Eigen, PFFFT
├── app/
│   ├── build.gradle.kts           # Android / NDK 27 / OpenXR prefab build config
│   └── src/main/
│       ├── AndroidManifest.xml    # 2D launcher + isolated `:xr` PlayerActivity
│       ├── res/drawable/          # E-MUSE VectorDrawable launcher icon & header mark
│       ├── java/com/quest360/ambiplayer/
│       │   ├── FileListActivity.kt   # Branded 2D media browser & permission prompt
│       │   └── PlayerActivity.kt     # NativeActivity subclass passing video/audio/start_mode
│       └── cpp/
│           ├── CMakeLists.txt        # Builds libambiplayer.so + ResonanceAudioStatic
│           ├── main.cpp              # android_main loop, async media open, transport & remote control
│           ├── RemoteControl.h/.cpp  # Abstract AF_UNIX command/telemetry server (ambiplayer_ctrl)
│           ├── XrApp.h / .cpp        # OpenXR session, Equirect2 layer, Touch controller input
│           ├── VideoPlayer.h / .cpp  # NDK AMediaExtractor / AMediaCodec frame pacing
│           ├── VideoBlitter.h / .cpp # GLES3 SurfaceTexture -> XR swapchain blit
│           ├── AudioEngine.h / .cpp  # Resonance Audio BinauralSurroundRenderer + AAudio clock
│           ├── WavReader.h / .cpp    # Multichannel PCM / IEEE-float WAV & RF64 reader
│           ├── HeadPose.h            # Lock-free shared head quaternion between XR & audio
│           └── Log.h                 # Android logcat macros
└── tools/
    ├── operator_ui.py             # Python 3 stdlib backend for the Operator Console
    ├── ui/
    │   ├── index.html             # Operator Console UI layout
    │   ├── styles.css             # Offline dark studio theme
    │   └── app.js                 # Live telemetry, library, transport & job polling
    ├── prepare_video.sh           # Ingestion, separate audio, YouTube/EAC conversion & push
    └── ambix_check.py             # Directional intensity & SN3D energy verifier
```

> **Tip for automated / scripted launching over ADB:** `PlayerActivity` is exported, so you can launch any video directly (optionally cued paused with `--es start_mode paused`):
> ```bash
> adb shell am start -n com.quest360.ambiplayer/.PlayerActivity \
>   --es video_path /sdcard/Movies/AmbiPlayer/my_video.mp4 \
>   --es audio_path /sdcard/Movies/AmbiPlayer/my_video.ambix.wav \
>   --es start_mode paused
> ```

---

## Troubleshooting

- **`adb: no devices/emulators found` or `unauthorized`:** Ensure Developer Mode is enabled in the Meta Horizon mobile app, use a USB-C data cable, and accept the **Allow USB debugging** prompt inside the headset.
- **Operator Console shows `Idle` during playback:** Make sure you installed **v0.2.0+** of `AmbiPlayer.apk` (which includes the native `localabstract:ambiplayer_ctrl` remote control socket).
- **360° video looks split into cube tiles or has warped seams:** The source video is likely in YouTube **EAC (Equi-Angular Cubemap)** projection rather than 2:1 Equirectangular. Re-run with **Force EAC Cubemap** (or `./tools/prepare_video.sh --eac <video>`).
- **Brief *"App not responding"* popup when switching videos:** Always exit playback cleanly using the **B** / **Y** controller button or the Operator Console's **Exit to Menu** button before selecting another video.
- **Video plays silently (`[no ambisonics]` / `[No Audio]`):** Verify that `<name>.ambix.wav` sits in `/sdcard/Movies/AmbiPlayer/` with the exact same base filename as the video file.

---

## License & Acknowledgments

Developed for and branded by [**E-MUSE**](https://e-muse.it).
This project is licensed under the **GNU General Public License v3.0** — see [`LICENSE`](LICENSE) for full terms and [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) for third-party licenses and attributions.
