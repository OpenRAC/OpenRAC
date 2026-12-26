# openrac-rac5-ntsc: Ratchet & Clank: Size Matters, NTSC-U

Size Matters' NTSC-U disc (`SCUS_976.15`), translated by [hostgen](../../tools/hostgen/README.md) from
[games/rac5](../../../games/rac5/decomp): the boot program, the front end and the 20 levels. **Being tried, not
finished, and built only when named**: its configuration is called `hostgen.trial.json`, so CI, the launcher and a
build of all games do not see it. It becomes `hostgen.json` when the port's renderer draws the game.

| Part | State |
|---|---|
| boot program | every body translates, compiles and links |
| front end, first level | run: menu, new game, Pokitaru, where the hero follows the pad |
| the other 19 levels | run: each was started from the menu with `--level N` and played by a script for about a minute (the hero walks, jumps and strikes). None was played through, and the way from one level to the next was not tried |
| pictures | the levels' meshes and particles, the menus, the text, the HUD and the films go to the renderer (`host/levels/`), drawn so far only with changes to the renderer that are not here. No shadows or glow. [DRAWING.md](DRAWING.md) says how, and what is missing |
| sound | effects play; the films are silent |
| memory card | not tried |
| Windows, macOS, Android | not tried: only built and run on Linux |

```sh
python3 tools/build_port.py rac5-ntsc --disc <your NTSC-U disc image>
```

`--level N` makes a new game start in level N: 1 to 10 are the planets, 15 and 21 the giant Clank's, 16 to 19 for two
players and 20 the menu before them, 22 and 23 the skyboard races, 24 the tree house.

107 functions still come from the player's disc (below), so an installer could not carry the game built. Without the
disc it builds with stubs in their place, which is enough to compile it and not to run it.

## Files

| File | |
|---|---|
| `hostgen.trial.json` | `sources`: `src/boot`, and the boot bodies whose C the decompilation keeps with the levels'; `modules`: the 20 levels and the front end, and where the game loads each; `names`: only an address of this executable or a module's own name counts as one (`func_002840` and `func_00119028` are names of other programs' places) |
| `tables/symbols.txt` | the names the boot C uses and their addresses. The decompilation names functions by the executable's symbols, which state no address. Written by `symbols.py`, never by hand |
| `tables/modules/` | which functions the modules share, and where the names in their C go in each ([modules.py](../../tools/hostgen/modules.py)). Written by [module_names.py](../../tools/hostgen/module_names.py) from the disc and the decompilation's objects, never by hand |
| `symbols.py` | writes that table again, checks it (`--check`), prints the `sources` list (`--sources`) |
| `libraries.tsv` | the library calls the port answers, and the ones it still has to |
| `headers/` | the decompilation's helpers for system instructions (`qpack`, `CpuSync`, `CpuGetGp`...) in C |
| `hand/overrides.tsv` | the port's C where matching C says otherwise on a 64-bit host |
| `host/entry.c` | the start: malloc's semaphores, the 46 static constructors, `main` |
| `host/threads.c` | the game's threads and semaphores, one thread at a time |
| `host/modules.c` | the level modules: which one is loaded, its place, its main function |
| `host/pad.c`, `host/print.c`, `host/rad.c` | the older libpad; sprintf and its family; the films' files and time |
| `host/sound.c` | the sound library's calls that the shared set lacks |
| `host/kernel.c`, `host/iop.c` | kernel calls and driver requests that the shared replacements lack |
| `host/levels/` | the drawing: what the game sets and the meshes it draws, given to the window. Its rows at the end of `libraries.tsv` name the functions it wraps, by the names of the first level that has them |
| `profile.cpp` | the camera, for the window |

## What is left out as C, and why

These run as C written from their instructions: 70 functions of the boot program and 37 that the modules have, each
counted once however many modules it is in.

- C++ sources: the boot program's 12, and 22 functions of the modules. The modules' other C++ is C with a little C++, and is
  read as C ([cxx_c.py](../../tools/hostgen/cxx_c.py)).
- Bodies Clang does not read as C: GCC's division and multiplication (`__divdi3`...), the exception
  runtime (`__throw`, `__sjthrow`...), and the modules' copies of these, `__svfscanf` (newlib's own headers), and two of Bink's
  (`func_01EA9860`, `func_01EB2F30`: an assignment to a cast).
- `from_assembly`: maths and print functions that read a constant table of their own file, whose place the C does not
  state, and a matrix product of the modules.

Records passed or returned by value are C: `records_by_address` for the large ones, which the console passes as an
address, and `records_in_registers` for the small ones.

## Native boundaries

- `__main` runs the game's C here: it is the call that GCC puts at the top of `main`, and it runs the
  constructors. The shared replacement does nothing.
- The modules carry their own copies of the software double routines. They are the same functions in all of them, so
  that one row of `libraries.tsv` answers for every module, by the name of the first level that has it.
- `DelayThread` and `GetTimerSystemTime` use the scheduler's clock (`host/threads.c`), which stands still while the
  game computes. The films' clock (`RADTimerRead`) is the same one, and their player's `BinkWait` waits for the next
  vertical blank when a picture is not due: the player asks in a loop, and here no interrupt would come in between.
- Bink's driver (`RAD_IOPStartUp`) answers that it did not start: the films have no sound. Their files are read by `host/rad.c`.
- A level module is an SNR2 file that the game loads at an address from its heap, relocates and links by
  name. The loader also patches two instructions of `MODULE_LoadModule__FPCc` with the address of the
  module's `lib_main__FiPPc`: `host/modules.c` takes it from the module's symbols.
- `dlib_displist_send_dma__FP13DLIB_DISPLISTi` starts the display list by writing the DMA registers,
  which are plain memory in the port: nothing reads the list. The meshes reach the renderer where the game
  draws them ([DRAWING.md](DRAWING.md)).
