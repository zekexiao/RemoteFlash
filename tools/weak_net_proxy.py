#!/usr/bin/env python3
"""Lossy UDP proxy for weak-network testing of direct (IP-mode) sessions.

The client connects to ``--listen``; every datagram is relayed to ``--target``
and back, with independent loss, delay, jitter and duplication in each
direction. Direct IP mode is UDP-only, so one proxy covers the whole session
(handshake, video, input, reliable control).

    remoteflash_session_probe 127.0.0.1 47900 <password>

Each client endpoint gets its own upstream socket, so the host sees a stable
source address per client and replies are demultiplexed by socket instead of
by guessing which side sent a packet. Per-direction counters are printed as
``[stats] {json}`` (default every 2 s), which the e2e harness parses.

The proxy is deliberately dependency-free: sockets + select + a delay heap.
"""

from __future__ import annotations

import argparse
import heapq
import json
import random
import select
import signal
import socket
import sys
import time

MAX_DATAGRAM = 65535


def parse_endpoint(text: str) -> tuple[str, int]:
    host, _, port = text.rpartition(":")
    if not host or not port.isdigit():
        raise argparse.ArgumentTypeError(f"expected host:port, got {text!r}")
    return host, int(port)


class GilbertElliott:
    """Two-state loss model.

    ``percent`` is the stationary loss rate. ``burst`` is the mean length of a
    bad run in packets (0 or 1 = independent per-packet loss).
    """

    def __init__(self, percent: float, burst: float, rng: random.Random) -> None:
        self.p = min(max(percent, 0.0), 100.0) / 100.0
        self.burst = max(burst, 0.0)
        self.rng = rng
        self.bad = False
        if 0.0 < self.p < 1.0 and self.burst > 1.0:
            self.p_bg = 1.0 / self.burst
            self.p_gb = min(1.0, self.p / ((1.0 - self.p) * self.burst))
        else:
            self.p_bg = 0.0
            self.p_gb = 1.0

    def lost(self) -> bool:
        if self.p <= 0.0:
            return False
        if self.p >= 1.0:
            return True
        if self.burst <= 1.0:
            return self.rng.random() < self.p
        if self.bad:
            if self.rng.random() < self.p_bg:
                self.bad = False
        elif self.rng.random() < self.p_gb:
            self.bad = True
        return self.bad


class Counter:
    __slots__ = ("packets", "bytes", "dropped", "duplicated")

    def __init__(self) -> None:
        self.packets = 0
        self.bytes = 0
        self.dropped = 0
        self.duplicated = 0

    def as_dict(self) -> dict[str, int]:
        return {
            "packets": self.packets,
            "bytes": self.bytes,
            "dropped": self.dropped,
            "duplicated": self.duplicated,
        }


class Profile:
    """Delay/jitter/duplication knobs for one direction."""

    def __init__(self, args: argparse.Namespace, loss_percent: float, rng: random.Random) -> None:
        self.loss = GilbertElliott(loss_percent, args.loss_burst, rng)
        self.delay = max(args.delay_ms, 0) / 1000.0
        self.jitter = max(args.jitter_ms, 0) / 1000.0
        self.dup = min(max(args.dup_percent, 0.0), 100.0) / 100.0
        self.dup_delay = max(args.dup_delay_ms, 0) / 1000.0
        self.rng = rng

    def schedule_at(self, now: float) -> float:
        delay = self.delay
        if self.jitter:
            delay += self.rng.uniform(-self.jitter, self.jitter)
        return now + max(delay, 0.0)


class Client:
    __slots__ = ("addr", "sock", "last_seen")

    def __init__(self, addr: tuple[str, int], sock: socket.socket) -> None:
        self.addr = addr
        self.sock = sock
        self.last_seen = time.monotonic()


class Proxy:
    def __init__(self, args: argparse.Namespace) -> None:
        self.listen_addr = args.listen
        self.target = args.target
        self.seed = args.seed
        rng = random.Random(args.seed)
        self.c2h = Profile(args, args.loss_c2h, rng)
        self.h2c = Profile(args, args.loss_h2c, rng)
        self.c2h_stats = Counter()
        self.h2c_stats = Counter()
        self.stats_interval = args.stats_interval
        self.idle_timeout = args.idle_timeout
        self.listen = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.listen.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
        self.listen.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4 << 20)
        self.listen.bind(self.listen_addr)
        self.clients: dict[tuple[str, int], Client] = {}
        self.socks: dict[socket.socket, Client] = {}
        # (due, seq, sock, payload, addr) - addr None means "use the connected
        # upstream socket", addr set means the listen socket.
        self.pending: list[tuple[float, int, socket.socket, bytes, tuple[str, int] | None]] = []
        self.seq = 0
        self.running = True
        self.started = time.monotonic()
        self.last_stats = self.started
        self.rng = rng

    # -- client table -----------------------------------------------------
    def upstream_for(self, addr: tuple[str, int]) -> Client:
        client = self.clients.get(addr)
        if client is not None:
            return client
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 << 20)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4 << 20)
        # connect() keeps host replies pinned to the target address and lets
        # send() skip the address argument.
        sock.connect(self.target)
        sock.setblocking(False)
        client = Client(addr, sock)
        self.clients[addr] = client
        self.socks[sock] = client
        log(f"new client {addr[0]}:{addr[1]} -> {self.target[0]}:{self.target[1]}")
        return client

    def drop_client(self, client: Client) -> None:
        self.socks.pop(client.sock, None)
        self.clients.pop(client.addr, None)
        try:
            client.sock.close()
        except OSError:
            pass

    # -- scheduling -------------------------------------------------------
    def enqueue(self, when: float, sock: socket.socket, payload: bytes, addr: tuple[str, int] | None) -> None:
        self.seq += 1
        heapq.heappush(self.pending, (when, self.seq, sock, payload, addr))

    def flush(self, now: float) -> None:
        while self.pending and self.pending[0][0] <= now:
            _, _, sock, payload, addr = heapq.heappop(self.pending)
            try:
                if addr is None:
                    sock.send(payload)
                else:
                    sock.sendto(payload, addr)
            except OSError:
                # A departed client or a closed upstream: the other direction
                # notices the same loss and the session re-handshakes.
                pass

    # -- forwarding -------------------------------------------------------
    def from_client(self, payload: bytes, addr: tuple[str, int]) -> None:
        client = self.upstream_for(addr)
        client.last_seen = time.monotonic()
        self.c2h_stats.packets += 1
        self.c2h_stats.bytes += len(payload)
        if self.c2h.loss.lost():
            self.c2h_stats.dropped += 1
            return
        now = time.monotonic()
        self.enqueue(self.c2h.schedule_at(now), client.sock, payload, None)
        if self.c2h.dup and self.c2h.rng.random() < self.c2h.dup:
            self.c2h_stats.duplicated += 1
            self.enqueue(now + self.c2h.dup_delay + self.c2h.rng.uniform(0, 0.003), client.sock, payload, None)

    def from_host(self, client: Client, payload: bytes) -> None:
        client.last_seen = time.monotonic()
        self.h2c_stats.packets += 1
        self.h2c_stats.bytes += len(payload)
        if self.h2c.loss.lost():
            self.h2c_stats.dropped += 1
            return
        now = time.monotonic()
        self.enqueue(self.h2c.schedule_at(now), self.listen, payload, client.addr)
        if self.h2c.dup and self.h2c.rng.random() < self.h2c.dup:
            self.h2c_stats.duplicated += 1
            self.enqueue(now + self.h2c.dup_delay + self.h2c.rng.uniform(0, 0.003), self.listen, payload, client.addr)

    # -- main loop --------------------------------------------------------
    def run(self) -> None:
        log(
            f"listening {self.listen_addr[0]}:{self.listen_addr[1]} -> "
            f"{self.target[0]}:{self.target[1]} "
            f"loss c2h/h2c={self.c2h.loss.p * 100:g}/{self.h2c.loss.p * 100:g}% "
            f"delay={self.c2h.delay * 1000:g}ms jitter={self.c2h.jitter * 1000:g}ms seed={self.seed}"
        )
        while self.running:
            now = time.monotonic()
            timeout = 1.0
            if self.pending:
                timeout = max(0.0, min(timeout, self.pending[0][0] - now))
            try:
                readable, _, _ = select.select([self.listen, *self.socks], [], [], timeout)
            except OSError:
                break
            for sock in readable:
                try:
                    payload, addr = sock.recvfrom(MAX_DATAGRAM)
                except OSError:
                    continue
                if sock is self.listen:
                    self.from_client(payload, addr)
                else:
                    client = self.socks.get(sock)
                    if client is not None:
                        self.from_host(client, payload)
            self.flush(time.monotonic())
            self.maybe_stats()
            self.expire_idle()

    def maybe_stats(self, force: bool = False) -> None:
        now = time.monotonic()
        if not force and now - self.last_stats < self.stats_interval:
            return
        self.last_stats = now
        snapshot = {
            "seed": self.seed,
            "elapsed": round(now - self.started, 3),
            "clients": len(self.clients),
            "c2h": self.c2h_stats.as_dict(),
            "h2c": self.h2c_stats.as_dict(),
        }
        print(f"[stats] {json.dumps(snapshot, separators=(',', ':'))}", flush=True)

    def expire_idle(self) -> None:
        # Upstream sockets only see traffic while the client is active; a
        # re-handshake reuses the same client address, so this only reaps
        # genuinely abandoned sessions.
        now = time.monotonic()
        for client in list(self.clients.values()):
            if now - client.last_seen > self.idle_timeout:
                log(f"expiring idle client {client.addr[0]}:{client.addr[1]}")
                self.drop_client(client)

    def stop(self) -> None:
        self.running = False


def log(message: str) -> None:
    print(message, flush=True)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--listen", type=parse_endpoint, default=("127.0.0.1", 47900),
                        help="client-facing UDP address (default 127.0.0.1:47900)")
    parser.add_argument("--target", type=parse_endpoint, default=("127.0.0.1", 47800),
                        help="host UDP address (default 127.0.0.1:47800)")
    parser.add_argument("--loss-c2h", type=float, default=0.0, help="loss %% on client->host (default 0)")
    parser.add_argument("--loss-h2c", type=float, default=0.0, help="loss %% on host->client (default 0)")
    parser.add_argument("--loss-burst", type=float, default=0.0,
                        help="mean bad-run length in packets; 0 = independent loss")
    parser.add_argument("--delay-ms", type=float, default=0.0, help="one-way delay in ms (default 0)")
    parser.add_argument("--jitter-ms", type=float, default=0.0, help="uniform +/- jitter in ms (default 0)")
    parser.add_argument("--dup-percent", type=float, default=0.0, help="duplication %% per direction")
    parser.add_argument("--dup-delay-ms", type=float, default=2.0, help="delay of the duplicate copy")
    parser.add_argument("--seed", type=int, default=None, help="RNG seed (default: random)")
    parser.add_argument("--stats-interval", type=float, default=2.0, help="seconds between [stats] lines")
    parser.add_argument("--idle-timeout", type=float, default=60.0, help="reap a client after this many idle seconds")
    args = parser.parse_args(argv)
    if args.seed is None:
        args.seed = random.randrange(1 << 31)

    proxy = Proxy(args)

    def on_signal(_signum, _frame) -> None:
        proxy.stop()

    signal.signal(signal.SIGINT, on_signal)
    signal.signal(signal.SIGTERM, on_signal)
    try:
        proxy.run()
    finally:
        proxy.maybe_stats(force=True)
        log("stopped")
    return 0


if __name__ == "__main__":
    sys.exit(main())
