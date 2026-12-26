# RAC3 online rooms past eight players

Online admission defaults to eight. PAL can support 16 players with a matching
build and server configuration. NTSC-U supports eight. The existing 24-row
storage and companion layouts are retained for compatibility.

Marks used below: **seen in game code** means read in the matched decompilation
(rac3-decomp `src/mp_core/` for the multiplayer executable, `src/levels/` for level 39 and the maps,
names as `func_XXXXXXXX` or `func_L39_XXXXXXXX`); **assumed** means nothing confirms it yet.

| Where | What it is |
|---|---|
| `host/mp_wide.c` (`mp_wide.h`) | the tables past slot 8, the width, the end of a match for slots 8 up |
| `mp/wide.json` | every instruction of the game that indexes one of those tables (see section 4 for coverage) |
| `mp/wide_c.tsv` | where those instructions' edits go in the functions' C, for what `wide_c.py` cannot tell by its rule |
| `mp/wide.py` | checks `wide.json` against `WIDE_TABLES` in `mp_wide.c` (it does not write it) |
| `host/mp_room.c` (`mp_room.h`) | the native room: members, READY, START, the writes into the settings |
| `host/mp_protocol.h` | the names of the relay kinds the room uses (`RELAY_*`) |
| `host/mp_net.c` and its modules (`mp_party.c`, `mp_dme.c`, `mp_netobj.c`, `mp_net_internal.h`) | the party, the DME stand-ins, the relay, the net objects (not described here) |

## 1. Design

The game's per-player state is sized for 8 in fixed tables ([MP_PROTOCOL.md](MP_PROTOCOL.md) 7.1).
The port widens them without touching the game's logic, which stays the game's own C:

- **Split tables.** Entries 0-7 of every table stay where the game keeps them; entries 8-23 live in
  tables the port owns. A room of 8 therefore touches exactly the memory it always did (8-player
  rooms stay byte-compatible by construction), and code not yet widened still sees slots 0-7.
- **hostgen sites** (`asm.wide` in `mp/hostgen.json` -> `mp/wide.json`). The file lists instructions,
  because those can be traced; at each one the function's C calls the host. `port/trespasser/translator/csource/wide_c.py`
  finds the expression of the C an instruction was compiled from: an access whose address starts at one of
  the tables the function's sites name and moves with something that is not constant, a comparison
  with 8 or 7. What that rule cannot tell is a row of `mp/wide_c.tsv` (function, edit, expression). A function
  whose edits do not all find a place in its C stops the build. A function that still runs from the
  disc's code has the same edits at the instructions themselves (`asmc.parse_wide`). The kinds of site
  (`KINDS` in `wide.py`):
  - `ea TABLE`: a load or store's address -> `rac3_mp_wide_address(addr, table)`. If `addr - base`
    lies in `[8*stride, 24*stride)` it moves to the port's table, else it is unchanged (idempotent,
    so a pointer mapped once is never moved twice);
  - `value TABLE rN` / `arg TABLE rN`: an element pointer formed by the instruction, or handed to a
    call (after the delay slot), mapped the same way (the remote players' table, names to strcpy);
  - `bound`: a slot count (`slti`/`sltiu` 8, a countdown from 7) -> `rac3_mp_wide_bound(game)` =
    game + slots - 8. The effect pool's 24 is the one exception, see 4.3;
  - `span`: the end pointer of a loop over a table (8 * stride) -> `rac3_mp_wide_span`, slots * stride;
  - `rowoff` / `rowptr`: the three `[row][slot]` sensitivity tables at 0x001A58D0 / 0x001A5930 /
    0x001A5990, where the slot is folded into an offset (`rac3_mp_wide_rowoff`) or a first entry
    (`rac3_mp_wide_rowptr`); slots 8-23 go to two banks of the port's;
  - `scratch`: an 8-byte array on a stack frame indexed by slot (map 40's 004255A0 and 00431768),
    whose element for a slot of 8 or more goes to a scratch the game never reads back.
- **Room width.** The selected game size is capped by the build, disc, server
  description and optional `OPENRAC_RAC3_MAX_PLAYERS` limit. After admission
  `room.capacity` bounds DME clients and gameplay slots. `rac3_mp_wide_set_slots`
  keeps a physical minimum of eight and returns to eight on teardown.
- **Net block and remote players.** The port's tables are in its statics (`openrac_guest_static`).
- **OBJECT_GAME_SETTINGS.** Its arrays' slots 8-23 are OBJECT_GAME_SETTINGS_WIDE, a port-owned
  companion (0x2E0 bytes: names 16x16, clans 8x16, skins/teams/clients/states/reservations 2x16,
  values A/B 4x16, accounts 4x16), relayed as `RELAY_OBJECT_WIDE` (kind 4: object id, bytes) just
  before the settings object, only in rooms of more than 8, and with the same owner/release rules
  (`mp_netobj.c` `gs_wide`). The game's DME type registry (475-byte limit) is not involved: the port's
  object store carries it. A console that has the game's settings object but not yet the companion
  maps slots 8-23 to a spare table of its own, so a write there is lost, not misplaced.
- **DME client indices** 0..slots-1 (`GAME_CLIENTS` = slots in `mp_net_internal.h`).

## 2. Index spaces and the mappings between them

Seven numbers all called "slot" or "client" meet in this code. They are different, and a mix-up
between two of them shows as a player that appears, vanishes or takes another's place.

| Space | Range | Where it lives | Stable? |
|---|---|---|---|
| **Session id** | any `s32` | the server's id of a connection: `member.id`, the `from` of a relay message, `room.players[].p.session` | for the connection |
| **Party order** | 0..count-1 | the position in the server's member list: `room.m[n]` in `mp_party.c`, `rac3_mp_net_member(n)` | no: a leave moves the last member into the hole |
| **DME client index** ("client") | 0..15 on PAL, 0..7 on NTSC-U | the server's stable slot (`PARTY_SLOTS`); `member.index`; the game's `client` everywhere: `D_001A5CD0.client` (net + 0x08), the settings' `clients[]` value, a DME event's `client`, the destination of `dme_send_one`; the key of `room.players[]` | yes, while the member is in the party |
| **Net list position** | 0..15 on PAL, 0..7 on NTSC-U | the net block's compact list of connected clients: `clients[]` (net + 0x148), indexed back by `slotByClient[client]` (net + 0x6AD); `lastMessage[]`, `lastState[]` are indexed by it | no: the game removes a client by moving the last entry into its place (func_001970F8) |
| **Settings slot** ("slot") | 0..15 on PAL, 0..7 on NTSC-U | one player's row of OBJECT_GAME_SETTINGS (`names[]`, `teams[]`, `clients[]`, `states[]` ...); also the index of the remote players table `D_0022F3D0[slot]` (its `data->slot`), the map's players array and the game-mode arrays; the key of `room.slot_client[]` | for the match |
| **Staging row** | 0..filled-1 | the n-th filled settings slot, in slot order; the staging screen's widgets | no: it moves when a slot above empties |
| **Local index** | 0 or 1 | which of one console's own settings slots (two local players); channel 17's first word, `RELAY_ROOM_REQUEST` byte 1, `L39_006D4ED8`'s `n` | no |

The staging key combines the session and local index. A console with two local players holds two
slots with one client (the join request, channel 16, carries `count` and two names, teams and
skins; seen in game code: `JoinRequest` and func_0019A6F8 in `src/mp_core/net/room_callbacks.c`).

### 2.1 How a client gets a slot

1. The party's host creates the settings object with its local players in the first slots and its
   own client in each (seen in game code: func_00199C80, `src/mp_core/net/game_settings.c`; a FAKEMATCH asm
   body). Everything else starts at client -1.
2. The server tells every console each member's stable slot (`PARTY_SLOTS`), and `mp_party.c` makes it
   `member.index`. `dme_report_members` then tells the game who is in the session: it calls the
   game's client callback with (kind 0 came, kind 1 went, client index).
3. That callback is func_001970F8 (`src/mp_core/net/client_event.c`, registered by func_00195810). A kind 0
   appends the client to the net list (`clients[clientCount]`, `slotByClient[client]`). A kind 1 clears
   every settings slot whose `clients[]` is that client (playerCount, state, team, names kept in
   `saved[]`/`names[]` by settings slot), then removes it from the list.
4. A joiner asks for slots on channel 16. The host's handler func_0019A6F8 checks the account
   (`accounts[]`), room (`maxPlayers`, `playerCount`), reservations and team balance, requires the
   client to be in the net list (`knownClient`), then puts the client in the first `count` empty
   settings slots (`clients[slot] == -1`), fills name, clan, team (func_00199C48), skin, ratings and
   account, bumps `playerCount`, publishes the object (func_0016EF40) and answers on channel 18.
5. The room reads the result: `read_slots` sets `room.slot_client[slot]` from each `clients[]` word
   (`rac3_mp_wide_settings(GS_CLIENT, slot)`, slots 8 up in the companion) every frame.

In a free-for-all without teams the game sets a slot's team to the slot index (func_00199C48: mode 2,
no team play, returns `slot`), so slots 8-15 get teams 8-15.

### 2.2 The mapping functions

| From | To | Function | Notes |
|---|---|---|---|
| session | client | `rac3_mp_net_client_of(session)` (`room_index_of`) | -1 when not in the party |
| client | member | `mp_net_room_member_at(index)` (`mp_party.c`) | the first match; two members with one index would shadow each other |
| party order n | session, client, name | `rac3_mp_net_member(n, ...)` | the room walks it in `read_members` |
| client | slot (the n-th of its slots) | `slot_of(client, local)` (`mp_room.c`) | -1 when it has fewer |
| slot | client | `room.slot_client[slot]`, `rac3_room_slot_client` | refreshed by `read_slots` |
| row | slot | `rac3_room_row_slot(row)` | stands in for func_L39_006C46F0 (the game matches the row's name text) |
| this console's local index n | row | `rac3_room_my_row(n)` | stands in for func_L39_006C4788 |
| row | whether it is this console's, and local index | `mp_func_L39_006C45C8` | stands in for func_L39_006C45C8 |
| client | net list position | `slotByClient[client]` (game's, `NET_SLOT_BY_CLIENT`) | |
| settings slot | settings entry address | `rac3_mp_wide_settings(offset, slot)` | the game's array below 8, the companion above |
| settings slot | results entry | `rac3_mp_wide_results(offset, slot)` | |
| client or slot | table entry in general | `rac3_mp_wide_address(addr, table)` | |

### 2.3 Limits of the game's own numbering

- **Player UID.** `func_00197498(type)` (`src/mp_core/net/client_event.c`) returns
  `(client << 28) | (type << 24) | counter`. The client has 4 bits, so clients 16-23 wrap to 0-7. The
  game compares `uid >> 28` with its own client (func_L40_00423E90's `D_001A5CD0.w8` test, and the
  channel 1, 3 and 4 attacker and victim UIDs). This caps admission at 16.
- **Talking mask.** GameSettings +0x19E carries clients 0-7. Byte +0x210 in the
  wide companion carries 8-15.
- **Channel 9.** Bit 25 of the word at +0x14 selects the first or second
  player of the sending client. Channels 14 and 15 have four-bit targets.
- **The pending-client list.** On the host, func_001970F8 stores each new client in
  `D_00240540[D_00241508++]` (an `.sdata` array with no size in the decompilation, 0x40 bytes to the
  next symbol `D_00240580`) and the net update zeroes the counter each frame (func_001959F8). More
  than 16 arrivals in one update would write past it.

## 3. The native room: the lobby's source of truth

The native lobby in `host/mp_room.c` tracks the full admitted roster. Medius
callbacks use at most eight complete rows, with both local players retained.

### 3.1 What the room owns, and from where

| What | Source | Where it lives |
|---|---|---|
| Who is in the room, their session and account name | the Server's room protocol: PARTY_INFO, PARTY_JOINED, PARTY_LEFT, PARTY_SLOTS, PARTY_HOST_CHANGED, PARTY_END (`mp_net.c` calls `rac3_room_members_changed`) | `room.players[client]`, keyed by DME client index (the Server's stable slot) |
| The settings slot each client plays in | the host's join handler (func_0019A6F8, channel 16; see 2.1). The room reads the settings' client words each frame | `room.slot_client[slot]` |
| Name, clan, team, skin, READY | the room: the name is always the server's (its account's, without the tag; a second seat adds " 2"), never the memory card profile's. A new player starts with the admission's clan, team and skin; then its own choices | `room.players[client]` |
| READY, team, skin changes | the online menus' READY and their team and skin picker (`mp_front_drive.c`), and the game's own slot update (L39_006D4ED8, now answered by the room): the host's room applies them; a joiner sends `RELAY_ROOM_REQUEST` to the host | the host's room |
| The room every console shows | `RELAY_ROOM_STATE` from the host: on a change, on any membership change, and every 150 DME updates (3 s at 50 Hz; a late or lossy console catches up) | each console's `room.players` |
| START | the host's START in the online menus; refused unless every joiner is ready (the host counts as ready, as the game's own count does) | `rac3_room_start` |
| The countdown | the game's own: START sets the match start time (settings +0x174, now + 4 s); the game's START shows `Starting...n` (text 0x1876, `func_L39_006C2C40`) from it and the room clock (net + 0x128) | `rac3_room_countdown` |
| Host migration | PARTY_HOST_CHANGED: the new host's room already holds the last state it was sent and becomes the one that decides and sends. The game's own staging leaves on a host change (its DME host callback), so in practice a host leaving still ends the room | |
| Results and scoreboard | the results block the map's end routine leaves (and the port's companions past 8, `rac3_mp_wide_end_results`), read by the online menus while level 39's results screen is open | `rac3_mp_wide_results`, by settings slot, empty names skipped |
| PLAY AGAIN | the room stays after a match. The host's press opens it again: the settings object goes back to what it was before START, with the same players. A guest's press asks the host with an ordinary slot request, which the host takes for that between a match's end and staging. Each console then drops the heroes' objects of the finished match and goes back to the staging screen when its player wants to; START waits until everyone is back and ready | `rac3_room_reopen`, `rac3_room_after_match` |

The rule kept from the game: a new player in the room clears every joiner's READY (a fresh vote).
In a team mode (the settings' team-play flag, +0x19D) the room puts a new player on the smaller of
the two teams; the admission gives every joiner its own pick, which left a whole Siege room on one
team.

The room's frame (`rac3_room_frame`, once per DME update, before the objects' changes go out):

1. leaves when there is no party (clears the room once);
2. takes the width from `room.capacity`, then `read_members` (party -> `room.players`, keyed by
   client) and `read_slots` (settings -> `room.slot_client`);
3. on the host only: `host_frame` (admits clients new in a slot, writes the staging slots) and
   `host_send` (the state to everyone when it changed);
4. logs the match's start once and clears READY for the next round when slot 0's state reaches 7.

### 3.2 The handoff to the match

The host's room writes the settings object (OBJECT_GAME_SETTINGS, and OBJECT_GAME_SETTINGS_WIDE
past slot 8) that the map and the match read:

- in the staging room, every frame, each filled slot's name, clan, team, skin, and state 0/6 for
  READY (only the states 0 and 6: START, the map's states and a leave or kick stay the game's);
  a write that changes nothing sends nothing, as the settings go out when their bytes change;
- at START, all of it again for every slot, every joiner at state 6, and the player count
  (+0x178) checked against the room's (a warning and the room's count if they differ); the game's
  own START (slot 0 state 7, the start time) follows in the same frame, so one publish carries both.

The two parts of the settings go out together: `obj_send` in `mp_netobj.c` sends the companion
(`RELAY_OBJECT_WIDE`) first and the game's object after it, and `obj_send_changes` resends both when
either changed. A joiner keeps a companion that arrives before its object.

From these the maps build the rest themselves when they load, through the match-side sites: the
remote players' structs and OBJECT_PLAYER_DATA (team from the settings), the players array, the
game mode's per-player records and team records. Those are each program's own memory, cleared at
every program load (`rac3_mp_wide_program_reset`), so the room cannot write them before the map runs; it
writes what they are built from.

At the end of the match the map's end routine (func_L39_00670D90 in level 39, a copy in every
map) fills the results block for the game's eight slots only. The port's wrap runs after it
(`rac3_mp_wide_end_results`): for slots 8 up it copies the names, flag, team and scores from the
settings and the port's game-mode tables, fills the team records (the game lists eight members
a team; a larger team lists its first eight), and decides a deathmatch winner again over every slot.
The host's channel 5 end message carries slots 0-7 of five game-mode arrays; slots 8 up travel
before it as `RELAY_MATCH_END_WIDE` (`rac3_mp_wide_end_pack` / `rac3_mp_wide_end_unpack`), and a
console with another width ignores them.

### 3.3 Wire

[MP_PROTOCOL.md section 4.6](MP_PROTOCOL.md#l6) specifies the relay bytes.
The host sends kind 6 with a session and acknowledgement per player. Bit 7
of the client byte selects local ordinal 1. A client checks the width and
membership before applying a snapshot. Kind 7 keeps the original eight-byte
request and appends the edit mask, sequence, name and clan. Legacy snapshots
and requests remain readable. Channel 17 carries leave and map-load updates.

### 3.4 The screens

The online menus' STAGING and GAME OVER screens show the room and its results
([MULTIPLAYER_UI.md](../../../../docs/port/MULTIPLAYER_UI.md)): `mp_front_state.c` reads the players
with `rac3_room_player_at` and the results from what the map left (`rac3_mp_wide_results`). READY, a
team or a skin chosen there goes to the room through `mp_front_drive.c`. The game's own staging
screen runs unseen under them and takes the host's START (`rac3_mp_ui_start`), so its countdown and
its map follow as they do offline.

### 3.5 Lobby-side sites dropped (15, level 39)

The room answers these four functions of level 39's staging code (`mp/libraries.tsv` wraps in
`mp_room.c`, carried to NTSC-U), so their sites are gone from `mp/wide.json`:

| Function | What the game did | Sites dropped |
|---|---|---|
| L39_006D4ED8 | a slot's change (READY, team, skin, leave): the host wrote the settings, a joiner sent channel 17 | 006D4F64 bound; 006D4F7C ea GS_CLIENT; 006D4FEC ea GS_NAME; 006D5020, 006D5034 ea GS_CLAN; 006D5048 ea GS_TEAM; 006D5054 ea GS_SKIN; 006D505C ea GS_STATE |
| L39_006C4788 | the staging row of this console's n-th slot | 006C47C0 ea GS_CLIENT; 006C47E0 bound |
| L39_006C46F0 | the slot of a staging row (by the row widget's name text, which has no widget past row 8) | 006C4734 ea GS_CLIENT; 006C4760 bound |
| L39_006C45C8 | whether a staging row is this console's, and which of its slots | 006C4640, 006C4694 ea GS_CLIENT; 006C46B4 bound |

Each wrap falls back to the game's own code outside a room (offline, NTSC-U, whose tables stay 8),
where the game's 8 slots are all there is.

Kept on purpose (lobby side, still the game's): the staging screen's per-frame check L39_006C30A0
(its READY branch for split-screen local players and its join answers; the START byte it sets is
the room's, through its wrap), the staging handler L39_006C1730 and row fill L39_006C20B0, the
team and skin picker L39_006CBC70, the CREATE page, and every core site (DME admission, the slot
update handler 0x0019A4D0 that takes the maps' state 8).

## 4. What is widened, and where

The PAL tables support **16** gameplay slots and client IDs 0-15. The 24-slot settings
layout is retained for interoperability. See section 4.8 for the limit and
section 4.9 for the new use of one previously unused byte.

`WIDE_TABLES` gives the translator the IDs for 106 tables and special
operations. A regular table has a base, stride and index space. An `ea` site
maps a memory operand. A `value` site maps a register after the instruction
and an `arg` site maps one after the call's delay instruction. These also
cover calculations that need to change before the final address is formed.
There are 8,220 instruction addresses in `wide.json`, including 204 in the
core and 662 in the lobby.

### 4.1 The net block (core, D_001A5CD0, `MpNetworkState` in rac3-decomp `include/structs/mp_net.h`)

The third column gives the matched field for each existing table name.

| Table | Address | Game field | Indexed by | Sites in core |
|---|---|---|---|---|
| NET_CLIENT_BY_SLOT | net + 0x148 | `clients[8]`, the DME client at each list position | net list position | func_001959F8, func_00195F98, func_001970F8, func_0019A6F8 |
| NET_RECEIVE_TIME | net + 0x68C | `lastMessage[8]` | net list position (via `slotByClient[client]`) | func_00195810, func_001959F8, the sixteen channel handlers of `198A38.c` (func_00198A38 .. func_00198FF0) |
| NET_SLOT_BY_CLIENT | net + 0x6AD | `slotByClient[8]` (also `indices`) | DME client | the same handlers, func_001959F8, func_00195F98, func_001970F8 |
| NET_STATE_TIME | net + 0x7B0 | `lastState[8]` | net list position | func_00195810, func_001959F8, func_00198D98 |
| NET_SLOT_BYTES | net + 0x7D5 | `saved[8]`: a leaver's name was kept | settings slot | func_001970F8, func_00198478 |
| NET_SLOT_NAMES | net + 0x7DD | `names[8][16]`: the kept name of a leaver | settings slot | func_001970F8, func_00198478 |
| NET_SLOT_REQUESTS | net + 0x640 | `requestClient[8]` (`requestedBy` in func_00198478) | settings slot | func_00198478, func_0019A4D0 |
| NET_SLOT_VOICE | net + 0x660 | `requestState[8]`: how a slot was released (not voice) | settings slot | func_0019A4D0 |
| NET_PLAYERS | 0x0022F3D0 | `D_0022F3D0[8]`, a 0xC70-byte `NetPlayer` per remote player | settings slot (`PlayerData.slot`) | func_00199050, func_001990D8, func_001998C0, func_00199A60, func_00199B00, func_00199B78, func_00199BE8, func_0019A180 |

`func_00199050` starts at `NetPlayer[7].player`. Its countdown, starting displacement
(`7 * 0xC70 + 4`) and store all move together. The pointer stays linear until each store, so the
walk crosses from the extension back into slot 7. Both allocation and DME reset restore client -1
in the net-player and pending release tables.

### 4.2 The settings object (core and level 39)

The 10 `GS_*` tables are the arrays of `MpGameSettings` (`names`, `clanTags`, `skins`, `teams`,
`clients`, `states`, `reservations`, `ratingA`, `ratingB`, `accounts`) at +0x000, +0x080, +0x0C0,
+0x0D0, +0x0E0, +0x0F0, +0x100, +0x110, +0x130, +0x150, indexed by settings slot. Core functions
that index them: func_001970F8 (a client leaves), func_0019A460 (talking, channel 19),
func_0019A4D0 (slot update, channel 17), func_0019A6F8 (join request, channel 16); in level 39,
func_L39_00575CC8 (GS_CLIENT, GS_STATE) and func_L39_00635270 (GS_NAME, GS_CLAN).
Slots 8-23 of each array are in OBJECT_GAME_SETTINGS_WIDE, in table order
(`wide_object_offset`).

### 4.3 The programs' own tables (level 39 and the maps 40-53)

Each program (39 and every map) has its own copy of these, so `wide_base` looks the program up in
`wide_program[]` by `openrac_game_loaded_overlay()` (39 to 53). Call `rac3_mp_wide_program_reset(overlay)` after
selecting each loaded program, even when reloading the same map. It clears program tables and only
clears results on entry to a map. Table lookup also observes changes through the executable.

| Table(s) | What | Index | Sites (all programs) |
|---|---|---|---|
| MAP_PLAYERS | the program's players array, a pointer a slot (`D_L39_0024CE20` in level 39) | settings slot | 1,784 |
| MAP_PLYS | the remote players' structs, 0x4DC0 each (`D_00315040` in map 40) | settings slot | 15 |
| PLY_MODE | a camera-mode byte a slot at 0x001A58B4 (profile struct + 0xA4); with `rowoff` for the three sensitivity tables | settings slot | 901 |
| SLOT_A .. SLOT_E | per-program per-slot words and arrays: moby ids a hero owns (SLOT_C), the hero's state machine (SLOT_D), marker mobys (SLOT_E) | settings slot | 90, 30, 255, 489, 95 |
| EFFECT_POOL | the effect descriptors: 24 in the game, four additional entries per slot (56 at width 16) | descriptor | 30 |
| MODE_SCORE, MODE_SUICIDES, MODE_COLUMN_A..D, MODE_SHARE, MODE_WEAPONS | the game-mode struct's per-player arrays (kills and deaths, suicides, the modes' columns, per-weapon counts) | settings slot | 135, 60, 20/0/43/43, 0, 120 |

`MODE_COLUMN_B`, `MODE_SHARE`, `RESULT_NAME` and `RESULT_COLUMN_B` are
accessed through the host helpers. The results block at 0x001FD7E8 is
also read by the original lobby and ratings code.

The catalogue check covers 213 distinct overlay functions with sites,
including 174 in level 39. Matching copies use the same operations at the
same relative addresses. The map groups below include all maps 40-53.

| Maps | Sites per map | Push moby | Siege damage |
|---|---:|---|---|
| 40, 41, 44, 50, 51 | 549 | yes | yes |
| 42, 43, 45, 52, 53 | 542 | no | yes |
| 46, 48 | 494 | no | no |
| 47, 49 | 501 | yes | no |

### 4.4 Fixed map data

The record at mode +0x20C contains map objectives. `func_L39_0053DC78` looks up a moby
in +0x40 and tracks its health at +0x108, +0x128 and +0x148. `func_L39_0066F628` counts
entries whose moby ID differs from -1. Keep both spawn lists and all nine arrays at the
map's original size. This includes the outer objective searches in `func_L39_005DC508`
and `func_L39_00671448`, and the ownership tally in `func_L40_0041D5A8`. The hero and
owned-moby scans inside the spawn selector still use the room width. The eight bits of
settings +0x199 in `func_L40_00422870` select weapons.

Channel 5 +0x12 copies eight objective owners from +0x88 (`func_L39_0066F948`,
`func_L39_0066FA90`). Only the end message's scores, suicides and three columns have
a per-player companion.

Channel 12 objective damage on the ten maps with `func_L40_004250A0` (kinds
1 and 2) and `00431568` (kinds 0 and 1) ends in one unsigned byte per
attacker. The terminal event has just the counts. The delta first carries
a damage float. Preserve the original eight bytes at the same offsets.
Wide writers append slots 8 through width - 1 and use `00662AA0` to set
the six-bit payload length. Old receivers copy the first eight and skip the
rest via the length. New receivers accept either eight or the negotiated
count after the cursor, dropping inconsistent credit arrays. The two
pending-event readers merge the high bytes before the next hit. Each
handler leaves its original stack and loop at eight and adds high credits
to MODE_SHARE separately.

### 4.5 Hero, client and profile walks

The collision filters in `func_L39_0051F740` and `func_L39_0054B4B8` use the gameplay slot.
`func_L39_00536EB0`, `00537738`, `0053BB08`, `0053BE50` and `00671448` must use the same
SLOT_C lists for the counts, the individual moby IDs and the pointer passed to the insertion
routine. The limit on mobys within one list stays fixed. `func_L39_005BD300` walks state
machines to the end of SLOT_D. Several writers recompute the address of the timer after
writing the state. Both stores have to move.

`func_L39_00630548`, `0063C840`, `0065F4B8` and both checks in `00663DA8` schedule
work every eight frames. Only the temporary slot operand of each comparison takes its low
three bits. `func_L40_0041B9F0` scans local and opposing heroes, `00423310` scans nearby
heroes, and `003EE130` selects and rereads the closest NetPlayer. The marker creation
loop in `func_L39_0066B7C8` has a matching bound in every copy, including maps 50-52.

Three small arrays move as a whole in a wide room. Each base formation has a `value` site.

| Table | Index and purpose |
|---|---|
| PROJECTILES | DME client, 24 moby pointers per client. Allocation, deletion, creation and the three-byte update in `0054AA20`, `0054ABC0`, `0054AC10` and `0054C780`. |
| SLOT_VECTOR | Gameplay slot, one vector in `0063F0C8`. |
| VISIBILITY | Local view then gameplay slot. Both row offsets in `00635270` use the new pitch before the slot is added. |

`func_0019A180` reads the camera byte and walks the three sensitivity rows in the same
banks as the map constructors. `func_L39_0061BFF8` clears the camera bytes backwards.

### 4.6 World ownership and directed events

`func_L39_0066C4D8` uses the same compact list as `0061CF78`. Choose the next live
client in numeric order, wrapping at the active width. The old owner's index terminates
the loop if no candidate remains. With owner -1 the search starts at zero.
The translated caller still performs the transition
and sends its existing ownership event.

The election keeps no state, so it repeats by design. `func_L40_0053F7F0`
assigns each moby to client `index % count`. While that client is gone it
asks again for every such moby on every frame. `func_L39_0066C5B0` asks each
frame until the new owner's event 6 arrives. The `wide election` line therefore
appears once for each departed owner's answer. It is logged again only when the
set of live clients changes or a program loads.

Channel 12 carries only three bits of sender between the length and the delay.
`func_L39_006628F0` also receives the DME client as argument 3. Keep that client in
the queue node's unused byte +0x56, outside the transmitted header and payload.
`006625A8` stamps local events and `006629B0` restores the sender at dispatch.
The world constructor in `0066D580`, the objective test in `L40_0041D5A8` and the
three accesses in `L40_00434418` use this identity. The destination at +0x50 and
the event header on the wire stay unchanged.

The synchronization moby keeps a response word, a flag and a 12-byte entry per client.
`L40_00434270`, `00434418` and `00434AB8` share one set per moby. Starting a round
clears responses while preserving pending entries. `004349A0` schedules by numeric rank
among live clients. The presence arrays in `00434AB8` and `L39_00672248` use private
bytes after index 7 so FFA team IDs and DME clients never index adjacent stack locals.

On maps 40, 41, 44, 47, 49, 50 and 51, `func_L40_00413978` initializes eight
elements each in eight parallel arrays at pVar +0x10 through +0x1CF. Keep that
initializer at eight. On create, copy the -1 and phase defaults into fresh
banks per pVar. During an update, use the full slot for the hero and next
iteration, then select a bank and wrap both the word and vector indices. This
also fixes the two previously widened initializers on maps 47 and 49.

The departure walk in `func_L39_0061CC70` passes each saved name through
`NET_SLOT_NAMES`. The on-screen queue stays at eight. Before a ninth notice,
`func_L39_006703B0` retires the one nearest expiry using the same timer and
text swap as normal expiry. The ninth timer would otherwise overwrite the
count. Across all 15 programs the text starts at mode +0x218.

### 4.6.1 Playing on offline after a lost room

`func_L39_005FBF18` lets a console play on alone when its match loses the
connection. It copies the local players' PlayerData and the settings, then
marks the console as kept. During the mark the teardown spares its NetPlayers
and skips `func_001990D8`. The port's conversion (`mp_dme.c`) does the same
for slots 8 and up:

- `rac3_mp_wide_keep_settings` copies slots 8-23 of the settings with the
  game's copy at `D_002359E0`. The teardown's leave callbacks clear departed
  players in that copy.
- `rac3_mp_wide_play_offline` clears the net block's extra rows but keeps the
  remote players' table and the profile byte for each slot.
- The room's width stays at its size until a program other than level 39
  loads, or a new room or session starts. Level 39 keeps it because its results
  screen reads slots 8 and up.

### 4.7 Lobby requests and ratings

`func_0019A4D0` queues the matched local ordinal with each release. The four
senders (`func_L39_006C30A0`, `006CC018`, `006A0540`, `006A5F30`) now walk
slots 1 through the last, use both extended request arrays and send the
original ordinal in the channel 17 index word. A hole in the slots between
acceptance and reply cannot renumber it. The first function also counts
high ready slots. The secondary controller walks all compacted rows
at `006C3630`. Its physical pad search at `006C3494` stays at eight. The
four READY calls and the picker at `006C3A7C` pass the name in r6 and
clan in r10 through the same companion mapping as team, skin and state.
`006C1730` checks the kick state at the same slot as the
client, and `006C3670` reads both rating values from the same slot.

### 4.8 Identity and packet audit

The **PAL limit is 16**, both gameplay slots and DME IDs 0-15. NTSC-U
remains at eight without carried sites. `rac3_mp_wide_limit()` is the
capability to apply before advertising or admitting a client. Clamping the
local table walk cannot reject an already assigned high client. The 24-slot
storage layout stays in place for compatibility. This supersedes the
capacity and channel 9 assumptions in sections 1-3.

- `func_00197498` packs creator, type and counter in 4, 4 and 24 bits.
  `func_L39_0061D800` uses 4, 4, 12 and 12 for creator, type, generation
  and index. A fifth creator bit would overlap the type or require a new
  encoding, with no discriminator on the wire. Channels 1, 3 and 4 use
  full UID lookups (`0061BFB0`, `0061D1D8`, `0066E010`).
- Checked right shifts by 28 across the multiplayer programs. Ownership
  comparisons are in the copies of `func_L40_003D59B0`, `003EEE80`,
  `0040B1D0` (twice), `0040BCF0` and `00423E90`. `func_L39_0066CB78`
  omits the 0xF creator from a selection sum. It still uses a full UID
  for identity. Both hero scans include high slots.
- Channel 9 (`func_L39_00677740`) calls `0061BED0` with the sender and bit
  25 of the word at +0x14, the local ordinal. Bits 28-31 select controller
  deltas for `0066F260`. The actual four-bit targets are in channels 14
  and 15, `00677A20` byte 2 and `00677BB8` byte 13. Changing just one UID
  generator would still misdirect both actions.
- `func_001970F8` queues arrivals at 0x00240540, with 16 words before
  voice state. Saturate the append index during churn until `001959F8`
  clears the count. The compact membership list is independent.

### 4.9 Voice state

The settings mask at +0x19E stays a byte. For wide rooms, the byte at
**OBJECT_GAME_SETTINGS_WIDE +0x210** contains the mask for DME clients
8-15 (bit 0 = client 8). This is the low byte of the unused slot 16
reservation in the 0x2E0-byte layout. Older hosts zero the unused word,
older readers ignore it and no packet changes length. Keep the identity
limit in section 4.8 in force before reusing this layout. The next game
option at +0x19F stays intact.

`func_0019A460` and `0019C2C0` update the combined mask. `func_L39_006C20B0`
reads it. Decoder and mute words at 0x00240660 and 0x00240680 are separately
indexed by client, including initialization, assignment, recycling, expiry
and mute queries. `0019CA28` finds the local team by settings slot. A leave
clears the client's bit and both words. The headset library remains stubbed.

### 4.10 Results and rematches

The channel 5 companion has nine bytes per additional slot. In order these
are the arrays at mode +0x18 (four bytes), +0x198 (two), +0x38, +0x48 and
+0x50 (one each). Validate its complete length before writing any field.
The DME layer must pair this with the correct base message and match.

`func_L39_006A83B8` still initializes the eight original widgets. The local
winner search and Siege share total cover all slots. A high FFA winner's
name comes from the bounded results snapshot, independent of the widget's
eight names and the current lobby members. `006A74F8` checks all slots and
skips duplicate accounts when offering a rematch.

The original 0xA4-byte team records hold eight IDs, three arrays of eight
floats and aggregates at +0x80. `capture_teams` takes a second snapshot in
slot order for all teams. The site selects the array before calculating
the member address, so member eight cannot overlap the next column. The
rating functions `006DEB68`, `006DEDF8`, `006DF640`, `006DF760`, `006E0150`,
`006E0298`, `006E05C0`, `006E0688`, `006E0730`, `006E07E8` and `006E08A0`
use the full counts, ratings, scores, performance and weapon records.
`006E1108` is an auxiliary fixed eight-row telemetry packet. Keep its ID
list restricted to original slots so a high ID cannot index its stack
arrays. No change to the ladder or telemetry packet format.

### 4.11 In-match scoreboard and colors

`func_L39_005DF510` initialized and sorted a 24-byte group per team and
a 28-byte node per player, with both arrays on the caller's stack. Move
both arrays and all frame-relative reads in `005DF8F8` and map each
settings name as the pointer advances. There are 16 text rows. Omit team
headings when the combined count would exceed 16, preserving all players.

The RGB tables in all 15 programs contain the same eight triples. Their
readers in `0053E300`, `0055E798`, `005E16D8`, `0066ACA8`, `0066C788` and
`func_L40_00425BF0` use a full palette for FFA. `0041DC00` uses only the
first two fixed colors. `0055D598` needs packed marker colors past the two
in its own table. The localized team-label lookup in `0066C7D8` stays
within eight strings even while sorting hidden FFA headings. `0066FF08`
uses the saved name for a high FFA winner.

`005E16D8` has eight directional indicators (widgets 0x30004 through
0x3000B). Scan past holes until eight indicators are actually drawn or
the last hero is visited. Do not use later HUD widgets as indicators.

The mute-list refresh in `006C1730`, the account search in `006A6938`
and the recent-player scan in `006C4148` also use the full slot range.
The recent list keeps its 11-entry replacement policy. Of the four wraps
in section 3.5, `006D4ED8` also falls back to the game for a missing local
assignment during a room. Its search, name and clan copies, terminators
and slot stores have sites again. The fixed row widgets and controller
lists retain their own bounds.

## 5. Traps found

- An `arg` site is the address of the call, not of its delay slot. Getting that wrong left slots 8
  and 9 without a hero.
- Loops written as pointer walks with a counter (`li rN,7 ... bgez`) need `bound` sites on the
  counter and `ea` sites on the walked loads; the dataflow script does not find them alone.
- The host's slot update handler (core 0x0019A4D0) stores a slot's in-game state with a `sh` at
  0x0019A5FC, and copies the clan at 0x0019A628: both need sites, or slots past 8 never reach the
  start barrier.
- The match clock reads the EE's timer 1 count (0x10000800). The port has no timer page, so
  `timer1_feed` (`mp_dme.c`) puts the real time there (a 16-bit counter, 576 ticks a millisecond).
- Level 39 has its own copies of the moby evaluator, draw side and texture upload. They need
  `mp/libraries.tsv` rows (`rac3MobyChainMenus`, `rac3MobyDrawSideMenus`, `rac3MobyTexturesMenus`),
  or START crashes on the DMA registers.
- `OPENRAC_NO_RENDER=1` runs a test client at about 8% of a core, with the same frame count for
  scripted presses, so a big room can run on a few machines.
- The game's own staging code finds a row's slot by comparing name text (func_L39_006C45C8,
  func_L39_006C46F0), which is why those two are answered by the room.

### 5.1 Repeating the audit

Run the checks below from the repository root. The optional catalogue
argument takes the matched rac3-decomp checkout's functions.tsv. It checks
for missing sites as well as differing registers, tables and bounds. The
ordinary check needs no disc. The hostgen tests here ran with Python 3.14.

```sh
python3 port/game/rac3-pal/mp/wide.py --check
python3 port/game/rac3-pal/mp/wide.py --check --catalogue "$DECOMP/config/levels/functions.tsv"
python3 -m unittest discover -s port/trespasser/tests -p test_rac3_mp_config.py
python3 -m unittest discover -s port/trespasser/tests -p test_wide_c.py
clang -std=gnu11 -Wall -Wextra -Werror -fno-strict-aliasing \
  -Iport/game/rac3-pal/host -Iport/game/common/include -Iport/runtime/include -Isdk/include \
  port/tests/rac3_mp_wide_test.c -o rac3_mp_wide_test
./rac3_mp_wide_test
```

With the disc, `discdiff.py` runs a function's own instructions with the edits of `wide.json` beside its
C with those of `wide_c.py`, in rooms of 8 to 16 players, and lists the sites that no trial took past
slot 8 (GEN is hostgen's output for `mp/`):

```sh
python3 port/trespasser/translator/proof/discdiff.py --game port/game/rac3-pal/mp --baserom "$DECOMP/baserom" \
  --gen GEN func_0019BDE0 func_L39_0061BFB0
```

For the PAL audit, enumerate the matched functions and their copies, trace
indexed addresses from the network, settings, players, mode and profile
bases, then check pointer walks and slot arguments by hand. Inspect comparisons
with 7, 8, 15 and 16, shifts by 28, low-bit masks, fixed local arrays and
each access to a hero's slot (+0x2544) or team (+0x2548). Check the actual
load, store or call and its delay instruction against the PAL image.

- Keep the 16-sample sequenced state queue in `func_0019AF90`, the 16
  controller bits in `0065F4B8`, the eight input devices, weapon options,
  projectile ID history and objective lists at their original sizes.
- `func_L40_003F0B28` checks every hero marker but limits the list attached
  to each marker to its eight allocated items. `004132C8` receives a
  four-bit event kind equal to the slot from `00413200`. The payload carries
  the full player index. `00423528` walks weapons, not players.
- The two Siege sides in mode +0x1F8 and map-specific objective ownership
  lookups use mode teams 0 and 1. The room must validate mode teams before
  START. FFA uses the full slot as team. Its presence, color, results and
  ratings consumers are covered above.
- The eight widget rows in the original results and staging screens remain
  fixed. The online menus' lists show every player. The Medius player-list
  storage is separate from these slot arrays.
- With `OPENRAC_RAC3_NET_LOG=1`, count `wide reset`, `wide create`,
  `wide destroy`, `wide join`, `wide leave`, `wide election`, `wide release`, `wide clamp`,
  `wide offline`, `wide offline end` and `wide drop=`. Re-enter the same map, reuse a DME ID and compare a
  two-player match at widths 8, 9 and 16 before filling the room.

## 6. Bots

A host can fill its room with bots: up to 7, on easy, normal or hard. CREATE GAME has a row for
each when the server allows bots (`MAX_BOTS`) and the system can run a second game (not Android).

A bot is a copy of the game without a picture or sound that the host's game starts. It logs in with
a ticket from the server and joins like a player, so the rules of the match are the same for it.
The server's side is in its `docs/protocol.md`, "Bots".

| Where | What it is |
|---|---|
| `host/mp_bot_host.c` | in the host's game: tickets, starting and ending the copies |
| `host/mp_bot.c` | in the copy: the way into the room |
| `host/mp_bot_sense.c` | what the bot sees, hears and remembers |
| `host/mp_bot_goal.c` | where it goes: nodes, flags, weapons, health |
| `host/mp_bot_fight.c` | what it does in a fight |
| `host/mp_bot_aim.c` | how it turns the view |
| `host/mp_bot_brain.c` | puts these together into one pad |
| `host/mp_bot_nav.c` | where it can walk |
| `host/mp_bot_link.c` | its movement on the way to the server |

### What a bot may do

A bot only presses buttons and moves sticks. One thing goes without buttons: after a death it sets the
map screen's choice of the place to live again, as a player does there. It gets no extra health, damage or weapons. It sees what
is in front of it and not behind a wall, reacts late, and its hand shakes. The skill sets these
limits and how often it uses a trick (`struct mind_traits`). At each life it draws a new character:
how bold it is, its favorite weapon and its taste in ways. So no two matches are the same.

### Ways

There are no paths made by hand. A bot looks at the map's own collision with rays and builds a graph
of the places one can walk or jump to, so a custom map works too. Pads and teleporters are ways of
that graph. It grows while the bot plays and is kept on disk for the next match. A place where bots
fall or get stuck costs more from then on, and so does ground that a node's turret of the other team
watches, as long as that turret stands.

### Cost

- A copy draws nothing, makes no sound, and has a low priority.
- The host's game does not run the bots' minds. It hands their movement on.
- The bots of one machine tell each other their movement through pipes. To the server goes one stream
  for all of them: a [bundle](MP_PROTOCOL.md#repeated-movement) whose number of acks is 255, then for
  each sample its length (u16), its bot's session (u32) and the sample. The server's acks name the
  bot as the source.
- Each sample goes three times, and again after 120 ms without an ack. After 250 ms it also goes
  over TCP.
