#!/usr/bin/env python3
"""Local web-based Operator Console for QuestAmbiPlayer (AmbiPlayer 360).

Layers:
  1. AdbClient           - device discovery, library management, app launch, wireless ADB.
  2. RemoteControlClient - TCP-forwarded control channel to localabstract:ambiplayer_ctrl.
  3. MediaHelper /
     PrepareJobManager   - native file picker, ffprobe inspection, prepare_video.sh runner.
  4. OperatorHttpServer  - stdlib ThreadingHTTPServer serving the static UI and JSON API.

Uses only the Python 3 standard library (no pip packages required).
"""
from __future__ import annotations

import argparse
from enum import Enum
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import mimetypes
import os
from pathlib import Path
import re
import shlex
import shutil
import socket
import subprocess
import sys
import threading
import time
from typing import Any
from urllib.parse import parse_qs, urlparse
import webbrowser

# ==============================================================================
# Constants & Enums
# ==============================================================================

DEFAULT_HOST = "127.0.0.1"
DEFAULT_PORT = 8760
LOCAL_CTRL_PORT = 18765
WIRELESS_ADB_PORT = 5555

DEVICE_MEDIA_DIR = "/sdcard/Movies/AmbiPlayer"
APP_PACKAGE = "com.quest360.ambiplayer"
MENU_ACTIVITY = f"{APP_PACKAGE}/.FileListActivity"
PLAYER_ACTIVITY = f"{APP_PACKAGE}/.PlayerActivity"
REMOTE_SOCKET_NAME = "ambiplayer_ctrl"

SIDECAR_SUFFIX = ".ambix.wav"
VIDEO_EXTENSIONS = {".mp4", ".mov", ".mkv"}
AUDIO_EXTENSIONS = {".wav", ".rf64", ".w64", ".flac", ".ogg", ".opus", ".m4a", ".aac", ".mp4", ".mkv", ".mov"}
AMBIX_CHANNEL_COUNTS = {4, 6, 9, 11, 16, 18}

ADB_TIMEOUT_SEC = 10.0
ADB_INSTALL_TIMEOUT_SEC = 120.0
CTRL_TIMEOUT_SEC = 0.45
WIRELESS_SETTLE_SEC = 1.5
EXIT_POLL_TIMEOUT_SEC = 1.2
EXIT_POLL_INTERVAL_SEC = 0.1
MAX_LOG_LINES = 2000
MAX_REQUEST_BYTES = 1 * 1024 * 1024

SCRIPT_DIR = Path(__file__).resolve().parent
PROJECT_ROOT = SCRIPT_DIR.parent
UI_DIR = SCRIPT_DIR / "ui"
ASSETS_DIR = PROJECT_ROOT / "assets"
ASSETS_PREFIX = "/assets/"
UTF8_MIME_TYPES = {"application/javascript", "image/svg+xml"}
PREPARE_SCRIPT = SCRIPT_DIR / "prepare_video.sh"
DEFAULT_APK_PATH = PROJECT_ROOT / "AmbiPlayer.apk"
FALLBACK_APK_PATH = PROJECT_ROOT / "app" / "build" / "outputs" / "apk" / "debug" / "app-debug.apk"

EXTRA_VIDEO_PATH = "video_path"
EXTRA_AUDIO_PATH = "audio_path"
EXTRA_START_MODE = "start_mode"

SDK_CANDIDATE_DIRS = (
    os.environ.get("ANDROID_HOME", ""),
    os.environ.get("ANDROID_SDK_ROOT", ""),
    str(Path.home() / "Library" / "Android" / "sdk"),
)


class SourceMode(Enum):
    EMBEDDED = "embedded"
    SEPARATE = "separate"
    YOUTUBE = "youtube"


class AudioFormatMode(Enum):
    AUTO = "auto"
    AMBIX = "ambix"
    TBE = "tbe"
    FUMA = "fuma"


class ProjectionMode(Enum):
    AUTO = "auto"
    EAC = "eac"
    ERP = "erp"


class StartMode(Enum):
    PLAYING = "playing"
    PAUSED = "paused"


class ControlAction(Enum):
    PLAY = "play"
    PAUSE = "pause"
    TOGGLE = "toggle"
    SEEK = "seek"
    SEEK_REL = "seek_rel"
    RECENTER = "recenter"
    EXIT = "exit"


class FilePickKind(Enum):
    VIDEO = "video"
    AUDIO = "audio"


class PushPolicy(Enum):
    PUSH = "push"
    LOCAL_ONLY = "local_only"


class CheckPolicy(Enum):
    RUN_CHECK = "run_check"
    SKIP_CHECK = "skip_check"


class JobState(Enum):
    IDLE = "idle"
    RUNNING = "running"
    DONE = "done"
    FAILED = "failed"
    CANCELLED = "cancelled"


# ==============================================================================
# Binary Discovery & Validation Helpers
# ==============================================================================


def find_binary(name: str, extra_paths: tuple[str, ...] = ()) -> str | None:
    """Resolve an executable from PATH or common macOS/Linux install paths."""
    found = shutil.which(name)
    if found:
        return found

    for candidate in extra_paths:
        if candidate and os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            return candidate
    return None


def locate_adb() -> str | None:
    extras = tuple(
        os.path.join(base, "platform-tools", "adb") for base in SDK_CANDIDATE_DIRS if base
    ) + ("/opt/homebrew/bin/adb", "/usr/local/bin/adb", "/usr/bin/adb")
    return find_binary("adb", extras)


def locate_ffprobe() -> str | None:
    return find_binary("ffprobe", ("/opt/homebrew/bin/ffprobe", "/usr/local/bin/ffprobe", "/usr/bin/ffprobe"))


def locate_apk() -> Path | None:
    if DEFAULT_APK_PATH.is_file():
        return DEFAULT_APK_PATH
    if FALLBACK_APK_PATH.is_file():
        return FALLBACK_APK_PATH
    return None


def validate_media_basename(name: str) -> str:
    """Ensure a Quest media filename cannot traverse outside DEVICE_MEDIA_DIR."""
    cleaned = name.strip()
    if not cleaned or "/" in cleaned or "\\" in cleaned or ".." in cleaned:
        raise ValueError("Invalid media filename")
    return cleaned


def parse_enum(enum_cls: type[Enum], raw: Any, default: Enum) -> Enum:
    if raw is None:
        return default
    try:
        return enum_cls(str(raw).strip().lower())
    except ValueError:
        raise ValueError(f"Invalid {enum_cls.__name__}: {raw}")


# ==============================================================================
# Layer 1: AdbClient
# ==============================================================================


class AdbClient:
    """Thin wrapper around the adb CLI for Quest discovery, media, and launch."""

    def __init__(self, adb_bin: str | None) -> None:
        self.adb_bin = adb_bin

    def _require_adb(self) -> str:
        if not self.adb_bin:
            raise RuntimeError("adb not found. Install Android Platform Tools and restart.")
        return self.adb_bin

    def _run(
        self,
        args: list[str],
        serial: str | None = None,
        timeout: float = ADB_TIMEOUT_SEC,
    ) -> subprocess.CompletedProcess[str]:
        adb = self._require_adb()
        cmd = [adb]
        if serial:
            cmd.extend(["-s", serial])
        cmd.extend(args)
        return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, check=False)

    def list_devices(self) -> list[dict[str, str]]:
        if not self.adb_bin:
            return []

        proc = self._run(["devices", "-l"])
        if proc.returncode != 0:
            return []

        devices: list[dict[str, str]] = []
        for raw_line in proc.stdout.splitlines()[1:]:
            line = raw_line.strip()
            if not line:
                continue

            parts = line.split()
            if len(parts) < 2:
                continue

            serial, state = parts[0], parts[1]
            model = ""
            for token in parts[2:]:
                if token.startswith("model:"):
                    model = token.split(":", 1)[1].replace("_", " ")
                    break

            devices.append({
                "serial": serial,
                "state": state,
                "model": model or "Android Device",
                "transport": "wifi" if ":" in serial else "usb",
            })
        return devices

    def get_device_details(self, serial: str) -> dict[str, Any]:
        details: dict[str, Any] = {
            "battery": None,
            "ip": None,
            "appInstalled": False,
            "foreground": "idle",
        }

        battery_proc = self._run(["shell", "dumpsys", "battery"], serial=serial)
        if battery_proc.returncode == 0:
            match = re.search(r"level:\s*(\d+)", battery_proc.stdout)
            if match:
                details["battery"] = int(match.group(1))

        ip_proc = self._run(["shell", "ip", "route"], serial=serial)
        if ip_proc.returncode == 0:
            match = re.search(r"src\s+(\d+\.\d+\.\d+\.\d+)", ip_proc.stdout)
            if match:
                details["ip"] = match.group(1)

        pkg_proc = self._run(["shell", "pm", "path", APP_PACKAGE], serial=serial)
        details["appInstalled"] = pkg_proc.returncode == 0 and "package:" in pkg_proc.stdout

        fg_proc = self._run(
            ["shell", "dumpsys activity activities | grep -E 'topResumedActivity|mResumedActivity' | head -n 3"],
            serial=serial,
        )
        if fg_proc.returncode == 0:
            out = fg_proc.stdout
            if PLAYER_ACTIVITY in out or f"{APP_PACKAGE}/.PlayerActivity" in out:
                details["foreground"] = "player"
            elif MENU_ACTIVITY in out or f"{APP_PACKAGE}/.FileListActivity" in out:
                details["foreground"] = "menu"

        return details

    def list_media(self, serial: str) -> list[dict[str, Any]]:
        self._run(["shell", f"mkdir -p {shlex.quote(DEVICE_MEDIA_DIR)}"], serial=serial)
        proc = self._run(["shell", f"ls -l {shlex.quote(DEVICE_MEDIA_DIR)}"], serial=serial)
        if proc.returncode != 0:
            return []

        files: dict[str, int] = {}
        for raw_line in proc.stdout.splitlines():
            line = raw_line.strip()
            if not line or line.startswith("total ") or line.startswith("d"):
                continue

            # Standard Android toybox ls -l: perms links owner group size date time filename...
            parts = line.split(None, 7)
            if len(parts) < 8:
                continue

            try:
                size_bytes = int(parts[4])
            except ValueError:
                continue

            filename = parts[7]
            files[filename] = size_bytes

        entries: list[dict[str, Any]] = []
        for filename in sorted(files.keys(), key=lambda s: s.lower()):
            path_obj = Path(filename)
            if path_obj.suffix.lower() not in VIDEO_EXTENSIONS:
                continue

            stem = path_obj.stem
            sidecar_name = f"{stem}{SIDECAR_SUFFIX}"
            has_sidecar = sidecar_name in files
            entries.append({
                "name": filename,
                "stem": stem,
                "videoBytes": files[filename],
                "sidecarName": sidecar_name if has_sidecar else None,
                "sidecarBytes": files.get(sidecar_name, 0),
                "hasAmbisonics": has_sidecar,
            })
        return entries

    def delete_media(self, serial: str, video_name: str) -> dict[str, Any]:
        safe_name = validate_media_basename(video_name)
        stem = Path(safe_name).stem
        sidecar_name = f"{stem}{SIDECAR_SUFFIX}"

        video_path = f"{DEVICE_MEDIA_DIR}/{safe_name}"
        sidecar_path = f"{DEVICE_MEDIA_DIR}/{sidecar_name}"

        cmd = f"rm -f {shlex.quote(video_path)} {shlex.quote(sidecar_path)}"
        proc = self._run(["shell", cmd], serial=serial)
        if proc.returncode != 0:
            raise RuntimeError(proc.stderr.strip() or proc.stdout.strip() or "Failed to delete files")
        return {"deleted": [safe_name, sidecar_name]}

    def install_apk(self, serial: str) -> dict[str, Any]:
        apk_path = locate_apk()
        if not apk_path:
            raise RuntimeError(
                "AmbiPlayer.apk not found. Download it from GitHub Releases or build with ./gradlew assembleDebug."
            )

        proc = self._run(["install", "-r", str(apk_path)], serial=serial, timeout=ADB_INSTALL_TIMEOUT_SEC)
        if proc.returncode != 0:
            raise RuntimeError(proc.stderr.strip() or proc.stdout.strip() or "APK installation failed")

        self._run(["shell", f"mkdir -p {shlex.quote(DEVICE_MEDIA_DIR)}"], serial=serial)
        return {"apk": apk_path.name, "output": proc.stdout.strip()}

    def enable_wireless_adb(self, serial: str) -> dict[str, Any]:
        details = self.get_device_details(serial)
        ip_addr = details.get("ip")
        if not ip_addr:
            raise RuntimeError("Could not determine Quest Wi-Fi IP. Ensure the headset is connected to Wi-Fi.")

        tcp_proc = self._run(["tcpip", str(WIRELESS_ADB_PORT)], serial=serial)
        if tcp_proc.returncode != 0:
            raise RuntimeError(tcp_proc.stderr.strip() or "adb tcpip failed")

        # Give adbd a moment to restart listening on TCP before connecting
        time.sleep(WIRELESS_SETTLE_SEC)

        wireless_serial = f"{ip_addr}:{WIRELESS_ADB_PORT}"
        conn_proc = self._run(["connect", wireless_serial])
        if conn_proc.returncode != 0:
            raise RuntimeError(conn_proc.stderr.strip() or conn_proc.stdout.strip() or "adb connect failed")

        return {
            "wirelessSerial": wireless_serial,
            "ip": ip_addr,
            "output": conn_proc.stdout.strip(),
        }

    def launch_menu(self, serial: str) -> dict[str, Any]:
        proc = self._run(["shell", "am", "start", "-n", MENU_ACTIVITY], serial=serial)
        if proc.returncode != 0:
            raise RuntimeError(proc.stderr.strip() or proc.stdout.strip() or "Failed to launch menu")
        return {"output": proc.stdout.strip()}

    def force_stop(self, serial: str) -> dict[str, Any]:
        proc = self._run(["shell", "am", "force-stop", APP_PACKAGE], serial=serial)
        if proc.returncode != 0:
            raise RuntimeError(proc.stderr.strip() or "Failed to stop app")
        return {"output": "Stopped"}

    def launch_video(
        self,
        serial: str,
        video_name: str,
        start_mode: StartMode,
        remote_client: "RemoteControlClient",
    ) -> dict[str, Any]:
        safe_name = validate_media_basename(video_name)
        stem = Path(safe_name).stem
        video_path = f"{DEVICE_MEDIA_DIR}/{safe_name}"
        sidecar_path = f"{DEVICE_MEDIA_DIR}/{stem}{SIDECAR_SUFFIX}"

        check_proc = self._run(
            ["shell", f"test -f {shlex.quote(sidecar_path)} && echo YES || echo NO"],
            serial=serial,
        )
        audio_arg = sidecar_path if "YES" in check_proc.stdout else ""

        # Cleanly exit an active VR session first so OpenXR shuts down without an ANR dialog
        if remote_client.get_status(serial) is not None:
            remote_client.execute_action(serial, ControlAction.EXIT)
            deadline = time.monotonic() + EXIT_POLL_TIMEOUT_SEC
            while time.monotonic() < deadline:
                time.sleep(EXIT_POLL_INTERVAL_SEC)
                if remote_client.get_status(serial) is None:
                    break

        shell_cmd = (
            f"am start -n {shlex.quote(PLAYER_ACTIVITY)}"
            f" --es {EXTRA_VIDEO_PATH} {shlex.quote(video_path)}"
            f" --es {EXTRA_AUDIO_PATH} {shlex.quote(audio_arg)}"
            f" --es {EXTRA_START_MODE} {shlex.quote(start_mode.value)}"
        )
        proc = self._run(["shell", shell_cmd], serial=serial)
        if proc.returncode != 0:
            raise RuntimeError(proc.stderr.strip() or proc.stdout.strip() or "Failed to launch video")

        return {
            "video": safe_name,
            "hasAmbisonics": bool(audio_arg),
            "startMode": start_mode.value,
        }


# ==============================================================================
# Layer 2: RemoteControlClient
# ==============================================================================


class RemoteControlClient:
    """Thread-safe client talking to the app's abstract Unix socket over ADB forward."""

    def __init__(self, adb: AdbClient, local_port: int = LOCAL_CTRL_PORT) -> None:
        self.adb = adb
        self.local_port = local_port
        self._forwarded_serial: str | None = None
        self._lock = threading.Lock()

    def _ensure_forward(self, serial: str) -> bool:
        if not self.adb.adb_bin:
            return False
        if self._forwarded_serial == serial:
            return True

        proc = self.adb._run(
            ["forward", f"tcp:{self.local_port}", f"localabstract:{REMOTE_SOCKET_NAME}"],
            serial=serial,
            timeout=3.0,
        )
        if proc.returncode != 0:
            self._forwarded_serial = None
            return False

        self._forwarded_serial = serial
        return True

    def _roundtrip(self, wire_command: str) -> dict[str, Any] | None:
        with socket.create_connection((DEFAULT_HOST, self.local_port), timeout=CTRL_TIMEOUT_SEC) as sock:
            sock.settimeout(CTRL_TIMEOUT_SEC)
            sock.sendall((wire_command + "\n").encode("utf-8"))

            chunks: list[bytes] = []
            while True:
                data = sock.recv(4096)
                if not data:
                    break
                chunks.append(data)
                if b"\n" in data:
                    break

        raw = b"".join(chunks).decode("utf-8", errors="replace").strip()
        if not raw:
            return None
        return json.loads(raw.splitlines()[0])

    def send_command(self, serial: str, wire_command: str) -> dict[str, Any] | None:
        with self._lock:
            if not self._ensure_forward(serial):
                return None

            try:
                return self._roundtrip(wire_command)
            except (OSError, json.JSONDecodeError):
                # Re-establish forward once in case the device reconnected
                self._forwarded_serial = None
                if not self._ensure_forward(serial):
                    return None
                try:
                    return self._roundtrip(wire_command)
                except (OSError, json.JSONDecodeError):
                    return None

    def get_status(self, serial: str) -> dict[str, Any] | None:
        return self.send_command(serial, "STATUS")

    def execute_action(self, serial: str, action: ControlAction, value_ms: int = 0) -> dict[str, Any]:
        wire_map = {
            ControlAction.PLAY: "PLAY",
            ControlAction.PAUSE: "PAUSE",
            ControlAction.TOGGLE: "TOGGLE",
            ControlAction.SEEK: f"SEEK {int(value_ms)}",
            ControlAction.SEEK_REL: f"SEEK_REL {int(value_ms)}",
            ControlAction.RECENTER: "RECENTER",
            ControlAction.EXIT: "EXIT",
        }
        reply = self.send_command(serial, wire_map[action])
        if reply is None:
            raise RuntimeError("Player is not currently active on the headset.")
        return reply


# ==============================================================================
# Layer 3: MediaHelper & PrepareJobManager
# ==============================================================================


def pick_local_file(kind: FilePickKind) -> dict[str, Any]:
    """Open a native OS file picker without copying large media files."""
    prompt = "Select 360 video file" if kind == FilePickKind.VIDEO else "Select spatial audio file"

    # macOS native picker via osascript
    if sys.platform == "darwin" and shutil.which("osascript"):
        script = f'POSIX path of (choose file with prompt "{prompt}")'
        proc = subprocess.run(["osascript", "-e", script], capture_output=True, text=True, check=False)
        if proc.returncode != 0:
            return {"cancelled": True}
        selected = proc.stdout.strip()
        return {"path": selected, "cancelled": not selected}

    # Linux native pickers
    if shutil.which("zenity"):
        proc = subprocess.run(
            ["zenity", "--file-selection", f"--title={prompt}"],
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            return {"cancelled": True}
        return {"path": proc.stdout.strip(), "cancelled": False}

    if shutil.which("kdialog"):
        proc = subprocess.run(
            ["kdialog", "--getopenfilename", str(Path.home())],
            capture_output=True,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            return {"cancelled": True}
        return {"path": proc.stdout.strip(), "cancelled": False}

    # Cross-platform fallback via tkinter when installed
    try:
        import tkinter as tk
        from tkinter import filedialog

        root = tk.Tk()
        root.withdraw()
        root.attributes("-topmost", True)
        selected = filedialog.askopenfilename(title=prompt)
        root.destroy()
        return {"path": selected, "cancelled": not selected}
    except Exception as exc:
        raise RuntimeError(f"No native file picker available ({exc}). Paste the file path manually.")


def probe_local_file(path_str: str) -> dict[str, Any]:
    """Inspect a local video or audio file via ffprobe JSON output."""
    path = Path(path_str).expanduser()
    if not path.is_file():
        raise FileNotFoundError(f"File not found: {path}")

    ffprobe_bin = locate_ffprobe()
    if not ffprobe_bin:
        raise RuntimeError("ffprobe not found. Install ffmpeg.")

    proc = subprocess.run(
        [ffprobe_bin, "-v", "error", "-print_format", "json", "-show_format", "-show_streams", str(path)],
        capture_output=True,
        text=True,
        timeout=15.0,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(proc.stderr.strip() or "ffprobe failed to inspect file")

    data = json.loads(proc.stdout)
    streams = data.get("streams", [])
    fmt = data.get("format", {})

    video_info: dict[str, Any] | None = None
    audio_streams: list[dict[str, Any]] = []
    audio_index = 0

    for stream in streams:
        codec_type = stream.get("codec_type")
        if codec_type == "video" and video_info is None:
            width = int(stream.get("width") or 0)
            height = int(stream.get("height") or 0)
            is_16_9 = width > 0 and height > 0 and (width * 9 == height * 16)
            is_2_1 = width > 0 and height > 0 and (width == height * 2)
            video_info = {
                "codec": stream.get("codec_name", ""),
                "width": width,
                "height": height,
                "projectionHint": "eac_likely" if is_16_9 else ("equirectangular" if is_2_1 else "unknown"),
            }
            continue

        if codec_type == "audio":
            channels = int(stream.get("channels") or 0)
            audio_streams.append({
                "index": audio_index,
                "codec": stream.get("codec_name", ""),
                "channels": channels,
                "sampleRate": int(stream.get("sample_rate") or 0),
                "isAmbiXCount": channels in AMBIX_CHANNEL_COUNTS,
            })
            audio_index += 1

    duration_sec = 0.0
    try:
        duration_sec = float(fmt.get("duration") or 0.0)
    except ValueError:
        duration_sec = 0.0

    # Derive a concise spatial layout hint matching prepare_video.sh rules
    channel_list = [s["channels"] for s in audio_streams]
    layout_hint = "none"
    if len(channel_list) >= 2 and channel_list[0] == 4 and channel_list[1] == 4:
        layout_hint = "tbe_split_4_4"
    elif channel_list and channel_list[0] == 8:
        layout_hint = "tbe_8ch"
    elif channel_list and channel_list[0] == 10:
        layout_hint = "tbe_10ch"
    elif any(c in AMBIX_CHANNEL_COUNTS for c in channel_list):
        layout_hint = "ambix"
    elif channel_list:
        layout_hint = "non_standard"

    return {
        "path": str(path.resolve()),
        "name": path.name,
        "sizeBytes": path.stat().st_size,
        "durationSec": round(duration_sec, 2),
        "video": video_info,
        "audioStreams": audio_streams,
        "layoutHint": layout_hint,
    }


class PrepareJobManager:
    """Runs one prepare_video.sh job at a time and streams live log lines."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._proc: subprocess.Popen[str] | None = None
        self._state = JobState.IDLE
        self._logs: list[str] = []
        self._return_code: int | None = None
        self._summary = ""
        self._started_at = 0.0
        self._finished_at = 0.0
        self._cancelled = False

    def start_job(
        self,
        source_mode: SourceMode,
        video_input: str,
        audio_input: str,
        output_name: str,
        audio_format: AudioFormatMode,
        projection: ProjectionMode,
        track_index: str,
        push_policy: PushPolicy,
        check_policy: CheckPolicy,
        serial: str,
    ) -> dict[str, Any]:
        with self._lock:
            if self._state == JobState.RUNNING:
                raise RuntimeError("A media preparation job is already running.")

            cmd = self._build_command(
                source_mode=source_mode,
                video_input=video_input,
                audio_input=audio_input,
                output_name=output_name,
                audio_format=audio_format,
                projection=projection,
                track_index=track_index,
                push_policy=push_policy,
                check_policy=check_policy,
                serial=serial,
            )

            self._state = JobState.RUNNING
            self._logs = [f"$ {' '.join(shlex.quote(arg) for arg in cmd)}"]
            self._return_code = None
            self._summary = "Running prepare_video.sh..."
            self._started_at = time.time()
            self._finished_at = 0.0
            self._cancelled = False

            env = os.environ.copy()
            env["PYTHONUNBUFFERED"] = "1"
            self._proc = subprocess.Popen(
                cmd,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
                env=env,
            )

        thread = threading.Thread(target=self._reader_worker, args=(self._proc,), daemon=True)
        thread.start()
        return self.get_state(since_index=0)

    def _build_command(
        self,
        source_mode: SourceMode,
        video_input: str,
        audio_input: str,
        output_name: str,
        audio_format: AudioFormatMode,
        projection: ProjectionMode,
        track_index: str,
        push_policy: PushPolicy,
        check_policy: CheckPolicy,
        serial: str,
    ) -> list[str]:
        if not PREPARE_SCRIPT.is_file():
            raise RuntimeError(f"Missing script: {PREPARE_SCRIPT}")

        cleaned_video = video_input.strip()
        if not cleaned_video:
            raise ValueError("Video file path or YouTube URL is required.")

        cmd: list[str] = ["bash", str(PREPARE_SCRIPT)]

        if source_mode == SourceMode.SEPARATE:
            cleaned_audio = audio_input.strip()
            if not cleaned_audio:
                raise ValueError("Separate audio file path is required in Separate mode.")
            cmd.extend(["--audio", cleaned_audio])

        if output_name.strip():
            cmd.extend(["--name", output_name.strip()])

        if audio_format == AudioFormatMode.FUMA:
            cmd.extend(["--format", "ambix", "--fuma"])
        elif audio_format != AudioFormatMode.AUTO:
            cmd.extend(["--format", audio_format.value])

        if projection != ProjectionMode.AUTO:
            cmd.extend(["--projection", projection.value])

        if track_index.strip():
            if not track_index.strip().isdigit():
                raise ValueError("Audio track index must be a non-negative integer.")
            cmd.extend(["--track", track_index.strip()])

        if check_policy == CheckPolicy.RUN_CHECK:
            cmd.append("--check")

        if push_policy == PushPolicy.LOCAL_ONLY:
            cmd.append("--no-push")
        elif serial.strip():
            cmd.extend(["--serial", serial.strip()])

        cmd.append(cleaned_video)
        return cmd

    def _reader_worker(self, proc: subprocess.Popen[str]) -> None:
        if proc.stdout:
            for line in proc.stdout:
                self._append_log(line.rstrip("\n"))

        rc = proc.wait()
        with self._lock:
            self._proc = None
            self._return_code = rc
            self._finished_at = time.time()
            if self._cancelled:
                self._state = JobState.CANCELLED
                self._summary = "Job cancelled."
            elif rc == 0:
                self._state = JobState.DONE
                self._summary = "Preparation completed successfully."
            else:
                self._state = JobState.FAILED
                self._summary = f"Preparation failed (exit code {rc})."

    def _append_log(self, line: str) -> None:
        with self._lock:
            self._logs.append(line)
            if len(self._logs) > MAX_LOG_LINES:
                self._logs = self._logs[-MAX_LOG_LINES:]

    def get_state(self, since_index: int = 0) -> dict[str, Any]:
        with self._lock:
            start = max(0, min(since_index, len(self._logs)))
            return {
                "state": self._state.value,
                "returnCode": self._return_code,
                "summary": self._summary,
                "startedAt": self._started_at,
                "finishedAt": self._finished_at,
                "nextIndex": len(self._logs),
                "lines": self._logs[start:],
            }

    def cancel_job(self) -> dict[str, Any]:
        with self._lock:
            if self._proc is None or self._state != JobState.RUNNING:
                return {"cancelled": False}
            self._cancelled = True
            self._proc.terminate()
            self._logs.append("[operator] Cancellation requested...")
            return {"cancelled": True}


# ==============================================================================
# Layer 4: OperatorHttpServer
# ==============================================================================


class OperatorContext:
    def __init__(self) -> None:
        self.adb = AdbClient(locate_adb())
        self.remote = RemoteControlClient(self.adb)
        self.jobs = PrepareJobManager()


def make_handler(ctx: OperatorContext) -> type[BaseHTTPRequestHandler]:
    class OperatorHandler(BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *args: Any) -> None:
            # Keep terminal output quiet during routine status polling
            return

        def _send_json(self, payload: dict[str, Any], status: HTTPStatus = HTTPStatus.OK) -> None:
            body = json.dumps(payload).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def _send_error_json(self, message: str, status: HTTPStatus = HTTPStatus.BAD_REQUEST) -> None:
            self._send_json({"ok": False, "error": message}, status=status)

        def _read_json(self) -> dict[str, Any]:
            length_raw = self.headers.get("Content-Length", "0")
            try:
                length = int(length_raw)
            except ValueError:
                raise ValueError("Invalid Content-Length header")

            if length < 0 or length > MAX_REQUEST_BYTES:
                raise ValueError("Request body size out of bounds")
            if length == 0:
                return {}

            raw = self.rfile.read(length).decode("utf-8")
            parsed = json.loads(raw)
            if not isinstance(parsed, dict):
                raise ValueError("Expected JSON object")
            return parsed

        def _serve_static(self, base_dir: Path, rel_path: str) -> None:
            resolved_base = base_dir.resolve()
            target = (resolved_base / rel_path.lstrip("/")).resolve()
            try:
                target.relative_to(resolved_base)
            except ValueError:
                self._send_error_json("Not found", HTTPStatus.NOT_FOUND)
                return

            if not target.is_file():
                self._send_error_json("Not found", HTTPStatus.NOT_FOUND)
                return

            content_type, _ = mimetypes.guess_type(str(target))
            mime = content_type or "application/octet-stream"
            if mime.startswith("text/") or mime in UTF8_MIME_TYPES:
                header_type = f"{mime}; charset=utf-8"
            else:
                header_type = mime

            body = target.read_bytes()
            self.send_response(HTTPStatus.OK)
            self.send_header("Content-Type", header_type)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self) -> None:
            parsed = urlparse(self.path)
            path = parsed.path
            query = parse_qs(parsed.query)

            try:
                if path in ("/", "/index.html"):
                    self._serve_static(UI_DIR, "index.html")
                    return
                if path in ("/styles.css", "/app.js"):
                    self._serve_static(UI_DIR, path.lstrip("/"))
                    return
                if path.startswith(ASSETS_PREFIX):
                    self._serve_static(ASSETS_DIR, path[len(ASSETS_PREFIX):])
                    return

                if path == "/api/devices":
                    devices = ctx.adb.list_devices()
                    for dev in devices:
                        if dev["state"] == "device":
                            dev.update(ctx.adb.get_device_details(dev["serial"]))
                    self._send_json({
                        "ok": True,
                        "adbAvailable": bool(ctx.adb.adb_bin),
                        "ffprobeAvailable": bool(locate_ffprobe()),
                        "apkAvailable": bool(locate_apk()),
                        "devices": devices,
                    })
                    return

                if path == "/api/status":
                    serial = query.get("serial", [""])[0].strip()
                    if not serial:
                        self._send_json({"ok": True, "playerActive": False, "foreground": "none"})
                        return
                    status = ctx.remote.get_status(serial)
                    if status is not None:
                        self._send_json({"ok": True, "playerActive": True, "status": status})
                        return
                    self._send_json({"ok": True, "playerActive": False, "status": None})
                    return

                if path == "/api/media":
                    serial = query.get("serial", [""])[0].strip()
                    if not serial:
                        self._send_error_json("Missing serial parameter")
                        return
                    self._send_json({"ok": True, "items": ctx.adb.list_media(serial)})
                    return

                if path == "/api/prepare/status":
                    since_raw = query.get("since", ["0"])[0]
                    since = int(since_raw) if since_raw.isdigit() else 0
                    self._send_json({"ok": True, **ctx.jobs.get_state(since)})
                    return

                self._send_error_json("Not found", HTTPStatus.NOT_FOUND)
            except Exception as exc:
                self._send_error_json(str(exc), HTTPStatus.INTERNAL_SERVER_ERROR)

        def do_DELETE(self) -> None:
            parsed = urlparse(self.path)
            if parsed.path != "/api/media":
                self._send_error_json("Not found", HTTPStatus.NOT_FOUND)
                return

            try:
                query = parse_qs(parsed.query)
                serial = query.get("serial", [""])[0].strip()
                name = query.get("name", [""])[0].strip()
                if not serial or not name:
                    self._send_error_json("Missing serial or name parameter")
                    return
                result = ctx.adb.delete_media(serial, name)
                self._send_json({"ok": True, **result})
            except ValueError as exc:
                self._send_error_json(str(exc), HTTPStatus.BAD_REQUEST)
            except Exception as exc:
                self._send_error_json(str(exc), HTTPStatus.INTERNAL_SERVER_ERROR)

        def do_POST(self) -> None:
            path = urlparse(self.path).path
            try:
                body = self._read_json()

                if path == "/api/adb/wireless":
                    serial = str(body.get("serial", "")).strip()
                    if not serial:
                        self._send_error_json("Missing serial")
                        return
                    self._send_json({"ok": True, **ctx.adb.enable_wireless_adb(serial)})
                    return

                if path == "/api/adb/install":
                    serial = str(body.get("serial", "")).strip()
                    if not serial:
                        self._send_error_json("Missing serial")
                        return
                    self._send_json({"ok": True, **ctx.adb.install_apk(serial)})
                    return

                if path == "/api/app/launch-menu":
                    serial = str(body.get("serial", "")).strip()
                    if not serial:
                        self._send_error_json("Missing serial")
                        return
                    self._send_json({"ok": True, **ctx.adb.launch_menu(serial)})
                    return

                if path == "/api/app/force-stop":
                    serial = str(body.get("serial", "")).strip()
                    if not serial:
                        self._send_error_json("Missing serial")
                        return
                    self._send_json({"ok": True, **ctx.adb.force_stop(serial)})
                    return

                if path == "/api/app/launch-video":
                    serial = str(body.get("serial", "")).strip()
                    name = str(body.get("name", "")).strip()
                    start_mode = parse_enum(StartMode, body.get("startMode"), StartMode.PLAYING)
                    if not serial or not name:
                        self._send_error_json("Missing serial or name")
                        return
                    result = ctx.adb.launch_video(serial, name, start_mode, ctx.remote)
                    self._send_json({"ok": True, **result})
                    return

                if path == "/api/control":
                    serial = str(body.get("serial", "")).strip()
                    action = parse_enum(ControlAction, body.get("action"), ControlAction.TOGGLE)
                    value_ms = int(body.get("valueMs", 0) or 0)
                    if not serial:
                        self._send_error_json("Missing serial")
                        return
                    reply = ctx.remote.execute_action(serial, action, value_ms)
                    self._send_json({"ok": True, "reply": reply})
                    return

                if path == "/api/fs/pick":
                    kind = parse_enum(FilePickKind, body.get("kind"), FilePickKind.VIDEO)
                    self._send_json({"ok": True, **pick_local_file(kind)})
                    return

                if path == "/api/fs/probe":
                    file_path = str(body.get("path", "")).strip()
                    if not file_path:
                        self._send_error_json("Missing path")
                        return
                    self._send_json({"ok": True, "probe": probe_local_file(file_path)})
                    return

                if path == "/api/prepare":
                    source_mode = parse_enum(SourceMode, body.get("mode"), SourceMode.EMBEDDED)
                    audio_format = parse_enum(AudioFormatMode, body.get("format"), AudioFormatMode.AUTO)
                    projection = parse_enum(ProjectionMode, body.get("projection"), ProjectionMode.AUTO)
                    push_policy = PushPolicy.PUSH if body.get("push", True) else PushPolicy.LOCAL_ONLY
                    check_policy = CheckPolicy.RUN_CHECK if body.get("runCheck", False) else CheckPolicy.SKIP_CHECK
                    state = ctx.jobs.start_job(
                        source_mode=source_mode,
                        video_input=str(body.get("videoInput", "")),
                        audio_input=str(body.get("audioInput", "")),
                        output_name=str(body.get("outputName", "")),
                        audio_format=audio_format,
                        projection=projection,
                        track_index=str(body.get("track", "")),
                        push_policy=push_policy,
                        check_policy=check_policy,
                        serial=str(body.get("serial", "")),
                    )
                    self._send_json({"ok": True, **state})
                    return

                if path == "/api/prepare/cancel":
                    self._send_json({"ok": True, **ctx.jobs.cancel_job()})
                    return

                self._send_error_json("Not found", HTTPStatus.NOT_FOUND)
            except (ValueError, FileNotFoundError) as exc:
                self._send_error_json(str(exc), HTTPStatus.BAD_REQUEST)
            except RuntimeError as exc:
                self._send_error_json(str(exc), HTTPStatus.CONFLICT)
            except Exception as exc:
                self._send_error_json(str(exc), HTTPStatus.INTERNAL_SERVER_ERROR)

    return OperatorHandler


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="QuestAmbiPlayer Operator Console")
    parser.add_argument("--host", default=DEFAULT_HOST, help=f"Bind address (default: {DEFAULT_HOST})")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help=f"Port (default: {DEFAULT_PORT})")
    parser.add_argument("--no-browser", action="store_true", help="Do not automatically open the browser")
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    ctx = OperatorContext()
    server = ThreadingHTTPServer((args.host, args.port), make_handler(ctx))
    url = f"http://{args.host}:{args.port}"

    print(f"AmbiPlayer 360 Operator Console running at {url}")
    print("Press Ctrl+C to stop.")

    if not args.no_browser:
        threading.Timer(0.4, lambda: webbrowser.open(url)).start()

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nShutting down...")
    finally:
        server.server_close()


if __name__ == "__main__":
    main()
