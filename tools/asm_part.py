#!/usr/bin/env python3
"""
The part of a game built from the player's disc (port/tools/hostgen/asmext.py), where the player
is: the functions the decompilation has only in assembly, translated from the disc's own programs
(port/tools/hostgen/asmdev.py) and compiled into a library the game loads before it starts
(port/game/common/program/asm_part.cpp). An installed launcher does it with the Python and Zig
(Clang and lld) it carries, on Windows, Linux, macOS and Android alike; nothing of the disc is in
the launcher.

  python3 tools/asm_part.py kit GAME --build DIR --out KIT (--zig ZIG | --sysroot SYSROOT --resource-dir DIR)
  python3 tools/asm_part.py build GAME --disc IMAGE --out DIR [--kit KIT]
  python3 tools/asm_part.py check GAME --kit KIT --out DIR
  python3 tools/asm_part.py exports GAME --disc IMAGE --kit KIT --out DIR
  python3 tools/asm_part.py parts GAME...

A game's part holds each of its programs that calls functions through slots (hostgen.json "asm"
"interface"): its own, and each of its "executables" that does (Up Your Arsenal's multiplayer game,
mp/hostgen.json). One library, one entry (asmext.part_entry_text).

kit (the launcher's build: tools/build_android.py, or CI's for an installer): what building the
part needs besides the disc, in KIT: for each program, hostgen's program before its assembly stage
(DIR/games/GAME/gen[/<folder>]/program.pickle, which a build without the disc writes), its
hostgen.json, interface and widened arrays' sites (wide.json); and every header the translations
include, copied from where the build compiled them, the system's among them. --zig names an
unpacked Zig: the kit is for the system it runs on (Windows, Linux or macOS) and its system headers
are the free ones Zig carries (mingw-w64's, glibc's, Apple's libc's and Clang's), so nothing of
Microsoft's or Apple's SDK is in it. --sysroot and --resource-dir are the NDK's, for Android.

build (the launcher's, once the disc is set up): DIR/libopenrac-GAME-part.so (.dll on Windows,
.dylib on macOS), where the game looks for it (<data>/asm-part). Clang and lld are the APK's Zig
(OPENRAC_NATIVE_LIBRARY_DIR: libopenrac-zig.so), the installer's (tools/part-zig) or
OPENRAC_PART_ZIG, else OPENRAC_PART_CLANG and OPENRAC_PART_LLD, else clang and ld.lld on PATH. On
Android the game's library is linked against so the part finds its functions; a desktop's part
finds them in the program when it is loaded. A Windows program is not linked against: the kit's
asm_part_exports.def says what it exports, and the import library is made here.

check (the launcher's build): a file that includes what the translations do, built with KIT as the
part is.

exports (a maintainer's, with the disc, when a sync changes what the part calls, as for
asm_interface.json): each program's asm_part_exports.def beside its hostgen.json, from the part
compiled for Windows. DIR holds the work. Names only: nothing of the disc is in it.

parts (CI's): the GAMEs that have a part, on one line, each needing a kit in its copy.
"""
from __future__ import annotations

import argparse
import json
import os
import platform
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HOSTGEN = ROOT / "port" / "tools" / "hostgen"
# What every file of translations includes (asmc.file_head and PS2_LEAD).
INCLUDES = ("<math.h>", "<string.h>", '"openrac/ee.h"', '"openrac/ps2float.h"', '"game_protos.h"')
# The game's C flags (cmake/Games.cmake OPENRAC_GAME_C_FLAGS and the release build's), for a part
# that computes as the build's own translations did. The part's own functions stay hidden, so its
# calls among them bind inside it; the game finds them through the part's fill tables
# (hostgen/asmext.py register_text), and only the entry is exported.
C_FLAGS = ["-O2", "-DNDEBUG", "-std=gnu11", "-fno-strict-aliasing", "-fwrapv", "-fsigned-char",
           "-ffp-contract=off", "-w", "-fPIC", "-fvisibility=hidden", "-DOPENRAC_ENHANCED_RENDERING=1",
           "-DOPENRAC_HAS_DISC=1", "-DOPENRAC_ASM_PART=1"]
# The systems a part is built for, and its library's suffix there (program/asm_part.cpp).
SUFFIXES = {"android": ".so", "windows": ".dll", "linux": ".so", "macos": ".dylib"}
ANDROID_TARGET = "aarch64-linux-android29"
WINDOWS_TARGET = "x86_64-windows-gnu"
# The macOS games are Apple silicon's (.github/workflows/launcher.yml).
MACOS_TARGET = "aarch64-macos-none"
KIT_FORMAT = 2
# Zig (Clang and lld in one program) as the APK carries it (tools/build_android.py PART_TOOL).
ZIG_LIBRARY = "libopenrac-zig.so"
# And as an installer carries it (tools/bundle_standalone.py): the program, and on macOS the two
# pieces of its lib/ that linking a library there reads (ZIG_MACOS_LIB).
ZIG_FOLDER = ROOT / "tools" / "part-zig"
ZIG_MACOS_LIB = ("lib/std/std.zig", "lib/libc/darwin")
# What the Windows program exports for the part (tools/asm_part.py exports), beside its hostgen.json.
EXPORTS = "asm_part_exports.def"
# The scale of the count the build prints: finding and translating the functions in each program,
# in proportion to how many it has, then compiling and linking.
PROGRESS_TOTAL = 1000
PROGRESS_TRANSLATED = 850

sys.path.insert(0, str(HOSTGEN))
import asmext  # noqa: E402  (hostgen's, pure Python)


def host_system() -> str:
    """The system this runs on, as SUFFIXES names it (Android's launcher names it with --sysroot)."""
    if sys.platform == "win32":
        return "windows"
    return "macos" if sys.platform == "darwin" else "linux"


def linux_target() -> str:
    """Clang's target for this Linux machine's part: x86_64 or arm64, glibc."""
    machine = platform.machine().lower()
    arch = {"amd64": "x86_64", "x86_64": "x86_64", "arm64": "aarch64", "aarch64": "aarch64"}.get(machine)
    if arch is None:
        sys.exit(f"no part for a {machine} Linux")
    return f"{arch}-linux-gnu"


def system_target(system: str) -> str:
    return {"android": ANDROID_TARGET, "windows": WINDOWS_TARGET, "macos": MACOS_TARGET}.get(system) or linux_target()


def part_name(game: str, system: str = "android") -> str:
    return f"libopenrac-{game}-part{SUFFIXES[system]}"


def zig_program(folder: Path | None = None) -> Path:
    """Zig's program in FOLDER (an unpacked Zig), by default the installer's."""
    return (folder or ZIG_FOLDER) / ("zig.exe" if sys.platform == "win32" else "zig")


def part_programs(game: str) -> list[tuple[str, Path]]:
    """GAME's programs that call functions through slots (hostgen.json "asm" "interface"): its own
    and each of its "executables" that does, as their folder under the build's gen/ and in the kit
    ("" for the game's own) and their hostgen.json. A program whose interface has no function
    translated from the disc (all of it is C) is not one."""
    config = ROOT / "port" / "game" / game / "hostgen.json"
    cfg = json.loads(config.read_text(encoding="utf-8"))
    exes = [(Path(rel).parent.name, config.parent / rel) for rel in cfg.get("executables", [])]
    return [(folder, path) for folder, path in [("", config), *exes] if translated_functions(path)]


def translated_functions(config: Path) -> int:
    """How many functions the program of CONFIG (a hostgen.json) calls through slots."""
    interface = (json.loads(config.read_text(encoding="utf-8")).get("asm") or {}).get("interface")
    if not interface:
        return 0
    return sum(1 for f in asmext.read(config.parent / interface)["functions"].values() if f["asm"])


def zig_includes(zig: Path, target: str) -> list[Path]:
    """The system include folders Zig gives TARGET (its own headers and the libc's it carries)."""
    with tempfile.TemporaryDirectory() as tmp:
        probe = Path(tmp) / "probe.c"
        probe.write_text("int x;\n")
        text = subprocess.run([str(zig_program(zig)), "cc", "-target", target, "-E", "-v", str(probe)],
                              check=True, capture_output=True, text=True, cwd=zig,
                              env=dict(os.environ, ZIG_GLOBAL_CACHE_DIR=tmp, ZIG_LOCAL_CACHE_DIR=tmp)).stderr
    lines = text.splitlines()
    start = next(k for k, line in enumerate(lines) if "#include <...> search starts here" in line)
    end = next(k for k, line in enumerate(lines) if line.startswith("End of search list"))
    return [(zig / line.strip()).resolve() for line in lines[start + 1:end]]


def system_includes(system: str, zig: Path | None, sysroot: Path | None, resource_dir: Path | None) -> list[Path]:
    if system == "android":
        return [d for d in (resource_dir / "include" if resource_dir else None,
                            sysroot / "usr/include/aarch64-linux-android" if sysroot else None,
                            sysroot / "usr/include" if sysroot else None) if d]
    return zig_includes(zig, system_target(system))


def headers(user: list[Path], system: list[Path], target: str, zig: Path | None, sysroot: Path | None,
            resource_dir: Path | None) -> list[Path]:
    """Every header a translation reads, found by the compiler the part is built with."""
    with tempfile.TemporaryDirectory() as tmp:
        probe = Path(tmp) / "probe.c"
        probe.write_text("".join(f"#include {i}\n" for i in INCLUDES))
        flags = ["-M", *C_FLAGS, *[f"-I{d}" for d in user], str(probe)]
        if zig:
            cmd = [str(zig_program(zig)), "clang", f"--target={target}", "-nostdinc",
                   *[f"-isystem{d}" for d in system], *flags]
        else:
            cmd = [os.environ.get("CC", "clang"), f"--target={target}", *flags]
            if sysroot:
                cmd[1:1] = [f"--sysroot={sysroot}"]
            if resource_dir:
                cmd[1:1] = [f"-resource-dir={resource_dir}"]
        deps = subprocess.run(cmd, check=True, capture_output=True, text=True).stdout
    return [Path(p).resolve() for p in deps.replace("\\\n", " ").split(":", 1)[1].split() if not p.endswith("probe.c")]


def beside(asm: dict) -> list[str]:
    """What a program's translation reads beside its hostgen.json ("asm"): its interface, and the tables that are
    files of their own (asmc.load_wide), its widened arrays' sites and the functions nothing runs."""
    return [name for name in (asm["interface"], asm.get("wide"), asm.get("never_run")) if isinstance(name, str)]


def kit(game: str, build: Path, out: Path, zig: Path | None = None, sysroot: Path | None = None,
        resource_dir: Path | None = None) -> None:
    gen = build / "games" / game / "gen"
    programs = part_programs(game)
    if not programs:
        sys.exit(f"{game} has no part: none of its hostgen.json names an \"asm\" \"interface\"")
    for folder, _ in programs:
        if not (gen / folder / "program.pickle").is_file():
            sys.exit(f"{gen / folder} has no program.pickle: build {game} without the disc first (hostgen --program-out)")
    if zig is None and sysroot is None:
        sys.exit("a kit is for Android (--sysroot, --resource-dir) or for the system a Zig runs on (--zig)")
    system = host_system() if zig else "android"
    target = system_target(system)
    if out.exists():
        shutil.rmtree(out)
    (out / "include").mkdir(parents=True)
    system_dirs = system_includes(system, zig, sysroot, resource_dir)
    # Every include folder of every program, each under its number in the kit (include/<k>): the
    # program's own generated folder first (its game_protos.h), then the port's, then the system's.
    homes: list[Path] = []
    entries, exports, copied = [], [], set()
    for k, (folder, config) in enumerate(programs):
        dest = out / folder
        dest.mkdir(parents=True, exist_ok=True)
        shutil.copy2(gen / folder / "program.pickle", dest / "program.pickle")
        shutil.copy2(config, dest / "hostgen.json")
        cfg = json.loads(config.read_text(encoding="utf-8"))
        for name in beside(cfg["asm"]):
            (dest / name).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(config.parent / name, dest / name)
        translated = translated_functions(config)
        if system == "windows" and (config.parent / EXPORTS).is_file():
            exports.append((config.parent / EXPORTS).read_text(encoding="utf-8"))
        user = [gen / folder, ROOT / "port/game" / game / "host", ROOT / "port/game/common/include",
                ROOT / "port/runtime/include", ROOT / "port"]
        order = []
        for d in user + system_dirs:
            if d not in homes:
                homes.append(d)
            order.append([str(homes.index(d)), "system" if d in system_dirs else "user"])
        for path in headers(user, system_dirs, target, zig, sysroot, resource_dir):
            home = next((d for d in user + system_dirs if path.is_relative_to(d.resolve())), None)
            if home is None:
                sys.exit(f"{path} is in none of the include folders")
            dest_header = out / "include" / str(homes.index(home)) / path.relative_to(home.resolve())
            if dest_header not in copied:
                dest_header.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(path, dest_header)
                copied.add(dest_header)
        entries.append({"folder": folder, "functions": translated, "includes": order,
                        "entry": asmext.ENTRY if len(programs) == 1 else f"{asmext.ENTRY}_{k}"})
    if exports:
        (out / EXPORTS).write_text(merged_exports(exports), encoding="utf-8", newline="\n")
    (out / "kit.json").write_text(json.dumps({"format": KIT_FORMAT, "game": game, "system": system,
                                              "target": target, "programs": entries}, indent=1) + "\n")
    print(f"{out}: the kit for {game}'s part on {system} ({len(entries)} program(s), {len(copied)} headers)")


def tools() -> tuple[list[str], list[str]]:
    """The commands that compile and link: OPENRAC_PART_ZIG's Zig ("zig clang", "zig ld.lld"), else
    the APK's (OPENRAC_NATIVE_LIBRARY_DIR/libopenrac-zig.so), the installer's (ZIG_FOLDER), else
    OPENRAC_PART_CLANG and OPENRAC_PART_LLD, else clang and ld.lld on PATH."""
    zig = os.environ.get("OPENRAC_PART_ZIG")
    libs = os.environ.get("OPENRAC_NATIVE_LIBRARY_DIR")
    if not zig and libs and (Path(libs) / ZIG_LIBRARY).is_file():
        zig = str(Path(libs) / ZIG_LIBRARY)
    if not zig and zig_program().is_file():
        zig = str(zig_program())
    if zig:
        return [zig, "clang"], [zig, "ld.lld"]
    found = []
    for env, name in (("OPENRAC_PART_CLANG", "clang"), ("OPENRAC_PART_LLD", "ld.lld")):
        path = os.environ.get(env) or shutil.which(name)
        if not path:
            sys.exit(f"no {name} to build the part with ({env})")
        found.append(path)
    return [found[0]], [found[1], "-flavor", "gnu"]


def read_kit(kit_dir: Path, game: str) -> dict:
    meta = json.loads((kit_dir / "kit.json").read_text())
    if meta.get("format") != KIT_FORMAT or meta.get("game") != game:
        sys.exit(f"{kit_dir} is not a kit for {game}: set the game up again with this launcher's own copy")
    return meta


def compile_all(sources: list[Path], kit_dir: Path, meta: dict, program: dict, sysroot: Path | None,
                jobs: int, progress: tuple[int, int] = (850, 140)) -> list[str]:
    """SOURCES of PROGRAM (kit.json's) compiled with the kit's headers; the objects. PROGRESS: where
    the count starts and how far it goes."""
    clang = tools()[0]
    flags = ["--driver-mode=gcc", *C_FLAGS]
    for home, kind in program["includes"]:
        flags += ["-isystem" if kind == "system" else "-I", str(kit_dir / "include" / home)]
    if meta["system"] == "windows":
        # Every Windows library is position independent; the flag is for the others.
        flags = [f for f in flags if f != "-fPIC"]
    flags += [f"--target={meta['target']}", "-nostdinc"]
    compiled = [0]
    lock = threading.Lock()
    start, share = progress

    def compile_one(c: Path) -> Path:
        o = c.with_suffix(".o")
        subprocess.run([*clang, *flags, "-c", str(c), "-o", str(o)], check=True)
        with lock:
            compiled[0] += 1
            at = start + share * compiled[0] // len(sources)
            print(f"[{at}/{PROGRESS_TOTAL}] compiled {c.name}", flush=True)
        return o

    with ThreadPoolExecutor(max(1, jobs)) as ex:
        return [str(o) for o in ex.map(compile_one, sources)]


def link_windows(game: str, objects: list[str], tmp: Path, kit_dir: Path) -> None:
    """OBJECTS linked into the DLL TMP, with Zig's lld. What they call of the program comes through
    an import library made from the kit's list; nothing else comes in, not even a C library: the
    translations call none, and a name that would need one stops the link."""
    zig = tools()[0][0]
    imports = tmp.with_name(f"openrac-{game}.lib")
    subprocess.run([zig, "dlltool", "-m", "i386:x86-64", "-D", f"openrac-{game}.exe",
                    "-d", str(kit_dir / EXPORTS), "-l", str(imports)], check=True)
    subprocess.run([zig, "lld-link", "/dll", "/noentry", "/nodefaultlib", "/machine:x64", "/noimplib",
                    f"/out:{tmp}", *objects, str(imports)], check=True)
    imports.unlink(missing_ok=True)


def link_macos(objects: list[str], tmp: Path, target: str) -> None:
    """OBJECTS linked into the dynamic library TMP by Zig's own Mach-O linker (signed, as Apple
    silicon wants): what they call of the program and the system is found when the game loads it,
    and nothing of Zig's runtime comes in."""
    compiler = tools()[0]
    if len(compiler) < 2:
        sys.exit("a part for macOS is linked by Zig (tools/part-zig, or OPENRAC_PART_ZIG)")
    zig = compiler[0]
    cache = tmp.parent / "zig-cache"
    subprocess.run([zig, "build-lib", "-dynamic", "-target", target, "-fno-compiler-rt", "-fno-ubsan-rt",
                    "-fallow-shlib-undefined", "--name", "part", f"-femit-bin={tmp}", *objects], check=True,
                   env=dict(os.environ, ZIG_GLOBAL_CACHE_DIR=str(cache), ZIG_LOCAL_CACHE_DIR=str(cache)))
    shutil.rmtree(cache, ignore_errors=True)


def compile_and_link(game: str, sources: dict[str, list[Path]], part: Path, kit_dir: Path, meta: dict,
                     sysroot: Path | None, jobs: int, game_library: Path | None) -> None:
    """Each program's SOURCES (by its kit folder) compiled with its headers and linked into PART,
    against GAME_LIBRARY (Android)."""
    objects: list[str] = []
    programs = {p["folder"]: p for p in meta["programs"]}
    total = sum(len(s) for s in sources.values()) or 1
    print(f"compiling {total} files", flush=True)
    done = 0
    for folder, files in sources.items():
        start = 850 + 140 * done // total
        objects += compile_all(files, kit_dir, meta, programs[folder], sysroot, jobs,
                               (start, 140 * len(files) // total))
        done += len(files)
    lib = kit_dir / "lib"
    if game_library is not None:
        # The game's library, so the part finds the game's functions in it when it is loaded.
        objects.append(str(game_library))
    if meta["system"] == "android" and lib.is_dir():
        objects = [str(lib / "crtbegin_so.o"), *objects, *map(str, sorted(lib.glob("*.a"))),
                   str(lib / "libc.so"), str(lib / "libm.so"), str(lib / "crtend_so.o")]
    tmp = part.with_name(part.name + ".tmp")
    print(f"[990/{PROGRESS_TOTAL}] linking {part.name}", flush=True)
    if meta["system"] == "windows":
        link_windows(game, objects, tmp, kit_dir)
    elif meta["system"] == "macos":
        link_macos(objects, tmp, meta["target"])
    else:
        # Android's 16 KB pages; on Linux the game's own functions are found when it is loaded.
        pages = ["-z", "max-page-size=16384"] if meta["system"] == "android" else []
        subprocess.run([*tools()[1], "-shared", *pages, "-o", str(tmp), f"-soname={part.name}", *objects], check=True)
    tmp.replace(part)


def translate(disc: Path, out: Path, kit_dir: Path, meta: dict) -> dict[str, Path]:
    """The functions in assembly of each program of the kit, translated from DISC into
    OUT/work/src/<k>, one program at a time in a Python of its own (each takes a few GB, given back
    before the next); the folders, by the program's kit folder."""
    work = out / "work"
    shutil.rmtree(work, ignore_errors=True)
    print("translating the functions in assembly from your disc", flush=True)
    programs = meta["programs"]
    total = sum(p.get("functions", 1) for p in programs) or 1
    folders, done = {}, 0
    for k, program in enumerate(programs):
        src = work / "src" / str(k)
        start = PROGRESS_TRANSLATED * done // total
        share = PROGRESS_TRANSLATED * program.get("functions", 1) // total
        subprocess.run([sys.executable, str(Path(__file__).resolve()), "translate", meta["game"], "--disc", str(disc),
                        "--kit", str(kit_dir), "--program", str(k), "--out", str(src), "--progress", str(start),
                        str(share)], check=True)
        folders[program["folder"]] = src
        done += program.get("functions", 1)
    return folders


def translate_program(disc: Path, kit_dir: Path, program: dict, src: Path, start: int, share: int) -> None:
    """One PROGRAM of the kit translated from DISC into SRC (asmdev.py), its count from START to
    START + SHARE of PROGRESS_TOTAL."""
    import asmc  # noqa: E402  (hostgen's, pure Python)
    import asmdev  # noqa: E402
    # How far along, as the launcher reads a count ("[done/total]", launcher/src/lib/progress.ts):
    # finding the functions in the disc's programs is most of the time, translating them the rest.
    shown = [-1]
    finding = share * 15 // 16

    def progress(step: str, done: int, total: int) -> None:
        if step == "find":
            at = start + finding * done // max(1, total)
        else:
            at = start + finding + (share - finding) * done // max(1, total)
        if at > shown[0]:
            shown[0] = at
            print(f"[{at}/{PROGRESS_TOTAL}] {'finding' if step == 'find' else 'translating'} "
                  f"the functions in assembly ({done}/{total})", flush=True)
    asmc.PROGRESS = progress
    folder = kit_dir / program["folder"]
    code = asmdev.main(["--program", str(folder / "program.pickle"), "--game", str(folder / "hostgen.json"),
                        "--retail-image", str(disc), "--out", str(src), "--entry", program["entry"]])
    if code:
        sys.exit(code)


# mingw's stack probe, which Clang calls before a frame of more than a page on Windows (a few of Up
# Your Arsenal's multiplayer functions): it touches each page from the stack pointer down to the
# frame's end, so Windows commits them in turn, and keeps every register. The program, built for
# MSVC, has no such function to lend the part, so the part carries its own.
STACK_PROBE = "___chkstk_ms"
STACK_PROBE_C = r'''/* tools/asm_part.py STACK_PROBE */
__asm__(".text\n"
        ".globl ___chkstk_ms\n"
        "___chkstk_ms:\n"
        "    pushq %rcx\n"
        "    pushq %rax\n"
        "    leaq 24(%rsp), %rcx\n"
        "1:  cmpq $0x1000, %rax\n"
        "    jb 2f\n"
        "    subq $0x1000, %rcx\n"
        "    testq %rcx, (%rcx)\n"
        "    subq $0x1000, %rax\n"
        "    jmp 1b\n"
        "2:  subq %rax, %rcx\n"
        "    testq %rcx, (%rcx)\n"
        "    popq %rax\n"
        "    popq %rcx\n"
        "    ret\n");
'''


def write_entry(meta: dict, work: Path) -> list[Path]:
    """What the part holds besides its programs' translations: for several programs, its entry,
    which calls each program's (asmext.part_entry_text); on Windows, its stack probe."""
    written = []
    work.mkdir(parents=True, exist_ok=True)
    if len(meta["programs"]) > 1:
        path = work / "asm_part_entry.c"
        path.write_text(asmext.part_entry_text([p["entry"] for p in meta["programs"]]))
        written.append(path)
    if meta.get("system") == "windows":
        path = work / "asm_part_probe.c"
        path.write_text(STACK_PROBE_C)
        written.append(path)
    return written


def build(game: str, disc: Path, out: Path, kit_dir: Path, sysroot: Path | None, jobs: int) -> Path:
    meta = read_kit(kit_dir, game)
    folders = translate(disc, out, kit_dir, meta)
    work = out / "work"
    libs = os.environ.get("OPENRAC_NATIVE_LIBRARY_DIR")
    part = out / part_name(game, meta["system"])
    sources = {folder: sorted(src.glob("*.c")) for folder, src in folders.items()}
    entry = write_entry(meta, work)
    if entry:
        sources[meta["programs"][0]["folder"]] += entry
    compile_and_link(game, sources, part, kit_dir, meta, sysroot, jobs,
                     Path(libs) / f"libopenrac-{game}.so" if libs and meta["system"] == "android" else None)
    shutil.rmtree(work, ignore_errors=True)
    print(f"built {part}", flush=True)
    return part


def external_symbols(objects: list[str]) -> list[str]:
    """What COFF OBJECTS use and do not define, sorted; data as `__imp_name`, as they read it."""
    used, defined = set(), set()
    for path in objects:
        data = Path(path).read_bytes()
        table, count = struct.unpack_from("<II", data, 8)
        strings = table + count * 18
        k = 0
        while k < count:
            entry = data[table + k * 18:table + (k + 1) * 18]
            value, section, _, storage, aux = struct.unpack("<IhHBB", entry[8:])
            if entry[:4] == bytes(4):
                at = strings + struct.unpack("<I", entry[4:8])[0]
                name = data[at:data.index(0, at)].decode()
            else:
                name = entry[:8].rstrip(b"\0").decode()
            if storage == 2:  # IMAGE_SYM_CLASS_EXTERNAL
                if section > 0:
                    defined.add(name)
                elif section == 0 and value == 0:
                    used.add(name)
            k += 1 + aux
    return sorted(used - defined)


def exports_text(symbols: list[str]) -> str:
    """The module definition that exports SYMBOLS: functions by name, data (`__imp_name`) as DATA."""
    rows = sorted((s.removeprefix("__imp_"), s.startswith("__imp_")) for s in symbols)
    return "EXPORTS\n" + "".join(f"  {name}{' DATA' if data else ''}\n" for name, data in rows)


def merged_exports(texts: list[str]) -> str:
    """Several programs' module definitions (exports_text) as the one program's that holds them
    all: what both read of the runtime is named once (cmake/Games.cmake merges them alike)."""
    rows = {line for text in texts for line in text.splitlines()[1:] if line.strip()}
    return "EXPORTS\n" + "".join(f"{row}\n" for row in sorted(rows))


def exports(game: str, disc: Path, out: Path, kit_dir: Path, jobs: int) -> list[Path]:
    """Writes what GAME's Windows program has to export for each program of its part (EXPORTS,
    beside the program's hostgen.json); the files."""
    meta = read_kit(kit_dir, game)
    if meta["system"] != "windows":
        sys.exit(f"{kit_dir} is not a Windows kit (made with a Windows Zig): only a Windows program names its exports")
    folders = translate(disc, out, kit_dir, meta)
    configs = dict(part_programs(game))
    written = []
    for program in meta["programs"]:
        objects = compile_all(sorted(folders[program["folder"]].glob("*.c")), kit_dir, meta, program, None, jobs)
        path = configs[program["folder"]].parent / EXPORTS
        # What the part defines itself (write_entry) is not the program's to export.
        symbols = [s for s in external_symbols(objects) if s != STACK_PROBE]
        path.write_text(exports_text(symbols), encoding="utf-8", newline="\n")
        print(f"{path}: written", flush=True)
        written.append(path)
    shutil.rmtree(out / "work", ignore_errors=True)
    return written


def runtime_globals(guest_h: str) -> list[str]:
    """The runtime's globals that GUEST_H (openrac/guest.h's text) keeps inside the game's library on
    Android: what a part there can read only through a pointer the game gives it."""
    rows = re.findall(r"^extern OPENRAC_GUEST_GLOBAL ([^;]+);", guest_h, re.M)
    return [name for row in rows for name in re.findall(r"\bopenrac_\w+(?=\s*(?:,|\[|$))", row)]


def globals_probe(guest_h: str) -> str:
    """C that reaches every one of runtime_globals, as translations do: one the part gets no pointer
    to is an undefined hidden symbol, which stops the link."""
    names = runtime_globals(guest_h)
    reads = "".join(f"    seen[{k}] = &{name};\n" for k, name in enumerate(names))
    return f"void probe_globals(const volatile void *volatile *seen) {{\n{reads}}}\n"


def check(game: str, kit_dir: Path, out: Path) -> None:
    """The kit and the tools work together: a file that includes what a translation does and, on
    Android, reaches the runtime's globals, compiled and linked as the part is, for each program
    (the APK's build runs it with the host's Zig)."""
    meta = read_kit(kit_dir, game)
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True)
    sources = {}
    for k, program in enumerate(meta["programs"]):
        probe = out / str(k) / "probe.c"
        probe.parent.mkdir()
        probe.write_text("".join(f"#include {i}\n" for i in INCLUDES)
                         + f"int {program['entry']}(void) {{ return (int)sqrtf(4.0f); }}\n")
        sources[program["folder"]] = [probe]
    entry = write_entry(meta, out)
    if meta["system"] == "android":
        guest_h = next((kit_dir / "include").glob("*/openrac/guest.h")).read_text(encoding="utf-8")
        reach = out / "globals.c"
        reach.write_text('#include "openrac/guest.h"\n' + globals_probe(guest_h))
        entry.append(reach)
        if len(meta["programs"]) == 1:
            # The pointers are in the entry, which only a part of several programs has here.
            pointers = out / "entry.c"
            pointers.write_text(asmext.part_entry_text([]))
            entry.append(pointers)
    if entry:
        sources[meta["programs"][0]["folder"]] += entry
    probe_meta = dict(meta)
    compile_and_link(game, sources, out / f"probe{SUFFIXES[meta['system']]}", kit_dir, probe_meta, None, 1, None)
    print(f"{kit_dir}: the kit builds with {' '.join(tools()[0])}", flush=True)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    k = sub.add_parser("kit")
    k.add_argument("game")
    k.add_argument("--build", type=Path, required=True, help="the port's build folder")
    k.add_argument("--out", type=Path, required=True)
    k.add_argument("--zig", type=Path, help="an unpacked Zig, for a kit of the system it runs on")
    k.add_argument("--sysroot", type=Path, help="the NDK's sysroot, for an Android kit")
    k.add_argument("--resource-dir", type=Path, help="Clang's resource folder (its own headers), for an Android kit")
    k.add_argument("--libs", type=Path, nargs="*", default=[],
                   help="what the link needs besides the game (crtbegin_so.o, crtend_so.o, libc.so, libm.so, builtins)")
    b = sub.add_parser("build")
    b.add_argument("game")
    b.add_argument("--disc", type=Path, required=True)
    b.add_argument("--out", type=Path, required=True)
    b.add_argument("--kit", type=Path, help="default: port/asm-part/GAME in this copy")
    b.add_argument("--sysroot", type=Path)
    # A phone's memory holds a few compilers at once (each takes up to about 160 MB).
    b.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 2))
    c = sub.add_parser("check")
    c.add_argument("game")
    c.add_argument("--kit", type=Path, required=True)
    c.add_argument("--out", type=Path, required=True)
    e = sub.add_parser("exports")
    e.add_argument("game")
    e.add_argument("--disc", type=Path, required=True)
    e.add_argument("--kit", type=Path, required=True)
    e.add_argument("--out", type=Path, required=True)
    e.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 2))
    # One program's translation, in a Python of its own (translate).
    t = sub.add_parser("translate")
    t.add_argument("game")
    t.add_argument("--disc", type=Path, required=True)
    t.add_argument("--kit", type=Path, required=True)
    t.add_argument("--program", type=int, required=True)
    t.add_argument("--out", type=Path, required=True)
    t.add_argument("--progress", type=int, nargs=2, default=[0, PROGRESS_TRANSLATED])
    sub.add_parser("parts").add_argument("games", nargs="*")
    args = ap.parse_args(argv)
    if args.command == "parts":
        print(" ".join(g for g in args.games if part_programs(g)))
        return 0
    if args.command == "check":
        check(args.game, args.kit.resolve(), args.out.resolve())
        return 0
    if args.command == "kit":
        kit(args.game, args.build, args.out, args.zig, args.sysroot, args.resource_dir)
        if args.libs:
            (args.out / "lib").mkdir(exist_ok=True)
            for p in args.libs:
                shutil.copy2(p, args.out / "lib" / p.name)
        return 0
    if not args.disc.is_file():
        sys.exit(f"the disc image {args.disc} is not there")
    if args.command == "translate":
        meta = read_kit(args.kit, args.game)
        translate_program(args.disc.resolve(), args.kit.resolve(), meta["programs"][args.program],
                          args.out.resolve(), *args.progress)
        return 0
    args.out.mkdir(parents=True, exist_ok=True)
    if args.command == "exports":
        exports(args.game, args.disc.resolve(), args.out.resolve(), args.kit.resolve(), args.jobs)
        return 0
    build(args.game, args.disc.resolve(), args.out.resolve(),
          (args.kit or ROOT / "port" / "asm-part" / args.game).resolve(), args.sysroot, args.jobs)
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except subprocess.CalledProcessError as e:
        # The compiler printed its errors above; this line says which step stopped.
        cmd = e.cmd if isinstance(e.cmd, str) else " ".join(map(str, e.cmd))
        print(f"error: {cmd[:300]} stopped with code {e.returncode}", file=sys.stderr, flush=True)
        sys.exit(e.returncode or 1)
