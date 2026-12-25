#!/usr/bin/env python3
"""
Puts together the copy of OpenRAC an installed launcher carries, so that a
player needs nothing but the image of their own disc: no checkout, no Python,
no compiler.

  python3 tools/bundle_standalone.py OUT [--game-build DIR] [--python DIR]
  python3 tools/bundle_standalone.py OUT --android [--python DIR]

OUT (launcher/src-tauri/resources/openrac for an installer) gets:

  STANDALONE                 what this is and what it was made from
  tools/, extractor/            the set-up and the level tools, as they are here
                             (tools/openrac_common with them: they import it)
  port/polaris/enhanced/lighting/profiles  authored lighting settings, emission catalogs and moby seeds
  games/*/game.json          the catalogue the launcher lists
  progress/summary.json      how far each decompilation is
  launcher/actions.json      the player's actions only, writing to the
                             launcher's data folder (a carried copy is read-only)
  port/build/release/        the game built for this system (--game-build:
                             the folder tools/build_port.py built into), with
                             the libraries beside it; on macOS each game is its
                             application bundle, apps/openrac-<id>/<title>.app.
                             A Linux or macOS program goes without its debug info
                             (its symbols stay, for a crash report's backtrace):
                             three quarters of its size on Linux, a fifth on
                             macOS, which every installer would compress and
                             every player download.
                             A Windows program goes with Microsoft's C++
                             runtime beside it, which a new Windows lacks
  python/                   a Python to run the tools (--python: an unpacked
                             python-build-standalone "install_only" archive),
                             without what they never use (copy_python)
  port/asm-part/<game>/      for a game whose code is still partly in assembly
  tools/asm_part.py          (Up Your Arsenal), what builds that part from the
  port/tools/hostgen/        player's disc on their computer (--asm-part-kit: a
  tools/part-zig/            kit, tools/asm_part.py kit; --part-zig: an unpacked
                             Zig, whose program compiles and links it), and the
                             step that runs it, "Build the game from your disc"

--android makes the copy the Android launcher carries in its APK
(tools/build_android.py; docs/port/ANDROID.md). The games and the Python
program are libraries of the APK there, which the launcher links into place
when it unpacks the copy (OpenracSetup.kt): the copy has no port/build/, and
--python names a PYTHONHOME (lib/python3.N with its lib-dynload), not a
python-build-standalone archive.

The launcher finds it in its resources (launcher/core/src/detect.rs,
bundled_root) and uses it when there is no checkout. Without --game-build or
--python the copy is made without them, which is enough to try the launcher's
side against it (OPENRAC_ROOT=OUT); an installer needs both.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import sys
from pathlib import Path

import asm_part
from openrac_common import files, games, paths, proc

ROOT = paths.repo_root()


def levels_format() -> int:
    """Ratchet & Clank's level export format, which names the check's stamp."""
    text = (ROOT / "extractor" / "port.py").read_text(encoding="utf-8")
    formats = json.loads(re.search(r"^GAME_FORMATS = (\{.*\})$", text, re.MULTILINE).group(1))
    return formats.get("rac1", int(re.search(r"^FORMAT = (\d+)$", text, re.MULTILINE).group(1)))


# What the level check writes once every level is whole, and Play waits for
# (port/game/common/program/levels.cpp check_levels).
STAMP = f"verified-{levels_format()}.json"
# What extractor/extract.py port writes last, once every level is whole: the levels are ready by it.
LEVELS_STAMP = f"levels-{levels_format()}.json"

# What a player's launcher offers for a version, from launcher/actions.json. The rest (the
# decompilation's builds and checks, building the port, the tools' tests) needs a checkout.
PLAY = ("disc-files", "port-levels", "port-levels-check", "probe-bake", "play")
# Mods: models and textures, sounds, packs, and playing with them. In a checkout they work in its
# assets/; the carried copy is read-only, so they work in the data folder instead (MOD_FOLDERS). The
# level editor's own steps come with OpenRAC Editor, which the launcher downloads (its
# openrac/editor.json; launcher/core/src/editor_install.rs puts its folders in the same places).
MODS = ("assets-export", "assets-import", "audio-export", "audio-export-all", "audio-import", "overrides-add",
        "overrides-stack", "play-edited", "interface-export", "interface-run")
KEEP = PLAY + MODS
# Where a checkout's folders for version <game>/<version> go in the carried copy, longest first:
# the levels the port draws, the level editor's projects, and the packed levels.
MOD_FOLDERS = (("{root}/assets/port/", "port"), ("assets/port/", "port"), ("assets/levels/", "levels"),
               ("{root}/assets/packed/", "packed"), ("assets/packed/", "packed"))

# Audio authoring is independent of the level-editor action registry.
MODS += ("audio-recipe",)
KEEP += ("audio-recipe",)
# Where the carried copy writes instead of the checkout's assets/port/<game>/<version>. {data} is the
# game's, shared by its versions: each version's levels are <data>/port/<version>, which is also where
# the program looks without --levels.
LEVELS_ROOT = "{data}/port"
# The programs carried when the build has them, every version a launcher carries on some system
# (game.json "ship", openrac_common.games.shipped); the first is required.
GAMES = tuple(f"openrac-{game}" for game in games.shipped())
# The tools carried beside them when the build has them: the enhanced lighting's probe baker
# (tools/build_port.py --probe-baker), Embree built into it, including its interior inference stage.
TOOLS = ("openrac-enhanced-baker",)
# Each game's states program (a plain program on every system, no application bundle): the level
# editor runs it to see how the game starts a level's mobys (docs/port/MOBY_STATES.md).
STATES = tuple(f"{game}-states" for game in GAMES)
# What a Windows program built against MSVC's libraries imports and Windows does not always have:
# without them it does not start ("MSVCP140.dll was not found"). Only the Visual C++ Redistributable
# or Visual Studio installs them, and a player needs neither when they are beside the program.
WINDOWS_RUNTIME = ("msvcp140.dll", "msvcp140_2.dll", "vcruntime140.dll", "vcruntime140_1.dll")
# Where the copy keeps Zig, which builds a game's part from the player's disc (tools/asm_part.py
# ZIG_FOLDER), and what of its lib/ it keeps besides the program (asm_part.ZIG_MACOS_LIB): on macOS
# its own Mach-O linker reads them.
PART_ZIG = "tools/part-zig"
PART_ZIG_LIB = {"macos": ("lib/std/std.zig", "lib/libc/darwin")}
# Zig's licenses (its own; LLVM's, for its Clang and lld) and, by system, those of the system headers
# the kit carries from it: mingw-w64's, glibc's.
PART_ZIG_LICENSES = {"LICENSE": "LICENSE", "lib/libcxx/LICENSE.TXT": "LLVM-LICENSE.TXT",
                     "lib/libc/mingw/COPYING": "MINGW-W64-COPYING", "lib/libc/glibc/LICENSES": "GLIBC-LICENSES"}
# Authored settings travel with the exporter, rather than depending on a source checkout.
PROBE_PROFILES = "port/polaris/enhanced/lighting/profiles"
WATER_PROFILES = "port/polaris/enhanced/water/profiles"


def levels_folder(key: str) -> str:
    """The data folder's place for version KEY's levels: <data>/port/<version>."""
    return f"{LEVELS_ROOT}/{key.split('/')[-1]}"


def in_data_folder(text: str, key: str) -> str:
    """TEXT with version KEY's checkout folders (MOD_FOLDERS) moved into the data folder:
    assets/levels/rac1/pal/level_{level} becomes {data}/levels/pal/level_{level}."""
    version = key.split("/")[-1]
    for prefix, kind in MOD_FOLDERS:
        text = text.replace(f"{prefix}{key}", f"{{data}}/{kind}/{version}")
    return text


def moved(value, key: str):
    """VALUE (an action's field: a string, a list or a dict of them) with in_data_folder applied."""
    if isinstance(value, str):
        return in_data_folder(value, key)
    if isinstance(value, list):
        return [moved(v, key) for v in value]
    if isinstance(value, dict):
        return {k: moved(v, key) for k, v in value.items()}
    return value


def part_tag(out: Path, game: str) -> str | None:
    """What GAME's part in the copy OUT is built from (its kit, hostgen's translation and
    tools/asm_part.py), as a short digest; None when the copy carries no kit for it. Two copies of
    one launcher version (dev builds) can carry different games, and a part fits only its own."""
    kit = out / "port/asm-part" / game
    if not (kit / "kit.json").is_file():
        return None
    members = sorted(p for p in kit.rglob("*") if p.is_file())
    members += sorted((out / "port/tools/hostgen").glob("*.py")) + [out / "tools/asm_part.py"]
    h = hashlib.sha256()
    for path in members:
        h.update(path.relative_to(out).as_posix().encode() + b"\0")
        h.update(hashlib.sha256(path.read_bytes()).digest())
    return h.hexdigest()[:16]


def with_part(actions: list[dict], key: str, game: str, tag: str, system: str) -> list[dict]:
    """ACTIONS of version KEY for a copy that carries GAME built without the disc and the kit that
    builds the rest from the player's disc on SYSTEM: its step that does (port-part, the same for
    every such game), into a folder named by what it is built from (part_tag), since a new launcher
    carries another game it may not fit. Play and the interface routes need the same part."""
    title = json.loads((ROOT / "port/game" / game / "hostgen.json").read_text(encoding="utf-8"))["title"]
    folder = f"{{data}}/asm-part/{tag}"
    made = f"{folder}/{asm_part.part_name(game, system)}"
    part = {
        "id": "port-part",
        "label": "Build the game from your disc",
        "description": (f"Translates the part of {title}'s code that is still in assembly from your disc and "
                        "compiles it on this computer, into the launcher's data folder. Some minutes and a few "
                        "GB of memory, once for each launcher update that changes the game; nothing is downloaded."),
        "kind": "build",
        "area": "port",
        "state": "unverified",
        "program": "{python}",
        "args": ["tools/asm_part.py", "build", game, "--disc", "{disc}", "--out", folder],
        "makes": made,
        "cwd": ".",
        "platforms": [system],
        "requires": ["disc", "python"],
        "docs": f"port/game/{game}/README.md",
    }
    out = []
    for action in actions:
        if action["id"] in ("play", "play-edited", "interface-run") and system in action.get("platforms", []):
            if action["id"] == "play":
                out.append(part)
            action = dict(action)
            action["args"] = action["args"] + ["--asm-part", made]
            action["needs"] = action.get("needs", []) + [
                {"path": made, "from": "the game built from your disc (Build the game from your disc)"}]
        out.append(action)
    return out


def point_at(args: list[str], levels: str) -> list[str]:
    """ARGS with --levels naming LEVELS."""
    if "--levels" not in args:
        return list(args)
    at = args.index("--levels")
    return args[:at + 1] + [levels] + args[at + 2:]


def player_actions(android: bool = False, android_games: set[str] | None = None,
                   parts: dict[str, str] | None = None) -> dict:
    """launcher/actions.json cut down to what works from a carried copy. ANDROID_GAMES: the
    games an APK carries (rac1-pal, ...); a Play for any other is not Android's there. PARTS: by
    port game, what the part the copy builds from the player's disc is built from (part_tag)."""
    source = json.loads((ROOT / "launcher/actions.json").read_text())
    out = {key: value for key, value in source.items() if key not in ("repository", "versions")}
    out["repository"] = []
    out["versions"] = {}
    for key, actions in source["versions"].items():
        levels = levels_folder(key)
        kept = []
        for action in actions:
            if action["id"] not in KEEP:
                continue
            action = dict(action)
            if (android_games is not None and action["id"] == "play"
                    and key.replace("/", "-") not in android_games and "android" in action.get("platforms", [])):
                # Its library is not in the APK (tools/build_android.py GAME ...): Play would start
                # nothing.
                action["platforms"] = [p for p in action["platforms"] if p != "android"]
            if action.get("state") != "planned":
                args = action.get("args", [])
                if action["id"] == "disc-files":
                    # tools/extractor.py into {data}/iso_data, run from the copy's own folder: as it is.
                    pass
                elif action["id"] == "port-levels" and not key.startswith("rac1/"):
                    # A later game's levels, read for packs (early access): no worlds behind the
                    # menus, and the first level's manifest is its own.
                    action["args"] = args[:3] + [levels, "--anywhere", "--replace"]
                    action["artifact"] = moved(action["artifact"], key)
                    action["output"] = levels
                elif action["id"] == "port-levels":
                    # extractor/extract.py port DISC OUT: OUT is the data folder's, wherever it is.
                    action["args"] = args[:3] + [levels, "--anywhere", "--replace"]
                    action["artifact"] = f"{levels}/{LEVELS_STAMP}"
                    action["output"] = levels
                    action["description"] = ("Reads the levels from your disc into the form the game draws: the worlds "
                                             "behind the menus and all 19 levels. About half a minute and 1 GB, once.")
                elif action["id"] == "probe-bake":
                    # From the data folder's levels into the data folder's bakes ({data}/probes/<v>).
                    at = args.index("--levels-dir")
                    action["args"] = args[:at + 1] + [levels] + args[at + 2:]
                    # Ratchet & Clank's bake waits for the check's stamp; Going Commando's, which
                    # has no check yet, for the export's own, moved as Play's is.
                    action["needs"] = [{"path": f"{levels}/{STAMP}" if need["path"].endswith(STAMP)
                                        else moved(need["path"], key),
                                        "from": need["from"]} for need in action.get("needs", [])]
                elif action["id"] == "port-levels-check":
                    action["args"] = point_at(args, levels)
                    action["makes"] = f"{levels}/{STAMP}"
                    action["needs"] = [{"path": f"{levels}/{LEVELS_STAMP}", "from": need["from"]}
                                       for need in action.get("needs", [])]
                elif action["id"] in MODS:
                    for field in ("args", "artifact", "needs", "makes", "output"):
                        if field in action:
                            action[field] = moved(action[field], key)
                    if action["id"] == "play-edited":
                        # Started where Play is (below), for the same reason.
                        action["cwd"] = "{data}"
                else:
                    action["args"] = point_at(args, levels)
                    # The check's stamp is the data folder's, and so is the export's own (Going
                    # Commando's Play, which has no check yet, waits for that); any other need (the
                    # disc set up, in {data} already) stays as it is.
                    action["needs"] = [{"path": f"{levels}/{STAMP}" if need["path"].endswith(STAMP)
                                        else moved(need["path"], key),
                                        "from": need["from"]} for need in action.get("needs", [])]
                    # The game is started in the data folder: what it writes beside itself (a
                    # screenshot) has a place there, and the copy has no folder for each version.
                    action["cwd"] = "{data}"
                action.pop("todo", None)
            kept.append(action)
        game = key.replace("/", "-")
        if parts and game in parts:
            kept = with_part(kept, key, game, parts[game], "android" if android else asm_part.host_system())
        out["versions"][key] = kept
    return out


def extractor_file(rel: Path) -> bool:
    """Whether the copy takes extractor/REL: the extractor's modules and tables (OpenRAC Editor's
    tools import them: extractor_api.json), without their tests."""
    if rel.as_posix() in ("extractor_api.json", "AUDIO_MODDING.md"):
        return True  # AUDIO_MODDING.md: the Audio tab's "How it works" opens it
    return not rel.name.startswith("test_") and rel.suffix in (".py", ".tsv")


# The first bytes of the programs strip_debug takes: ELF (Linux), 64-bit and universal Mach-O (macOS).
STRIP_MAGICS = (b"\x7fELF", b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe")


def strip_debug(path: Path) -> bool:
    """Drops the debug info of a Linux or macOS program, keeping its symbols; whether it did. On
    macOS that is the debug map (the build's object file names), about a fifth of a game. A
    Windows program, or no strip tool on the PATH, leaves the file as it is."""
    with path.open("rb") as f:
        if f.read(4) not in STRIP_MAGICS:
            return False
    tool = shutil.which("llvm-strip") or shutil.which("strip")
    if tool is None:
        print(f"no strip tool: {path.name} keeps its debug info", file=sys.stderr)
        return False
    # -S: the debug info alone, in GNU, LLVM and Apple strip alike.
    proc.run([tool, "-S", path])
    return True


def copy_games(build: Path, dest: Path, extra: tuple[str, ...] = ()) -> list[str]:
    """The game programs in BUILD, copied to DEST; their names. On macOS a game is an application
    bundle named by its title in apps/openrac-<id>/ (port/cmake/MacApp.cmake), carried whole; the
    build folder's link to its program is not."""
    carried = []
    for game in GAMES + extra + TOOLS + STATES:
        apps = build / "apps" / game
        if any(apps.glob("*.app")):
            shutil.copytree(apps, dest / "apps" / game, symlinks=True, dirs_exist_ok=True)
            for program in (dest / "apps" / game).glob("*.app/Contents/MacOS/*"):
                strip_debug(program)
            carried.append(f"apps/{game}")
            continue
        # The program itself, not another one its name begins (openrac-rac2-ntsc2 for rac2-ntsc).
        for path in (build / game, build / f"{game}.exe"):
            if path.is_file():
                shutil.copy2(path, dest / path.name)
                strip_debug(dest / path.name)
                carried.append(path.name)
    # Preserve the compiled port identity for probe diagnostics outside a source checkout.
    stamp = build / "openrac-build.json"
    if stamp.is_file():
        shutil.copy2(stamp, dest / stamp.name)
    return carried


def copy_windows_runtime(system: Path, dest: Path) -> list[str]:
    """WINDOWS_RUNTIME from SYSTEM (the building computer's System32) to DEST; their names."""
    for name in WINDOWS_RUNTIME:
        if not (system / name).is_file():
            sys.exit(f"{system} has no {name}: the Windows games cannot start without it on a new Windows")
        shutil.copy2(system / name, dest / name)
    return list(WINDOWS_RUNTIME)


def copy_part_zig(zig: Path, out: Path, system: str) -> list[str]:
    """Zig's program from the unpacked ZIG (and on macOS what of its lib/ linking reads) into the
    copy OUT, where tools/asm_part.py finds it, with the licenses that go with it."""
    program = zig / ("zig.exe" if system == "windows" else "zig")
    if not program.is_file():
        sys.exit(f"{zig} is not an unpacked Zig (no {program.name})")
    dest = out / PART_ZIG
    dest.mkdir(parents=True, exist_ok=True)
    shutil.copy2(program, dest / program.name)
    for rel in PART_ZIG_LIB.get(system, ()):
        if (zig / rel).is_dir():
            shutil.copytree(zig / rel, dest / rel)
        else:
            (dest / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(zig / rel, dest / rel)
    notices = out / "port/build/release/licenses/zig"
    notices.mkdir(parents=True, exist_ok=True)
    for rel, name in PART_ZIG_LICENSES.items():
        if (zig / rel).is_file():
            shutil.copy2(zig / rel, notices / name)
    return ["Zig"]


# What no copy of Python needs: compiled caches, tests, IDLE, Tk and pip's installer.
PYTHON_SKIP = ("__pycache__", "test", "tests", "idlelib", "tkinter", "ensurepip")
# What the tools never use in a desktop's standalone Python besides: Tcl/Tk, pip, the C headers and
# libraries for building extensions, and the scripts beside the program.
PYTHON_UNUSED = PYTHON_SKIP + (
    "turtledemo", "lib2to3", "pip", "pip-*", "*.a", "include", "share", "pkgconfig", "libs", "Scripts",
    "pythonw.exe", "_test*", "_tkinter*", "tcl", "tcl8*", "tcl9*", "tk8*", "tk9*", "itcl*", "thread3*", "libtcl*")
# The program the launcher starts (detect.rs). bin/ keeps only it, as a file: an installer copies a
# symbolic link as a whole file, so python and python3.12 were two more copies.
PYTHON_PROGRAMS = ("bin/python3", "python.exe")


def copy_python(home: Path, dest: Path) -> None:
    """The unpacked standalone Python HOME, without what the tools never use, to DEST. Its program
    has the interpreter built in: libpython (Linux and macOS) is only for programs embedding it."""
    unused = shutil.ignore_patterns(*PYTHON_UNUSED)

    def ignore(folder: str, names: list[str]) -> set[str]:
        skip = set(unused(folder, names))
        if Path(folder) == home / "bin":
            skip |= {n for n in names if n != "python3"}
        elif Path(folder) == home / "lib":
            skip |= {n for n in names if n.startswith("libpython")}
        return skip

    shutil.copytree(home, dest, symlinks=False, ignore=ignore)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("out", type=Path)
    parser.add_argument("--game-build", type=Path, help="the build folder holding the game (port/build/release)")
    parser.add_argument("--python", type=Path, help="an unpacked standalone Python (its python/ folder)")
    parser.add_argument("--android", action="store_true", help="the Android launcher's copy (tools/build_android.py)")
    parser.add_argument("--android-games", metavar="ID,...",
                        help="with --android: the games the APK carries (rac1-pal,rac1-ntsc); Play is Android's for those only")
    parser.add_argument("--asm-part-kit", type=Path, action="append", default=[], metavar="KIT",
                        help="a game's kit (tools/asm_part.py kit): the copy builds its part from the player's disc")
    parser.add_argument("--part-zig", type=Path, metavar="ZIG",
                        help="an unpacked Zig for this system, which builds the part (an APK carries its own)")
    args = parser.parse_args()
    if args.android and args.game_build:
        sys.exit("--android carries no game build: the games are the APK's libraries")
    if args.asm_part_kit and not args.android and not args.part_zig:
        sys.exit("--asm-part-kit needs --part-zig: the copy builds the part with it")
    out = args.out.resolve()
    # The folder in the launcher's resources is kept in git with a note in it: the note stays.
    if out.exists() and any(p.name != "README.txt" for p in out.iterdir()):
        if not (out / "STANDALONE").is_file():
            sys.exit(f"{out} holds something else; remove it or name another folder")
        for path in out.iterdir():
            if path.name != "README.txt":
                shutil.rmtree(path) if path.is_dir() else path.unlink()
    out.mkdir(parents=True, exist_ok=True)

    # The tools, without their tests; the catalogue; the progress the library shows.
    for name in ("openrac.py", "extractor.py"):
        (out / "tools").mkdir(exist_ok=True)
        shutil.copy2(ROOT / "tools" / name, out / "tools" / name)
    # The helpers they import, found from the copy's own tools/ (they find the copy's root by
    # the STANDALONE note written below).
    files.copy_tree(ROOT / "tools/openrac_common", out / "tools/openrac_common", lambda rel: rel.suffix == ".py")
    files.copy_tree(ROOT / "extractor", out / "extractor", extractor_file)
    # Interface texture runs (docs/port/TEXTURE_PACKS.md): the tool that makes one and the routes it
    # plays (the player makes their own run; the copy carries none).
    files.copy_tree(ROOT / "port/tools/interface_runs", out / "port/tools/interface_runs",
                    lambda rel: rel.suffix == ".py" and not rel.name.startswith("test_"))
    files.copy_tree(ROOT / "port/tools/regress", out / "port/tools/regress",
                    lambda rel: rel.name in {"card.py", "routes.py", "runner.py", "routes.json",
                                             "routes_rac2.json", "routes_rac3.json"})
    parts = {}
    if args.asm_part_kit:
        # The part of a game built from the player's disc (tools/asm_part.py): hostgen's translation
        # from assembly, which needs no Clang, and each game's kit.
        shutil.copy2(ROOT / "tools/asm_part.py", out / "tools/asm_part.py")
        files.copy_tree(ROOT / "port/tools/hostgen", out / "port/tools/hostgen",
                        lambda rel: rel.suffix == ".py" and len(rel.parts) == 1 and not rel.name.startswith("test_"))
        for kit in args.asm_part_kit:
            game = json.loads((kit / "kit.json").read_text())["game"]
            shutil.copytree(kit, out / "port/asm-part" / game)
            parts[game] = part_tag(out, game)
    # Players have no decompilation headers. Carry the same validated typed fields the
    # checkout uses, or edits such as Novalis's moveSpeed would be ignored when packed.
    proc.run([sys.executable, ROOT / "extractor/pvar_layouts.py", "--export-layouts",
              out / "extractor/pvar_layouts.json"])
    files.copy_tree(ROOT / PROBE_PROFILES, out / PROBE_PROFILES,
                    lambda rel: rel.suffix == ".json"
                    or (rel.suffix == ".png" and rel.parent.name == "emission-masks"))
    files.copy_tree(ROOT / WATER_PROFILES, out / WATER_PROFILES,
                    lambda rel: rel.name in {"water-boundaries.json", "ocean-profile.json"})
    for manifest in sorted((ROOT / "games").glob("*/game.json")):
        dest = out / manifest.relative_to(ROOT)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(manifest, dest)
    (out / "progress").mkdir(exist_ok=True)
    shutil.copy2(ROOT / "progress/summary.json", out / "progress/summary.json")
    (out / "launcher").mkdir(exist_ok=True)
    android_games = set(args.android_games.split(",")) if args.android and args.android_games else None
    (out / "launcher/actions.json").write_text(
        json.dumps(player_actions(args.android, android_games, parts), indent=2) + "\n")
    for name in ("LICENSE", "THIRD_PARTY_NOTICES.md"):
        if (ROOT / name).is_file():
            shutil.copy2(ROOT / name, out / name)

    carried = []
    if args.game_build:
        dest = out / "port/build/release"
        dest.mkdir(parents=True, exist_ok=True)
        carried += copy_games(args.game_build, dest)
        # The libraries the game was linked against as files of their own (SDL3 when it is not
        # built into the program).
        for pattern in ("*.dll", "*.dylib", "*.so", "*.so.*"):
            for path in sorted(args.game_build.glob(pattern)):
                shutil.copy2(path, dest / path.name, follow_symlinks=True)
                carried.append(path.name)
        if any(name.endswith(".exe") for name in carried):
            carried += copy_windows_runtime(Path(os.environ["SystemRoot"]) / "System32", dest)
        # Carry notices for dependencies built into either the game or its optional baking tools.
        if (args.game_build / "licenses").is_dir():
            shutil.copytree(args.game_build / "licenses", dest / "licenses", dirs_exist_ok=True)
            carried.append("licenses")
        if not any(name.split("/")[-1].startswith(GAMES[0]) for name in carried):
            sys.exit(f"{args.game_build} has no {GAMES[0]}: build it first (tools/build_port.py rac1-pal)")
        for game in parts:
            if not any(name.split("/")[-1] in (f"openrac-{game}", f"openrac-{game}.exe") for name in carried):
                sys.exit(f"{args.game_build} has no openrac-{game}, and the copy carries its kit")
    if args.part_zig:
        carried += copy_part_zig(args.part_zig, out, asm_part.host_system())
    if args.python and args.android:
        if not any(args.python.glob("lib/python3.*/os.py")):
            sys.exit(f"{args.python} is not a PYTHONHOME for Android (no lib/python3.N/os.py)")
        shutil.copytree(args.python, out / "python", symlinks=True,
                        ignore=shutil.ignore_patterns(*PYTHON_SKIP))
        carried.append("python (Android)")
    elif args.python:
        if not any((args.python / rel).is_file() for rel in PYTHON_PROGRAMS):
            sys.exit(f"{args.python} is not an unpacked standalone Python (no bin/python3 or python.exe)")
        copy_python(args.python, out / "python")
        carried.append("python")

    commit = proc.git(ROOT, "rev-parse", "HEAD", check=False)
    version = json.loads((ROOT / "launcher/src-tauri/tauri.conf.json").read_text(encoding="utf-8"))["version"]
    (out / "STANDALONE").write_text(
        "The copy of OpenRAC an installed launcher carries (tools/bundle_standalone.py).\n"
        f"version: {version}\ncommit: {commit or 'unknown'}\ncarries: {', '.join(carried) or 'no game, no Python'}\n"
        + ("for: Android (the games and Python are the APK's libraries)\n" if args.android else ""))
    size = sum(p.stat().st_size for p in out.rglob("*") if p.is_file())
    print(f"{out}: {size / 1e6:.0f} MB; carries {', '.join(carried) or 'no game, no Python'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
