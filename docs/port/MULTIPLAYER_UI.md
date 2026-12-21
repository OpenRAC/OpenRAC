# Native multiplayer screens

How OpenRAC draws the multiplayer menus' lists, staging room and scoreboards as native screens
that look like the game's own, and how a server can change them. The core is
[port/mpui](../../port/mpui/README.md); the games reach it through
[openrac/mp_ui.h](../../port/game/common/include/openrac/mp_ui.h).

## 1. Shape

```
 server UI description (JSON, versioned)          game's lobby flow (level 39, translated)
            |  UI packet (Server, id 10)                       |  screen ids, pad events, data
            v                                                  v
 port/mpui  (openrac::mpui, C++, knows no game)       port/game/rac3-pal/host/mp_ui.c (C)
   Description  -- parse + validate, vanilla default     binding: hooks, reads game data,
   Model        -- tables of rows (games, players)       maps actions onto the game's own controls
   Screen tree  -- components, layout, focus             skin: draws with level 39's own routines
   Navigator    -- events -> focus, scroll, actions             ^
            ^                                                  |
            +---- C contract openrac/mp_ui.h (game/common/mp_ui.cpp) ----+
```

- **Core** (`port/mpui/`, target `openrac_mpui`, layer 2, depends on `common` only): no drawing API,
  no game address. Unit-tested on its own.
- **Contract** (`port/game/common/include/openrac/mp_ui.h`, implemented in `game/common/mp_ui.cpp`):
  C types only; the game's C feeds events and rows and gets back draw commands and actions.
- **Per game**: a *skin* (fonts, colours, panel and highlight drawing, sounds, through the game's own
  routines) and a *binding* (which game screen each native screen sits on, where its rows come from,
  how each action reaches the game). rac4 writes only these two files.

## 2. Components (core)

| Component | What | Scales by |
|---|---|---|
| `Screen` | title, a column of components, footer hints; replaces or overlays one game screen | |
| `Label` / `Text` | a line or wrapped text (announcements, MOTD) | |
| `Button` | Cross runs its action | |
| `Choice` | Left/Right step values (game options, server options) | |
| `Table` | rows x columns of a model table, a cursor, a window of `rows` visible, scroll arrows, "n / m" | any row count: window + L1/R1 pages |
| `PlayerList` | a `Table` of the room's players (name, skill, team, skin, ready, ping) | 24+ |
| `Scoreboard` | a `Table` sorted by a column, team groups | 24+ |
| `Dialog` | modal message / yes-no over a screen | |

Layout is a vertical stack in the game picture. Each component asks the skin for its
height (font line height, row pitch), the screen places them inside its panel rectangle. A table's
visible rows = what fits (or the description's `rows`), never a fixed 8.

## 3. Data model

`Model` holds named tables (`games`, `players`, `scores`, server-defined ones), each a list of rows of
string cells keyed by column field (`name`, `players`, `map`, `mode`, `skill`, `team`, `skin`,
`ready`, `ping`, ...), plus a stable row key (world id, client id) so the cursor stays on the same
game or player when the list refreshes. The binding refills tables each frame (cheap: diffed by key).

## 4. Navigation and input

Events are the game's own (`Up Down Left Right Cross Circle Triangle Square L1 R1 Start Select`); the
binding converts the game's event (rac3: 0x00686138's codes) to them. The navigator moves focus over
focusable components, the cursor inside a table (wraps, keeps it visible), L1/R1 page a table, and
plays the skin's sounds (move, select, back, denied). An event the native screen does not use goes
on to the game unchanged (Triangle back, Square, Start), so the original flow keeps working.

The manager gives input to its top popup or, if none is open, its current screen.
A widget has to be enabled before it can take focus. Moving the mouse changes
the game's highlight. A stationary mouse leaves the last pad selection alone.
Left click or tap takes the same path as Cross. An empty row, a border or the
space between dialog buttons does nothing. In a city, enter Games or Players
through its heading first. Inside a list the game handles Back before focus
can leave it. For Create spinners and Team/Skin, use the left or right half of
the field to step its value.

| Input | Effect |
| --- | --- |
| Arrow keys and Enter | Move or activate through the original game handler |
| Tab and Shift+Tab | Next or previous enabled control, including server controls in a table panel |
| Home and End | First or last control or list entry |
| Page Up and Page Down | Page the focused table or disc list |
| Right click, Backspace or swipe right | Triangle on the current screen. Backspace deletes inside an edit |
| Middle click, mouse Back and Forward | Circle, Square and Start |
| Wheel, vertical swipe, track click or thumb drag | Scroll the list under the pointer. A captured thumb can move outside the picture |
| Horizontal wheel or Alt+wheel | Left or Right on the pointed control |

Mouse and touch use the same centred 4:3 picture on standard and wide displays.
Convert window points to drawable pixels before removing the viewport bars.
The game then scales the fractions to 512 × 416 on NTSC-U or 512 × 448 on PAL.
A touch activates on release. Panning, changing screen, losing focus or opening
a modal cancels the pending tap. Replacing a touched table row cancels its tap too.
Frontend menus and captured mouse input keep their own events. Level 39 shares
the window's keyboard and mouse even when they belong to player two. In a match
the local seat assignment still determines which player can type.

In keyboard 19 and the map draft, click or drag in the text, use Left, Right,
Home or End with Shift to select, Ctrl+A to select all and Ctrl+V or Shift+Insert
to paste. Command substitutes for Ctrl on macOS. Delete removes the following
character. The disc keeps its own Latin-1 conversion, two-byte letters, byte
limits and Done/Cancel results. Map chat keeps UTF-8 and the local player's
selection. Pasted controls cannot submit a message or close a dialog.

## 5. Server UI descriptions

Schema 1 remains the default. Schema 2 adds a nonempty `navigation` object.
Each named surface lists the controls to visit first with Tab. The remaining
enabled controls follow in disc order. The game supplies labels, geometry,
values, actions and permissions. A server cannot specify a callback, an
address or an initial edit value. A complete minimal example follows.

```json
{
  "schema": 2,
  "navigation": {
    "online_play": [{"kind": "button", "key": "find"}],
    "city_select": [{"kind": "list", "key": "cities"}],
    "lobby": [{"kind": "edit", "key": "chat"}],
    "create_game": [{"kind": "choice", "key": "map"}]
  }
}
```

| Surface | Button keys | List keys | Edit keys | Choice keys |
| --- | --- | --- | --- | --- |
| `online_play` | connect, create, find, city, stats, tips | players | | |
| `city_select` | | cities | | |
| `lobby` | city, find, create, games, players | | chat | |
| `create_game` | options, create | | name | map, mode, players, friends, clan, local, time |
| `player` | join, actions | | | |
| `staging` | start, details | players | | |
| `picker` | | | | team, skin |
| `chat` | shift, caps, space, done, delete | | | |

The original table screens are still `game_list`, `staging` and `scoreboard`.
A layout that cannot fit its panel falls back to that panel's local layout.
An invalid family file falls back to the game file and then the built-in
description. Only the server reads `server.notices`. An ACTION key can look
up a notice for the requesting session. It carries no administrative authority.

Both schemas accept JSON up to 32 KB. Unknown keys, duplicate references, null
values and control characters in strings are refused. String limits apply to
UTF-8 bytes (titles 40, labels 32, text 512). A description can contain up to
16 screens with 8 columns, 24 items per screen and 16 values per choice.
On validation failure the client logs the reason and keeps the last accepted
layout for the session.

```json
{
  "schema": 1, "name": "OpenRAC", "revision": 4,
  "limits": { "max_players": 24 },
  "text": { "motd": "Welcome", "announcements": ["Double XP weekend"] },
  "screens": [
    { "id": "game_list", "rows": 10,
      "columns": [ { "field": "name", "label": "GAME", "width": 70 },
                   { "field": "players", "label": "PLAYERS", "width": 30 } ],
      "items": [ { "kind": "table", "key": "games", "action": "game:join" },
                 { "kind": "button", "label": "RULES", "action": "open:rules" } ] },
    { "id": "rules", "title": "SERVER RULES",
      "items": [ { "kind": "text", "label": "Play fair" },
                 { "kind": "button", "label": "OK", "action": "back" } ] }
  ]
}
```

### Supported controls

Each bound screen requires one table, a `name` column and positive column widths
totalling at most 100. `rows` limits the page to what fits. The binding supplies
headings for the default results fields. An explicit label takes precedence.

| Screen | Table and action | Other fields | Game buttons |
|---|---|---|---|
| `game_list` | `games` with `game:join` | `players` | `game:create` |
| `staging` | `players` with `game:select` | `clan`, `team`, `skin`, `ready` | `game:ready`, `game:start`, `game:leave` |
| `scoreboard` | `scores` with no action | `score`, `kills`, `deaths`, `suicides`, `team`, `objective`, `detail` | None |

A custom scoreboard must retain `name`, `score` (the ranked value), `deaths`,
`objective` and `detail`. These last two columns change with the mode. A column
can occur only once. Only a choice accepts `choices` and `value`.
A staging text item keyed `status` receives READY counts and the countdown. START
requires the host and all joiners ready. Leave follows Triangle. Create uses the original
city or hub command, returning from Find to its parent first. The player's own picker and the
host's player menu are the binding's (in rac3 the game's own, section 6).

Extra screens are modal (in rac3 the game's own boxes, next section). A button can open an extra screen from the same description
with `open:<id>`, or dismiss a modal with `back`. A button or choice with `server:<key>`
sends an ACTION with the button's zero or the choice's zero-based value. The server
must implement that key. Hooks (`on`), `modes`, `maps` and `options` are unsupported.
No screen can supply scripts or sprites.

The schema accepts `limits.max_players` from 2 through 24. The lobby caps the
Create spinner, selected value and advertisements at `RAC3_ROOM_LIMIT` (8 by
default), the disc ceiling (16 PAL, 8 NTSC-U) and the server description.
`OPENRAC_RAC3_MAX_PLAYERS` can lower this limit to test smaller rooms.

Each accepted description overlays the base screens. Omitted screens keep their
original layouts. A rejected update keeps the last valid description for this session.

See [TCP 10](../../port/game/rac3-pal/docs/MP_PROTOCOL.md#native-menus-tcp-10-feature_ui)
for the wire format. The server validates `UI_DIRECTORY/<family>.json` and
`UI_DIRECTORY/<game>.json` at startup and logs any rejected files.

## Modal screens and notices

The core (`openrac_mp_ui_*`) draws a screen opened by an `open:` action modally over whatever is up,
on a panel of its own (a field and a one-pixel edge in the game's colours). It takes every event;
Back closes it, and the game's screen under it never sees the press. Changing screens closes child
dialogs, and START closes them before the map replaces the lobby. A game popup takes priority over
the native layer, including the raw Circle edge used by staging.

rac3 draws no such panel: its binding takes the `open:` action itself (`openrac_mp_ui_own_screens`),
reads the screen from the description (`openrac_mp_ui_screen_title`, `_item`, `_choice`) and shows
it in the game's own boxes (`host/mp_ui.c`, `show_screen`). An extra screen holds texts, buttons and
choices (a table on one is refused, section 5), and the game has a form for each:

- its texts, one line each, go in the message box under the screen's title, with OK;
- its server and `open:` buttons and its choices go in the titled list the lobby picks from
  (screen 37, `func_L39_00687800`, as the game's own TYPE list of Any, Siege, Capture the Flag and
  Deathmatch uses it, `func_L39_006B2120`). A choice is
  listed as `NAME: VALUE`; picking it opens a second list of its values, and picking a value sends
  the server its `server:<key>` ACTION and brings the screen's list back. A server button sends its
  ACTION and closes the screen; an `open:` button goes on to its screen (up to eight in a row); a
  `back` button is the list's Triangle.

A choice remembers the value picked for the rest of the session (the description's `value` is the
first).

Messages are never drawn by the port. In rac3 every message the port raises (a server's `NOTICE`,
a refused login, no server online, a lost connection, a refused join, a service that is not
available, the host's kick and team change) is shown in the game's own message box,
`mp_menu_message_box` (`func_L39_006872E8`): the game's frame, font, button glyphs, sounds and
input, OK for a message and Yes/No for a question. The requests wait in a queue
(`host/mp_ui.c`, `show_boxes`) and open as the game raises its own server messages: after the
manager's update, with no popup up and no screen change pending, and a message from the network
never over the staging room (it waits until the player leaves it, as the game's own server messages
do). A message longer than 96 characters takes the tall layout the game gives its server messages.
Before the lobby's screens exist (the hub's first answers) a message waits for them.

A refused update leaves the previous description and dialogs intact. Each accepted update inherits
only the binding's base screens. The UI discards server overrides, news, capacity and the network's
waiting messages on a session change. The network layer can call `rac3_mp_ui_reset()` at link
teardown to cover reconnects that reuse the same numeric session without an intervening UI tick.

## Online edge cases (rac3, `host/mp_lobby.c`, `host/mp_cities.c`, `host/mp_packets.c`)

The OpenRAC server answers some of the game's requests differently from Sony's, or not at all;
each case ends in an answer the game already handles, never a wait without end:

| Case | What the player sees |
|---|---|
| A party request over the server's rate (5, then 1 a second, `LIST`, `ADVERT`, `CREATE`, `JOIN` alike) is dropped without an answer | the game list is asked for at most every 2 s (answered from the last list between); a list unanswered after 4 s is the last one known; a join or create unanswered after 8 s is refused (game not found, cannot create), and a party that answers after that is left at once |
| The hub lists no game server | an empty city list after 2 s, and a notice saying no server is online (once, until one is listed) |
| The hub or a server never answers a login | the game's login failure after 15 s |
| The game server's link closes, resets, stops reading (half the send queue waiting) or sends nothing for 20 s while the game keeps reading it (the clock is asked every 2 s) | the party ends as on the server's `END` (the game sees its players leave), every waiting request is answered, the games listed are forgotten, and the game itself tells the player: during a match its network-error box (text 0x1280) stays in the HUD until the match ends while the player plays on offline, and in the lobby or the staging room the next unanswered request brings up its message box (text 0x1189) with Disconnect; the next request connects again after 10 s (a server named directly too) |
| A server address that never answers a connect | at most 3 s an address, then the game's own failure |
| Server notices and lobby texts in UTF-8 | Latin-1 letters print as their plain letters, other characters as `?` (the game's font has no glyph for them) |
| The game asks for its announcements (`LOBBY_NEWS_REQUEST`) | the description's `text.motd`, then each of `text.announcements`, joined with spaces in one of the game's announcement records (waiting up to 2 s for the game server's description); none without them. The ANNOUNCEMENTS screen prints record i >> 1 for each i below the count (`func_L39_0068DDC8`), so two records would each show twice; retail's servers sent one. A text starting with `{RATCHET3_LOBBY_SETTINGS}` (the game's lobby settings, read and not shown) or `{TIP}` (the tips ticker's) keeps a record of its own |

The room's clock (DME's time, the server's clock) moves by a twentieth of each `TIME` answer's
difference after the first, and never steps back by less than a second, as the rac1/rac2
multiplayer mod's clock does; the host's own clock under it is a steady one.

## Trying descriptions and long lists

`OPENRAC_RAC3_MP_UI=FILE` makes the lobby use a description file in place of the vanilla one until a
server sends its own, and `OPENRAC_RAC3_MP_UI_MOCK=N` adds `N` made-up players to the staging and
score lists, to try their paging past eight rows before the game's tables hold more
([DEBUGGING.md](DEBUGGING.md)).

## 6. Binding to rac3's lobby (level 39, PAL; NTSC-U carried)

| Hook (mp/libraries.tsv wrap) | Why |
|---|---|
| 0x00686138 menu event from the pad | read the event first: a native screen takes what it uses, the rest goes on; injects `Cross` for mapped actions |
| 0x006862D0 screen manager update | after it, note the current screen id (mgr+0x1C0[mgr+0x270]) and hide the game widgets the native screen replaces |
| 0x00686768 screen manager draw | hide the game widgets the native screen replaces for this draw alone, so the game's focus still reaches them |
| 0x005D69C0 GUI element render | place the native cursor's bar (the game's own element) before it, print the native text after it |

Bound screens: staging (0x21: the player rows, widgets 0xF+n..0x57+n, become a `PlayerList` of the
admitted players from the port's room, `host/mp_room.c`), Find Game and the city or clan lobby (0x0F and 0x1F/0x20, where widget 8 becomes a
`Table` of the lobby's records) and the end-of-match scoreboard. JOIN on native row k sets the game
list's cursor (widget vtable +0x88) after resolving the world id again. Find stores ids at
+0x2C4, the city stores record pointers at +0x8210. Cross opens GAME INFO on both. ONLINE PLAY
(0x19) keeps its original commands, picture at widget 8 and players at widget 10.

Staging uses one focus anchor (widget 15). On admission the native cursor selects the first
local slot by session and local index. Up and Down cross the table edges to the enabled Invite,
START or Details controls. The disc widgets and highlight share the same measured page. Seven
players fit with just the status line. Longer lists reserve a line for the count and scroll.

The staging room and the scoreboard are the room's, in every room on the PAL disc: its players
(their names, clans, teams, skins and READY), READY on Circle, START (the Start button, or Cross on
the game's START widget, which the room grants when every joiner is ready and then hands to the
game's own START), the countdown and the results. The room's design is in
[MP_ROOMS.md](../../port/game/rac3-pal/docs/MP_ROOMS.md) section 3. Cross on a local row opens the
game's own team and skin picker (screen 34, `func_L39_006878F0`), as the staging room opens it
(`func_L39_006C1730`, `func_L39_006C38E0`): TEAM over the team colours, two for Siege and CTF and
eight for team Deathmatch, greyed for individual Deathmatch or locked teams (which keep the assigned
side; individual Deathmatch takes its team from the slot), and SKIN over the skin names, without 18
or 21 unless the profile unlocks them. Triangle closes it, and the room takes the team and skin that
changed. Changing either clears READY; READY itself is Circle on the room, or pad two's own buttons
for its slot. Each controller keeps its own edits until the host echoes the sequence. The picker's
edits and `func_L39_006D4ED8` use the same room operations.

The host can select the two kinds of reserved row to release one place. Selecting another
player opens the game's own player menu (menus[41], `func_L39_006878A0`: REQUEST TEAM CHANGE,
KICK PLAYER) in team games, and the game's kick question ("Kick NAME out of game." / "Are you
sure?", Yes and No) otherwise, as `func_L39_006C1730` does; a team change ends with the game's
"Request sent." box. The answers recheck the slot, session, local index and host role before using
the original request routine or setting state 5.
For slots 8 and above, `func_L39_006C1730` uses the widened state lookup
at `006C18CC` with the client lookup at `006C18C0` and loop bound at `006C18DC`.

The end-of-match scoreboard is level 39's results screen (0x12), which the map hands its results in
a core block (0x001FD7E8). The native table reads every occupied slot directly. It puts the
winner's side first, then ranks members by kills less suicides and fewer deaths. Ties between
teams and individual Deathmatch use the individual ranking. The team stripe and local colour
follow each player. Columns share one header and body layout. Siege shows nodes and base
damage, CTF captures and returns. Deathmatch leaves the two objective fields blank. Cross
and Triangle stay with the original screen.

### Live HUD integration on PAL

The map's live board uses a different path from results. Its caller allocates eight group
heads, eight player nodes and sixteen display lines. The replacement in mp_ui.c ranks all
live heroes, keeps team totals across pages and rotates through pages of eight players
every four seconds using the network clock. The original HUD still renders the page.
While a multi-page board is visible, Page Up/Down, a wheel turn, tapping the
left or right half, or a vertical drag turns one page and restarts that
four-second interval. Both views show the same page. A chat editor takes
priority. NTSC-U retains the original single page.
Individual games use the full slot number and never index a team label with it.

`RAC3_WIDE_LIVE_SCORES` enables the PAL host builders for level 39 and maps
40-53. Their `LIVE_BOARD` bindings use `int (int, int)` and read the selected
heroes through `rac3_mp_wide_player`. These builders replace the original
fixed-size grouping pass, so they have no translated loop sites in `wide.json`.

## 7. Drawing: one draw layer

The core draws through one layer the game supplies (`openrac_mp_ui_skin`): text, filled rectangles,
the game's images (sprites, by the skin's own numbering) and the highlight bar, with the font's
measures, the panel's colours and the menu sounds. Nothing in the core knows how they reach the
screen, so a game's skin can move to the port's native 2D path without touching the screens.

rac3's skin today prints with level 39's FontPrint (font via FontSelect 0x00591BA0, widths
FontTextWidth 0x00591F98) in the menus' gold 0x8066CCFF, focused pulse to 0x66D6EEFA over 0x25
frames, disabled 0x80808080, and places the game's own highlight-bar element (0x00689F00); sounds
are 0x00688340 (3 move, 4 select, 0x17 back). Rectangles are the port's GS-free 2D items
(`openrac_game_ui_item`, through `openrac/ui.h`). Images draw nothing yet: no screen of the core
asks for one (`Skin::sprite` has no caller), though level 39's HUD bank images they would draw
from are kept as the game sent them (`host/textures.c`). Button tokens are the SDK 1.31
characters (`\x10` Cross ...).

## 8. rac4 reuse

rac4 adds `port/game/rac4-*/host/mp_ui.c` with its skin (its font and box routines) and binding
(its screen ids and widget numbers). The core, the contract, the schema and the Server side are
shared; the server keys descriptions by game family, so `rac4-*.json` sits beside `rac3-*.json`.

## 9. Screen walk-through (rac3, level 39)

For testers: every screen of the multiplayer menus, who draws it and how to get in and out. The
lobby is level 39's screen manager (section 6). It holds a stack of screen objects and their ids;
`func_L39_00686810` makes the object of an id (0 to 42), and `func_L39_00686E40` applies the
requests screens make: id 0x2C asks for "back one screen", 0x2D is "nothing". The constructors,
sizes and source files below are read from the matched C (rac3-decomp,
`src/levels/39_multiplayer_menu`).
The titles are the English texts of the PAL disc: each screen's `mp_menu_set_title` call
(`func_L39_00689BD8`) asks `text_get` (`func_00381FF0`) for the text number in brackets, and
`mp/text_table.py` reads the number from the disc (`python3 port/game/rac3-pal/mp/text_table.py
DISC.iso 0x10C7`). `port/tools/rac3_text.py PAL.iso NTSC.iso --find WORD` lists every
text number holding a word, both discs side by side and in any of the five languages, so a
native screen can show the game's own words (`mp_func_L39_0059A970(number)`) instead of
English of its own. Where the game sets no title or sets a name it looks up at run time, the cell
says so and names what the page shows instead. Id 32 aliases the city lobby.

To see which screen is open while you play, start the game with `OPENRAC_RAC3_MP_SCREENS=1`: each
change of the stack is written to the log as `rac3: mp screens: current N popup M ids 0x.. focus F`
(ids in hex). The presence line the launcher shows (`mp_presence.c`) names the stage from the same
ids.

### 9.1 Who draws what

| Drawn by | What |
|---|---|
| The game | every screen's frame, titles, buttons, panels and sounds, every message box (its own: login failures, kicked and the like; and the port's: a server's `NOTICE`, refused logins and joins, no server online, connection lost, unavailable services, the host's player menu, kick and team change, through `mp_menu_message_box`, `func_L39_006872E8`), and every screen not listed under the port |
| The port, over the game's screen | the rows of the game lists (ids 15 and 31/32), the staging room's player rows and status line (id 33), the results rows (id 18, past eight players or with a server's own scoreboard), as native screens (`mp_ui.c`, `port/mpui`) |
| The game, opened by the port | the team and skin picker (id 34) on Cross on your own staging row, and a server's extra screens (`open:`) in the message box (id 11) and the titled list (id 37), section "Modal screens and notices" |
| The game, fed by the port | the on-screen keyboard (id 19): the host's keyboard keys go into the game's own keyboard |

A native screen takes only the events it uses (move, page, Cross on a row, Circle for READY, Start
for the host's START); everything else, Triangle (back) included, reaches the game, which then
changes screen as it always did.

### 9.2 The screens

| Id | Title the player sees (text number) | Constructor (size) | Source file | Drawn by |
|---|---|---|---|---|
| 0 | PROFILES (0x10C7) | `func_L39_0068B4D0` (0x33C) | L39_0068B460.c | game |
| 1 | no title; a rules page (CTF and Siege rule texts, 0x166C to 0x1670, 0x185A) | `func_L39_0068CDA8` (0x2C4) | L39_0068CDA8.c | game |
| 2 | ANNOUNCEMENTS (0xFFE) | `func_L39_0068D808` (0x778) | L39_0068D808.c | game |
| 3 | IGNORE LIST (0x10FE) | `func_L39_0068E160` (0x3BC) | L39_0068DDC8.c | game |
| 4 | BUDDIES (0xFC0) | `func_L39_0068FFD8` (0x27C8) | L39_0068FA80.c | game |
| 5 | CHALLENGES (0xFCF) | `func_L39_00691E60` (0x169C) | L39_00691900.c | game |
| 6 | the clan's name (set from the lobby record); CLAN MEMBERS, CLAN STATS | `func_L39_006932E8` (0x3D8) | L39_006932E8.c | game |
| 7 | CLAN MESSAGE (0xFCE) | `func_L39_00694E78` (0x2BC) | L39_00694C70.c | game |
| 8 | CLAN (0xFC8) | `func_L39_00695530` (0x408) | L39_00695530.c | game |
| 9 | the clan's name (set from the lobby record); CLAN MEMBERS | `func_L39_00696308` (0x4C4) | L39_00696308.c | game |
| 10 | no title call; INVITES (0xFC9), INVITE BUDDY, OPEN INVITATIONS | `func_L39_006C8BE0` (0x4C0) | L39_006C8BE0.c | game |
| 11 | no title; the message box (`mp_menu_message_box`): its text over the buttons Yes, No, OK, Cancel, Retry and Disconnect (0x102B to 0x102F, 0xF5F), each shown by a bit | `func_L39_00698C28` (0x2B8) | L39_00697E10.c | game (the port's messages too) |
| 12 | CREATE GAME (0xFE5) | `func_L39_00699838` (0x62C) | L39_00699838.c | game |
| 13 | no title; the extra game options (Normal, Chaos, Attrition, VEHICLES, NODES, PLAYER NAMES) | `func_L39_0069C138` (0x2E0) | L39_0069C138.c | game |
| 14 | ERROR MESSAGE (0xFDE) with Yes, No, OK, Cancel, Retry | `func_L39_006A05F8` (0x2D0) | L39_006A05F8.c | game |
| 15 | FIND GAME (0xF65) | `func_L39_006A0E80` (0x1644) | L39_006A0E68.c | game, rows by the port |
| 16 | GAME INFO (0xFF0) | `func_L39_006A2F50` (0x340) | L39_006A2F50.c | game |
| 17 | no title; game invitation and player search | `func_L39_006A57B0` (0x1728) | L39_006A4510.c | game |
| 18 | Game Over (0x11F5) | `func_L39_006A69C0` (0x494) | L39_006A61A0.c | game, rows by the port with a custom scoreboard or more than eight slots |
| 19 | KEYBOARD (0xFDF) | `func_L39_006A9160` (0x3C0) | L39_006A9160.c | game, keys fed by the port |
| 20 | LICENSE AGREEMENT (0xFFA) | `func_L39_006AF168` (0x2AC) | L39_006AF168.c | game |
| 21 | CREATE GAME (0xFE5), the local one | `func_L39_006ABC38` (0x2E8) | L39_006ABC38.c | game |
| 22 | STAGING (0xFF4) | `func_L39_006AF810` (0x2A8) | L39_006AF810.c | game |
| 23 | STAGING (0xFF4) | `func_L39_006ACEA8` (0x3C4) | L39_006ACEA8.c | game |
| 24 | no title; ONLINE PLAY, LOCAL PLAY, EDIT PROFILES, EXIT MULTIPLAYER | `func_L39_006B0728` (0x2B0) | L39_006B0720.c | game |
| 25 | ONLINE PLAY (0xF5B) | `func_L39_006B1080` (0x2898) | L39_006B1080.c | game |
| 26 | ENTER PASSWORD (0x1183) | `func_L39_006B2D50` (0x2B0) | L39_006B2D50.c | game |
| 27 | PLAYER DETAILS (0xF88) | `func_L39_006B3308` (0x2F4) | L39_006B32A8.c | game |
| 28 | PRIVATE MESSAGE (0xFE0) | `func_L39_006B63B8` (0x320) | L39_006B63B8.c | game |
| 29 | PROFILES (0x10C7) | `func_L39_006B6CC8` (0x2C8) | L39_006B6A80.c | game |
| 30 | RECENT PLAYERS (0x10ED) | `func_L39_006B9008` (0x2B4) | L39_006B9008.c | game |
| 31 | the city's name (dynamic) | `func_L39_006BAB00` (0x8768, the largest) | L39_006BA5C0.c | game, game rows by the port |
| 33 | STAGING (0xFF4) | `func_L39_006BE7E0` (0x304) | L39_006BE580.c (handler L39_006C20B0.c) | game, player rows and status line by the port |
| 34 | no title; TEAM (0x1631) over the team colours and SKIN (0x1632) over the skin names (Ratchet, Robo, Thug, ...): the player's own picker in the room (`func_L39_006878F0`) | `func_L39_006CB4D8` (0x2C4) | L39_006CB4D8.c | game (opened by the port on Cross on your own row) |
| 35 | STATS (0xF68) | `func_L39_006C4818` (0xD54) | L39_006C46F0.c | game |
| 36 | City Select (0xFB6) | `func_L39_006C8050` (0x3AC) | L39_006C8050.c | game |
| 37 | the title `func_L39_00687800` passes over a list of up to 256 texts to pick from (TYPE: Any, Siege, Capture the Flag, Deathmatch; "Pick new leader:" over a clan's members); a server's extra screens | `func_L39_006CA2C0` (0x6B8) | L39_006CA2C0.c | game (the port's server screens too) |
| 38 | TIPS (0x1655) | `func_L39_006CAEC8` (0x2B8) | L39_006CAA70.c | game |
| 39 | no title; the Capture the Flag options (0x10E2 and the rule texts) | `func_L39_0069F650` (0x2CC) | L39_0069F650.c | game |
| 40 | no text of its own | `func_L39_0069EB18` (0x2B4) | L39_0069EB18.c | game |
| 41 | no text of its own: a popup of two choices whose texts `func_L39_006878A0` passes (`func_L39_0069EAA8`); the host's player menu in the room (REQUEST TEAM CHANGE, KICK PLAYER) | `func_L39_0069E5C0` (0x2B0) | L39_0069E5C0.c | game |
| 42 | CONTROLS / CAMERA (0x18C8) | `func_L39_0069D2D8` (0x2CC) | L39_0069D2D8.c | game |

Online CREATE enables the original password checkbox and field on a TLS connection
that negotiated room policy. Legacy and plaintext links clear and hide them on reused
screens. The port takes the password from CREATE +0x78, JOIN +0x30 or JoinChannel +0x2C.
Join Game uses the security value at GameList +0x40 and GetWorldSecurityLevel +0x24.
A locked city that the disc selected automatically opens the same masked keyboard
as `func_L39_006A3AB0` with title 0x1183. During a blocking JoinChannel wait the
Medius pump opens the keyboard. Time spent entering a password pauses the timeout
in `func_L39_006D8AD8`. A change of city cancels the prompt. Local profile
credentials stay separate.

A game row can show `[*]` for locked, `[T]` for trusted players only, `[V]` for
voice, `[>]` for started and `[-]` for full. The time is the estimated round trip via the region. The Multiplayer tab
can narrow the list and restrict the next hosted game to the current input or platform,
or to trusted players (the server checks each account's score; a refusal shows the
game's CREATE GAME FAILED box with the reason).
The region validates the current card again on entry and after changes.

The Multiplayer tab offers the server-authorized actions for each remote player
(Player Details keeps only the game's own rows). The server rechecks the target
session on confirmation. The host's KICK PLAYER in the room asks the server, and a
kick removes both local seats through the normal LEFT path. Device and network identifiers stay on
the server. Block and allow selections last until logout. A nonempty allow list
limits the next game to those keys. A report submits references to recent displayed
messages and compact room events for staff review. Submitted evidence expires after
90 days. See [room policy and moderation](../../port/game/rac3-pal/docs/MP_PROTOCOL.md#room-policy-and-moderation).

Buddies, the ignore list, clans, their invitations, bulletins and challenges are
answered by the launcher's social session through the private pipe (see
[Friends, homes and recovery](../../launcher/docs/SOCIAL.md)). While it answers,
the hub's BUDDIES and CLAN and their screens are the game's own; a standalone run,
a guest or an older launcher keeps them greyed. Recent players, private messages,
invitations sent from the game and online rematch invitations have no end-to-end
service here: they are greyed or play the game's refusal before any local echo,
READY change or mutation. Joining a listed game whose room code a friend's
current game invitation names on this server uses the invitation route (JOIN2 route 2); the
invitation the player opened in the launcher puts the game list's cursor on its row once. Player details,
career stats, the ladder, news, ordinary game lists, and local replay keep their original paths.
Empty and searching game lists keep the original status text.

**Refusals.** The port's refusals use the game's text bank (`func_00381FF0`) in its message box
(`func_L39_006872E8`). Where the bank has no words for the reason, a short line of the port's goes
under the game's heading, after a blank line, as the kick's "Are you sure?" goes under the
player's name. The bank lines used:

| Case | Game text | Port's line under it |
|---|---|---|
| Account already playing | 0x1288 "Account already logged in…" | none |
| Bad Player key | 0x128B "Login failed! Please check your account details…" | none |
| Mods loaded | 0xF78 "Login failed" | "Please turn off mods and try again." (the local check names them) |
| Rules not accepted | 0xF78 "Login failed" | "Please accept this server's rules in the launcher and try again." |
| Other version or room size | 0xF6C "Connection failed" | "This server needs …" |
| Game data mismatch, TLS failure, bad server list | 0xF6C "Connection failed" | the reason |
| Server that never greets (an older protocol) | 0x1144 "Connection timed out…" | none |

The licence page shows the server's terms in the game's licence style: "By playing online on
<server> you agree to its rules and privacy policy." The microphone notice has no bank line
either: "Microphone access denied. Please allow microphone access in your system settings to talk."

**[Voice chat](MP_VOICE.md).** In Multiplayer, turn on Voice chat to hear party members
and set up a microphone. The speaker beside a name means that player is talking. The player
list has separate voice and text mutes. Controls holds the keyboard and pad bindings for
push-to-talk. In either view, hold the talk button while steering with another finger.
A voice notice ("Listen only (another game has the microphone)", "Muted by server") shows in
the game's own notice box: the network-error box's place, frame and gold text, sized to its
lines, for eight seconds when it changes and again while a talk key, button or finger is
held. The lost-connection box (text 0x1280) owns that place, so no notice shows over it.
The split view uses the box's own split places and size from `func_L39_00634F80`.
Push-to-talk listens only while the game's window has the keyboard; a scripted run
(`OPENRAC_KEYS`) counts as having it, so a hidden test client can hold the key.

The map pass beside `func_L39_00635270` prints active speakers once per
console in font 1, in their team colours, with the map's gold marker sprite
(`func_00385398`). The same pass draws the touch button and warnings, even
with text chat disabled. The composer's view hides the radio while editing.
After a denied microphone attempt, the next idle hub, city or staging screen
shows access instructions once in message box 11 (`func_L39_006872E8`).
The operating system still owns its permission prompt.

**Text chat and player cards.** The city lobby uses the original keyboard, Players list and
normal type 0 chat notices. Each room holds up to 32 sessions on the selected server. The
server assigns rooms across discs. On a legacy server, or with text chat off, the public city
actions play the game's refusal: the game has no words for a missing service, so no English box
explains it. Private messages remain unavailable. They share a type with lobby commands.

Staging keeps the room list and receives the same Medius notices. Enter or Multiplayer →
Open chat uses the same keyboard (19) as the city handler `func_L39_006BBD80`. Y or Select
and D-pad up opens the game's titled list (37) in the saved quick message order. Legacy
rooms use the keyboard for plain party text. START closes either popup. The game checks
the session, room and phase again before sending. Chat history and the touch talk
button stay on the map. Speaking icons appear beside the players in the room.

**Players and Player Details.** In Players on 31/32, Cross goes through
`func_L39_006BBD80` and `func_L39_006B5288` to screen 27. In staging (33),
Square is the game's own: the rules (`func_L39_006C1730` passes it to
`func_L39_00687640`, popup 39), as on retail. Retail opens no card from staging;
a guest's Cross on a remote player, which does nothing on retail, opens 27
through `func_L39_00687268`. Cross still opens 34 for your own slot and host
actions for a host on another console's slot; a host reaches a player's card
from the city's Players list or GAME INFO, as on retail.

Player Details is the game's own screen everywhere (`func_L39_006B3308`,
`func_L39_006B4210`): the picture, the name panel, STATUS / LOCATION / CLAN,
the five action rows with their lines and highlight bar, and the stats panel.
The game opens it as a full screen from every place it can (hub buddies,
BUDDIES, a clan, GAME INFO, a city). Over staging it stays the room's popup, so
the room keeps updating, but it leaves and enters again without the popup
byte, because a popup's panels, lines and highlight all fall on one element
(`func_L39_0068A6D0`, `func_L39_0068A4A8`, `func_L39_00689F00`) and would
collapse into one box. Its entry takes the shared frame's six elements; when
it closes, the port gives them back and dresses STAGING's title, footers, five
panels and row lines again as `func_L39_006C0F38` does. The room's widgets are
hidden while the card, or a message box over it, is open.

The card's picture and the room's map are both single pictures (the picture
widget, `func_L39_00681018`). A single picture streams into slot 0; a second one
at once goes to a slot whose owner test reads the double buffer's word
(`D_L39_0024751C`) and whose buffer (`D_001DBE04`) nothing sets, so it stays
blank. Retail never has two up: the screen the card is pushed from leaves and
frees its picture. Over staging the room stays, so the port frees the map's slot
(`func_L39_00681330`) before the card opens and streams the map again
(`func_L39_00681158`) once it closes. The card also runs in `func_L39_00687268`'s
own loop, which updates the manager and the network but not the level's picture
streams (the main loop's `func_003E69F8` over the resource group
`D_L39_0024CD50`, which calls each stream's update): the port runs that update
from the manager's while the card is up.

The rows keep the game's texts. Over staging the card does not follow
(`func_L39_006B5288` with 0, as GAME INFO opens it), so JOIN PLAYER is
greyed there. SEND MESSAGE has no service, so it is the game's greyed row;
ADD BUDDY and INVITE TO CLAN are the game's own rows away from the staging room
while the launcher's social session answers, and greyed rows otherwise. IGNORE PLAYER is the port's mute: it mutes
the player's text and, when voice is on and the player is eligible, their
voice (the game's staging room mutes ignored accounts' headsets), and the row
becomes UNIGNORE PLAYER. It is greyed on your own card and for a player who
has left. A replaced player cannot inherit a mute. A member of your game is
found in that game (`LOBBY_PLAYER_FIND_REQUEST`: ApplicationType 0, the
room's world), so LOCATION reads In Staging and the card never raises GAME
NOT FOUND. START dismisses an open card.

During a match, open chat and choose Players (F2 or Select). Player Details
belongs to the lobby program, which is unloaded, so the map's own pause menu
stands in for it (`mp_hud_panel.c`): the same four frame models and highlight
(`func_L39_005E3C18`), made as GUI elements in that player's context in free
slots 0x1E and 0x1F. The first line is the shown player in their team colour
between the L1 and R1 glyphs; below it MUTE CHAT, MUTE VOICE (UNMUTE once set)
and CANCEL (text 0x1398). Up and down move the highlight, past greyed entries,
with the pause menu's move sound; Cross or Enter chooses with its choice sound
(`func_L39_005E4150`, sounds 3 and 4). Left and right, L1 and R1 or Page Up and
Page Down step through players. An entry that does not apply is greyed, as the
pause menu greys its own: both mutes on your own line, voice for a player who
cannot talk. Square or Backspace still toggles voice mute. Triangle, Circle or
Escape goes back. Touch and the mouse use the same rows. Platform, version and
mods have no field on any of the game's in-match screens, so the panel leaves
them to the Multiplayer page. F2 also opens the panel directly from play. When
text chat is off, the quick-chat chord and touch Players button still reach it.
A panel the HUD stops refreshing (the pause menu, the end of the match) comes
down by itself. The highlight follows `func_L39_005E3F08`'s two sets: 0.45 x 0.05
on the entry's line with one player on the console, 0.45 x 0.07 and 0.02 lower
with two to four (the level's `.lit` at `$gp` - 0x457C on PAL, the same values
0x18 lower on NTSC-U).

**Match chat.** On a map, Enter opens party chat, T opens team chat and Y opens the
quick list. Hold Select and D-pad up, point the right stick and release up to send.
Release at centre for the keyboard. Quick-only keeps the list open. D-pad and Cross
select a key or command. Square deletes, Start sends, L3 changes audience, R3 or Tab
switches between keys and commands. Escape, Back or the pad's east button cancels.
Touch Chat in either view to type directly on the game keys.
Mouse hover shares the pad cursor. Right click backs out. Scroll history or
the roster with the wheel or a vertical drag. A drag stays in the view that
took the press even when the pointer crosses the split. A tap on the audience, list, key or
history controls acts on the row under it. Each controller owns its own draft.
Gameplay receives a neutral report on the composing seat. Team chat is unavailable
when a console straddles teams or its assignments are incomplete.

The maps have no screen manager. Their per-view reticle pass (the copies of
`func_L39_0057C4D8` in `func_L39_00588CE0`) extends the message lines upward.
`func_L39_0066FC08` writes up to three kill lines down from y 360 (162 in a split
view) and `func_L39_006702A0` writes departures ("p2 has left the game.", text
0x1877) up from 390, past the kills. Both queues stay available to the game.
Chat continues the same rows upward from the next free one, as those lines are
printed: x 15, 15 apart, FontPrint at scale 1 (12 apart at 0.68 in a split view),
font 1, the game's shadow and no box. The sender is in their team colour from
`func_L39_0066C788`, the text in the kill lines' white, and the port's notices
(joined, new host) in the departure lines' gold. The map prints departures
itself, so the port adds no "left" line during a match, and a player who came
into the city and then into the party is announced once. Background in the chat
settings adds a strip behind each line; it is off by default. Open the composer
to see older lines. Page Up and Page Down, the mouse wheel, L1 and R1, or the two
arrow controls scroll them. The composer sits in the network-error box's panel
(`func_L39_00634F80`: seven flat boxes that cut its corners and the HUD frame
model 0x33 fitted to it by `func_L01_00436020`), its draft in a smaller one, and
the selected key under the pause menu's highlight. The map's GUI draws its page's
35 slots (the ammo panel, map, timer and scores among them) after the reticle
pass, so while the composer or quick list is up that player's slots are emptied by
hand and put back unchanged when it closes; nothing of the HUD covers a key. The
slot release (`func_L01_00517918`) is not used: it collects every element left
without a reference, which would free the HUD's containers. The Players panel is
the pause menu's size and leaves the HUD up.

While level 39 is resident, `remember_keyboard` takes screen 19's printable keys
and alternate pages in the order of `func_L39_006AA0F0`, using the disc's own
table and `func_L39_005958A0` conversion. Screen 19 puts German before Spanish
in its table. English has four pages on PAL and two on NTSC-U
(`func_L39_006A77A0`). Italian has four pages, the other languages three.
The map draws the four key rows with the localised action captions from
`func_L39_006AB098`. The saved quick list, text field,
rejection and touch controls use the map copies of FontTextWidth, FontPrint,
DrawFlatBox and text_get. They share the view's scissor and restore its font.
The port menu still owns settings. No match chat windows run in the debug overlay.

The Multiplayer tab appears during a game-server session in the menu and touch drawer.
Chat options, display limits, quick message order and card visibility use the game's saved
options. Controls holds the bindings. Chat keeps 64 lines locally and normally shows five
for eight seconds. A player row lets you mute chat and inspect a public card.

**Row badges.** In staging, `func_L39_006C20B0` uses widgets 0x37 + row and
0x3F + row for radio and player marks. Only the first seat of a console has
a radio. Bright gold means speaking, dim gold means idle and grey means
unavailable. The team colour, skill, skin and ready widgets keep their jobs.

Game Over (18) retains its eight original rows even with extended chat.
`func_L39_006A7178` sorts slots and `func_L39_006A83B8` uses that order to
populate each row. Its outer mark (5 + row) carries the badge colour and
the inner mark (13 + row) keeps the team colour. For wider rooms or a
server scoreboard, use the slot from `mpui_rank` at first row plus line.
Both paths use the roster captured on the map so a new occupant cannot
acquire a previous player's rank.

The disc has no platform or controller logos. FontPrint in
`func_L39_005D69C0` prints rank and short tags in the gutter. Chat uses
the same tags. W/L/M/A/? mean Windows, Linux, macOS, Android and other.
X/PS/N/P/K/T mean Xbox, PlayStation, Switch, other pad, keyboard and touch.
A hidden card shows two dashes. A missing card shows a question mark.

A card describes the player's reported setup and confers no privileges. The build defaults
to custom. Only release packaging that sets `OPENRAC_OFFICIAL_BUILD=ON` marks it official.
Launcher Settings > Controls > Multiplayer hotkeys shares the five keyboard bindings with
the in-game Controls > Hotkeys panel. The defaults are Enter, T, Y, B for push to talk and
G for team ping.

### 9.3 Entry and exit paths

The screens ask for another by writing its id into the manager's request word (+0x284). These are
the writes found in the matched C; a path through a helper or a popup may not be listed.

| From | To | When |
|---|---|---|
| 1, 13, 17, 26, 34, 36, 37, 41, 42 | back (0x2C) | the screen's own back or finish |
| 5 (clan challenges) | 12 | a request its handler makes (not read further) |
| 7 (clan messages) | 8 | a request its handler makes (not read further) |
| 18 (results) | 21 after a local match, 31 online | Cross or Triangle past the scores |
| 23 (local players) | 21 | back to the map and mode page |
| 24 (the menus' main page) | 0, or 21 | EDIT PROFILES (PROFILES), or LOCAL PLAY (the local CREATE GAME page) |
| 25 (Online Play hub) | 12, 15, 31, 35, 38, 27 | Create, Find, city lobby, stats, tips or player details |
| 29 (PROFILES) | 42, or 0 | requests its handler makes (not read further) |
| 31 (a city's lobby) | 6, 9, 12, 15, 16, 25, 27 | the lobby's buttons: another clan, the player's clan, CREATE GAME, find a game, a listed game, the Online Play hub, a player |
| 33 (staging room) | 25, or 31 | the handler's exit requests (`func_L39_006C20B0`; which one depends on the lobby it came from) |

Entries the game makes by other means (the request words +0x288 and +0x28C, popups, the network
code) are not traced here. What the port relies on: the staging room (33) is reached after
CREATE GAME (12) or a join from a game list (15, 31/32), and its rows come from the port's room
(MP_ROOMS.md, section 3); START loads the map (a program change to level 40 to 55, no menu screen)
and the map returns to level 39 on the results screen (18), as the presence line assumes. A
tester can walk it all: city lobby, find a game and join, ready up with Circle, START as the host,
play, then results, then back to the lobby.

### Scripted menu walks

`port/tools/game_checks/rac3/menus.py` accepts `--exe`, `--data`, `--version pal` or
`--version ntsc` and `--only` with comma-separated routes. Use `--list` for all steps.
`mp-profiles` visits the offline editor, keyboard and controls. `mp-local` visits both
options panels and joins, drops and rejoins pad two. `mp-split` loads a map. The pad
adapter supports two local controllers. For the five-minute results and replay walk use
`--only mp-results --timeout 600`. Review HUD and pause branches from the pictures.

Add `--server 127.0.0.1:7177` with a disposable local game server. The walks expect a
first login with the city picker and licence. Each has a fresh card and distinct profile.
`mp-hub`, `mp-city`, `mp-filters`, `mp-create`, `mp-staging`, `mp-start` and `mp-logout`
can run independently. Use `--only mp-pair-host,mp-pair-guest --jobs 2` on an empty server
to exercise guest READY and START with a dialog open. `mp-quit` and `mp-abort` check the return
screens after quitting from local and online play respectively.

The fixture walks need more than a server, and a plain run skips them. `--server-jar
PATH/server.jar` (the OpenRAC Server's jar, with its `.env.defaults` beside it; `--java` names the
program that runs it) lets the walker raise what each needs on loopback ports of its own, and
drop it afterwards, so `--only` is not needed:

| Route | What it needs | How the walker provides it |
|---|---|---|
| `mp-split-host` | a server with split admission | the server it runs (admission is its default) |
| `mp-city-game`, `mp-join`, `mp-browse` | one listed game with just its host | a server of its own, and `mp-fixture-host` beside it |
| `mp-split-join` | one host with free slots, split admission | a server of its own, `mp-fixture-host`, and the second pad |
| `mp-custom` | exactly one listed game, and a server description with a RULES button (section 5), so Down from the game reaches SERVER RULES | a server of its own, `mp-fixture-host`, and a `rac3.json` written to the server's `UI_DIRECTORY` |
| `mp-players` | a populated list on the hub | `OPENRAC_RAC3_MP_BUDDIES` (the servers have no buddies, so the list is empty otherwise) |
| `mp-news` | the hub's eighth command, which the disc hides (func_L39_006B15F8) | `OPENRAC_RAC3_MP_NEWS` (shows it) |

`mp-fixture-host` hosts the one listed game of a group. The walker starts it first, waits until
it sits alone in its staging room, runs the walks, and ends it by its pid with the server. A walk that
joins or counts players gets a server and host to itself. `--list` shows what each route needs. Without
`--server-jar`, run those fixture routes by `--only` against a server set up by hand: `mp-fixture-host`
stays listed, so start the walks that need it about 40 seconds after it.

The scripts schedule pad presses by frame. Server delay, saved city, a skipped licence,
different announcement settings or a different controller profile can change those timings.
Review `pages.txt`, `run.log`, `report.json` and the step pictures on a failure. The
`-1,-1|@mp` records in the menu log describe the current manager and map. They never
count as rendered text. The HUD checks verify the map stays loaded and retain pictures for
inspection. They cannot establish that a particular player spawned or an objective is correct.

### 9.4 What to check on the multiplayer screens

- Game lists (15, 31/32): the rows are the game's names with `n/m` players; Up and Down move, L1 and
  R1 page, Cross opens that game through the game's own code; Triangle goes back.
- Staging room (33): your own row is green; Circle toggles READY (the game's READY column); START
  is the game's own command, greyed until all are ready, then `Starting...n` on it; Square opens
  the game's rules on any row; the line under the rows stays empty; INVITE PLAYER is greyed (no
  service), and so are the hub's BUDDIES and CLAN without the launcher's social session; Start, or
  Cross on START,
  asks the room (refused with the denied sound while a joiner is not ready); Cross on your own row
  opens the game's team and skin picker (TEAM greyed outside team play); Triangle closes it and the
  row shows the new team and skin.
- Results (18) keeps the game's rows for up to eight slots unless the server requests
  a custom scoreboard. Check that wider rooms scroll and that the speaker and card marks follow
  the ranked slots; no text of the port's goes beside a row.
- Keyboard (19): typing on the host keyboard enters letters, Backspace deletes, Return finishes,
  Escape cancels.
- Messages: the game's own message box with OK (Yes and No for the kick); Cross on a button closes it.
- A server's extra screen (an `open:` button): its texts in the message box, then its buttons and
  choices in the game's titled list; a choice opens the list of its values.

### 9.5 Online screenshot checks

Set `OPENRAC_RAC3_MP_SCREENS=1` and `OPENRAC_RAC3_NET_LOG=1` on both clients.
Use a same-team split pair, a remote teammate and an opponent. Repeat on PAL and NTSC-U.

1. From city Players, press Cross. In staging, as a guest, select the same player and press
   Cross; Square there opens the rules instead.
   Capture Player Details (27), then IGNORE PLAYER and UNIGNORE PLAYER, and the room
   after Triangle (its title, footers, panels and row lines). Leave while the card is
   open, then refill the slot. The new player should be audible. Start with a popup
   open on the guest. The menu walker's `mp-square-row`, `mp-card-guest` and
   `mp-card-hub` routes (`port/tools/game_checks/rac3/menus.py --window-size 1280x960`)
   capture the card's rows.
2. In staging, capture the two local rows while talking, then change the input device.
   Check that only one radio lights for the pair. Finish a match with scores out of
   join order. With `OPENRAC_RAC3_MAX_PLAYERS=8` and extended chat, expect
   `ui results` with `retail=1`. Repeat above eight slots, scroll past the first
   page and compare names, rank, team, card visibility and radio state.
3. Send party and team lines with Enter and T. Capture the feed with a kill and a
   departure, then the keyboard, Y list and scrolled history. Try a German Z and a
   Spanish ñ. Edit both drafts at once, then cancel one and play on that pad.
   Try touch input in the other half. Confirm the opponent gets no team line.
4. Press F2 during play. Step through Players, mute just text, then mute just voice.
   Check your own line greys both mutes and the cursor skips them.
   Repeat with text chat off. Hold B or the touch talk control while steering.
   Capture the active names, a denied microphone warning and the next idle lobby's
   message box. Check the second view stays live while the first is typing.

## 10. Team pings

In a team match, aim the centre of the camera at a surface. Tap **G** or hold **Select**
and tap **D-pad right** for Go here. On touch screens tap the gold reticle near the top
of player one's view. Hold and choose with the arrow keys, right stick or a swipe, then
release. A second ping within one world unit cancels your marker. A miss sends nothing.

Change **Team ping** in Controls → Hotkeys in the game or launcher. Both read
`shortcut_team_ping` from `controls/global.ini`. In the game's Controls → Quick chat,
push to talk and pings, choose the Select chord, either second paddle or Misc 3.
The Multiplayer panel links back to Controls. Each remote player's **Mute pings**
switch is independent of mute chat and voice. A remote split pair gets a P1 and a P2
switch. A shared screen with players on different teams has no team ping controls.

### Drawing and safety

`host/ui2d.c` runs each map copy of the original `func_L39_0057C4D8` before calling
`mp_ping_view` in `host/mp_ping.c`. This is the reticle pass in `func_L39_00588CE0`,
after simulation, before the next view replaces the camera, screen offset and scissor.
The map copies come from `mp/maps.py` and both discs' generated tables. The eye and
basis are the same as `profile.cpp` reads for the current player. The lens and scissor
come from `func_L39_005872D8` and the map view layout. Each split view keeps the
vertical lens and uses its own aspect ratio, as in `split_views.cpp`. HUD Edges widens the clamp
while keeping the original projection scale in native pixels.

On release, `host/mp_ping_hud.c` clips a 512-unit forward ray to the collision cube.
It calls the active map's bounded `coll_line` wrapper with the player-name visibility
mask 0x82 from `func_L39_00635270`, skipping the local hero and supplying no damage
record. Both hit and miss restore the scratchpad, VU0 state, line result and counter,
cache data, tags, moby query stamps and ray arguments. Only the quantized hit survives.
No gameplay moby, net object or HUD owner slot is allocated.

The stock `reticle_marker_add` record in `levels/shared/L01_003F6F10.c` has a centred
single-sprite kind (2). The map copy of `reticle_marker_draw` (`func_00385398`,
level 39 at 0057BF40) reads its texture from the game and calls DrawRotatedSprite.
Direct drawing leaves the fourteen queued retail targets available. The wheel and the
small touch button use the same routine. The wheel follows the four-way
quick select in `func_00395478`. Its 30-pixel sprites sit on a 43-pixel radius
around (129, 208), with two-pixel shadows and a gold/white focus pulse. Split
views use three-quarter scale. The left anchor leaves the aiming reticle clear.
The feed yields to the wheel in that view until release.

As in the weapon quick select (`func_00394620`), only the selected caption
appears below the ring, in gold, with an 80-pixel width limit. The map's
`func_00381FF0` looks up the translated caption for both ring and world
marker. A missing string uses the original short phrase. The map copies of
FontSelect, FontTextWidth and FontPrint use the player name font (1) from
`func_L39_00635270` and restore the previous font afterwards.

The Siege and CTF HUD group in `L39_005E0510.c` allocates eight directional widgets
0x30004-0x3000B with icon 0xED35. `L39_005E16D8.c` repopulates these from heroes,
their positions, headings and teams. Even the widened player loop stops after eight
visible indicators. There is no extra world-position blip slot. The objective,
score and player widgets stay in retail control.

### Box1 screenshot checklist

Use a teammate, an opponent and a same-team split pair. Capture the game frame in
Siege and CTF on both discs. For each row compare the in-view marker, its edge
version and its focused wheel icon against the retail texture in the last column.
World marker colours are GS low 24 bits in BGR order. The labels below are English disc captions.

| Direction | Label | Colour | Retail match in `src/levels/shared` |
|---|---|---|---|
| Up | Location (0x10FC) | Gold 66CCFF | 0x26 world lock in L39_00530E18.c, gold of score labels 0x30014-17 |
| Right | Enemies (0x117) | Red 0F0FFF | 0x21 red aiming reticle in L39_00530E18.c |
| Down | Help (0x106) | Blue FF0000 | 0x24 blue target in L39_0052A2B8.c |
| Left | Items (0x105) | Green 0FFF0F | 0x23 green world target in L39_00545740.c |

1. In staging, capture Controls and the two independent ping switches on a split
   player's entry. In free-for-all or on a legacy server verify no wheel, marker or
   touch reticle appears.
2. Hold the binding. Check four shadowed 30-pixel targets on the left, clear of
   the aiming point. The selected target pulses white and gold. Only its translated
   caption appears below the ring. The other three targets are dim. The touch
   target is a 36-pixel gold lock at 32% across
   and 9% down the first view. Check a second finger can still steer.
3. Release against a fixed doorway. On sender and teammate check the 28-pixel
   marker stays on that surface as the camera pans. The shadowed label lasts two
   seconds. Turn past each edge. The same 21-pixel icon follows the bearing 16 pixels
   inside the HUD, without a label. Directly behind goes to the bottom. Compare
   4:3 and widescreen HUD Edges. The opponent should see none of these.
4. Check the last 750 ms fade to nothing at six seconds. Repeat on the other local
   controller. The wheel belongs to that view, its ray follows that camera, and
   both views project the same confirmed point independently. The split HUD uses
   75% sizes. Keep the radar, objective, weapon reticle and player names in frame
   to check for lost blips, tint or font changes.
