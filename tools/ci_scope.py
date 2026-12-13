# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""Decide which checks a run needs, from the files it changes (.crow/scripts/ci.sh, scope).

  ci_scope.py [--since COMMIT]                 what the checks need, as key=value lines
  ci_scope.py decomp-games [--since COMMIT]    which decomps' tool checks it needs (games=[...])

--since gives the change: a merge queue batch against develop. Without it everything is checked
(a dev release, a manual run).

The games (hostgen and each version's build) and Windows build only when everything is checked.
A game that breaks there is fixed on develop. The exceptions are Going Commando and Up Your
Arsenal on Windows (windows_parts): a change to that game, hostgen or the games' build builds
them too, since no other run builds them on Windows. Otherwise a change builds the port's shared
part alone, and skips what its files cannot affect: the launcher's jobs when it changes only
port/, the port's jobs when it changes only launcher/, and any build for Markdown that no build or
test reads (MARKDOWN_READ). Anything unclear (CI files, this file, a failed git call) checks
everything.
"""

import argparse
import fnmatch
import json
import re
from pathlib import Path
import subprocess
import sys

# The checkout.
ROOT = Path.cwd()

# Paths whose change checks everything.
EVERYTHING = (".crow/", "tools/ci_scope.py", "tools/ci_port_tests.py")


def pushed_paths(before):
    """Files changed since BEFORE, or None on error."""
    try:
        diff = subprocess.check_output(
            ["git", "diff", "--no-renames", "--name-only", "-z", before, "HEAD", "--"])
    except (OSError, subprocess.CalledProcessError):
        return None
    paths = [path.decode("utf-8", "surrogateescape") for path in diff.split(b"\0")[:-1]]
    return paths or None


# Markdown a build or test reads: the native env test checks DEBUGGING.md against its registry.
MARKDOWN_READ = ("docs/port/DEBUGGING.md",)


def is_docs(path):
    return path.startswith("docs/") and path.endswith(".md") and path not in MARKDOWN_READ


def is_text(path, removed=frozenset()):
    """True for Markdown no build or test reads. A removed page still checks as before: the
    launcher's test wants every page actions.json links to exist."""
    return path.endswith(".md") and path not in MARKDOWN_READ and path not in removed


# Releases carried from another that players play: built whenever their primary is.
PLAYED = ("rac2-pal", "rac2-ntsc2")


def carried(root=ROOT):
    """The programs built from another program's code (hostgen.json "release")."""
    return {json.loads(path.read_text(encoding="utf-8"))["id"]
            for path in sorted((root / "port/game").glob("*/hostgen.json"))
            if "release" in json.loads(path.read_text(encoding="utf-8"))}


def programs(root=ROOT):
    """Each game program's id, and whether it is a release carried from another (and not PLAYED)."""
    found = {}
    for path in sorted((root / "port/game").glob("*/hostgen.json")):
        data = json.loads(path.read_text(encoding="utf-8"))
        found[data["id"]] = "release" in data and data["id"] not in PLAYED
    return found


# Files outside the port that its build reads (the icons, the version).
PORT_READS = ("launcher/src-tauri/icons/", "launcher/src-tauri/tauri.conf.json", "docs/port/DEBUGGING.md")
# Files outside launcher/ that the launcher's Rust side reads (include_str!, its checkout tests).
LAUNCHER_READS = re.compile(r"^port/(game/[^/]+/(differences\.json|icon\.png|hostgen\.json)$"
                            r"|platform/bindings\.(cpp|h)$|enhanced/lighting/profiles/)")
# Files outside launcher/ that the launcher's pages import (src/lib/mock.ts and the tests).
PAGES_READS = re.compile(r"^(games/[^/]+/game\.json|port/game/[^/]+/differences\.json"
                         r"|port/platform/bindings\.(cpp|h)|progress/summary\.json"
                         r"|sdk/include/openrac/keys\.h)$")
SHARED_SOURCES = ("port/CMakeLists.txt", "port/tests", "port/renderer", "port/runtime", "port/platform",
                  "port/scene", "port/enhanced", "port/viewer", "port/game/common")


def shared_game_dirs(root=ROOT):
    """The port/game/<dir> folders the shared build and its tests compile or read: a change there
    also needs the shared part and the enhanced build."""
    found = set()
    for top in SHARED_SOURCES:
        base = root / top
        files = [base] if base.is_file() else (p for p in base.rglob("*") if p.is_file())
        for path in files:
            if path.suffix not in (".txt", ".cmake", ".c", ".cpp", ".h", ".hpp", ".py", ".json"):
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            if path.name == "CMakeLists.txt":
                text = text.split("if(OPENRAC_PORT_GAMES)")[0]
            found.update(re.findall(r"game/([A-Za-z0-9_-]+)/", text))
    found.discard("common")
    return found


# The programs the Windows port job builds (.crow/port-windows.yaml), each in its own run,
# when everything is checked: rac1-pal with the runtime's tests and hostgen's, Going Commando's
# PAL release (its own code and release tables), and Up Your Arsenal's programs, whose ~34,000
# generated files and two translations (the game and its multiplayer executable) are the biggest a
# player's Windows build makes.
WINDOWS_PARTS = ("rac1-pal", "rac2-pal", "rac3-pal", "rac3-ntsc")
# The Windows parts a change builds when it touches what they read: the game's own
# folders and its decomp, hostgen (which translates the decomp's C on the player's computer), and
# the build the launcher runs (tools/build_port.py, the games' CMake). Up Your Arsenal had never
# been built on Windows before these parts. Not the code every game shares (port/game/common/...),
# which the Linux parts build and rac1-pal's Windows part with everything: a Windows
# build of Up Your Arsenal is too slow for every change of the port's.
WINDOWS_GAME_PARTS = {
    "rac2": ("rac2-pal",),
    "rac3": ("rac3-pal", "rac3-ntsc"),
}
WINDOWS_BUILD_READS = ("port/tools/hostgen/", "port/cmake/Games.cmake", "port/CMakePresets.json",
                       "tools/build_port.py", "tools/build_port_tools.py", "tools/openrac_common/")
# The job itself and this file: a change there builds every Windows part a change can build.
WINDOWS_CI = (".crow/port-windows.yaml", ".crow/scripts/", "tools/ci_scope.py")


# What the mod SDK's checks and builds read (.crow/sdk*.yaml).
SDK_READS = ("sdk/*", "docs/port/MODS.md", ".crow/sdk*.yaml", "port/game/common/mods.cpp",
             "port/game/common/mod_play.cpp", "port/game/common/mod_api/*", "port/game/*/host/play.c")


def sdk_needed(paths):
    """Whether PATHS (None: everything) need the SDK's checks."""
    if paths is None:
        return True
    return any(path.startswith(EVERYTHING) or any(fnmatch.fnmatchcase(path, p) for p in SDK_READS)
               for path in paths)


def windows_parts(paths):
    """The Windows parts PATHS (None: everything) need."""
    if paths is None:
        return list(WINDOWS_PARTS)
    wanted = set()
    for game, parts in WINDOWS_GAME_PARTS.items():
        reads = (f"port/game/{game}/", f"port/game/{game}-", f"games/{game}/", *WINDOWS_BUILD_READS)
        if any(path.startswith(WINDOWS_CI) or (path.startswith(reads) and not path.endswith(".md"))
               for path in paths):
            wanted.update(parts)
    return [part for part in WINDOWS_PARTS if part in wanted]


def plan(paths, known, shared=frozenset(), removed=frozenset()):
    """What to run for PATHS (None: everything), with KNOWN from programs(), SHARED from
    shared_game_dirs() and REMOVED the paths the change deletes."""
    result = full_plan(paths, known, shared, removed)
    # Windows: every part of WINDOWS_PARTS with everything, else the parts of WINDOWS_GAME_PARTS
    # whose game, hostgen or the games' build the change touches.
    result["windows_parts"] = windows_parts(paths) if not result["docs_only"] else []
    result["windows"] = bool(result["windows_parts"])
    result["sdk"] = sdk_needed(paths)
    result["launcher_systems"] = ((["Linux", "Windows"] if paths is None else ["Linux"])
                                  if result["launcher"] else [])
    return result


def full_plan(paths, known, shared=frozenset(), removed=frozenset()):
    """Every check PATHS can affect (None: everything, every game's build too); the arguments are
    plan()'s. Short of everything, the port builds only its shared part (port_parts ["common"])."""
    every = sorted(known)
    everything = {"docs_only": False, "launcher": True, "pages": True, "port": True,
                  "enhanced": True, "port_parts": ["common", *every]}
    if paths is None:
        return everything
    if any(path.startswith(EVERYTHING) for path in paths):
        return {**everything, "port_parts": ["common"]}
    if all(map(is_docs, paths)):
        return {**everything, "docs_only": True, "launcher": False, "pages": False, "port": False,
                "enhanced": False, "port_parts": []}
    # Markdown that no build or test reads, wherever it is (port/docs, sdk/docs, release notes).
    quiet = [path for path in paths if path.startswith(PORT_READS) or not is_text(path, removed)]
    launcher = any(not path.startswith(("port/", "docs/")) or LAUNCHER_READS.match(path)
                   for path in quiet)
    pages = any(path.startswith("launcher/") or PAGES_READS.match(path) for path in quiet)
    port_paths = [path for path in quiet
                  if path.startswith(PORT_READS) or not path.startswith(("launcher/", "docs/"))]
    common = False
    for path in port_paths:
        bits = path.split("/")
        if bits[:2] == ["port", "game"] and len(bits) > 3 and bits[2] != "common":
            # A game's own folder (port/game/<program>/ or port/game/rac1/): its build is the
            # dev release's; the shared part only when its tests compile that folder.
            game = bits[2].split("-")[0]
            if any(p == bits[2] or p.startswith(game + "-") for p in every):
                common = common or bits[2] in shared
                continue
        if bits[0] == "games" and len(bits) > 2:
            # A decomp: the repository job checks its tools; the games build for a dev release.
            continue
        # Anything else the port reads: the shared part and its tests.
        common = True
    return {"docs_only": False, "launcher": launcher, "pages": pages, "port": common,
            "enhanced": common, "port_parts": ["common"] if common else []}


# The games whose decomp has tool checks of its own in the repository job (ci.sh lint-repo).
DECOMP_GAMES = ("rac1", "rac2", "rac4", "rac5", "rac6")


def decomp_games(paths):
    """The games of DECOMP_GAMES whose tool checks PATHS (None: everything) needs."""
    if paths is None or any(path.startswith(EVERYTHING) for path in paths):
        return list(DECOMP_GAMES)
    return [game for game in DECOMP_GAMES
            if any(path.startswith(f"games/{game}/") or path == ".gitmodules" for path in paths)]


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("what", nargs="?", choices=["decomp-games"])
    parser.add_argument("--since", metavar="COMMIT")
    args = parser.parse_args(argv)
    paths = pushed_paths(args.since) if args.since else None
    if args.what == "decomp-games":
        result = {"games": decomp_games(paths)}
    else:
        removed = frozenset(path for path in paths or () if not (ROOT / path).exists())
        result = plan(paths, programs(), shared_game_dirs(), removed)
    for key, value in result.items():
        print(f"{key}={json.dumps(value) if isinstance(value, list) else str(value).lower()}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
