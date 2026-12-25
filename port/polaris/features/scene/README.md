# scene

A level and its live mobys, ready to draw: the level the editor's port export wrote, loaded into
memory (meshes, textures, placements, the baked camera visibility), the poses and shadows of the
mobys a running game holds in its memory, the level drawn as one renderer bucket per layer, and a
frame written to a PNG. The viewer program (`viewer/`) and the game programs (`game/common`) draw
with it. It is not the renderer: the level is drawn as buckets of `polaris/core/`'s frame, through
`polaris/gpu`, which a graphics backend carries out. What
the renderers read of a running game besides the mobys (the camera, which mobys are live) is the
game state, which each game keeps in its own folder (rac1's `game/rac1/game_state.h`) and the game
programs read through the game's profile (`game/common/profile.h`).

Libraries `openrac_scene` (the CPU side: the level's loading, the poses, the shadow arithmetic,
the PNG; the probe tools link it without a graphics context) and `openrac_scene_renderer` (the
level renderer and its embedded shaders, `scene_shaders.h`), in the namespace `openrac::scene`. The
enhanced renderer's probe and early lighting is not the scene's: it registers with the scene's
lighting hook (`level_lighting.h`).

## Interface

| Header | Declares |
|---|---|
| [`level.h`](level.h) | `LevelData`, one level of the editor's export loaded whole on the CPU (one vertex and one index array, every texture as an RGBA8 image, the placements of each `Layer`); `load_level`, the sky's textures, `kManifestFormat`, the export format this port reads |
| [`fly_camera.h`](fly_camera.h) | Shared Z-up free-flight camera and controls for the viewer and in-game inspection |
| [`pvs.h`](pvs.h) | `Pvs`, rac1's baked camera visibility (`pvs.json`, `pvs.bin`): the grid's lookup of which instances a camera position can see |
| [`level_renderer.h`](level_renderer.h) | `LevelScene`, a loaded level on the GPU (shared buffers, instanced draws per class and material, skinned live mobys, culling, the enhanced lighting and shadows when they are on) |
| [`level_groups.h`](level_groups.h) | The instances of a level on the GPU: how `LevelScene` groups, culls and stores them |
| [`level_passes.h`](level_passes.h) | What `LevelScene` prepares to draw a layer in colour |
| [`level_shadow_maps.h`](level_shadow_maps.h) | What `LevelScene` keeps to draw its shadow maps |
| [`level_lods.h`](level_lods.h) | The detail levels of the scenery and terrain, and the scenery the game moved |
| [`layer_renderer.h`](layer_renderer.h) | `LayerRenderer`, one layer of a `LevelScene` as a bucket of `renderer::Renderer` |
| [`game_scenery.h`](game_scenery.h) | `GameScenery`, the ties, shrubs and terrain as the game holds them each tick; `SkyShells` |
| [`level_lighting.h`](level_lighting.h) | `LevelLighting`, the level renderer's lighting hook: what a `LevelScene` asks of the probe and early lighting registered with `set_level_lighting` (the shaders' lighting GLSL, the bake's load, the uniforms, the early pass); the enhanced renderer's `lighting::SceneLighting` implements it |
| [`moby_pose.h`](moby_pose.h) | `moby_palette` and `moby_pose_matrices`: a live moby's joint matrices, evaluated from its animation fields in game memory as the game's VU0 evaluator did; `key_gap`: how far apart two frames of a class pose its joints |
| [`sun_shadow.h`](sun_shadow.h) | `sun_cascades` and `SunCascades`: the sun's four cascades over the camera's view, their snapped matrices and caster volumes; `StaticShadowKey`, what the static shadow cache compares |
| [`hero_shadow.h`](hero_shadow.h) | `hero_shadow_projection`, the view Ratchet's shadow map is drawn from, and `hero_airborne`, read from game memory |
| [`motion.h`](motion.h) | Current and previous displayed poses supplied to `LevelScene::draw_motion`, including batched rigid and skinned motion |
| [`shadow_atlas.h`](shadow_atlas.h) | the shadow atlas's size and its rectangles: the four cascades and the hero's map |
| [`moby_shadow.h`](moby_shadow.h) | `moby_shadow_state` and `moby_shadows`: a moby's stencil shadow (direction, ground slab, fade) and its capsules, from game memory |
| [`screenshot.h`](screenshot.h) | `write_png`: an RGBA frame written to a PNG file |
| [`moby_skin.h`](moby_skin.h) | Skins: a moby of the level drawn as another model while the game runs its own class's logic |
| [`moby_passes.h`](moby_passes.h) | The order the mobys' colour passes draw in and which of them write depth |
| [`joint_name.h`](joint_name.h) | The joint number a glTF node's name (`joint_NNN`) gives |
| [`prop_rig.h`](prop_rig.h) | A mod's prop mesh with a skeleton and animations, and its skinning palette at a time |
| [`texture_identities.h`](texture_identities.h) | `TextureIdentities`: a level's picture identities kept between runs in the cache folder, found by an XXH3 of the pixels, so a load hashes only new pictures |
| [`mesh_winding.h`](mesh_winding.h) | Repairs the triangle winding of a level's meshes, so each connected piece faces one way |
| [`material_overrides.h`](material_overrides.h) | CPU material identities, layered catalogs and resolved surface records, shared by enhanced rendering and probe transport |
| [`shader_recipes.h`](shader_recipes.h) | The scene shaders' assembly, shared by the runtime upload and the CPU-only variant compiler |
| [`tie_relight.h`](tie_relight.h) | Going Commando's tie lighting again at run time, for a tie the game moves |
| [`point_light_rules.h`](point_light_rules.h) | How a game's point lights light mobys, terrain, ties and shrubs |
| [`texture_swaps.h`](texture_swaps.h) | The textures a game swaps in place: the ship's paint, Clank's skin |
| [`shrub_draw.h`](shrub_draw.h) | What the game's shrub renderer draws of one shrub instance in a frame |
| [`shadow_draws.h`](shadow_draws.h) | The shadow casters' draw lists: index ranges per mesh, cut into chunks with bounds for culling |
| [`shadow_scroll.h`](shadow_scroll.h) | A scrolling shadow map, used as a torus so only newly exposed strips are redrawn |
| [`shadow_graph.h`](shadow_graph.h) | The shadow phases' Vulkan graph contracts (see Shadow graph phases below) |
| [`shadow_transition.h`](shadow_transition.h) | The progress shared by a shadow's projection and its receiver strength |
| [`camera_glide.h`](camera_glide.h) | A camera that glides from a held pose into a moving target camera and ends exactly on it |
| [`camera_walls.h`](camera_walls.h) | A level's walls and ground from its collision export, in a grid, and a segment test against them |
| [`object_picker.h`](object_picker.h) | The debug overlay's object picker: a ray cast on the CPU against the posed meshes, and its JSON report |
| [`object_preview.h`](object_preview.h) | The developer object viewer: a private copy of one object, an orbit camera and its own GPU target |
| [`object_preview_shader_source.h`](object_preview_shader_source.h) | The object viewer's fragment shader source with a lighting provider's code inserted |
| [`vendor_preview.h`](vendor_preview.h) | How the port frames an item on RAC1's vendor displays: one fixed `Adjustment` per display |
| [`pickup_preview.h`](pickup_preview.h) | How the port frames a replaced item model at a world pickup or an Infobot pickup spot |
| [`gold_case_preview.h`](gold_case_preview.h) | How the port frames a gold weapon in its case |
| [`preview_transform.h`](preview_transform.h) | Small helpers for the item previews: another class's model, the upright pose facing the eye |
| [`special_acquisition.h`](special_acquisition.h) | A special item's receiving motion, read from the player's disc |
| [`stb_extra.h`](stb_extra.h) | What `viewer/third_party.c` compiles of stb that its headers do not declare |

### Renderer implementation

`LevelScene` is split by what it does: the level's upload (`level_upload.cpp`) and release
(`level_release.cpp`), a layer's inputs (`level_colour_inputs.cpp`), culling
(`level_layer_cull.cpp`), steps (`level_layer_draw.cpp`) and groups (`level_group_draw.cpp`),
instances (`level_instances.cpp`), moved scenery (`level_scenery.cpp`) and joint palettes
(`level_palette.cpp`). `level_lighting_pass.cpp` owns early lighting. Shadows split into setup
(`level_shadows.cpp`), atlas submission (`shadow_atlas_renderer.cpp`), casters (`shadow_casters.cpp`)
and persistent caches (`shadow_scroll_renderer.cpp`). `level_renderer_internal.h` and `level_layer_internal.h`
share private utilities; the public `LevelScene` interface is unchanged.

`chrome_geometry.cpp` links retail chrome packets to editable colour slots and creates Lit
replacements for chrome-only faces. Original restores the linked retail packet and its texture.

### Developer Object Viewer

**Developer > Object Viewer** uses the click picker to isolate an object without changing the
live level. Its camera follows Unity Scene-view controls: Alt+LMB orbit, MMB pan, Alt+RMB dolly,
RMB look with WASD/QE fly (Shift speeds up), wheel zoom and F to frame. RMB+wheel changes fly speed.
See the [Unity navigation reference](https://docs.unity3d.com/Manual/SceneViewNavigation.html).

Freeze the displayed pose, follow gameplay, or use **Default / bind pose** to restore the model's
original rest mesh and bone frames. The rest pose is not necessarily a T-pose. Existing animation
sequences are not exported into preview models yet, so independent sequence playback is unavailable.
Bone overlays work with classic graphics; optional enhanced light authoring stays in a separate
foldout (see [enhanced](../../enhanced/README.md#object-light-authoring)).

### Shadow graph phases

`shadow_graph.h` records the existing shadow draws and depth copies between explicit
Vulkan graph dependencies. Fresh caches and complete maps clear their depth; partial
static and scrolling updates preserve all previously valid depth outside dirty regions.
The static-cache copy feeds depth-attachment writes in the dynamic atlas, followed by
sampled exports for combination and lighting. Separate sun/hero maps use the same contract.

These phases share renderer-owned images with the native depth-combination graph and
early-lighting graph through their actual allocation state. They do not change caster
selection, batching, cache keys or submissions. Graph ranges cover whole depth images;
scissors still define the dirty pixel rectangles inside a recording callback. Existing
mesh, animation and deformation input synchronisation remains with the draw path.

On Vulkan, shadow preparation retains allocations and copied
callback captures until their shared plan executes. Cache keys and scrolling-grid
validity advance after their writers record. Completion publishes culling counters
and discards unused atlas attachments after composition.

`sky_renderer.cpp` prepares current shadows and transport, then queues authored sky
and its fog overlay in one shared scope. The registered lighting provider explicitly
opts into preparation. Terrain still prepares transport when a level has no sky
bucket. Without active atmosphere, late shadows join the surface-lighting plan.
`shadow_graph` compares fresh, partial, cache-hit and recreated allocations against
the reference path. Enhanced scene tests compare both scheduling modes with
atmosphere, hero motion, changing resolutions, deformation and scrolling caches.

`material_overrides.h` prepares immutable model/material identities, layered catalogs and resolved
surface records. Original materials remain available for classic rendering and coverage passes;
enhanced colour and probe geometry use the resolved records. Live edits reuse decoded texture
identities. See [Materials](../../../materials/README.md) for precedence and authoring.

## Depends on

- `renderer` (math, textures, buckets, framebuffers, shaders, the GPU draw interface, shadow
  volumes), `polaris/features/world` and, in a Vulkan build, `polaris/backends/vulkan` for the
  GPU-driven instance batches.
- `assets` (`assets/geometry`: the moby animation and shadow arithmetic, to the game's bit).
- `common` (the log, the statistics and their switches, the JSON reader).
- cgltf and stb, compiled once in `openrac_viewer_third_party` (`viewer/third_party.c`): the GLB
  meshes, the PNG textures, the screenshots.
- Nothing above it: the probe and early lighting reach it through `level_lighting.h`, registered by
  whoever makes a `LevelScene` (the game programs in `game/common/frontend/world.cpp`, the viewer,
  the tests, with `lighting::use_scene_lighting` of `polaris/enhanced/viewer/scene_lighting.h`). A scene
  with none registered lights as the game does: the mesh shader without the probe GLSL, as when
  enhanced rendering is unavailable, and no probe data, so neither the probes, the early lighting
  nor the shadows that need them are drawn. The shadow arithmetic the level renderer draws with
  (`sun_shadow.h`, `hero_shadow.h`, `shadow_atlas.h`) is the scene's own since P2-39a, and the
  emissions table its level data since P2-39b.

## State and threads

- A `LevelData` belongs to its caller; loading holds no state between calls.
- A `LevelScene` owns its GPU objects (buffers, textures in the caller's `renderer::TexturePool`,
  programs, and the lighting registered with it). One graphics owner creates, uploads, draws and
  releases it. The game frontend can hand exclusive recording ownership to its optional Vulkan
  worker, then waits for completion before resource changes, UI and presentation.
- The pose and shadow functions are pure: they read the game memory they are handed and return
  values. The game programs call them from the thread that draws.
- Between two calls of `set_instances` for the mobys a `LevelScene` keeps where each moby went
  (its group and place): a call with the same mobys in the same order writes their poses there
  instead of regrouping them (`moby-pose-in-place`). It also keeps a static shadow cache when
  `shadow-static-cache` is on, and the registered static instances of the GPU culling
  (`gpu-resident-instances`), all let go by `release`.
- Models loaded into the level after `upload` (a mod's prop meshes) are added with
  `align_models`, `load_model` and `add_loaded_models`, on the thread that owns the graphics with
  no frame in flight. Each call's meshes get vertex, position and index buffers of their own (a
  chunk) that are never written again, so the level's buffers, its other models and the groups
  already made are untouched. Such a model is drawn as a live moby, with the same index in the
  level and in the scene.

## Errors

- `load_level`, `LevelScene::upload`, `add_loaded_models` and the enhanced passes' switches
  (`enable_hero_shadow`, `enable_sun_shadow`) return `false` and say why in their
  `std::string& error`.
- `load_level` logs a warning and goes on for what it can do without: a texture or a sky panorama
  that does not decode, a placement of an unknown class.
- The pose and shadow functions return an empty result for a moby whose fields do not describe one
  (an address outside the memory, a class beyond the joint limit).
- `write_png` returns `false` when the file cannot be written.

## Configuration

The level renderer reads its profiling and reference switches through `stats::probe`
(`common/stats.h`), so the debug overlay lists them: `OPENRAC_PVS_OFF`,
`OPENRAC_CAMERA_INSTANCE_CULL_OFF`, `OPENRAC_MOBY_SPHERE_CULL_OFF`, `OPENRAC_SHADOW_SOLID_OFF`,
`OPENRAC_SHADOW_BATCH_OFF`, `OPENRAC_SHADOW_ATLAS_OFF`, `OPENRAC_OPAQUE_COLOUR_BATCH_OFF`,
`OPENRAC_SHADOW_LAYER_REFERENCE`, `OPENRAC_SUN_RECEIVER_CULL_OFF`, `OPENRAC_SUN_INSTANCE_CULL_OFF`
and `OPENRAC_SUN_TIMING_DETAIL`. [docs/port/DEBUGGING.md](../../../../docs/port/DEBUGGING.md) documents
each one. The enhanced lighting and shadows follow the `enhanced_rendering` setting
([polaris/enhanced/lighting/README.md](../../enhanced/lighting/README.md)).

Its render optimisations are entries of the optimisation registry (`polaris/core/settings/render_opt.h`,
switched off with `OPENRAC_RENDER_OPT_OFF`): `texture-prepare`, `gpu-resident-instances`,
`shadow-static-cache` (off by default), `moby-pose-in-place` and `shadow-atlas-discard`
([docs/port/RENDER_PERF.md](../../../../docs/port/RENDER_PERF.md)).

## Tests

| ctest | Proves |
|---|---|
| `viewer` | a level written by the test loads (meshes, textures, placements, overrides, the baked visibility and its lookup), and draws |
| `renderer_shader` | the level renderer's embedded shaders compile and link |
| `probe_scene`, `bake_liquids` | the probe tools turn a `LevelData` into the scene they bake |
| `hero_shadow_cpu`, `sun_shadow_cpu` | the shadow arithmetic: the cascades' split, snapping and caster volumes, the static cache's key, the hero's projection and airborne flag (`tests/sun_shadow_test.cpp`, `tests/hero_shadow_test.cpp`) |
| `hero_shadow_vulkan`, `sun_shadow_vulkan`, `sun_shadow_filter_reference_vulkan`, `probe_gpu_vulkan`, `early_lighting_vulkan`, `gtao_vulkan`, `enhanced_rendering_compat` | the enhanced passes the level renderer draws, and that a build with them switched off draws as one without |
| `object_picker` | click hit testing, BVH traversal, nearest geometry, animated poses, stable selection and JSON reports |
| `geometry_moby_animation` | the pose arithmetic `moby_pose.h` runs, against the game's own (in `assets/geometry`) |
| `moby_key_gap`, `moby_shadow` | `key_gap` on frames laid out as the game keeps them; Going Commando's shadow state against retail's values |
| `scene_pin` | what the loader, the camera walls, the winding repair, the moby shadows, the preview mesh, the screenshot writer and the vendor displays give today, pinned for the scene's refactor (`tests/scene_pin_test.cpp`) |

Beyond these, what `moby_pose.h` and `moby_shadow.h` read of game memory is
checked by the maintainers' regression comparison of the game programs
([docs/port/REGRESSION.md](../../../../docs/port/REGRESSION.md)).

## Further reading

- [docs/port/RAC1_GPU_DRIVEN.md](../../../../docs/port/RAC1_GPU_DRIVEN.md): the Vulkan instance culling,
  batching and shadows of the level renderer.
- [docs/engine/formats/OCCLUSION.md](../../../../docs/engine/formats/OCCLUSION.md): rac1's baked camera
  visibility, which `pvs.h` reads.
- [viewer/README.md](../../../viewer/README.md): the export the level comes from and how the viewer draws
  it.

### Mod-defined visual variants

`visual_model.h` applies an SDK caller's tint, colour ramp, optional neutralisation and box-face
image overlay to a private imported model. It contains no source-class choices, glyphs, palettes,
texture crop values or calibration defaults. `visual_frame.h` converts the caller's frame values
for the existing preview transforms. Native class data and frame tables are unchanged.

The mod owns the definition through `moby_visual_register`; registration copies its pixels and
validates sizes, flags, finite transforms and ordered colour stops. Import uses an immutable
snapshot. Inset framing is captured with the frame before graphics work, so rendering does not
read live mod memory. Definitions last until mod unload, including across level loads.

`mod_visuals` covers registration, input rejection, ownership, limits and lifetime. `visual_model`
checks six-face reading directions, alpha composition, colour-copy isolation and frame conversion
with synthetic data. The existing `preview_animation` checks retain the native defaults.
