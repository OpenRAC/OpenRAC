#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Runs Up Your Arsenal's online menus against a server of its own, with one client or two.

The clients are hidden and muted, start from the boot screens with an empty memory card and a fresh
profile, log in and are then pressed by script. Nothing leaves this computer: the server is the
OpenRAC Server's jar on loopback ports.

    online.py match --server-jar JAR --exe GAME --data DATA [--out DIR] [--map FILE]
        One client hosts a Siege game from CREATE GAME, the other joins it from FIND GAME, both get
        ready and the host starts. Fails unless both see both players in the match. FILE is a custom
        map (docs/port/MULTIPLAYER_MAPS.md) that the server offers and the host plays.

    online.py serve --server-jar JAR [--ui FOLDER] [--out DIR]
        Starts a server that stays up (its port is printed). FOLDER holds pages of its own to try,
        as rac3.json (docs/port/MULTIPLAYER_LOBBY.md, section 4).
    online.py play NAME PRESSES --exe GAME --data DATA [--frames N] [--out DIR]
        One client on that server. PRESSES is "FRAME:BUTTON[+BUTTON][:HOLD],...", counted from the
        first frame of the online menu: "20:down,40:cross" opens FIND GAME. NAME is the player's name.
    online.py stop [--out DIR]                       ends that server, by its pid

DIR/NAME holds each client's run.log and a picture of its window every 60 frames
(shots/shotFRAME.png). GAME is the built app's program and DATA the folder with the disc's data and
the exported maps, as menus.py takes them. A match needs a computer with a GPU; two clients and a
server run on one.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import signal
import subprocess
import sys
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor
from dataclasses import replace
from pathlib import Path

import menus

# The walk of a match, in frames after the online menu: the host's way through CREATE GAME, then
# READY and START; the guest's through FIND GAME to the first game, then READY.
# A new game is a Deathmatch: Siege is one to the right of it, Capture the Flag one to the left.
HOST = "0:down,20:down,40:cross,160:down,180:down,200:right,240:circle,1200:start"
HOST_CTF = "0:down,20:down,40:cross,160:down,180:down,200:left,240:circle,1200:start"
GUEST = "0:down,520:cross,700:cross,1000:circle"
# The same with two players on each screen: the page's sixth row below the name, and the list's fourth
# filter. The second players only move in the match.
HOST_SPLIT = ("0:down,20:down,40:cross,160:down,180:down,200:right,"
              + ",".join(f"{220 + 20 * n}:down" for n in range(4)) + ",300:right,340:circle,1200:start")
GUEST_SPLIT = "0:down,520:cross,640:square,680:down,700:down,720:down,740:right,780:square,820:cross,1100:circle"
# The same with the server's own map: MAP is CREATE GAME's second option, and the server's maps are
# before the first of the disc's. The guest and the host wait for the download.
HOST_MAP = "0:down,20:down,40:cross,100:down,130:left,150:down,170:right,200:circle,1500:start"
GUEST_MAP = "0:down,560:cross,740:cross,1300:circle"
MATCH_FRAMES = 2700
# The room's players in the match (host/mp_netobj.c): how many this client drives and how many it
# should.
HEROES = re.compile(r"heroes gen=\d+ client=\d+ attached=(\d+) expected=(\d+)")


def presses(spec: str, start: int) -> str:
    """OPENRAC_PRESS for SPEC, whose frames count from START."""
    out = []
    for press in filter(None, spec.split(",")):
        frame, buttons, *hold = press.split(":")
        mask = 0
        for button in buttons.split("+"):
            mask |= menus.BUTTONS[button]
        out.append(f"{start + int(frame)}:{mask:x}:{hold[0] if hold else menus.HOLD}")
    return ",".join(out)


def login(version: str) -> tuple[str, int]:
    """The presses from boot to the online menu, and the first frame it is up. The walk's own waits,
    not for_version()'s longer ones: a press sent later than the pages expect goes to another page."""
    route = next(r for r in menus.routes(version) if r.name == "mp-hub")
    last = next(n for n, step in enumerate(route.steps) if step.name == "online play")
    spec, timeline = menus.press_spec(replace(route, steps=route.steps[:last + 1]))
    return spec, timeline[-1][2]


def play(name: str, spec: str, a: argparse.Namespace, port: int,
         started: Callable[[subprocess.Popen], None] = lambda process: None,
         extra: Callable[[int], str] = lambda menu: "", address: str = "127.0.0.1",
         second: Callable[[int], str] | None = None) -> dict:
    """Runs one client and returns what became of it. STARTED is given its process, and EXTRA returns
    more presses for the frame of the online menu, SECOND those of a second player on this screen."""
    where = a.out / name
    shutil.rmtree(where, ignore_errors=True)
    for folder in ("shots", "card", "controls", "home"):
        (where / folder).mkdir(parents=True)
    lines = [f"window_size = {a.window_size}", f"aspect = {a.aspect}", *getattr(a, "options", ())]
    (where / "settings.ini").write_text("\n".join(lines) + "\n")
    way_in, menu = login(a.version)
    if not a.ask_rules:
        menus.accept_rules(a.out / "server", port, where / "home", address)
    env = {k: v for k, v in os.environ.items() if not k.startswith("OPENRAC_")}
    env |= {
        "OPENRAC_HIDDEN": "1", "SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy",
        "OPENRAC_SERVER": f"{address}:{port}",
        "OPENRAC_PRESS": ",".join(filter(None, (way_in, presses(spec, menu), extra(menu)))),
        "OPENRAC_RAC3_PROFILE": name, "OPENRAC_RAC3_MP_SCREENS": "1", "OPENRAC_RAC3_NET_LOG": "1",
    } | menus.own_data_home(where / "home") | dict(pair.split("=", 1) for pair in a.env)
    if second:
        env["OPENRAC_PRESS2"] = second(menu)
    if getattr(a, "shots", True):
        env["OPENRAC_SHOT"] = f"60:{where / 'shots' / 'shot'}"
    command = [str(a.exe.resolve()), "--data", str(a.data.resolve()), "--cards", str(where / "card"),
               "--controls", str(where / "controls"), "--settings", str(where / "settings.ini"),
               "--no-mods", "--window", "--skip-movies", "--frames", str(menu + a.frames)]
    with (where / "run.log").open("w") as log:
        process = subprocess.Popen(command, env=env, cwd=where, stdout=log, stderr=subprocess.STDOUT)
        started(process)
        try:
            code = process.wait(a.timeout)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
            code = None
    print(f"{name}: exit {code}, online menu at frame {menu}, {where}")
    return {"name": name, "code": code, "log": where / "run.log"}


def in_match(log: Path) -> bool:
    """Whether the client ended up in a match with every player of the room."""
    counts = HEROES.findall(log.read_text(errors="replace"))
    return bool(counts) and counts[-1][0] == counts[-1][1] and int(counts[-1][0]) >= 2


def match(a: argparse.Namespace) -> int:
    host, guest = (HOST_MAP, GUEST_MAP) if a.map else (HOST, GUEST)
    server = menus.LocalServer(a.server_jar, a.java, a.out / "server", custom_map=a.map)
    server.start()
    try:
        with ThreadPoolExecutor(2) as pool:
            runs = [pool.submit(play, name, spec, a, server.port)
                    for name, spec in (("host", host), ("guest", guest))]
            done = [run.result() for run in runs]
    finally:
        server.stop()
    good = True
    for run in done:
        met = in_match(run["log"])
        good &= met and run["code"] == 0
        print(f"{run['name']}: {'both players are in the match' if met else 'NOT in a match with both players'}")
    return 0 if good else 1


def serve(a: argparse.Namespace) -> int:
    server = menus.LocalServer(a.server_jar, a.java, a.out / "server", a.ui)
    server.start()
    (a.out / "server.json").write_text(json.dumps({"pid": server.proc.pid, "port": server.port}))
    print(f"server on 127.0.0.1:{server.port}, pid {server.proc.pid}")
    return 0


def stop(a: argparse.Namespace) -> int:
    note = a.out / "server.json"
    pid = json.loads(note.read_text())["pid"]
    os.kill(pid, signal.SIGTERM)
    note.unlink()
    print(f"ended the server, pid {pid}")
    return 0


def main(argv: list[str]) -> int:
    top = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = top.add_subparsers(dest="command", required=True)
    for name in ("match", "serve", "play", "stop"):
        p = commands.add_parser(name)
        p.add_argument("--out", type=Path, default=Path("build/rac3-online"))
        if name in ("match", "serve"):
            p.add_argument("--server-jar", type=Path, required=True)
            p.add_argument("--java", default="java")
        if name == "serve":
            p.add_argument("--ui", type=Path, help="the folder with the server's menu descriptions")
        if name in ("match", "play"):
            p.add_argument("--exe", type=Path, required=True)
            p.add_argument("--data", type=Path, required=True)
            p.add_argument("--version", choices=tuple(menus.TICKS), default="pal")
            p.add_argument("--frames", type=int, default=MATCH_FRAMES)
            p.add_argument("--window-size", default="1280x720")
            p.add_argument("--aspect", default="16:9")
            p.add_argument("--env", action="append", default=[], metavar="NAME=VALUE",
                           help="a debug variable for both clients (docs/port/DEBUGGING.md)")
            p.add_argument("--timeout", type=float, default=300)
            p.add_argument("--ask-rules", action="store_true",
                           help="do not accept the server's rules beforehand: the game shows them")
        if name == "match":
            p.add_argument("--map", type=Path, metavar="FILE",
                           help="a .openrac-map: the server offers it, the host plays it and the guest gets it")
        if name == "play":
            p.add_argument("name")
            p.add_argument("presses")
    a = top.parse_args(argv)
    a.out = a.out.resolve()
    a.out.mkdir(parents=True, exist_ok=True)
    if a.command == "play":
        port = json.loads((a.out / "server.json").read_text())["port"]
        return 0 if play(a.name, a.presses, a, port)["code"] == 0 else 1
    return {"match": match, "serve": serve, "stop": stop}[a.command](a)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
