#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Walks Up Your Arsenal's menus by script and checks every page, on either disc (--version).

Each route starts the port hidden and muted, from the boot screens, with a fresh empty memory card
folder, and presses the pad by script (OPENRAC_PRESS). Every frame the port writes the front end's
state and the strings the font printed (OPENRAC_RAC3_MENU_LOG), and a picture of the window every
few frames (OPENRAC_SHOT). Each step of a route is a press, then a wait; at the end of the wait the
page must:

- draw: at least one string printed, none empty, none "(null)", and the strings the step expects;
- respond: what the page prints, or its picture, changed after the press (for a step that expects
  a change);
- run: the frames still come (no stuck or crashed process).

The picture of the window at the end of each step is kept as OUT/ROUTE/NN-step.png. OUT/report.md
has a table of every step's result, OUT/report.json the same for a program.
The route also fails if the frame recorder drops a fill between the sampled pages.

    python3 port/tools/game_checks/rac3/menus.py --exe "<the built app's program>" --data <data folder>
        [--version pal|ntsc] [--out build/rac3-menus] [--only ROUTE,...] [--jobs N]
        [--server 127.0.0.1:PORT] [--asm-part <the disc library used by Play>] [--levels <levels>] [--mods <test stack>]

Without --server no route connects to a real endpoint. --server opts into a disposable local game
server with a fresh profile, for the route that logs in and stops at the online menu; online.py plays
the online menu from there. --list shows the routes run only with --only as well. The multiplayer
checks compare the manager's screen, its popup and the focus recorded in the frame log.

--server-jar JAR (the OpenRAC Server's server.jar, run with --java) makes the walker start that
server itself, on loopback ports of its own, and end it by its pid when the route is done.
OPENRAC_PRESS2 supplies pad two on the same clock as OPENRAC_PRESS.

The data folder holds iso_data/rac3/SCES_524.56 (PAL) or SCUS_973.53 (NTSC-U, openrac-rac3-ntsc) and
iso_data/rac3/disc.iso, as for a run by hand (README.md). Both versions tick 60 times a second (PAL
in the game's own 60 Hz mode) and their pages last the same seconds: every wait is counted in
fiftieths, as the routes were first written for PAL at 50 Hz, and run as that many sixtieths
(TICKS). NTSC-U's pages print other strings in places (NTSC_TEXT). Exit
status 0 when every step passes.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import socket
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass, field, replace
from pathlib import Path

# The pad's buttons as OPENRAC_PRESS masks them (active low bits of the report's second byte pair).
BUTTONS = {
    "select": 0x0001, "l3": 0x0002, "r3": 0x0004, "start": 0x0008,
    "up": 0x0010, "right": 0x0020, "down": 0x0040, "left": 0x0080,
    "l2": 0x0100, "r2": 0x0200, "l1": 0x0400, "r1": 0x0800,
    "triangle": 0x1000, "circle": 0x2000, "cross": 0x4000, "square": 0x8000,
}

# Each version's ticks a second (hostgen.json tick_rate); the routes' waits are in WAIT_TICKS.
TICKS = {"pal": 60, "ntsc": 60}
WAIT_TICKS = 50
# What NTSC-U's pages print in place of PAL's strings a step expects (None: the page has no such
# string on NTSC-U, the check is left out).
NTSC_TEXT: dict[str, str | None] = {}

# The port's Video row's name in each language, as the menu log writes it.
VIDEO_NAMES = {"VIDEO", "VID\\x80\\x11O", "V\\x80\\x14DEO"}

HOLD = 4          # frames a button is held
WINDOW = 8        # the frames before a check whose strings it reads
SHOT_EVERY = 10   # a picture every this many frames (a 640x480 window: they are written in time)
WINDOW_SIZE = "640x480"   # --window-size: 1280x960 for pictures to compare with the console's
ASPECT = "4:3"            # --aspect: 16:9 for the menus on a wide window


@dataclass
class Step:
    """A press (or none), then `wait` frames; then the checks."""
    name: str
    press: str | None = None
    wait: int = 60
    expect: list[str] = field(default_factory=list)   # strings the page must print (substrings)
    changes: bool = True                              # what is shown must differ from before the press
    allow_empty: bool = False                         # a page that may print nothing (a picture)
    hold: int = HOLD                                  # frames the buttons are held
    known: str = ""                                   # a failure another branch owns
    absent: list[str] = field(default_factory=list)   # strings the page must no longer print
    pad: int = 1
    mp: dict[str, int] = field(default_factory=dict)  # manager facts that must hold in one frame


@dataclass
class Route:
    """A run of the game from boot: its steps, the frames to the main menu and whether a card is
    in."""
    name: str
    steps: list[Step]
    boot_wait: int = 420   # frames to the main menu (it shows at about 330)
    card: bool = True      # an empty memory card folder in slot 1, or no card at all
    profile: str = ""      # online routes only, with an explicit local endpoint
    fixture: str = ""      # additional requirement, selected explicitly with --only


# Failures another branch owns: shown as known in the report, and not counted in the exit status.
LEVEL_LOAD = ("feat/rac3-programs: the boot program's level load faults (a store at 0x80EFAFxx after "
              "0x003BBDC0 unpacks the level's pack)")

# The main menu's rows top to bottom: LOAD GAME, NEW GAME, MULTIPLAYER, MULTIPLAYER TUTORIAL,
# OPTIONS. Each route starts from the boot screens.
def routes(version: str = "pal") -> list[Route]:
    """Every route through the menus, for VERSION (pal or ntsc)."""
    main = Step("main menu", None, 1, expect=["NEW GAME", "OPTIONS"], changes=False)
    # NTSC-U's Options page has a PROGRESSIVE SCAN row after the 16:9 one (VIDEO here): one row
    # more to SUBTITLES, SOUND and LANGUAGE.
    scan = [Step("to PROGRESSIVE SCAN", "down", 30)] if version == "ntsc" else []
    back_to_main = ["LOAD GAME", "NEW GAME", "OPTIONS"]

    def row(n: int) -> list[Step]:
        return [Step(f"down {i + 1}", "down", 30) for i in range(n)]

    def pad_checks(moves: bool = True) -> list[Step]:
        return [Step("up", "up", 30, changes=moves), Step("down", "down", 30, changes=moves),
                Step("left", "left", 30, changes=False), Step("right", "right", 30, changes=False),
                Step("start", "start", 30, changes=False)]

    return [
        *multiplayer_routes([main, *row(2)]),
        Route("boot", boot_wait=0, steps=[
            Step("legal notice", None, 60, expect=["Sony Computer Entertainment"], changes=False),
            Step("credit screen", None, 160, expect=["A game created and developed by"], changes=False),
            Step("main menu", None, 200, expect=back_to_main, changes=False),
            Step("down", "down", 30), Step("down again", "down", 30), Step("up", "up", 30),
            Step("left", "left", 30, changes=False), Step("right", "right", 30, changes=False),
            Step("triangle", "triangle", 40, changes=False), Step("start", "start", 60, changes=False),
        ]),
        # No memory card: the boot screens' card check, then the menus without one.
        Route("no-card", boot_wait=0, card=False, steps=[
            Step("no card notice", None, 420, expect=["No Memory Card (PS2) inserted"], changes=False),
            Step("continue to the main menu", "cross", 360, expect=back_to_main),
            Step("open LOAD GAME", "cross", 120, expect=["Please insert a Memory Card"]),
            Step("back", "triangle", 90, expect=back_to_main),
            Step("down", "down", 30), Step("open NEW GAME", "cross", 120, expect=["No Memory Card"]),
            Step("triangle", "triangle", 90, expect=back_to_main),
        ]),
        Route("load-game", [main, Step("open LOAD GAME", "cross", 120), *pad_checks(False),
                            Step("cross", "cross", 60, changes=False),
                            Step("back", "triangle", 90, expect=back_to_main)]),
        Route("new-game-no", [main, *row(1), Step("open NEW GAME", "cross", 120, expect=["save file", "Yes", "No"]),
                              *pad_checks(False),
                              Step("no save file", "triangle", 90, expect=["Continue anyway?"]),
                              Step("continue without saving", "cross", 240, allow_empty=True, known=LEVEL_LOAD)]),
        Route("new-game-yes", [main, *row(1), Step("open NEW GAME", "cross", 120, expect=["save file", "Yes", "No"]),
                               Step("create the save file", "circle", 240, expect=["SELECT", "EMPTY"],
                                    known="feat/rac3-saves (#627): func_003932E8's NTSC-U draft reads NTSC-U's "
                                          "buffer top, and the save's icon is read over memory"),
                               Step("start in slot 1", "cross", 300, allow_empty=True, known=LEVEL_LOAD)]),
        # The New Game slot page on a fresh card: the cursor moves over the four slots (the
        # highlighted slot's box), and the dates read the console's clock (sceCdReadClock).
        Route("slots-move", [main, *row(1), Step("open NEW GAME", "cross", 120, expect=["save file"]),
                             Step("create the save file", "circle", 240, expect=["SELECT", "EMPTY", "00.00.00"]),
                             Step("down", "down", 30), Step("down again", "down", 30),
                             Step("up", "up", 30),
                             Step("back", "triangle", 90, expect=back_to_main)]),
        # Multiplayer is the other executable (I5BOOTN.ELF, host/exec.c): its menus (level 39 of its
        # programs) come up with the network notice, on ONLINE PLAY, three rows above EXIT
        # MULTIPLAYER, which starts the boot program again, whose boot screens lead back to the main
        # menu.
        Route("multiplayer", [main, *row(2),
                              Step("open MULTIPLAYER", "cross", 450, expect=["LOCAL PLAY", "EXIT MULTIPLAYER"],
                                   absent=["LOAD GAME"]),
                              Step("down", "down", 30, expect=["EXIT MULTIPLAYER"]),
                              Step("down again", "down", 30, expect=["EXIT MULTIPLAYER"]),
                              Step("down to EXIT MULTIPLAYER", "down", 30, expect=["EXIT MULTIPLAYER"]),
                              Step("exit multiplayer", "cross", 420, expect=back_to_main)]),
        # The tutorial is a movie (skipped by --skip-movies); the main menu comes back after it.
        Route("mp-tutorial", [main, *row(3), Step("open MULTIPLAYER TUTORIAL", "cross", 240, expect=back_to_main,
                                                  changes=False),
                              *pad_checks()]),
        # Options: four rows (VIDEO in the 16:9 row's place, SUBTITLES, SOUND, LANGUAGE), the
        # cursor on the first; Cross on VIDEO opens the port's Video page (Triangle back to the
        # game's rows), Cross toggles the others, R1 opens ADJUST SCREEN, Triangle goes back.
        Route("options", [main, *row(4), Step("open OPTIONS", "cross", 120, expect=["VIDEO", "LANGUAGE", "STEREO"]),
                          Step("open the Video page", "cross", 40, expect=["DISPLAY MODE", "PICTURE"]),
                          Step("back to the game's rows", "triangle", 40, expect=["VIDEO", "SUBTITLES"]),
                          *scan, Step("to SUBTITLES", "down", 30), Step("subtitles on", "cross", 40, expect=["ON"]),
                          Step("subtitles off", "cross", 40),
                          Step("to SOUND", "down", 30), Step("sound mono", "cross", 40, expect=["MONO"]),
                          Step("sound stereo", "cross", 40, expect=["STEREO"]),
                          Step("up", "up", 30), Step("down", "down", 30),
                          Step("left", "left", 30, changes=False), Step("right", "right", 30, changes=False),
                          Step("start", "start", 30, changes=False),
                          Step("back", "triangle", 90, expect=back_to_main)]),
        # Each Options row's picture (the preview beside the list), the VIDEO row's (the 16:9
        # row's own) and the Video page's, which keeps it.
        Route("options-pictures", [main, *row(4), Step("open OPTIONS on VIDEO", "cross", 120, expect=["VIDEO"]),
                                   *[Step("PROGRESSIVE SCAN's picture", "down", 90)] * bool(scan),
                                   Step("SUBTITLES' picture", "down", 90), Step("SOUND's picture", "down", 90),
                                   Step("LANGUAGE's picture", "down", 90),
                                   *[Step(f"up {i}", "up", 40) for i in range(1, 3 + len(scan))],
                                   Step("VIDEO's picture", "up", 90),
                                   Step("open the Video page", "cross", 90, expect=["DISPLAY MODE"]),
                                   Step("down the Video page", "down", 60, expect=["DISPLAY MODE"]),
                                   Step("back to the game's rows", "triangle", 90, expect=["VIDEO", "SUBTITLES"])]),
        Route("adjust-screen", [main, *row(4), Step("open OPTIONS", "cross", 120, expect=["LANGUAGE"]),
                                Step("open ADJUST SCREEN", "r1", 90, expect=["to adjust screen position"]),
                                # The d-pad moves the console's picture (the OSD offset); the port
                                # places the picture itself (common/lib/graph.c), so nothing moves.
                                Step("up", "up", 40, changes=False), Step("down", "down", 40, changes=False),
                                Step("left", "left", 40, changes=False), Step("right", "right", 40, changes=False),
                                Step("continue", "cross", 60, expect=["LANGUAGE"]),
                                Step("back to the main menu", "triangle", 90, expect=back_to_main)]),
        # LANGUAGE cycles English, French, German, Spanish, Italian and back to English; on NTSC-U
        # English, French and Spanish (its action 0x003B64D8: the byte 0, 2, 4).
        Route("language", [main, *row(4), Step("open OPTIONS", "cross", 120, expect=["LANGUAGE"]),
                           *[Step(f"down {i}", "down", 30) for i in range(1, 4 + len(scan))],
                           Step("French", "cross", 60, expect=["LANGUE", "FRAN"]),
                           *([] if scan else [Step("German", "cross", 60, expect=["SPRACHE", "DEUTSCH"])]),
                           Step("Spanish", "cross", 60, expect=["IDIOMA"]),
                           *([] if scan else [Step("Italian", "cross", 60, expect=["LINGUA", "ITALIANO"])]),
                           Step("English", "cross", 60, expect=["LANGUAGE", "ENGLISH"]),
                           Step("back", "triangle", 90, expect=back_to_main)]),
        Route("sly2-demo", [main, Step("hold L1 L2 R1 R2", "l1+l2+r1+r2", 60, expect=["Sly 2"], hold=60),
                            Step("the demo starts", None, 300, allow_empty=True, changes=False)]),
        Route("idle", [main, Step("idle on the main menu", None, 6300, allow_empty=True, changes=False),
                       Step("press after the attract", "cross", 300, allow_empty=True, changes=False),
                       Step("back to the main menu", "triangle", 200, allow_empty=True, changes=False)]),
    ]


def front_screens() -> list[Step]:
    """Open every screen of the port's online menu from the online menu itself, in the menu's order.
    `front` is the screen that is up (openrac_front_screen_id, port/mpui/front/contract.h)."""
    online = 1
    screens = {"find game": 3, "create game": 4, "lobby": 5, "friends": 8, "clan": 9, "stats": 10,
               "servers": 2, "settings": 11}

    def step(name: str, press: str, front: int, wait: int) -> Step:
        return Step(name, press, wait, changes=False, allow_empty=True, mp={"front": front})

    return [one for name, screen in screens.items()
            for one in (step(f"down to {name}", "down", online, 35), step(name, "cross", screen, 60),
                        step(f"back from {name}", "triangle", online, 60))]


def multiplayer_routes(boot: list[Step]) -> list[Route]:
    """Walk the level 39 manager and the maps. The screens' numbers are listed in
    docs/port/MULTIPLAYER_LOBBY.md, section 7.1."""
    title, local, players, profiles, editor = 0x18, 0x15, 0x17, 0, 0x1D
    hub = 0x19
    message = 0x0B

    def page(name: str, press: str | None, screen: int, wait: int = 60, *, popup: int = -1,
             pad: int = 1, **fields: int) -> Step:
        # Some MP widgets draw icon cells or blank separators. Check the actual manager,
        # including the popup above the screen that still owns the background.
        return Step(name, press, wait, changes=False, allow_empty=True, pad=pad,
                    mp=dict(screen=screen, popup=popup, **fields))

    def move(screen: int, *rows: int) -> list[Step]:
        return [page(f"down to widget {n}", "down", screen, 35, focus=n) for n in rows]

    def match(name: str, press: str | None, wait: int = 60, pad: int = 1) -> Step:
        # Overlays 40..55 cover the normal and split maps. Keep the pictures and
        # fail on a stuck loading screen even when there are no logged HUD strings.
        return Step(name, press, wait, changes=bool(press), allow_empty=True, pad=pad, mp={"map": -1})

    entry = [*boot, page("multiplayer title", "cross", title, 450, focus=0)]
    # Local play shows the port's own screens (openrac_front_screen_id) over the game's.
    create, staging, results = 4, 6, 7

    def shown(name: str, press: str, front: int, wait: int = 35, **fields: int) -> Step:
        return page(name, press, local if front == create else players, wait, front=front, **fields)

    setup = [*entry, *move(title, 1), page("local create", "cross", local, 150, front=create)]
    local_join = [shown("local players", "circle", staging, 120, locals=1),
                  shown("join pad two", "circle", staging, 60, pad=2, locals=2),
                  shown("pad two profile", "right", staging, 60, pad=2, locals=2),
                  shown("pad two guest", "left", staging, 60, pad=2, locals=2),
                  shown("pad two skin", "r2", staging, 60, pad=2, locals=2),
                  shown("pad two team", "r1", staging, 60, pad=2, locals=2),
                  shown("down to team and skin", "down", staging, locals=2),
                  shown("team and skin", "cross", staging, 60, locals=2),
                  shown("close team and skin", "triangle", staging, 60, locals=2)]
    # Below the mode: the time limit, the kills, the teams, then the two pages.
    options = [*[shown(f"down to {name}", "down", create) for name in ("kills", "teams", "weapons")],
               shown("weapons", "cross", create, 60), shown("toggle weapon", "cross", create),
               shown("back from weapons", "triangle", create, 60),
               shown("down to advanced options", "down", create),
               shown("advanced options", "cross", create, 60), shown("change option", "cross", create),
               shown("back from options", "triangle", create, 60)]
    pause = [match("pause after first spawn", "start"), match("next enabled item", "down"),
             match("previous item", "up"), match("resume", "triangle"),
             match("scoreboard or tactical map", "select"), match("back to HUD", "select")]
    # func_L39_005E4150 wraps Up to Quit. Circle confirms. Local return mode 5
    # reopens Create.
    quit_game = [match("pause to quit", "start"), match("select quit", "up"),
                 match("confirm quit", "cross")]
    # A new game is a Deathmatch of 20 minutes; three steps down give five.
    timed = [*setup, shown("down to the mode", "down", create), shown("down to the time", "down", create),
             *[shown(f"{minutes} minutes", "left", create) for minutes in (15, 10, 5)], *local_join,
             match("Deathmatch loaded", "start", 900)]
    # A disposable direct server, empty card and the automatic LOGIN in
    # mp_standins.c. First login asks for a city, then the news. The port passes the licence page.
    # ONLINE PLAY opens the game's NETWORK STARTUP page. It lists the one configuration (the
    # OpenRAC server) and waits for Cross, then brings the stand-in link up (about 900 frames).
    login = [*entry, Step("network configurations", "cross", 150, expect=["Select a network configuration"],
                          changes=False),
             page("login and city picker", "cross", profiles, 1050, popup=0x24),
             page("news", "cross", 2, 320),
             page("online play", "cross", hub, 150, focus=0)]
    return [
        Route("mp-local", [*setup, shown("next map", "right", create), shown("previous map", "left", create),
                           shown("down to the mode", "down", create), shown("next mode", "right", create),
                           shown("restore mode", "left", create), shown("down to the time", "down", create),
                           shown("time limit", "right", create), *options,
                           *local_join, shown("drop pad two", "triangle", staging, 60, pad=2, locals=1),
                           shown("rejoin pad two", "circle", staging, 60, pad=2, locals=2),
                           # The game asks before it leaves the local setup.
                           shown("leave confirmation", "triangle", staging, 60, popup=message),
                           shown("leave player setup", "cross", create, 150)]),
        # No picture is written while a map runs, and an untimed split match prints nothing that
        # changes under the pause menu's cursor, so these steps only prove the process runs.
        Route("mp-split", [*setup, *local_join, match("split map", "start", 900),
                           *[replace(s, changes=False) for s in pause],
                           match("pause second viewport", "start", pad=2),
                           match("resume second viewport", "triangle", pad=2)]),
        Route("mp-quit", [*timed, *quit_game, page("local setup after quit", "circle", local, 900, front=create)]),
        Route("mp-results", [*timed, match("live scores", "select"), match("HUD", "select"),
                             page("timed results", None, 0x12, 5 * 60 * WAIT_TICKS + 4500,
                                  front=results),
                             page("back to local setup", "circle", local, 600, front=create)],
              fixture="five-minute match, use --timeout 600"),
        Route("mp-pause", [*timed, match("pause player one", "start"),
                           match("last enabled item", "up"), match("quit prompt", "cross"),
                           match("cancel quit", "triangle"), match("resume", "start"),
                           match("pause again", "start"), match("next item", "down"),
                           match("options branch", "cross"), match("change setting", "right"),
                           match("cancel setting", "triangle"), match("back to the match", "start"),
                           match("pause for the settings", "start"),
                           match("multiplayer settings", "square"),
                           match("close the settings", "triangle")],
              fixture="review the enabled pause branches in the pictures"),
        Route("mp-profiles", [*entry, *move(title, 1, 2), page("profiles", "cross", profiles, 180),
                              page("new profile", "cross", editor, 120),
                              page("name keyboard", "cross", editor, popup=0x13),
                              page("cancel keyboard", "triangle", editor),
                              *move(editor, 1), page("controls", "cross", 0x2A),
                              page("camera setting", "right", 0x2A),
                              page("back from controls", "triangle", editor)]),
        # The way online, which online.py and other tools start from.
        Route("mp-hub", login, profile="WalkHub"),
        # Each command of the online menu below Quick Match, opened and closed again.
        Route("mp-online", [*login, *front_screens()], profile="WalkOnline"),
    ]


def transitions(path: Path) -> list[str]:
    """The log's frames where what is shown (state words, strings) changes: for exploring a page."""
    out = []
    prev = None
    for frame, rec in sorted(read_log(path).items()):
        st = rec["state"]
        key = (st.get("mode"), st.get("state"), st.get("boot"), st.get("screen"),
               tuple(t for _, t in rec["texts"]))
        if key != prev and rec["texts"] or prev is None or key[:4] != prev[:4]:
            out.append(f"{frame}: mode {key[0]} state {key[1]} boot {key[2]} screen {key[3]} "
                       f"held {st.get('held')} | " + " / ".join(key[4]))
            prev = key
    return out


def read_log(path: Path) -> dict[int, dict]:
    """The menu log (OPENRAC_RAC3_MENU_LOG) by frame: its state fields and the texts with their
    places."""
    out: dict[int, dict] = {}
    if not path.exists():
        return out
    for line in path.read_text(errors="replace").split("\n"):
        parts = line.split("\t")
        try:
            frame = int(parts[0])
        except (ValueError, IndexError):
            continue
        state = {}
        texts = []
        for p in parts[1:]:
            if "|" in p and "," in p.split("|", 1)[0]:
                place, text = p.split("|", 1)
                if place == "-1,-1" and text.startswith("@mp "):
                    # Trace metadata from the host, never evidence of a printed label.
                    for entry in text.split()[1:]:
                        key, sep, value = entry.partition("=")
                        if sep:
                            state[f"mp_{key}"] = value
                else:
                    texts.append((place, text))
            elif "=" in p:
                k, v = p.split("=", 1)
                state[k] = v
        out[frame] = {"state": state, "texts": texts}
    return out


def for_version(route: Route, version: str) -> Route:
    """ROUTE as VERSION runs it: its waits in that version's ticks, its strings that version's."""

    def ticks(n: int) -> int:
        return round(n * TICKS[version] / WAIT_TICKS)

    def text(t: list[str]) -> list[str]:
        if version == "pal":
            return t
        return [NTSC_TEXT.get(e, e) for e in t if NTSC_TEXT.get(e, e) is not None]
    steps = [replace(s, wait=ticks(s.wait), expect=text(s.expect), absent=text(s.absent))
             for s in route.steps]
    return replace(route, steps=steps, boot_wait=ticks(route.boot_wait))


def press_spec(route: Route, pad: int = 1) -> tuple[str, list[tuple[Step, int, int]]]:
    """OPENRAC_PRESS for the route, and each step with the frame it presses at and the frame it is
    checked at."""
    at = route.boot_wait
    presses = []
    timeline = []
    for s in route.steps:
        start = at
        if s.pad not in (1, 2):
            raise ValueError(f"invalid pad {s.pad}")
        if s.press and s.pad == pad:
            mask = 0
            for b in s.press.split("+"):
                mask |= BUTTONS[b]
            presses.append(f"{at}:{mask:x}:{s.hold}")
        at += s.wait
        timeline.append((s, start, at))
    return ",".join(presses), timeline


def nearest_shot(shots: Path, frame: int) -> Path | None:
    """The shot taken at FRAME or the last one before it, or None."""
    best = None
    for f in range(frame, frame - 2 * SHOT_EVERY, -1):
        p = shots / f"shot{f}.png"
        if p.exists():
            return p
    return best


def image_hash(p: Path | None) -> str | None:
    """The SHA-1 of a picture file, or None when there is none."""
    return hashlib.sha1(p.read_bytes()).hexdigest() if p and p.exists() else None


def local_server(endpoint: str) -> str:
    """Only disposable loopback servers may receive the scripted logins and game actions."""
    host, _, port = endpoint.partition(":")
    if host not in {"localhost", "127.0.0.1"} or not port.isascii() or not port.isdigit() or not 0 < int(port) <= 65535:
        raise argparse.ArgumentTypeError("use 127.0.0.1:PORT or localhost:PORT with a nonzero port")
    return f"127.0.0.1:{int(port)}"


def der_children(data: bytes) -> list[bytes]:
    """The complete TLVs inside one DER value, in order."""
    out, i = [], 0
    while i < len(data):
        n, j = data[i + 1], i + 2
        if n & 0x80:
            n, j = int.from_bytes(data[j:j + (n & 0x7F)], "big"), j + (n & 0x7F)
        out.append(data[i:j + n])
        i = j + n
    return out


def der_value(tlv: bytes) -> bytes:
    """The contents of one DER TLV."""
    n, j = tlv[1], 2
    if n & 0x80:
        j += n & 0x7F
    return tlv[j:]


def own_data_home(folder: Path) -> dict[str, str]:
    """The environment that keeps the game's data home (its server pins) in FOLDER, away from the
    player's. macOS has no XDG_DATA_HOME: the game goes by HOME there (common/program/options.cpp)."""
    return {"HOME" if sys.platform == "darwin" else "XDG_DATA_HOME": str(folder)}


def accept_rules(where: Path, port: int, home: Path, address: str = "127.0.0.1") -> None:
    """Write the game's list of servers (host/mp_known.c) into the data home HOME, as after the player
    accepted the rules of a walker's own server: its TLS key (SHA-256 of the leaf's
    SubjectPublicKeyInfo, the key the port checks) and its policy (SHA-256 of rules, NUL, privacy).
    Without it the game shows the rules first and waits for the player."""
    import base64
    pem = (where / "data" / "tls" / "server" / "public" / "cert.pem").read_text()
    der = base64.b64decode("".join(pem.split("-----")[2].split()))
    tbs = der_children(der_value(der))[0]
    fields = der_children(der_value(tbs))
    spki = fields[6 if fields[0][0] == 0xA0 else 5]
    env = dict(line.split("=", 1) for line in (where / ".env.defaults").read_text().splitlines()
               if "=" in line and not line.startswith("#"))
    policy = hashlib.sha256(f"{env['SERVER_RULES']}\0{env['SERVER_PRIVACY']}".encode()).hexdigest()
    folder = home / ("Library/Application Support/OpenRAC" if sys.platform == "darwin" else "openrac")
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "rac3-servers.txt").write_text(
        f"1\n{address}\t{port}\t0\t{hashlib.sha256(spki).hexdigest()}\t{policy}\tMenu walker\n")


def mp_problems(step: Step, state: dict) -> list[str]:
    """Match all manager fields at once. A fresh screenshot cannot prove a popup closed."""
    problems = []
    for key, want in step.mp.items():
        value = state.get(f"mp_{key}")
        if key == "map" and want == -1:
            matches = value is not None and value.isdigit() and 40 <= int(value) <= 55
        else:
            matches = value == str(want)
        if not matches:
            problems.append(f"mp {key} expected {want}, saw {value}")
    return problems


def run_route(route: Route, exe: Path, data: Path, out: Path, timeout: float,
              extra: tuple[str, ...] = (), server: str = "", data_home: Path | None = None) -> dict:
    """Play one route hidden, check each step and return the route's result with one entry per
    step."""
    endpoint = local_server(server) if route.profile else "127.0.0.1:0"
    rdir = out / route.name
    if rdir.exists():
        shutil.rmtree(rdir)
    (rdir / "shots").mkdir(parents=True)
    (rdir / "card").mkdir()
    (rdir / "controls").mkdir()
    card = ["--cards", str(rdir / "card")] if route.card else ["--no-card"]
    press, timeline = press_spec(route)
    end = timeline[-1][2] + 10
    env = {k: v for k, v in os.environ.items() if not k.startswith("OPENRAC_")}
    env.update({
        "OPENRAC_HIDDEN": "1", "SDL_AUDIO_DRIVER": "dummy", "SDL_AUDIODRIVER": "dummy",
        "OPENRAC_SERVER": endpoint,
        "OPENRAC_PRESS": press, "OPENRAC_RAC3_MENU_LOG": str(rdir / "menu.log"),
        "OPENRAC_SHOT": f"{SHOT_EVERY}:{rdir / 'shots' / 'shot'}",
    })
    press2, _ = press_spec(route, 2)
    if press2:
        env["OPENRAC_PRESS2"] = press2
    if any(step.mp for step in route.steps):
        env["OPENRAC_RAC3_MP_SCREENS"] = "1"
        env["OPENRAC_RAC3_NET_LOG"] = "1"
    if route.profile:
        env["OPENRAC_RAC3_PROFILE"] = route.profile
    if data_home is not None:
        # The walker's own server has a certificate of its own: its pin stays out of the player's.
        env.update(own_data_home(data_home))
    # A small window: its pictures are written as fast as they come, so a crash loses none.
    (rdir / "settings.ini").write_text(f"window_size = {WINDOW_SIZE}\naspect = {ASPECT}\n")
    cmd = [str(exe), "--data", str(data), *card, "--controls", str(rdir / "controls"),
           *extra, "--window", "--skip-movies",
           "--settings", str(rdir / "settings.ini"), "--frames", str(end)]
    started = time.monotonic()
    with (rdir / "run.log").open("w") as log:
        try:
            exit_code = subprocess.run(cmd, env=env, stdout=log, stderr=subprocess.STDOUT, timeout=timeout).returncode
        except subprocess.TimeoutExpired:
            exit_code = "timeout"
    # A fade can lose a fill before the first page or between two checks. Keep the first
    # diagnostic for the route even if all the sampled pages drew correctly.
    with (rdir / "run.log").open(errors="replace") as log:
        dropped_fill = next((line.strip() for line in log if "frame recorder: command " in line
                             and " Fill anchor " in line and " dropped:" in line), None)
    frames = read_log(rdir / "menu.log")
    last = max(frames) if frames else -1
    results = []
    before_texts = None
    before_img = None
    for i, (s, start, check) in enumerate(timeline):
        rec = frames.get(check) or frames.get(check - 1) or {}
        if s.mp:
            rec = next((frames[f] for f in range(check, check - WINDOW, -1)
                        if any(k.startswith("mp_") for k in frames.get(f, {}).get("state", {}))), rec)
        # The strings of the step's last frames together: some pages blink (a frame in eight
        # without its text).
        texts = list(dict.fromkeys(t for f in range(check - WINDOW + 1, check + 1)
                                   for _, t in frames.get(f, {}).get("texts", [])))
        shot = nearest_shot(rdir / "shots", check)
        kept = None
        if shot:
            kept = rdir / f"{i:02d}-{s.name.replace(' ', '-').replace('/', '-')}.png"
            shutil.copyfile(shot, kept)
        problems = []
        state = rec.get("state", {})
        problems.extend(mp_problems(s, state))
        if i == len(timeline) - 1 and exit_code != 0:
            problems.append(f"process exit {exit_code}")
        if last < check:
            problems.append(f"no frame {check} (the run ended at {last}, exit {exit_code})")
        else:
            if not texts and not s.allow_empty:
                problems.append("nothing printed")
            # The Options page's VIDEO row has no value: its cell prints empty by design. Its name
            # is in the game's language (French VIDÉO, Spanish VÍDEO, in the font's codes).
            if not s.mp and any(t.strip() == "" for t in texts) and not VIDEO_NAMES.intersection(texts):
                problems.append("an empty string printed")
            if any("(null)" in t for t in texts):
                problems.append("(null) printed")
            joined = "\n".join(texts)
            for e in s.expect:
                if e not in joined:
                    problems.append(f"'{e}' not printed")
            for e in s.absent:
                if e in joined:
                    problems.append(f"'{e}' still printed")
            img = image_hash(shot)
            if s.changes and s.press and before_texts is not None and texts == before_texts and img == before_img:
                problems.append(f"no change after {s.press}")
            before_img = img
        before_texts = texts
        results.append({
            "step": s.name, "press": s.press, "pad": s.pad, "frame": check, "state": state,
            "texts": texts, "picture": str(kept) if kept else None, "problems": problems, "known": s.known,
        })
    shutil.rmtree(rdir / "shots", ignore_errors=True)
    (rdir / "pages.txt").write_text("\n".join(transitions(rdir / "menu.log")) + "\n")
    return {"route": route.name, "exit": exit_code, "last_frame": last, "dropped_fill": dropped_fill,
            "seconds": round(time.monotonic() - started, 1), "steps": results}


def result(s: dict) -> str:
    """One step's verdict as text: "ok", or "FAIL" with its problems (and whether they are
    known)."""
    if not s["problems"]:
        return "ok"
    known = f" (known, {s['known']})" if s["known"] else ""
    return "FAIL" + known + ": " + "; ".join(s["problems"])


def report(results: list[dict], out: Path) -> bool:
    """Write both reports. Require no dropped fills and no unexpected step failures."""
    ok = True
    lines = ["| route | step | press | result | state | strings |", "|---|---|---|---|---|---|"]
    for r in results:
        if r.get("dropped_fill"):
            ok = False
            lines.append(f"| {r['route']} | recorder | | FAIL: {r['dropped_fill']} | | |")
        for s in r["steps"]:
            good = not s["problems"]
            ok &= good or bool(s["known"])
            st = s["state"]
            state = f"mode {st.get('mode')} state {st.get('state')} screen {st.get('screen')}" if st else ""
            if any(k.startswith("mp_") for k in st):
                state = " ".join(f"{k[3:]}={v}" for k, v in st.items() if k.startswith("mp_"))
            texts = "; ".join(dict.fromkeys(s["texts"]))[:160].replace("|", "/")
            pad = "P2 " if s.get("pad") == 2 else ""
            lines.append(f"| {r['route']} | {s['step']} | {pad}{s['press'] or ''} | "
                         f"{result(s)} | {state} | {texts} |")
    (out / "report.md").write_text("\n".join(lines) + "\n")
    (out / "report.json").write_text(json.dumps(results, indent=1))
    return ok


PORTS_TAKEN: set[int] = set()
PORTS_LOCK = threading.Lock()


def free_port_block(base: int = 20000) -> int:
    """A port P on loopback whose P, P + 1 (the mod sets) and P + 7 (the hub) are all free, and
    that no other server of this walk was given."""
    for port in range(base, base + 2000, 16):
        with PORTS_LOCK:
            if port in PORTS_TAKEN:
                continue
            PORTS_TAKEN.add(port)
        held = []
        try:
            for offset in (0, 1, 7):
                sock = socket.socket()
                held.append(sock)
                sock.bind(("127.0.0.1", port + offset))
            return port
        except OSError:
            PORTS_TAKEN.discard(port)
            continue
        finally:
            for sock in held:
                sock.close()
    raise RuntimeError("no free block of loopback ports")


class LocalServer:
    """The OpenRAC Server's jar, run on loopback ports of its own (hub and game server in one
    process, no accounts) with fresh state, and ended by its pid. `ui` is the folder with its menu
    descriptions, none by default; `custom_map` is the one map file it offers."""

    def __init__(self, jar: Path, java: str, where: Path, ui: Path | None = None,
                 custom_map: Path | None = None):
        self.jar, self.java, self.where = jar, java, where
        self.ui = ui.resolve() if ui else where / "ui"
        self.custom_map = custom_map
        self.proc: subprocess.Popen | None = None
        self.port = 0

    @property
    def endpoint(self) -> str:
        """The address the game is given."""
        return f"127.0.0.1:{self.port}"

    def start(self) -> None:
        """Start the server and wait until it takes connections."""
        defaults = self.jar.parent / ".env.defaults"
        if not defaults.is_file():
            raise RuntimeError(f"the server needs its .env.defaults beside the jar: {defaults}")
        if self.where.exists():
            shutil.rmtree(self.where)
        (self.where / "ui").mkdir(parents=True)
        shutil.copyfile(defaults, self.where / ".env.defaults")
        settings = {}
        if self.custom_map:
            (self.where / "maps").mkdir()
            shutil.copy(self.custom_map, self.where / "maps")
            # Nothing listens on that proxy: the maps of openrac.dev/mods stay out.
            settings = {"CUSTOM_MAPS": "true", "JAVA_TOOL_OPTIONS": "-Dhttps.proxyHost=127.0.0.1 -Dhttps.proxyPort=1"}
        self.port = free_port_block()
        with (self.where / "server.log").open("w") as log:
            self.proc = subprocess.Popen(
                [self.java, "-jar", str(self.jar.resolve()), "--mode", "all", "--port", str(self.port),
                 "--hub-port", str(self.port + 7), "--http-port", str(self.port + 1),
                 "--ui-directory", str(self.ui), "--debugging", "true"],
                cwd=self.where, stdout=log, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
                # Its website takes any free ports, so that several servers can run at once. It listens on
                # one address, so that badlink.py can have its port on another.
                env={**os.environ, "HOST": "127.0.0.1", "API_PORT": "0", "ADMIN_WEB_PORT": "0", **settings})
        deadline = time.monotonic() + 90
        while time.monotonic() < deadline:
            if self.proc.poll() is not None:
                raise RuntimeError(f"the server ended at once (exit {self.proc.returncode}), see {self.where / 'server.log'}")
            try:
                for offset in (0, 7):
                    socket.create_connection(("127.0.0.1", self.port + offset), 1).close()
                return
            except OSError:
                time.sleep(0.5)
        self.stop()
        raise RuntimeError(f"the server took no connection in 90 s, see {self.where / 'server.log'}")

    def stop(self) -> None:
        """End the server this object started."""
        if self.proc is not None and self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(15)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()


def run_online(online: list[Route], a: argparse.Namespace, extra: tuple[str, ...], out: Path) -> list[dict]:
    """Raise a server, walk the ONLINE routes against it and end it again whatever happens."""
    where = out / "server"
    server = LocalServer(a.server_jar, a.java, where)
    try:
        server.start()
        if a.accept_rules:
            for route in online:
                accept_rules(server.where, server.port, out / f"{route.name}-home")
        with ThreadPoolExecutor(a.jobs) as pool:
            return list(pool.map(lambda r: run_route(r, a.exe, a.data, out, a.timeout, extra, server.endpoint,
                                                     data_home=out / f"{r.name}-home"), online))
    except RuntimeError as problem:
        # A server that cannot be raised fails its routes in the report, and not the whole walk.
        return [{"route": r.name, "exit": "server", "last_frame": -1, "dropped_fill": None, "seconds": 0,
                 "steps": [{"step": "server", "press": None, "pad": 1, "frame": 0, "state": {}, "texts": [],
                            "picture": None, "problems": [str(problem)], "known": ""}]} for r in online]
    finally:
        server.stop()


def main() -> int:
    """Run the routes and return 1 for dropped fills or unexpected step failures."""
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--exe", type=Path, required=True)
    ap.add_argument("--version", choices=sorted(TICKS), default="pal",
                    help="the disc the program is built for: pal (openrac-rac3-pal) or ntsc (openrac-rac3-ntsc)")
    ap.add_argument("--data", type=Path, required=True)
    ap.add_argument("--asm-part", type=Path, help="installed game's disc library")
    ap.add_argument("--levels", type=Path, help="exported levels of the same version")
    ap.add_argument("--mods", type=Path, help="use a prepared test stack, otherwise disable mods")
    ap.add_argument("--out", type=Path, default=Path("build/rac3-menus"))
    ap.add_argument("--only", default="")
    ap.add_argument("--server", type=local_server, default=None, metavar="127.0.0.1:PORT",
                    help="include direct-server multiplayer walks against this local game server")
    ap.add_argument("--server-jar", type=Path, default=None, metavar="server.jar",
                    help="the OpenRAC Server's jar (with its .env.defaults beside it): the walker runs its own "
                         "server for the online routes")
    ap.add_argument("--java", default="java", help="the program that runs --server-jar")
    ap.add_argument("--ask-rules", dest="accept_rules", action="store_false",
                    help="do not accept the server's rules beforehand: the game shows them at the login")
    ap.add_argument("--jobs", type=int, default=3)
    ap.add_argument("--timeout", type=float, default=300)
    ap.add_argument("--list", action="store_true", help="the routes and their steps")
    ap.add_argument("--window-size", default=WINDOW_SIZE, metavar="WxH",
                    help="the window (and pictures); larger windows need longer waits per picture")
    ap.add_argument("--aspect", default=ASPECT, metavar="W:H", help="the picture's shape, as the settings write it")
    a = ap.parse_args()
    globals().update(WINDOW_SIZE=a.window_size, ASPECT=a.aspect)
    todo = [for_version(r, a.version) for r in routes(a.version) if not a.only or r.name in a.only.split(",")]
    if a.list:
        for r in todo:
            note = f" [{r.fixture}]" if r.fixture else " [--server]" if r.profile else ""
            print(r.name + note + ": " + ", ".join(s.name for s in r.steps))
        return 0
    if a.only:
        missing = set(a.only.split(",")) - {r.name for r in todo}
        if missing:
            ap.error(f"unknown menu routes {sorted(missing)}")
        if any(r.profile for r in todo) and not (a.server or a.server_jar):
            ap.error("online menu routes require --server 127.0.0.1:PORT or --server-jar")
    else:
        todo = [r for r in todo if not r.fixture and (not r.profile or a.server or a.server_jar)]
    if not todo:
        ap.error("no matching menu routes")
    extra = []
    for option, path in (("--asm-part", a.asm_part), ("--levels", a.levels), ("--mods", a.mods)):
        if path is not None:
            if not (path.is_file() if option == "--asm-part" else path.is_dir()):
                ap.error(f"{option} path is missing or has the wrong type: {path}")
            extra.extend((option, str(path.resolve())))
    if not a.mods:
        extra.append("--no-mods")
    a.out.mkdir(parents=True, exist_ok=True)
    out = a.out.resolve()
    a.exe, a.data = a.exe.resolve(), a.data.resolve()
    # With --server-jar the online routes run against a server of the walker's own, side by side with
    # the rest.
    own = [r for r in todo if r.profile and a.server_jar]
    rest = [r for r in todo if r not in own]
    with ThreadPoolExecutor(1) as served, ThreadPoolExecutor(a.jobs) as pool:
        online = served.submit(run_online, own, a, tuple(extra), out) if own else None
        results = list(pool.map(lambda r: run_route(r, a.exe, a.data, out, a.timeout, tuple(extra),
                                                     a.server or ""), rest))
        if online is not None:
            results.extend(online.result())
    order = {r.name: n for n, r in enumerate(todo)}
    results.sort(key=lambda r: order[r["route"]])
    ok = report(results, a.out)
    print((a.out / "report.md").read_text())
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
