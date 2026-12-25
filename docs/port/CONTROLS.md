# The controls

What presses the game's pad: the files that say it, how they layer, the
names in them, which controller each player is, and the menu's Controls tab
that changes them. In Ratchet & Clank the keyboard and mouse are the
built-in Keyboard and mouse's ([KEYBOARD_MOUSE.md](KEYBOARD_MOUSE.md)), with
binds of their own on the launcher's Mods tab; elsewhere the keyboard keeps
the button bindings of `bind_*` (keys named in them) and the port's own
stick keys.

Code: [platform/bindings.h](../../port/platform/bindings.h) (the names, the
table the pad is pressed from, the tuning, what is held back when it
changes), [platform/controls_file.h](../../port/platform/controls_file.h)
(one file, line by line), [platform/players.h](../../port/platform/players.h)
(the controllers' ids, which is which player),
[game/common/controls_store.h](../../port/game/common/controls_store.h) (the
files on disk, read, written, watched),
[game/common/debug/menu_controls.cpp](../../port/game/common/debug/menu_controls.cpp)
(the Controls tab), [launcher/core/src/controls.rs](../../launcher/core/src/controls.rs)
(the launcher's side).

## 1. The files

| File | What it holds |
|---|---|
| `<data home>/openrac/controls/global.ini` | Every game's controls, the players |
| `<data home>/openrac/controls/<game>.ini` | One game's own controls, over every game's: `rac1.ini` serves both `rac1-pal` and `rac1-ntsc` |
| `<data home>/openrac/controls/devices.ini` | The controllers the port has seen, by id and name, for the launcher |
| `<data home>/openrac/controls/gamecontrollerdb.txt` | Optional: mappings, in SDL's own format, for controllers SDL does not know as gamepads; added to SDL's at start |

`<data home>` is the one the settings file is in ([SETTINGS.md](SETTINGS.md),
section 1); `--controls DIR` names another folder. A file is
`key = value` a line, `#` for a comment, as the settings file is; the last
line of a key counts. `format = 1` says which format wrote it: a file of a
newer format is read for what this build knows and never written, so going
back to an older build loses nothing.

The port writes a file when something changes in it (through a file beside
it, then a rename), and keeps every line it does not change, a comment or a
key it does not know included. It reads both files again within a second
when either changes on disk, so the launcher's changes apply while the game
runs.

## 2. Layers

Each player's controls are read from these layers, the later over the
earlier:

1. the port's defaults (the table below);
2. `global.ini`, its keys for every player;
3. `global.ini`, the player's own keys;
4. `<game>.ini`, its keys for every player;
5. `<game>.ini`, the player's own keys.

A player's own key is any `bind_*` or `pad_*` key with `p1.` or `p2.` in
front: `p2.bind_cross = PadNorth` makes North Cross for player 2 only, and
`p2.pad_right_invert_y = 1` turns over player 2's right stick. A player with
none of their own reads what every player reads. A game's change for every
player wins over the global file's change for one player, as the more
specific file always does.

A `bind_*` value replaces only the kinds it names: keys, or pad inputs. A
value with only pad inputs leaves the keys to the layer below, and the other
way about. So a game can change the controller's Cross and keep the
keyboard's, and an empty or misspelt value never leaves a control with
nothing. A `pad_*` setting replaces its own value. The players are the
global file's only.

Resetting:

- one control: its line in that file goes, and the layer below shows;
- a game: its file goes;
- every game: `global.ini` loses its `bind_*` and `pad_*` lines, the
  players' own included, and keeps the rest (which controller each player
  is);
- one player: that player's own lines (`p1.*` or `p2.*`) leave the file, and
  the player reads every player's controls again.

Bindings that older versions kept in
`settings/<id>.ini` (`bind_*` keys) move once into `<game>.ini` at the next
start, those the file does not already name, and leave the settings file.

## 3. Bindings

`bind_<control> = name, name, ...`, at most four keys and four pad inputs.

| Control | Key | Default keys | Default pad input |
|---|---|---|---|
| Cross | `bind_cross` | `Space` | `PadSouth` |
| Circle | `bind_circle` | `KeyE` | `PadEast` |
| Square | `bind_square` | `KeyF` | `PadWest` |
| Triangle | `bind_triangle` | `KeyR` | `PadNorth` |
| L1, R1 | `bind_l1`, `bind_r1` | `ShiftLeft`, `KeyQ` | `PadLeftShoulder`, `PadRightShoulder` |
| L2, R2 | `bind_l2`, `bind_r2` | `Digit1`, `Digit3` | `PadLeftTrigger`, `PadRightTrigger` |
| L3, R3 | `bind_l3`, `bind_r3` | `KeyC`, `KeyV` | `PadLeftStick`, `PadRightStick` |
| Start | `bind_start` | `Enter` (and Escape, always) | `PadStart` |
| Select | `bind_select` | `Backspace` | `PadBack` |
| D-pad | `bind_up`, `bind_down`, `bind_left`, `bind_right` | the arrow keys | `PadDpadUp` ... |
| Left stick | `bind_lstick_up`, `_down`, `_left`, `_right` | (W A S D, the port's own) | `PadLeftStickUp` ... |
| Right stick | `bind_rstick_up`, `_down`, `_left`, `_right` | (I J K L, the port's own) | `PadRightStickUp` ... |

Names:

- **Keys**: as the SDK and the launcher name them
  ([keys.h](../../sdk/include/openrac/keys.h)): `KeyW` is the key left of E
  on any layout, `Space`, `ShiftLeft`. Keys press buttons only; the sticks'
  keys are the port's own until keyboard remapping comes.
- **Pad inputs**, by position as SDL names them, so the bottom face button
  is `PadSouth` on any controller: `PadSouth`, `PadEast`, `PadWest`,
  `PadNorth`, `PadBack`, `PadGuide`, `PadStart`, `PadLeftStick`,
  `PadRightStick` (the clicks), `PadLeftShoulder`, `PadRightShoulder`,
  `PadDpadUp/Down/Left/Right`, `PadMisc1` to `PadMisc6` (a DualSense's mic,
  an Xbox pad's Share), `PadLeftPaddle1/2`, `PadRightPaddle1/2`,
  `PadTouchpad`, `PadLeftTrigger`, `PadRightTrigger`, and each stick's four
  directions, `PadLeftStickUp` ... `PadRightStickRight`.
- **Chords**: two pad inputs joined by `+` press only together
  (`PadLeftShoulder+PadSouth`). While a chord is held its second input does
  not also press what it presses alone; the first one does.
- `none` binds nothing, of either kind; `PadNone` binds no pad input and
  leaves the keys named beside it (`Space,PadNone`).

While a game's own text entry is up (Up Your Arsenal's on-screen keyboard
for a profile's name or a chat line), the keyboard types into it instead:
its keys press no buttons, Backspace deletes, Return finishes and Escape
cancels. A controller still moves the on-screen keyboard as before.

A trigger or a stick's direction on a button presses it past the trigger's
press point (below) or half way, with its pressure. A button on a stick's
direction pushes the stick fully that way; two opposite directions cancel.
Two controls may share a pad input: both press. The Controls tab marks them.

## 4. Controller settings

| Key | Values (default first) | What it does |
|---|---|---|
| `pad_left_deadzone`, `pad_right_deadzone` | `0`, up to `50` (percent) | A push shorter than this is none; the rest of the travel is stretched over the whole. The game has its own dead zone (`d >= 0x30`), so the port adds none by default |
| `pad_left_outer`, `pad_right_outer` | `100`, down to `50` | A push this long is a full one |
| `pad_left_sensitivity`, `pad_right_sensitivity` | `100`, `25` to `300` | A push is this much as long, held within the stick's square. Above 100%, a full right stick push also turns the camera faster (rac1, rac2) |
| `pad_left_invert_x`, `_invert_y`, `pad_right_invert_x`, `_invert_y` | `0`, `1` | The axis turned over |
| `pad_trigger_threshold` | about `13`, `1` to `100` (percent) | How far a trigger goes before it holds its button |
| `pad_face_buttons` | `position`, `labels` | `labels`: a pad marked Nintendo's way (A on the right) is read by its marks, so the button marked A is `PadSouth` |
| `pad_background` | `0` (default), `1` | `1`: the controllers count while another window has the keyboard (the game alt-tabbed or minimised) |
| `pad_rumble` | `100`, `0` (off) to `200` (percent) | Vibration strength |
| `pad_rumble_style` | `enhanced`, `classic` | `enhanced`: tuned for modern controllers (below); `classic`: the game's raw values |
| `pad_rumble_triggers` | `0`, `1` | `1`: also vibrate the triggers (Xbox One and later) |
| `pad_rumble_phone` | `1`, `0` | With touch controls (Android), vibrate the phone |

Vibration comes from the game itself. Going Commando and Deadlocked set the
DualShock 2 motors through their pad library, and the port passes the
values on. Ratchet & Clank never uses its motors, so it does not vibrate,
just like on the PS2. `enhanced` ([rumble.h](../../port/platform/rumble.h))
adds a short spin-up and fade to each motor and a stronger start for very
short pulses. If the game stops sending, the pad stops within 0.25 s.

The settings apply to the controller's own stick before anything reads it,
so a stick bound to another stick or to a button is tuned the same way. The
squaring that makes a round stick reach the DualShock 2's corners
([pad.h](../../port/platform/pad.h)) comes after them.

The game's dead zone is per axis (a cross on the stick), so on a diagonal
each axis loses 0x30 of only 0.71 of the push, and Ratchet crawls where a
straight push of the same length runs. He has two speeds: he runs once the
stick's length as the game reads it reaches 0.819 (`hero_speed_steps[0]`,
an axis pushed about 86% of the way), and below that walks at about a sixth
of the speed (0.9 against 5.7 units a second). Last of all, the port pushes each axis
out past that dead zone (`stick_pair_bytes`), so the game reads a diagonal in
its own direction and as long as a straight push. Straight pushes and the
corners give the same bytes as before.

A button pressed and let go between two of the game's reads of the pad (a
quick tap while the frames are slow) still reads as held once
(`platform/input.cpp`, `tapped`); one the game never asked about (a pause,
the menu) is dropped after a few reads.

## 5. Players

```text
player1 = auto, keyboard-fallback
player2 = auto
```

Each player names what it reads from: `auto` (the first controller no one
else has), a controller's id, `keyboard` (the keyboard, always),
`keyboard-fallback` (the keyboard while the player has no controller), or
`none`. The on-screen pad is always player 1's. A player's named controllers
come first, whichever order they connected in, and come back to that player
when they reconnect; `auto` after them is a fallback.

The defaults: the first controller is player 1 and the second player 2, and
the keyboard is player 1's only while no controller is. Plugging a controller
in takes the keyboard off the game and pulling it out gives it back; a key
held as that happens waits to be let go. Before this, the keyboard and the
first controller were player 1 together: `player1 = auto, keyboard` keeps
that. The port's own keys (F1 to F13, Alt) and the mods' keyboard are not
players' and always work.

A controller's id is SDL's GUID for its model, with its serial number where
SDL has one (`<guid>-<serial>`); two of one model without serials are told
apart by the order they connected in (`<guid>#2`). SDL's instance numbers,
new each time, are never kept.

While one person plays, another controller pressed after player 1's has been
left alone for two seconds becomes player 1's.

### Two players on one screen

A game with split screen says when a second player is in play
(`openrac_game_local_players`). From then until they leave, each player keeps
what they play with:

- Nobody's controller changes hands, however long it is left alone.
- A controller that disconnects comes back to the player who had it. The other
  player keeps theirs. A new controller goes to the player who has none.
- If player 1 plays on the only controller, the keyboard is player 2's, with the keys of section 3;
  the mouse is not used. It stays theirs until a second controller is
  connected and pressed, which is then player 2's.
- If player 1 plays on the keyboard and mouse when the second player joins,
  they keep them, and the only controller is player 2's.
- With no controller, the keyboard and mouse are player 1's. The first
  controller connected is then player 2's.
- On a phone or tablet with one controller and no keyboard, the first touch on
  the on-screen pad makes player 1 the one on the screen, and the controller
  player 2's.
- A device that says it is a controller but is never pressed (some docks and
  keyboards) gives its place to one that is.

The keyboard and the touch screen are shared out this way with the default
settings above. Any other `player1` or `player2` line is followed as written:
`player1 = keyboard` and `player2 = auto` give player 1 the keyboard and mouse
and player 2 the controller.

Two controllers of one model that have no serial number and are both gone at
once cannot always be told apart when they come back: Windows names the place
most are connected at, and elsewhere the first one back is player 1's.

## 6. The Controls tab

The menu's Controls tab (on a desktop; F13 opens the menu there) and, on a touch
screen, the drawer's Controller settings panel change them, with a controller, the
keyboard or a pointer. It changes the running game's file or the global one,
for every player or for player 1 or 2 alone ("For"; a player chosen, "Player
N as every player" takes their own controls away):

- **Buttons**: each control and what presses it on a controller, a dot when
  the file changed here sets it, and an input another control has too in
  amber. Picking one opens its rows: Replace, Add a button, Add a 2-button
  combo, Remove, Reset to default. A change waits under the row for a press
  on any controller. Until then the game and the menu ignore the controllers
  and the keyboard (they come back once every button is let go); Esc, Cancel
  or six seconds without a press give it up. A press another control has
  alone is offered to be taken from it.
- **Left stick, Right stick**: section 4's settings, with the stick drawn as
  the controller gives it and as the game will read it.
- **Triggers and buttons**: the press point, the face buttons' labels and
  (on a desktop) whether the controllers play in the background.
- **Players**: the controllers connected, each lit while a button is pressed
  on it, and each player's controller and keyboard.
- **Touch controls** (touch screens): the on-screen buttons' size, the
  camera's speed, and editing where the buttons sit.
- **Reset**: this game's controls back to every game's, or every game's to
  the defaults (pressed twice).
- **Hotkeys** (desktop, a sub tab of its own after Gamepad and Keyboard and
  mouse): the key and the controller button that open the menu, and the
  port's own keys (section 8). They are not game actions, so the other sub
  tabs hold only the game's controls.

## 7. What it cannot do

- The game never sees pressure: the port's pad report
  ([lib/pad.c](../../port/game/common/lib/pad.c)) rebuilds it from the
  buttons. A trigger's travel presses a button past the press point; its
  depth goes no further (section 9).
- Keyboard keys on the sticks, chords of keys, the mouse: later, with
  keyboard remapping. The `keyboard-mouse` mod does them now.
- A controller SDL does not know as a gamepad, and that no mapping in
  `gamecontrollerdb.txt` (section 1) names, is not read. SDL's own list
  covers most.
- The menu key (F13) does what it does whatever is bound.
- The defaults are the same DualShock 2 layout for every game.

The launcher has the commands a controls page will use (`controls_view`, for
every player or one, `controls_set`, `controls_reset`, `controls_reset_player`,
`controls_reset_players`, `controls_export`, `controls_import`,
`controls_copy`) and no page yet.

## 8. Shortcuts

The port's own keys, in `global.ini` for every game, as `shortcut_<id> = keys`:
keys by comma, each with `Ctrl+`, `Shift+` or `Alt+` before it when held
(`shortcut_full_screen = F11,Alt+Enter`). Empty binds none; a shortcut the file
does not name has its default. The menu's Controls tab (Hotkeys) and the
launcher's Settings, Controls change them.

| Shortcut | Key | Default |
|---|---|---|
| Screenshot | `shortcut_screenshot` | `F12` |
| Full screen | `shortcut_full_screen` | `F11,Alt+Enter` |
| Volume down | `shortcut_volume_down` | `F9` |
| Volume up | `shortcut_volume_up` | `F10` |
| Frame counter (during an online match F2 opens the Players roster instead) | `shortcut_frame_counter` | `F2` |
| Enhanced graphics | `shortcut_enhanced_graphics` | `F4` |
| Show or hide the texture pack | `shortcut_texture_pack` | `Ctrl+F2` |
| Photo mode ([PHOTO_MODE.md](PHOTO_MODE.md)) | `shortcut_photo_mode` | `Ctrl+F12` |
| Stats panel (Developer) | `shortcut_stats_panel` | `F3` |
| Record diagnostics (Developer) | `shortcut_record_diagnostics` | `Ctrl+F3` |
| Pause and resume (Developer) | `shortcut_pause` | `F5` |
| Step one tick (Developer) | `shortcut_step_tick` | `F6` |
| Slower (Developer) | `shortcut_slower` | `F7` |
| Faster (Developer) | `shortcut_faster` | `F8` |
| Level select (Developer) | `shortcut_level_select` | `F1` |

Resetting every game's controls leaves the shortcuts as they are; Hotkeys back
to the defaults removes their lines.

## 9. What the games ask of a controller

- **Pressure.** Ratchet & Clank reads the DualShock 2's button pressure in one place only: the
  swimming turn rate, from Cross and Square (`games/rac1/decomp/src/game/system/pad.c`). The port's pad
  says it has pressure and sends 0 or 1. With a digital pad the game uses a time ramp instead.
  A DualSense has no pressure on its face buttons, and the game never reads trigger travel.
- **Rumble.** Ratchet & Clank has none, on the console too (the motor call is not linked).
  Going Commando, Up Your Arsenal and Deadlocked rumble, and the port plays it through
  `openrac_game_set_motors` and `platform::Input::play_rumble` (`pad_rumble`,
  `pad_rumble_style`). A mod can add its own (`set_motors`).
- **Steam Input** hides a DualSense behind an emulated Xbox pad. Turn it off for OpenRAC to get the
  pad's own features.
- **Steam Controller** works without Steam: SDL's HIDAPI driver reads it
  (`SDL_JOYSTICK_HIDAPI_STEAM=1` on desktop, `=0` turns it off; off on Android).
- **Linux** needs udev rules for hidraw to read a DualSense or a Steam Controller (Valve's
  `steam-devices` package has them).
- **Adaptive triggers** are not in SDL's gamepad API (only the raw `SDL_SendGamepadEffect`).
  Resistance over the range the game reads stops the trigger's travel, so never put it there.
