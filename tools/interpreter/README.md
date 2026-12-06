# Test-only interpreter

This is a test-only interpreter used solely by tooling (the backfill gate,
`tools/fcheck_gate.py`) to compare candidate C against retail on captured
calls. It is never built by the port's or the launcher's builds, never shipped,
never bundled, and never used to play the game. The native port does not
emulate.

It is a standalone CMake project:

```sh
cmake -S tools/interpreter -B build/interpreter -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/interpreter -j 12
ctest --test-dir build/interpreter
```

Programs: `openrac-boot` (headless run of a retail disc, `--capture` writes
call states) and `openrac-fcheck` (runs retail and a candidate from a state and
compares). Restored from acb726d5 (the fcheck side line); see
docs/port/BACKFILL.md.

`openrac-gsref` draws the display lists of a port run (`OPENRAC_LIST_STREAM`) with VIF1, VU1
and the GS, for the renderer tests ([RENDER_ORACLE.md](../../docs/port/RENDER_ORACLE.md)).

`openrac-fcheck` delivers no interrupts, frames or disc, so it cannot check a function that waits on
them. `openrac-boot --swap ENTRY:FIRSTWORD:TARGET:FILE[:ADDRESS:FILE...]` can: it sends a whole run's
calls of ENTRY to code loaded elsewhere, while FIRSTWORD is at ENTRY. With `--dump-ram FIELD[,FIELD...]`,
compare main memory at those fields with a plain run under the same script and `OPENRAC_CLOCK`, leaving
out the candidate's code and the stack. `--digest FILE` hashes that memory every field, and `--cover ADDRESS:BYTES FILE`
writes which instructions of a function the run ran. `--returns ENTRY:FIRSTWORD FILE` logs each return of a function:
its result, kept registers and a memory hash. Compare memory, not just the random state and the hero's place:
a loader with its `resume` test inverted passed those, and memory caught it. It covers only what the
route ran.

`openrac-fcheck --size BYTES` (the retail function's size) also compares memory at each call the
function itself makes, when the callee starts (after the delay slot): where the call goes and every
word written so far, so a store retail makes in a call's delay slot that the candidate makes after
the call differs, though both leave the same memory at the return. The argument registers at those
calls are printed as `note:` lines, not differences. `--coverage FILE --cover-size BYTES` with a
candidate writes which of retail's instructions the states ran while comparing; a NaN or infinity
the candidate writes where retail has a number is named in the difference.

Up Your Arsenal (PAL, `SCES_524.56.hooks`) boots a loader that unpacks the game's program over low
memory: its hooks table's `payload ENTRY` line holds the lines after it until the loader has written
the program (the first kernel call after the word at ENTRY changed). It runs headless through the
boot, the logos and the title to the main menu and its pages; its pad is the first pad library
(`scePadRead` and friends in `src/sys/services.cpp`), its movies are skipped. The decompilation's
`tools/fcheck.py` drives it.

The EE is charged 2 cycles an instruction. At that rate Going Commando's
level 0 misses a field now and then, so a `--trace` repeats or skips a game
tick and a `--press` lands on a different tick than the port's. For a
frame-by-frame comparison with the port, set `OPENRAC_BOOT_CPI=1`: the game
then runs one tick a field, and field f+1 of the trace is the port's tick f.
