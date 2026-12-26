# The frame recorder and the shared 2D layer

How a game's host C hands the window a frame without the console's display list, and how the
three games' interfaces (HUD, text, menus, fades) share one native 2D layer. Part of the
no-emulation plan: nothing here models the GS, GIF, VIF or DMA, and no record carries a GS
register word.

## 1. Why

The port once wrote markers into the game's own VIF1 DMA list, walked that list tag by tag, and ran
a GS register interpreter over it. The recorder replaces that with an **ordered list of native
commands** that host C appends to. The order of the calls is the draw order. The interpreter and the
markers are gone; what the walk of the list is still for is in section 4.

## 2. Shape

```
game C (matched or translated)          host C (per game)                 window (shared)
──────────────────────────────          ─────────────────                 ───────────────
DrawFrame passes ─────────────────────► openrac_frame_world(layers)  ───► FrameRecording: [World,
MobyProc ─────────────────────────────► openrac_frame_world_mobys()        WorldMobys, Mobys,
wrapped 2D routines ──► ui core (§6) ─► openrac_frame_ui_item(item)        UiItem, UiQuad,
wrapped strip routines ───────────────► openrac_frame_strip(strip)         Strip, Fill, ...]
                                                                                │
                                                                    placed by anchor (§4)
                                                                                │
                                                                                ▼
                                                      UiPainter ► DirectDraws ► DirectRenderer (§5)
```

- **Command list** (`polaris/core/frame/frame_record.h`, CPU only, unit tested): `FrameCommand`s in
  call order, the records they carry (`UiItem`, `UiQuad`, images), and the anchor of each (§4).
- **C API** (`game/common/include/openrac/frame.h`, included by `game_host.h`): `openrac_frame_*`.
- **Back end** (`polaris/features/direct`): `UiPainter` turns the commands into draws on the CPU, each with
  a native `DrawState`; `DirectRenderer` draws them.

## 3. The C API

`openrac/frame.h`. Every call is cheap, returns at once, and is a no-op without a window (the
headless program keeps no recording). Coordinates of 2D commands are the game's 2D screen pixels
(`screen_width` x `screen_height` as the game draws its 2D: 512 x 448 PAL), top left origin, floats;
the window scales them to the target's pixels.

| Call | Records |
|---|---|
| `openrac_frame_begin()` | starts a new recording (optional: the window also closes one at each tick it captures) |
| `openrac_frame_anchor(gaddr list_cursor)` | the game's display-list write pointer the next commands belong at (§4); 0 for none |
| `openrac_frame_anchor_at(gaddr cursor_word)` | reads a readable game word holding that pointer; normalizes RAM aliases, accepts active expanded RAM, and leaves invalid/null/unaligned pointers unreachable rather than unanchored |
| `openrac_frame_world(layers)` | the world (sky, terrain, ties, shrubs: `OPENRAC_DRAW_*`) is drawn here; the 2D before it goes under the world |
| `openrac_frame_backdrop(first, last, selected, seconds)` | At the menu's list cursor, request scenery behind the next panels. A negative selection tours the inclusive range. Nonnegative seconds freeze a selected flight. An unavailable map leaves the menu's own picture in place. See [Live map backdrop](MULTIPLAYER_UI.md#live-map-backdrop-in-up-your-arsenal). |
| `openrac_frame_world_mobys()` | the world's moby pass starts here; effect strips sent before it are drawn before the mobys |
| `openrac_frame_world_hidden(mobys, count)` | the mobys the world's moby pass finds hidden (MobyProc's mode bits): left out of the frame's world though the game shows them again before the frame ends (Up Your Arsenal's Aquatos hides the Hacker Skidd holds around that pass alone); a moby also drawn with `_mobys` is still drawn |
| `openrac_frame_mobys(list, count)` | a moby list drawn with a camera of its own, into the current target (a panel, or the screen over a menu's world); nonzero when the window draws it |
| `openrac_frame_ui_item(const openrac_game_ui_item*)` | a quad of the 2D layer from the game's data alone (`openrac/ui_item.h`): corners, texels of an image named by game addresses, a colour per corner, flags, clip. No GS state |
| `openrac_frame_ui_quad(const openrac_game_ui_rect*)` | a quad of the 2D layer with the whole state the game draws it in (`common/lib/ui_state.h`), its texture named by the place `openrac_frame_texture` put it |
| `openrac_frame_fill(rect, rgba, blend)` | a flat rectangle (fades, letterbox bars, darkening); `rect` NULL for the whole target, which on a wide picture is the whole window |
| `openrac_frame_fill_depth(rect, rgba, blend, depth, depth_bits, depth_test, writes)` | a flat rectangle as `_fill` with a depth of its own, for a cover whose depth later drawing tests: `depth` in the units of a `depth_bits`-bit buffer (16, 24 or 32, bigger nearer), tested by `OPENRAC_DEPTH_ALWAYS` / `_GEQUAL` / `_GREATER` against the target's depth; where it passes, the `OPENRAC_WRITE_*` colour channels and, with `OPENRAC_WRITE_DEPTH`, the depth are written. Into the current target, cut to the current scissor. 1 drawn; 0 (no window, a value out of range): the caller draws the game's way |
| `openrac_frame_clear(rgba, what)` | clears the target's colour and/or depth (`OPENRAC_CLEAR_COLOUR`, `_DEPTH`). The window clears the frame itself before the world, so on the screen a colour clear is drawn only over a kept last picture; in a panel it always is |
| `openrac_frame_picture(id, rect, rgba, blend)` | draws a picture the port holds (a snapshot, or one set with `_picture_set`) over `rect`; `rect` NULL: the whole picture area, and with `OPENRAC_PICTURE_WHOLE` in `blend`'s high bits the whole target (a backdrop's sides on a wide window) |
| `openrac_frame_picture_image(const openrac_game_ui_image*, rect, rgba, blend)` | a full-screen or large picture straight from the game's own data (menu backgrounds, loading pictures, the multiplayer menus' city pictures): decoded once per content into a normal texture, no GS image transfer |
| `openrac_frame_picture_set(id, const uint8_t* rgba, w, h)` | gives the port picture `id` RGBA pixels the host decoded itself (a movie frame, a picture host C assembled from tiles); the window keeps it until set again |
| `openrac_frame_snapshot(id)` | keeps the frame drawn so far as picture `id` (pause tiles, Holostar's frame-textured sprite) |
| `openrac_frame_zoom(part, rgba)` | the target drawn over itself by its own alpha: a part of it spread over the whole, tinted (Up Your Arsenal's screen warps, whose mask is a quad with `OPENRAC_UI_MASK`) |
| `openrac_frame_target_begin(id, w, h)` / `_end()` | draws into the off-screen panel `id` (a port id, never a GS block) until `_end` |
| `openrac_frame_scissor(rect)` | cuts what follows to `rect` (NULL: the whole target) |
| `openrac_frame_screen_effect(const openrac_screen_effect*)` | a native post pass over the target as drawn so far, with the game's values: `OPENRAC_SCREEN_GLOW` (the pixels whose alpha passes the threshold, tinted, blurred at a half, a quarter and an eighth of the target, added back) or `OPENRAC_SCREEN_SOFTEN` (the frame blurred and mixed back, by distance when it has a depth); [SCREEN_EFFECTS.md](SCREEN_EFFECTS.md) |
| `openrac_frame_snapshot_world(id)` | keeps the last frame the window drew with its world in (the world alone, before its 2D) as picture `id`, following the world while one is drawn under a menu: the frame a menu read back as it opened |
| `openrac_frame_water_surface(surface)` | the effect strips that follow draw the game's water surface `surface`, for the enhanced water; 0 ends it |
| `openrac_frame_water_motion(const openrac_frame_water_motion_desc*)` | how that surface's textures move |
| `openrac_frame_screen(width, height)` | the game's 2D screen the coordinates of the commands that follow are in (512 x 448 until set; kept across recordings): a game whose 2D is drawn on another size says so, and its rectangles, scissors and views are taken as they are |
| `openrac_frame_view_begin(view, const openrac_frame_viewport* rect)` / `_view_end()` | split screen: the world recorded between them is local player view `view`'s (0 to `OPENRAC_FRAME_VIEWS` - 1), drawn into `rect` with the camera the game holds when that view's `openrac_frame_world` is recorded (see §3.1) |
| `openrac_frame_end()` | closes the recording (optional) |

Blend modes are a fixed native set: `OPENRAC_BLEND_OPAQUE`, `_MIX` (source over, by source alpha),
`_ADD` (source times its alpha added), `_SUBTRACT` (taken away), `_MULTIPLY` (the destination
darkened by the source's alpha). Colours are 0xAABBGGRR with 0x80 full (the games' units).

### 3.1 Split screen

A game with local split screen draws each player's view of the world into a part of its screen with
that player's camera, then its 2D over the whole screen. Its host C brackets each view's world with
`openrac_frame_view_begin(view, rect)` and `openrac_frame_view_end()`; the recording keeps each view
(`FrameRecording::views`: the view, its rectangle and the game's screen, and the camera the game held
when the view's `World` was recorded, read through the game's profile as the tick's camera is). The
window (`frontend/split_views.cpp`) draws each recorded view's world alone (no 2D) with its camera
into a picture of the view's size, the vertical field of view the game's and the horizontal one
opened to the view's shape, and keeps it. Each frame every kept view's picture goes onto the frame at
its rectangle in place of the one world: where the 2D path reaches that view's `World` command
(`FrameInput::view_pictures`), over what the game drew in the view before its world (its viewport's
clear) and under what it draws after (its HUD); a kept view whose `World` the path does not reach,
before anything that reads the world drawn and under the 2D (which still draws over the whole
screen, the lines between the views included). So a game that
draws one view a frame, alternating, keeps the others on screen as the console's frame buffer did,
and one that draws every view in a frame refreshes them all. A recording with no view is a
full-screen frame: the kept views are forgotten. Temporal reconstruction and the mods' heat haze,
which follow one camera's history, are off while views are drawn. rac3's maps 50 to 53 (NTSC-U's 54
and 55 too) do this from their view layout (`host/mp_maps.c`).

rac3's maps send each player's view in a display list of its own with no vertical blank between
them, then the last list (the other player's view, both HUDs, the black corners, the divider), then
wait for the blank. A send with no blank since the last one ends a tick (`openrac_game_dma_send`),
so they say each frame that their picture spans its sends (`openrac_game_picture_spans_sends`,
`openrac/picture.h`): no blank runs at those sends (one each held split screen at half the game's
speed), and the window captures once, at the blank the game waits for, walking every list of the
picture in the order sent
(`program/picture_lists.h`, section 4) and closing one recording with every view. By that blank the
buffers of the earlier lists are cleared or built over (`openrac_ui_state_list`), so the window
copies each list as the next one is sent (`frontend::keep_sent_list`). The game swaps its
two list buffers before each view, and a swap normally starts a new recording
(`openrac_frame_list_begin`), which would leave only the last view in the picture: from the first
view until the whole screen is laid out again, rac3's maps start none, and the picture's one
recording is given the buffer its last list is built in (`rac3_map_views_begin`,
`host/frame_list_owner.h`). In a picture wider than 4:3, two players' views are given wider
rectangles, each grown by the same width on both sides, so that the crosshair the game's 2D draws
stays over the middle of its world; the panels beside the views go out to the picture's edges with
them (`widen_view`, `rac3_ui2d_split_panels`). Each view still
draws the mobys the game's MobyProc draws from that view's camera: the game's state at each view's
world call is kept until the capture (`State::view_states`), and a moby goes in the views whose own
camera's distance test it passes, at the strongest of their fades (`Kept::live_views`,
`frontend/view_mobys.h`). Tested from the first view's camera alone, the second player's view lost
every moby beyond the first player's draw distance, the second player among them.

The worlds a tick draws are those of the recording closed last (`FrameRecorder::latest`, through
`world_views`), not of the one its 2D path matched: a game whose sends end ticks can walk a list a
send behind, built with the recording before. A tick with nothing recorded keeps the latest
recording's views.

Each view keeps its own layer mask: its `World` calls' and the layers the game says it draws
(`openrac_game_draw`) while the view is open, so a game whose only `World` call is at its terrain
(rac3's) still gets its sky, ties, shrubs and mobys in each view. Layout calls without a world draw
do not replace a picture. Alternating views retain their pictures only while their screen-relative rectangles remain
compatible: a resized player rectangle or an overlap with another player's old rectangle forgets the
old layout before any new view is drawn. Non-finite and inverted view rectangles are rejected.

### 3.2 Submitted views and isolated post effects

Every command captures its owner as an index in that recording's `views`, or no owner. Ownership
does not depend on finding a `ViewBegin` tag in the submitted chain. After anchor
placement, `resolve_views` rebuilds each view's layers from reachable `World` commands only. A cut
list refreshes no unreachable view. A fully cut split-world recording retains the split compositor
and old pictures rather than drawing a speculative new full-screen world.

Terminal native `ScreenEffect` commands outside explicit panels are scheduled on their owning
view's framebuffer, in order, before its picture is composited. Payloads and camera values belong
to the immutable tick. The main 2D executor keeps those commands for diagnostics but does not run
them a second time. Explicit-panel and unscoped effects retain their original ordered execution.

The supported path is deliberately narrow: a submitted world, then its native world post effects,
then whole-screen native 2D. An orphan effect, native 2D before a view effect, later world drawing,
or composite bloom/grading reports a render-worker
error before unsafe effect execution. These are open integration blockers, not omitted effects or
claims of multiplayer pixel parity. View snapshots, per-view moby/effect geometry and arbitrary
interleaved colour streams still need their own ownership and runtime proof.

`openrac_frame_strip(const openrac_frame_strip_desc*)` (vertices, ST, RGBA, a native
`openrac_material`, the image as the game keeps it, the fog line) records `FrameOp::Strip`: the
world effect strip with its whole state, taking nothing from the list around it. The record owns
copies of the vertices and the image (`FrameRecording::strips`, `strip_vertices`, `images`). The
window places it by its anchor in the walked list (`frontend/display_list.cpp`) and appends an
`EffectStrip`; `OPENRAC_STRIP_LIQUID` draws it with the world's liquids before the shrubs and the
mobys. `EffectRenderer` draws it with the same state as a world quad
(`OPENRAC_MATERIAL_MIPMAP` asks for a mip chain made from the image). 0 is returned (the caller draws
the game's way) without a window, or for a count, material or image out of range.

A frame may also come in commands alone, with no anchor and no list (Size Matters, whose profile says
`world_in_commands`): its strips are taken in the order of their calls, and one recorded between
`openrac_frame_view_begin` and `openrac_frame_view_end` is drawn in that view only.
`OPENRAC_STRIP_FOG_INVERSE` is fog by an offset and a slope over the depth, worked out at every pixel.
`OPENRAC_STRIP_ALPHA_TEST` applies a textured strip's alpha test; without it every pixel is drawn, as the
strips of the other games are.

Every strip of the first three games is recorded where the game draws it. Each game has one or two routines that
send a strip; `rac1/host/strips.c`, `rac2/host/strips.c` and `rac3-pal/host/render.c` wrap them. What a
strip is drawn with (texture, blend, tests, fog, view) is followed where the game sets it
(`common/lib/strip_state.h`). `OPENRAC_STRIP_CHAIN_DEPTH` leaves the depth write to the window's
placement: only a strip before the mobys writes it.

### 3.3 Off-screen panels

`openrac_frame_target_begin(id, w, h)` and `_end()` bracket a panel: every command between them
draws into a native render target of that `id` (a port id from `0x10000`, never a GS block), not the
screen. Coordinates are the panel's pixels, top left. The panel's storage is a square of
`kOffscreenPixels` (512) with the `w` x `h` area at its top left, kept across frames; the renderer's
own scale applies.

The panel is shown by sampling it. `_begin` also takes the place in the game's texture memory the
panel is sampled at; a 2D quad (`UiPainter`) or a world effect quad (`publish_offscreen`) that names
that place gets the panel. A picture of a panel by id (`openrac_frame_picture`) is not wired; no
game needs it
yet. Each game opens a panel where its routine points the draw environment at the area and closes it
where the draw buffer is put back, at the list cursor of each (`openrac_frame_anchor_at`): rac1's
`render_panel.c` (`setup_render_target` `func_001FB608`, `PutDrawBufferLarge` `func_001FB498`: the
vendor's monitors, their background `func_001FB908` and Z clear included, and the pause menu's
tiles), rac2's `render_panel.c` (`gfx_build_screen_sprite_packet` `func_00285030`, which
`gfx_setup_screen_copy_draw_state` `func_00280510` (the pause menu's panels whose flag bit 1 is clear and whose
draw is one of four menu routines) and `gfx_setup_offscreen_target` `func_0027B9C0` (a cutscene's object
preview, 256 x 256) both run; hidden runs of the Ship Shack, the seven pause pages and space flight
never reached them (SCREEN_EFFECTS.md, section 5.1); Oozla's arrival scene shows the object preview;
`gfx_append_draw_list_header` `func_00284EA8`), and rac3's `render_panel.c` (the same three routines,
`func_00392820`, `func_00392C48` and `func_00392698`, for a cutscene's monitor). rac2 and rac3 share
`common/lib/render_panel.c`. The game's own C runs unchanged. Without a
window nothing is recorded.

## 4. Anchors: where a command goes

The window walks the game's own display list once a tick (`frontend/display_list.cpp`) only to put
the recorded commands in the order the console would draw them. It reads no packet. Each command
carries an **anchor**: the value of the game's own list write pointer when the command was recorded
(`openrac_frame_anchor`). Nothing is written into the game's memory for it.

When the window walks the chain the game sent, it notes every
DMA tag's address and where its data lands in the 2D stream. A picture that spans sends (3.1) is
walked as one chain: its earlier lists, then its last, into one stream and one tag list. A
recording **matches** the chain if
any of its anchors is the address of a tag of that chain; the most recent non-empty recording that
matches is used (a list drawn a tick late, or sent again by a fade, finds the recording that was
made while it was built). Each
command is then **spliced** before the first tag (searching forward from the previous command's)
whose address equals its anchor. A command whose anchor is found nowhere is dropped: the list
never reached that place (a list sent again and cut short, as the loading screen's while it reads the
disc), just as a marker written there would not have been in it. A command with no anchor goes where
the one before it went, including being dropped. A later reachable anchor can resume the recording.
The splice is an offset into the window's own 2D stream, kept beside it (`FrameSplice`), never bytes
in it.

Tag addresses are compared in the direct RAM view. Search order is chain walk order, not address
order: texture paging can allocate uploads after draw data and splice them before it. Several
native commands can share one unchanged cursor, including the eventual terminating tag. An anchor
found only before the preceding successful placement still drops its command. Diagnostics count
actual placement drops and name the first eight commands, their anchors and the selected recording
when reporting a partial match; they do not draw the dropped commands.

At the places found, `World` gives the split before the world, `WorldMobys` closes the early strips,
`Mobys` notes a texture's mobys with the width of the panel being drawn, and
`EffectParent`, `WaterSurface` and `WaterMotion` hold for the strips after them.

A recording with no anchors, or a frame with no chain at all, is drawn in call order alone.

## 5. The back end

`DrawState` (`polaris/features/direct/draw_state.h`) is the GPU state of one batched draw, in native values:

- `Blend`: off, or colour = (ks·w + ms)·Cs + (kd·w + md)·Cd with k in {-1, 0, 1}, m in {0, 1}, the
  weight w the source alpha, the destination alpha or a constant (1.0 = full, up to about 2). The
  presets above are named constructors. `translate_blend` turns it into the GPU's factors.
- `AlphaTest`: compare (never, always, less, less-equal, equal, greater-equal, greater, not-equal),
  reference (0x80 = 1.0), what a failing pixel still writes (nothing, colour, colour without alpha,
  depth): the double draw stays as it was.
- `DepthTest`: off, or greater-equal / greater / never against the reversed-depth buffer; and depth
  write.
- `TextureCombine` (modulate, decal, highlight, highlight2) with whether the texture's alpha is used;
  filter (linear or nearest, per magnification and minification); wrap (clamp or repeat per axis).
- Channel write mask, scissor in the target's 2D pixels, fog colour, and the target and source as
  **port target ids** (§3). Recorder panels get ids from 0x10000 up. Effect quads that sample a panel find it by id
  (`g_offscreen_textures`).

`DirectState` (`polaris/features/direct/direct_draw.h`) is that state plus the textures and targets. `UiItem`s
are drawn from their own state (the usual 2D blend, no depth, the image's texture or its distance
field for glyphs); a snapshot is a draw of no vertices that copies the target as drawn so far into
the picture's texture. A plain fill neither tests nor writes depth. A depth fill's value is `z /
(2^bits - 1)` in the pass's clip range, so a rectangle at the game's own Z meets the world's depth
exactly; a depth clear writes the far value (0, clip -1 in the 2D pass).

Images: `openrac_frame_ui_item` and `openrac_frame_picture_image` resolve the game image on the game
thread through `frontend::recorder::set_image_resolver` (the 2D layer's content-hash cache,
`frontend/ui_images`), so the recording carries decoded images (`UiImage`: hash and RGBA pixels)
and the render side only makes the pool's texture (`TexturePool::ui_image`).

## 6. One 2D layer for three games

The interfaces of rac1, rac2 and rac3 do the same things with different data: fonts, HUD slots,
menus, highlight bars, fades, letterbox, pictures, wide-screen placement. One shared core does the
processing (capture → records → native drawing); each game gives an **adapter** that says where its
data is. No game logic moves: the decompiled C stays per game, and only what turns its 2D calls
into drawing is shared.

### 6.1 The core (`port/ui`, library `openrac_ui_core`, C++ with a C contract)

- **Images**: a game image (pixels, palette, size, depth, palette order: `openrac_game_ui_image`)
  decoded to RGBA once per content (`frontend/ui_images` → `TexturePool::ui_image`), shared by
  every game. Fonts get their distance field from the same decoded page.
- **Text**: a font is a page image plus a glyph table (cell, advance, kerning, baseline) the
  adapter reads from the game; the core lays out a string (wrapping, alignment, scale, shadow,
  colour codes the adapter maps) and emits one `UiItem` per glyph with `OPENRAC_UI_GLYPH`.
- **Sprites, rects, boxes, gradients, ring segments, highlight bars**: helpers that emit `UiItem`s
  (FLAT/SHADED for colour-only shapes).
- **Placement**: screen anchoring (left, centre, right, top, bottom) and "HUD: Edges" move out
  past a 4:3 picture's sides (today's `openrac_frame_hud_side` logic as data on the item: an anchor side and
  the HUD side width); the native-resolution scale is the back end's (items are in game pixels,
  drawn at the target's resolution, glyphs from the distance field).
- **Fades and letterbox**: `openrac_frame_fill` over the whole target; the fade's level and the bars'
  height come from the game's own counters, read by the adapter. Where later drawing tests the
  depth the bars wrote (rac1), `openrac_frame_fill_depth` with the producer's depth, test
  and write mask (docs/port/RAC1_COVERS.md).
- **Pictures and frame copies**: `openrac_frame_snapshot` / `_picture` / `_picture_image` /
  `_picture_set`. **Full-screen pictures are in scope for every game**: the rac2 and rac3 menu
  backgrounds (rac3 `host/picture.c`, rac2 `host/picture.c`), the multiplayer menus' moving city
  backgrounds and their pictures, the loading-screen pictures, and rac1's boot and pause pictures
  (`rac1/host/boot_picture.c`): recorder picture commands, the images decoded from the game's own
  data into normal textures.

### 6.2 The adapter contract (one per game, C)

```c
typedef struct openrac_ui_adapter {
    float screen_width, screen_height;               /* the game's 2D screen */
    /* Fonts: the page image and glyph table of font `font` (0 the main font). */
    int (*font)(int font, openrac_game_ui_image* page, openrac_ui_glyphs* glyphs);
    /* Images by the game's own tables: table, index -> image (HUD bank, menu art, icons). */
    int (*image)(int table, int index, openrac_game_ui_image* out);
    /* HUD slots: how many, and slot i's state (shown, position, anchor side, image, colour). */
    int (*hud_slots)(void);
    int (*hud_slot)(int i, openrac_ui_hud_slot* out);
    /* Fade and letterbox: the game's counters as a level 0..1 and a bar height in screen pixels. */
    void (*screen_cover)(float* fade, uint32_t* fade_rgba, float* bar);
    /* Text codes: the game's colour/button codes in a string -> colour or icon. */
    int (*text_code)(const char* at, openrac_ui_text_code* out);
} openrac_ui_adapter;
```

The wrapped draw routines of each game (`rac*/host/ui2d.c`, `hud.c`) call the core or fill an
`openrac_game_ui_rect`; both become recorder commands.

### 6.3 Who else draws through it

- **The multiplayer screens** (`port/mpui`): its `Skin` draws text, panels and highlight bars; the
  rac3 skin calls the core (`openrac_frame_ui_item` via the core's text and box helpers) instead of
  the game's own routines.
- **Mods**: the mod SDK's overlay and menu hooks (`mod_overlay`, interface 1.14 and 1.31) keep their
  triangle lists for now; their HUD text (`openrac_game_hud_texts`) goes through the core's text.
  A later SDK interface can expose the core's helpers directly.

## 7. Where each game stands

The 2D layer of rac1 (all four discs), rac2 and rac3 (both discs) is recorded: quads, text, HUD,
fades, bars, pictures, panels and frame copies. rac4 has no 2D layer yet. While the
lists are written to a file (`OPENRAC_LIST_STREAM`) the games send their own packets and nothing is
recorded, for the tests that run them through the PS2's own steps (`tools/interpreter`, [RENDER_ORACLE.md](RENDER_ORACLE.md)).

Every world effect strip and quad of the three games is recorded where the game draws it
([TEXTURES.md](TEXTURES.md), section 4).

`openrac_frame_effect_parent_position` keeps a strip's world-space orientation while following
the delayed parent's move; `openrac_frame_effect_parent` follows its axes too. Both scopes end at 0.

A game says when it rebuilds a list buffer (`openrac_frame_list_begin`; rac3's:
`rac3-pal/host/frame_list_owner.h`), which retires that buffer's old recording. Without it, commands
wait for tags the rebuilt list never reaches and are logged as `dropped: no tag reached`.

## 8. Tests

- `frame_record_test`: a recorded frame ordered without any DMA data; the game's screen stamped on
  the commands after it; split-screen views kept in order with their rectangles, first cameras and the layers drawn in
  them, the staggered two-player layout kept whole, and the latest recording's views when the list
  matches an older recording; anchors matched against a
  chain's tags and spliced in order (late list, resent list, missing anchor); recordings kept and
  chosen as the window does.
- `frame_anchor_test`: C-contract cursor reads with synthetic addresses: direct and aliased RAM,
  expanded RAM, null/invalid/unaligned pointers and the last complete tag.
- Recorder placement regressions cover dropped unanchored followers, non-monotonic texture-paging
  addresses, forward-only rejection, unchanged cursors and the terminating tag.
- `display_list_test`: a picture of several lists keeps each one's tags as it was sent, after its
  buffer is cleared or built over.
- `ui_painter_test`, `ui_painter_pin_test`, `renderer_direct_test`: the draws made from the commands,
  the native `DrawState` (blends, the double draw), and the draws on the GPU.
