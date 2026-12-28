#!/usr/bin/env python3
"""Run native Espressif esp-emu profiling beside the ESP8266 runner."""
import argparse
import concurrent.futures
import csv
import json
import math
import re
import shutil
import statistics
import subprocess
import sys
import wave
from pathlib import Path

CHIPS = ("esp32", "esp32c3", "esp32c5", "esp32c6", "esp32h2", "esp32p4", "esp32s3", "esp32s31")


def summarize(log, audio):
    text = log.read_text(errors="replace")
    # Optional telemetry emitted by diagnostic ESP32Synth firmware, not
    # generic hardware utilization or a claim of cycle-accurate emulation.
    loads = [float(m[2]) for m in re.finditer(r"\b(\d+) voices I2S DSP ([\d.]+)%", text)]
    result = {}
    if loads:
        result.update(dsp_reports=len(loads), dsp_mean=round(statistics.mean(loads), 3),
                      dsp_min=min(loads), dsp_max=max(loads))
    if audio is not None and audio.exists():
        try:
            with wave.open(str(audio), "rb") as f:
                frames, rate = f.getnframes(), f.getframerate()
                result.update(audio_rate=rate, audio_channels=f.getnchannels(),
                              audio_bits=8*f.getsampwidth(), audio_frames=frames,
                              audio_seconds=round(frames/rate, 6))
        except (wave.Error, EOFError, ZeroDivisionError) as exc:
            result["audio_error"] = str(exc)
    return result


def run(emu, chip, firmware, out, duration, elf=None, audio=True, instance=0):
    out.mkdir(parents=True, exist_ok=False)
    log = out / "uart.log"
    wav = out / "i2s.wav" if audio else None
    args = [str(emu), "--chip", chip, "--firmware", str(firmware),
            "--timeout", f"{duration:g}s"]
    if wav:
        args += ["--i2s-wav", str(wav), "--i2s-instance", str(instance)]
    if elf:
        args += ["--elf", str(elf), "--trace", str(out/"trace.json")]
    # Upstream normally exits itself and finalizes the WAV and trace. An
    # additional wall timeout prevents a wedged backend blocking the sweep.
    try:
        with log.open("wb") as f:
            completed = subprocess.run(args, stdin=subprocess.DEVNULL, stdout=f,
                                       stderr=subprocess.STDOUT, timeout=duration+30)
        result = {"firmware": firmware.name, "chip": chip, "exit_code": completed.returncode}
    except subprocess.TimeoutExpired:
        result = {"firmware": firmware.name, "chip": chip, "exit_code": 124,
                  "error": "Host timeout; capture may be incomplete"}
    result.update(summarize(log, wav))
    if elf:
        result["trace_present"] = (out/"trace.json").is_file()
    (out/"result.json").write_text(json.dumps(result, indent=2)+"\n")
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("firmware", nargs="+", type=Path, help="Merged flash image(s), raw or Intel HEX")
    p.add_argument("--emu", default="esp-emu", help="Native Espressif esp-emu executable (v1.6.0 tested)")
    p.add_argument("--chip", choices=CHIPS, default="esp32")
    p.add_argument("--elf", type=Path, help="Matching application ELF, enables task/PC trace for one image")
    p.add_argument("--seconds", type=float, default=10, help="Host run time (seconds), not guaranteed emulated audio duration")
    p.add_argument("--jobs", type=int, default=1, help="Concurrent independent emulator processes")
    p.add_argument("--out", type=Path, required=True, help="New output directory")
    p.add_argument("--no-audio", action="store_true")
    p.add_argument("--i2s-instance", type=int, default=0)
    a = p.parse_args()
    if not math.isfinite(a.seconds) or a.seconds <= 0 or a.jobs <= 0 or a.i2s_instance < 0:
        p.error("seconds/jobs must be positive; i2s-instance must be nonnegative")
    if a.elf and len(a.firmware) != 1:
        p.error("--elf requires exactly one firmware image")
    emu = shutil.which(a.emu)
    if not emu:
        p.error("native esp-emu not found; install v1.6.0 from https://github.com/espressif/esp-emulator/releases/tag/v1.6.0 or pass --emu")
    firmwares = [f.resolve() for f in a.firmware]
    elf = a.elf.resolve() if a.elf else None
    if not all(f.is_file() for f in firmwares) or (elf and not elf.is_file()):
        p.error("firmware or ELF is missing")
    out = a.out.resolve()
    try:
        out.mkdir(parents=True, exist_ok=False)
    except FileExistsError:
        p.error("output already exists; choose a new directory")
    results = [None] * len(firmwares)
    with concurrent.futures.ThreadPoolExecutor(max_workers=a.jobs) as pool:
        futures = {pool.submit(run,emu,a.chip,f,out/f"{i:03d}-{f.stem}",a.seconds,
                               elf,not a.no_audio,a.i2s_instance):i
                   for i,f in enumerate(firmwares)}
        for future in concurrent.futures.as_completed(futures):
            i = futures[future]
            results[i] = future.result()
            print(json.dumps(results[i]), flush=True)
    fields = list(dict.fromkeys(k for row in results for k in row))
    with (out/"results.csv").open("w", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=fields)
        writer.writeheader()
        writer.writerows(results)
    return int(any(r["exit_code"] != 0 for r in results))


if __name__ == "__main__":
    sys.exit(main())
