# Trespasser

Trespasser (its command and older texts say hostgen) writes a decompilation's C again, as C that
runs natively in the port. It is how the decompiled games become programs: their C is the C
that matched the console's executable, byte for byte, and hostgen keeps its
meaning while moving it to a 64-bit PC.

```sh
python3 port/trespasser/translate.py --game port/game/rac1-pal/hostgen.json \
    --source games/rac1 --out build/hostgen/rac1
python3 -m unittest discover -s port/trespasser/tests     # its tests (needs Clang)
```

The port's build runs it ([port/cmake/Games.cmake](../cmake/Games.cmake));
running it by hand is for reading its report. The decompilation is never
changed: hostgen reads prepared copies under `--out/prep`.

## What it does

For a decompilation that lists unfinished executable functions only in a
TSV rather than `INCLUDE_ASM` declarations, `catalogues` in `hostgen.json`
names source-relative tables with `name`, `address`, `size` columns. Known C
signatures take precedence. Roots absent from the C are also seeded as
declarations; retail-backed translation infers their argument registers.
`asm.discover_entries: true` additionally discovers aligned JAL targets and
formed callback addresses from the local retail executable. Plain jump
labels are excluded. These are candidate entries, not new matching claims;
the generated frontier report and runtime checks still decide what is missing.

Game memory is a 4 GB reservation whose offsets are the console's addresses
([guest.h](../runtime/include/openrac/guest.h)), the model OpenGOAL uses
for Jak's pointers. hostgen writes the C against it:

| In the decompilation | In hostgen's C |
|---|---|
| a pointer, of any type | a `gaddr`: the 32-bit game address it held on the console |
| `*p`, `p->f`, `p[i]` | an access to game memory: `GREF(T, addr)`, `((S *)G(p))->f` |
| pointer arithmetic | scaled by the pointee's size, which is the console's: every record keeps its layout, since its pointers are 4-byte `gaddr`s too |
| a global (`D_0013E650`, or a named one with its address) | the object at its retail address in game memory |
| a literal address made a pointer (`*(s32 *)0x1610A8`, `((S *)0x160F08)->f`) | the global a name at that address would be, relocated the same way: in a range the levels move (`relocate`), the loaded level's copy, not the executable's under it |
| a local whose address is taken, a local array, struct or union | a slot in a frame on the game stack (`GFRAME`), given back when the function returns; an array or record with no machine mode of its own (a `float v[3]`) gets a slot aligned to 16 and rounded up to 16 bytes, as the console's compiler gave it, since the game writes whole quadwords into such locals |
| a string literal | copied into game memory once (`GSTR`) |
| a direct call | a call to the callee's **definition**, its arguments matched to the definition's parameters as the EE passes them (below) |
| a call through a pointer | `GFN`: the table of functions by code address, per level program |
| a function's address | its code address, as a number |
| `qcopy`, `qcopy_nc`, `qzero` (the decompilation's inline assembly) | the runtime's host versions |
| an asm statement that calls through a register with a0 set (`beq %1,$0,1f; move $4,%2; jal $31,%1`: rac2-decomp's `call_hook`, rac1's moby update loop, the NTSC decomp's `MOBY_CALL_UPDATE`) | the call, through the code address (`openrac_guest_call_a0`), skipped when the address is 0 |
| an asm statement of stores and moves only (`sb`, `sh`, `sw`, `swc1`, `sq $0`; `daddu`, `addu` or `or` with `$0`, `move`): Up Your Arsenal's front end, `sb $5, 0x74($4)`, `sq $0,0x0(%0)`, `daddu %0, %1, $0` | each instruction as C. A store's value and base are an input operand, `$0`, or the register an argument arrives in (`$4`-`$11`, `$f12`-`$f19`), the argument only in the function's first statement; anything else leaves the statement a barrier, reported |
| a float `/`, a float converted to an integer | the EE's divide and conversion (`openrac_fdiv`, `openrac_f2i`, [guest.h](../runtime/include/openrac/guest.h)): no infinity, saturating. The other float arithmetic is the host's, with the game's thread rounding toward zero and denormals as zero (`openrac_ee_float_mode`) |
| float `+ - * /`, comparisons, `!f`, `(float)i`, `(int)f` in a function `ps2_float` names | the EE FPU's arithmetic in software ([ps2float.h](../runtime/include/openrac/ps2float.h)): results cut to 24 bits, the adder's dropped bits, no infinities, NaNs or denormals, comparisons by sign and magnitude |

Because addresses keep their meaning, the C's habits work unchanged:
absolute addresses, a global plus a large offset into its neighbours, the
uncached alias of RAM, the scratchpad at `0x70000000`, pointers held in
`int`s.

### Calls

Which function a call reaches is in [LINKS.md](LINKS.md), with the proofs that compare it with the disc.
How its arguments get there:

The decompilation's files often declare a callee differently from its
definition (they were written to match machine code, one function at a
time). On the EE that is harmless where the registers line up, so hostgen
does what the EE did:

- Integers (and pointers) and floats travel in separate registers. The
  call site's arguments are split by kind and given to the definition's
  parameters by kind, in order, so `f(float, int)` reaches `f(int, float)`
  correctly.
- A parameter the call does not pass was whatever its register held: often
  the caller's own argument in the same register ("passed through"). hostgen
  passes the caller's parameter in that position, or 0, and counts these
  in its report.
- A result the caller reads but the callee does not return is 0.
- A call by name that goes through a code address (a name the catalogue
  folded, another level's function, a level copy's own callee, a function
  cast to another type) uses the type of the function found there, its
  arguments matched the same way, whenever the call site's declaration
  puts a kind at another position. On the EE, System V and AArch64 that
  order does not matter; on Windows x64 an argument's position decides
  its register, and rac1/ntsc 0.8.0 crashed on Rilgar where a creature
  declared level 0's `scale(float *out, float *a, float len)` as
  `(float, void *, void *)`. [abicheck.py](translator/checks/abicheck.py) reads the generated
  C, `functions.c` and `game_protos.h` and lists every call through a
  known address whose type differs from the function there by position or
  by the kind of its result; the port's ctest runs it for each game
  (`<id>_call_abi`).
- A call through a place of a folded wrapper that passes a float goes with
  the EE's registers (`openrac_guest_call_regs`): the runtime resolves the
  wrapper to the function it calls, whose type hostgen does not know, and
  that function's thunk gives each kind to its parameters. rac1/ntsc's
  Batalia bomber tank called the colour tween `(unsigned, unsigned, float)`
  as `(float, int, int)`, and on Windows its explosion debris came out blue.
- A static helper with no place of its own in the catalogue (the console's
  compiler inlined it) whose calls of a folded name go where the caller's
  own `jal` goes is translated once per call site from a function that has
  a place: the copy (`<helper>__in_<caller>_<n>`) takes the caller's
  address, size and level, and its calls of a folded name are the caller's
  next ones, as the jals in the caller's code are (rac1/pal's
  func_L03_00251AC8 and its `game_frames` helper).

### What it does not translate

A function with inline assembly other than `sync` and the quadword
helpers, or another construct hostgen does not write, becomes a stub that
logs that it ran; the report lists each one and why. Functions with no C at
all (still assembly in the decompilation, or libraries) are stubs too,
unless the game's `libraries.tsv` says the port writes them itself, or
their assembly is there to translate (below).

Inline assembly whose result the C after it uses (a square root, a cleared
vector: `VALUE_OPS`) stops the build instead: its helper needs a C version in
the port's own headers (`"headers"`), or the value is whatever memory held.
Loading a constant (`li %0, -1`) is written as that assignment.

`"sources"` names folders, or single files where a decompilation keeps a body in
another program's folder.

## Functions with no C: C from their assembly

The decompilations keep what they have no C for as assembly files that each
game's setup writes from the player's own executable (splat and
spimdisasm: rac1/pal's `asm/`, the NTSC decomp's `config/us/...`). None of
it is in git. Where it is there and the game's `hostgen.json` turns it on
(`"asm"`, below), [asmc.py](translator/mips/asmc.py) writes C for every stub it has
assembly for, from the instructions, so the port runs the function instead
of a stub. C in the decompilation (matched, a candidate, a draft, the
port's own) always wins: only stubs are translated, and a translation goes
away when its function gets C. Without the assembly or the retail program
(CI has no disc) nothing changes.

### The retail program, where the assembly is not

The assembly files are only on a machine that ran the decompilation's
setup; a player's machine has the disc. So the same instructions are also
read from the retail program itself ([retail.py](translator/disc/retail.py)): the
executable's code sections and every level's program (the records the game
loads over the executable), from the player's disc image or from the
executable and level dumps the decompilation's setup placed. Where both are
there, the files' lines come first (their text has splat's symbols) and the
retail bytes fill the rest, which also lets a translation run on into a
neighbour that has C (a function the catalogue cut short, a shared tail).
An executable that is a loader carrying the game WAD-compressed (Up Your
Arsenal's SCES_524.56) is read as the game it unpacks (`packed_program`).

| Where it comes from | |
|---|---|
| `hostgen.json` `"asm"` `"retail"` | `{"exe": ..., "dump": ...}` (or `{"image": ...}`), relative to the decompilation the assembly is read from: rac1/pal's `baserom/SCES_509.16` and `baserom/overlays`, the NTSC decomp's `config/us/SCUS_971.99` and `config/us/overlays` |
| `--retail-image ISO`, `--retail-exe ELF` and `--retail-dump DIR` | in place of those |
| `"level_variants"` | Compare folded functions in the level programs on the disc and report differences in code, constants and call targets. See [Comparing copies across levels](#comparing-copies-across-levels). |
| `"resident_predicates"` | For small folded flag checks, `true` recovers the order of the matching executable functions from the disc. For agents without discs, copy the generated `report.json` field of the same name here. A build with a disc checks the saved order against every level. A build without one checks the catalogue digest and signatures. Explicit splits take priority. |
| `"retail"` `"required": true` | a game whose code is mostly translated from the disc (Up Your Arsenal's: its boot program is the loader's packed payload) stops with an error when the image is missing or is another game's (its entry is not `entry`), rather than writing a program of stubs that stops at its first frame (as #418 did for a stale derived table). `OPENRAC_HOSTGEN_NO_DISC=1` builds the stubs on purpose (the CI runners, which have no disc). CMake runs hostgen again when the linked image appears |
| `"retail"` `"programs"` | `{NAME: OVERLAY}`: the disc's other programs, read as that overlay's retail code. Up Your Arsenal's `{"frontbin": 100}`: the front end's program in the MISC wad, the `groups` overlay `src/frontbin` is (its levels are read by their numbers, as Going Commando's) |
| `OPENRAC_<ID>_RETAIL_IMAGE` | the build's: the player's disc image. `tools/build_port.py GAME --disc IMAGE` sets it, and the launcher's "Build the game" passes the disc it set up |

What the text says beyond the words is worked out as spimdisasm does: where
functions start (every function hostgen knows, by its places); which
immediates are halves of an address (a `lui` and the `addiu`, `ori`, load or
store that completes it before the register is written again, followed
through a branch whose delay slot holds the `lui`), named as the
decompilations name them (the function there, `D_<addr>`, `D_Lnn_<addr>` for
a level's own data, `jtbl_...`); and jump tables (a `jr` through a word
loaded from such an address after an index was added). On 2026-10-18 the
translations of rac1/pal and rac1/ntsc from the disc images alone were the
same C as with the assembly files, but for three PAL functions where the
pairing differs from splat's text and reaches the same address (a `lui`
splat left unpaired, a global named with another offset, a call by address
rather than by name).

Besides glabel functions, [asm.py](translator/disc/asm.py) reads a function spimdisasm took
for data (its words as `.word` under a `dlabel` named for the function, in
`.text`) as code, and a stub whose address is inside another function's code
(a second entry with no label) translates from there when the decompilation
has an `INCLUDE_ASM` for it or the program's code calls, jumps to or forms
that address: a name whose address only another version's numbering gives
(rac1/ntsc's C keeps a few PAL names) is not one.

[asm.py](translator/disc/asm.py) reads the files: the word in each instruction's comment is
what is decoded (every R5900 encoding, MMI and VU0 macro included); the text
only says where functions and labels start and which immediates are a
symbol's `%hi` / `%lo`. All files of one program (the executable, or one
level's) are one map of addresses, so a function whose code goes on into a
neighbour's file still has all of it.

The C keeps the EE's registers as locals ([ee.h](../runtime/include/openrac/ee.h),
[ee_ops.h](../runtime/include/openrac/ee_ops.h)):

| On the EE | In the C |
|---|---|
| a general register | a 64-bit local; a second 64-bit half where the function uses 128-bit loads, stores or MMI |
| HI, LO (and HI1, LO1), SA | locals |
| an FPU register, its condition bit, its accumulator | a float local, an int, a float |
| VU0's registers (vf, vi, ACC, Q, I) | `openrac_vu0`: one for the program, as hand-written routines leave results there (the C's own inline assembly has a local one, vu0asm.py) |
| a branch target | a label |
| a delay slot | runs after the branch's condition is read and before it jumps; a likely branch's only when taken |
| `$sp` | the game stack: `openrac_guest_sp` at entry, given back at every return; each call sees it at the caller's `$sp` |
| `$gp` | the game's (`"gp"`); an access through it is relocated like a global |
| the parameters | `$a0`-`$t3` (then the stack) and `$f12`-`$f19`, by the prototype hostgen has for the stub, with the argument registers its code reads first that the prototype leaves out (callers then pass them as hostgen passes a caller's own through); for a function declared nowhere, those registers alone |
| `jr $ra` | returns `$v0` or `$f0` as the prototype says |
| `jal` | hostgen's call path: the callee's definition by its prototype (arguments from the registers by kind, then the stack a doubleword each), its place for a name the catalogue folded, the level's function for a hook stub; the result lands in `$v0` or `$f0`. A callee with no C that takes inputs in other registers (a hand-written helper) runs in place instead, and its `jr $ra` comes back to the call |
| `j` | a goto, unless it goes to a function with C (a tail call); a hand-written routine's continuation in the next file is followed |
| `jalr`, a jump through a register | through `GFN` (eight integer registers, and eight float ones when the function sets any), or, where an argument's position decides its register whatever its type (Windows x64, `OPENRAC_REGS_THUNKS`), through the callee's thunk in `functions.c`, which gives the registers to its parameters as the EE passes them (`openrac_guest_call_regs`, [guest.h](../runtime/include/openrac/guest.h)); a jump table (the tables and `jlabel`s beside the function) is a `switch` on the offset into the copy loaded |
| `%hi` / `%lo` of a symbol | relocated as the C's globals and function addresses are (`Unit.global_address`, `code_address`) |
| `bltzal`, `bgezal` (and `-l`) | a call when the 64-bit register's sign says so; `$ra` is written either way |
| `div.s`, `sqrt.s`, `rsqrt.s`, `cvt.w.s` | the EE's: no infinities, no NaN, saturation (by the sign, for a float with exponent 255) |
| the MMI operations | lanes of the two halves; the multiplies and divides on LO and HI as 128-bit registers (`openrac_ee_pmul`: two 64-bit results for `pmultw`, the halfword family's eight words) |
| VU0 in macro mode | `openrac_vu0`; `vf0` is never written; `vlqi`, `vsqi`, `vilwr` and the rest reach VU0's data memory (`0x11004000`); `vclipw` and the clip flag; MAC and STATUS (`cfc2 $vi16`, `$vi17`) kept only in a function that reads them |
| a `double` (a parameter, an argument, a result) | software on the EE: its 64 bits in one general register, in the integer registers' order; the host's `double` (`openrac_ee_d`, `openrac_ee_dbits`) |
| `ei`, `di` | nothing: the port takes no interrupts (its handlers run at set points) |
| `break`, `teq` and the other traps | `openrac_ee_break`: logged, and the function goes on |

For an assembly function whose verified result occupies all 64 bits of `$v0`,
list its name in `returns_64`. Its translated signature and its callers then
preserve the full register value; this is needed for packed texture descriptors
whose upper bits hold palette and format fields. Unmarked integer results keep
their declared width. The same setting also preserves wide values in lowered C:
an int local that receives such a result keeps all 64 bits, and a definition
with a 32-bit result that returns such a call's result as it is returns 64 bits
too and counts as listed ([program.py](translator/catalogue/program.py) `widen_returns`: rac1/pal's
Pause_GetFadeColor, `return FastTweenColor(...)`). An unsigned int or a pointer
such a local also receives, and such a definition's other return values, are
sign-extended from 32 bits, as the EE's register holds them (rac1/pal's
RibbonTrailDraw: its `unsigned int color` takes FastTweenColor's colour and
`(color & 0xFFFFFF) + (a << 24)`).

A local the original keeps in a stack slot across calls loses those bits: GCC
believes the value is an int, stores it with `sw` after the call and loads it
back sign-extended with `lw`. Nothing in the C says which locals the register
allocation spilled; `spilled_locals` names them per function
(`{"func_001FBE80": ["c1"]}`: rac1/pal's freeze screen keeps two FastTweenColor
colours in saved registers and one in its frame), and they stay 32-bit. A
function the program does not have is an index problem.

For verified argument types that register-use inference cannot establish,
`asm.signatures` maps a function name to a C function type, for example
`"func_00100000": "int (unsigned long long, float)"`. This applies after
retail entry discovery and only to functions without a C or host definition.
Both direct calls and the register thunks then use that prototype.

What it cannot write keeps the stub, and the report lists the function and
why: system calls, COP0 (but `ei`, `di`), VU0 microprograms (`vcallms`),
branches on VU0 (`bc2t`) and its random numbers (`vrinit`), a variadic
definition, records by value, and code that reads a register no caller passes (a hand-written
routine's own convention, or a fragment of a function with C that the
catalogue named).

### The ones nothing runs (never_run.py)

hostgen translates every function it knows of and has no C for, whether or not anything runs it, and in Up
Your Arsenal's boot program more than half of those are never reached: copies the levels carry and never
call, what only a function the port replaces called, the libraries' exception and frame code, the names the
multiplayer levels' C gives places inside other functions, the pieces the decompilation names apart.
[never_run.py](translator/checks/never_run.py) finds them from the disc's own code and data and the call graph of a whole
translation, and writes them to the table `"asm"` `"never_run"` names, each with why. hostgen leaves each as
its stub (as an `"asm"` `"leave"` row), which logs if it is ever called, so none of their code comes from the
disc. When C that is not among the callers the table names calls one, hostgen stops: run never_run.py again
with the disc. A row whose reason starts with `by hand:` is a judgement the tool cannot make (a menu widget's
number that looks like an address) and is kept. `--why NAME` says how a function is reached, `--check` whether
the table is still what the tool writes.

```sh
python3 port/trespasser/translator/checks/never_run.py --game port/game/rac3-pal/hostgen.json \
    --gen port/build/release/games/rac3-pal/gen --image <the PAL disc image> --entries <rac3-decomp>/baserom
```

NTSC-U's (`--game port/game/rac3-ntsc/hostgen.json`, its disc and `--entries <rac3-decomp>/baserom/us`) also takes
`--source games/rac3/decomp`, to read rac3-pal's host C in NTSC-U's names.

### Level C that calls another level's function (level_calls.py)

rac3-decomp's C names a function after the first level that has it, and its build links that name to whatever
the level's code calls there. When this is another row of the catalogue with the same instructions, the
translated C calls an address of the other level. [level_calls.py](translator/links/level_calls.py) reads every call of the
generated C against the catalogue and prints these; with the level programs (`--baserom`) it also names the
function the disc calls. The remedy is a place of the called name in hostgen.json `"more_places"`.
Only for the same code: a place the decompilation's `split_places.tsv` keeps apart differs in a field offset,
and the called function would run there in place of the level's own (`tables/misnamed_calls.tsv` is for those).

```sh
python3 port/trespasser/translator/links/level_calls.py --game port/game/rac3-ntsc/hostgen.json --levels-below 39 \
    --gen port/build/release/games/rac3-ntsc/gen --catalogue games/rac3/decomp/config/us/levels/functions.tsv
```

### Which of them need C at all (no_c.py)

[no_c.py](translator/checks/no_c.py) sorts every function hostgen has no C for, or wrote from
its assembly, into what needs no C (a linker remnant, padding, a piece of a
function with C, another spelling, something nothing can run), what the host
replaces on purpose, and what needs C, from the retail program itself: every
call, jump, branch, address formed in code and data word that refers to it,
in the executable and in every level, with hostgen's own call graph. Its
table is each game's `no_c.tsv` ([port/game](../game/README.md#the-functions-with-no-c)):

```sh
python3 port/trespasser/translator/checks/no_c.py --game port/game/rac1-pal/hostgen.json \
    --gen port/build/release/games/rac1-pal/gen --source games/rac1 \
    --image <the PAL disc image> --out port/game/rac1-pal/checks/no_c.tsv
```

### Functions the game reaches through data (data_guard)

A call check sees only calls in C. The game also reaches functions through addresses in its data
(moby updates, menu callbacks), and the port's `wrap` rows call `<name>__game`. When such a
function has no C, it is a stub that does nothing. hostgen's `data_guard` fails the build for each
one that hostgen.json `data_allow` does not list with a reason: functions a global's initializer
names, `wrap` rows, and the places in `data_refs` (a table [data_refs.py](translator/links/data_refs.py) writes from
the disc, so the check itself needs no disc):

```sh
python3 port/trespasser/translator/links/data_refs.py --game port/game/rac2-pal/hostgen.json \
    --gen port/build/release/games/rac2-pal/gen --image <the PAL disc image> \
    --out port/game/rac2-pal/checks/data_refs.tsv
```

### Checking a translation against retail

The same C, written for the console's own compiler (`--asm-console DIR`,
with [include/asmc_console.h](translator/include/asmc_console.h): memory and calls by
retail address, VU0's real registers), is a candidate for rac1-decomp's
`tools/fcheck.py`, which runs it and retail from captured call states and
compares what they leave. `--asm-console-names FILE` writes the functions
named there, with C or not, which checks the translator on more of the
program than its stubs:

```sh
python3 port/trespasser/translate.py --game port/game/rac1-pal/hostgen.json \
    --source games/rac1 --out build/hostgen/rac1 --asm on \
    --asm-console ../rac1-decomp/build-sn/fcheck/asmc --asm-console-names names.txt
cd ../rac1-decomp && python3 tools/fcheck.py func_001F98C0 build-sn/fcheck/asmc/func_001F98C0.c
```

### Checking every function against the disc

[LINKS.md](LINKS.md) lists the proofs. `run_proof.py` runs every function of a translation next to the disc's code.

### Checking hand C against the disc

[discdiff.py](translator/proof/discdiff.py) runs a hand function's C, as hostgen writes it for the port, beside
the disc's own instructions in the test-only EE interpreter
([tools/interpreter](../../tools/interpreter)). It gives both the same memory and arguments
hundreds of times and compares, bit for bit, the result, all memory and hardware registers, and
every call out. It passes only when no trial differs **and** the trials ran every instruction
the function can reach. A game's `hand/checks.tsv` has a row per function. The compiler's own
routines (doubles, 64-bit products: the `libgcc` rows of `libraries.tsv`) run on the disc's side,
since the port's C has the host's arithmetic there, and a double is compared like any number.

```sh
python3 port/trespasser/translator/proof/discdiff.py --baserom <rac3-decomp>/baserom func_0038D348
python3 port/trespasser/translator/proof/discdiff.py --baserom <rac3-decomp>/baserom --file new.c --args ppi func_XXXXXXXX
python3 port/trespasser/translator/proof/discdiff.py --baserom <rac3-decomp>/baserom --game port/game/rac3-ntsc   # NTSC-U's disc
python3 port/trespasser/translator/proof/discdiff.py --baserom <rac3-decomp>/baserom --game port/game/rac3-pal/mp --gen OUT \
    --guided --trials 3000 func_L39_XXXXXXXX   # the decompilation's C, as hostgen wrote it to OUT
```

`--guided` ([tests/discdiff_guide.h](tests/support/discdiff_guide.h)) is for a long function random data does not
get far into: it keeps each trial that ran an instruction none before had and changes a few words of it.
Where a game's tables get more slots (`"asm"` `"wide"`), both sides run with those edits
([tests/discdiff_wide.h](tests/support/discdiff_wide.h)), and the report lists the edits no trial took past the
game's own slots.

Work in that order: read what the routine does, write the C, run the second command on it alone
(seconds, no build), then add its rows to `hand.tsv`, `checks.tsv` and `"ps2_float"`. When it
says an instruction never ran, write a seed file that leads there. Build the port once for a
whole batch.

## Preparing the sources

rac2-decomp and rac3-decomp give their files readable names, and rac3-decomp its functions
and data too; each keeps the address as the key. The port goes by the keys, so a better name
there changes nothing here: hostgen and the table tools read the copy
[decomp_view.py](translator/csource/decomp_view.py) makes, with every path (the decompilation's
`config/file_names.tsv`) and every rac3 name (its own `tools/rename.py --address-view`) spelled
by its address. rac2's names are C macros (`include/names.h`), which hostgen reads itself
("aliases"). Older pins are read as they are.

Write `func_XXXXXXXX` and a file's address path (`src/levels/shared/L01_0041BFE8.c`) in the
port's tables, and `mp_func_XXXXXXXX` in rac3's host C, on every disc. hostgen's messages say
the same paths, and comments often just `L01_0041BFE8.c`. To find the file:

```sh
python3 port/trespasser/translator/csource/decomp_view.py rac3 L01_0041BFE8.c
```

[prep.py](translator/csource/prep.py) copies the files it reads and changes the copies without
moving a line: `long` becomes `long long` (the EE's long is 64-bit; `long
double` stays), a unit's own `long long` becomes the 128-bit `openrac_ti` where
the game's compiler had it so (`long_long_128`), file-scope `__asm__` (padding for the matching build) is
blanked, strings that run across lines are split, and an `#include "data_inc/..."`
in an initializer is written `0` (values the decompilation's build writes from the
disc: a checkout does not have them, and the port reads them from the player's disc).
[clangast.py](translator/csource/clangast.py) has Clang read each file for a 32-bit MIPS
target, so every type has the console's size and layout. Where Clang
refuses what GCC 2.95 accepted, the copy is fixed from Clang's own
diagnostics:

- a call before the callee's declaration gets GCC's implicit `int f()`
  (through an alias, so the later declaration stays as it is);
- a later declaration that contradicts an earlier one, and the calls after
  it, get an alias of the same symbol;
- an asm label given after a function's first use is dropped, and the name
  followed to the label's symbol;
- inline assembly whose constraints Clang does not know (`=h`) is
  replaced by a call hostgen recognises, and the function becomes a stub;
  in a statement of VU0 instructions, GCC's `j` (a vector register) is
  written `m` instead, so Clang reads the operand as the C variable it is
  (`vu0_register_operands`; see "VU0 inline assembly" below);
- a call with too few arguments to a K&R function passes zeros.

Game typedefs named like the host's standard types (`size_t`, `uint32_t`)
are renamed.

## VU0 inline assembly

The decompilations keep the vector unit's macro-mode instructions in matched C
as GCC inline assembly: one instruction a statement on C variables in GCC's
`j` class (`__asm__("vadd.xyz %0, %1, %2" : "=j"(x) : "j"(x), "j"(y))`),
or a block on named registers that loads and stores through its operands
(`lqc2 $vf1, 0(%1)` ... `sqc2 $vf1, 0(%0)`). [vu0asm.py](translator/lower/vu0asm.py) writes
each such statement as C (lower.py's `asm_stmt`), with no VU0 behind it:

- an operand an instruction names as a vector register is that C variable's
  sixteen bytes, in four float locals read before the statement and written
  back after it, as GCC's register for it was. An output of its own written in
  part keeps the fields of the register its instruction reads first (the
  register GCC gives an output whose input dies there, as `headers/vu0.h`'s
  helpers keep the first source's w);
- named registers (`$vf1`, ACC, Q, `vi`) are a local `openrac_vu0_state` of
  the function: what a statement leaves there the next one in the function
  reads, and nothing outside the function sees it. A statement that reads a
  named register no earlier statement of its function wrote (a hand-written
  routine's result) is not written as C;
- the integer registers a block names (`$at` between `mfc1` and `qmtc2`) are
  locals of the block; `$4` ... `$11` that it reads before writing are the
  function's arguments, when the statement is the function's first;
- a leading `mfc1` from a named float argument register uses the corresponding
  declared float parameter, with the same argument-register order as asmc.py.
  Missing parameters, later reads after C code and implicit float results stay
  unsupported rather than taking zero;
- a symbolic memory operand uses the same global-address and level-relocation
  path as a C global. An unknown symbol is refused, never guessed;
- the arithmetic is the assembly's translation of the same instructions
  (asmc.py's `Translator.vu0`): rounding, `vf0`, the broadcast fields and
  `asm.vu_flush` as there.

During preparation, literal vector-register clobbers (`"vf1"`, `"$vf2"`) become
`"memory"` only in VU0 statements. This lets Clang read operands instead of
stubbing the function for unknown register names; the instructions themselves
are still lowered to C or refused with a reason, never executed as host assembly.

What it cannot write (a microprogram, `.word`, a control register, a branch)
stays as before: a statement on named registers is a barrier, reported under
"Inline assembly the host does not run"; one with a vector-register operand
makes the function a stub ("VU0 inline assembly: ..."), which `from_assembly`
can send to the assembly's translation instead.

`report.json` keeps skipped mnemonics in `inline_assembly_skipped` and the native
VU0 lowering's refusal reasons in `inline_assembly_unsupported`. A function with
skipped VU0 instructions is not evidence that its forced-assembly entry can go,
even when the rest of its C translated without a stub.

Initialization is checked per vector/accumulator component. A write to `x` does
not supply `y`, and a broadcast or rotation checks the components it reads.
Named-register state is inferred only within a straight-line region: branches,
loops, labels and C calls are conservative boundaries, not proof that another
path wrote the value.

## A game's configuration

`port/game/<id>/hostgen.json` ([port/game/README.md](../game/README.md)
describes every key). What hostgen itself reads:

| Key | |
|---|---|
| `sources`, `skip` | the C to translate (`src`, without `src/libgcc`: the host compiler has its own; and without `src/data`: the port reads those values from the player's disc) |
| `long_long_128` | `{"except_objects": TABLE, "except_compilers": [...]}`: the units whose `long long` is the 128-bit integer of the game's own compiler (SN's GCC 2.95.3: `*(long long *)p = 0` is `por` + `sq`), every unit of `sources` but `skip` and the objects TABLE (in the decompilation: object, address, compiler) gives one of `except_compilers`. Their `long long` is written `openrac_ti` / `openrac_uti` in hostgen's copy ([prep.py](translator/csource/prep.py)); candidates and the port's own C keep a 64-bit one. rac1/pal's leaves out `config/core_text.objects`' `ee29` objects, the libraries Sony's compiler built. Or `{"units": {UNIT: [TYPEDEF, ...]}}`: those units alone, with the header's typedefs of `long long` each uses (rac3's levels copy quadwords through `u64`) |
| `includes`, `defines` | how to read it, relative to the decompilation |
| `headers` | a directory beside the configuration with the port's own copies of headers of the decompilation, found before its own (`-I` first) when hostgen reads it: the same names in C the host compiles, where the decompilation's are inline assembly Clang refuses. Up Your Arsenal's `headers/vu0.h` writes the vector-library helpers of its `include/vu0.h` (VU0 macro-mode asm on GCC's `"j"` register class, `abs.s`, `sqrt.s`, `pextlh`...) as C, which hostgen then inlines where they are called like any static helper |
| `names` | how the decompilation names code and data by address: regular expressions with an `addr` group (and `overlay` for a level's code). The defaults (`func_`, `func_Lnn_`, `D_`, `D_Lnn_`) also cover Going Commando's current `master` |
| `aliases` | headers in the decompilation of `#define NAME func_ADDR` lines, its readable names for address-named symbols. Each name is written as its address name in hostgen's copy of the sources, outside comments, strings and `#define` lines ([prep.py](translator/csource/prep.py)), so the passes that know game symbols by address see every definition and call. rac1/pal's is `include/names.h`. An entry ending in `.json` is a table of the values the decompilation's own build derived from the retail bytes (`{"values": {name: "0x..."}}`, Going Commando's `build/boot/placed.json`): of it, the names carried from rac1-decomp that state rac1's address, not this game's (`r1_func_0011DB98`, `r1_D_00130420`), are written as the address names of their values, inside macro bodies too |
| `symbols` | splat symbol files (`name = 0x00123456;`): named globals and functions with their addresses; or a build's table of derived values (`.json`, as in `aliases`), every name of it. A missing file adds nothing (CI has no build of the decompilation) |
| `derived` | `{"build": "build/boot/placed.json", "table": "derived_names.json"}`: the table of derived values (as in `aliases`) read both as aliases and as symbols. `build` is the decompilation's own (relative to it), read when that checkout has been built; otherwise `table`, the port's copy beside the configuration (names and addresses only), so a build with no build of the decompilation (CI, a default configure) still has them. With neither, hostgen stops with an error rather than writing a program whose functions that use them are stubs; when the copy has no value for a name the C uses (the decompilation was synced past it: a newly matched function's `ref_L00_002F5FB8_04` references among them), it warns. [derived.py](translator/catalogue/derived.py) writes the copy again from a built checkout (`--source`) and checks that it covers the C (`--check`) |
| `places` | where each level function sits in each level (`config/overlays/functions.tsv` of rac1/pal). A release's catalogue also lists `boot:ADDR` places: copies of level functions in the executable. They are added to `functions.c` when `same` is yes, or the release's `map.tsv` (next to the catalogue) says the C matches there, and the address is free. Their level data is paired with the executable's at run time |
| `place_levels` | the levels whose programs this executable loads (Up Your Arsenal's multiplayer executable: 39-53). The catalogue's places in other levels are dropped, and a function named after another executable's level (rac3-decomp names the engine code the multiplayer maps share with the story after its first place, `func_L01_0041BFE8`) is named after its first place here (`func_L39_0059BD60`) and translated from this program's instructions; a level's unit that calls it by the other name calls that one. That C is written with the other executable's addresses: bound at the multiplayer menus' places it wrote level 1's globals (`0x001DFD00`) into the multiplayer core's own data. The level units named after the other levels (`src/levels/shared/L01_...`) are left out, and a translation that still names such a level's function or global stops the build: list its function in `from_assembly`. A name of one of its own levels at an address below every level's program (`relocate`) is the executable's function there (rac3-decomp's level 39 C calls the multiplayer core's memset `func_L39_0011D534`). A program that reads the levels' C names its levels' copies of front-end functions as the story does (`"place_kinds_as_levels": ["frontbin"]`): left under frontbin's name (`func_0038E7E8`), the menus' C called its translation and not the `FontPrintMenus` row at its place (`func_L39_00592238`), and drew nothing |
| `own_level_first` | in a level's table of functions, the level's own function at an address (`func_L40_…` in level 40's) before another level's function the catalogue places there (`places_are_functions`); the runtime keeps the first. Up Your Arsenal's multiplayer maps carry copies of level 39's code: level 39's translation run in level 40 calls level 39's functions by name, where level 40's own copies are the port's (`libraries.tsv`, the maps' draw passes), and level 40's tie pass ran level 39's VU code and faulted |
| `calls_as` | per caller (a function's name, or `LNN` for every function of a level), a callee name and the name of the function the caller's own jal reaches in its place: the C names a routine this program has under another name. rac3-decomp declares a call it does not check by a per-caller alias of a function (`func_L01_00484A80_0067EF00`), and hostgen calls the function the alias's base is (its first place here); where the catalogue's fingerprint folds that base with another wrapper of one call, the alias can name the wrong one. The multiplayer menus' screen inserts (`func_L39_0067F060`) called `func_L39_0068D7E0` where the disc's jal reaches `func_L39_00612F48`: no screen was put in the UI manager's table, and the menus drew nothing. Compare a program's calls with the disc's jals when its C changes |
| `sda` | `{"story_gp": "0x001DC8B0", "gp": "0x00247FC0"}`: a `$gp` slot the decompilation names after its address under another program's `$gp` (rac3-decomp's `D_001E1B48_sda`, `$gp + 0x5298`) is at this program's `$gp` plus the same offset, the same in every level program that has it. Without it the name's number is the address: the multiplayer program read the story's `0x001E1B48`, its core's data, for its menus' camera (`0x0024D258`) |
| `groups` | parts of the tree that are programs of their own, loaded over part of the executable (Up Your Arsenal's menu, `src/frontbin`): their definitions are their own symbols (`func_00385750__frontbin`) in their own overlay, and their calls find their own functions first |
| `candidates` | a table in the decompilation (`name<TAB>file` lines, the file relative to the decompilation) of C for functions it still has as assembly: near misses that do what the retail function does without matching its bytes. Each goes at the end of its file in place of the stub ([prep.py](translator/csource/prep.py)); the report counts them. A candidate for a function the port writes itself (`host_functions`, a `host` row of `libraries`) is not read, unless its file is also the candidate of a function the port does not replace. A missing table means none. rac1/pal's is `nonmatching/functional.tsv`, the near misses its `tools/equiv.py` finds to be the same program |
| `candidates_left_out` | `{NAME: why}`: a candidate left out by name (C Clang cannot read yet, or C that runs wrong). A row whose name has no candidate with its file in the table leaves nothing out: hostgen fails the run until the row goes, as for `assembly_allow` (the primary release only; another release's rows are carried from it) |
| `candidate_folders_left_out` | `{FOLDER: why}`: every candidate whose file is under that folder of the decompilation is left out, as `candidates_left_out` leaves out one by name. Up Your Arsenal's `nonmatching/frontbin`: NTSC-U drafts for a program whose own code the build reads from the disc, translated from it instead |
| `candidate_scopes` | `{FOLDER: SOURCE_DIR}`: a candidate whose file is under FOLDER (relative to the decompilation) replaces stubs under SOURCE_DIR only. For programs whose functions share addresses, where one name is a different function in each: Up Your Arsenal's boot front end (`src/boot_elf`) and `frontbin` both run from 0x381080, and frontbin's candidate for func_003EFBB0 (its twin of the boot program's func_003EF7F8) had replaced the boot program's own func_003EFBB0, the menu's label draw. Candidates under no folder named go everywhere, as without the key |
| `hand` | a table beside the game's configuration (`name<TAB>file`, the file relative to the table) of the port's own C for functions the decompilation has as assembly: placed like a candidate, and before one for the same function. A third column names the source directory the row is for, where two programs have a function of one name (`src/frontbin`); `overrides` rows take it too |
| `hand_shared` | a release that reads its primary's hand C in place, not a copy: `{"dir": the primary's `hand/`, "names": a table}`. A file its `hand` and `overrides` tables name that is not beside them is the primary's, with each name and address of `names` (`file<TAB>the primary's<TAB>the release's`) written as the release's ([release_hand.py](translator/match/release_hand.py)). rac3-ntsc's tables are carried ones ([rac3-ntsc](../game/rac3-ntsc/README.md#one-tree-for-both-discs)) |
| `overrides` | the same for functions the decompilation has as **matching** C, where the port has to do otherwise than that C says: a value the console's register keeps in 64 bits that the matching C holds in an `int`, a result retail leaves in `$v0` or `$f0` that the C declares `void`, a stack slot retail reads before anything wrote it. The decompilation is never changed and keeps its match: in hostgen's prepared copy of the file that defines the function, the matched definition is blanked (its lines stay, so no line moves; its prototype stays, as the override declares it, where the file names the function further down) and the port's C goes at the end of the file, translated like the rest. The override may declare another signature, which is the one callers are matched to. One file of C may override several functions of a file. The report counts them (`overrides_used`); a name that finds no matched definition (the decompilation renamed or moved it) is an index problem, and so is an override whose C defines no function of that name (it spells the definition with a readable name the decompilation's `names.h` no longer has): it stands aside for the matched C, with a warning, instead of leaving the blanked function to the assembly stage. Unlike a `hand` row, an override does not step aside when the decompilation's C changes: whoever changes the matched function looks at it. rac1/pal's is `hand/overrides.tsv`, its files `hand/matched_*.c`, each with a header saying what differs from the matched C and why |
| `asm` | `{"enabled": true, "dirs": [...], "gp": "0x00166D00", "files": 8}`: translate stubs from the assembly under `dirs` (relative to the decompilation; missing ones are skipped), with `$gp` at `gp`, into `asm_0.c` ... (`files` of them). Off when absent or `enabled` is false; `--asm on` / `--asm off` overrides `enabled`, and `--asm-source DIR` (the build's `OPENRAC_<ID>_ASM_SOURCE`) reads the directories from another copy of the decompilation, the one the game's setup ran in. `"retail"` names the retail program to read where the files are not ([above](#the-retail-program-where-the-assembly-is-not)) |
| `drafts` | `{"guard": "NON_MATCHING", "units": "drafts.tsv"}`: files of the decompilation (one a line, from its top) whose own pending C, kept under the `#else` of `#ifndef <guard>` around the assembly stub, is read in place of the stub. For a decompilation that keeps drafts it never compiles (the NTSC decomp); a file whose stub a candidate replaced keeps the candidate |
| `level_hooks` | stubs of the executable that only return, which every level's program fills with a function of its own (rac1/pal's `func_001E9780` to `func_001E97C0`). A call to one from engine code the levels also carry goes to what the loaded level's copy calls at the same instruction (`openrac_hook_in_copy`, [guest.h](../runtime/include/openrac/guest.h)); in the executable's own program it is the stub |
| `misnamed_calls` | a TSV with `call_copies.tsv`'s columns, kept by hand: calls whose C names another small wrapper than the disc's code calls. The wrappers have one shape, so the decompilation's match does not see it. The call and the function's address then follow the disc |
| `level_twins` | a TSV (`copycalls.py --twins`): name, entry, size, level places. Functions of the executable that the levels' programs carry, entered away from the address their name says (leftover instructions of the function before sit in front: Going Commando's `func_0031FC28`, the ammo pickup's update, is entered at `0x0031FC60`), whose copies the level catalogue lists under level names (`func_L00_003D1258`). The entry is the function's address: what its callers form relocates to the level's copy, and `functions.c` registers it there. Its calls of `level_hooks` go through those places (`openrac_hook_in_copy`); without them they ran the empty stub, and the pickup gave no ammo |
| `from_assembly` | functions whose C in the decompilation is left out for C from their instructions (`asm`): matching C whose declaration leaves out registers its callers pass and it forwards (a wrapper that hands its second and third arguments on without naming them, which on the EE simply stay in their registers). Each becomes a stub that the assembly stage writes, reading those registers as parameters, so its callers pass them. The report's `arguments_filled_with_zero` names candidates |
| `retail_patches` | `{"table": TSV, "programs": {NAME: PROGRAM}, "places": CATALOGUE, "place_kinds_as_levels": KINDS}`: words put into the disc's code before the assembly stage reads it (retail.read_patches, asmc.patch_words), and the functions they are in translated from that code (asmc.patched_functions). A row is program, function, offset, the disc's word, the new word; NAME is its program column and PROGRAM where hostgen loads that program (-1 the executable, an overlay's number); a `levels` row is at each place of its function, from "places" (the decompilation's catalogue) or the program's own ("place_kinds_as_levels" as for the program's own "places"). A word the disc does not hold is left as it is, with a warning. rac3-pal's `tables/pal60.tsv` (rac3_pal60.py, checked by rac3_pal60_check.py): its 50 Hz numbers as NTSC-U's. `"c": TSV` names the functions among them that keep their C, the new numbers written into its literals instead (patched_c.py; written with the disc by `--patched-c-out`, `"sizes"` giving the core programs' function sizes), each row with a fingerprint of the C's literals that a changed C no longer has (the build stops). A row that names its literals (`#12>i27`) is one the original compiler proved ([literal_proof.py](translator/checks/literal_proof.py)), but those `"c_checked": {NAME: why}` lists: their literals were found by reading the changed code, because the compiler gives the same work another layout (a register, a second word for a float) or because a helper of the function's file has some of the numbers (an `overrides` row for the helper). `"c_by_hand": {NAME: why}` names the functions whose C in `hand/` has the new numbers itself. Both are checked against the changed code (`discdiff.py --gen`) |
| `vu0_assembly_from_retail` | `true`: a definition whose inline assembly runs VU0 instructions the lowering does not write as C is translated from its assembly instead, as a `from_assembly` row would leave it; so is one that calls a static helper of its unit with such assembly. The first translation writes every VU0 statement it can as C on locals (see "VU0 inline assembly" above); when a statement is refused (`inline_assembly_unsupported`) or its VU0 instructions are skipped, hostgen translates again with those functions left to their assembly, and names them on stderr (list them in `from_assembly` to save the second translation; it takes the first one's reading of the units, and of the retail program's pairs, while the prepared copy is unchanged). Up Your Arsenal's divide_vector_xyz (`func_L01_0040E408`) is the reason: as a barrier its C wrote nothing. Clobbers naming VU0 registers that the preparation does not turn into `"memory"` (`: "vi1"`), which Clang has no name for, are dropped from the prepared copy, so such a statement no longer makes its function a stub (Veldin's `func_L01_003AA658`). The report's `vu0_assembly_from_retail` names each one moved and the instructions |
| `caller_aliases` | `true`: a call by a per-caller declaration of a function the port wraps or replaces (`libraries.tsv` `wrap` or `host`), the function's name with its caller's address after it, is a call of that function. Up Your Arsenal's matched C declares FontPrint as `func_0038EBC8_00390768` in func_00390768's file; without this the call ran a translation of its own at 0x0038EBC8 and the port's FontPrint (and the menu log) never saw the text. A level function's name counts too: Veldin's main loop swaps its display lists through `func_L01_004C5858_003F08C8`, and past the port's wrapper the window kept every old list's commands and dropped them in every other frame |
| `records_by_address` | `true`: a definition that takes a record of more than eight bytes by value takes its address instead, and copies the record into its frame first, as the EE's ABI has it; its callers pass the address of a copy. Without it such a definition has no shared prototype and hostgen leaves it, and every definition in another unit that calls it, to its assembly (Up Your Arsenal's func_L05_0043F7E0 and the 31 like it). A record whose size the declarations do not show to be more than eight bytes stays a record |
| `own_units` | a table as `hand` of the port's own C for functions that no file of the decompilation defines or has as assembly, so that there is no unit to put it in: a variant `split_places` names, a routine only its callers name. A file for a function whose code another's C has too is `#define <the other> <the function>` (a line more for each datum this one has elsewhere) and the `#include` of its file. Each file, or function in the table, is a unit of its own under `port_own/` in the source directory of its program (hostgen.py `own_unit_texts`) |
| `frontbin_copies` | a table of functions that run another program's C under their own addresses: the copy, that function's name, the file with its C, the renames, how a call to the copy reads. For the levels' copies of Up Your Arsenal's front end ([frontbin_copies_rac3.py](translator/match/frontbin_copies_rac3.py)) and, with `frontbin_copies_of` (the `hostgen.json` of the disc's first program), for a second executable's copies of the first's functions ([game_copies_rac3.py](translator/match/game_copies_rac3.py)) |
| `same_c` | `{NAME: FUNCTION}`: an address the disc's code calls that is not where FUNCTION starts but whose instructions do what its C does (a nop comes first). NAME runs that C. Not for a store that comes first: a caller may give the address stored to for the source as well |
| `doubles_as_integers` | `{"results": [FUNCTION, ...], "parameters": [FUNCTION, ...]}`: functions that return a double, or take one, which the decompilation declares with `s32` (the EE has a double in one integer register, so that matches). They are declared with `double`, and so is a variable that holds such a result. Up Your Arsenal's multiplayer reads its weapon settings and prints its statistics this way: without it 0.5 was 0 |
| `second_w` | `{FUNCTION: [N, ...]}`: the function's Nth vector sum or difference (from 0: `vec_add_ab` and its likes, `vadd.xyz` and `vsub.xyz` in inline assembly) keeps the w of the second vector. The result has the register of one of the two, and the store writes all four fields; it is the first's unless the disc's code says otherwise (`vadd.xyz $vf1, $vf2, $vf1`), which only `discdiff.py` shows |
| `arguments_left_out` | `{FUNCTION: {CALLEE: [ARGUMENT, ...]}}`: the function's calls of CALLEE pass these arguments, written as C with the function's own names. The decompilation's C can match with fewer, because the value is in the register anyway. The translator would pass the caller's own argument then |
| `set_aside_c` | `{"except": [FILE, ...]}`: the C that the decompilation keeps under `#if 0 /* C version ... */`, beside the inline assembly that matches a function, is read in that assembly's place. The files of `except` keep the assembly |
| `data_copies` | a table of the level functions whose global does not pair between levels: `function`, `address`. The running copy's own address is read (`openrac_data_in_copy`). With two more columns, `level` and `address`, the C names the global in the wrong level, and that place is used |
| `data_copies_by_place` | `true`: a `data_copies` row also applies to a global the C names by another release's address, by the address this release has it at; so do the globals of a function with two places in one level |
| `fallen_results` | `true`: a function with an integer or pointer result whose body ends without a return gives its callers what the EE's `$v0` holds there: the result of the call it ends with, or of the call that its closing `if` tests against zero before the one branch that returns (otherwise the C leaves the result undefined). Up Your Arsenal's certificate readers in the multiplayer (func_L39_004FAA68) return only on an error, and their callers read the length that is left; the report's `results_fallen` lists them |
| `unpassed_registers` | `true`: an argument a call to a K&R function leaves out is the register the caller left there, its own argument in that position, as for a prototyped callee (Calls, above), not 0. Clang refuses such a call, so [clangast.py](translator/csource/clangast.py) fills the missing arguments with `openrac_hostgen_unset()`, which [lower.py](translator/lower/lower.py) drops when this is on and writes as 0 otherwise. Up Your Arsenal's func_003ABB30 calls `func_003AB3F0()` to hand it its own three arguments. A call through a computed address of a K&R type (`void (*)()`) hands on the caller's own arguments the same way (`openrac_guest_call_regs`), since the function reached is known only at run time: the front end's page dispatchers (func_003E73D0 to func_003E7470) call a page's callback `fn()` with the page still in `$a0`, and the pages' updates take it (without it, backing out of LOAD GAME wrote through a host address's low word and crashed) |
| `records_by_address` | `true`: a record of more than eight bytes passed by value goes by its address, as the EE's ABI (EABI) has it, and the function that takes it makes a copy ([program.py](translator/catalogue/program.py) `by_address`) |
| `records_in_registers` | `true`: a record of up to eight bytes passed by value is the 64-bit register that the EE has it in, and one returned by value the register, or the two of up to sixteen bytes ([program.py](translator/catalogue/program.py) `in_registers`). Two units' types for one record differ, and so do the hosts' ABIs; the register does not. Without it such a function has no shared prototype, and it and its callers come from their instructions |
| `executable_extents` | `{"sources": [DIR, ...]}` (the decompilation's C definitions and `INCLUDE_ASM` / `ASM_FUNC` / `LINKER_REMNANT` lines under those directories, each running to the next) and/or `{"report": PATH, "units": PREFIX}` (the sizes of its objdiff progress report): an executable address inside a function so placed starts no function of its own ([retail.py](translator/disc/retail.py) `starts_of`). A name the C only declares there (another program's or another release's address) otherwise cuts the function in two and drops its jump tables' targets past the cut: Up Your Arsenal's pad update, func_003A3B40, kept one of its switch's 79 cases |
| `level_extents` | `true`: the same for the levels, from the catalogue's places and sizes: a level place strictly inside a function the catalogue places there starts nothing for a name the C only declares. Up Your Arsenal's func_L03_0044DC88 declares func_L01_003242C8 (rac2's name for another routine), 0x128 bytes into func_L01_003241A0, whose state switch then kept one of its eleven cases |
| `ps2_float` | functions whose float `+ - * /` (and their compound assignments), comparisons, truth tests and conversions between `int` and `float` are the EE FPU's own, computed in software ([ps2float.h](../runtime/include/openrac/ps2float.h), the model of [ps2_float.h](../common/ps2_float.h)), where the host's arithmetic gives a result the game tells apart: a sum cut to an integer, a comparison one last place decides. The values hold the console's bit patterns, so a divide by zero's `0x7FFFFFFF` is a large number there, not the host's NaN. A name with no C to translate is an index problem. rac1/pal's: FastTweenColor (`func_001FA8A8`) |
| `entries` | `{"func_L06_0024A080": "0x20"}`: functions whose C begins that many bytes into their catalogue place (rac1/pal's HUD gauge draw: the catalogue starts it at four `addiu $sp, $sp, N; nop` pairs the function before left in front of it, its callers pass `func_L06_0024A080 + 0x20`, and its C is the body). `functions.c` registers each place plus the offset too, so a call through that address reaches the C |
| `libraries` | the game's table of library entry points ([port/game/rac1-pal/libraries.tsv](../game/rac1-pal/libraries.tsv)) |
| `library_api` | the shared replacements' table, `../common/libraries.tsv` by default |
| `id`, `title`, `game`, `serial`, `frame_rate`, `entry`, `overlay_hook` | the game's description and its entry, written into `game_info.c` |
| `roots` | where the frontier report starts (the game's `main`, its title and level loops) |

`libraries.tsv` says, for each library function the game calls, whether the
decompilation's C runs as it is (`game`), the port answers it with the
shared replacement of that name (`host`: hostgen binds the address to it in
`libraries.c`, and callers are matched to its signature), the C runs under a
host function of the same name (`wrap`: the C is kept as `<name>__game`), the
C runs unless a mod takes the function (`hook`: the C is kept as `<name>__game`
and hostgen writes `<name>` itself in `hooks.c`), or a host version is still
to be written (`todo`).

A `hook` row is a hook point for mods ([docs/port/MODS.md](../../docs/port/MODS.md),
section 4): its third column is the name mods ask for, the same on every disc
of a game, and two rows may not share one. `hooks.c` holds, for each, a slot
and the function of the row's symbol, which calls the slot when a mod filled
it and the game's C otherwise, and the table the mod loader reads,
`openrac_game_hook_points` (name, symbol, signature such as
`void(i32,f32,f32,f32)`, slot, the game's C). A hook point whose signature has
no such form (a record by value, a double, varargs) stops hostgen with an
error. The name is an alias of the hook point's permanent id
(`sdk/bindings/<game>.json`, which the loader resolves). A symbol with both a
`wrap` row and a `hook` row keeps the port's `<name>`, and the hook is written
as `<name>__hooked` (the mod's replacement or the game's C), which the port's
function calls in place of `<name>__game`. A symbol with a `host` row and a
`hook` row (rac1's effect quad, `FX_DrawWorldQuad`) has the port's own C as its
original: the host C defines `<name>__game`, and hooks.c the `<name>` every
caller reaches. A hook point declared `void` whose
C ends in a call whose result its callers read (`inherit_results` gives it the
callee's result type) keeps `void(...)` for mods, the signature the SDK's
tables give it: its `<name>` returns the result the game's C gave when the
mod calls the original (the table's original is a thunk that keeps it), and
0 when the mod does not.

Two spellings of one address (`FUN_0020c828` and `func_0020C828`) are one
function: a call to a name without C goes to the function with C at the same
place, and so does a call through the address (`functions.c` lists the one
with C). A level function is one named `func_Lnn_...` or `FUN_Lnn_...`.

## Output

| File | |
|---|---|
| `<unit>.c` | each file of the decompilation, written again |
| `game_protos.h` | every function of the program, with the signature calls are matched to |
| `stubs.c` | the functions with no C yet |
| `asm_<n>.c` | the functions with no C, translated from their assembly (when `asm` is on) |
| `functions.c` | every function by code address, per level program (`openrac_game_register_functions`), and, where `OPENRAC_REGS_THUNKS` is on, each one's thunk for a call with the EE's registers |
| `hooks.c` | the hook points mods may take (`hook` rows of `libraries.tsv`) and their table, `openrac_game_hook_points`; empty for a game with none |
| `libraries.c` | the game's library addresses bound to the shared replacements |
| `game_info.c` | the game's description (`openrac_game`), its entry (`openrac_game_run`) and, unless the game has its own, its overlay hook |
| `report.json` `literal_addresses` | each function's literal addresses in the relocated range and what each became (`OPENRAC_DATA(...)`, `OPENRAC_LDATA(...)`, or `kept` in a function of one level, whose addresses are that level's) |
| `report.json` `params_widened` | the parameters made 64-bit because the C only passes them on to 64-bit parameters, which the EE's register carries whole ([program.py](translator/catalogue/program.py) `widen_forwarded`) |
| `report.json` `results_widened` | the functions whose result was made 64-bit because they return a `returns_64` function's result as it is ([program.py](translator/catalogue/program.py) `widen_returns`) |
| `report.json` `places_without_function` | the catalogue's places of functions with C that no `functions.c` entry answers: a call through such an address finds no function. Should be empty |
| `report.json` `without_c_places` | each function with no C or with C from its assembly: where it sits, and the spelling with C its calls go to instead ([no_c.py](translator/checks/no_c.py) reads it) |
| `report.md`, `report.json` | what was translated, what became a stub and why, and **the frontier**: the functions without C that the program reaches from its roots, nearest first. That list is where decompiling moves the port on. |
| `report.json` `call_graph`, `call_site_mismatches` | what each translated function calls or takes the address of, and the direct calls whose site disagrees with the callee's definition (arity, kinds, result): [priority.py](translator/checks/priority.py) ranks the weak functions gameplay reaches from them ([BACKFILL.md](../../docs/port/BACKFILL.md#picking-what-to-backfill-first)) |

Names other than `func_...` get a `game_` prefix in the generated C, so
the game's own `memcpy` or `main` never meets the host's.

### Comparing copies across levels

With `asm.level_variants` enabled, a build that reads the retail level programs adds
`level_variants` to `report.json` and a summary to `report.md`. The check runs after the
explicit splits and resident predicates. It never changes a caller, a signature, a table or a
replacement. Disc-free builds skip the comparison.

Each finding names the shared function, the byte offset from its entry and the operation.
`variants` groups the original copies by value or destination. Each place is the level in
decimal and the caller's entry address in hex. The same address in two levels can refer to
different code. The tags name existing hooks, wrappers, host functions and tables for review.
For example, to inspect the sites where a caller occupies the same address but calls different
functions, run this in the generated directory.

```sh
python3 - <<'PY'
import json
for row in json.load(open("report.json"))["level_variants"]["findings"]:
    for site in row["sites"]:
        if site["kind"] == "same_caller_address":
            print(row["function"], hex(site["offset"]), site["variants"])
PY
```

- Calls and jumps are compared by target identity. A move of the same target between levels
  is expected. Calls covered by a call table or an executable level hook are counted separately.
  A collision at the same caller address remains visible even if a table mentions it.
- Literal values and resident references are reconstructed from the zero register, the game's
  global pointer or a nearby `lui` and a compatible use within six instructions. Values in the
  overlay range commonly move with the level. The report counts these separately. A likely
  branch can annul its delay slot, so an upper half from that slot is not trusted.
- The comparison includes a final `jr ra` delay slot even when the catalogue ends at the
  return. When aliases describe different sizes at one address, the shorter size bounds
  the comparison. Missing code, unknown targets and unresolved operands have separate counts.

A finding identifies a difference to investigate. The runtime may already route a call correctly,
or the source may already read the active level's value. Check the selected implementation and
the behaviour in both levels before adding a split. This scan does not follow arbitrary indirect
calls, perform full control-flow analysis or prove that every level behaves identically.

## Another release of one decompilation (`"release"`)

A decompilation that builds several releases from one C names everything by one release's
addresses (Going Commando's rac2-decomp: v1.01's). The port of another release reads it through a
table of that release's names for them, `"release": {"version": ..., "table": ...}`
([release.py](translator/catalogue/release.py)): `prep.py` writes every file in those names (the address names in code,
strings and comments; a file's short names by its level's program), the catalogues' names are
read in them, the candidates too, and the table is the `"derived"` values as well. Every other
rule then holds as for the primary release. rac2's table follows the release's own build: `placed`
(what its build put in the release) and `gone_in` (the primary's definitions it left out, by file,
which `Release.splice` drops under any spelling). [release_carry.py](translator/match/release_carry.py) writes the
release's configuration and tables from the primary's (port/game/rac2/README.md).

Up Your Arsenal's rac3-decomp names its C by PAL's addresses; rac3-ntsc reads it in NTSC-U's
names the same way. [release_rac3.py](translator/match/release_rac3.py) writes its table from two of rac3-decomp's
own tables, so no build of it is needed: `config/us/map.tsv` (each PAL function's NTSC-U name and
place) and `config/us/names.tsv` (the NTSC-U value of every other name the C uses). PAL definitions
whose code NTSC-U does not have are left out (`"gone"`), NTSC-U's own C in `src/us/` takes their
place, the front end's names that differ from the executable's are its files' own (`"units"`),
and a function's per-caller alias is the function at its place (`"words"`):

    python3 port/trespasser/translator/match/release_rac3.py --game port/game/rac3-ntsc/hostgen.json \
        --source games/rac3/decomp

## Levels that are relocatable modules (`"modules"`)

Size Matters keeps its front end and each level in a file that the game loads into its heap and
relocates (SN's SNR2 format). Each is a whole program, and most of its functions are in the others too,
at other addresses, with their data and callees at other addresses. Its decompilation names functions and
data by the offset in the file, so one name is another thing in each.

[modules.py](translator/catalogue/modules.py) writes the modules' C once for each function, whichever modules have it: 107,988
bodies are 11,660 functions. A function has the name of its place in the first module that has it
(`func_0999B0` is `func_L01_00DE4D30` in level 1, which is loaded at `0x00D4B380`) and a place in each of the
others. What it uses that is somewhere else in each module is an entry of a table with a row for each module
(`OPENRAC_PLACE`, [guest.h](../runtime/include/openrac/guest.h)), so nothing is looked for while the game
runs. A callee that is another function in some of the modules has a name that begins with `varies_`, and is
called through its entry. The disc's module is relocated the same way for the functions with no C; those are
translated for each module by itself.

| `"modules"` | |
|---|---|
| `names` | the folder of the port's two tables: `functions.tsv`, each function's places, a check of the names of its C and where those go that do not go where they are spelled; `data.tsv`, the places of each datum that several modules use |
| `programs` | for each module its `overlay`, the `folder` of its units (`modules/levels/<folder>/<offset>.c`), its `file` on the disc and its `base`, where the game loads it. The first modules give their names to what several have |

The bodies are the rows of the decompilation's `config/levels/bodies.tsv`. A function whose C cannot be read is
listed in `skip` by its unit's name, and one that is to come from its instructions in `from_assembly`, both by its
place in its first module: they count for every module that has it. hostgen stops at a shared function that has no C
otherwise, because its instructions are only one module's. C++ sources are read as C where they are C with a
little C++ ([cxx_c.py](translator/csource/cxx_c.py)); hostgen stops at one that is more than that and is not in `skip`.

A name does not say where its thing is; the bytes do. [module_names.py](translator/match/module_names.py) puts the bodies with the
same code together ([shared_modules.py](translator/catalogue/shared_modules.py)), reads which words of a body use which name from the
decompilation's compiled object, and where those words go in each module from its own relocation records. It
compares every instruction as well, so an object of other code is refused. The same code is not one function where the
modules' C takes other things: a body that only calls another hands on what is in the registers, and its C names it.
Where the C differs in what it returns, it takes one that says something. hostgen needs neither the objects nor the disc to use the
tables, and stops when a source has other names than they were written for. After a new commit of the decompilation,
with the folder of objects that its level gate leaves:

```sh
python3 port/trespasser/translator/match/module_names.py --game port/game/rac5-ntsc/hostgen.trial.json \
    --source <rac5-sm-decomp> --objects <the gate's output folder> --image <the disc image>
```

## Files

| File | |
|---|---|
| [hostgen.py](translator/hostgen.py) | the command: prepare, index every unit, translate every unit, write the program files and the report |
| [prep.py](translator/csource/prep.py) | preparing the sources |
| [clangast.py](translator/csource/clangast.py) | running Clang, fixing what it refuses, following its JSON's locations |
| [ctype.py](translator/csource/ctype.py) | C types as Clang prints them, parsed and printed back for the host |
| [program.py](translator/catalogue/program.py) | what the whole program defines: signatures, addresses, typedefs |
| [lower.py](translator/lower/lower.py) | the translation of one unit |
| [asm.py](translator/disc/asm.py), [asmc.py](translator/mips/asmc.py) | reading the decompilation's assembly, and C from it for the functions with no C |
| [retail.py](translator/disc/retail.py), [test_retail.py](tests/test_retail.py) | the same instructions from the retail program (the disc image, or the executable and level dumps) |
| [links/](translator/links) | what each call and address reaches, read from the disc's code ([LINKS.md](LINKS.md)) |
| [link_proof.py](translator/proof/link_proof.py), [address_proof.py](translator/proof/address_proof.py), [run_proof.py](translator/proof/run_proof.py), [tree_compare.py](translator/proof/tree_compare.py) | the proofs |
| [derived.py](translator/catalogue/derived.py), [test_derived.py](tests/test_derived.py) | the names a decompilation's build derives: which table is read, and the port's copy written again |
| [release.py](translator/catalogue/release.py), [release_rac1.py](translator/match/release_rac1.py), [release_carry.py](translator/match/release_carry.py), [release_rac3.py](translator/match/release_rac3.py), [test_release.py](tests/test_release.py) | another release's names for the primary's (the release view), its port tables carried (rac1, rac2), and rac3-ntsc's table |
| [modules.py](translator/catalogue/modules.py), [shared_modules.py](translator/catalogue/shared_modules.py), [module_names.py](translator/match/module_names.py), [cxx_c.py](translator/csource/cxx_c.py), [test_modules.py](tests/test_modules.py) | levels that are relocatable modules: their C with one name for each thing, the tables of where the names go, and their C++ sources as C |
| [no_c.py](translator/checks/no_c.py), [test_no_c.py](tests/test_no_c.py) | which functions with no C need C: each game's `no_c.tsv` |
| [data_refs.py](translator/links/data_refs.py) | the places the disc's data holds a function's address: each game's `data_refs.tsv`, for data_guard |
| [tests/assembler.py](tests/support/assembler.py) | the tests' small assembler: assembly files written the way the setup writes them |
| [wide_c.py](translator/csource/wide_c.py), [test_wide_c.py](tests/test_wide_c.py) | more players than the game's tables have slots for, in the functions' C: where the edits of `"asm"` `"wide"` (rac3-pal's `mp/wide.json`) go |
| [test_hostgen.py](tests/test_hostgen.py), [tests/harness.c](tests/support/harness.c) | small programs in the console's C, translated, built, run and checked |
| [discdiff.py](translator/proof/discdiff.py), [tests/discdiff.cpp](tests/support/discdiff.cpp), [tests/discdiff_calls.h](tests/support/discdiff_calls.h), [tests/discdiff_guide.h](tests/support/discdiff_guide.h), [tests/discdiff_wide.h](tests/support/discdiff_wide.h) | hand C against the disc's own instructions, for `hand/checks.tsv` ([above](#checking-hand-c-against-the-disc)) |
| [release_hand.py](translator/match/release_hand.py), [rac3_hand_pairs.py](translator/match/rac3_hand_pairs.py), [test_rac3_hand_pairs.py](tests/test_rac3_hand_pairs.py) | the primary release's hand C read in another release's names (`hand_shared`); rac3's names, paired from both discs |
| [game_copies_rac3.py](translator/match/game_copies_rac3.py), [test_game_copies_rac3.py](tests/test_game_copies_rac3.py) | Up Your Arsenal's multiplayer functions that run the main game's C: `mp/game_copies.tsv` |
| [priority.py](translator/checks/priority.py), [test_priority.py](tests/test_priority.py) | what to backfill first: the weak functions each level program reaches, ranked |
