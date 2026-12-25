# Team pings

In a team match, aim the centre of the camera at a surface. Tap **G** or **D-pad right**
for Go here. D-pad right works alone in plain play, and the game does not get the d-pad
then. With the weapon quick select open, while choosing where to respawn, in the pause
menu, on the start and end screens and in the lobby, hold **Select** with it
([Match overlays](MATCH_OVERLAYS.md#during-a-match)). On touch screens tap the gold
reticle near the top of player one's view. Hold and choose with the arrow keys, right
stick or a swipe, then release. A second ping within one world unit cancels your marker.
A miss sends nothing.

Change **Team ping** in Controls → Hotkeys in the game or launcher. Both read
`shortcut_team_ping` from `controls/global.ini`. In the game's Controls → Quick chat,
push to talk and pings, choose D-pad right, either second paddle or Misc 3.
The Multiplayer panel links back to Controls. Each remote player's **Mute pings**
switch is independent of mute chat and voice. A remote split pair gets a P1 and a P2
switch. A shared screen with players on different teams has no team ping controls.

## Drawing and safety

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

## Box1 screenshot checklist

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
