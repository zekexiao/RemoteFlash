"""Check that reconnecting with Fastest yields video on an unchanged X11 desktop.

Run with: xvfb-run -a python3 tests/fastest_reconnect_e2e.py
"""

import argparse
import os
import subprocess
import tempfile
import time
from contextlib import ExitStack
from pathlib import Path

from relay_test_support import read_lines, start_process, wait_for_line


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bin", type=Path, default=Path("build/linux-release/bin"))
    parser.add_argument("--port", default="47906")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix="rf-fastest-") as state, ExitStack() as stack:
        host_log = Path(state) / "host.log"
        password = "abc123"
        start_process(stack, [args.bin / "remoteflash_host", "--port", args.port,
                              "--permanent-password", password, "--state-dir", state], log=host_log)
        if not wait_for_line(host_log, "listening on UDP", time.monotonic() + 20):
            raise SystemExit("\n".join(read_lines(host_log)))

        for preset, chroma in (("Balanced", -1), ("Fastest", 2), ("Fastest reconnect", 2)):
            print(preset, flush=True)
            probe = subprocess.run([args.bin / "remoteflash_session_probe", "127.0.0.1", args.port, password],
                                   env={**os.environ, "PROBE_MEDIA": f"8,60,-1,{chroma}",
                                        "PROBE_WATCH_MS": "2500", "PROBE_NO_CHANGE": "1"},
                                   timeout=25)
            if probe.returncode:
                print("\n".join(read_lines(host_log)), flush=True)
                return probe.returncode
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
