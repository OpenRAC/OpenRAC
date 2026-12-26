# openrac-rac3-ntsc: Up Your Arsenal, NTSC-U

Up Your Arsenal's NTSC-U disc (`SCUS_973.53`): rac3-pal's program at this disc's addresses, read
through the NTSC-U view of [games/rac3](../../../games/rac3/decomp) (`src/` and `src/us/`), as Going
Commando's PAL and USA v2.00 are rac2-ntsc's ([rac2: carried releases](../rac2/README.md#carried-releases)).
PAL is the primary release. The port's tables and host C use PAL address keys.
For rac3-decomp revisions with readable multiplayer identifiers, hostgen reads the
[PAL address view](../../trespasser/README.md#preparing-the-sources) before applying
the NTSC-U names. The same keys work with older checkouts.

**Runs as far as PAL does**: the boot screens (the legal notice, the credit screen), the main
menu with its labels, frames and background picture, and a level: Veldin loads and is drawn
natively from the disc's level data, Ratchet in his armour, as on PAL. The levels' functions are
rac3-decomp's C: src/levels through the release view (release_rac3.py names them as
`config/us/map.tsv` does and gives each level's globals their NTSC-U values from
`config/us/levels/names.tsv`) and NTSC-U's own src/us/levels. Neither program takes a function from the
disc: each that runs has C, and what nothing runs is a stub that logs a call (`tables/never_run.tsv` and
`mp/never_run.tsv`, which say why).

```sh
python3 tools/build_port.py rac3-ntsc --disc <your NTSC-U disc image>
# a data folder set up by python3 tools/extractor.py <image> --game rac3 -e --proj-path <data>:
# iso_data/rac3/ with the disc's files, sectors.tsv and programs/ (the two programs, unpacked)
SDL_AUDIODRIVER=dummy port/build/release/openrac-rac3-ntsc --data <data> --window --skip-movies
```

The launcher builds and plays it from a player's NTSC-U disc as it does PAL's (launcher/actions.json,
`rac3/ntsc`).

Installers and the Android APK carry the whole game.
hostgen stops when the C of either program reaches a function that has none
(`checks/assembly_allow.tsv`, `mp/checks/assembly_allow.tsv`). The interfaces (`asm_interface.json`,
`mp/asm_interface.json`) keep the parameters the disc gives functions with C; they are written with the
NTSC-U disc, by the same commands as PAL's.

After editing assembly signatures, regenerate the affected interface even
when the C prototypes have stayed the same. The fingerprint includes the
assembly settings. Check the multiplayer map signatures with
`python3 port/game/rac3-pal/mp/maps.py --references-only --check` before
regenerating the carried tables.

For an offline menu check of a packaged copy, run the following from the
checkout with a disposable data folder. Add `--mods <test-stack>` for Play with your edits.

```sh
python3 port/tools/game_checks/rac3/menus.py --version ntsc --exe <program> \
    --data <test-data> --levels <levels> \
    --only new-game-no,multiplayer --jobs 1 --out <fresh-output>
```

## One tree for both discs

Nothing of PAL's port is copied here. The NTSC-U program is built from:

- **the shared host C**, rac3-pal's [`host/`](../rac3-pal/host) (hostgen.json `host_shared`), each
  file written once in PAL's names and compiled again for NTSC-U with them renamed
  (`host/rac3_names.tsv`, trespasser/translator/match/release_host.py) and with this folder's
  [`host/rac3_version.h`](host/rac3_version.h) first on the include path. An address of the game's
  memory the shared C reads is written `RAC3_ADDR(0x...u)`, PAL's value; NTSC-U's is in
  `host/rac3_addresses.h`. A fix written in rac3-pal's host C holds for both discs;
- **the profile**, rac3-pal's [`profile.cpp`](../rac3-pal/profile.cpp), which holds both discs'
  tables (`kPal`, `kUs`) and picks them by the program's id (`openrac_game_rac3_profile`);
- **the hand C**, rac3-pal's [`hand/`](../rac3-pal/hand) (hostgen.json `hand_shared`), for the
  routines NTSC-U's disc has word for word: hostgen reads each file with its names and addresses
  written as NTSC-U's (`hand/names.tsv`). PAL's overrides of one line are written out in NTSC-U's names.
  The functions PAL runs as C since its check against its own disc (`hand/c_checks.tsv`) are checked
  against NTSC-U's too; `hand/todo.tsv` lists what NTSC-U still takes from its disc;
- **the tables**, carried from rac3-pal's by
  [`release_carry_rac3.py`](../../trespasser/translator/match/release_carry_rac3.py), never written by hand.

| File | |
|---|---|
| `release/release.json` | **by hand**: this disc's own hostgen.json keys (title, serial, 60 Hz, `src/us`, the retail image), the function pairs rac3-decomp's map does not make yet, the addresses no global names and the globals `config/us/names.tsv` places for the other program only (`globals`, `front_globals`; `level_globals`, `unit_globals`: a level's or one file's datum it has no row for; `unit_functions`: the function one file's calls mean where the map crosses two of the same code), each with its evidence; NTSC-U's own C where PAL has none to carry (`overrides`; `own_units` for a function no file of the decompilation has), of one line or a file in `hand/` |
| `release/release_names.json` | each PAL name and NTSC-U's (release_rac3.py, from rac3-decomp's `config/us/map.tsv` and `config/us/names.tsv`) |
| `release/release_carry.json` | what the carried tables rest on besides the same code: host replacements and wraps of a function NTSC-U has other code for, rows left out, addresses not found |
| `hostgen.json`, `libraries.tsv` | rac3-pal's, in NTSC-U's names |
| `host/rac3_names.tsv`, `host/rac3_addresses.h` | the shared host C's function names and addresses, NTSC-U's |
| `host/rac3_version.h` | the shared host C's switch to NTSC-U (by hand) |
| `checks/result_allow.tsv` | rac3-pal's, in NTSC-U's names |
| `hand/hand.tsv`, `overrides.tsv`, `checks.tsv`, `c_checks.tsv` | rac3-pal's rows of the routines NTSC-U has too, in NTSC-U's names; how many instructions a check runs where NTSC-U's code is not as long is by hand, in release.json's `c_checks_ran`, with the seed file and the numbers in it that are other ones here |
| `hand/names.tsv` | what each file of rac3-pal's hand C names, where NTSC-U has it elsewhere, and the addresses in the seed file of a check of `c_checks.tsv` |
| `hand/units.tsv` | rac3-pal's C for functions the decompilation has no file for, in NTSC-U's names |
| `hand/todo.tsv` | what NTSC-U's main game still takes from the disc, and why (by hand): nothing now |
| `release/hand_pairs.json` | where those names and addresses are on NTSC-U's disc, each with its evidence: the same instruction of the same code forms it on both discs ([`rac3_hand_pairs.py`](../../trespasser/translator/match/rac3_hand_pairs.py), which reads both discs) |
| `tables/call_copies.tsv` | calls that go to the running level's own copy of a function (call_copies_rac3.py), from NTSC-U's level programs |
| `tables/never_run.tsv` | the functions without C that nothing the program runs reaches ([`never_run.py`](../../trespasser/translator/checks/never_run.py)), from NTSC-U's disc: hostgen leaves them stubs that log a call |
| `tables/frontbin_copies.tsv` | the levels' copies of front-end functions that run the front end's C ([`frontbin_copies_rac3.py`](../../trespasser/translator/match/frontbin_copies_rac3.py)), from NTSC-U's level programs |
| `mp/` | the same files for the multiplayer program, carried from `rac3-pal/mp`; `mp/release_names.json` is its `release_names.json`, and release.json's `mp_twins` and `release/mp_pairs.json` its pairs |
| `mp/game_copies.tsv` | the multiplayer levels' functions with the same code as one of the main game's that has C, whose C they run ([`game_copies_rac3.py`](../../trespasser/translator/match/game_copies_rac3.py)), from NTSC-U's programs |
| `release/release.json` `level_addresses` | a level's own globals the shared C writes as `RAC3_LADDR(level, 0x...u)`, from the same instruction of the same code ([`rac3_level_pairs.py`](../../trespasser/translator/match/rac3_level_pairs.py), which reads both discs' level dumps) |

After a change to rac3-pal's hostgen.json, libraries.tsv or the addresses its host C wraps, or a
sync of `games/rac3/decomp`, write them again (the second needs both discs' level dumps in the
decompilation's `baserom/`, for a new `RAC3_LADDR`; the third writes `tables/call_copies.tsv` from
NTSC-U's level dumps, `baserom/us/levels`, and leaves it as it is without them):

```sh
python3 port/trespasser/translator/match/release_rac3.py --game port/game/rac3-ntsc/hostgen.json --source games/rac3/decomp
python3 port/trespasser/translator/match/rac3_level_pairs.py --source games/rac3/decomp --write
python3 port/trespasser/translator/match/release_carry_rac3.py --source games/rac3/decomp
```

After a change to rac3-pal's hand C (a row, or a name one of its files did not have), pair it on both
discs, carry it, and check the routines on NTSC-U's own disc. A file with a name that has no pair is
not carried: NTSC-U takes its routines from the disc, and `release_carry.json` says which name. A
routine whose code is not the same on NTSC-U but whose C does the same there (PAL's 60 Hz patch
undoes the difference) is given by hand, in release.json's `hand_same`. Where NTSC-U has a C of its own
(`src/us`), PAL's override is not carried: it is there for PAL's 60 Hz numbers, or for what PAL's C
leaves out. release.json's `hand_over` names the ones that stand for NTSC-U's C too, whose file is
then skipped.

Six functions of PAL's `hand/c_checks.tsv` have no row here: their C is right, but the check's random
arguments do not suit NTSC-U's code. func_L39_00569248 takes a pointer the console rounds down to 16
bytes; func_L39_004B4110 and func_L39_004D3478 loop a random number of times, past the check's limit;
func_L39_004B7548, func_L39_004B7A20 and func_L39_004D6288 call functions with registers left over
from before, which those do not read and the C leaves out.

```sh
python3 port/trespasser/translator/match/rac3_hand_pairs.py --baserom <rac3-decomp>/baserom
python3 port/trespasser/translator/match/release_carry_rac3.py --source games/rac3/decomp
python3 port/trespasser/translator/proof/discdiff.py --baserom <rac3-decomp>/baserom --game port/game/rac3-ntsc
python3 port/trespasser/translator/proof/discdiff.py --baserom <rac3-decomp>/baserom --game port/game/rac3-ntsc \
    --gen <hostgen out, made with the disc>
```

After a sync of `games/rac3/decomp`, write the level copies' table again. It reads the front end's C in
NTSC-U's names, so it needs the prepared copy (`prep/`) of a hostgen run for NTSC-U:

```sh
python3 port/trespasser/translator/match/frontbin_copies_rac3.py --source games/rac3/decomp \
    --baserom <rac3-decomp>/baserom --game port/game/rac3-ntsc/hostgen.json \
    --prep <hostgen out>/prep --out port/game/rac3-ntsc/tables/frontbin_copies.tsv
```

`release_carry_rac3.py` names every literal address of rac3-pal's host C that NTSC-U has
elsewhere and that is not wrapped yet: wrap it. `parity.py rac3` (run by the build) checks that the
two programs bind the same functions the same way (`port/game/rac3/parity.tsv` for the known
exceptions).

## What differs from PAL

- **60 ticks a second**: NTSC-U counts in sixtieths (its settings word 0x00143950 stays 0, the
  branch PAL never takes). The boot screens last the same seconds: the legal notice 180 ticks
  (PAL 150), the credit screen 180 (PAL 150); the main menu shows at tick 389 (PAL 330).
- **The resident core** (below 0x001D5680) is at PAL's addresses with PAL's code, but for 46 moved
  functions and a few libraries; `.lit` starts at 0x001D5680 on both discs, `$gp` is 0x001DC8B0 on
  both, and the loader carries the game at the same file offset (0x7080).
- **From `.bss` up everything moved**: the boot program's `.text` starts at 0x00381180 (PAL
  0x00381080), its data 0x80 later (`D_001DA050` is NTSC-U's `D_001DA0D0`); frontbin's `.text` at
  0x0037D100 (PAL 0x00381080). The front end's entry is 0x00381280 (PAL 0x00381250).
- **Code of its own**: 203 functions of the executable and frontbin have other code on NTSC-U
  (map.tsv `differs`), and 745 more are assembly on both discs. Three of the port's wraps sit on
  such functions (release_carry.json): the front end's start-up (0x003982E0, PAL 0x003983C8), the
  Options rows' texts (0x003B6220, PAL 0x003B63D0) and DrawWidgetSprite (0x003AA630, PAL
  0x003AA780).
- **Functions rac3-decomp's NTSC-U map does not pair**: the Widget3D classes' 8-byte type-id
  getters, which NTSC-U's function list counts into the remnant before them (0x003F0140 holds
  0x003F0168's `jr ra; li v0, 2`). Without them the main menu's labels were never set (the setter
  is looked up by that type id): paired by hand in release.json.

- **Level programs** include two split-screen maps missing from the current PAL catalogue
  (54 and 55, builds of 44 and 45). Both discs contain them. Veldin's globals sit 0x80 higher (its `.lit` is
  0x40 longer); the multiplayer levels' `$gp` is 0x00248140 (PAL 0x00247FC0). Of Veldin's
  functions whose catalogue rows start there, 2,161 are PAL's C (`match`), 1,251 assembly on both
  discs and 781 other code on NTSC-U (`differs`).
- **The editor's export** reads Ratchet's looks, wrench, items and ship where PAL's does (the
  same table of contents): extractor/wads.py.

## Multiplayer maps on the two discs

With at least two local players, `func_L39_006C4448` (NTSC-U `006C1930`) adds ten to maps
40 through 45. The level number reaches `func_00194F58` and selects its own WAD header.
The NTSC-U program carries the wrappers and both entry points for all 16 maps. The PAL
program currently ends at 53. With `OPENRAC_RAC3_NET_LOG=1`, `mp overlay` records the
requested and selected levels, client, entry, registration and 50 Hz flag before dispatch.

| Split-screen program | PAL header sector | PAL entry | NTSC-U entry |
|---|---:|---|---|
| 54 Metropolis | 1515 | `00448E48` | `00448208` |
| 55 Blackwater City | 1525 | `00446648` | `00445988` |

In rac3-decomp at `c022e47`, `tools/levels.py` reads 1 MiB starting at sector 1001. The
last sector it reads is 1512. Read the headers by sector and enable both names for PAL
before rebuilding the PAL catalogue. The split-screen programs have larger BSS sections
and code linked 0x11000 above the corresponding 44 and 45 programs. Aliasing their IDs
would dispatch to the wrong addresses. Extending PAL needs those catalogue places in
`mp/maps.py` and `mp/fixes.py`, new timing and wide-room coverage, and a carry that skips
the extra `MP_OWN_MAPS` copies when PAL already supplies them.

### Initial moby indices

The class loader `func_L39_005A4290` (NTSC-U `005A2628`) walks the core index in file
order, using count +0x18 and offset +0x1C. Each 0x20-byte entry goes through
`func_00399D68` (`00394F78`), which assigns separate indices to classes with and without
data. The instance loader `func_L39_005A12B8` (`0059F650`) walks gameplay section 0x4C,
maps skipped records to -1 and packs the rest into consecutive 0x100-byte slots.
`func_003C25D8` (`003BD0D8`) resolves the class and puts the slot index in the high half
of +0xAC. The loader sets the UID at +0xB2 and resolves references through the index table.
The port translates all four routines on each map. The PAL speed conversion edits gameplay
settings in section 0x60 without changing the record order.

The two retail images yield the same class sequence and identical instance, group,
reference and PVar directory sections on maps 40 through 55, including each split-screen
pair. All 2,500 records per disc across these maps pass the loader's filters.
This matters because `func_L40_0053F7F0` chooses an owner by index modulo client count
with a fallback for missing clients, and `func_L40_0053F570` resolves a received index
as base + (index << 8). An index of -1 asks for a new moby. Check client membership and
subsequent creates and destroys separately in a running match.

Run the disc comparison with the images in the decompilation's `baserom/` directory,
or set `OPENRAC_RAC3_PAL_RETAIL_IMAGE` and `OPENRAC_RAC3_NTSC_RETAIL_IMAGE`.

```sh
python3 -m unittest discover -s port/trespasser/tests -p test_rac3_mp_discs.py
```

## What is left

- The pause and in-level menus, the HUD and the other levels on NTSC-U (menus.py's walk passes on
  NTSC-U: `--version ntsc`, the boot screens, card notices, Load Game, New Game with and without a
  save, Options with its PROGRESSIVE SCAN row, Adjust Screen and its three languages; New Game
  reaches Veldin through the loading screen).
- `asm.signature_check` is off for NTSC-U (release.json says why): its levels are translated from
  the disc, and rac3-pal's signatures cover PAL's names only (1,994 findings in 706 functions).
