# Known issues

Problems found and understood but not properly fixed yet: what happens, why,
what the port does about it for now, and what the real fix needs. Remove an
entry when its proper fix lands.

## Ratchet & Clank: the moby pool fills up (Gaspar's Pilot's Helmet)

**Seen:** a player crash on 0.8.3 (PAL, Windows), 2026-10-20: Gaspar
(level 9), game mode 2, hero at 342.17 313.78 41.02, "read at game address
0x43706BB3". The Pilot's Helmet (moby class 1290) was picked up and its
cutscene started.

**Why:**
- Gaspar's falling rocks throw lava sparks (class 417) when they land in
  the lava, about 5 a frame for a while. Each spark lives about 115 frames.
- Bursts of 100 to 150 sparks fill the level's 255-slot spawn pool
  (`[D_0016001C, D_00160020)` on PAL).
- If the helmet's cutscene starts at that moment, StartCutscene →
  UpdateWorldObjectAnimation (PAL `func_00204FC0`) calls CreateMoby
  (`func_0020D348`) for the scene's actor. CreateMoby returns 0, and the
  game reads `mob->parts->used` through the null moby.

**Not a port bug:** the original game does the same. A census with fcheck's
retail interpreter on Gaspar shows retail's pool at 254 of 255, with spark
bursts of up to 136. The port's own run peaked at 255 of 255. On a console
the null read lands in low kernel memory, which is readable, so the game
most likely carries on there unnoticed. In the port it ends at an unmapped
address and crashes.

**What the port does now (0.8.4):** when the scene can't create an actor
because the pool is full, it skips that actor and logs "scene actor
skipped". The scene plays without that copy. This is a documented divergence
from the console.

**The ship's landing (2026-10-31):** a player crash on 0.10.0 (NTSC,
Windows) on Blarg Station (level 6), game mode 6, "read at game address
0xC04851D7". The difficulty mod's extra enemies filled the 255 slots, so the
landing's actors (classes 0, 10, 531) were skipped as above. The flight
update (FlightUpdate, PAL `func_00230A90`, US `FUN_0022f778`) moves every
actor each frame without a null check, so it read garbage and crashed. Now
the empty slots are hidden while that update runs and restored after it
(rac1/host/scene_actors.c, the wrap in boot.c). The landing plays without the
missing actors.

**The bigger pool (2026-10-22):** `port/game/rac1/host/moby_pool.c`, on both
discs. The pool size is data, not a fixed array:

- **How the pool is set up.**
  - Each level's gameplay file gives its spare count at the moby section
    (header +0x44, second word, `n2`). The level loader `LoadLevelGameplay`
    (PAL `func_L00_002422D8`, src/overlays/shared/loaders_00240398.c; US
    load_level_gameplay.c) sizes everything from it.
  - The array is `(placed + n2) << 8`. Its pvars are `n2 << 7`, 0x80 per
    spare slot. The pool end is `base + (placed + n2 - 1) * 0x100`.
  - Everything after the array is bump-allocated from that point, so it moves
    with `n2`. Nothing sits at a fixed address.
  - Every level has 256 spare (255 usable, since the last slot takes the free
    mark) except level 17, which ships 400.
- **What the port does.** A wrap of the loader (libraries.tsv `wrap`; the
  mods' hook point sits under it) marks the header the loader names. The
  loader decompresses that header itself, so the raise happens in
  WadDecompress (`func_0020C468`, rac1/host/hand.c) as that decompression
  ends: `n2` becomes at least 768 (767 usable). A mod's run of the original
  loader sees the bigger pool too. The 0.8.4 guard stays, for a pool that
  still fills.
- **The limits checked** (code reading, and the loaders' allocations replayed
  against both discs):
  - **The level heap** runs up to 0x1FF8000 (the console's malloc arena and
    stack sit above it) with no check; in the port memory ends at 0x2000000.
    768 slots cost 192 KiB more than 256. Worst case (every placed moby kept,
    the largest ship and text), Kalebo III has 829 KiB to spare, Kerwan
    287 KiB, Gemlik 278 KiB, Veldin (final) 357 KiB and the other levels more,
    but Rilgar (5), Blarg Station (6) and Quartu (15) end within 0 to 65 KiB
    of the top. **Those three keep the disc's 255.**
  - **The moby grid.** Vanilla retains the retail grid (1,536 blocks and a
    signed-byte per-cell count). Expanded mode uses a separate 64×64 grid with
    32-bit counts and a 16 MiB pool of 32-byte blocks. If an insertion cannot
    allocate room, the moby retains its previous rectangle and OpenRAC warns.
    Both PAL and NTSC-U builds contain the expanded path; dense-cell gameplay
    and allocator-exhaustion runtime proof remain outstanding (docs/TODO.md).
  - **The target list** (0x70000800, 512 entries in the retail table, copied to the pointer
    table D_001C7C80, 512 words with its NULL): build_resident_visibility_list
    (`func_0020E6B8`) bounds neither; past 511 it writes into the next table
    and the scratchpad's group flags. Sparks don't count (no mode 0x1000), but
    placed mobys with it reach 803 on Rilgar and spawned enemies add to them.
    In expanded mode the port uses a separate 32,768-entry pointer table;
    vanilla uses its original 511-target table. The remaining 15-bit moby
    index range bounds expanded entries.
  - **Static collision cells.** OpenRAC Editor can now write an `RLCX` extended leaf for a cell that
    outgrows the retail 255-vertex / 4,080-byte form. The packer forces the level-data stream
    through virtual sectors so the game selects expanded RAM. The PAL/NTSC-U code builds, but
    a dense-cell or large-world level has not yet been run in the game. Query scratch grows
    dynamically within signed 32-bit indices and available memory. RLCI carries 32-bit leaf
    offsets for up to 0xFFFFFF leaves, RLCT extends root-to-slab offsets, and marked static
    collision queries reach positive coordinates below 131,072 units. Vanilla remains on its
    1,024-unit bounds and direct offsets.
  - **The renderer** draws from vectors; the only fixed cap is the port's
    4096-moby guard in render_native.c's mark_drawn_mobys. The game's own VU1
    packet buffers belong to the console renderer, which the port stubs.
  - **Indices** stay far below 15 bits (at most about 2,300 slots).
- **Rejected approaches:** moving the array after load (placed mobys, groups
  and the grid hold its addresses and indices), and a second overflow pool
  (`(m - base) >> 8` indices break outside the array).
- **The level packer:** `OpenRAC Editor's openrac/tools/gameplay.py` keeps the spare count in the
  header, so it could raise it for mods too.
- **Left:** Rilgar, Blarg Station and Quartu still have 255 slots, so a heavy
  spawner there can still fill the pool and reach the guard. A full pool at a
  CreateMoby whose caller doesn't check crashes the same way. Crash reports
  name the moby being updated, which helps spot them. docs/TODO.md has the
  rest.
- **Behaviour:** more effects alive at once than on a PS2
  (differences.json, `bigger-moby-pool`). The fix `fix_bigger_moby_pool`
  (More room for effects, on by default) switches it back: off, every level
  keeps the disc's 255 slots and the target list runs unbounded, as on a
  console (from the next level load).

Evidence and scripts: the port census (`OPENRAC_TMP_CENSUS`, a temporary
patch to `port/game/common/frontend.cpp`, not kept) and the fcheck census of
snapshots at SpawnFallingDebrisRing (0x2EBA58), frames 1390 to 1848.

## Ratchet & Clank: a class that is not a weapon or gadget loaded as one (T-63, T-64)

**Seen:** a player crash on 1.1.0 (NTSC, Windows, 12 mods), 2026-11-18:
Gaspar (level 9), game mode 0, about 300 frames after the Pilot's Helmet
scene, "read at game address 0x0AA65AAD".

**Why:** the hand slot (`hero.selected_item[0]`) held an item that is not a
hand item. Its class is not in the weapon and gadget class list
(`class_resource_ids`, US `D_001CBAC0`), so
select_world_object_resource_tables (US `FUN_00204a40`) ends its search past
the list, decodes whatever follows, and prepare_resident_class_render_data
reads a garbage pointer. With item 7 (the helmet) written into the hand slot
the port crashes the same way. The game itself only puts hand items there: the
helmet scene without mods plays and carries on. A mod most likely put the item
there; which one is not known.

**What the port does now:** the wrap of that function (rac1/host/figure_items.c)
does not decode a class that is not in the list and logs "class N is not a
weapon or gadget class: not decoded" once. Every class in the list is decoded
as before.

**Also seen (T-64):** a player crash on 1.1.0 (NTSC, Windows), 2026-11-18,
with the item randomizer: Novalis (level 1), game mode 5, buying at the
vendor, "read at game address 0xF4554950". The same three frames, called from
the vendor's selected-item preview (initialize_vendor_selected_item_mobys,
US `FUN_L00_0029b680`), which loads the class of the list's item under the
cursor. Not reproduced with the item randomizer 2.4.5 or 2.6.0 on Novalis
(Pyrocitor slot giving the Swingshot, the coordinates of Hoven or the
Hologuise, with and without the starting gear kept).

## Ratchet & Clank: a dead moby still solid (Batalia)

**Seen:** player reports on Batalia (level 8), with the item randomizer:
killed scoutbots and bomber tanks, and a broken pipe in the jungle, stay
solid where they were. Ratchet stands on air there. A lock-on weapon also
found no targets, as if a wall stood in the way.

**Why:** not known. DeleteMoby (`func_0020D678`) takes a moby off the moby
grid at once, and the collision queries read only the grid, so something
left a deleted moby on it. Not reproduced in the cloud on PAL or NTSC, with
and without the randomizer: crates, a scoutbot, the wall a bomber tank
breaks, and a death and respawn all left the grid clean.

**What the port does now:** the collision queries (rac1/host/collision.c)
log "deleted moby left on the collision grid: class N, state S" the first
time they meet a moby whose state is 0x80 or more. They still read it, as
retail does, so game logic does not change. The class in that line is the
lead for the real fix.
