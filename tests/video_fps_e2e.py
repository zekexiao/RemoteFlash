#!/usr/bin/env python3
"""Video-playback throughput check for the Windows host.

Starts ``remoteflash_video_sim`` as a full-screen video-like source that
presents a new detailed frame every refresh, runs ``remoteflash_host`` on
loopback, and connects ``remoteflash_session_probe`` to count the frames that
actually arrive. The probe's own count over the measurement window is the
frame rate being checked; the host's and the simulator's logs are printed next
to it so a shortfall can be attributed.

    python tests/video_fps_e2e.py
    python tests/video_fps_e2e.py --fps 120 --bitrate 30 --min-fps 100

Needs a desktop (the simulator takes over the screen) and the ``win-release``
build. Not part of CTest for the same reason as ``remoteflash_session_probe``.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN = os.path.join(ROOT, "build", "win-release", "bin")
EXE = ".exe" if os.name == "nt" else ""

STEADY_RE = re.compile(
    r"steady path=(?P<path>[\w-]+) frames=(?P<frames>\d+) "
    r"lossEvents=(?P<loss_events>\d+) lostPackets=(?P<lost_packets>\d+) nacks=(?P<nacks>\d+) "
    r"backlogDrops=(?P<backlog_drops>\d+) rttMs=(?P<rtt>[-\d.]+) quality=(?P<quality>\d+)"
)
HOST_FPS_RE = re.compile(r"^fps (?P<fps>[\d.]+)\s")
SIM_RE = re.compile(r"^VIDEO_SIM frames=(?P<frames>\d+) active=(?P<seconds>[\d.]+)s fps=(?P<fps>[\d.]+)")


def wait_for_line(path: str, needle: str, deadline: float) -> bool:
    while time.monotonic() < deadline:
        try:
            with open(path, "r", encoding="utf-8", errors="replace") as f:
                if any(needle in line for line in f):
                    return True
        except OSError:
            pass
        time.sleep(0.1)
    return False


def read_lines(path: str) -> list[str]:
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read().splitlines()
    except OSError:
        return []


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--bin", default=DEFAULT_BIN, help="directory with the built executables")
    parser.add_argument("--host-port", type=int, default=47860, help="host UDP port (default 47860)")
    parser.add_argument("--password", default="abc123", help="host access password (6 chars)")
    parser.add_argument("--fps", type=int, default=144, help="host capture frame rate cap")
    parser.add_argument("--bitrate", type=int, default=40, help="host bitrate cap in Mbps")
    parser.add_argument("--codec", default="h264", choices=["h264", "hevc"])
    parser.add_argument("--watch-ms", type=int, default=15000, help="steady-state measurement window")
    parser.add_argument("--min-fps", type=float, default=100.0, help="frame rate the probe must reach")
    args = parser.parse_args(argv)

    host_exe = os.path.join(args.bin, "remoteflash_host" + EXE)
    probe_exe = os.path.join(args.bin, "remoteflash_session_probe" + EXE)
    sim_exe = os.path.join(args.bin, "remoteflash_video_sim" + EXE)
    for exe in (host_exe, probe_exe, sim_exe):
        if not os.path.exists(exe):
            raise SystemExit(f"missing {exe}; build the win-release preset first")

    work = os.path.join(tempfile.gettempdir(), "rf-fps-e2e")
    shutil.rmtree(work, ignore_errors=True)
    host_data = os.path.join(work, "host")
    probe_data = os.path.join(work, "probe")
    os.makedirs(host_data, exist_ok=True)
    os.makedirs(probe_data, exist_ok=True)
    host_log = os.path.join(work, "host.log")
    sim_log = os.path.join(work, "sim.log")

    # The simulator has to outlast activation plus the measurement window.
    sim_seconds = args.watch_ms // 1000 + 20
    sim_env = os.environ.copy()
    with open(sim_log, "w", encoding="utf-8") as out:
        sim = subprocess.Popen([sim_exe, "--seconds", str(sim_seconds)], stdout=out, stderr=subprocess.STDOUT,
                               env=sim_env)
    time.sleep(3.0)

    host_env = os.environ.copy()
    host_env["APPDATA"] = host_data
    host = subprocess.Popen([host_exe, "--port", str(args.host_port), "--password", args.password,
                             "--fps", str(args.fps), "--bitrate", str(args.bitrate), "--codec", args.codec],
                            stdout=open(host_log, "w", encoding="utf-8"), stderr=subprocess.STDOUT, env=host_env)
    probe_out = ""
    try:
        if not wait_for_line(host_log, "listening on UDP", time.monotonic() + 20):
            raise SystemExit("host did not start:\n" + "\n".join(read_lines(host_log)))
        probe_env = os.environ.copy()
        probe_env["APPDATA"] = probe_data
        probe_env["PROBE_WATCH_MS"] = str(args.watch_ms)
        probe_env["PROBE_NO_CHANGE"] = "1"
        probe = subprocess.run([probe_exe, "127.0.0.1", str(args.host_port), args.password],
                               capture_output=True, text=True, timeout=args.watch_ms / 1000.0 + 40, env=probe_env)
        probe_out = (probe.stdout or "") + (probe.stderr or "")
        print(probe_out.strip(), flush=True)
    finally:
        host.terminate()
        try:
            host.wait(timeout=5)
        except subprocess.TimeoutExpired:
            host.kill()
        try:
            sim.wait(timeout=sim_seconds + 10)
        except subprocess.TimeoutExpired:
            sim.kill()

    steady = STEADY_RE.search(probe_out)
    if not steady:
        print("no steady-state line from the probe", file=sys.stderr)
        return 1
    frames = int(steady.group("frames"))
    probe_fps = frames / (args.watch_ms / 1000.0)

    host_fps = [float(m.group("fps")) for m in
                (HOST_FPS_RE.match(line) for line in read_lines(host_log)) if m]
    host_fps = host_fps[1:] or host_fps  # drop the ramp-up second
    sim_line = next((SIM_RE.match(line) for line in reversed(read_lines(sim_log)) if SIM_RE.match(line)), None)

    print(f"\nprobe: {frames} frames in {args.watch_ms / 1000.0:g}s -> {probe_fps:.1f} fps "
          f"({steady.group('path')}, quality {steady.group('quality')}, nacks {steady.group('nacks')}, "
          f"lost {steady.group('lost_packets')})")
    if host_fps:
        print(f"host:  {args.fps} fps cap, {args.bitrate} Mbps cap, {args.codec}: "
              f"min {min(host_fps):.1f} / median {sorted(host_fps)[len(host_fps) // 2]:.1f} / max {max(host_fps):.1f} fps")
    if sim_line:
        print(f"sim:   {sim_line.group('fps')} fps over {sim_line.group('seconds')}s")

    ok = probe_fps >= args.min_fps and "PROBE PASS" in probe_out
    print(f"\nVIDEO-FPS {'PASS' if ok else 'FAIL'}: {probe_fps:.1f} fps against a {args.min_fps:g} fps floor")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
