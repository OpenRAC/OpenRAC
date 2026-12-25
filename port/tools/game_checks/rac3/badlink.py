#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""A bad connection between a client and a server on this computer, for TCP and UDP on one port.

    badlink.py HOST:PORT "delay=80 jitter=20 loss=3" [--address 127.0.0.2]

It prints its own address. Give that to the game as OPENRAC_SERVER, and to the server catalog, and play
through it. The server names its own port for UDP, so the port here is the same, on another loopback
address, and the server must listen on its own address only (HOST=127.0.0.1). No administrator rights are
needed on Linux and Windows. macOS needs `ifconfig lo0 alias 127.0.0.2` first.

The faults are words of NAME=VALUE. A name with `up.` or `down.` in front counts for one direction only
(up is from the client to the server).

    delay=MS       added to each packet, one way
    jitter=MS      up to this much more, new for each packet
    loss=PERCENT   lost packets. TCP sends again, so there the data waits instead
    burst=N        how many packets are lost in a row on average (1)
    dup=PERCENT    packets that arrive twice
    reorder=PERCENT  packets that arrive up to 60 ms after later ones
    rate=KBPS      the most the line carries. Packets queue, and drop after half a second of queue
    spike=MS/EVERY   MS more delay for one second, each EVERY ms
    hold=MS/EVERY    nothing passes for MS, each EVERY ms, then all of it at once (Wi-Fi)
    drop=MS/EVERY    all UDP is lost for MS, each EVERY ms, and TCP waits
    noudp=1        no UDP passes at all
    udpoff=MS      no more UDP from this time on
    cut=MS         the TCP connection breaks once at this time
    rebind=MS      the client's public UDP port changes once at this time (a router, or Wi-Fi to mobile)

"""

from __future__ import annotations

import argparse
import asyncio
import random
import sys
import threading
import time
from dataclasses import dataclass, field, fields

DATAGRAM = 2048
CHUNK = 16384
QUEUE_SECONDS = 0.5
REORDER_MS = 60


@dataclass
class Faults:
    """What is wrong with one direction. Times are in milliseconds."""
    delay: float = 0
    jitter: float = 0
    loss: float = 0
    burst: float = 1
    dup: float = 0
    reorder: float = 0
    rate: float = 0
    spike: tuple[float, float] = (0, 0)
    hold: tuple[float, float] = (0, 0)
    drop: tuple[float, float] = (0, 0)
    noudp: float = 0
    udpoff: float = 0
    cut: float = 0
    rebind: float = 0


def parse(spec: str) -> tuple[Faults, Faults]:
    """The faults up and down for the words of SPEC."""
    up, down = Faults(), Faults()
    known = {f.name for f in fields(Faults)}
    for word in spec.split():
        name, _, value = word.partition("=")
        side, _, plain = name.rpartition(".")
        if plain not in known or side not in ("", "up", "down") or not value:
            raise ValueError(f"not a fault: {word}")
        pair = isinstance(getattr(up, plain), tuple)
        parts = tuple(float(v) for v in value.split("/"))
        if len(parts) != (2 if pair else 1) or min(parts) < 0:
            raise ValueError(f"not a value for {name}: {value}")
        for each, which in ((up, "up"), (down, "down")):
            if side in ("", which):
                setattr(each, plain, parts if pair else parts[0])
    return up, down


@dataclass
class Way:
    """One direction: decides when each packet arrives, or that it never does."""
    faults: Faults
    rng: random.Random
    lost_now: bool = False
    free_at: float = 0
    tcp_at: float = 0
    counts: dict = field(default_factory=lambda: {"sent": 0, "lost": 0, "twice": 0, "late": 0})

    def _in(self, window: tuple[float, float], ms: float) -> float:
        """How long the repeated window still lasts at MS, 0 outside it."""
        length, every = window
        if not length or not every:
            return 0
        # Each window ends a period, so a run starts with a good stretch.
        left = every - ms % every
        return left if left <= length else 0

    def _lose(self) -> bool:
        """Two states (lost, not lost), so that losses come in runs of `burst` with the mean `loss`."""
        f = self.faults
        if not f.loss:
            return False
        share = min(f.loss, 99.0) / 100
        end = 1 / max(f.burst, 1)
        start = min(1.0, end * share / (1 - share))
        self.lost_now = self.rng.random() >= end if self.lost_now else self.rng.random() < start
        return self.lost_now

    def _line(self, now: float, size: int) -> float | None:
        """When the last bit has left at the line's rate, or None when the queue is full."""
        if not self.faults.rate:
            return now
        begin = max(now, self.free_at)
        if begin - now > QUEUE_SECONDS * 1000:
            return None
        self.free_at = begin + size * 8 / self.faults.rate
        return self.free_at

    def _travel(self, ms: float) -> float:
        f = self.faults
        extra = f.spike[0] if self._in((1000, f.spike[1]), ms) else 0
        return f.delay + extra + self.rng.random() * f.jitter + self._in(f.hold, ms)

    def datagram(self, now: float, ms: float, size: int) -> list[float]:
        """The times at which a datagram sent at NOW arrives. MS is the time since the faults began."""
        f = self.faults
        self.counts["sent"] += 1
        if ms < 0:
            return [now + f.delay]
        left = self._line(now, size)
        gone = f.noudp or (f.udpoff and ms >= f.udpoff) or self._in(f.drop, ms) or left is None
        if self._lose() or gone:
            self.counts["lost"] += 1
            return []
        at = [left + self._travel(ms)]
        if self.rng.random() * 100 < f.reorder:
            at[0] += self.rng.random() * REORDER_MS
            self.counts["late"] += 1
        if self.rng.random() * 100 < f.dup:
            at.append(at[0] + self.rng.random() * 20)
            self.counts["twice"] += 1
        return at

    def stream(self, now: float, ms: float, size: int) -> float:
        """The time at which TCP data sent at NOW arrives: in order, and a loss costs a new try."""
        f = self.faults
        at = now + f.delay
        if ms >= 0:
            at = (self._line(now, size) or now + QUEUE_SECONDS * 1000) + self._travel(ms) + self._in(f.drop, ms)
            wait = max(200.0, 3 * f.delay)
            again = self._lose()
            while again:
                at += wait
                wait *= 2
                # The new try comes long after the run of losses.
                again = self.rng.random() * 100 < min(f.loss, 99.0)
        # Never the same time twice: the timers of one moment run in any order.
        self.tcp_at = max(at, self.tcp_at + 0.01)
        return self.tcp_at


class BadLink:
    """A TCP and UDP relay to SERVER with the faults of SPEC, on a thread of its own."""

    def __init__(self, server: tuple[str, int], spec: str, seed: int = 1, address: str = "127.0.0.2"):
        up, down = parse(spec)
        self.server = server
        self.up = Way(up, random.Random(seed))
        self.down = Way(down, random.Random(seed + 1))
        self.address, self.port = address, server[1]
        self.since = time.monotonic()
        self.clients: dict[tuple, asyncio.DatagramTransport] = {}
        self.old: list[asyncio.DatagramTransport] = []
        self.streams: set[asyncio.StreamWriter] = set()
        self.cuts = self.rebinds = 0
        self._loop = asyncio.new_event_loop()
        self._up = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._error: BaseException | None = None

    def start(self) -> "BadLink":
        self._thread.start()
        self._up.wait(10)
        if self._error:
            raise self._error
        return self

    def begin(self) -> None:
        """The faults' time counts from now on. Without this call it counts from the creation."""
        self.since = time.monotonic()
        self._loop.call_soon_threadsafe(self._plan)

    def wait(self) -> None:
        """Only the plain delay until begin(): a line is as long before a match as in it."""
        self.since = float("inf")

    def stop(self) -> None:
        if self._thread.is_alive():
            self._loop.call_soon_threadsafe(self._loop.stop)
            self._thread.join(5)

    def _ms(self) -> float:
        return (time.monotonic() - self.since) * 1000 if self.since != float("inf") else -1

    def _run(self) -> None:
        asyncio.set_event_loop(self._loop)
        try:
            self._loop.run_until_complete(self._open())
        except OSError as problem:
            self._error = problem
        self._up.set()
        if not self._error:
            self._loop.run_forever()
            for task in asyncio.all_tasks(self._loop):
                task.cancel()
            self._loop.run_until_complete(asyncio.sleep(0))
        self._loop.close()

    async def _open(self) -> None:
        self._listener = await asyncio.start_server(self._client, self.address, self.port)
        self._front, _ = await self._loop.create_datagram_endpoint(
            lambda: _Datagrams(self._from_client), local_addr=(self.address, self.port))
        self._plan()

    def _plan(self) -> None:
        """The faults that happen once."""
        if self.since == float("inf"):
            return
        for at, do in ((self.up.faults.cut, self._cut), (self.up.faults.rebind, self._rebind)):
            if at:
                self._loop.call_later(at / 1000, do)

    def _cut(self) -> None:
        self.cuts += 1
        for writer in list(self.streams):
            writer.transport.abort()

    def _rebind(self) -> None:
        # The old way back stays open for a while on a real router too, but the server must not need it.
        self.rebinds += 1
        self.old += self.clients.values()
        self.clients.clear()

    # ---- UDP ----

    def _from_client(self, data: bytes, client: tuple) -> None:
        now = self._loop.time() * 1000
        for at in self.up.datagram(now, self._ms(), len(data)):
            self._loop.call_at(at / 1000, self._to_server, data, client)

    def _to_server(self, data: bytes, client: tuple) -> None:
        way = self.clients.get(client)
        if way is None:
            self._loop.create_task(self._new_client(client, data))
        elif not way.is_closing():
            way.sendto(data)

    async def _new_client(self, client: tuple, data: bytes) -> None:
        way, _ = await self._loop.create_datagram_endpoint(
            lambda: _Datagrams(lambda answer, _: self._from_server(answer, client)), remote_addr=self.server)
        way = self.clients.setdefault(client, way)
        way.sendto(data)

    def _from_server(self, data: bytes, client: tuple) -> None:
        now = self._loop.time() * 1000
        for at in self.down.datagram(now, self._ms(), len(data)):
            self._loop.call_at(at / 1000, self._front.sendto, data, client)

    # ---- TCP ----

    async def _client(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            far_reader, far_writer = await asyncio.open_connection(*self.server)
        except OSError:
            writer.close()
            return
        self.streams |= {writer, far_writer}
        await asyncio.gather(self._pump(reader, far_writer, self.up), self._pump(far_reader, writer, self.down))
        self.streams -= {writer, far_writer}

    async def _pump(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter, way: Way) -> None:
        def pass_on(data: bytes) -> None:
            if not writer.is_closing():
                writer.write(data) if data else writer.close()

        while True:
            try:
                data = await reader.read(CHUNK)
            except OSError:
                data = b""
            at = way.stream(self._loop.time() * 1000, self._ms(), len(data))
            self._loop.call_at(at / 1000, pass_on, data)
            if not data:
                return


class _Datagrams(asyncio.DatagramProtocol):
    def __init__(self, got):
        self.got = got

    def datagram_received(self, data: bytes, addr: tuple) -> None:
        self.got(data, addr)

    def error_received(self, exc: Exception) -> None:
        pass  # The other end is gone: the packet is lost.


def main(argv: list[str]) -> int:
    top = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    top.add_argument("server", metavar="HOST:PORT")
    top.add_argument("faults", nargs="?", default="")
    top.add_argument("--address", default="127.0.0.2", help="the loopback address to listen on")
    top.add_argument("--seed", type=int, default=1)
    a = top.parse_args(argv)
    host, _, port = a.server.rpartition(":")
    link = BadLink((host, int(port)), a.faults, a.seed, a.address).start()
    print(f"{link.address}:{link.port}", flush=True)
    try:
        while True:
            time.sleep(10)
            print(f"up {link.up.counts} down {link.down.counts}", flush=True)
    except KeyboardInterrupt:
        link.stop()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
