# Keyboard, mouse and gyro

Ratchet & Clank (PAL v2, PAL v1, NTSC-U, NTSC-J), Going Commando (NTSC-U,
NTSC-U v2, PAL) and Up Your Arsenal (PAL, NTSC-U) work with a keyboard and mouse
out of the box. It is built into the port and always on. (R&C PAL v1 and NTSC-J
are not tested on a disc yet.)

## Gamepad or keyboard

The game starts on the gamepad. It switches to the keyboard and mouse when you
use them, and back when you touch the pad.

- **To keyboard and mouse:** a game key, a mouse button, the wheel, or a real
  mouse move.
- **Back to the pad:** a button, a stick or trigger past half way, or a touch.
- **Never:** F1 to F12, Alt, system keys, a repeating key.

The switch only picks the icons and the menu cursor. In play both always work
at once: on desktop the cursor is locked in play on the pad too (when a mouse
is connected), so a mouse (or a gyro
that Steam Input or DS4Windows turns into a mouse) turns the camera while you
hold the pad. *Mouse with a gamepad* off gives the old way: the mouse camera
only on the keyboard and mouse. To stop the icons flipping when you mix them,
set *Button icons* to *Always keys* or *Always gamepad*.

## The mouse

- Raw input, no acceleration, on every system.
- The mouse turns the camera behind Ratchet directly, by an angle for each
  pixel, in both games. Up and down tilt stays where you leave it.
- First person works the same way in both games (GC: L1's view and the
  first-person mode). Frames between ticks show the game's camera, smoothed
  between ticks. *Low-latency mouse camera* makes them show the mouse's turn
  before the game reads it, carried on to when the frame is shown: about 25 ms
  less delay at 60 ticks a second. Turn it off if a fast turn looks uneven on your screen.
- In rac1's turrets (Batalia, Gaspar, Hoven) the mouse aims the turret
  directly, by the same angle for each pixel, within the turret's own range.
  The keys and a pad's left stick aim it as before.
- In Up Your Arsenal the mouse turns the camera behind Ratchet and the
  free-look camera (first person and lock-strafe) directly too. In
  multiplayer it turns the first local player's camera the same way, in all
  three camera modes.
- In UYA multiplayer keys 1 to 8 take the weapons in the order of the match's
  Quick Select ring (N60, Gravity Bomb, Rocket, Lava Gun, Blitz, Mine, Flux,
  Morph-o-Ray). The wheel steps round that ring to the next weapon you have.
  The keys use the game's own equip by weapon id, as the Horizon server's
  patch does, so no ring opens.
- In UYA's vehicles and turrets the mouse aims or looks directly too, in single
  player and in a match: the turret, the Hovership with its gunner, and the
  camera of the Turboslider's driver. That camera goes back behind the car when
  the mouse rests. Only single player's Hovership keeps the stick: it steers at
  the game's own speed and stops where the mouse points.
- Other cameras (scenes, GC's ship and vehicles) get the mouse as the right
  stick. A pad's right stick always wins.
- With the *Mirrored Levels* cheat on (GC and UYA), the mouse still turns the
  view the way it moves. The game flips the picture but not the camera's turn,
  so the mouse and the gyro turn the other way round there.

## Gyro

*Gyro aiming* reads the controller's gyro itself through SDL, not as a mouse.
So there is no screen edge, no mouse acceleration, and the sticks keep working.
It works with any controller SDL reads a gyro from: DualShock 4, DualSense,
Switch Pro, Joy-Con, Steam Controller and Steam Deck (when Steam does not take
it). On a phone or a handheld with no such controller it reads the device's own
gyro. It is off by default.

- **Always** or **Only while aiming** (R&C: first person, L1 or L2 held; GC:
  first person, or strafing, L2 or R2 held). Never in menus or the Quick Select.
- **Sensitivity** 1 turns the camera as far as the controller turned.
- **Turn by:** *Player space* works however you hold the controller. *Yaw*,
  *Roll*, or both, are the classic ways.
- **Gyro button:** hold to aim, hold to pause (to re-centre), or press to
  switch. It still presses its own button in the game.
- **Smoothing** hides hand shake on slow turns only. **Dead zone** cuts very
  slow turns. **Calibrate when still**: put the controller down for two
  seconds and it learns the drift.

The gyro only feeds the camera the same way the mouse does. Game logic does not
change. In GC the pad's right stick wins over the mouse and the gyro on the
follow camera.

## Default controls

| Action | Keys | PS2 button |
|---|---|---|
| Move, walk (hold) | W A S D, Left Alt | left stick |
| Jump | Space | Cross |
| Fire | Left click | Circle (Square in GC's ship) |
| Quick Select (hold, point with mouse) | Right click | Triangle |
| Wrench | F, middle click | Square |
| Crouch | Left Ctrl, C | R1 |
| Strafe (hold) | Left Shift | L2 (R&C: only with the lock-strafe mod) |
| Aim (hold; GC: or press, with *Aim toggles*) | none (Modern preset: right click) | L1: first person, the shots go where you look; GC: the edges darken |
| First person | V, back side button | L1 |
| R2 | R, front side button | R2 |
| Map, pause | Tab or M, Escape or P | Select, Start |
| Camera behind Ratchet | Q | none |
| Weapon 1 to 8, next, previous (on foot) | 1 to 8, wheel | none |
| GC: Last weapon (on foot) | none (Modern preset: X) | none: takes the item held before the one in hand |
| GC: Dodge (on foot) | none (Modern preset: Left Shift) | L2 with the stick and Cross: a flip the way you move, back when you stand still |

In menus: arrows, WASD or the wheel move; Page Up and Page Down change the page
(L2 and R2); Enter or left click confirm;
Escape, Backspace or right click go back; E is Circle. Space, Enter or Escape
skip scenes. A key held while the game changes screen is ignored until you let
it go.

**Typing:** while UYA's on-screen keyboard is up you type on your own. Letters
are letters there (E is not Circle), Backspace deletes, Enter is done, Escape
cancels, and the icons on it name those keys. A click presses the key under the
cursor.

**Clicking in menus:** the item under the cursor gets selected, a click
confirms it, and a click next to the items does nothing. This works for lists,
grids, vendors, the Quick Select ring, button icons with text ("Exit", "Yes")
and the map (drag to move, wheel to zoom). *Mouse in menus* turns it off.

In UYA's vehicles W and S are the gas and the reverse of the Turboslider, and
Space makes it slide. Space and Crouch take the Hovership up and down. Clank, and
Qwark without a gun, punch with Fire too.

In UYA's pause menu you can click list rows, *Yes* and *No*, the page keys at the
sides, and drag the sliders. On the weapons, gadgets, Quick Select and items
pages the picture under the cursor gets selected and a click takes it; a click on
the Quick Select ring picks the slot to fill. At a vendor a click brings an item
to the middle, a click on the middle one buys it, and the wheel steps through
them.

## Up Your Arsenal multiplayer

- **Crouch, strafe and first person.** In lock-strafe and first person mode the
  game puts crouch on R2 and first person on L2, so the keys press those there.
  You always strafe in these modes, so the Strafe key does nothing.
- **Weapons.** After the wrench, any weapon key or the wheel brings a weapon back.
  With two weapons the wheel swaps them.
- **Health.** The camera key (Q) shows your health (L3). A match has no camera
  reset.
- **Aiming.** The mouse is not pulled towards targets. A scope slows the mouse as
  it slows the stick.
- **Vehicles.** The mouse steers the Hovership, aims for its gunner and looks
  around from the Turboslider. The driver's guns fire where the car points. R
  changes seats.
- **Respawn map.** WASD or the mouse picks the place, a click respawns.
- **After a pause.** A movement key you still hold keeps working.

## Key icons

While you use the keyboard and mouse, the game's button icons show your keys
instead, drawn in the game's own style and sharp at 4K. Letters and digits
come from the game's own font (the one without a gradient), and so do the signs
it has (`- = + / \ ; , . '`); other signs, arrows and the mouse are drawn by the
port in the same style. Every icon is centred on its
key, and all key names (SPACE, SHIFT, ESC) are one size. On the pad the PS2
icons come back. Only the font picture changes. *Key icons on screen* turns it
off.

A texture pack changes them with its font picture and one picture of the other
glyphs ([TEXTURE_PACKS.md](TEXTURE_PACKS.md), "Key icons").

In UYA the shoulder keys are drawn over the game's own tabs. The round buttons
and the sticks are drawn into empty space of the same font picture, and their
glyphs point there. The larger font has no room left for the sticks: their keys
go over the game's own sticks, in the nearest colours those have. Glyph sizes
stay the same, so text keeps its layout. The gamepad puts every byte back.

Keys are bound by their place on the keyboard (`KeyW` is the key above `KeyS`
whatever it prints), and the game names them as your layout prints them: on an AZERTY
keyboard the movement keys show as ZQSD.

## Changing the controls

In the game (the port's menu, on the key under Escape: Controls, *Keyboard and
mouse* tab) or in the launcher (Mods, Built in). In Going Commando the pause menu
has them too (Options, *Keyboard and mouse*: the device, the mouse, the key
icons, a preset, an *Aim and combat* page, every key and a reset; choose an
action, then press its new key, Escape keeps the old one).
Gyro settings sit on the game's *Gamepad* tab and the launcher's *Gyro* tab. The
Controls tab opens on the device you used last. Changes apply at once. They are
saved as
`kbm_<key> = <value>` in `<data>/settings/<game>-<version>.ini`.

Presets set the keys at once: *Left-handed*, *Arrow keys*, and *Modern*: right click
aims, middle click holds the Quick Select, F swings the wrench, and in GC Left Shift dodges (the
strafe keeps no key: Ratchet strafes while you fire), X takes the last weapon.

| Setting | Default | What it does |
|---|---|---|
| Horizontal / vertical sensitivity | 1.0 | How far the camera turns |
| Invert vertical | off | Mouse up looks down |
| Camera tilt | Stays | *Levels out*: the tilt goes back when the mouse stops |
| Lock the cursor in play | on | Off: free cursor, no mouse camera |
| Mouse with a gamepad | on | The mouse turns the camera on the pad too |
| Low-latency mouse camera | off | Frames show the mouse's turn before the tick |
| Gyro aiming | Off | *Always* or *Only while aiming* |
| Gyro sensitivity | 2.0 | Camera turn for a turn of the controller |
| Gyro smoothing | 3 | Degrees a second below which turns are smoothed |
| Walk speed | 0.5 | Speed of the walk key |
| Ramp-up time (ms) | 60 | Time for the move keys to reach full speed |
| Quick Select dead zone | 30 | Pixels before the ring picks a slot |
| GC: Aim toggles | off | A press of Aim aims and another stops |
| GC: Aim sensitivity | 1.0 | The mouse's sensitivity while you aim, a share of its own |
| GC: Vignette while aiming | on | The screen's edges darken while you aim |
| GC: Strafe while firing | Off | *While firing*: Ratchet faces where the camera looks and strafes while you fire, and half a second after; *Always*: on foot all the time |
| Key icons on screen | on | Icons show your keys |
| Button icons | Last used | Or always keys, or always the gamepad |
| Mouse in menus | on | Point and click in menus |

## Code

| Where | What |
|---|---|
| `port/game/common/keyboard_mouse/kbm.hpp` | Shared logic with no game in it: binds, keys to stick, mouse camera (`turn_orbit`), Quick Select, pad report |
| `port/game/common/keyboard_mouse/core.hpp` | Shared glue: settings, binds per tick, menu keys, cursor, pad report, key icons |
| `port/game/common/keyboard_mouse/direct.hpp` | Shared by games whose mouse turns the cameras itself (GC, UYA): tick state, weapon keys, follow and first-person cameras |
| `port/game/common/keyboard_mouse/openrac-mod.json` | Settings and binds for all games (the launcher reads it too) |
| `port/platform/gyro.h` | The gyro filter: calibration, spaces, dead zone, smoothing (no SDL) |
| `port/platform/input.cpp` | Reads the gyro: player 1's gamepad, or the device's own |
| `port/game/<game>/keyboard_mouse/` | Only the game's own parts: where the game is, its menus, its camera, its addresses per version |
| `port/game/common/key_prompts.h` | Key icons: GC's fonts, and fonts with a glyph table (UYA, `paint_sheets`) |
| `port/game/rac3/keyboard_mouse/mp_weapons.hpp` | UYA multiplayer's weapon keys |
| `port/game/rac3/keyboard_mouse/key_icons.hpp` | UYA's fonts read from game memory, glyphs moved and put back |
| `port/game/rac3-pal/host/mouse_cameras.h` | UYA's camera hooks and addresses, in its host C (shared by PAL and NTSC-U) |

### Adding a game

1. Write `port/game/<game>/keyboard_mouse/keyboard_mouse.cpp` on top of
   `core.hpp`. If the mouse turns the game's cameras itself, use `direct.hpp`
   (as GC and UYA do).
2. Add addresses for **every** version of the game. CI checks this
   (`port/tools/versionmap/test_kbm_discs.py`).
3. Turn the follow camera with `kbm::turn_orbit`.
4. List it in `port/game/<game>/built_in_mods.cpp` and add a test.

The pad must not change: RAM must match with and without `--no-mods` on a pad
route.

## Tests

`ctest -R "keyboard_mouse|key_prompts|key_icons|active_device|gyro|mod_"` (`input_gyro` reads SDL virtual gamepads with a gyro).
