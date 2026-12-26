# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 the OpenRAC contributors
"""What the whole program defines: every function, its signature, its address.

A call is translated against the callee's definition, not against what the
calling file declared (the decompilation's files often declare a callee
differently from its definition: other argument types, another order of
float and integer arguments, fewer arguments). So every unit is read once
first, to know each definition (index_unit), before any is translated.

Not run on its own: hostgen.py and its other modules import it.
"""

from __future__ import annotations

import json
import re
from dataclasses import dataclass, field, replace
from pathlib import Path

from translator.csource import ctype
from translator.catalogue.derived import DERIVED_NAME

# How a game's decompilation names code and data by address, as regular
# expressions with an `addr` group (hexadecimal) and, for code in a level's
# program, an `overlay` group (decimal). These are rac1/pal's (func_00123456,
# func_L05_00123456, D_00123456, with an optional _suffix for a variant); a
# game's hostgen.json gives its own under "names".
DEFAULT_CODE_NAMES = [r"^func_(?:L(?P<overlay>\d\d)_)?(?P<addr>[0-9A-Fa-f]{6,8})(?:_\w*)?$"]
DEFAULT_DATA_NAMES = [r"^(?:D|func)_(?:L(?P<overlay>\d\d)_)?(?P<addr>[0-9A-Fa-f]{6,8})(?:_\w*)?$"]

ASM_MARK = "openrac_asm_"

# A data symbol given as an asm label with a constant offset (`D_L16_0017C218+12`).
_SYMBOL_OFFSET = re.compile(r"^\s*([A-Za-z_]\w*)\s*([+-])\s*(0[xX][0-9A-Fa-f]+|\d+)\s*$")
# The suffix of a global's $gp view (common.h's SDATA): the same global under another label.
_GP_VIEW = "__gp"
# A $gp slot's name (rac3-decomp's D_001E1B48_sda): its address under another program's $gp.
SDA_VIEW = re.compile(r"D_([0-9A-Fa-f]{8})_sda")

# Helpers whose bodies are the decompilation's inline assembly
# (include/common.h): the runtime has host versions (guest.h).
BUILTINS = {
    "qcopy": "openrac_qcopy",
    "qcopy_nc": "openrac_qcopy",
    "qzero": "openrac_qzero",
    "qzero_nc": "openrac_qzero",
}


# hostgen.json "prefix": what every C name of the program starts with, for a second executable of
# one disc built into the same port beside the first (Up Your Arsenal's multiplayer, I5BOOTN.ELF,
# whose functions sit at the boot program's addresses): "mp_" gives mp_func_00192D18. Set once,
# before anything is named (set_name_prefix), in each worker too.
NAME_PREFIX = ""


def set_name_prefix(prefix: str) -> None:
    """Set the prefix the generated C's names take (none by default)."""
    global NAME_PREFIX
    NAME_PREFIX = prefix or ""


def cname(symbol: str) -> str:
    """The host C name of a game function. Names the game shares with the C
    library or the host's own program (memcpy, sprintf, main, _start) get a
    prefix; func_ names stay as they are (after hostgen.json's "prefix", if any).
    A C++ symbol's "$" and "." (`_GLOBAL_$I$CORE_camera.cppyGcaaa`) become "_"."""
    symbol = re.sub(r"[^0-9A-Za-z_]", "_", symbol)
    if symbol.startswith("func_"):
        return NAME_PREFIX + symbol
    return f"{NAME_PREFIX}game_{symbol}"


VA_LIST_NAMES = ("va_list", "__builtin_va_list", "__gnuc_va_list")


# A level's C file (src/levels/shared/L01_0041BFE8.c, src/levels/39_multiplayer_menu/..., and rac3
# NTSC-U's own files of one function: src/us/levels/func_L16_004AB458.c, func_U_L07_003AE498.c).
UNIT_LEVEL = re.compile(r"(?:^|/)(?:L|levels/|us/levels/func_(?:U_)?L)(\d\d)_")
_LEVEL_NAME = re.compile(r"(?:func|FUN)_L(\d\d)_")


@dataclass
class Signature:
    """A function's type: its return, parameters, and whether it is variadic and prototyped."""
    ret: ctype.Type
    params: tuple
    variadic: bool = False
    prototyped: bool = True

    @staticmethod
    def of(t: ctype.Type) -> "Signature":
        if not isinstance(t, ctype.Func):
            raise ctype.TypeError_(f"not a function type: {t}")
        return Signature(t.ret, tuple(t.params), t.variadic, t.prototyped)


@dataclass
class Function:
    """One function of the program: its symbol, signature, where it is defined and what hostgen knows
    of it."""
    symbol: str                 # the linker name (asm label if any)
    sig: Signature
    unit: str | None = None     # where it is defined; None: not defined in C
    static: bool = False
    asm: bool = False           # still assembly in the decompilation
    declared: list = field(default_factory=list)  # signatures seen in declarations
    tail: str | None = None     # a definition returning nothing that ends in a call: the function called
    inherits: bool = False      # its result is that call's (inherit_results): sig.ret is the callee's
    # parameter index -> the (callee, integer argument number) its value is only ever passed on to, unchanged
    # (forwarded_params); widen_forwarded makes such a parameter 64-bit where every one of them takes 64 bits
    forwards: dict = field(default_factory=dict)
    # parameters its callers' declarations pass past the ones its definition names (params_from_declarations):
    # registers the definition leaves untouched and passes on, appended to sig.params and to the definition
    extra: tuple = ()
    widened: dict = field(default_factory=dict)  # parameter index -> the 64-bit type it was given
    # the functions whose result a `return` statement hands back as it is (returned_calls); widen_returns makes a
    # 32-bit result 64-bit where one of them is "returns_64"
    returns: tuple = ()
    wide_result: bool = False   # its result was made 64-bit so (widen_returns): sig.ret is the 64-bit type
    # a variadic definition whose C reaches its variable arguments through __builtin_next_arg (uses_arg_area):
    # the EE's save area of argument doublewords, which its callers fill on the host (lower.py)
    arg_area: bool = False
    calls: tuple = ()           # the functions its definition calls by name (direct_calls)
    helper_calls: tuple = ()    # those that only its unit's static helpers call for it (calls_with_helpers)
    # the names its definition uses that only the decompilation's build values (derived.DERIVED_NAME: a matched
    # function's `ref_L00_003ABEC0_00`), called, taken or read, its unit's static helpers' included (derived_uses)
    derived: tuple = ()
    # the VU0 instructions of its inline assembly, its unit's static helpers' included (vu0_assembly), which lower.py
    # writes as C where vu0asm.py can: explicit-register statements such as divide_vector_xyz's `lqc2 $vf1, 0(%1)`
    vu0_asm: tuple = ()
    # the unit's static helpers it calls whose inline assembly runs VU0 instructions (vu0_helpers)
    vu0_via: tuple = ()
    # the parameters that are records its callers pass by address (records_by_address): sig has them as pointers
    by_address: frozenset = frozenset()
    # the ones that are records in a register (records_in_registers), RESULT for its result: sig has the register, a
    # 64-bit number
    in_register: frozenset = frozenset()


# The primary's C under the release's name for a place (release.py: FUN_<place>, F<hash>_FUN_<place>).
_TWIN = re.compile(r"^(?:F[0-9a-f]+_)?FUN_")


@dataclass
class Program:
    """The whole game program as hostgen sees it: its functions, places, sizes and types."""
    functions: dict[str, Function] = field(default_factory=dict)
    statics: dict[tuple[str, str], Function] = field(default_factory=dict)
    places: dict[str, list[tuple[int, int]]] = field(default_factory=dict)  # symbol -> (overlay, addr)
    sizes: dict[str, int] = field(default_factory=dict)  # catalogued symbol -> bytes
    # Relocatable modules (hostgen.json "modules", modules.py): what the functions that several of them have look up in
    # the one that is loaded, name -> {overlay: address}, in the order of the table that functions.c has of it.
    looked_up: dict[str, dict[int, int]] = field(default_factory=dict)
    modules: list = field(default_factory=list)  # [overlay, where the game loads it] of each module
    # Executable copies of level functions (release catalogue boot: places): symbol -> [address].
    boot_places: dict[str, list[int]] = field(default_factory=dict)
    # The units of hostgen.json "frontbin_copies": a copy with C of the decompilation's too runs the port's own.
    copy_units: set[str] = field(default_factory=set)
    splits: dict[str, list] = field(default_factory=dict)  # symbol -> places split off to variants
    # hostgen.json "folded_wrappers": wrappers whose level copies call different functions; translated
    # from assembly, their calls go where the running copy's jal goes (asmc.py)
    folded_wrappers: set = field(default_factory=set)
    split_parent: dict[str, str] = field(default_factory=dict)  # a variant -> the symbol it was split from
    split_twin: dict[str, str] = field(default_factory=dict)  # an executable function -> the variant at its level copies
    # A map's copy with a name of its own, or an entry past a function's first instructions -> the function whose C it
    # runs (hostgen.json "level_copies" "run_c", "same_c").
    copy_of: dict[str, str] = field(default_factory=dict)
    symbols: dict[str, int] = field(default_factory=dict)  # other named globals -> address
    typedefs: dict[str, set] = field(default_factory=dict)  # name -> desugared type strings
    host: set = field(default_factory=set)  # functions the port writes by hand (port/game/<game>/)
    # Another release's view of the primary's C: at one address, the release's own C answers before
    # the primary's C under the release's name for that place (FUN_..., an F<hash>_FUN_...).
    release_view: bool = False
    # An address view restores symbol keys but keeps the source's local type names.
    # The part built later from the disc needs the same spellings as the port.
    address_view: bool = False
    own_level_first: bool = False  # hostgen.json "own_level_first": a level's own function first at its address
    caller_aliases: bool = False  # hostgen.json "caller_aliases": per-caller declarations of wrapped functions are them
    from_assembly: set = field(default_factory=set)  # C left out for C from the instructions (hostgen.json "from_assembly")
    vu_flush: bool = False  # hostgen.json asm.vu_flush, for VU0 inline assembly written as C (vu0asm.py)
    wrap: set = field(default_factory=set)  # translated as <name>__game, called by a host <name>
    wrap_host: set = field(default_factory=set)  # with a `wrap` row: a hook point among them is <name>__hooked
    hook: dict = field(default_factory=dict)  # hook points (in wrap too): symbol -> its name for mods
    aliases: dict = field(default_factory=dict)  # (unit, name) -> symbol, from labels Clang refused
    # Functions a global's initializer names (a menu page's callbacks): symbol -> {"<global> (<unit>)"}.
    # The game reaches them through its data, which no function's calls show (data_references).
    data_refs: dict = field(default_factory=dict)
    # hostgen.json "place_kinds_as_levels": another program's name the catalogue gives the levels'
    # copies -> the levels' own name for them, which a level's unit means by it (read_places).
    kind_renames: dict = field(default_factory=dict)
    # hostgen.json "place_levels": the levels whose programs this executable loads, or None for every
    # level the catalogue has (keep_place_levels).
    place_levels: frozenset | None = None
    by_place: dict = field(default_factory=dict)  # (overlay, address) -> the symbol defined there
    level_names: dict = field(default_factory=dict)  # a level's build's name -> (overlay, address)
    splits_keep_names: bool = False  # hostgen.json: a level's name of a split place is the variant
    level_data: dict = field(default_factory=dict)  # level -> {data name in its files: address there}
    release_places: bool = False  # the places are a release's own ("places_in_release"): lower.py, _file_level
    small_copies_own_data: int = 0  # hostgen.json: level functions up to this many bytes
    level_hooks_by_registers: bool = False  # hostgen.json: call level hooks with the EE argument registers
    # hostgen.json "variadic_thunks": a variadic function called through its code address goes by
    # its thunk on every platform, not only where OPENRAC_REGS_THUNKS is on (functions.c)
    variadic_thunks: bool = False
    bare_names_in_level_0: bool = False  # hostgen.json: a C name with no level may be level 0's code
    # hostgen.json "formed_as": a name to the address its code really forms, for an address no
    # instruction forms itself (the program's end, formed only rounded up). Relocated by that one.
    formed_as: dict[str, int] = field(default_factory=dict)
    # hostgen.json "global_views": a datum's name with a word after its number (D_001A7390_sda) is
    # that datum's (lower.py GLOBAL_VIEW). Only Going Commando sets it.
    global_views: bool = False
    # --literals-apart: the functions whose numbers discdiff.py --search tries (lower.py).
    literals_apart: set = field(default_factory=set)
    # hostgen.json "ps2_float_helpers": the static helpers a "ps2_float" function reaches compute as the EE too.
    ps2_float_helpers: bool = False
    # hostgen.json "records_by_address": a record of more than eight bytes is passed as the address of a copy.
    records_by_address: bool = False
    # hostgen.json "sda": {"story_gp": ..., "gp": ...}: a $gp slot named after its address under
    # another program's $gp (rac3-decomp's D_001E1B48_sda, $gp + 0x5298) is at this program's $gp
    # plus the same offset (data_address). None: the name's number is the address.
    sda: tuple[int, int] | None = None
    executable_starts: set = field(default_factory=set)  # hostgen.json "executable_functions"
    # hostgen.json "level_twins": functions of the executable that the levels' programs carry, entered
    # away from the address their name says (Going Commando's func_0031FC28, the ammo pickup's update,
    # at 0x0031FC60, after another function's leftover instructions), whose level copies the level
    # catalogue lists under level names (func_L00_003D1258). The entry is the function's address: its
    # callers form that one, and it pairs with the copies. symbol -> entry; and symbol -> (size, places),
    # for its calls of the level hooks.
    executable_entries: dict[str, int] = field(default_factory=dict)
    # The executable catalogue's entry corrections: a name's address -> the function's entry there.
    executable_entry_at: dict[int, int] = field(default_factory=dict)
    # Where the decompilation's own build linked each function name its C uses (hostgen.json
    # "derived", derived.py): name -> address, read where it is not the address the name states.
    derived_code: dict[str, int] = field(default_factory=dict)
    level_twins: dict[str, tuple[int, list[tuple[int, int]]]] = field(default_factory=dict)
    groups: list = field(default_factory=list)  # [{"path", "suffix", "overlay"}]: separate programs
    expanded_target_table_addresses: set = field(default_factory=set)  # globals redirected only in expanded RAM
    expanded_ram_top_addresses: set = field(default_factory=set)  # 32 MiB top marks moved up in expanded RAM
    code_names: list = field(default_factory=lambda: [re.compile(p) for p in DEFAULT_CODE_NAMES])
    data_names: list = field(default_factory=lambda: [re.compile(p) for p in DEFAULT_DATA_NAMES])

    def set_names(self, code: list[str] | None, data: list[str] | None) -> None:
        if code:
            self.code_names = [re.compile(p) for p in code]
        if data:
            self.data_names = [re.compile(p) for p in data]

    def lookup(self, unit: str, symbol: str) -> Function | None:
        return self.statics.get((unit, symbol)) or self.functions.get(symbol)

    def group_of(self, unit: str) -> dict | None:
        """The group (a separate program, such as a menu loaded over part of
        the executable) that a unit belongs to, if any."""
        for g in self.groups:
            if unit == g["path"] or unit.startswith(g["path"].rstrip("/") + "/"):
                return g
        return None

    def grouped(self, unit: str, symbol: str) -> str:
        """The symbol a definition in unit has: its group's own, if in one."""
        g = self.group_of(unit)
        return f"{symbol}__{g['suffix']}" if g else symbol

    def code_places(self, symbol: str) -> list[tuple[int, int]]:
        """Where a function sits: (overlay, address) pairs; overlay -1 is the executable."""
        for g in self.groups:
            tail = "__" + g["suffix"]
            if symbol.endswith(tail):
                return [(g["overlay"], addr) for _, addr in self.code_places(symbol[:-len(tail)])]
        named: list[tuple[int, int]] = []
        for pattern in self.code_names:
            m = pattern.match(symbol)
            if m:
                overlay = m.groupdict().get("overlay")
                named = [(int(overlay) if overlay is not None else -1, int(m.group("addr"), 16))]
                break
        low = (getattr(self, "relocate", None) or (0, 0))[0]
        if (named and self.place_levels is not None and named[0][0] in self.place_levels
                and named[0][1] < low and symbol not in self.places):
            # hostgen.json "place_levels": one of this program's levels named with an address below
            # every level's program, which is the executable's function there. rac3-decomp spells the
            # multiplayer core's functions so in level 39's C (func_L39_0011D534 is memset,
            # func_L39_001959F8 0x001959F8): as level 39's they had no code, and memset did nothing.
            named = [(-1, named[0][1])]
        if symbol in self.level_names:
            # A level's build knows this name: its pattern's address may be another game's.
            named = [self.level_names[symbol]]
            if symbol not in self.places:
                # A name a level's build derived for a callee (ref_L02_003CC7B0_01): the function
                # at that level place, whichever name the catalogue gives it (a boot function's
                # copy there), with all of that function's places.
                at = self._any_place_owner().get(named[0])
                if at is not None and at != symbol:
                    return self.code_places(at)
        if named and named[0][0] < 0 and symbol in self.executable_entries:
            # Named after the address of the leftovers in front of it: entered at the catalogue's.
            named = [(-1, self.executable_entries[symbol])]
        elif (named and named[0][0] < 0 and named[0][1] in self.executable_entry_at
              and re.search(r"[0-9A-Fa-f]{8}$", symbol)):
            # The catalogue's name of a function entered after a fill word: entered at its entry.
            named = [(-1, self.executable_entry_at[named[0][1]])]
        if not named and symbol in self.symbols:
            named = [(-1, self.symbols[symbol])]
        elif named and named[0][0] < 0 and self.derived_code.get(symbol, named[0][1]) != named[0][1]:
            # Where the build linked the name, not the address it states: a family-qualified name
            # states the primary release's (USA v2.00's F081de6c9_FUN_00335FC8 is its 0x00336DD0),
            # and a catalogue name of a function entered after a fill word its row's start (PAL's
            # func_00128A48 is scePad2Read's entry, 0x00128A50).
            named = [(-1, self.derived_code[symbol])]
        if symbol not in self.places and named:
            # Another spelling of the same function (func_L00_00256F14 for the catalogue's
            # FUN_L00_00256f14) has the catalogue's places in the other levels.
            other = self._place_owner().get(named[0])
            if other is not None and other != symbol:
                exe = [p for p in named if p[0] < 0 and p not in self.places[other]]
                return exe + self.places[other]
        if symbol in self.places:
            # A function of the executable that the levels' programs also
            # carry is in the catalogue with its level places only: it keeps
            # its place in the executable too, first, as its own address.
            exe = [p for p in named if p[0] < 0 and p not in self.places[symbol]]
            return exe + self.places[symbol]
        if named and self.place_levels is not None and named[0][0] >= 0 and named[0][0] not in self.place_levels:
            # A place in a level this executable does not load (hostgen.json "place_levels"): none here.
            return []
        return named

    def split_name(self, symbol: str) -> str:
        """The spelling under which split_places.tsv has SYMBOL: func_001F96B0 in a file of C is the
        catalogue's FUN_001f96b0. SYMBOL itself when it has a row, or no other spelling has one."""
        if symbol in self.splits:
            return symbol
        for pattern in self.code_names:
            if m := pattern.match(symbol):
                overlay = m.groupdict().get("overlay")
                place = (int(overlay) if overlay is not None else -1, int(m.group("addr"), 16))
                other = self._place_owner().get(place)
                return other if other in self.splits else symbol
        return symbol

    def looked_up_name(self, symbol: str) -> str | None:
        """The name of `looked_up` that SYMBOL says, itself or without the number of a second declaration; else None."""
        if not self.looked_up or symbol in self.looked_up:
            return symbol if self.looked_up else None
        base = _SECOND_NAME.sub("", symbol)
        return base if base in self.looked_up else None

    def looked_up_number(self, name: str) -> int:
        """Where NAME is in the table of looked-up places."""
        numbers = getattr(self, "_looked_up_numbers", None)
        if numbers is None:
            numbers = self._looked_up_numbers = {n: i for i, n in enumerate(self.looked_up)}
        return numbers[name]

    def run_places(self, symbol: str) -> list[tuple[int, int]]:
        """Where a function's C runs: its places, and those of the levels' copies split from it that run its C
        (copy_of). With its copies apart, func_L39_005A8280, which makes a moby, has the menu's place alone; read as
        the menu's own, it looked for the maps' mobys at the menu's address of the table, and no player was made."""
        copies = getattr(self, "copies_by_parent", None)
        if copies is None or copies[0] != len(self.copy_of):
            by_parent: dict[str, list] = {}
            for name, parent in self.copy_of.items():
                by_parent.setdefault(parent, []).extend(p for p in self.places.get(name, ()) if p[0] >= 0)
            copies = self.copies_by_parent = (len(self.copy_of), by_parent)
        places = self.code_places(symbol)
        return places + sorted(set(copies[1].get(symbol, ())) - set(places))

    def size_of(self, symbol: str) -> int | None:
        """A function's size in bytes, by any spelling code_places knows (func_L01_004B8ED0_003F08C8,
        a caller's own declaration of func_L01_004B8ED0, is that function), or None."""
        if symbol in self.sizes:
            return self.sizes[symbol]
        for place in self.code_places(symbol):
            owner = self._place_owner().get(place)
            if owner in self.sizes:
                return self.sizes[owner]
        return None

    def level_copy_named(self, unit: str, name: str) -> str | None:
        """A level unit's name of another program's function with the calling function's address
        after it (rac3-decomp's per-function spellings: func_003EDB08_0051BC88 in func_L01_0051BC88
        is frontbin's 0x003EDB08): the levels' copy of that function the catalogue places
        (kind_renames), or None.

        So too a level tree's spelling of a front-end function (rac3-decomp's tools/level_tree.py):
        fe_func_0038CE20 in a level's C is that level's copy of frontbin's func_0038CE20 (vec_scale),
        and fe_func_003D3CB0 its coll_line. Read as a name of its own it had no C, and every call did
        nothing: the camera's line test in func_L01_003E4198 never hit a wall. An fe_ name the
        catalogue has no front-end row for (fe_func_00443948, an address in level 1 itself) is the
        bare name, which the file's level then places (level_short_name). The calling function's
        address may follow it too, where a file declares the function twice with clashing
        prototypes: fe_func_0038CB00_003D0910 in func_L20_003D0910 is fe_func_0038CB00."""
        if not level_unit(unit):
            return None
        fe = re.fullmatch(r"fe_(func_([0-9A-Fa-f]{8}))(?:_[0-9A-Fa-f]{8})?", name)
        if fe:
            bare = f"func_{fe.group(2).upper()}"
            return self.kind_renames.get(bare, bare)
        m = re.fullmatch(r"(?:func|FUN)_((?:L\d\d_)?[0-9A-Fa-f]{8})_[0-9A-Fa-f]{8}", name)
        if not m:
            return None
        bare = f"func_{m.group(1).upper()}"
        # Shared multiplayer C declares the same callee separately for each caller
        # (func_0038AF30_003FF9F0). Resolve the catalogue name before lower.py follows
        # the running map's jal to a split copy. The suffixed name has no body.
        if getattr(self, "level_copies", ()) and bare in self.splits:
            return bare
        return self.kind_renames.get(bare)

    def _any_place_owner(self) -> dict:
        """The catalogue's functions by every place they have: (overlay, address) -> name."""
        owner = getattr(self, "_any_owner_cache", None)
        if owner is None or len(owner) == 0 and self.places:
            owner = {}
            for sym, places in self.places.items():
                for place in places:
                    owner.setdefault(tuple(place), sym)
            self._any_owner_cache = owner
        return owner

    def _place_owner(self) -> dict:
        """The catalogue's functions by their own address: (overlay, address) of the name."""
        owner = getattr(self, "_owner_cache", None)
        if owner is None or len(owner) == 0 and self.places:
            owner = {}
            for sym in self.places:
                for pattern in self.code_names:
                    m = pattern.match(sym)
                    if m:
                        overlay = m.groupdict().get("overlay")
                        owner.setdefault((int(overlay) if overlay is not None else -1, int(m.group("addr"), 16)), sym)
                        break
            # A catalogue name that gave all its places to another function (split_places.tsv): a
            # level's name for that address is that function. Split between several, it is the one
            # that took the name's own place: Going Commando's draw callback register gave level 0's
            # place to the overlay list's register and four levels' to the late list's, and USA
            # v2.00's func_L00_002E7920_local, read as the last row's, put every level's callbacks
            # in the late list.
            held = set()
            for variant, parent in self.split_parent.items():
                if self.splits_keep_names and not self.places.get(parent):
                    for pattern in self.code_names:
                        m = pattern.match(parent)
                        if m:
                            overlay = m.groupdict().get("overlay")
                            place = (int(overlay) if overlay is not None else -1, int(m.group("addr"), 16))
                            if place in {tuple(p) for p in self.places.get(variant, ())}:
                                owner[place] = variant
                                held.add(place)
                            elif place not in held:
                                owner[place] = variant
                            break
            self._owner_cache = owner
        return owner

    def data_address(self, symbol: str) -> int | None:
        sda = SDA_VIEW.fullmatch(symbol) if self.sda is not None else None
        if sda:
            # A $gp slot (hostgen.json "sda"): the offset its number has from the other program's
            # $gp, from this one's. The multiplayer program read the story's 0x001E1B48, its core's
            # data, for its menus' camera moby (0x0024D258).
            story_gp, gp = self.sda
            return (gp + int(sda.group(1), 16) - story_gp) & 0xFFFFFFFF
        if symbol in self.symbols:
            return self.symbols[symbol]
        if symbol in self.level_names:
            # A global a level's build derived (a matched level function's ref_LNN_ name): its
            # address in that level, relocated per level like any other level global.
            return self.level_names[symbol][1]
        for pattern in self.data_names + self.code_names:
            m = pattern.match(symbol)
            if m:
                return int(m.group("addr"), 16)
        offset = _SYMBOL_OFFSET.match(symbol)
        if offset:
            # An asm label with an offset (`__asm__("D_L16_0017C218+12")`): the assembler's
            # symbol plus the constant, as the console's linker resolves it.
            base = self.data_address(offset.group(1))
            if base is not None:
                text = offset.group(3)
                n = int(text, 16) if text[:2] in ("0x", "0X") else int(text, 10)
                return (base + n if offset.group(2) == "+" else base - n) & 0xFFFFFFFF
        if symbol.endswith(_GP_VIEW):
            # A $gp view of a global (common.h's SDATA, `__asm__("ref_L00_00424F98_03__gp")`) is
            # the global: a level's derived name has its address only under its own name.
            return self.data_address(symbol.removesuffix(_GP_VIEW))
        return None

    def data_level(self, symbol: str) -> int | None:
        """The level a data name says it is of (D_L05_..., the names' `overlay` group), or None."""
        offset = _SYMBOL_OFFSET.match(symbol)
        if offset:
            symbol = offset.group(1)
        if symbol.endswith(_GP_VIEW) and symbol not in self.level_names:
            symbol = symbol.removesuffix(_GP_VIEW)
        if symbol in self.level_names and self.level_names[symbol][0] >= 0:
            return self.level_names[symbol][0]
        for pattern in self.data_names:
            m = pattern.match(symbol)
            if m and m.groupdict().get("overlay") is not None:
                return int(m.group("overlay"))
        return None

    def index_places(self) -> None:
        """Every function with C (or the port's own) by where it sits, so that
        two spellings of one address (FUN_0020c828, func_0020C828) meet."""
        self.by_place = {}
        self.host_place = {}
        for sym in sorted(self.host):
            if sym:
                # The port's own function replaces whatever the decompilation has at its place,
                # under any spelling (a table carried from another version names it func_<addr>
                # where this decompilation has FUN_<addr> with C of its own).
                for place in self.code_places(sym):
                    self.host_place.setdefault(place, sym)
                    self.by_place[place] = self.host_place[place]
        for sym, f in sorted(self.functions.items()):
            if f.unit is not None:
                for place in self.code_places(sym):
                    self.by_place.setdefault(place, sym)

    def code_tables(self) -> dict[int, list[tuple[int, str]]]:
        """Every function with a code address, per overlay, as functions.c registers them for GFN:
        (address, symbol), sorted. Worked out once (after the program is indexed)."""
        tables = getattr(self, "_code_tables", None)
        if tables is not None:
            return tables
        tables = {}
        spare = []
        low = (getattr(self, "relocate", None) or (0, 0))[0]
        for sym, f in sorted(self.functions.items()):
            if prototype(f, self.typedefs) is None:
                continue
            # Two spellings of one address (FUN_0020c828, func_0020C828): the one with C answers a
            # call through the address too, not whichever sorts first.
            own = self.canonical(sym)
            if own != sym and own in self.functions and prototype(self.functions[own], self.typedefs) is not None:
                # Its other places are still its own (a release's catalogue can give func_001F91A8 the
                # place of level 0's func_L00_001FEEC0 among its own): added below where free.
                spare.append(sym)
                continue
            for overlay, addr in self.code_places(sym):
                if overlay >= 0 and addr < low and f.unit is None and sym not in self.host:
                    # A level's own name for a function of the executable (ref_L00_003DC3E0_07 is rand),
                    # with no C: in the level's table its stub would hide the executable's function.
                    continue
                tables.setdefault(overlay, []).append((addr, sym))
                # hostgen.json "entries": a function whose C starts this many bytes into its
                # catalogue place answers calls through that address too.
                offset = getattr(self, "entries", {}).get(sym)
                if offset:
                    tables[overlay].append((addr + offset, sym))
        # Executable copies of level functions (their level data is paired with the executable's at
        # run time, openrac_relocate_level_data) and those other places, where no function is.
        taken = {(overlay, addr) for overlay, entries in tables.items() for addr, _ in entries}
        more = [(sym, (-1, addr)) for sym, addrs in sorted(self.boot_places.items()) for addr in addrs]
        more += [(sym, place) for sym in spare for place in self.code_places(sym)]
        for sym, place in more:
            f = self.functions.get(sym)
            if f is None or f.unit is None or prototype(f, self.typedefs) is None or place in taken:
                continue
            tables.setdefault(place[0], []).append((place[1], sym))
            taken.add(place)
        for overlay, entries in tables.items():
            entries.sort(key=lambda entry, overlay=overlay: self._table_order(entry, overlay))
        self._code_tables = tables
        return tables

    def _table_order(self, entry: tuple[int, str], overlay: int = -1) -> tuple:
        """By address; in a release view the release's own function first (the runtime keeps the
        first, guest.cpp), not whichever name sorts first. With hostgen.json "own_level_first", a
        level's own function (func_L40_… in level 40's table) before another level's function
        placed at the same address ("places_are_functions"): Up Your Arsenal's multiplayer maps
        carry copies of level 39's code, and level 39's translation run in level 40 calls level
        39's functions by name, where level 40's own copies are the port's (libraries.tsv: the
        maps' draw passes); level 40's tie pass ran level 39's VU code and faulted."""
        addr, sym = entry
        own = self.own_level_first and overlay >= 0 and sym.startswith(f"func_L{overlay:02d}_")
        return (addr, self.own_level_first and not own, self.release_view and _TWIN.match(sym) is not None, sym)

    def places_without_function(self) -> list[str]:
        """The catalogue's places of functions with C that no table entry answers: a call through
        such an address finds nothing ("call to code address X, which no function of the port
        has"). Each as "symbol NN:ADDR" (boot:ADDR for the executable). Left out: functions still
        in assembly, those with no signature a guest call can take (the report's unprototyped),
        and 8-byte leaves the runtime answers itself (jr ra: returns_nothing)."""
        tables = self.code_tables()
        have = {(overlay, addr) for overlay, entries in tables.items() for addr, _ in entries}
        out = set()
        rows = list(self.places.items())
        rows += [(sym, [(-1, addr) for addr in addrs]) for sym, addrs in self.boot_places.items()]
        for sym, places in rows:
            f = self.functions.get(sym)
            if (f is None or f.unit is None or f.asm or prototype(f, self.typedefs) is None
                    or self.sizes.get(sym, 16) <= 8):
                continue
            for overlay, addr in places:
                if (overlay, addr) not in have:
                    out.add(f"{sym} {'boot' if overlay < 0 else f'{overlay:02d}'}:{addr:08X}")
        return sorted(out)

    def function_at(self, overlay: int, address: int) -> str | None:
        """The function a call through address finds with overlay loaded: the first functions.c
        lists there, which the runtime keeps (guest.cpp); None when there is none."""
        index = getattr(self, "_function_at", None)
        if index is None:
            index = {}
            for o, entries in self.code_tables().items():
                for addr, sym in entries:
                    index.setdefault((o, addr), sym)
            self._function_at = index
        return index.get((overlay, address))

    def level_short_name(self, unit: str, sym: str, function: str = "") -> str:
        """hostgen.json "level_short_names": a name of six digits in a level's file is an address in
        that level's program, whose function the catalogue knows: Going Commando's func_2F15C8 is
        func_00282978 in level 12 and func_0028FAB8 in level 7. Read as an address in the executable
        it is a stub in the middle of something else, and every such call returned 0. Six digits
        are the level's even where a function of the executable starts at that address
        (func_31C970 in level 7 is func_L01_0031BC68 there, not func_0031C970). Eight digits
        (func_00310580, func_002A7878 in level 1) the same, unless a function of the executable
        starts there: that is the executable's."""
        pattern = getattr(self, "level_short_names", None)
        m = pattern.match(sym) if pattern else None
        if m is None or (len(m.group("addr")) == 8 and int(m.group("addr"), 16) in self.executable_starts):
            return sym
        found = UNIT_LEVEL.search(unit) or _LEVEL_NAME.match(function)
        if found is None:
            return sym
        address = int(m.group("addr"), 16)
        own = self.by_place.get((int(found.group(1)), address))
        if own is None and len(sym) == 13 and sym.startswith("func_80") and address in self.executable_starts:
            # An uncached spelling of the address (func_80122B00, the double helpers L14 calls).
            return self.by_place.get((-1, address), f"func_{address:08X}")
        return own or sym

    def level_short_miss(self, unit: str, sym: str, function: str = "") -> str | None:
        """Level 0's function a six-digit name in a level's file would call when its own level has
        no function there (canonical's fallback), or None. Such a name was copied from another
        level: L06_0035EA68.c's func_2EEEB8 is FastVecAdd in level 17, but level 0's
        quaternion_to_rotation_basis ran on Boldan's taxi and wrote over the level's paths."""
        pattern = getattr(self, "level_short_names", None)
        m = pattern.match(sym) if pattern else None
        if m is None or not self.bare_names_in_level_0:
            return None
        found = UNIT_LEVEL.search(unit) or _LEVEL_NAME.match(function)
        address = int(m.group("addr"), 16)
        if found is None or address in self.executable_starts or self.by_place.get((int(found.group(1)), address)):
            return None
        return self.by_place.get((0, address))

    def canonical(self, symbol: str) -> str:
        """The symbol with C at the same place as symbol, or symbol: the port's own function
        there before the decompilation's C."""
        if symbol not in self.host:
            for place in self.code_places(symbol):
                other = getattr(self, "host_place", {}).get(place)
                if other is not None and other != symbol:
                    return other
        f = self.functions.get(symbol)
        if f is not None and (f.unit is not None or symbol in self.host):
            return symbol
        places = self.code_places(symbol)
        for place in places:
            other = self.by_place.get(place)
            if other is not None:
                return other
        # A function of level 0's program spelled without its level (rac2's C calls func_003100D8,
        # level 0's CreateMoby): no such address in the executable, so level 0's place.
        for overlay, address in places if self.bare_names_in_level_0 else ():
            # Not when the executable has a function there (its catalogue's start, still without C
            # until the assembly stage): USA v2.00's func_002CB038, the title's New Game page, is
            # not level 0's function at that address.
            if overlay == -1 and address in self.executable_starts:
                continue
            other = self.by_place.get((0, address)) if overlay == -1 else None
            if other is not None:
                return other
        return symbol

    def stubs(self) -> list[Function]:
        """Functions called or declared but defined nowhere in C, nor by the host."""
        return sorted((f for f in self.functions.values() if f.unit is None and f.symbol not in self.host),
                      key=lambda f: f.symbol)


# What is not one function or datum in all the relocatable modules that have the function naming it (modules.py) has a
# name that starts with this.
VARIES = "varies"


def is_varying(name: str) -> bool:
    """Whether NAME is one of those."""
    return name.startswith(f"{VARIES}_L")


# The number of a second declaration of one thing (modules.py, Writer.new_names).
_SECOND_NAME = re.compile(r"_\d{1,3}\Z")


def parse_type(node: dict, desugared: bool = True) -> ctype.Type:
    """The type of a Clang AST node (its desugared type unless DESUGARED is false)."""
    t = node["type"]
    text = t.get("desugaredQualType", t["qualType"]) if desugared else t["qualType"]
    return ctype.parse(text)


def symbol_of(decl: dict) -> str:
    """A declaration's linker name: its mangled name, else its name."""
    return decl.get("mangledName") or decl.get("name", "")


def has_body(decl: dict) -> bool:
    """Whether a function declaration has a body."""
    return any(c.get("kind") == "CompoundStmt" for c in decl.get("inner", ()))


def tail_call(decl: dict, by_id: dict) -> str | None:
    """The function a definition's last statement calls, when that statement is a direct call:
    on the console its result is still in the result register when the definition returns."""
    body = next((c for c in decl.get("inner", ()) if c.get("kind") == "CompoundStmt"), None)
    stmts = [s for s in (body or {}).get("inner", ()) if s.get("kind")]
    if not stmts or stmts[-1].get("kind") != "CallExpr" or not stmts[-1].get("inner"):
        return None
    callee = stmts[-1]["inner"][0]
    while callee.get("kind") in ("ImplicitCastExpr", "ParenExpr") and callee.get("inner"):
        callee = callee["inner"][0]
    ref = callee.get("referencedDecl") or {}
    if callee.get("kind") != "DeclRefExpr" or ref.get("kind") != "FunctionDecl":
        return None
    d = by_id.get(ref.get("id"))
    return symbol_of(d) if d is not None else ref.get("name")


_CASTS = ("ImplicitCastExpr", "CStyleCastExpr", "ParenExpr")


def forwarded_params(decl: dict, by_id: dict) -> dict:
    """Parameter index -> [(callee symbol, k)] for each 32-bit integer or pointer parameter that the definition only
    ever passes on, as it is (through casts and parentheses), as the k-th integer argument of direct calls: the EE
    passes such a register on with all its 64 bits, whatever type the C gives it (widen_forwarded).

    Two other uses leave the register's meaning the same once the parameter is 64-bit (lower.py reads it so,
    _param_use): a conversion of a signed 32-bit parameter to a 64-bit integer, which GCC makes no instruction for
    (the register is taken as sign-extended), so it takes all 64 bits; and an operand of 32-bit arithmetic or a
    shift (addu, subu, mult, div, sll, sra, ...), which reads the register's low half. DrawFramedText (rac1,
    func_00201A38) does all three with its `s32 color`: `sra $16, $19, 24` for `(s32)color >> 24`, `and $6, $19,
    $6` for `(s64)color & (s64)(s32)0xFF000000` and the colour passed on to FontPrintCenter's u64; its caller
    hands it FastTweenColor's zero-extended colour (0x00000000802020B2), which both FontPrintCenter calls get whole.
    A comparison, a bitwise operator on 32 bits (and/or/xor take the whole register) or any other use: the
    parameter keeps its type."""
    params = [c for c in decl.get("inner", ()) if c.get("kind") == "ParmVarDecl"]
    body = next((c for c in decl.get("inner", ()) if c.get("kind") == "CompoundStmt"), None)
    if not params or body is None:
        return {}
    index = {p.get("id"): i for i, p in enumerate(params)}
    out: dict[int, list] = {}
    bad: set[int] = set()

    def arg_class(a: dict) -> str:
        try:
            t = parse_type(a)
        except Exception:  # noqa: BLE001
            return "?"
        if isinstance(t, ctype.Base) and t.name in ("float", "double", "long double"):
            return "f"
        if isinstance(t, ctype.Base) and (t.name.startswith("struct ") or t.name.startswith("union ")):
            return "?"
        return "i"

    def forwarded(n: dict) -> int | None:
        """The parameter an argument names, through casts and parentheses."""
        while n.get("kind") in _CASTS and n.get("inner"):
            n = n["inner"][0]
        ref = n.get("referencedDecl") or {}
        return index.get(ref.get("id")) if n.get("kind") == "DeclRefExpr" else None

    signed32 = set()
    for i, p in enumerate(params):
        try:
            t = parse_type(p)
        except Exception:  # noqa: BLE001
            continue
        if isinstance(t, ctype.Base) and t.name in SIGNED32:
            signed32.add(i)

    up: list[dict] = []     # the ancestors of the node walk() is at, the nearest last

    def walk(n: dict) -> None:
        if n.get("kind") == "CallExpr" and n.get("inner"):
            callee = n["inner"][0]
            while callee.get("kind") in ("ImplicitCastExpr", "ParenExpr") and callee.get("inner"):
                callee = callee["inner"][0]
            ref = callee.get("referencedDecl") or {}
            d = by_id.get(ref.get("id")) if callee.get("kind") == "DeclRefExpr" and ref.get("kind") == "FunctionDecl" else None
            args = n["inner"][1:]
            classes = [arg_class(a) for a in args]
            ordinal = 0
            up.append(n)
            for a, c in zip(args, classes):
                i = forwarded(a)
                if i is not None:
                    if d is None or c != "i" or "?" in classes:
                        bad.add(i)
                    else:
                        out.setdefault(i, []).append((symbol_of(d), ordinal))
                    if c == "i":
                        ordinal += 1
                    continue
                if c == "i":
                    ordinal += 1
                walk(a)
            walk(n["inner"][0])
            up.pop()
            return
        if n.get("kind") == "DeclRefExpr":
            i = index.get((n.get("referencedDecl") or {}).get("id"))
            if i is not None and _param_use(up, i in signed32) is None:
                bad.add(i)          # any other use: the value's own type counts
            return
        up.append(n)
        for c in n.get("inner", ()):
            walk(c)
        up.pop()

    walk(body)
    result = {}
    for i, targets in out.items():
        if i in bad:
            continue
        try:
            t = parse_type(params[i])
        except Exception:  # noqa: BLE001
            continue
        if isinstance(t, ctype.Ptr) or (isinstance(t, ctype.Base) and t.name in WIDENABLE):
            result[i] = targets
    return result


# 32-bit arithmetic and shifts: the EE's instructions for them read the low 32 bits of their registers
NARROW_OPS = {"+", "-", "*", "/", "%", "<<", ">>"}
SIGNED32 = {"int", "signed int", "signed"}


def _param_use(up: list[dict], signed32: bool) -> str | None:
    """How a use of a parameter (its DeclRefExpr under the ancestors UP, the nearest last) reads the register once
    the parameter is 64-bit (forwarded_params): "wide" (converted to a 64-bit integer, all 64 bits: only for a
    signed 32-bit parameter, whose conversion is no instruction), "narrow" (an operand of 32-bit arithmetic or a
    shift, through casts to integers of 32 bits or fewer: the low half), None (any other use)."""
    k = len(up) - 1
    while k >= 0 and up[k].get("kind") in _CASTS:
        n = up[k]
        cast = n.get("castKind")
        if n.get("kind") != "ParenExpr" and cast not in ("LValueToRValue", "NoOp"):
            if cast != "IntegralCast":
                return None
            try:
                t = parse_type(n)
            except Exception:  # noqa: BLE001
                return None
            if not isinstance(t, ctype.Base):
                return None
            if t.name in WIDE:
                return "wide" if signed32 else None
            if t.name not in INTS32:
                return None
        k -= 1
    if k < 0:
        return None
    parent = up[k]
    if parent.get("kind") != "BinaryOperator" or parent.get("opcode") not in NARROW_OPS:
        return None
    try:
        t = parse_type(parent)
    except Exception:  # noqa: BLE001
        return None
    if isinstance(t, ctype.Ptr) or (isinstance(t, ctype.Base) and t.name in INTS32):
        return "narrow"
    return None


# The 32-bit parameters widen_forwarded may make 64-bit. Not a char or a short: the console's compiler cuts
# those to their size at the start of the function (rac1's spawn_glow_particle: andi 255 for each colour).
WIDENABLE = {"int", "signed int", "signed", "unsigned int", "unsigned", "gaddr"}
# The integers of 32 bits or fewer.
INTS32 = (WIDENABLE - {"gaddr"}) | {"short", "short int", "signed short", "unsigned short", "unsigned short int",
                                    "signed char", "unsigned char", "char"}
WIDE = {"long long", "long long int", "unsigned long long", "unsigned long long int", "signed long long",
        "signed long long int"}


def int_params(sig: Signature, typedefs: dict | None) -> list[tuple[int, str | None]]:
    """(parameter index, canonical type) of a signature's integer and pointer parameters, in order (the EE's
    integer argument registers)."""
    out = []
    for i, p in enumerate(sig.params):
        c = canon(p, typedefs)
        if c in ("float", "double", "long double"):
            continue
        out.append((i, c))
    return out


def params_from_declarations(program: Program) -> list[str]:
    """hostgen.json "params_from_declarations": a definition that names fewer parameters than its callers'
    declarations pass. Matching C may leave out an argument it only hands on to a call (the register keeps the
    caller's value: Going Commando's func_003361E0(o) calls func_00335FC8(o, text, arg) with its callers' text and
    arg). The longest such declaration's extra parameters are added to the signature (what callers are matched to)
    and to the definition (lower.py), so the definition's own short calls pass them through (lower.py's
    passthrough). Only where the declaration agrees with the definition on which of the shared parameters are
    floats, and every extra one is a scalar. Not for the port's own host or wrapped functions. Returns
    "symbol: n parameter(s)" of each one."""
    changed = []
    # hostgen.json "params_from_declarations" as a list: only those functions (Up Your Arsenal's,
    # where the whole program's declarations are not all to be trusted yet).
    only = getattr(program, "params_only", None)
    for f in program.functions.values():
        if only is not None and f.symbol not in only:
            continue
        listed = f.symbol in getattr(program, "extra_params", {})
        if (f.unit is None or f.asm or f.static or f.symbol in program.host or f.symbol in program.wrap
                or (f.symbol in getattr(program, "host_called", ()) and not listed)
                or not (f.sig.prototyped or listed) or f.sig.variadic):
            continue
        n = len(f.sig.params)

        def kind(t):
            c = canon(t, program.typedefs)
            return None if c is None else ("f" if c in ("float", "double", "long double") else "i")
        own = [kind(t) for t in f.sig.params]
        best = None
        declared = list(f.declared)
        listed = getattr(program, "extra_params", {}).get(f.symbol)
        if listed:
            # hostgen.json "extra_params": what its callers pass, where no declaration says it.
            declared.append(Signature(f.sig.ret, f.sig.params + tuple(ctype.parse(x) for x in listed), False, True))
        for d in declared:
            if not d.prototyped or d.variadic or len(d.params) <= n:
                continue
            if [kind(t) for t in d.params[:n]] != own:
                continue
            if any(kind(t) is None for t in d.params[n:]):
                continue
            if best is None or len(d.params) > len(best.params):
                best = d
        if best is None:
            continue
        f.extra = tuple(best.params[n:])
        f.sig = Signature(f.sig.ret, f.sig.params + f.extra, False, True)
        changed.append(f"{f.symbol}: {len(f.extra)} parameter(s)")
    return changed


def widen_forwarded(program: Program) -> list[str]:
    """A parameter that a definition only passes on unchanged (forwarded_params) to callees whose parameter there is
    64-bit takes 64 bits itself: on the EE the register reaches the callee with all its bits, whatever type the C
    gives it in between (rac1: FontPrintCenter's `int c`, the colour, goes to FontPrint's u64; callers hand it a
    sign-extended int). Its type becomes the callee's (the first one's), in the program's signature (what callers
    are matched to) and in the definition (lower.py); through chains of such functions too. Not for the port's own
    host or wrapped functions (their signatures are the port's). Returns "symbol: parameter index" of each one."""
    changed = []
    again = True
    while again:
        again = False
        for f in program.functions.values():
            if not f.forwards or f.symbol in program.host or f.symbol in program.wrap or not f.sig.prototyped:
                continue
            for i, targets in f.forwards.items():
                if i in f.widened or i >= len(f.sig.params):
                    continue
                types = []
                for sym, k in targets:
                    g = program.functions.get(sym)
                    ip = int_params(g.sig, program.typedefs) if g is not None and g.sig.prototyped else []
                    if k >= len(ip) or ip[k][1] not in WIDE:
                        types = []
                        break
                    types.append(ip[k][1])
                if not types:
                    continue
                params = list(f.sig.params)
                params[i] = ctype.Base(types[0])
                f.sig = Signature(f.sig.ret, tuple(params), f.sig.variadic, f.sig.prototyped)
                f.widened[i] = types[0]
                changed.append(f"{f.symbol}: parameter {i + 1} ({types[0]})")
                again = True
    return changed


# A function result the EE keeps 32-bit in its register (sign-extended): what widen_returns may make 64-bit
RESULT32 = {"int", "signed int", "signed", "unsigned int", "unsigned", "gaddr"}


def uses_arg_area(decl: dict) -> bool:
    """A variadic definition that reaches its variable arguments as the console's register save area
    (`(char *)__builtin_next_arg(last) - 0x38`, forwarded to a function that walks it): GCC for the EE
    stores the argument registers past the named ones there as doublewords, followed by the stack
    arguments, and the C reads or passes on that memory rather than using va_arg."""
    stack = [decl]
    while stack:
        n = stack.pop()
        if n.get("kind") == "DeclRefExpr" and (n.get("referencedDecl") or {}).get("name") == "__builtin_next_arg":
            return True
        stack.extend(n.get("inner", ()))
    return False


def returned_calls(decl: dict, by_id: dict) -> tuple:
    """The functions (symbols) whose result a definition's `return` statements hand back as it is: the value is a
    direct call's result, through parentheses and conversions that are no instruction on the EE (between 32-bit
    integers and pointers). The callee's register reaches the caller with all its bits, whatever type the C gives it
    (widen_returns)."""
    body = next((c for c in decl.get("inner", ()) if c.get("kind") == "CompoundStmt"), None)
    if body is None:
        return ()
    out = []
    stack = [body]
    while stack:
        n = stack.pop()
        if n.get("kind") != "ReturnStmt":
            stack.extend(n.get("inner", ()))
            continue
        v = (n.get("inner") or [None])[0]
        while v is not None and v.get("kind") in _CASTS and v.get("inner"):
            cast = v.get("castKind")
            if v.get("kind") != "ParenExpr" and cast not in ("NoOp", "LValueToRValue", "BitCast", "IntegralToPointer",
                                                             "PointerToIntegral", "IntegralCast"):
                v = None
                break
            if cast in ("IntegralCast", "IntegralToPointer", "PointerToIntegral"):
                try:
                    t = parse_type(v)
                except Exception:  # noqa: BLE001
                    v = None
                    break
                if not (isinstance(t, ctype.Ptr) or (isinstance(t, ctype.Base) and t.name in RESULT32)):
                    v = None    # a narrower or a 64-bit conversion is an instruction (seh, dsll32 ...)
                    break
            v = v["inner"][0]
        if v is None or v.get("kind") != "CallExpr" or not v.get("inner"):
            continue
        callee = v["inner"][0]
        while callee.get("kind") in ("ImplicitCastExpr", "ParenExpr") and callee.get("inner"):
            callee = callee["inner"][0]
        ref = callee.get("referencedDecl") or {}
        d = by_id.get(ref.get("id")) if callee.get("kind") == "DeclRefExpr" and ref.get("kind") == "FunctionDecl" else None
        if d is not None and symbol_of(d) not in out:
            out.append(symbol_of(d))
    return tuple(out)


def direct_calls(decl: dict, by_id: dict) -> tuple:
    """The functions (symbols) a definition calls by name, in the order first called."""
    return calls_with_helpers(decl, by_id, {})


def calls_with_helpers(decl: dict, by_id: dict, statics: dict) -> tuple:
    """direct_calls, and what the unit's static helpers it calls (STATICS: name -> definition) call in turn."""
    body = next((c for c in decl.get("inner", ()) if c.get("kind") == "CompoundStmt"), None)
    helpers = dict(statics)
    helpers.pop(decl.get("name", ""), None)
    out = []
    stack = [body] if body is not None else []
    while stack:
        n = stack.pop()
        if n.get("kind") == "CallExpr" and n.get("inner"):
            callee = n["inner"][0]
            while callee.get("kind") in ("ImplicitCastExpr", "ParenExpr") and callee.get("inner"):
                callee = callee["inner"][0]
            ref = callee.get("referencedDecl") or {}
            d = by_id.get(ref.get("id")) if callee.get("kind") == "DeclRefExpr" and ref.get("kind") == "FunctionDecl" else None
            if d is not None and d.get("storageClass") != "static" and symbol_of(d) not in out:
                out.append(symbol_of(d))
            helper = helpers.pop(d.get("name", ""), None) if d is not None and d.get("storageClass") == "static" else None
            if helper is not None:
                stack.append(next(c for c in helper["inner"] if c.get("kind") == "CompoundStmt"))
        stack.extend(reversed(n.get("inner", ())))
    return tuple(out)


def initializer_functions(decl: dict) -> list[str]:
    """The functions a global's initializer names (their addresses go into the data)."""
    out: list[str] = []
    stack = list(decl.get("inner", ()))
    while stack:
        n = stack.pop()
        ref = n.get("referencedDecl") or {}
        if n.get("kind") == "DeclRefExpr" and ref.get("kind") == "FunctionDecl":
            sym = symbol_of(ref)
            if sym and sym not in out:
                out.append(sym)
        stack.extend(n.get("inner", ()))
    return sorted(out)


def derived_uses(decl: dict, statics: dict) -> tuple:
    """The derived names (derived.DERIVED_NAME) a definition uses: functions it calls or takes the address of, globals it
    reads or writes, its static locals' initializers among them, and so on through the static functions of its unit
    (STATICS: name -> definition) it calls, which are translated as part of it. A `__gp` view of a global
    (`ref_L00_00424F98_03__gp`) is the global's name."""
    out: list[str] = []
    seen: set[int] = set()
    stack = [decl]
    while stack:
        n = stack.pop()
        if n.get("kind") == "DeclRefExpr":
            ref = n.get("referencedDecl") or {}
            name = ref.get("name", "")
            m = DERIVED_NAME.match(name)
            if m is not None and m.group(0) not in out and ref.get("kind") in ("FunctionDecl", "VarDecl"):
                out.append(m.group(0))
            helper = statics.get(name) if ref.get("kind") == "FunctionDecl" else None
            if helper is not None and id(helper) not in seen:
                seen.add(id(helper))
                stack.append(helper)
        stack.extend(reversed(n.get("inner", ())))
    return tuple(out)


def _vu0_op(op: str) -> bool:
    """Whether an instruction of inline assembly is VU0's (macro mode, COP2), which no C the lowering writes runs."""
    return op in ("lqc2", "sqc2", "qmtc2", "qmtc2.i", "qmtc2.ni", "qmfc2", "qmfc2.i", "qmfc2.ni", "cfc2", "cfc2.i",
                  "cfc2.ni", "ctc2", "ctc2.i", "ctc2.ni") or (op.startswith("v") and op[1:2].isalpha())


def _vu0_walk(decl: dict, statics: dict) -> tuple[list[str], list[str]]:
    """The VU0 instructions of a definition's inline assembly and of the static helpers it calls,
    and the names of those helpers that have some."""
    out: list[str] = []
    helpers: list[str] = []
    seen: set[int] = set()
    stack: list[tuple[dict, str | None]] = [(decl, None)]
    while stack:
        n, owner = stack.pop()
        kind = n.get("kind")
        if kind == "GCCAsmStmt" and n.get("asmString"):
            for word in n["asmString"].replace(";", "\n").split("\n"):
                op = word.strip().split()[0] if word.strip() else ""
                if op and _vu0_op(op):
                    if op not in out:
                        out.append(op)
                    if owner is not None and owner not in helpers:
                        helpers.append(owner)
        elif kind == "DeclRefExpr":
            ref = n.get("referencedDecl") or {}
            name = ref.get("name", "")
            helper = statics.get(name) if ref.get("kind") == "FunctionDecl" else None
            if helper is not None and id(helper) not in seen:
                seen.add(id(helper))
                stack.append((helper, name))
        stack.extend((child, owner) for child in reversed(n.get("inner", ())))
    return out, helpers


def vu0_assembly(decl: dict, statics: dict) -> tuple:
    """The VU0 instructions in a definition's inline assembly statements, and in its unit's static functions
    (STATICS: name -> definition) it calls, which are translated as part of it. lower.py writes such statements
    as C on locals (vu0asm.py) where it can prove what they read; where it cannot, the statement is a barrier
    and its instructions do nothing: rac3's divide_vector_xyz (func_L01_0040E408) and its identity setter
    func_L01_0040E388 are whole bodies of such assembly with C around them. Asm text hostgen cannot read (a
    macro's argument) is not counted."""
    return tuple(_vu0_walk(decl, statics)[0])


def vu0_helpers(decl: dict, statics: dict) -> tuple:
    """The static helpers of its unit a definition calls whose inline assembly runs VU0 instructions."""
    return tuple(_vu0_walk(decl, statics)[1])


def users_of_vu0_assembly(program: Program) -> dict[str, list[str]]:
    """hostgen.json "vu0_assembly_from_retail": a definition whose inline assembly runs VU0 instructions
    (vu0_assembly) that lower.py does not write as C is translated from the retail assembly instead, as a
    "from_assembly" row would leave it (settle_signatures): its C would skip them. Program.vu0_refused names
    the functions (static helpers included) whose VU0 statements a first translation refused or skipped
    (hostgen.py vu0_refusals); None, before any translation, moves every definition with VU0 instructions.
    The port's own host and wrapped functions keep their C, and so do the functions with no place in the
    program. Returns each function moved and the instructions its C has."""
    moved = vu0_moves(program, getattr(program, "vu0_refused", None))
    for sym in moved:
        f = program.functions[sym]
        program.functions[sym] = Function(sym, f.sig, None, asm=True, declared=f.declared)
        program.from_assembly.add(sym)
    return moved


def vu0_moves(program: Program, refused: frozenset[str] | set[str] | None) -> dict[str, list[str]]:
    """The definitions users_of_vu0_assembly moves to their assembly, and their VU0 instructions,
    without moving them."""
    moved: dict[str, list[str]] = {}
    for sym, f in sorted(program.functions.items()):
        if f.unit is None or f.static or not f.vu0_asm or sym in program.host or sym in program.wrap:
            continue
        if refused is not None and not ({sym, *f.vu0_via} & refused):
            continue  # every VU0 statement of it, and of its helpers, is C (vu0asm.py)
        if not program.code_places(sym) or any(op.startswith("vcallms") for op in f.vu0_asm):
            # A VU0 microprogram (vcallms) the assembly stage cannot translate either: its C stays, which
            # at least runs the rest (frontbin's func_003D1DA8).
            continue
        moved[sym] = list(f.vu0_asm)
    return moved


def level_unit(unit: str | None) -> bool:
    """A unit of a level's program (src/levels/...), whose names of another program's functions mean
    the level's own copies (Program.kind_renames)."""
    return bool(unit) and "levels/" in unit


def derived_resolves(program: Program, name: str, unit: str | None = None) -> bool:
    """Whether the program knows where a derived name is: its build's table values it (the executable's symbols, a
    level's names), its spelling places it, the unit names another function by it (hostgen.json "unit_aliases"), or
    it is a function with C or the port's own. Without that, a call of it reached a stub that does nothing and a
    global of it had no address."""
    if name in program.symbols or name in program.level_names or (unit, name) in program.aliases:
        return True
    f = program.functions.get(name)
    if f is not None and (f.unit is not None or name in program.host):
        return True
    if any(name in names for names in program.level_data.values()):
        return True  # a datum only the levels' builds place (lower.py _level_only_data)
    return bool(program.data_address(name) is not None or program.code_places(name))


def users_of_unresolved_derived(program: Program) -> dict[str, list[str]]:
    """A definition that uses a derived name (derived_uses) the program has no address for cannot run its C: a call
    of the name would reach a stub that does nothing (func_L00_003ABEC0's ref_L00_003ABEC0_00, the Todano robot's
    script call, with the port's derived_names.json written before rac2-decomp matched it), a global of it has no
    address to read. Such a definition is translated from the retail assembly instead, as a "from_assembly" row
    would leave it (settle_signatures). The port's own host and wrapped functions keep their C, and so do the
    functions with no place in the program. Returns each function moved and the names it lacks."""
    moved: dict[str, list[str]] = {}
    for sym, f in sorted(program.functions.items()):
        if f.unit is None or f.static or not f.derived or sym in program.host or sym in program.wrap:
            continue
        if not program.code_places(sym):
            # A function this program does not have (another release's view marks v1.01's functions it has no
            # place for, func_V1_...): nothing runs it, and it has no assembly to run instead.
            continue
        missing = [name for name in f.derived if not derived_resolves(program, name, f.unit)]
        if missing:
            program.functions[sym] = Function(sym, f.sig, None, asm=True, declared=f.declared)
            program.from_assembly.add(sym)
            moved[sym] = sorted(missing)
    return moved


def callers_of_unprototyped(program: Program, wide_registers: bool = False) -> list[str]:
    """A definition that calls, by name, a function of another unit (or of none) whose signature has no form in
    the shared prototypes (prototype(): a record by value, as a parameter or the result) cannot be translated: its
    unit has no declaration of the callee, since game_protos.h leaves it out, and the decompilation's own
    declaration of it may be the call as the binary makes it rather than the definition (rac4's 00120378.c declares
    func_001263F0 `void (s32, s32)`, the result's hidden pointer first, where the definition returns the struct).
    Such a definition is left to its assembly, as a "from_assembly" row would leave it (settle_signatures), and so
    are those that in turn call it, when it has no shared prototype either. The port's own host and wrapped
    functions keep their C. Returns the names left to the assembly."""
    moved = []
    if wide_registers:
        # A game whose calls hand on the 128-bit registers (asm.wide_register_calls): a function that takes a
        # record by value where the code places it (Up Your Arsenal's movers taking a quadword vector in $a1) is
        # one no table answers, so its callers by address (the assembly's) found nothing ("call to code address
        # X, which no function of the port has"). Translated from its assembly, it takes the registers its code
        # reads, their upper halves too, and every caller of it with C is left to its assembly as well, its own
        # unit's included, since their C passes the record. Those callers' signatures are prototyped: their own
        # callers keep their C.
        left = set()
        for sym, f in sorted(program.functions.items()):
            if (f.unit is None or f.static or sym in program.host or sym in program.wrap
                    or prototype(f, program.typedefs) is not None or canon(f.sig.ret, program.typedefs) is None
                    or not program.code_places(sym)):
                continue
            program.functions[sym] = Function(sym, Signature(f.sig.ret, (), False, False), None, asm=True)
            program.from_assembly.add(sym)
            left.add(sym)
            moved.append(sym)
        for sym, f in sorted(program.functions.items()):
            if f.unit is None or sym in program.host or sym in program.wrap or not left.intersection(f.calls):
                continue
            program.functions[sym] = Function(sym, f.sig, None, asm=True, declared=f.declared)
            program.from_assembly.add(sym)
            moved.append(sym)
    again = True
    while again:
        again = False
        for sym, f in sorted(program.functions.items()):
            if f.unit is None or f.static or sym in program.host or sym in program.wrap:
                continue
            for c in (*f.calls, *f.helper_calls):
                g = program.functions.get(c)
                if g is None or g is f or g.unit == f.unit or c in program.host:
                    continue
                # A static helper's own declaration of a function under another name (Up Your Arsenal's
                # func_0038C638_003EEBF8) is lowered as the function it names.
                if c not in f.calls and g.unit is None:
                    continue
                if prototype(g, program.typedefs) is None:
                    program.functions[sym] = Function(sym, f.sig, None, asm=True, declared=f.declared)
                    program.from_assembly.add(sym)
                    moved.append(sym)
                    again = True
                    break
    return sorted(moved)


def widen_returns(program: Program) -> list[str]:
    """A definition with a 32-bit result that returns the result of a "returns_64" function as it is (returned_calls)
    returns 64 bits itself: on the EE the callee's register is the caller's result, all its bits, whatever type the C
    gives it in between (rac1: Pause_GetFadeColor `return FastTweenColor(...)`, an int, is the zero-extended packed
    colour 0x0000000080FFA888 that Pause_DrawDescriptionBox and DrawMenuItemList pass on to FontPrintWindow's and
    FontPrint's 64-bit colour). Such a function becomes "returns_64" too (its callers keep the 64 bits: lower.py),
    its result type the callee's, in the program's signature and in the definition, where every other value it
    returns is the EE's sign-extended register; through chains of such functions too. Not for the port's own host or
    wrapped functions (their signatures are the port's). Returns the names changed."""
    returns_64 = getattr(program, "returns_64", None)
    if not returns_64:
        return []
    changed = []
    again = True
    while again:
        again = False
        for f in program.functions.values():
            if f.unit is None or not f.returns or f.wide_result:
                continue    # no definition, no returned call, or widened already
            if f.symbol in program.host or f.symbol in program.wrap or canon(f.sig.ret, program.typedefs) not in RESULT32:
                continue
            wide = [program.canonical(s) for s in f.returns if program.canonical(s) in returns_64]
            if not wide:
                continue
            g = program.functions.get(wide[0])
            ret = canon(g.sig.ret, program.typedefs) if g is not None else None
            f.sig = Signature(ctype.Base(ret if ret in WIDE else "long long"), f.sig.params, f.sig.variadic,
                              f.sig.prototyped)
            f.wide_result = True
            returns_64.add(f.symbol)
            changed.append(f.symbol)
            again = True
    return changed


def tail_callee(program: Program, f: Function) -> Function | None:
    """The function a definition's closing call (Function.tail) reaches, as its unit names it: a
    static of the unit, the unit's level's own copy, else the program's function; None if none."""
    sym = program.aliases.get((f.unit, f.tail), f.tail)
    sym = program.level_copy_named(f.unit, sym) or sym
    # A level unit's bare name of a front-end function is the level's copy (kind_renames), when that
    # copy has C (frontbin_copies.tsv) or is the port's: its result is the copy's (L16_003E6D40.c's
    # closing func_00382760 is func_L01_00443E10, void, not the boot program's s32 func_00382760).
    # Never the level's own function at that number, as lower.py reads the call: NTSC-U's level 1 has
    # another function at 0x003C9888, an int one, and func_L01_004AD960 returned a void call's result.
    renamed = program.kind_renames.get(sym) if level_unit(f.unit) else None
    if renamed is None:
        sym = program.level_short_name(f.unit, sym, f.symbol)
    elif renamed in program.host or getattr(program.functions.get(renamed), "unit", None) is not None:
        sym = renamed
    g = program.statics.get((f.unit, sym))
    if g is None:
        own = program.grouped(f.unit, sym)
        g = program.functions.get(own) if own != sym else None
    if g is None:
        g = program.functions.get(program.canonical(sym))
    return g


def unbacked_results(program: Program, verified: set[str]) -> set[str]:
    """For a build that translates nothing from the disc: the functions whose result no code backs.
    Each function with no C or host definition is a stub whose signature comes from declarations,
    unless `verified` (hostgen.json "asm" "signatures") holds it and its C is not left to its
    assembly: a "from_assembly" function's signature tells its callers how to call the disc's
    translation, whose code is what the disc's build judges, not the stub (NTSC-U's func_003EF368,
    whose result func_L23_003A6870's C reads as a float); a call to a stub that a group
    also defines goes to the group's C (lower.py _callee_symbol: boot's func_00382760, its C left
    to its assembly, to frontbin's func_00382760__frontbin), whose result is not the one the disc's
    translation of the stub gives. A `void` definition that ends in a call to a stub, or to one of
    these, would pass that call's result on (inherit_results), which the disc's build gives it and
    this one cannot."""
    stubs = program.stubs()
    out = {f.symbol for f in stubs if f.symbol not in verified or f.symbol in program.from_assembly}
    out |= {f"{f.symbol}__{g['suffix']}" for f in stubs for g in program.groups
            if f"{f.symbol}__{g['suffix']}" in program.functions}
    again = True
    while again:
        again = False
        for f in program.functions.values():
            if f.symbol in out or f.unit is None or f.tail is None or f.inherits:
                continue
            if canon(f.sig.ret, program.typedefs) != "void":
                continue
            g = tail_callee(program, f)
            if g is None or g is f:
                continue
            if g.symbol in out or (g.unit is None and g.symbol not in program.host):
                out.add(f.symbol)
                again = True
    return out


def inherit_results(program: Program) -> list[str]:
    """A definition that returns nothing and ends in a call leaves that call's result in the
    result register, and the decompilation's callers read it there (a wrapper matched as `void
    f(p) { g(p, 0x20); }` whose callers declare it `float f(void *)`). Such a definition is given
    its callee's result type, so the translation returns the value (lower.py); through a chain of
    them too. Only scalar results, and only from a callee that has C. Returns the names changed."""
    changed = []
    again = True
    while again:
        again = False
        for f in list(program.functions.values()) + list(program.statics.values()):
            if f.unit is None or f.tail is None or f.inherits or canon(f.sig.ret, program.typedefs) != "void":
                continue
            # The port's own C around it (a `wrap` row) or in its place says what it returns. A hook
            # point (a `hook` row, in program.wrap too) is the game's C under hooks.c's <name>, which
            # returns what that C returns: rac1's folded colour tween func_L00_00237B70 passes its
            # callee's colour on to callers that read it.
            if f.symbol in program.wrap_host or f.symbol in program.host:
                continue
            g = tail_callee(program, f)
            if g is None or g is f or (g.unit is None and g.symbol not in program.host
                                       and g.symbol not in program.from_assembly):
                continue
            ret = canon(g.sig.ret, program.typedefs)
            if ret in (None, "void", "va_list"):
                continue
            result = ctype.Ptr(ctype.Base("void")) if ret == "gaddr" else ctype.Base(ret)
            f.sig = Signature(result, f.sig.params, f.sig.variadic, f.sig.prototyped)
            f.inherits = True
            again = True
            changed.append(f.symbol)
    return changed


def uninherit_void_results(program: Program) -> list[str]:
    """inherit_results runs before the assembly stage, with a function left to its assembly still
    under its C's signature; the stage may then find that the assembly returns nothing (Annihilation
    Nation's func_L07_00473C80, whose C returns the effect it made, left to its assembly for its VU0
    instructions: its callers' declarations say void). A definition that inherited such a callee's
    result returns nothing again, as its C says. Returns the names changed."""
    changed = []
    again = True
    while again:
        again = False
        for f in list(program.functions.values()) + list(program.statics.values()):
            if not f.inherits:
                continue
            g = tail_callee(program, f)
            if g is None or g is f or canon(g.sig.ret, program.typedefs) not in (None, "void"):
                continue
            f.sig = Signature(ctype.Base("void"), f.sig.params, f.sig.variadic, f.sig.prototyped)
            f.inherits = False
            again = True
            changed.append(f.symbol)
    return changed


_SIZES = {"char": 1, "signed char": 1, "unsigned char": 1, "short": 2, "unsigned short": 2, "int": 4,
          "unsigned int": 4, "long": 4, "unsigned long": 4, "float": 4, "long long": 8, "unsigned long long": 8,
          "double": 8}


def record_sizes(ast: dict):
    """A function from a type of this unit to the least it can take in memory, for records_by_address: the fields'
    sizes without padding, a type it does not know (a vector mode, a bit-field) counting nothing. Too little, never
    too much. With FLOATS, the least that its floating-point fields take."""
    records: dict[str, dict] = {}
    types: dict[str, str] = {}
    unsure: set[str] = set()   # typedefs whose attributes change what their type says
    for d in ast.get("inner", ()):
        if d.get("kind") == "RecordDecl" and d.get("completeDefinition"):
            records[d.get("id")] = d
            if d.get("name"):
                records[f"{d.get('tagUsed')} {d['name']}"] = d
        elif d.get("kind") == "TypedefDecl":
            types[d["name"]] = d["type"].get("desugaredQualType", d["type"]["qualType"])
            for c in d.get("inner", ()):
                owned = c.get("ownedTagDecl")
                if owned and owned.get("id") in records:
                    records[f"{owned.get('tagUsed') or records[owned['id']].get('tagUsed')} {d['name']}"] = records[owned["id"]]
                    if not owned.get("name"):
                        types[d["name"]] = f"{records[owned['id']].get('tagUsed')} {d['name']}"
                if c.get("kind") == "ModeAttr":
                    unsure.add(d["name"])

    def least(t: ctype.Type, depth: int = 0, floats: bool = False) -> int:
        if depth > 16:
            return 0
        if isinstance(t, ctype.Ptr):
            return 0 if floats else 4
        if isinstance(t, ctype.Arr):
            count = int(t.size) if isinstance(t.size, int) or str(t.size or "").isdigit() else 0
            return count * least(t.of, depth + 1, floats)
        if not isinstance(t, ctype.Base):
            return 0
        if t.name in _SIZES:
            return _SIZES[t.name] if not floats or t.name in ("float", "double") else 0
        if t.name.startswith("enum "):
            return 0 if floats else 4
        d = records.get(t.name)
        if d is None:
            text = types.get(t.name)
            if text is None or t.name in unsure or text == t.name:
                return 0
            try:
                return least(ctype.parse(text), depth + 1, floats)
            except ctype.TypeError_:
                return 0
        sizes = []
        for f in d.get("inner", ()):
            if f.get("kind") == "FieldDecl" and not f.get("isBitfield"):
                try:
                    sizes.append(least(ctype.parse(f["type"].get("desugaredQualType", f["type"]["qualType"])), depth + 1,
                                       floats))
                except ctype.TypeError_:
                    sizes.append(0)
        return max(sizes, default=0) if d.get("tagUsed") == "union" else sum(sizes)

    return least


def by_address(program: Program, sig: Signature, least) -> tuple[Signature, frozenset]:
    """hostgen.json "records_by_address": SIG with each parameter that is a record of more than eight bytes as the
    pointer the EE's callers pass (its ABI, EABI: a record that does not fit a register goes by its address, and
    the function takes a copy), and which those are. LEAST: record_sizes. A record it cannot size stays a record."""
    if not getattr(program, "records_by_address", False) or not sig.prototyped:
        return sig, frozenset()
    which = frozenset(i for i, p in enumerate(sig.params)
                      if isinstance(p, ctype.Base) and canon(p, program.typedefs) is None and least(p) > 8)
    if not which:
        return sig, which
    return replace(sig, params=tuple(ctype.Ptr(ctype.Base("void")) if i in which else p
                                     for i, p in enumerate(sig.params))), which


IN_REGISTER = "unsigned long long"  # a register's bits
IN_TWO_REGISTERS = "unsigned __int128"  # the two of a result: $v0, then $v1
RESULT = -1  # of Function.in_register


def register_of(t: ctype.Type, least, result: bool = False) -> str | None:
    """The type of the register that the EE's ABI has T in, a record of a size that LEAST gives (record_sizes): up to
    eight bytes in one, and a RESULT of up to sixteen in two. None for a bigger one, one whose size is not known, and
    one that is a float and nothing else, which the compiler may have had in a float register."""
    size = least(t)
    if size == 4 and least(t, floats=True) == 4:
        return None
    return IN_REGISTER if 0 < size <= 8 else IN_TWO_REGISTERS if result and 8 < size <= 16 else None


def in_registers(program: Program, sig: Signature, least) -> tuple[Signature, frozenset]:
    """hostgen.json "records_in_registers": SIG with each record that the EE's ABI has in a register (register_of) as
    that register, a parameter's or the result's, and which those are (RESULT for the result). The host's ABI may
    split one or pass it otherwise, and one unit's idea of a record is not another's."""
    if not getattr(program, "records_in_registers", False) or not sig.prototyped:
        return sig, frozenset()

    def register(t: ctype.Type, result: bool = False) -> ctype.Type | None:
        if not isinstance(t, ctype.Base) or t.name == "void" or canon(t, program.typedefs) is not None:
            return None
        name = register_of(t, least, result)
        return ctype.Base(name) if name else None
    ret, params = register(sig.ret, True), [register(p) for p in sig.params]
    which = frozenset([i for i, p in enumerate(params) if p] + ([RESULT] if ret else []))
    if not which:
        return sig, which
    return replace(sig, ret=ret or sig.ret, params=tuple(new or p for new, p in zip(params, sig.params))), which


def shared_without_c(program: Program, stubbed: set[str]) -> list[str]:
    """The functions of several relocatable modules (modules.py) that have no C here, STUBBED the ones whose C could
    not be translated. Their instructions are those of one module: each must be left to them in every module
    (hostgen.json "from_assembly", "skip")."""
    if not program.looked_up:
        return []
    return sorted(sym for sym, f in program.functions.items()
                  if sym not in program.host and (f.unit in (None, "<asm>") or sym in stubbed)
                  and len({o for o, _ in program.places.get(sym, ()) if o >= 0}) > 1)


def index_unit(program: Program, unit: str, ast: dict) -> list[str]:
    """Adds one unit's definitions and declarations. Returns problems found."""
    problems = []
    by_id = {d.get("id"): d for d in ast.get("inner", ()) if d.get("kind") == "FunctionDecl"}
    # This unit's meaning of a typedef's name: units disagree on short ones (V is void * here, a
    # vector elsewhere), and Clang leaves a function type's parameters sugared.
    own_typedefs: dict[str, str] = {}

    def own_type(t: ctype.Type) -> ctype.Type:
        text = own_typedefs.get(t.name) if isinstance(t, ctype.Base) else None
        if text is None or text.split()[0] in ("struct", "union", "enum") or t.name in VA_LIST_NAMES:
            return t
        try:
            return ctype.parse(text)
        except ctype.TypeError_:
            return t

    least = (record_sizes(ast) if getattr(program, "records_by_address", False)
             or getattr(program, "records_in_registers", False) else None)
    # The unit's static definitions by name: a definition's derived names include theirs (derived_uses).
    statics = {d.get("name", ""): d for d in by_id.values() if d.get("storageClass") == "static" and has_body(d)}
    for decl in ast.get("inner", ()):
        kind = decl.get("kind")
        if kind == "TypedefDecl":
            t = decl["type"]
            text = t.get("desugaredQualType", t["qualType"])
            for c in decl.get("inner", ()):
                owned = c.get("ownedTagDecl")
                if owned and not owned.get("name"):
                    # A typedef of an unnamed enum or record is named after
                    # itself; what matters for a signature is which it is.
                    text = ("enum " if owned.get("kind") == "EnumDecl" else "struct ") + decl["name"]
            program.typedefs.setdefault(decl["name"], set()).add(text)
            own_typedefs[decl["name"]] = text
            continue
        if kind == "VarDecl" and decl.get("name", "").startswith(ASM_MARK):
            name = program.grouped(unit, decl["name"][len(ASM_MARK):])
            f = program.functions.get(name)
            if f is None:
                program.functions[name] = Function(name, Signature(ctype.Base("int"), (), False, False), asm=True)
            else:
                f.asm = True
            continue
        if kind == "VarDecl" and "init" in decl and decl.get("storageClass") != "extern":
            for sym in initializer_functions(decl):
                program.data_refs.setdefault(sym, set()).add(f"{decl.get('name', '')} ({unit})")
            continue
        if kind != "FunctionDecl":
            continue
        sym = symbol_of(decl)
        if sym in BUILTINS or sym.startswith("__builtin") or sym in ("openrac_hostgen_asm", "openrac_hostgen_unset"):
            continue
        if decl.get("isImplicit") and not (sym.startswith("func_") or sym in program.functions):
            # Clang's own declaration of a library builtin (fabsf, memcpy): only a
            # function the game itself names is indexed from an implicit declaration.
            if not any(p.match(sym) for p in program.code_names):
                continue
        try:
            sig = Signature.of(parse_type(decl))
        except ctype.TypeError_ as e:
            problems.append(f"{sym}: {e}")
            continue
        sig = replace(sig, ret=own_type(sig.ret), params=tuple(own_type(p) for p in sig.params))
        static = decl.get("storageClass") == "static"
        addressed: frozenset = frozenset()
        registers: frozenset = frozenset()
        if not static:
            sig, addressed = by_address(program, sig, least)
            sig, registers = in_registers(program, sig, least)
        if has_body(decl) and not static:
            sym = program.grouped(unit, sym)
        if has_body(decl):
            from_main = decl.get("_file", "").endswith(unit) or not static
            tail = tail_call(decl, by_id) if canon(sig.ret) == "void" else None
            if static:
                if not from_main and not decl.get("_file", "").endswith(".c"):
                    # A static function from a header is translated in every unit that has it.
                    pass
                program.statics[(unit, sym)] = Function(sym, sig, unit, static=True, tail=tail,
                                                         arg_area=sig.variadic and uses_arg_area(decl))
                continue
            f = program.functions.get(sym)
            if f is not None and f.unit is not None and f.unit != unit:
                problems.append(f"{sym} is defined in {f.unit} and in {unit}; keeping the first")
                continue
            declared = f.declared if f else []
            program.functions[sym] = Function(sym, sig, unit, asm=f.asm if f else False, declared=declared, tail=tail,
                                              forwards=forwarded_params(decl, by_id),
                                              returns=returned_calls(decl, by_id),
                                              arg_area=sig.variadic and uses_arg_area(decl),
                                              calls=direct_calls(decl, by_id),
                                              helper_calls=calls_with_helpers(decl, by_id, statics),
                                              derived=derived_uses(decl, statics),
                                              vu0_asm=vu0_assembly(decl, statics),
                                              vu0_via=vu0_helpers(decl, statics), by_address=addressed,
                                              in_register=registers)
        else:
            f = program.functions.get(sym)
            if f is None:
                f = program.functions[sym] = Function(sym, sig)
            f.declared.append(sig)
            if f.unit is None:
                f.sig = best_declaration(f.declared)
    return problems


def best_declaration(sigs: list[Signature]) -> Signature:
    """For a function defined nowhere in C: the declaration that says most."""
    proto = [s for s in sigs if s.prototyped]
    if not proto:
        return sigs[0]
    return max(proto, key=lambda s: len(s.params))


def read_places(path: Path, program: Program) -> int:
    """Each level function's address in each level that has it
    (config/overlays/functions.tsv of rac1/pal: name, kind, size,
    fingerprint, levels, places as level:address,...; or a release's catalogue,
    config/versions/<key>/functions.tsv: name, kind, size, fingerprint, counterpart,
    method, similarity, same, places, whose executable places, boot:address, are the
    name's own)."""
    if not path.exists():
        return 0
    count = 0
    # A release's map.tsv (next to its catalogue): the places where the C builds to the release's
    # bytes (status match), even where they differ from the primary's (same = no: the release's
    # own C, src/versions/<key>/).
    matched = set()
    if (path.parent / "map.tsv").exists():
        for line in (path.parent / "map.tsv").read_text().splitlines():
            cols = line.split("\t")
            if not line.startswith("#") and len(cols) >= 4 and cols[2] == "match":
                matched.add((cols[0], cols[3]))
    for line in path.read_text().splitlines():
        if line.startswith("#") or not line.strip():
            continue
        cols = line.split("\t")
        if len(cols) < 6:
            continue
        # rac3-decomp's catalogue has a remnant column before the levels: its places are the 7th.
        column = 8 if len(cols) >= 9 and ":" in cols[8] else 6 if len(cols) == 7 and ":" in cols[6] else 5
        places = []
        boot = []
        for item in cols[column].split(","):
            level, _, addr = item.partition(":")
            if level and addr and level != "boot":
                places.append((int(level), int(addr, 16)))
            elif level == "boot" and addr and column == 8 and (cols[7] == "yes" or (cols[0], item) in matched):
                boot.append(int(addr, 16))
        if boot and places:
            # A level function's copy in the executable (NTSC-J's card menu calls 0x0020A448).
            program.boot_places[cols[0]] = boot
        name = cols[0]
        if places and cols[1] in getattr(program, "place_kinds_as_levels", ()):
            # A row of another program's function that the levels also carry (rac3-decomp's
            # "frontbin" rows: frontbin's func_003CEDF8 is level 1's 0x004B1380): the levels' copies
            # are named as the levels' own shared functions, after their first place, so they are
            # translated as those are (their globals and calls the loaded level's), not as the
            # other program's C written with its own addresses.
            name = f"func_L{places[0][0]:02d}_{places[0][1]:08X}"
            # A level's C calls the copy by the other program's name (func_003A52A0 in Veldin's
            # file is its own copy of frontbin's function): in a level's unit that name is this one.
            program.kind_renames[cols[0]] = name
        if places:
            program.places[name] = places
            if cols[2].isdigit():
                program.sizes[name] = int(cols[2])
            count += 1
    return count


def named_level(name: str) -> int | None:
    """The level a catalogue name gives (func_L39_005189A0, D_L01_001DFD00, a unit's
    src/levels/shared/L01_0041BFE8.c or src/levels/39_multiplayer_menu/...), or None."""
    m = re.match(r"(?:func|FUN|D)_L(\d\d)_", name) or UNIT_LEVEL.search(name)
    return int(m.group(1)) if m else None


def foreign_level(program: Program, name: str) -> int | None:
    """The level NAME gives when it is not one this program loads (hostgen.json "place_levels"):
    a name of another executable's level, whose C is written with that executable's addresses."""
    levels = getattr(program, "place_levels", None)
    level = named_level(name) if levels is not None else None
    if level is None or level in levels:
        return None
    # A folded function whose copies here are all variants (split_places.tsv) is called through
    # them: the caller's own jal picks one (lower.py _folded_places).
    return None if program.splits.get(name) else level


def keep_place_levels(program: Program) -> dict[str, str]:
    """hostgen.json "place_levels": the levels whose programs this executable loads. rac3-decomp's
    catalogue names a function after its first place, so the engine code that the multiplayer
    executable's levels (39-53) share with the story levels is func_L01_...: its C is written with
    the story's addresses, below the multiplayer executable's level programs (0x001DFD00 is a level
    1 global there, and the multiplayer executable's own data here). The places in other levels are
    dropped, and a function named after another executable's level is named after its first place
    here (func_L01_0041BFE8 is func_L39_0059BD60), as a front end's function is (read_places): it is
    translated from this program's own instructions, and a level's unit that calls it by the other
    name calls this one (kind_renames). Returns the renames."""
    levels = program.place_levels
    if levels is None:
        return {}
    places = {}
    for name, where in program.places.items():
        own = [p for p in where if p[0] in levels]
        if own:
            places[name] = own
    renames = {}
    for name in sorted(places):
        level = named_level(name)
        if level is None or level in levels:
            continue
        first_level, first = min(places[name])
        new = f"func_L{first_level:02d}_{first:08X}"
        moved = places.pop(name)
        places[new] = sorted(set(places.get(new, [])) | set(moved))
        if name in program.sizes:
            program.sizes.setdefault(new, program.sizes[name])
        renames[name] = new
    program.places = places
    # The variants split off a folded function (split_places.tsv) keep their places here; a name left
    # with none of its own (func_L01_00422FE0, whose one multiplayer copy is its variant
    # func_L39_005189F8) is still called by that name, and the caller's own jal picks the variant
    # (lower.py _folded_places, foreign_level).
    splits: dict[str, list] = {}
    for name, where in program.splits.items():
        own = [p for p in where if p[0] in levels]
        if own:
            key = renames.get(name, name)
            splits[key] = sorted(set(splits.get(key, [])) | set(own))
    program.splits = splits
    program.split_parent = {v: renames.get(p, p) for v, p in program.split_parent.items() if v in places}
    # A front end's function read_places named after a story level's place: this program's name.
    for other, name in list(program.kind_renames.items()):
        if name in renames:
            program.kind_renames[other] = renames[name]
    program.kind_renames.update(renames)
    return renames


def read_level_twins(path: Path, program: Program) -> int:
    """The level copies of the executable's functions entered away from their name
    (port/game/<id>/level_twins.tsv, written by copycalls.py --twins: name, entry, size, places)."""
    if not path.exists():
        return 0
    for line in path.read_text().splitlines():
        cols = line.split("\t")
        if line.startswith("#") or len(cols) < 4:
            continue
        places = [(int(item[:2]), int(item[3:], 16)) for item in cols[3].split(",") if item]
        program.executable_entries[cols[0]] = int(cols[1], 16)
        program.level_twins[cols[0]] = (int(cols[2]), places)
    return len(program.level_twins)


def read_call_copies(path: Path, program: Program, misnamed: Path | None = None) -> int:
    """The calls that differ between the places of a folded function (call_copies.tsv, written by
    copycalls.py): (caller, callee) -> (home, canon, size, own, exe). misnamed: rows of the same
    columns for calls whose C names another wrapper of the same shape than the disc's code calls
    (hostgen.json "misnamed_calls"); the caller's code addresses follow them too."""
    program.call_copies = {}
    program.call_copy_callees = {}
    program.misnamed_calls = {}
    lines = path.read_text().splitlines()
    if misnamed is not None:
        extra = misnamed.read_text().splitlines()
        lines += extra
        program.misnamed_calls = {tuple(row[:2]): int(row[5], 16) for row in (line.split("\t") for line in extra)
                                  if len(row) > 5 and not row[0].startswith("#")}
    for line in lines:
        if line.startswith("#") or not line.strip():
            continue
        # An eighth column (call_copies_rac3.py): the jals where a copy calls it.
        caller, callee, home, canon, size, own, exe, *at = line.split("\t")
        row = (int(home), int(canon, 16), int(size), int(own, 16), int(exe, 16))
        words = frozenset(int(w) for w in at[0].split(",")) if at and at[0] else None
        program.call_copy_callees.setdefault(caller, []).append((callee, words))
        program.call_copies[(caller, callee)] = row
        program.call_copies[(caller, row[0], row[3])] = row
        if row[4]:
            # The executable's copy's own target, which an assembly translation of the executable's
            # copy calls (call_copy's exe_target).
            program.call_copies.setdefault((caller, "exe", row[4]), row)
    return len(program.call_copies)


def call_copy(program: Program, caller: str | None, callee: str, exe_target: int | None = None):
    """call_copies.tsv's row for this call, by the callee's name or, when the C calls it by another
    (ref_L00_00428EB0_01 is func_L00_00428CE0), by its place. exe_target: the jal's target in the
    executable's copy, for an assembly translation of it, which reaches the row by that too: USA
    v2.00's func_002B5B38 calls its own func_US2_002E8010 there, while every level's copy calls
    v1.01's func_002E71B8 (the level start's cutscene); called as the executable's, a level ran code
    no level's program holds."""
    rows = getattr(program, "call_copies", None)
    if not rows or caller is None:
        return None
    row = rows.get((caller, callee))
    if row is not None and (caller, callee) in getattr(program, "misnamed_calls", {}):
        # Written by hand for this very call: no shape to check (rac3's draw callback adders, whose
        # level 3 copy has no function of its own to compare).
        return row
    if row is None:
        for overlay, address in program.code_places(callee):
            row = rows.get((caller, overlay, address))
            if row is not None:
                break
    if row is None and exe_target is not None:
        row = rows.get((caller, "exe", exe_target))
    if row is None and exe_target is None:
        row = _misnamed_call_copy(program, caller, callee)
    # C names its arguments; an assembly translation (exe_target given) hands every register on.
    if row is not None and exe_target is None and getattr(program, "call_copies_same_shape", False) \
            and not _copies_fit(program, caller, callee):
        return None
    return row


def _misnamed_call_copy(program: Program, caller: str, callee: str):
    """call_copies.tsv's row for a C call whose callee no copy of the caller reaches: the name is
    another level's function, with no place in any level that has the caller (the decompilation's
    level build reads it as whatever each level's jal there calls). Up Your Arsenal's
    func_L08_004D1D30 calls func_L01_004EF840 by name, while its copy in Aquatos calls
    func_L08_004D0B40 and its copy in Aquatos' base func_L04_004FE9E0; read as level 1's address the
    call went nowhere. Only where every row of the caller is the one jal (or the same jals), so the
    call can be no other."""
    listed = program.call_copy_callees.get(caller) if getattr(program, "call_copy_callees", None) else None
    if not listed or any(name == callee for name, _ in listed):
        return None
    levels = {o for o, _ in program.run_places(caller)}
    callee_places = program.code_places(callee)
    if not levels or levels & {o for o, _ in callee_places}:
        return None
    if any(o < 0 for o, _ in callee_places):
        # A function of the executable (memset, in func_L01_004CDC38's two calls) is no other
        # level's function misnamed: it is the callee. Taken for the table's one jal, the string
        # clears went to the width measure and left the buffer's stack garbage in the text.
        return None
    if len({words for _, words in listed}) != 1 or listed[0][1] is None:
        return None
    name = listed[0][0]
    if getattr(program, "call_copies_same_shape", False) and not _copies_fit(program, caller, name):
        return None
    return program.call_copies.get((caller, name))


def _shape(program: Program, name: str) -> tuple[int, int, str] | None:
    """A function's argument registers as the EE hands them on: its integer and float parameters'
    counts, and its result's kind (void, float or int), or None when the program has no type for it."""
    f = program.functions.get(name)
    if f is None or f.sig.variadic or not f.sig.prototyped:
        return None
    kinds = [canon(p, program.typedefs) for p in f.sig.params]
    if None in kinds:
        return None
    floats = sum(k in ("float", "double") for k in kinds)
    ret = canon(f.sig.ret, program.typedefs)
    return len(kinds) - floats, floats, "void" if ret == "void" else "float" if ret in ("float", "double") else "int"


def _copies_fit(program: Program, caller: str, callee: str) -> bool:
    """hostgen.json "call_copies_same_shape": a call reaches its running copy's own callee only
    where every function the copies call there reads no argument register the named callee's call
    leaves unset, and gives its result where the named one does (at the same jal, where the table
    lists the jals). Up Your Arsenal's particle wrappers
    (func_L01_00447470 takes two floats fewer than its copies' func_L01_00451FB8) would read the
    caller's leftover float registers, which the C does not have; such a call keeps its named
    callee."""
    own = _shape(program, callee)
    if own is None:
        return False
    listed = program.call_copy_callees.get(caller, [])
    here = next((w for name, w in listed if name == callee), None)
    for other, words in listed:
        # Only the functions the copies call at the same jal (where the table says which).
        if other == callee or (here is not None and words is not None and not here & words):
            continue
        shape = _shape(program, other)
        if shape is None or shape[0] > own[0] or shape[1] > own[1]:
            return False
        if own[2] != "void" and shape[2] != own[2]:
            return False
    return True


def call_copy_expr(row: tuple[int, int, int, int, int]) -> str:
    """The code address a folded function's call reaches: its running copy's own jal. The
    executable's copy, when the executable is what is loaded, has its target in the row."""
    home, canon, size, own, exe = row
    expr = f"openrac_call_in_copy({home}, 0x{canon:08X}u, {size}u, openrac_self_, 0x{own:08X}u)"
    if exe:
        expr = f"(openrac_guest_overlay() == OPENRAC_OVERLAY_EXE ? (gaddr)0x{exe:08X}u : {expr})"
    return expr


def split_places(program: Program, name: str, variant: str, places: list[tuple[int, int]]) -> None:
    """Give a folded function's distinct copies their own implementation."""
    if name in program.places:
        program.places[name] = [p for p in program.places[name] if p not in places]
    program.places[variant] = places
    # A front end's function the levels carry is under the levels' name for it (func_00392C48, read_places).
    size = program.sizes.get(name) or program.sizes.get(getattr(program, "kind_renames", {}).get(name, ""))
    if size:
        program.sizes[variant] = size
    program.splits.setdefault(name, []).extend(places)
    program.split_parent[variant] = name


def read_split_places(path: Path, program: Program) -> int:
    """Places the catalogue folded into a function by its fingerprint although their code differs
    in a constant or a field offset (port/game/<id>/split_places.tsv: function, the variant's name,
    its places as level:address,...): each variant gets those places as its own, and calls to the
    function are resolved through the caller's own jal (lower.py, _folded_places).
    An optional fourth column names the executable's function whose level copies the variant's
    places are (its twin: the C calls it by its own name): the C's calls to the twin are calls to
    the variant's family where lower.py counts them (openrac_folded_call's k)."""
    if not path.exists():
        return 0
    count = 0
    for line in path.read_text().splitlines():
        if line.startswith("#") or not line.strip():
            continue
        cols = line.split("\t")
        if len(cols) < 3:
            continue
        name, variant = cols[0].strip(), cols[1].strip()
        places = []
        for item in cols[2].split(","):
            level, _, addr = item.strip().partition(":")
            if level and addr:
                places.append((int(level), int(addr, 16)))
        if not places:
            continue
        split_places(program, name, variant, places)
        if len(cols) > 3 and cols[3].strip():
            program.split_twin[cols[3].strip()] = variant
        count += 1
    return count


def merge(into: Program, part: Program) -> list[str]:
    """Adds one unit's index (made in another process) to the program's."""
    problems = []
    for sym, f in part.functions.items():
        have = into.functions.get(sym)
        if have is None:
            into.functions[sym] = f
            continue
        have.asm = have.asm or f.asm
        if f.unit is not None:
            if have.unit is not None and have.unit != f.unit and f.unit not in into.copy_units:
                problems.append(f"{sym} is defined in {have.unit} and in {f.unit}; keeping the first")
                continue
            declared = have.declared + f.declared
            into.functions[sym] = Function(sym, f.sig, f.unit, asm=have.asm, declared=declared, tail=f.tail,
                                           forwards=f.forwards, returns=f.returns, arg_area=f.arg_area,
                                           calls=f.calls, derived=f.derived, vu0_asm=f.vu0_asm,
                                           vu0_via=f.vu0_via, by_address=f.by_address,
                                           in_register=f.in_register)
        else:
            have.declared.extend(f.declared)
            if have.unit is None and have.declared:
                have.sig = best_declaration(have.declared)
    into.statics.update(part.statics)
    into.aliases.update(part.aliases)
    for sym, where in part.data_refs.items():
        into.data_refs.setdefault(sym, set()).update(where)
    if part.groups and not into.groups:
        into.groups = part.groups
    for name, types in part.typedefs.items():
        into.typedefs.setdefault(name, set()).update(types)
    return problems


def canon(t: ctype.Type, typedefs: dict | None = None, depth: int = 0) -> str | None:
    """A type from a definition's signature, as the shared prototypes write it."""
    if isinstance(t, ctype.Ptr):
        return "gaddr"
    if not isinstance(t, ctype.Base):
        return None
    name = t.name
    if name in VA_LIST_NAMES:
        return "va_list"
    if name.startswith("enum "):
        return "int"
    if name in ctype.INT_NAMES or name in ctype.FLOAT_NAMES or name in ("void", "double", "long double"):
        return name
    if typedefs and name in typedefs and depth < 16:
        seen = set()
        for text in typedefs[name]:
            try:
                seen.add(canon(ctype.parse(text), typedefs, depth + 1))
            except ctype.TypeError_:
                seen.add(None)
        if len(seen) == 1:
            return seen.pop()
    return None


_SPLAT_SYMBOL = re.compile(r"^\s*([A-Za-z_][\w.$]*)\s*=\s*(0x[0-9A-Fa-f]+)\s*;")


def read_catalogue(path: Path, program: Program) -> int:
    """Seed functions absent from C using a name/address/size TSV.

    Retain signatures learned from C. Let asmc infer registers for entries
    declared nowhere. Catalogue sizes are not reliable function boundaries.
    """
    count = 0
    for line in path.read_text().splitlines():
        if not line.strip() or line.startswith('#'):
            continue
        cols = line.split('\t')
        if len(cols) < 3:
            raise ValueError(f'{path}: expected name, address and size')
        name, address = cols[0], int(cols[1], 0)
        if name not in program.functions:
            program.functions[name] = Function(
                name, Signature(ctype.Base('int'), (), False, False), asm=True)
            count += 1
        program.symbols.setdefault(name, address)
    return count


def read_symbols(path: Path, program: Program) -> int:
    """Named symbols and their addresses from a splat symbol file
    (`name = 0x00123456; // comment`), or from a JSON table of the values a decompilation's
    own build derived for names that state no address ({"values": {name: "0x..."}}: Going
    Commando's build/boot/placed.json)."""
    if not path.exists():
        return 0
    count = 0
    if path.suffix == ".json":
        table = json.loads(path.read_text(errors="replace"))
        for name, value in table.get("values", {}).items():
            if isinstance(value, str) and re.fullmatch(r"[A-Za-z_]\w*", name):
                program.symbols.setdefault(name, int(value, 0))
                count += 1
        for name, (level, value) in table.get("levels", {}).items():
            program.level_names[name] = (level, int(value, 0))
        for level, names in table.get("level_data", {}).items():
            program.level_data[int(level)] = {name: int(value, 0) for name, value in names.items()}
        return count
    for line in path.read_text(errors="replace").splitlines():
        m = _SPLAT_SYMBOL.match(line)
        if m:
            program.symbols.setdefault(m.group(1), int(m.group(2), 16))
            count += 1
    return count


def prototype(f, typedefs: dict | None = None) -> str | None:
    """A function's declaration as game_protos.h writes it (parameters a0, a1, ...), or None
    when a type in its signature has no form there (a record by value)."""
    sig = f.sig
    ret = canon(sig.ret, typedefs)
    if ret is None:
        return None
    if not sig.prototyped:
        return f"{ret} {cname(f.symbol)}()"
    params = []
    for i, p in enumerate(sig.params):
        c = canon(p, typedefs)
        if c is None:
            return None
        params.append(f"{c} a{i}")
    if sig.variadic:
        params.append("...")
    return f"{ret} {cname(f.symbol)}({', '.join(params) or 'void'})"
