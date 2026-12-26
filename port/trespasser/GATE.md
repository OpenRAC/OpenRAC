# What is measured, and what is not

The aim: no wrong call, address or argument in the generated C, and nothing worse than before.
"Before" is the old `port/tools/hostgen` at the commit where this work started.

## Results

| Row | Result |
|---|---|
| Calls | Every call of every copy is the disc's, or is in `differences.tsv` with its reason. ctest `<id>_link_proof`, no disc needed |
| Addresses | 0 wrong in all versions, after the rows of `addresses.tsv` (`address_proof.py`, needs the disc) |
| Arguments | 0 left-out arguments that the disc's code sets, but for the five at the end of this page (`argument_proof.py`, needs the disc) |
| Prototypes | 0 calls that pass an argument of another kind (ctest `<id>_call_abi`) |
| Behaviour | The run proof below |
| Repeatable | `rac1-jp` written with one job and with two, and with two hash seeds: the same bytes (1,658 files) |
| Same game | The old and the new build played the regress routes of `rac1-ntsc` (19 levels) and the tour of `rac2-ntsc` (26 levels), compared at each tick. `rac1-ntsc`: all the same. `rac2-ntsc`: 24 the same, and levels 22 and 23 differ by one fix: the camera on ball-shaped planets. The old build with only that fix plays all 26 the same. `rac3-pal` (27 levels): 26 the same, and level 11 differs by one fix: the mobys of class 7020 called a wrong function |
| Game speed | The same: 0.99 to 1.06 of the old build in five levels, which is the noise of the runs |
| Tables in git | `links.tsv` 17 MB for the 11 programs, 4.9 MB packed. The older tables stay, because the parts below still read them |

## Time

One translation without a disc, 4 cores, seconds.

| Program | Before | Now | Times faster |
|---|---|---|---|
| `rac1-ntsc` | 106 | 53 | 2.0 |
| `rac1-pal` | 111 | 58 | 1.9 |
| `rac1-pal1` | 124 | 59 | 2.1 |
| `rac1-jp` | 84 | 59 | 1.4 |
| `rac2-ntsc` | 343 | 93 | 3.7 |
| `rac2-ntsc2` | 230 | 104 | 2.2 |
| `rac2-pal` | 378 | 122 | 3.1 |
| `rac3-pal` | 437 | 146 | 3.0 |
| `rac3-pal/mp` | 244 | 117 | 2.1 |
| `rac3-ntsc` | 572 | 228 | 2.5 |
| `rac3-ntsc/mp` | 716 | 192 | 3.7 |
| All | 3344 | 1229 | 2.7 |

## Run proof

`run_proof.py` runs each function next to the disc's code, on memory and arguments that it makes up.
Translated with `--ps2-floats`.

| Program | Functions | Same | Same in part | Not run | Different |
|---|---|---|---|---|---|
| `rac1-ntsc` | 4,284 | 1,813 | 1,871 | 537 | 63 |
| `rac1-pal` | 4,354 | 1,865 | 1,892 | 543 | 54 |
| `rac1-pal1` | 4,346 | 1,838 | 1,897 | 547 | 64 |
| `rac1-jp` | 4,354 | 1,845 | 1,904 | 547 | 58 |
| `rac2-ntsc` | 8,078 | 4,028 | 3,152 | 800 | 98 |
| `rac2-ntsc2` | 8,117 | 4,066 | 3,155 | 794 | 102 |
| `rac2-pal` | 8,159 | 4,002 | 3,274 | 770 | 113 |
| `rac3-pal` | 12,876 | 6,543 | 4,653 | 1,520 | 160 |
| `rac3-ntsc` | 12,817 | 6,555 | 4,591 | 1,491 | 180 |
| `rac3-pal/mp` | 9,263 | 4,682 | 3,066 | 1,103 | 412 |
| `rac3-ntsc/mp` | 9,244 | 4,859 | 3,168 | 1,003 | 214 |

"In part": the run did not reach every instruction. "Different" was read by kind: made-up pointers,
unset registers, the last bit of a divide or a root. It is not a list of bugs, but no person read
every row to its end. 127 of the PAL multiplayer's call the port's own C, which the proof does not have.
Functions that take or return a 128-bit value are left out (at most three in a program).

### Does it find a planted fault?

`planted.py` puts one fault in each of 60 functions of `rac1-pal1`, one kind at a time.

| Fault | Found | Not on the path of the run | Missed |
|---|---|---|---|
| wrong function called | 59 | 1 | 0 |
| address | 45 | 8 | 7 |
| number | 35 | 14 | 11 |
| argument | 41 | 14 | 4 |
| condition | 25 | 32 | 2 |
| loop limit | 19 | 31 | 9 |
| store | 24 | 20 | 15 |
| width of a load or store | 17 | 26 | 16 |
| float number | 17 | 32 | 10 |
| sign | 6 | 38 | 15 |

The goal was 95 % of each kind. Only wrong calls reach it. Wrong calls, addresses and arguments
also have a proof of their own, which reads every one of them.

## Not done

| | Why |
|---|---|
| `stub_calls` for rac3 | Its decompilation has about 1,400 calls to functions that have no C yet |
| Removing the search at run time | Mods, functions without a place of their own, and calls that the map has no answer for still use it |
| One match engine for the regions, `sync` | The release tables (`match/release*.py`) still pair the versions. The proofs check their result |
| A cache for each generated file | Reading in batches gave the speed. After one edit the whole program is translated |
| `guest.cpp` in smaller files | No gain, and it would break the open branches that touch it |
| Regress routes for `rac2-ntsc2`, `rac2-pal`, `rac3-ntsc` and multiplayer | Need full discs of those versions and a run by hand to set each route |
| Windows and macOS | Not run here. CI builds them |
| Rounding of constants in release builds | The link-time optimizer works out a constant such as `1.0f / 12` rounded to nearest, and the game rounds toward zero. So the last bit can differ from a build without it. Old builds do the same |

## Left-out arguments that stay

The C leaves these out, and hostgen gives another value than the disc's code. None of them matters.

| Program | Call | Why it is harmless |
|---|---|---|
| rac3 | `func_00389750` to `func_003A06E8` | The called function writes the register before it reads it |
| rac3 multiplayer | `func_00120F70` to `func_0011E1B0`, two calls | The called function writes over every bit of the register |
| rac3 multiplayer | `func_0027E240` and `func_00292FF0` to `func_0028B9A8` | The called function never reads the register |

The names are PAL's. The USA version has the same calls.
