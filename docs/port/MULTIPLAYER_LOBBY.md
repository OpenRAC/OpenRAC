# Up Your Arsenal's own lobby

The game's lobby (level 39) under the online menus: its screens by number, the ways between them,
the calls the port makes into it, and what a server can describe. To change what the player sees
online, start with [MULTIPLAYER_UI.md](MULTIPLAYER_UI.md).

- [1. What the port adds](#1-what-the-port-adds)
- [2. Mouse, touch and keyboard](#2-mouse-touch-and-keyboard)
- [3. Messages](#3-messages)
- [4. What a server describes](#4-what-a-server-describes)
- [5. Online edge cases](#5-online-edge-cases)
- [6. The live scores of a match](#6-the-live-scores-of-a-match)
- [7. The screens](#7-the-screens)

## 1. What the port adds

The lobby is one screen manager with a stack of screens. It runs in three situations:

| Where the player is | Who draws | Who reads the input |
|---|---|---|
| online, logged in, and in local play | the online menus (`port/mpui/front`) | the online menus; the lobby gets only what they press for the player |
| the login pages and profiles | the game | the game, with the mouse, touch and keyboard added |
| online while both the hub's and the game server's links are lost, for the seconds until the next try | the game | the game, as above |

Four wraps (`mp/libraries.tsv`) connect the port:

| Function | What the port does there |
|---|---|
| 0x00686138, the menu event from the pad | gives the input to the online menus while they are up, else adds the mouse, the touch and the keyboard |
| 0x006862D0, the manager's update | types into the on-screen keyboard before it; after it, learns the current screen, shows waiting messages and carries out what the online menus asked for |
| 0x005D69C0, the 2D pass | draws the online menus while they are up, else spreads the game's backdrop over a wide window |
| 0x006C30A0, the staging room's check of START | allows START when the port's room says everybody is ready |

The files, in `port/game/rac3-pal/host/`:

| File | What it does |
|---|---|
| `mp_ui.c` | the four wraps, the current screen, the host's START, the skins and teams a player may take, BUDDIES and CLAN greyed without the launcher |
| `mp_ui_pointer.c` | the mouse, the touch and the keyboard's keys on the game's screens |
| `mp_ui_keyboard.c` | typing, marking and pasting in the on-screen keyboard; its letters kept for the chat of a match |
| `mp_ui_notices.c` | the messages that wait, a locked server's password, refusals |
| `mp_ui_server.c` | the texts and limits a server describes |
| `mp_ui_backdrop.c` | the backdrop over a wide window |
| `mp_live_scores.c` | the scoreboard of a match, for more than eight players |

## 2. Mouse, touch and keyboard

This is how the game's own screens take them. The online menus have their own keys
([MULTIPLAYER_UI.md](MULTIPLAYER_UI.md#7-buttons-keyboard-mouse-and-touch)).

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
| Tab and Shift+Tab | Next or previous enabled control |
| Home and End | First or last control or list entry |
| Page Up and Page Down | Page the focused list |
| Right click, Backspace or swipe right | Triangle on the current screen. Backspace deletes inside an edit |
| Middle click, mouse Back and Forward | Circle, Square and Start |
| Wheel, vertical swipe | Scroll the list under the pointer |
| Horizontal wheel or Alt+wheel | Left or Right on the pointed control |

Mouse and touch use the same centred 4:3 picture on standard and wide displays. Convert window
points to drawable pixels before removing the viewport bars. The game then scales the fractions to
512 × 416 on NTSC-U or 512 × 448 on PAL. A touch activates on release. Panning, changing screen,
losing focus or opening a popup cancels the pending tap. Frontend menus and captured mouse input
keep their own events. Level 39 shares the window's keyboard and mouse even when they belong to
player two. In a match the local seat assignment still determines which player can type.

In keyboard 19 and the map draft, click or drag in the text, use Left, Right,
Home or End with Shift to select, Ctrl+A to select all and Ctrl+V or Shift+Insert
to paste. Command substitutes for Ctrl on macOS. Delete removes the following
character. The disc keeps its own Latin-1 conversion, two-byte letters, byte
limits and Done/Cancel results. Map chat keeps UTF-8 and the local player's
selection. Pasted controls cannot submit a message or close a dialog.

## 3. Messages

Every message the port raises (a server's `NOTICE`, a refused login, no server online, a lost
connection, a refused join, a service that is not available) goes to the game's own message box,
`mp_menu_message_box` (`func_L39_006872E8`): OK for a message, Yes and No for a question. While the
online menus are up they show the message in its place and press the box's button with the player's
answer (`mp_front_drive.c`).

The messages wait in a queue (`mp_ui_notices.c`) and open as the game raises its own server
messages: after the manager's update, with no popup up and no screen change pending. In the game's
own staging room a message from the network waits until the player leaves it; the online menus show it
there too. A message longer than 96 characters takes the tall layout the game gives its server
messages. Before the lobby's screens exist (the hub's first answers) a message waits for them.

A new session drops the messages, texts and limits of the last one. The network layer can call
`rac3_mp_ui_reset()` when the link goes, for a reconnect that uses the same session number.

## 4. What a server describes

A server can send a description (JSON, [TCP 10](../../port/game/rac3-pal/docs/MP_PROTOCOL.md#native-menus-tcp-10-feature_ui)).
How a host writes one, and gives it a program of their own, is in the server's
[lobby-screens.md](https://git.openrac.dev/OpenRAC/Server/src/branch/master/docs/lobby-screens.md).

| Key | What it does |
|---|---|
| `schema` | 3. Schemas 1 and 2 are read too ([below](#older-descriptions)) |
| `name`, `revision` | the server's name for it (40 bytes), and its number |
| `text.motd`, `text.announcements` | the message of the day and the announcements (8), each of 512 bytes, which the online menus and the game's ANNOUNCEMENTS page show |
| `limits.max_players` | the most players of a game made here, from 2 to 24. The lobby takes the smallest of this, `RAC3_ROOM_LIMIT` (8 by default) and the disc's own limit (16 on PAL, 8 on NTSC-U) |
| `screens` | the server's own pages, at most 16 |
| `show` | the page that opens when the description arrives, once for each `revision` of a session |
| `hide` | commands the online menu leaves out: `quick_match`, `find`, `create`, `lobby`, `clan`, `stats`. This changes the menu, not what the server allows |

The description is read whole (`port/mpui/description.cpp`): an unknown key, a wrong value or
a string over its limit refuses all of it, the log says why, and the one before it stays. Limits of
texts are in UTF-8 bytes, without control characters. JSON over 32 KB is refused unread. It ends
with the session.

`OPENRAC_RAC3_MP_UI=FILE` reads a description from a file, such as a host's `ui/rac3.json`, until a
server sends its own ([DEBUGGING.md](DEBUGGING.md)). The file's `server` block is for the server and
is passed over.

### Pages

```json
{
  "schema": 3, "revision": 1, "show": "night",
  "screens": [
    { "id": "night", "title": "SIEGE NIGHT", "help": "Tonight's event.", "on": ["online", "staging"],
      "items": [
        { "kind": "text", "label": "Starts at 20:00 UTC", "look": "heading", "align": "centre" },
        { "kind": "choice", "key": "map", "label": "NEXT MAP", "choices": ["Bakisi Isles", "Hoven Gorge"],
          "action": "server:vote", "help": "The map with the most votes is played first." },
        { "kind": "button", "label": "FIND A GAME", "action": "game:find" }
      ] }
  ]
}
```

| Key of a page | What it is |
|---|---|
| `id` | its name: 1 to 24 of `a-z`, `0-9` and `_`, not `game_list`, `staging` or `scoreboard` |
| `title` | 1 to 40 bytes, shown in capitals |
| `help` | what the online menu says about it, 160 bytes |
| `on` | the screens that offer it: `online` (three pages at most, as commands of the menu), and `find`, `create`, `lobby`, `staging`, `results` (one page each, on Select) |
| `items` | 1 to 64, one under the other. A page longer than the picture scrolls |

A page no screen offers is reached with `open:` or `show`. Pages close when a match starts.

| Item | Keys beside `kind` |
|---|---|
| `text` | `label` (512 bytes, `""` for an empty line), `look` (`body`, `heading`, `small`), `align` (`left`, `centre` or `center`, `right`), `colour` (`#RRGGBB`) |
| `button` | `label`, `action`, `help` |
| `choice` | `label`, `key`, `choices` (1 to 32 of 32 bytes), `value` (from 0), `action`, `help` |
| `toggle` | `label`, `key`, `value` (0 or 1), `action`, `help` |
| `number` | `label`, `key`, `low` (0), `high` (100), `step` (1), `value`, `action`, `help`; whole numbers within a million |
| `input` | `label`, `key`, `text` (what it starts with), `most` (characters, 1 to 200, 32 by default), `action`, `help` |
| `table` | `columns` (1 to 8 of `label`, `width` in per cent, `align`), `rows` (64 at most, one text of 64 bytes for each column), `action` |

A label is at most 32 bytes. `help` (160 bytes) shows at the side while the item is selected. A
`key` names what the player set and is used once on a page.

| Action | What it does |
|---|---|
| `back` | closes the page |
| `open:ID` | opens another page |
| `game:NAME` | in the menu: `quick_match`, `find`, `create`, `lobby`, `friends`, `clan`, `stats`, `servers`, `settings`. In a room: `ready`, `start`, `leave`, which asks first |
| `server:KEY` | sends the server an ACTION: the key, a value (a choice's place, a toggle's 0 or 1, a number, a table's row; 0 for the others), and what was typed |

A button takes any of them, the other items only `server:`. A choice, toggle or number is sent when
it has stood still for 0.6 seconds, or before the next button. The game sends at most four actions
at once and then one a second, in order, so a server's limit drops none.

The server answers with a `NOTICE`, another description, or nothing. A new description replaces the
last one, and the pages that are still in it stay open. A control it gives a `value` (an input's
`text`) shows that; one without keeps what the player set. So a server can send everyone in a room
the same page, with the votes counted so far, and each player still sees their own vote.

A player who types into a page is told that it goes to the server, and to type no password there.

### Older descriptions

Schemas 1 and 2 lay out three of the game's own screens (`game_list`, `staging`, `scoreboard`), and
schema 2 their Tab order (`navigation`). The online menus have screens of their own, so the tables,
their columns and the Tab order are checked and not used. The texts and buttons beside a
table, and the pages they open, are offered as a page on FIND GAME, STAGING and GAME OVER.

A game from before schema 3 gets such a description's name, limits and texts alone: the client says
which schema it reads when it asks (`UI GET`).

## 5. Online edge cases

In `host/mp_lobby.c`, `host/mp_cities.c` and `host/mp_packets.c`.

The proposed player name uses 1 to 16 printable ASCII characters with no leading or
trailing space. The client falls back to Player for a reserved name or a reserved
look-alike. The hub owns claimed names and checks their full set of look-alikes.

The OpenRAC server answers some of the game's requests differently from Sony's, or not at all;
each case ends in an answer the game already handles, never a wait without end:

| Case | What the player sees |
|---|---|
| A party request over the server's rate (5, then 1 a second, `LIST`, `ADVERT`, `CREATE`, `JOIN` alike) is dropped without an answer | the game list is asked for at most every 2 s (answered from the last list between); a list unanswered after 4 s is the last one known; a join or create unanswered after 8 s is refused (game not found, cannot create), and a party that answers after that is left at once |
| The hub lists no game server | an empty city list after 2 s, and a notice saying no server is online (once, until one is listed) |
| The hub or game server refuses a connection over its address limit | Too many connections from your address. |
| The host loses the game data vote or the vote ties | Everyone sees the same game data message before the game ends. |
| The hub or a server never answers a login | the game's login failure after 15 s |
| The game server's link closes, resets, stops reading (half the send queue waiting) or sends nothing for 20 s while the game keeps reading it (the clock is asked every 2 s) | the party ends as on the server's `END` (the game sees its players leave), every waiting request is answered, the games listed are forgotten, and the game itself tells the player: during a match its network-error box (text 0x1280) stays in the HUD until the match ends while the player plays on offline, and in the lobby or the staging room the next unanswered request brings up its message box (text 0x1189) with Disconnect; the next request connects again after 10 s (a server named directly too) |
| A server address that never answers a connect | at most 3 s an address, then the game's own failure |
| Server notices and lobby texts in UTF-8 | Latin-1 letters print as their plain letters, other characters as `?` (the game's font has no glyph for them) |
| The game asks for its announcements (`LOBBY_NEWS_REQUEST`) | the description's `text.motd`, then each of `text.announcements`, joined with spaces in one of the game's announcement records (waiting up to 2 s for the game server's description); none without them. The ANNOUNCEMENTS screen prints record i >> 1 for each i below the count (`func_L39_0068DDC8`), so two records would each show twice; retail's servers sent one. A text starting with `{RATCHET3_LOBBY_SETTINGS}` (the game's lobby settings, read and not shown) or `{TIP}` (the tips ticker's) keeps a record of its own |

The room's clock (DME's time, the server's clock) moves by a twentieth of each `TIME` answer's
difference after the first, and never steps back by less than a second, as the rac1/rac2
multiplayer mod's clock does; the host's own clock under it is a steady one.

## 6. The live scores of a match

On PAL. The map's caller of its live board allocates eight group heads, eight player nodes and
sixteen display lines. The replacement in `mp_live_scores.c` ranks all live heroes, keeps team
totals across pages and rotates through pages of eight players every four seconds using the network
clock. The original HUD still renders the page. While a multi-page board is visible, Page Up/Down, a
wheel turn, tapping the left or right half, or a vertical drag turns one page and restarts that
four-second interval. Both views show the same page. A chat editor takes priority. NTSC-U retains
the original single page. Individual games use the full slot number and never index a team label
with it.

`RAC3_WIDE_LIVE_SCORES` enables the PAL host builders for level 39 and maps
40-53. Their `LIVE_BOARD` bindings use `int (int, int)` and read the selected
heroes through `rac3_mp_wide_player`. These builders replace the original
fixed-size grouping pass, so they have no translated loop sites in `wide.json`.

## 7. The screens

Every screen of the game's multiplayer menus, by its number, and how to get in and out. The manager
holds a stack of screen objects and their ids; `func_L39_00686810` makes the object of an id (0 to
42), and `func_L39_00686E40` applies the requests screens make: id 0x2C asks for "back one screen",
0x2D is "nothing". The constructors, sizes and source files below are read from the matched C
(rac3-decomp, `src/levels/39_multiplayer_menu`). The titles are the English texts of the PAL disc:
each screen's `mp_menu_set_title` call (`func_L39_00689BD8`) asks `text_get` (`func_00381FF0`) for
the text number in brackets, and `mp/text_table.py` reads the number from the disc (`python3
port/game/rac3-pal/mp/text_table.py DISC.iso 0x10C7`). `port/tools/rac3_text.py PAL.iso NTSC.iso
--find WORD` lists every text number holding a word, both discs side by side and in any of the five
languages, so the port can show the game's own words (`mp_func_L39_0059A970(number)`) instead of
English of its own. Where the game sets no title or sets a name it looks up at run time, the cell
says so and names what the page shows instead. Id 32 aliases the city lobby.

To see which screen is open while you play, start the game with `OPENRAC_RAC3_MP_SCREENS=1`: each
change of the stack is written to the log as `rac3: mp screens: current N popup M ids 0x.. focus F`
(ids in hex). The presence line the launcher shows (`mp_presence.c`) names the stage from the same
ids.

The screens below are what a player sees offline and at the login. Online they run unseen under the
online menus, and what they ask for still happens: the staging room holds the room, CREATE GAME's
values go into the settings.

### 7.1 By number

| Id | Title the player sees (text number) | Constructor (size) | Source file |
|---|---|---|---|
| 0 | PROFILES (0x10C7) | `func_L39_0068B4D0` (0x33C) | L39_0068B460.c |
| 1 | no title; a rules page (CTF and Siege rule texts, 0x166C to 0x1670, 0x185A) | `func_L39_0068CDA8` (0x2C4) | L39_0068CDA8.c |
| 2 | ANNOUNCEMENTS (0xFFE) | `func_L39_0068D808` (0x778) | L39_0068D808.c |
| 3 | IGNORE LIST (0x10FE) | `func_L39_0068E160` (0x3BC) | L39_0068DDC8.c |
| 4 | BUDDIES (0xFC0) | `func_L39_0068FFD8` (0x27C8) | L39_0068FA80.c |
| 5 | CHALLENGES (0xFCF) | `func_L39_00691E60` (0x169C) | L39_00691900.c |
| 6 | the clan's name (set from the lobby record); CLAN MEMBERS, CLAN STATS | `func_L39_006932E8` (0x3D8) | L39_006932E8.c |
| 7 | CLAN MESSAGE (0xFCE) | `func_L39_00694E78` (0x2BC) | L39_00694C70.c |
| 8 | CLAN (0xFC8) | `func_L39_00695530` (0x408) | L39_00695530.c |
| 9 | the clan's name (set from the lobby record); CLAN MEMBERS | `func_L39_00696308` (0x4C4) | L39_00696308.c |
| 10 | no title call; INVITES (0xFC9), INVITE BUDDY, OPEN INVITATIONS | `func_L39_006C8BE0` (0x4C0) | L39_006C8BE0.c |
| 11 | no title; the message box (`mp_menu_message_box`): its text over the buttons Yes, No, OK, Cancel, Retry and Disconnect (0x102B to 0x102F, 0xF5F), each shown by a bit | `func_L39_00698C28` (0x2B8) | L39_00697E10.c |
| 12 | CREATE GAME (0xFE5) | `func_L39_00699838` (0x62C) | L39_00699838.c |
| 13 | no title; the extra game options (Normal, Chaos, Attrition, VEHICLES, NODES, PLAYER NAMES) | `func_L39_0069C138` (0x2E0) | L39_0069C138.c |
| 14 | ERROR MESSAGE (0xFDE) with Yes, No, OK, Cancel, Retry | `func_L39_006A05F8` (0x2D0) | L39_006A05F8.c |
| 15 | FIND GAME (0xF65) | `func_L39_006A0E80` (0x1644) | L39_006A0E68.c |
| 16 | GAME INFO (0xFF0) | `func_L39_006A2F50` (0x340) | L39_006A2F50.c |
| 17 | no title; game invitation and player search | `func_L39_006A57B0` (0x1728) | L39_006A4510.c |
| 18 | Game Over (0x11F5) | `func_L39_006A69C0` (0x494) | L39_006A61A0.c |
| 19 | KEYBOARD (0xFDF) | `func_L39_006A9160` (0x3C0) | L39_006A9160.c |
| 20 | LICENSE AGREEMENT (0xFFA) | `func_L39_006AF168` (0x2AC) | L39_006AF168.c |
| 21 | CREATE GAME (0xFE5), the local one | `func_L39_006ABC38` (0x2E8) | L39_006ABC38.c |
| 22 | STAGING (0xFF4) | `func_L39_006AF810` (0x2A8) | L39_006AF810.c |
| 23 | STAGING (0xFF4) | `func_L39_006ACEA8` (0x3C4) | L39_006ACEA8.c |
| 24 | no title; ONLINE PLAY, LOCAL PLAY, EDIT PROFILES, EXIT MULTIPLAYER | `func_L39_006B0728` (0x2B0) | L39_006B0720.c |
| 25 | ONLINE PLAY (0xF5B) | `func_L39_006B1080` (0x2898) | L39_006B1080.c |
| 26 | ENTER PASSWORD (0x1183) | `func_L39_006B2D50` (0x2B0) | L39_006B2D50.c |
| 27 | PLAYER DETAILS (0xF88) | `func_L39_006B3308` (0x2F4) | L39_006B32A8.c |
| 28 | PRIVATE MESSAGE (0xFE0) | `func_L39_006B63B8` (0x320) | L39_006B63B8.c |
| 29 | PROFILES (0x10C7) | `func_L39_006B6CC8` (0x2C8) | L39_006B6A80.c |
| 30 | RECENT PLAYERS (0x10ED) | `func_L39_006B9008` (0x2B4) | L39_006B9008.c |
| 31 | the city's name (dynamic) | `func_L39_006BAB00` (0x8768, the largest) | L39_006BA5C0.c |
| 33 | STAGING (0xFF4) | `func_L39_006BE7E0` (0x304) | L39_006BE580.c (handler L39_006C20B0.c) |
| 34 | no title; TEAM (0x1631) over the team colours and SKIN (0x1632) over the skin names (Ratchet, Robo, Thug, ...): the player's own picker in the room (`func_L39_006878F0`) | `func_L39_006CB4D8` (0x2C4) | L39_006CB4D8.c |
| 35 | STATS (0xF68) | `func_L39_006C4818` (0xD54) | L39_006C46F0.c |
| 36 | City Select (0xFB6) | `func_L39_006C8050` (0x3AC) | L39_006C8050.c |
| 37 | the title `func_L39_00687800` passes over a list of up to 256 texts to pick from (TYPE: Any, Siege, Capture the Flag, Deathmatch; "Pick new leader:" over a clan's members) | `func_L39_006CA2C0` (0x6B8) | L39_006CA2C0.c |
| 38 | TIPS (0x1655) | `func_L39_006CAEC8` (0x2B8) | L39_006CAA70.c |
| 39 | no title; the Capture the Flag options (0x10E2 and the rule texts) | `func_L39_0069F650` (0x2CC) | L39_0069F650.c |
| 40 | no text of its own | `func_L39_0069EB18` (0x2B4) | L39_0069EB18.c |
| 41 | no text of its own: a popup of two choices whose texts `func_L39_006878A0` passes (`func_L39_0069EAA8`); the host's player menu in the room (REQUEST TEAM CHANGE, KICK PLAYER) | `func_L39_0069E5C0` (0x2B0) | L39_0069E5C0.c |
| 42 | CONTROLS / CAMERA (0x18C8) | `func_L39_0069D2D8` (0x2CC) | L39_0069D2D8.c |

### 7.2 What the lobby is asked for, and what it answers

**Passwords.** The port takes a game's password from CREATE +0x78, JOIN +0x30 or JoinChannel +0x2C.
Join Game uses the security value at GameList +0x40 and GetWorldSecurityLevel +0x24. A locked city
that the disc selected automatically opens the same masked keyboard as `func_L39_006A3AB0` with
title 0x1183, or the online menus' own question. During a blocking JoinChannel wait the Medius pump
opens the keyboard. Time spent entering a password pauses the timeout in `func_L39_006D8AD8`. A
change of city cancels the prompt. Local profile credentials stay separate.

**Who may join.** A host can restrict the next game to the current input or platform, or to trusted
players (the server checks each account's score; a refusal shows the game's CREATE GAME FAILED box
with the reason). The region validates the current card again on entry and after changes.

**Moderation.** The online menus and the Multiplayer tab offer the server-authorized actions for
each remote player. The server rechecks the target session on confirmation. A host's kick asks the
server, and a kick removes both local seats through the normal LEFT path. Device and network
identifiers stay on the server. Block and allow selections last until logout. A nonempty allow list
limits the next game to those keys. A report submits references to recent displayed messages and
compact room events for staff review. Submitted evidence expires after 90 days. See [room policy and
moderation](../../port/game/rac3-pal/docs/MP_PROTOCOL.md#room-policy-and-moderation).

**Friends and clans.** Buddies, the ignore list, clans, their invitations, bulletins and challenges
are answered by the launcher's social session through the private pipe (see [Friends, homes and
recovery](../../launcher/docs/SOCIAL.md)). Without it (a standalone run, a guest or an older
launcher) BUDDIES and CLAN are greyed in the game's own hub. Joining a listed game whose room code a
friend's current game invitation names on this server uses the invitation route (JOIN2 route 2).

**Refusals.** The port's refusals use the game's text bank (`func_00381FF0`) in its message box
(`func_L39_006872E8`). Where the bank has no words for the reason, a short line of the port's goes
under the game's heading, after a blank line, as the kick's "Are you sure?" goes under the
player's name. The bank lines used:

| Case | Game text | Port's line under it |
|---|---|---|
| Account already playing | 0x1288 "Account already logged in…" | none |
| Bad Player key | 0x128B "Login failed! Please check your account details…" | none |
| Mods loaded | 0xF78 "Login failed" | "Please turn off mods and try again." (the local check names them) |
| Rules not accepted | none | none: the game shows the rules to accept |
| Other version or room size | 0xF6C "Connection failed" | "This server needs …" |
| Game data mismatch, TLS failure, bad server list | 0xF6C "Connection failed" | the reason |
| Server that never greets (an older protocol) | 0x1144 "Connection timed out…" | none |

The game's own licence page is passed by: the player accepts a server's rules on the way into it.
The microphone notice has no bank line either: "Microphone access denied. Please allow microphone access in your system settings to talk."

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

The map pass beside `func_L39_00635270` prints active speakers once per console in font 1, in their
team colours, with the map's gold marker sprite (`func_00385398`). The same pass draws the touch
button and warnings, even with text chat disabled. The composer's view hides the radio while
editing. After a denied microphone attempt, the next idle hub, city or staging screen shows access
instructions once, as a message (section 3). The operating system still owns its permission prompt.

**Players in a match.** During a match, open chat and choose Players (F2 or Select). The lobby's
Player Details is not loaded then, so the map's own pause menu stands in for it (`mp_hud_panel.c`):
the same four frame models and highlight (`func_L39_005E3C18`), made as GUI elements in that
player's context in free slots 0x1E and 0x1F. The first line is the shown player in their team
colour between the L1 and R1 glyphs; below it MUTE CHAT, MUTE VOICE (UNMUTE once set) and CANCEL
(text 0x1398). Up and down move the highlight, past greyed entries, with the pause menu's move
sound; Cross or Enter chooses with its choice sound (`func_L39_005E4150`, sounds 3 and 4). Left and
right, L1 and R1 or Page Up and Page Down step through players. An entry that does not apply is
greyed, as the pause menu greys its own: both mutes on your own line, voice for a player who cannot
talk. Square or Backspace still toggles voice mute. Triangle, Circle or Escape goes back. Touch and
the mouse use the same rows. Platform, version and mods have no field on any of the game's in-match
screens, so the panel leaves them to the Multiplayer page. F2 also opens the panel directly from
play. When text chat is off, the quick chat button and touch Players button still reach it. A panel
the HUD stops refreshing (the pause menu, the end of the match) comes down by itself. The highlight
follows `func_L39_005E3F08`'s two sets: 0.45 x 0.05 on the entry's line with one player on the
console, 0.45 x 0.07 and 0.02 lower with two to four (the level's `.lit` at `$gp` - 0x457C on PAL,
the same values 0x18 lower on NTSC-U).

**Match chat.** On a map, Enter opens party chat, T opens team chat and Y opens the
quick list. Hold D-pad up, point the right stick and release up to send. Release at
centre for the keyboard. D-pad up works alone in plain play, and the game does not get
the d-pad then. With the weapon quick select open, while choosing where to respawn, in
the pause menu, on the start and end screens and in the lobby, hold **Select** with it
([Match overlays](MATCH_OVERLAYS.md#during-a-match)). Quick-only keeps the list open.
D-pad and Cross select a key or command. Square deletes, Start sends, L3 changes audience,
R3 or Tab switches between keys and commands. Escape, Back or the pad's east button cancels.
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
printed. At normal size the left edge is x 14 and the pitch is 16 at 0.95 scale
(12 at 0.68 in a split view). Font 1 uses the game's shadow. The last second
fades both the line and its marks. The sender is in their team colour from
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

While level 39 is resident, `mp_ui_keyboard_share` takes screen 19's printable keys
and alternate pages in the order of `func_L39_006AA0F0`, using the disc's own
table and `func_L39_005958A0` conversion. Screen 19 puts German before Spanish
in its table. English has four pages on PAL and two on NTSC-U
(`func_L39_006A77A0`). Italian has four pages, the other languages three.
The map draws the four key rows with the localised action captions from
`func_L39_006AB098`. The saved quick list, text field,
rejection and touch controls use the map copies of FontTextWidth, FontPrint,
DrawFlatBox and text_get. They share the view's scissor and restore its font.
The port menu still owns settings. No match chat windows run in the debug overlay.

[The Multiplayer tab and match overlays](MATCH_OVERLAYS.md) cover player cards,
the live scores, speaker levels and the controls for each input. The desktop
menu and touch drawer share the same groups while connected to a game server.

A card describes the player's reported setup and confers no privileges. The build defaults
to custom. Only release packaging that sets `OPENRAC_OFFICIAL_BUILD=ON` marks it official.
Launcher Settings > Controls > Multiplayer hotkeys shares the five keyboard bindings with
the in-game Controls > Hotkeys panel. The defaults are Enter, T, Y, B for push to talk and
G for team ping.

### 7.3 Entry and exit paths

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
and the map returns to level 39 on the results screen (18), as the presence line assumes.

### 7.4 Scripted menu walks

`port/tools/game_checks/rac3/menus.py` accepts `--exe`, `--data`, `--version pal` or
`--version ntsc` and `--only` with comma-separated routes. Use `--list` for all steps.
`mp-profiles` visits the offline editor, keyboard and controls. `mp-local` visits both
option pages and joins, drops and rejoins pad two. `mp-split` loads a map. The pad
adapter supports two local controllers. `mp-quit` checks the return to the local setup after
quitting. For the five-minute results and replay walk use
`--only mp-results --timeout 600`. Review HUD and pause branches from the pictures. Add
`--window-size 1280x720 --aspect 16:9` to walk them on a wide window.

`mp-hub` logs in and stops at the online menu, and `mp-online` opens and closes every screen of it.
Both need a server: `--server 127.0.0.1:7177` for a
disposable local one, or `--server-jar PATH/server.jar` (the OpenRAC Server's jar, with its
`.env.defaults` beside it; `--java` names the program that runs it) for one the walker starts on
loopback ports of its own and ends by its pid. The walk expects a first login with the city picker and
licence. `online.py` beside it plays the online menus from there
([MULTIPLAYER_UI.md](MULTIPLAYER_UI.md#9-trying-a-change)).

The scripts schedule pad presses by frame. Server delay, saved city, a skipped licence, different
announcement settings or a different controller profile can change those timings. Review
`pages.txt`, `run.log`, `report.json` and the step pictures on a failure. The `-1,-1|@mp` records in
the menu log describe the lobby's current screen, popup, focus and local players and the port's own
online screen (`front`, `openrac_front_screen_id`), or the map. They never count as rendered text. The HUD checks verify the map stays loaded and retain pictures for
inspection. They cannot establish that a particular player spawned or an objective is correct.

### 7.5 What to check on the game's screens

- Keyboard (19): typing on the host keyboard enters letters, Backspace deletes, Return finishes,
  Escape cancels.
- Messages at the login: the game's own message box with OK; Cross or a click on it closes it.
- Local play: two pads join, take a skin and a team, change the weapons and the options, start a map
  and come back to the local CREATE GAME.
- A window wider than 4:3: the backdrop fills it, and the mouse still points at the right control.

### 7.6 Chat and voice in a match

Set `OPENRAC_RAC3_MP_SCREENS=1` and `OPENRAC_RAC3_NET_LOG=1` on both clients.
Use a same-team split pair, a remote teammate and an opponent. Repeat on PAL and NTSC-U.

1. Send party and team lines with Enter and T. Capture the feed with a kill and a
   departure, then the keyboard, Y list and scrolled history. Try a German Z and a
   Spanish ñ. Edit both drafts at once, then cancel one and play on that pad.
   Try touch input in the other half. Confirm the opponent gets no team line.
2. Press F2 during play. Step through Players, mute just text, then mute just voice.
   Check your own line greys both mutes and the cursor skips them.
   Repeat with text chat off. Hold B or the touch talk control while steering.
   Capture the active names, a denied microphone warning and the next idle lobby's
   message. Check the second view stays live while the first is typing.
