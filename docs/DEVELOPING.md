# Developing OpenRAC

How to work on OpenRAC from a checkout. To play, use the launcher from the
[releases page](https://git.openrac.dev/OpenRAC/OpenRAC/releases) instead
([README.md](../README.md#play)).

## Your checkout and your discs

```sh
git clone https://git.openrac.dev/OpenRAC/OpenRAC.git && cd OpenRAC
python3 tools/sources.py init      # each game's decomp at its pinned commit, with OpenRAC's patches
```

Run `python3 tools/sources.py init` again after every pull. The decomps are git submodules under
`games/`; what they are, how to change one and how to move a pin: [SOURCES.md](SOURCES.md).

Put images of your own discs in `baserom/` ([baserom/README.md](../baserom/README.md)
lists the supported ones), then:

```sh
python3 tools/openrac.py discs     # identify and check your disc images
python3 tools/openrac.py setup     # put each game's files where its build expects them
```

## The launcher

```sh
cd launcher && corepack enable && yarn install && yarn tauri dev
```

The launcher finds the checkout it runs from. With **developer tools** on in
its Settings, it builds the PC port from your tree. More in
[launcher/README.md](../launcher/README.md).

## The PC port

Ratchet & Clank (PAL) is the first game on PC. The port builds the game's
decompiled code into one program that runs the game's own `main`, drawn by
OpenRAC's renderer, with the game's sound, music and speech.

```sh
cd port && cmake --preset release && cmake --build --preset release && ctest --preset release
```

- [port/README.md](../port/README.md): the code and how it fits together.
- [docs/port](port/README.md): the design and the order of work.
- [docs/port/WORKFLOW.md](port/WORKFLOW.md): from a player's report to a fix.
- [docs/CODING_CONVENTIONS.md](CODING_CONVENTIONS.md): how
  the port's code is written.

## CI build caches

The checks run on merge queue batches (`queue/develop`) and on pushes to
`release/dev` and `master`, not on pull requests ([.crow/README.md](../.crow/README.md)).

- Each native build has three caches: compiler objects (ccache), CMake
  preparation (dependency sources and configure results) and hostgen's
  generated C. Each key covers what can change the result: tools, packages,
  runner image, CPU features, build type. A missing or mismatched cache just
  means a normal build. Ninja files and test results are never cached, and a
  cache hit never skips a build or test step.
- The hostgen cache does not depend on CMake, Ninja or the CPU, so it
  survives a runner CPU change. Its key covers every game's sources and the
  shared Python helpers. hostgen still checks its own input fingerprint
  before it reuses output. That fingerprint leaves out the native frontend
  C++ (edits there still rebuild objects) but keeps configuration tables,
  hand C, library signatures and host wrappers.
- Compiler identity is the executable's contents, not its install time.
- Every run reads `develop`'s caches, so they are saved there. A merge
  queue (to `develop` or `master`) keeps its new caches as artifacts, and
  `cache_handoff` saves them on `develop`, on a runner of the same system.
  Pull requests and tags save nothing.
- A new ccache copy is saved only when the run compiled enough new objects.
  Each cache that changes every run keeps one copy: the hand-off deletes
  the older ones, to stay inside the repository's 10 GB.
- The installers keep Cargo's cache under a key of their own, so a queue
  can hand it on too (rust-cache makes its key itself).
- Launcher jobs also cache Yarn archives and still run
  `yarn install --immutable`.

## The level editor

The level editor is [OpenRAC Editor](https://git.openrac.dev/OpenRAC/openrac-editor), a program of its own.
It edits levels of all four Ratchet & Clank discs (Europe v2.00 and v1.00, USA,
Japan); the later games open in early access.
The launcher's **Mods** tab does all of this for you. By hand, with `<editor>` the
editor's folder (the Europe disc here; name your own disc and folder):

```sh
# Turn the 19 levels on your disc into level projects (about 20 seconds).
python3 <editor>/openrac/tools/openrac_editor.py projects baserom/SCES_509.16.iso assets/levels/rac1/pal --split

# Open one in OpenRAC Editor (level_00 is Veldin).
<editor>/openrac-editor.x86_64 --path assets/levels/rac1/pal/level_00 -e

# Pack your edits into game data. Your disc is not changed.
python3 <editor>/openrac/tools/openrac_editor.py pack baserom/SCES_509.16.iso assets/levels/rac1/pal assets/packed/rac1/pal
```

The port plays the packed levels with `--mods assets/packed/rac1/pal`. More in
[the editor's guide](https://git.openrac.dev/OpenRAC/openrac-editor/src/branch/main/docs/LEVEL_EDITOR.md); to change how things behave, use the
mod SDK ([docs/port/MODS.md](port/MODS.md)).

## The decompilations

Each game version in `games/` is its own project, built from its own
directory with a compiler you supply ([toolchains/README.md](../toolchains/README.md)).
Start with [games/README.md](../games/README.md), the game's own README and
[decomp/](decomp/README.md), which compares the projects and holds the rules
for matching work.
A few tools work across them:

```sh
python3 tools/sources.py status|update DECOMP # where each decomp is; move its pin (SOURCES.md)
python3 tools/facts.py publish|fetch|check DECOMP   # a decomp build's facts for the table tools (SOURCES.md)
python3 tools/xmap.py scan|report|ports FROM TO # the function map across the games
python3 tools/port.py FROM TO [--check]         # functions FROM matched that TO has unchanged
python3 tools/permuter run|base|queue PROFILE FUNC   # decomp-permuter for any game
python3 tools/openrac.py progress [--fetch]     # consolidate progress, refresh the README tables
```

## Before you send a change

Read [CONTRIBUTING.md](../CONTRIBUTING.md). OpenRAC's own code is being
restructured package by package: [restructure/PROGRESS.md](restructure/PROGRESS.md)
says what is free to pick up.
