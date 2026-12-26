# How Size Matters draws, and how the port does

As of 25 December 2026. The host C of `host/levels/` gives the levels' meshes and particles, their 2D and the
menus', and the films, to the renderer. Pictures of it exist only from one computer,
with changes to Polaris, the renderer, that are not here ([below](#what-the-renderer-lacks)).

Size Matters has an engine of its own, made for the PSP and moved to the PS2. Its levels are not the
tfrag, tie and shrub tables of the first three games, so the renderer's level export does not fit it.
What it does have is one small layer that everything is drawn through.

## The functions that draw

These 19 functions are the ones that select a vertex program in the C of LEVEL_01.REL. The boot program has
copies of some, and the other levels have the same ones at other addresses. Three more are not in the first level:
`LEVEL_04:0x1B1558` (wavy surfaces, program 22; also in LEVEL_08 and LEVEL_10), `LEVEL_08:0x03A3A8` (many copies of one
model, programs 8 to 10; also in LEVEL_15 and LEVEL_21) and `LEVEL_16:0x17DDB0` (the sea, programs 18 and 20).

| What | Functions (LEVEL_01.REL) | Programs |
|---|---|---|
| the level and its fixed parts | `0x086530`, `0x085F08` | 4, 5, 6 |
| ties and light models, in sorted queues | `0x034A18`, `0x090568`, `0x085AF0`, `0x085580`, `0x1C6690` | 17, 18, 20, 21 |
| crates | `0x1CC810` | 17, 20 |
| shrubs | `0x082DA8` | 14, 15, 16 |
| characters | `0x088350` (`SKIN_DrawMesh`) | 8, 9, 10 |
| particles and transparent sprites | `0x0999B0`, `0x08F498` | 11, 12, 13 |
| wavy surfaces | `0x1A9108` | 22 |
| 2D: rectangles, text, lines | `0x0A2630`, `0x0A4080`, `0x0A45B0`, `0x0A4B30`, `0x0A4F98`, `0x0A53C0` | 0, 3 |

`MATERIAL_Activate` sets the texture, blend and alpha test before a mesh. `DRAW_AllocNextMesh` and
`DRAW_Render` sort particles by layer. The programs of one family read the same packets: they differ in
how they cut triangles at the edges of the view, which a graphics card does by itself. Programs 6, 16 and
21 draw a mesh a second time with a texture projected on it. Nothing in the level selects 1, 2, 7 and 19.

Textures are GIM pictures of 4 or 8 bits with a palette, or of 16 or 32 bits.

## What is ready

[rac5_mesh.h](../../assets/geometry/rac5_mesh.h) reads the packets of the four kinds of mesh as vertices, and
[rac5_shading.h](../../assets/geometry/rac5_shading.h) says where each vertex lands and in which colour.

Checked on 24 December 2026 with the lists of a fight, a pause menu and a flight, recorded from the
translated game: 303,296 packets, none refused. Of 2,943,083 vertices, 2,594,846 are in front of the camera
and inside the graphics chip's drawing area. For all of these the texture coordinates agree to 0.0001, the
colours and the fog to one step of 255, and the place on the screen to 1.1/16 of a pixel. The other side of
the comparison is the repository's software model running the game's own vertex programs, not a console.
Program 16 did not run in these scenes, so projected shrubs are unchecked.

The first version of that comparison passed over colours that were not numbers. Static meshes without a point
light had such colours (0 divided by 0, where the console gets 0), which drew the skies black. The shading is
corrected, a test covers it, and the comparison now counts them: none in the three scenes.

One picture of the fight has about 57,000 vertices.

## How the meshes reach the window

Nothing reads the lists that the game writes for the console's graphics chip. The host C wraps the game's own
functions (`libraries.tsv`) and takes each mesh where the game draws it:

| File | What it does |
|---|---|
| `host/levels/draw_state.c` | listens to the graphics library: matrices, lights, fog, material, texture, tests, which picture is drawn to |
| `host/levels/draw_meshes.c` | takes a mesh's data where the game names it. Characters, models of which there are many, and the queues of light models and props are written again, as their loops write to the list themselves |
| `host/levels/draw_particles.c` | the particles' batches and the sorted sprites, written again for the same reason |
| `host/levels/draw_2d.c` | the 2D as quads (`openrac_frame_ui_item`): rectangles with and without a texture, strips, lines, particles in 2D pixels. Every letter is a rectangle of the font's picture |
| `host/levels/draw_film.c` | the films: the game's own player decodes a picture in eight bands and sends them to the chip. They are put together and handed over as a port picture (`openrac_frame_picture_set`), with the black above and below it on a 4:3 screen, the text over it and the fade |
| `host/levels/mesh_strips.cpp` | reads each mesh once, places and lights its vertices, joins packets of the same look into strips, and hands the frame over when the game sends it (`openrac_frame_strip`), with the 2D under the world and over it. In the levels for two players each has a view (`openrac_frame_view_begin`): the matrix onto the chip's pixels says which part of the screen |

The executable has the library and draws the flights between levels with it, and every module has a copy of its own,
which `host/levels/library_modules.c` wraps. The modules' copies are one function each, named after the first level
that has it, so nothing here is written for one level: what differs is where a level keeps its data
(`RAC5_LEVEL_DATA`).

A level without fog has it begin and end at one depth. The game divides by the difference, so its numbers for the fog are the
largest that the console has; they mean none, and no fog is asked for.

Not drawn yet: shadows (the projected programs 6, 16 and 21, and quads of program 3: a strip has no third texture
coordinate), wavy surfaces (22), anything drawn with a second camera in one view, the glow over the picture, the models in the menus, and the
mixing of a flight's frame with the one before (the alpha of `g_MCP_FrameSwapColor`).

### Checked

A program that is not here read the game's finished list of each frame as well, and compared the two triangle by
triangle: place, texture coordinates, colour, picture, material and fog, for what is drawn to the main picture by the
programs that are taken here.

| | Frames | Triangles | |
|---|---|---|---|
| meshes and particles: a flight, a fight on Pokitaru, the pages of the pause menu | 1,682 | 39,681,821 | none missing or too many; 1,681 frames the same in everything |
| 2D: from the first message to the pages of the pause menu | 3,000 | 795,906 | none missing, and no difference in place, texel, colour, picture or blend |

In the one other frame, the level's first, 3,703 triangles repeat their texture where the list still had it clamped.

The other 19 levels on 25 December 2026, each started from the menu with `--level N` and played by a script for 7,000
frames in all (walking, jumps, blows, fights, two flights with the giant Clank, the skyboards, the levels for two
players), from the first frame of the level on, meshes and particles:

| | Frames | Triangles | |
|---|---|---|---|
| 14 levels for one player | 22,716 | 346,785,349 | none missing or too many; 33 of sprites come at another point in the order. 22,677 frames the same in everything |
| LEVEL_16 to LEVEL_20, the first player's view | 8,683 | 157,879,331 | none missing, but for one frame of LEVEL_20 where the views change (1,040); 13 of sprites at another point in the order |

What differs in the other frames is the first frame of each level, as in LEVEL_01, and the order of those sprites. The
second player's view was only looked at.

Not compared: the quad in the world that draws a planet in the flight (316 triangles in 158 frames), the 2D of the very
first frame (10 triangles, for a picture of another width), lines, and meshes with a camera of their own.
That reader shares `rac5_mesh.h` and `rac5_shading.h` with the host C, so it checks what is drawn and with which state; the
vertices themselves are checked [above](#what-is-ready).

The pictures, drawn by Polaris (`cff10fb5a`) with the changes below: against the picture that the software model
makes of the same view, 94.9 % of the pixels of the level are within 8 of 255 and 98.7 % within 32; characters had
moved between the two, and what is not drawn yet is part of the difference. Of the main menu 91.9 % and 98.2 %: the
rest is along the edges of letters and frames, which are finer in a larger picture. Of two pictures of the title's film 92.8 % and 99.1 %: the rest is
along edges, as the console squeezes the film's 448 lines into 320 on a 4:3 screen. Nothing was compared with a
console, no speed was measured, and no film was looked at on a wide screen.

On 24 December 2026, with Polaris merged (develop `b724f4a27`) and the same changes to it, the comparisons above gave the same
numbers, and 73 pictures of the level, the fight and the pause menu were byte for byte those of `cff10fb5a`. With all levels in
the program, 72 of them still are; the other, of the flight, differs by at most 2 of 255, as no fog is asked for any more
where the game has none.

A film's picture lasts two vertical blanks, as it should: 877 pictures in the front end, 2,634 of the level's.

## What the renderer lacks

The places where the renderer takes the first three games for granted. Each but the last was changed in a private copy
for the pictures above:

| Where | What happens with Size Matters |
|---|---|
| `frontend/world.cpp` | without an extracted level, only the 2D renderers are added, so nothing draws strips |
| `frontend/tick_2d.cpp`, `display_list.cpp` | a frame of commands with no display list keeps its 2D and loses its strips |
| `frontend/tick_picture.h` | a world with no 2D list after it counts as unfinished, and the last picture is repeated |
| `features/effects/effects_draw.cpp` | a textured strip's alpha test is not applied, only a quad's: clear parts of leaves hide what is behind |
| the fog line of `openrac_frame_strip` | a line over the depth; this game's is `base + slope / depth`. `mesh_strips.cpp` asks for it with a flag, `OPENRAC_STRIP_FOG_INVERSE`, when [frame.h](../common/include/openrac/frame.h) has one; without it these meshes have no fog |
| `openrac_game_ui_item` | drawn over what is there, by its alpha. This game also adds light in 2D (the flames of a ship's engines): `draw_2d.c` asks for it with a flag, `OPENRAC_UI_ADD`, when [ui_item.h](../common/include/openrac/ui_item.h) has one; without it these are left out |
| strips and 2D | all strips are drawn under the 2D that follows the world. The models in the menus (a weapon that turns) come after the menu's own 2D, with a camera of their own; they are left out |

One more is settled here: the game keeps its pictures in the order of the chip's memory, which
`openrac_game_ui_image` can now say (`OPENRAC_UI_SWIZZLED_PIXELS`).

## What is next

1. **The renderer's changes**, as listed above.
2. **The levels played through**, from one to the next, and a real `hostgen.json`.
3. **Shadows and glow.**
4. **A renderer of its own**, perhaps: a bucket that keeps the meshes on the graphics card and does the work of
   `rac5_shading.h` in a shader. Better for speed and for Enhanced lighting; it needs a place in the renderer's
   interface.
