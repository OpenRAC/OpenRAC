# Online records and settings

## Interface

The game thread calls the functions in [mp_front_parts.h](../host/mp_front_parts.h).
Both releases use the same code. The front end borrows the arrays for one frame.

* `rac3_front_fill_records` publishes personal facts, the player's overall standing and the selected ranking.
* `rac3_front_records_command` handles opening STATS, refreshing STATS and paging a ranking.
* `rac3_front_fill_settings` publishes five pages of controls from the Multiplayer tab's stores.
* `rac3_front_settings_command` consumes setting steps and text edits, returning zero for other commands.

Set the stage and player before filling the record. The caller owns the list of people
played with. The game browser retains its own searching flag.

## Rankings

Opening STATS loads the first overall page. For a different board send
`OPENRAC_FRONT_DO_RANKS` with its ID and `value = 1`. Continue with the same ID and
`value = rank_count + 1`. Ties occupy separate rows. The screen currently sends ID 0.
The IDs below are local to the front end.

| ID | Board | Retail ladder type and sort column |
| --- | --- | --- |
| 0 | Overall | Player 0, column 1 |
| 1 | Siege | Player 0, column 17 |
| 2 | CTF | Player 0, column 19 |
| 3 | Deathmatch | Player 0, column 18 |
| 4 | Clans | Clan 1, column 11, the four best members' average |
| 100 + column | Player sort | Player 0, columns 1-11, 17-64 and 66-96 |
| 200 + column | Clan sort | Clan 1, columns 7-16 |

The port reuses `PACKET_STATS` (14) with read (2), page (3) and position (4).
Class zero is internal. Replies never enter the game's Medius queue.
The existing queue allows a burst of eight, refills twice a second and times out at
4.5 seconds. The front end leaves the final queue slot for the game. Each page
has at most 32 rows. A pending request for an opcode prevents a second front-end
read of the same kind. A malformed page cannot replace part of a list.

The five boards and one alternate sort have fixed storage for 4,096 rows each.
The server supplies the total. Reopening within 30 seconds reuses the last page.
Refresh, a return from results and a change of account or ranking source invalidate
cached data. A guest has no ranking. Failed reads leave the last good rows in place.

## Screen 35 and the retail row

Source references below use the PAL decompilation under
`src/levels/39_multiplayer_menu/` unless a path starts with `src/`.
The categories are in `L39_006C46F0.c:215-231`. The table read by
`L39_006C69C0.c:31-45` associates each label with a stat ID and format.
`L39_006C5CC8.c:298-310` selects the column. `L39_006C69C0.c:263-315` requests
the player page, position and row. Lines 464-511 handle clans and 554-567 format values.

Columns are zero-based signed integers. The table follows the order in the headings.
Rating scores use hundredths. The game writes ratios and per-game averages in
ten-thousandths, including zero when the sample is too small
(`L39_006DC228.c:2581-2622`). Reading those values preserves the game's thresholds.

| Page | Rating, games | Wins, losses, W/L | Kills, deaths, K/D, suicides | Base damage, nodes | Per game in column order | Source in `L39_006DF760.c` |
| --- | --- | --- | --- | --- | --- | --- |
| Overview | 1, 11 | 2, 3, 4 | 5, 6, 8, 7 | 9, 10 | 69-73 kills, deaths, suicides, nodes, damage | 57-83, 92-100, 227 |
| Siege | 17, 46 | 38, 39, 40 | 41, 42, 43, 66 | 44, 45 | 74-78 kills, deaths, nodes, damage, suicides | 144-164, 205-227 |
| CTF | 19, 64 | 54, 55, 56 | 57, 58, 59, 67 | 60, 61 | 79-85 kills, deaths, nodes, damage, captures, saves, suicides | 179-227 |
| Deathmatch | 18, 53 | 47, 48, 49 | 50, 51, 52, 68 | None | 86-88 kills, deaths, suicides | 165-178, 205-227 |

CTF captures and saves use 62 and 63. Base damage accumulates the player's percentage
of team damage. The player's clan wins and losses use 13 and 14. Column zero identifies
the city (`L39_0068BAD8.c:219-221`).

Weapon columns 20-37 are nine pairs of deaths then kills. The pairs in order are
N60 Storm, Lava Gun, Gravity Bomb, Flux Rifle, Mine Glove, Morph-O-Ray, Blitz Cannon,
Rocket and Wrench. The text IDs 0x17BF-0x17D0 and the low halfword read as kills in
`L39_006E0D90.c:280-282` resolve the reversed field names in
`L39_006DF760.c:8-11,102-128`.

Extras use 89-91 for squats, per game and per kill, 92-94 for times squatted on,
per game and per death, and 95-96 for team squats and per game
(`L39_006DF760.c:84-91`, text IDs 0x18D6-0x18DD).
The row has no vehicle totals or elapsed play time.

Clan columns 7-10 average all members, and 11-14 average the best four in each
category. Both groups use overall, Siege, Deathmatch, CTF order. Columns 15 and 16
are W/L and K/D. Kills, deaths, wins and losses occupy 0-3
(`L39_006DC228.c:2486-2491,2554-2571,2695-2716`).

The first 32 career bytes contain four float ratings followed by four deviations,
in Siege, Deathmatch, CTF, overall order. The game uses their means for overall.
See `L39_006E0B18.c:39-42,87-110`, `src/mp_core/net/reservation.c:91-110`
and `L39_006DC228.c:2409-2431`. Only known, finite positive estimates are shown.
The check fields in `src/mp_core/net/ladder.c:242-260` supply no extra counters.

## Verified records

The [verified index](MP_PROTOCOL.md#medius-reads) has nine columns, sometimes
padded to 100. A selected launcher index takes precedence. A direct or hubless server
needs an INDEX announcement to provide a local ranking. Verified ID 0 sorts by
points, and IDs 100-108 sort by the corresponding column.

| Column | Meaning |
| --- | --- |
| 0-2 | Points, completed games, wins |
| 3-6 | Kills, deaths, suicides, kills minus suicides |
| 7-8 | Unfinished games, seconds played |

Completed games include draws. The record shows losses and draws together and leaves
the card's separate losses unknown. K/D is shown when deaths are positive. The index
supplies no weapon, vehicle, mode or clan breakdown. Career estimates stay separate.

## Shared preferences

The settings list holds 68 controls and four headings. It rebuilds on a change to
the stored values, language, device names or profile. Integer options use the same
`game_*` keys as the Multiplayer tab. Visibility goes through the launcher profile.

| Page | Controls |
| --- | --- |
| Voice | Voice chat, volume, mute me, push to talk, talk button, microphone, output, mic volume, detection level, 3D sound, mono and data saver |
| Chat | Text chat, swear filter, quick chat only, join and leave messages, quick chat and ping buttons, eight custom messages and eight wheel positions |
| Privacy | Player card visibility and invisible status |
| Display | Chat lines, duration, text size and background, team markers, scoreboard device icons and speakers |
| Connection | Find Game and Hosting share input, five platforms, ping, trust, voice and block rules. Find Game also filters locked, full and unjoinable games. Hosting can hide a game or remove idle players. |

The four switches `game_chat_events`, `game_ping_markers`, `game_score_badges` and
`game_voice_overlay` default to on. They affect the room feed, team marker drawing,
scoreboard card icons and speaker list respectively. Talk controls and warnings stay active.

The audio worker supplies device names and stable keys. A custom chat message follows
its preset when the player swaps wheel directions. The presets are English in every
language and depend on the mode: the list shows the lobby's, and on a map the same slot
holds that mode's phrase. Typing the shown preset back clears the custom message. The
stored limit is 128 bytes. The option value can preview 63 bytes, ending on a complete
UTF-8 character. Accepting that preview unchanged keeps the full message.

## Tests

Build `rac3_mp_netcore_test`, `rac3_mp_filters_test`, `rac3_mp_ping_test` and `settings_test`.
Run CTest for `rac3_mp_records`, `rac3_mp_settings`, `rac3_mp_netcore`, `rac3_mp_filters`,
`rac3_mp_ping` and `settings`. The first two run in separate instances of the offline
network fixture. They exercise the public commands, real packet readers, filter steps
and launcher snapshot decoding.
