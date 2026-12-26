# The online menus

How the menus of Up Your Arsenal's online play and Local Play are built, and how to change them: add
a screen, a popup, a setting, a match option or a filter, and try it without a server or with two
players on one computer.

The port draws these screens itself, in the game's own style: the disc's fonts, menu shapes and map
pictures, on the native 2D layer. The game's lobby (level 39) still runs, unseen, and does
the online work. Its own screens, the lobby's rules and the calls we make into it are in
[MULTIPLAYER_LOBBY.md](MULTIPLAYER_LOBBY.md); the packets are in
[MP_PROTOCOL.md](../../port/game/rac3-pal/docs/MP_PROTOCOL.md).

- [1. Where to look](#1-where-to-look)
- [2. How a frame works](#2-how-a-frame-works)
- [3. Screens, popups and messages](#3-screens-popups-and-messages)
- [4. Common changes](#4-common-changes)
- [5. Laying out a screen](#5-laying-out-a-screen)
- [6. The controls](#6-the-controls)
- [7. Buttons, keyboard, mouse and touch](#7-buttons-keyboard-mouse-and-touch)
- [8. The game's side](#8-the-games-side)
- [9. Trying a change](#9-trying-a-change)
- [10. Another game](#10-another-game)
- [11. Not done yet](#11-not-done-yet)

## 1. Where to look

| To change | Open |
| --- | --- |
| A text, in any language | `port/mpui/words_table.cpp` |
| What a screen shows and where | `port/mpui/front/screens/<screen>.cpp` |
| A colour, a text height, a row's height, a speed | `port/mpui/front/theme.h` |
| What a game tells the menus, what the menus ask for | `port/mpui/front/contract.h` |
| What a value on a screen comes from | `port/game/rac3-pal/host/mp_front_state.c` |
| What happens when the player chooses something | `port/game/rac3-pal/host/mp_front_drive.c` |
| The options of a new game | `port/game/rac3-pal/host/mp_front_create.c` |
| The online settings | `port/game/rac3-pal/host/mp_front_settings.c` |
| The filters of FIND GAME and the host's rules | `port/game/rac3-pal/host/mp_filters.c` |
| The made-up server the demo shows | `port/game/rac3-pal/host/mp_front_demo.c` |

The screens, all in `port/mpui/front/screens/`:

| Screen | File | Opens from |
| --- | --- | --- |
| ONLINE PLAY, the menu | `online.cpp` | the login |
| FIND GAME and its filters | `find.cpp` | the menu |
| CREATE GAME | `create.cpp` | the menu |
| LOBBY, the server's chat rooms | `lobby.cpp` | the menu |
| FRIENDS, and inviting them | `friends.cpp` | the menu |
| CLAN | `clan.cpp` | the menu |
| STATS and ONLINE SETTINGS | `stats.cpp` | the menu |
| SERVERS | `servers.cpp` | the menu |
| STAGING, a game's room, and the team and skin picker | `staging.cpp` | joining or creating a game |
| GAME OVER, the results | `results.cpp` | the end of a match |
| A player's card, reports, bans and mutes | `person.cpp` | any player's name |
| Chat, quick chat, a line of text, yes or no | `popups.cpp` | several screens |
| A server's rules, to accept or to read | `rules.cpp` | the way into a server, SERVERS |
| A page the server describes | `server.cpp` | the menu, Select on other screens, or by itself |

## 2. How a frame works

```
 the game's memory, the server, the launcher's account
        |  mp_front_state.c, _create.c, _records.c, _settings.c, _drive.c (messages)
        v
 openrac_front_state          plain C: everything the menus can show this frame
        |  openrac_front_frame()
        v
 port/mpui/front              C++: draws the screen, reads the input, knows no game
        |  openrac_front_take()
        v
 openrac_front_command        plain C: what the player asked for
        |  rac3_front_command(), kept until the lobby can take it
        v
 mp_front_drive.c             carries it out: a lobby call, a packet, a saved setting
```

The rule that keeps this simple: **state goes in, commands come out.** A screen never calls the
game and never changes the state it is given. It draws the state and sends a command; what the
command changed shows in a later frame's state. The menus therefore run the same on a real server,
on the demo's made-up one and in the unit test.

The layers inside `port/mpui/front`, each using only the ones below it:

| Layer | Files | What it does |
| --- | --- | --- |
| `screens/` | one file a screen | cuts the picture into areas, draws them, sends commands |
| `Front` | `front.h` | which screen and popups are open, what they remember, the commands |
| shared parts | `common.h`, `chrome.h` | names, team marks, chat, option lists, popups; the frame, boxes, headings |
| `Ui` | `ui.h` | the controls and the selection |
| `Painter` | `painter.h` | text, lines, fills, icons, pictures, clipping, fading |
| `Canvas` | `canvas.h` | what a game implements; the unit test has one that records |

`port/game/common/lib/mp_front.cpp` is the canvas on the native 2D layer. It also puts together the
letters the disc's fonts lack (Polish, Czech, Turkish) from a base letter and its mark.

## 3. Screens, popups and messages

**The stage** says where the game is; `current_stage()` in `mp_front_state.c` reads it from the
lobby's own screen:

| Stage | When | The menus show |
| --- | --- | --- |
| `STAGE_NONE` | before the login, in a match | nothing: the game's own screens |
| `STAGE_MENU` | logged in, or in local play, in no game | the screen the player opened, ONLINE PLAY first; CREATE GAME in local play |
| `STAGE_ROOM` | in a game's room | STAGING |
| `STAGE_RESULTS` | after a match | GAME OVER |

`Front::follow_stage()` changes the screen when the stage changes. No command opens STAGING: joining
a game changes the stage, and the screen follows.

**Local play** has the same CREATE GAME, STAGING and GAME OVER. `state.local` is 1 there, and a screen
leaves out what needs a server: chat, invites, ready, cards, the host's rules. `mp_front_local.c`
fills the room and works the game's own screens underneath. The second player keeps the game's
buttons: Circle joins, Triangle leaves, L1/R1 change the team, L2/R2 the skin, left and right the
profile.

**Screens** are a stack. `front.open(screen)` puts one on top, `front.back()` removes it. Triangle
that no control took calls `back()`, so a screen needs no code for it.

**Popups** lie over the screen: `front.show(Popup::CHAT)`, `front.close_popup()`. The top one alone
reads input. Two are ready-made, for any screen:

```cpp
// Asks for a line of text, then sends the command with it.
front.ask("ADD A FRIEND", "Their name on this server.", {.kind = OPENRAC_FRONT_DO_ADD_FRIEND});

// Asks yes or no, then sends the command.
front.confirm("LEAVE GAME", "Your place goes to the next player.",
              {.kind = OPENRAC_FRONT_DO_LEAVE_GAME});
```

**Messages** (`openrac_front_state::notice`) come from the game: an error, a question, a server's
password, a wait with CANCEL. One shows at a time, over everything. In `mp_front_drive.c`, `say()`
shows one and `wait_for()` starts a wait. Every message with a new `id` is a new message.

**A server's rules** (`openrac_front_state::rules`) come from the game too, on the way into a server.
They lie over everything but a message, and before the menus when the first login stops at them. The
answer is `OPENRAC_FRONT_DO_ANSWER_RULES`.

**The server's pages** are screens too, all with the number `OPENRAC_FRONT_PAGE`. What a server can
put on one is in [MULTIPLAYER_LOBBY.md](MULTIPLAYER_LOBBY.md#4-what-a-server-describes).

- `openrac_front_describe()` takes the description, which `mp_ui_server.c` gets from the server.
- `ServerPages` (`server_pages.h`) keeps it, with what the player has set, and paces what goes back.
- `screens/server.cpp` lays a page out as rows of one list and draws it with the usual controls.
- `Front::run()` carries out an item's action. A `server:` action reaches the game as
  `OPENRAC_FRONT_DO_SERVER`.
- `Front::offer_page()` puts the page for a screen on its command bar, `online.cpp` in the menu.

A new kind of item needs a reader in `port/mpui/description.cpp`, its drawing in `server.cpp`, the
same check in the server's `PageSchema.java`, and a row in the table of kinds.

**Invitations** (`invitation`) show on ONLINE PLAY, and as a card over the other screens; Select
opens it.

**What is kept.** `Memory` in `front.h` holds what a screen must remember between frames, such as
the open tab. It is cleared when the menus go away: at the logout and when a match starts. Do not
keep such things in a `static`: it would outlive the player's session.

## 4. Common changes

### A new text

The menus, the messages and the match's HUD follow the game's language: English, French, German,
Spanish and Italian on PAL, English, French and Spanish on NTSC-U.

1. Write the text in English where it is shown, through `say()` (C++, `mpui/front/words.h`) or
   `openrac_say()` (C, `mpui/words.h`). Labels of option rows and messages go through it already.
2. Add its row to `port/mpui/words_table.cpp`, with all four translations. A text without a row
   stays English in every language.
3. Look at it in German and French, the longest: section 9.

- **Values** go in `{0}`, `{1}`: `say("Joining {0}...", name)`. Never join a sentence from pieces;
  the order of words differs.
- **Counts** need two texts: `say_count(n, "{0} player", "{0} players")`.
- **One English word with two translations** gets its place before a bar: `"maps|Any"` and `"Any"`.
- Use the words the game itself uses for maps, modes and weapons, and say "tu", "du" and "tú".
- What goes over the wire, into the log or into the settings stays English: translate where a player
  reads it. Names and texts from players and servers are shown as they are.

### Room for names

A name, a server's text or a translation can be as long as its field. `Painter::text()` prints a long
text narrower, then smaller, then with "...", so give every text its own area:

- Two texts on one line share it by `second_width()` (`painter.h`): the second gets what it wants, and
  the first keeps at least half.
- Text in a box starts at `draw_text_box()` or `begin_message()`, never at the box's edge.
- `test_long_texts_stay_apart` (`mpui_front_test`) fills every name to its last byte and fails when
  two texts meet.

### A new option of CREATE GAME

In `mp_front_create.c`:

1. Add its number to the `NEW_…` list and its value to `g_new`; set its first value in `KEPT` or `start()`.
2. List it in `list_rules()`, `list_weapons()` or `list_advanced()`: `add()` with a label of ours,
   or `add_named()` with one of the game's texts, which is then in the player's language.
3. Change it in `rac3_front_create_step()`, or `rac3_front_create_text()` for a text.
4. Send it. An option of the game's own goes to `write_block()` (what the match reads) **and**
   `pack_options()` (what the list shows of the game). One the server checks is a host rule: see
   the next part. Local play has its own place for it: `rac3_front_create_local()`.
5. To keep it for the next game, local or online, add its row to `KEPT`. The name, the password and
   the players on this screen are not kept.

The screen needs no change: it draws whatever is listed. Rules that depend on the map or the mode
(`has_siege()`, `wants_nodes()`) belong in small functions that both the list and the hosting ask.
`g_new` keeps what the player chose even while the map rules it out.

### A new filter, or a rule the host sets

Both are rows of one table in `mp_filters.c` and `mp_filters.h`: `mp_filter_name()`,
`mp_filter_value()` and `mp_filter_choice()` (with its default) with `host` 0 for the filters of
FIND GAME and 1 for the host's rules. A row shows up at once in the filters, in CREATE GAME
(PLAYERS), in ONLINE SETTINGS and in the port's Multiplayer tab, and is saved.

Rows are saved by their number (`game_list_filter_N`): **add new rows at the end**, or players'
saved choices move to other rows. When the default is not 0, name the row in `filter_default()` in
`mp_front_state.c` too, or the list says "filtered" when it is not.

MAP, WITH FRIENDS ONLY and HIDE STARTED GAMES are not in the table: `mp_front_state.c` keeps them
for the session only.

### A new online setting

In `mp_front_settings.c`: a number in `enum setting_id`, before the headings, and a row in
`options[]` with `SWITCH`, `CHOICE` or `SLIDER`:

```c
[SPEAKERS] = SWITCH(
    DISPLAY, "game_voice_overlay", "SHOW SPEAKERS", "Show who is speaking during a game.", 1
),
```

The game's code reads it with `openrac_game_option("game_voice_overlay", 1)`. Use the same key and
the same default as the port's Multiplayer tab (`port/game/common/debug/voice.cpp`,
`debug/chat.cpp`), so that both show one setting. `disabled()` returns the sentence shown when a
setting cannot be used now. A choice needs its texts in `describe_option()`.

### A new value on a screen

1. Add the field to its struct in `contract.h`, with a comment that says its unit and what "not
   known" looks like.
2. Fill it in `mp_front_state.c`, in the matching `fill_…` function.
3. Give the demo a value for it in `mp_front_demo.c`.
4. Draw it.

Every text in the state is UTF-8. Text from the game's memory is not: copy it with `copy_guest()`,
or with `rac3_front_text()` for one of the game's numbered texts.

### A new command

1. Add it to `enum openrac_front_command_kind`, with a comment that says what `id`, `value`, `key`
   and `text` hold. Add it at the end of its group; the numbers are not saved or sent anywhere.
2. Send it: `front.send(OPENRAC_FRONT_DO_INVITE, 0, 0, person.key);`
3. Carry it out in `mp_front_drive.c`: in `person_command()` when it is about a player, else in
   `carry_out()`.
4. Answer it in `rac3_front_demo_command()` when the demo should react.

A `key` names a player, a server or a game while the lists change under the player. Turn it back
with `rac3_front_player()`, `rac3_front_server()` or `rac3_front_world()`, and expect "gone".

### A new screen

1. `contract.h`: an `OPENRAC_FRONT_…` in `enum openrac_front_screen_id`, before
   `OPENRAC_FRONT_SCREENS`.
2. `front.cpp`: its title in `screen_title()` and its case in `Front::draw_screen()`.
3. `front.h`: `void draw_news(Front& front, Area body);`
4. `screens/news.cpp`, and the file in the `openrac_mpui` list of `port/CMakeLists.txt`.
5. A way in: a row in `kCommands` in `screens/online.cpp`, with its sentence in `help_text()`.
6. `mp_front_drive.c`, `open_screen()`: what to ask the server for when it opens.
7. `mp_front_demo.c`: a row in `SCREENS`, so `OPENRAC_RAC3_FRONT_DEMO=news` opens it.

The unit test draws every number up to `OPENRAC_FRONT_SCREENS`, so the new screen is tested, empty
and full, at both widths, without a new line of test.

A whole screen:

```cpp
// NEWS: the server's texts of the day, one row each.
void draw_news(Front& front, Area body) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Area box = draw_box(ui, body);
    box = draw_heading(ui, box, "NEWS");

    const ListSpec spec{
        .name = "news",
        .count = state.news_count,
        .key = [&](int n) { return state.news[n].key; },
        .empty = "This server has no news.",
    };
    const ListResult list = ui.list(box, spec, [&](const ListRow& row) {
        front.paint().text(
            row.area.inset(theme::kPad, 0.0f),
            state.news[row.index].title,
            kBodyText,
            row.item.focused ? theme::kBright : theme::kGold
        );
    });

    if (list.chosen >= 0) {
        front.send(OPENRAC_FRONT_DO_READ_NEWS, 0, 0, state.news[list.chosen].key);
    }

    ui.hints({{PRESS_ACCEPT, "READ", list.cursor >= 0}, {PRESS_BACK, "BACK"}});
}
```

### A new popup

1. `front.h`: a value in `enum class Popup` and `void draw_news_popup(Front& front);`
2. `front.cpp`: its case in `Front::draw_popup()`.
3. The function, in the file of the screen it belongs to, or in `popups.cpp`:

```cpp
void draw_news_popup(Front& front) {
    Ui& ui = front.ui();
    Area area = begin_popup(front, "news", 380.0f, 160.0f, "NEWS");
    front.paint().wrapped(area, front.memory().news, kBodyText, theme::kGold, 18.0f);

    ui.hints({{PRESS_BACK, "CLOSE"}});

    if (ui.take(PRESS_BACK)) {
        ui.sound(SOUND_BACK);
        front.close_popup();
    }

    ui.end_layer();
}
```

Every popup answers Triangle itself and ends with `end_layer()`. Without the first the player is
stuck in it; without the second everything drawn after it lands in its layer.

### A new icon

Add it to `enum class Icon` in `icons.h`, before `COUNT`, and its SVG paths at the same place in
`icons.cpp`. The sheet has 64 places, eight across. Draw it on a square of 24 units with lines
about 2 wide, like the others, and look at it at 13 units: that is how large it is beside a text.

## 5. Laying out a screen

The picture is 448 units high. It is 597.33 wide at 4:3 and up to 796.4 at 16:9, so every screen has
to work at both. A unit is as wide as it is high. `front.wide()` tells whether there is room for a
third column. A new screen gets `body`, the inside of the main panel.

A screen cuts its area into pieces and never adds up coordinates itself:

```cpp
const Area left = body.cut_left(front.wide() ? 340.0f : 262.0f);
body.cut_left(theme::kGap);        // the gap between two boxes
const Area entry = body.cut_bottom(24.0f);
```

`cut_top`, `cut_bottom`, `cut_left` and `cut_right` return the piece and shrink the rest. `inset`
returns a smaller copy. `draw_box()` draws a box and returns its inside, `draw_heading()` its
heading, and `cut_tabs()` cuts the row of tabs off the top.

What makes a screen look like the game's own:

- **The frame is the game's.** `draw_frame()` draws the disc's own plates and brackets, and
  `begin_popup()` its popup panel. They stretch between their corners. Do not draw another frame.
- **Gold on amber.** `theme.h` has every colour. Text is `kGold`, the selected row `kBright`, a
  second thought `kMuted`. Green, orange and violet mean friends, trouble and whispers and nothing
  else. A meaning never rests on a colour alone: teams have shapes too, a bad ping has fewer bars.
- **Rows** are 22.5 units (`theme::kRow`), the game's own pitch, with a line under each.
- **Two fonts.** `kHeadingText` is the wide capitals of the game's menus, for our own words.
  `kBodyText` and `kSmallText` are the plain font, for everything players write: the wide one has
  no small letters.
- **One sentence of help.** The selected option explains itself in a box, in words a player uses.
- **Text that may not fit** is cut with "..." by `paint().text()`. `draw_sliding()` slides it.
  `paint().wrapped()` breaks it into lines. Try it with a 32-letter name.
- **Movement** goes through `ui.glide()`, with the times in `theme.h`. A screen never waits for a
  movement to end.

## 6. The controls

A control is a call each frame: it draws itself, takes part in the selection, and returns at once
what the player did with it. There are no control objects to create or destroy.

| Call | Draws | Returns |
| --- | --- | --- |
| `ui.command(area, "FIND GAME")` | a menu's row, wide capitals in the middle | chosen |
| `ui.action(area, "ADD FRIEND")` | the same from the left, for a player's card | chosen |
| `ui.button(area, "OK")` | an answer of a message box, in capitals | chosen |
| `ui.option(area, "MAP:", value)` | `MAP:  < Bakisi Isles >` | -1 or 1 for a step, 2 for Cross |
| `ui.toggle(area, "FULL GAMES:", on)` | a switch | changed |
| `ui.slider(area, "VOLUME:", share, step, "80%")` | a track | changed |
| `ui.tabs(area, labels, current)` | tabs, on L1 and R1 | the tab shown |
| `ui.list(area, spec, row)` | a list that scrolls, any length | the selected row, the chosen row |
| `ui.reading(area, name, count, pitch, row)` | a text to read that scrolls, no selection | whether it is too long for the area |
| `ui.text_field(area, "name", text, hint, most)` | a line to type in | finished |
| `ui.item(id, area)` | the bar only, for a control of your own | focused, hovered, chosen |
| `ui.hints({{PRESS_ACCEPT, "JOIN"}, …})` | the commands at the bottom | |

`draw_options()` in `common.h` draws a whole list of `openrac_front_option`: CREATE GAME, the
filters and the settings are that one call.

Four things to know:

- **Names must be different** within a screen. A control is known by its label or name; in a loop,
  give the row's number or key too: `make_id("quick", n)`.
- **Give a list a `key`** when its rows come and go, as players and games do. The selection then
  stays on the same player when somebody above leaves.
- **`take()` uses a press up.** `ui.take(PRESS_CIRCLE)` is true once, for the first who asks. Draw
  the controls first and ask for the screen's own buttons after them.
- **A command that cannot be used is shown, not hidden**: pass `enabled` as false. It turns grey and
  makes the game's "no" sound.

## 7. Buttons, keyboard, mouse and touch

Every device moves the same selection. The prompts follow the device used last.

| Button | Everywhere |
| --- | --- |
| Cross | choose |
| Triangle | back, close |
| L1, R1 | tabs, the page of a list or of a text |
| L2 held | talk; with voice chat switched off, an offer to switch it on |
| Select | open the invitation that waits |

| Screen | Circle | Square | Start | Other |
| --- | --- | --- | --- | --- |
| ONLINE PLAY | | your card | | R1 joins the invitation |
| FIND GAME | refresh | filters | | |
| CREATE GAME | create | | create | |
| SERVERS | refresh | favourite | its rules, or remove one you added | |
| LOBBY | quick chat | the player's card | | L1, R1 the chat room |
| FRIENDS | | add by name | | |
| STAGING | ready | quick chat | start, for the host | |
| GAME OVER | play again | chat | play again | |

On a keyboard: the arrows, Enter, Escape, Tab, Page Up and Page Down, Home and End; T opens the
chat. The other buttons have keys too: F is Square, R Circle, G Start, Q and E are L1 and R1, V is
L2, C is R2 and I is Select. A click or a tap chooses, the right button goes back, the wheel
scrolls. Each command at the bottom can be clicked. While a text is typed the letters are letters,
and with a pad the on-screen keys open.

A screen gets all of this from the controls. It names presses (`PRESS_CIRCLE`), never a device's
buttons.

**The keys** are one table, `port/mpui/front/keys.h`: the key, its press, and the name a prompt
gives it. They are the menus' own and do not follow the keys a player binds for play. The port also
turns keys and clicks into the pad's buttons, for the game's own menus; `mp_front.c` drops those,
or a click would press Cross and Circle as well.

L2 has two jobs. Where there is voice chat it talks, and R2 alone looks back through the chat.
Elsewhere L2 and R2 look back and forward.

## 8. The game's side

All in `port/game/rac3-pal/host/`; the NTSC-U version builds the same files.

| File | What it does |
| --- | --- |
| `mp_front.c` | the disc's fonts, the input, the frame |
| `mp_front_pictures.c` | the maps' photos and plans and the menu's art, read from the disc |
| `mp_front_shapes.c` | the game's menu shapes, posed |
| `mp_front_state.c` | players, servers, games, the room, chat, the results |
| `mp_front_create.c` | the game being made, and hosting it |
| `mp_front_local.c` | local play: its room, its players, its commands |
| `mp_front_records.c` | the player's record and the rankings |
| `mp_front_settings.c` | the online settings |
| `mp_front_drive.c` | the commands, the messages, the waits |
| `mp_pause_hud.c` | the pause menu's way to the multiplayer settings |
| `mp_loading.c` | a match's LOADING screen, over the game's sliding picture |
| `mp_front_demo.c` | the made-up server |
| `mp_ui.c` | where the lobby calls the above; with `mp_ui_*.c`, the game's own screens ([MULTIPLAYER_LOBBY.md](MULTIPLAYER_LOBBY.md#1-what-the-port-adds)) |

**When a command runs.** The lobby's calls are safe only in its own update, when no screen of its is
changing. So `rac3_front_command()` keeps commands (32 at most), and `rac3_front_update()` runs one
per update once the lobby is quiet. Three do not wait: the answer to a message, CANCEL and the talk
button.

**Calls that take long.** Joining and creating a game draw frames until the server answers. Between
`begin_call()` and `end_call()` the wait shows with CANCEL. `end_call()` also shows the reason when
the server refuses.

**The lobby's own questions.** The lobby still opens its message box and its keyboard, unseen.
`mp_front_drive.c` replaces both (`mp_func_L39_006872E8`, `mp_func_L39_00687450`): the menus show the
question, and the answer presses the lobby's button. A question of the lobby that you add no code
for therefore still reaches the player.

**Lists that keep fresh.** `refresh_lists()` asks again for the games and players of the open screen.
`open_screen()` asks once when it opens. Neither asks for what no screen shows.

**Friends, requests and the clan** come from the launcher, which answers from its own copy so the game
never waits for the network. A reading of a copy older than 8 seconds makes the launcher renew it from
the hub, on a thread of its own (`launcher/core/src/social/shared.rs`). `read_profile()` therefore
reads twice, 1.5 seconds apart, every 10 seconds. A standalone run has no such lists.

**Both versions of the game.** PAL and NTSC-U have different addresses:

- Write an address as `RAC3_MADDR(0x00241460u)`, the PAL one. The build turns it into the other.
- A file that uses `RAC3_PAL` includes `<rac3_version.h>` itself. Without it the PAL half is left out
  without a word.
- A call to a game function nobody called before (`mp_func_…`), or a new address, needs its NTSC-U
  partner in `port/game/rac3-ntsc/release/mp_pairs.json`. Make it with
  `port/trespasser/translator/match/rac3_mp_pairs.py`, which needs both discs' data. The NTSC-U build stops with
  the name of the function when one is missing.
- `mp_func_L39_006872E8` and its keyboard twin take their arguments in another order on NTSC-U.

### The map behind the menus

In **Graphics > Picture**, **Live map backdrop** changes the online menus immediately.
Desktop starts with it on. Android, Low effects detail and installations without usable
map exports keep the scrolling picture. Low detail preserves the player's saved choice.

With extracted levels, the online front end visits Bakisi Isles through Marcadia Palace
(levels 40 to 49), spending 23 seconds on each. CREATE GAME follows the current map option
and staging follows the room's map. Each repeats its own flight. A missing selection uses
the original image. The tour skips missing maps until the next visit. For a repeatable
view, see [OPENRAC_RAC3_BACKDROP](DEBUGGING.md#environment-variables-the-probes).

`rac3_front_draw()` calls `rac3_backdrop_draw(level)` after the game's scrolling image and
before the first panel, with the level of the map the open screen shows. The hook anchors
`openrac_frame_backdrop` at the lobby's list cursor. A frame with no request returns to
the program's normal world, including a match on the map the menu was showing.

The window reads a single successor on a worker. It keeps the current view until that
read succeeds, fades the scenery through black during the upload, then brings the next
view up under the panels. Only sky, terrain, ties and shrubs come from the map.
`bake-inputs/gameplay.bin` supplies its atmosphere. On maps with an ocean object a
static sheet at the exported waterline stands in for the water drawn during play.
The lobby retains its own 2D and skin cameras. No map program runs in the menu.

`host/mp_backdrop.c` stores five eye and aim pairs per map. A table of distances along
the eye spline gives a constant travel speed. `rac3_mp_backdrop_test` checks the paths,
the two tick rates, interrupted choices, missing data and long reads.

### LOADING

When the room starts its match, the game draws its own LOADING routine (`func_L39_0067A4E0`) while the
map is read. `mp_loading.c` replaces what it shows:

1. The game's sliding picture stays, with a third copy at the left, so it covers a wide window.
2. `rac3_front_draw_loading()` draws the screen `OPENRAC_FRONT_MAP_LOADS` over it. The map and the
   players are those of the room's last frame. The goal, the rules and the weapons come from the
   game's own record of the match (`rac3_front_fill_loading()`): first the rules the game itself
   lists, then the usual ones it leaves out.
3. By now the match's level stands where the lobby's was. The four shapes of the frame are kept from
   the lobby (`rac3_front_shapes_kept()`), and the pictures are the textures of the pack the game
   loads for this screen. The weapons' symbols are among them only here, so the made-up LOADING of
   the demo screens shows other pictures in their places.
4. It reads no input. The front end is closed again before the match draws its first frame.

Started without the menus (`rac3_front_loads()` returns 0), the game draws its own screen.

### The HUD in a match

A match does not use the menus' code: its HUD is the game's own, made of widgets, plus what the port
adds. Each part goes out to the sides of a picture wider than 4:3 (the player's "HUD: Edges").

| Part | Drawn by | Moved out by |
| --- | --- | --- |
| weapon, bars, timer, radar | the game's widgets | `hud.c`, around the draw of all of them |
| health, map | the game's widgets | nothing: `hud.c` holds them in the middle, whatever they touch |
| kill lines, who left | the game | `hud.c`, one by one |
| chat, who is talking, voice warnings | `mp_chat_hud.c` | itself |
| team shapes on the radar, pings | `mp_ping_hud.c` | itself |
| scoreboard, composer, Players | `mp_chat_hud.c` | nothing: they stand in the middle |

- Something new at a side of the picture adds `mp_hud_side(width)` to its place. It is 0 in a 4:3
  picture, with "HUD: Centre", and in a split-screen view that has only part of the width.
- `port/tools/game_checks/rac3/widgets.py` lists the game's widgets, with their places and anchors,
  from a memory dump (`OPENRAC_DUMP_RAM`). Start there when one stands in the wrong place.
- The maps share much of level 39's code. An address in it is found on a map through that routine's
  copy there. When a map runs the wrong copy, a widget takes a neighbour's values;
  `mp/copies.py` finds and corrects such pairs.

## 9. Trying a change

**The unit test**, seconds, no disc:

```sh
cd port
cmake --build --preset release --target mpui_front && ctest --preset release -R mpui_front
```

It draws every screen at both widths, empty and full, presses buttons in every order, and fails when
a text leaves the picture. Add a test when a screen sends a command that matters, as
`test_an_admins_act_has_a_reason` does.

**The demo**, no server and no second player. From the game's MULTIPLAYER menu, choose online play:

```sh
OPENRAC_RAC3_FRONT_DEMO=staging <the game>
```

The names are `online`, `servers`, `find`, `create`, `lobby`, `staging`, `results`, `friends`,
`clan`, `stats`, `settings` and `page`, the first page of the description `OPENRAC_RAC3_MP_UI` names.
Everything can be pressed; nothing reaches a server. `game_language = 2` in the settings
file starts in French, 3 in Spanish, 4 in German, 5 in Italian.

**Two players on one computer**, against a server of your own, about two minutes:

```sh
python3 port/tools/game_checks/rac3/online.py match \
    --server-jar openrac-server.jar --exe <the game> --data <its data> --out run
```

One hidden client hosts, the other joins, and it fails unless both are in the match. `serve` and
`play` run one client with presses of your choice: `play Nova "0:down,40:cross"` opens FIND GAME.
Each client's log and pictures are in `run/<name>/`. `--env NAME=VALUE` sets a debug variable for
both ([DEBUGGING.md](DEBUGGING.md)). `--help` says the rest.

**Signed in.** Friends, clans, records and staff roles need an account, which the launcher holds.
`play_signed` is the launcher's account code without its window. It goes in the game's place, and
makes a key and a name of its own in `SIGNED_HOME` on the first run:

```sh
cargo build --manifest-path launcher/Cargo.toml -p openrac-launcher-core --example play_signed
port/tools/game_checks/rac3/online.py play Clank "0:down,40:cross" --out run --data DATA \
  --exe launcher/target/debug/examples/play_signed --env SIGNED_GAME=GAME --env SIGNED_NAME=Clank \
  --env SIGNED_HOME=$PWD/run/clank --env SIGNED_HUB=PORT
```

`PORT` is the server's port plus 7. For staff roles, start the server with
`SERVER_OWNER_KEY=KEY ADMIN_ACTIONS=true` in the environment; `play_signed` prints the account's
public key in the first line of the run's log.

**Voice.** `OPENRAC_VOICE_TONE=1` sends a tone in place of the microphone. What the other player hears
goes to a file (16 bits, stereo, 48 kHz) with `SDL_AUDIO_DRIVER=disk` and
`SDL_AUDIO_DISK_OUTPUT_FILE=FILE`; `OPENRAC_AUDIO_DUMP` leaves voices out. After a second the encoder
takes a steady tone for background noise and sends only short bits of it: judge the first second. A
hidden window talks only in a run with `OPENRAC_KEYS`.

**The log.** `OPENRAC_RAC3_NET_LOG=1` prints what the menus did (`rac3: online: …`), and
`OPENRAC_RAC3_MP_SCREENS=1` the lobby's own screen under them. Look at the second first when the
menus do nothing: a command waits as long as the lobby has a popup open.

**Before a pull request**, look at the screen itself:

- at 4:3 and at 16:9;
- in German and in French;
- with nothing in its lists, and with more rows than fit;
- with the longest names, and one in another alphabet;
- with a pad, a keyboard and a mouse;
- with an error: the server gone, a full game, a wrong password.

Change `contract.h` only while no build of the game runs: the C and the C++ sides must be compiled
from the same one.

## 10. Another game

`port/mpui/front` knows no game. Another one, such as Deadlocked, needs:

1. an `openrac_front_host` (`openrac/mp_front.h`): its glyphs and kerning, its fonts' pages, its
   pictures, its menu shapes; then `openrac_front_install()`;
2. a call to `openrac_front_frame()` from its 2D pass, with the input;
3. code that fills `openrac_front_state`, and code that carries the commands out.

What a game does not have stays empty: a list with no rows shows its `empty` text, and `social` 0
turns friends and clans off. The colours and measures of `theme.h` are Up Your Arsenal's, and the
shape numbers in `chrome.cpp` are its disc's; both have to become the game's choice first.

## 11. Not done yet

- **The login and the profiles** are still the game's own screens.
- **A server's pages** have no pictures.
- **The menus' keys** cannot be changed by the player.
