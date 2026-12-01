#!/usr/bin/env python3
"""Sanity checks for an AmbiX (ACN/SN3D) sidecar.

1. Active intensity direction (W*X, W*Y, W*Z) per time window: where the energy comes from.
   AmbiX: +X front, +Y left, +Z up; azimuth positive = left.
2. Energy per order relative to W: in a diffuse/reverberant field with SN3D, the sum of
   each order's channel energies is close to W's energy. Wrong gains show up as ratios far from 1.

Usage: ambix_check.py <file.wav> [seconds] [window_seconds]
"""
import array
import math
import subprocess
import sys

SAMPLE_RATE = 48000
ORDER1 = (1, 2, 3)          # Y Z X
ORDER2 = (4, 5, 6, 7, 8)    # V T R S U


def read_channels(path, seconds):
    probe = subprocess.run(
        ["ffprobe", "-v", "error", "-select_streams", "a:0", "-show_entries", "stream=channels",
         "-of", "csv=p=0", path], capture_output=True, text=True, check=True)
    channels = int(probe.stdout.strip())
    raw = subprocess.run(
        ["ffmpeg", "-v", "error", "-t", str(seconds), "-i", path, "-f", "f32le", "-acodec", "pcm_f32le", "-"],
        capture_output=True, check=True).stdout
    samples = array.array("f", raw)
    return channels, samples


def main():
    path = sys.argv[1]
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 60.0
    window = float(sys.argv[3]) if len(sys.argv) > 3 else 10.0
    channels, s = read_channels(path, seconds)
    frames = len(s) // channels
    win = int(window * SAMPLE_RATE)

    total_energy = [0.0] * channels
    print(f"{path}: {channels} ch, {frames / SAMPLE_RATE:.0f} s analysed")
    print(" window   azimuth  elevation  (intensity direction)")

    for start in range(0, frames - win + 1, win):
        ix = iy = iz = 0.0
        for f in range(start, start + win):
            b = f * channels
            w = s[b]
            iy += w * s[b + 1]
            iz += w * s[b + 2]
            ix += w * s[b + 3]
            for c in range(channels):
                total_energy[c] += s[b + c] * s[b + c]
        az = math.degrees(math.atan2(iy, ix))
        el = math.degrees(math.atan2(iz, math.hypot(ix, iy)))
        print(f" {start / SAMPLE_RATE:5.0f}s  {az:+7.1f}°  {el:+7.1f}°")

    w_energy = total_energy[0]
    o1 = sum(total_energy[c] for c in ORDER1) / w_energy
    print(f"order-1 energy / W energy: {o1:.2f}")
    if channels >= 9:
        o2 = sum(total_energy[c] for c in ORDER2) / w_energy
        print(f"order-2 energy / W energy: {o2:.2f}  (R channel is empty for TBE sources)")
    names = ["W", "Y", "Z", "X", "V", "T", "R", "S", "U"]
    print("per-channel energy rel. W (dB): " + "  ".join(
        f"{names[c]}={10 * math.log10(max(total_energy[c], 1e-20) / w_energy):+.1f}" for c in range(min(channels, 9))))


if __name__ == "__main__":
    main()
