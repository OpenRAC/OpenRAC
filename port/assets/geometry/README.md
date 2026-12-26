# assets/geometry

What the renderer draws, read from a level's decompressed core data and
gameplay file: library `openrac_assets_geometry`, namespace
`openrac::assets::rac1` (the layouts are Ratchet & Clank's; the other games'
are not known yet). Converted from [ReRAC](https://github.com/re-rac/rerac)'s
`rc-formats` and its specs in `docs/formats` and `docs/plan` (ISC License,
Copyright (c) 2026 ReRAC contributors); each file names its source.

The readers resolve at load what the console's vector units did each frame
(vertex caches, skinning slots, strip and texture state, level-of-detail
links), so a renderer never replays that machinery. Where the game's
arithmetic decides a colour or a matrix to the last bit (lighting, the
animation palette), it runs on a model of the PS2's float unit
([common/ps2_float.h](../../common/ps2_float.h): truncating multiply and
add, the adder's pre-truncation), in the game's order.

It reads; it does not draw, upload or keep anything. Finding the tables and
blocks in a level is `assets/disc`'s job, and the renderer turns what this
module returns into GPU data.

## Interface

| Header | Declares |
|---|---|
| `core_records.h`, `gs_adgif.h`, `mesh.h`, `vif.h` | core index tables (textures, classes, gadgets), GS A+D quadwords and register fields, a plain triangle mesh, VIF code lists |
| `texture.h`, `particle_textures.h` | the level's textures (PSMT8 with CSM1 palettes) and mip chains, billboard textures, particle and FX textures |
| `tfrag.h`, `tfrag_lighting.h` | terrain: fragments, strips, ad-gifs and their GS registers, texture paging spheres, the three levels of detail with their morph and collapse links; the lighting pass that bakes vertex colours |
| `tie.h`, `tie_lighting.h` | ties, the instanced scenery: classes, packets (dinky and fat vertices, strips, GS slots), instances; per-instance lighting of the 64 light slots |
| `shrub.h`, `shrub_lighting.h` | shrubs: classes, packets, billboards, fading, wind sway, instances; per-instance lighting and the VU1 colour-address quirk |
| `sky.h` | the sky: shells (textured and Gouraud), clusters, textures |
| `moby.h` | moby classes: packets of the high, low and metal levels of detail, the vertex cache, the VU0 skinning slots resolved into per-vertex joint weights, the index stream into triangles, the skeleton |
| `moby_animation.h` | sequences and keyframes; playback (advance, hard cut), the evaluator that builds the joint palette (with pose layers and joint modifiers the caller supplies) and the blend snapshot |
| `moby_lighting.h` | instance rotation rows and vertex lighting as the game computes them |
| `moby_collision.h`, `moby_shadow.h` | a class's collision primitives and mesh; its shadow proxy shapes |
| `rac5_mesh.h`, `rac5_shading.h` | Size Matters' meshes, in `openrac::assets::rac5`: the four forms of packet as vertices; where a vertex lands and in which colour |
| `gadget.h` | Ratchet's hand-held gadget classes (WAD streams in the core data), class textures, joint lists |
| `lighting.h` | what the lighting passes share: the light bank, point lights, the normal table (read from the player's boot executable), the instance light registers |

Addresses in the comments are NTSC-U (SCUS_971.99) unless they say PAL.
OpenRAC's Python readers in [extractor/](../../../extractor) (terrain, ties,
shrubs, sky, moby classes and animation) read the same formats from the PAL
disc for the editor.

## Depends on

`assets` core (`assets/bytes.h`: `ByteView` and `AssetError`; `assets/image.h`
for decoded images), `assets/disc` (the WAD decompressor, for gadgets) and
`common` (`common/ps2_float.h`, the console's float arithmetic). No
third-party library.

## State and threads

None. Every function is pure: it reads the bytes it is given and returns new
values, so any thread may call it. Two pointers in its records are not owned
(the point light bank of the lighting passes, a pose layer's keys): the
caller keeps what they point at alive for the call.

## Errors

A reader that finds data it cannot read (an offset or count past the data, a
record that does not fit the vector unit's model) throws `AssetError` with a
message that names the record. Lookups that may miss return an empty
`std::optional` or null. Nothing is logged.

## Configuration

None: it reads no settings and no `OPENRAC_*` variable.

## Tests

`tests/geometry/`: ReRAC's unit tests, converted, on synthetic data; where
ReRAC's tests used values of real classes, these use values of their own
with the expected results worked out by hand. ReRAC's tests that need the
extracted disc are not converted yet.

| ctest | Covers |
|---|---|
| `geometry_textures` | `texture.h`, `particle_textures.h`, `vif.h` |
| `geometry_tfrag` | `tfrag.h`, `tfrag_lighting.h` |
| `geometry_tie` | `tie.h` |
| `geometry_shrub` | `shrub.h` |
| `geometry_shrub_lighting` | `shrub_lighting.h` |
| `geometry_scenery` | `tie_lighting.h`, `sky.h`, `moby.h` |
| `geometry_moby_parts` | `moby_collision.h`, `moby_shadow.h`, `moby_lighting.h` |
| `geometry_moby_animation` | `moby_animation.h` |
| `geometry_rac5_mesh` | `rac5_mesh.h`, `rac5_shading.h` |

## Further reading

- [RENDERER.md](../../../docs/port/RENDERER.md): the game's draw functions and
  the vector unit programs whose input these readers decode.
- [VU_PROGRAMS.md](../../../docs/port/VU_PROGRAMS.md): the vector unit
  programs by name and number (56467 for shrubs, 13507 for ties, ...).
