"""Shared fixtures and I/O for the end-to-end tests."""

import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from contextlib import ExitStack, contextmanager

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN = os.path.join(ROOT, "build", "win-release", "bin")
EXE = ".exe" if os.name == "nt" else ""
DEFAULT_MASTER_PORT = 47810
DEFAULT_FORWARDER_PORT = 47811
RECORD_SIZE = struct.Struct("<H")
STEADY_RE = re.compile(
    r"steady path=(?P<path>[\w-]+) frames=(?P<frames>\d+) lossEvents=(?P<loss_events>\d+) "
    r"lostPackets=(?P<lost_packets>\d+) nacks=(?P<nacks>\d+) backlogDrops=(?P<backlog_drops>\d+) "
    r"rttMs=(?P<rtt>[-\d.]+) quality=(?P<quality>\d+)"
)


def frame(record: bytes) -> bytes:
    return RECORD_SIZE.pack(len(record)) + record


def read_exact(sock: socket.socket, size: int) -> bytes:
    data = bytearray()
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise EOFError(f"expected {size} bytes, got {len(data)}")
        data.extend(chunk)
    return bytes(data)


def read_record(sock: socket.socket) -> bytes:
    (size,) = RECORD_SIZE.unpack(read_exact(sock, RECORD_SIZE.size))
    return read_exact(sock, size)


def wait_port(port: int, process: subprocess.Popen, timeout: float = 10.0) -> None:
    deadline = time.monotonic() + timeout
    while (remaining := deadline - time.monotonic()) > 0:
        if (status := process.poll()) is not None:
            raise SystemExit(f"process exited with status {status} before port {port} opened")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=min(remaining, 0.5)):
                return
        except OSError:
            time.sleep(min(remaining, 0.05))
    raise SystemExit(f"port {port} did not open")


def stop_process(process: subprocess.Popen, timeout=5, terminate=True) -> None:
    if terminate:
        process.terminate()
    try:
        process.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()


def start_process(stack, args, *, log=None, env=None, stderr=subprocess.DEVNULL,
                  stop_timeout=5, terminate=True, stdin=None):
    if log is None:
        process = subprocess.Popen(args, stdin=stdin, stdout=subprocess.DEVNULL, stderr=stderr, env=env)
    else:
        with open(log, "w", encoding="utf-8") as out:
            process = subprocess.Popen(args, stdin=stdin, stdout=out, stderr=subprocess.STDOUT, env=env)
    stack.callback(stop_process, process, stop_timeout, terminate)
    return process


@contextmanager
def relay_fixture(name):
    with ExitStack() as stack:
        temp = tempfile.mkdtemp(prefix=f"rf-{name}-")
        stack.callback(shutil.rmtree, temp, ignore_errors=True)
        yield sys.argv[1] if len(sys.argv) > 1 else DEFAULT_BIN, temp, stack


def relay_ports(with_forwarder=True):
    def reserve(stack, udp_offsets=()):
        for _ in range(20):
            with ExitStack() as attempt:
                tcp = attempt.enter_context(socket.socket())
                tcp.bind(("127.0.0.1", 0))
                port = tcp.getsockname()[1]
                if port + max(udp_offsets, default=0) > 65535:
                    continue
                try:
                    for offset in udp_offsets:
                        udp = attempt.enter_context(socket.socket(type=socket.SOCK_DGRAM))
                        udp.bind(("127.0.0.1", port + offset))
                except OSError:
                    continue
                stack.enter_context(attempt.pop_all())
                return port
        raise RuntimeError("could not find free relay test ports")

    with ExitStack() as stack:
        master = reserve(stack, (0, 2))  # The master uses UDP port + 2 for NAT probes.
        admin = reserve(stack)
        return (master, reserve(stack, (0,)), admin) if with_forwarder else (master, admin)


def start_master(stack, bin_dir, temp, *options, port=None, admin_port=None, **process_options):
    exe = os.path.join(bin_dir, "master", "remoteflash_master" + EXE)
    if not os.path.exists(exe):
        exe = os.path.join(bin_dir, "remoteflash_master" + EXE)
    args = [exe, "--state-file", os.path.join(temp, "master.state"),
            "--admin-addr", loopback(admin_port) if admin_port is not None else ""]
    if port is not None:
        args += ["--port", str(port)]
    master = start_process(stack, args + list(options), **process_options)
    wait_port(DEFAULT_MASTER_PORT if port is None else port, master)
    if admin_port is not None:
        wait_port(admin_port, master)
    return master


def start_forwarder(stack, bin_dir, *, port=None, master_port=None, secret=None, extra=(), **process_options):
    args = [os.path.join(bin_dir, "remoteflash_forwarder" + EXE), "--advertise-ip", "127.0.0.1",
            "--master", "127.0.0.1" if master_port is None else loopback(master_port)]
    if port is not None:
        args += ["--port", str(port)]
    if secret is not None:
        args += ["--master-secret", secret]
    return start_process(stack, args + list(extra), **process_options)


def loopback(port):
    return f"127.0.0.1:{port}"


def connect(port):
    return socket.create_connection(("127.0.0.1", port), timeout=5)


def http_json(url, method="GET", body=None, headers=None, *, accept_error=False):
    data = None if body is None else json.dumps(body).encode()
    request = urllib.request.Request(url, data=data, method=method, headers=headers or {})
    if data is not None or accept_error:
        request.add_header("Content-Type", "application/json")
    try:
        with urllib.request.urlopen(request, timeout=10) as response:
            return response.status, json.load(response)
    except urllib.error.HTTPError as error:
        if not accept_error:
            raise
        with error:
            raw = error.read()
        try:
            return error.code, json.loads(raw or b"{}")
        except json.JSONDecodeError:
            return error.code, {}


def wait_for_line(path, needle, deadline):
    while time.monotonic() < deadline:
        try:
            with open(path, encoding="utf-8", errors="replace") as log:
                if any(needle in line for line in log):
                    return True
        except OSError:
            pass
        time.sleep(0.1)
    return False


def read_lines(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as log:
            return log.read().splitlines()
    except OSError:
        return []


def capture_paths(name, keep_state=False):
    work = os.path.join(tempfile.gettempdir(), name)
    if not keep_state:
        shutil.rmtree(work, ignore_errors=True)
    host_data, probe_data = (os.path.join(work, name) for name in ("host", "probe"))
    for path in (host_data, probe_data):
        os.makedirs(path, exist_ok=True)
    return work, host_data, probe_data


def start_capture_host(stack, args, exe, data, log):
    command = [exe, "--port", str(args.host_port), "--password", args.password,
               "--fps", str(args.fps), "--bitrate", str(args.bitrate), "--codec", args.codec]
    start_process(stack, command, log=log, env={**os.environ, "APPDATA": data})
    if not wait_for_line(log, "listening on UDP", time.monotonic() + 20):
        raise SystemExit("host did not start:\n" + "\n".join(read_lines(log)))


def run_probe(exe, port, password, watch_ms, data, timeout_grace):
    env = {**os.environ, "APPDATA": data, "PROBE_WATCH_MS": str(watch_ms), "PROBE_NO_CHANGE": "1"}
    probe = subprocess.run([exe, "127.0.0.1", str(port), password], capture_output=True, text=True,
                           timeout=watch_ms / 1000.0 + timeout_grace, env=env)
    return (probe.stdout or "") + (probe.stderr or "")
