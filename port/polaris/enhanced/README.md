# Enhanced rendering

Probe GI, modern shadows, GTAO, stylised water, FSR temporal upscaling and edge-aware texture upscaling run
when enhanced rendering is enabled. With it off, the game
uses original lighting. Embree is needed only for offline baking.

Start with the [lighting guide](lighting/README.md) for builds, bakes and controls.

It is not the original renderer ([port/polaris](../README.md)) or the level renderer
([port/polaris/features/scene](../features/scene/README.md)): they call it through their hooks, and draw without it.

## Interface

| Directory | Contents |
| --- | --- |
| `lighting/` | Probe data, sampling, emission and transport |
| `renderer/` | GTAO, water, wetness, texture upscaling and shaders |
| `fsr3/` | Temporal world reconstruction, motion and reactive masks |
| `viewer/` | Hash-brick probe lighting and early lighting of a level, library `openrac_enhanced_viewer`, namespace `openrac::lighting`; `scene_lighting.h` registers them with the scene's lighting hook ([polaris/features/scene/README.md](../features/scene/README.md)) |
| `game/` | Authored brightness tracking |
| `tools/baker/` | Offline baker and bake tools |
| `tests/`, `docs/` | Tests and feature documentation |

### renderer/

- `renderer/agx.h`: Optional SDR tone mapping with unchanged compute and raster curve evaluation.
- `renderer/atmosphere.h`: The enhanced atmosphere: its session settings, its GPU pass, and the
  effect material that adds it to liquids and particles.
- `renderer/bloom.h`: Subtle multi-resolution bloom for the enhanced renderer.
- `renderer/compute_graph.h`: Synchronous enhanced compute passes with explicit outputs and
  reflected, descriptor-matched input reads.
- `renderer/foliage.h`: Reviewed thin-leaf materials, identified by original decoded texture
  content.
- `renderer/fur.h`: Verified fur coverage, directional surface detail and lighting.
- `renderer/gtao.h`: Ground-truth ambient occlusion, the enhanced ambient occlusion pass.
- `renderer/gtao_depth.h`: Optional min/max depth hierarchy for GTAO; each level occupies a disjoint
  storage-buffer range.
- `renderer/local_lights.h`: Authored unshadowed lights and render-thread Forward+ resources.
- `renderer/material_runtime.h`: Cached GPU material responses and sparse authoring edits for one
  enhanced scene.
- `renderer/programs_ahead.h`: Every program of the Enhanced graphics made at once, before the
  first level.
- `renderer/reflection_material.h`: Reflection material settings: the kinds of reflective surface,
  their tuning, and which object classes use them.
- `renderer/shader_recipe_sources.h`: Enhanced postprocessing and water source assembly shared by
  renderers and build recipes.
- `renderer/texture_upscale.h`: Own cached colour textures independently of the original texture
  pool.
- `renderer/water.h`: The enhanced water: the ocean's optical settings, the debug settings, and the
  factory for the water material.
- `renderer/water_float.h`: Persistent GPU rigid water attachments, with valid fallback descriptors
  on dry levels.
- `renderer/water_graph.h`: Synchronous water graph phases, preserving shader kernels and the
  reference dispatch order.
- `renderer/water_impulse_contact.h`: The coarse test of whether an object touches the water, used
  to start impulse waves.
- `renderer/water_internal.h`: Private water material state shared by asset loading, GPU resources
  and simulation.
- `renderer/water_mesh.h`: Water strip geometry and its live coarse attributes.
- `renderer/water_window.h`: Tests for the water simulation's window: whether it moved, and whether
  it can be seen.
- `renderer/wetness.h`: The wet coat on the hero after water: its session settings and the GPU state
  that tracks it.

### viewer/

- `viewer/area_light_overlay.h`: Exact baked ceiling rectangles and their emitting directions, drawn
  as diagnostic wireframes.
- `viewer/debug_lines.h`: Enhanced diagnostics retain their availability gate while sharing the
  renderer's line mesh.
- `viewer/early_lighting.h`: Early lighting: diffuse light and shadow worked out at low resolution
  before the world draws, then upsampled in the mesh shader.
- `viewer/environment_lighting.h`: Optional reflection atlas owned by the same scene as the
  validated GI bake.
- `viewer/environment_overlay.h`: Geometry for every loaded reflection capture, independent of the
  active per-pixel blend.
- `viewer/environment_selection.h`: Picks the reflection captures that can reach each screen tile,
  on the GPU.
- `viewer/medial_axis_overlay.h`: A debug overlay of the baker's medial axis report.
- `viewer/object_preview_lighting.h`: Optional Forward+ shading registered with the general object
  viewer.
- `viewer/object_preview_shader_source.h`: Neutral and enhanced object-preview lighting source
  shared by the viewer and build recipes.
- `viewer/probe_lighting.h`: The probe lighting of the viewer and the game: the baked probes on the
  GPU and the GLSL that samples them.
- `lighting/probe_bricks.h`: Perfect spatial hash of occupied GI bricks and their candidate lists.
- `viewer/probe_sphere_culling.h`: Resident diagnostic spheres and GPU-generated visible instances
  and draw arguments.
- `viewer/probe_texture_upload.h`: Shared device-format validation before direct uploads of
  compressed probe assets.
- `viewer/probe_volume_overlay.h`: Player-containing nominal probe boxes, independent of the
  camera's lighting selection.
- `viewer/scene_lighting.h`: The enhanced renderer's lighting of a level, registered with the
  scene's lighting hook (polaris/features/scene/level_lighting.h): the probe lighting (probe_lighting.h) and the
  early lighting (early_lighting.h) of one LevelScene, behind the calls the level renderer makes.
- `viewer/shader_sources.h`: Source composition inputs shared by runtime lighting and the CPU-only
  shader compiler.

### game/

- `game/scripted_moby_colour.h`: The colours the game's scripts write to mobys (a flash, a lit
  target), so the enhanced lighting keeps them instead of replacing them with baked light.

### The other directories

Their READMEs list their headers: [lighting/](lighting/README.md), [fsr3/](fsr3/README.md),
[asr/](asr/README.md), [tools/baker/](tools/baker/README.md) and
[tools/water/](tools/water/README.md). The sections after Further reading describe each feature.

## Depends on

`enhanced` sits in layer 5 of [port/tools/layering/rules.tsv](../../tools/layering/rules.tsv): it may
include `scene` and the modules below it (`renderer`, `materials`, `assets`, `platform`, `runtime`,
`common`). Its CMake libraries are `openrac_lighting`, `openrac_probe_scene`,
`openrac_enhanced_viewer`, `openrac_enhanced_textures`, `openrac_fsr3` and `openrac_asr`, and, for
the baker, `openrac_probe_bake`, `openrac_interior_inference` and the program
`openrac-enhanced-baker`. Third-party: Embree 4 (the baker only), LZ4 1.10.0
(`cmake/BakeLz4.cmake`), Arm's astc-encoder and Compressonator's BC6H encoder
(`cmake/ProbeCompression.cmake`), AMD's FidelityFX SDK (`cmake/Fsr3.cmake`) and Arm ASR
(`cmake/ArmAsr.cmake`).

## State and threads

The program that draws owns the enhanced passes. `SceneLighting` is registered with the scene's
lighting hook and owned by the `LevelScene`; `Gtao` with the renderer's ambient occlusion hook;
`Fsr3` by the frontend's graphics owner. They run on the render thread. One exception: the probe
lighting reads a level's bake on a `std::async` thread and uploads it on the render thread when it
is ready. The baker is its own program with its own worker pool
([tools/baker/](tools/baker/README.md)).

## Errors

Setup and draw calls return `Result`, or `false` with a message, and log the failure. A level
without a bake, or with one that does not match it, keeps the original lighting. File decoders
such as `decode_probes` throw on bad data. The baker logs each level's failure and exits nonzero.

## Configuration

The enhanced graphics settings ([docs/port/SETTINGS.md](../../../docs/port/SETTINGS.md)), and the
`OPENRAC_PROBE_*`, `OPENRAC_SHADOW_*`, `OPENRAC_WATER_*`, `OPENRAC_GPU_BAKE`,
`OPENRAC_TEMPORAL_UPSCALER` and `OPENRAC_ASR_QUALITY` variables listed in
[docs/port/DEBUGGING.md](../../../docs/port/DEBUGGING.md). CMake options: `OPENRAC_ENHANCED_RENDERING`,
`OPENRAC_FSR3`, `OPENRAC_ARM_ASR`, `OPENRAC_PROBE_BAKER` and `OPENRAC_BAKE_LZ4`.

## Tests

The programs in `tests/`, one per `*_test.cpp`, each named for what it checks: `probe_*` (probe
files, compression, sampling and the bake), `environment_*` (reflection placement and files),
`room_*` and `spatial_*` (placement fields), `interior_*`, `fur*`, `foliage*`, `water_*`, `gtao_*`,
`atmosphere*`, `bloom*`, `fsr3_*`, `motion_blur` and `asr`. Those ending in `_vulkan` or `_gpu` need
a Vulkan device. `enhanced_baker_cli` and `enhanced_baker_pipeline` run the baker on synthetic
levels.

## Further reading

The pages in [docs/](docs/): [probe GI](docs/RAC1_PROBE_GI.md), [sun
shadows](docs/RAC1_SUN_SHADOW.md), [Ratchet's shadow](docs/RAC1_HERO_SHADOW.md),
[atmosphere](docs/atmosphere.md), [bloom](docs/bloom.md) and [water](docs/water.md); and
[docs/port/RAC1_INTERIOR_INFERENCE.md](../../../docs/port/RAC1_INTERIOR_INFERENCE.md).

## Integration

GTAO (`renderer/gtao.h`) implements `port/polaris/features/effects/ambient_occlusion.h`, registered in
`game/common/frontend/world.cpp`. It uses `port/polaris/core/settings/gtao_settings.h` and builds with its
shaders in `openrac_renderer`.

The Enhanced menu's hierarchical-depth checkbox enables up to four min/max depth levels
for distant GTAO samples. They use one RG32F texture buffer with separate graph ranges.
Near contacts, silhouette refinement and depth discontinuities keep full-resolution samples.
`gtao_hi_z` is saved independently and defaults off. The hierarchy is built only when enabled;
changing it needs no restart or rebake.
Separate shader variants remove hierarchy sampling code when the option is off.

On Vulkan, the provider declares the single-sample depth/normal prepass boundary and the
hierarchy, horizon and filter passes through the frame planner. MSAA resolves keep their
graph and feed resolved inputs into GTAO.

`viewer/scene_lighting.h` implements `port/polaris/features/scene/level_lighting.h`; register a `LevelScene`
through `lighting::use_scene_lighting`. Loader and baker share explicit emission definitions
in exported `probe-emission.json`.

Shared integration and core Vulkan optimisations stay in `port/polaris/core/` and
`port/polaris/features/scene/`. Editor bake inputs live in `extractor/enhanced/`.

Texture upscaling and its 64 MiB cache live in `renderer/texture_upscale.*`.
Edge-aware mode combines 2x colour reconstruction with conservative directional
debanding during cache creation.
The normal texture pool accepts an optional `UpscaledTextureColours` provider; it
keeps original alpha/mip sampling and notifies the provider when source textures
are retired. Only the enhanced texture library depends on the Vulkan copy helper.

## Ratchet fur

Enhanced graphics > Diagnostics > Ratchet fur view shows the authored coverage mask or
UV growth directions with arrows. Detail normals shows the shaded surface orientation.
Developer settings > Material Studio controls shared material
definitions. Choose Lit, Glass Lit, Lit Fur Surface, Lit Wet Fur Surface, Lit Foliage, or Original.
The `ratchet-coat` material uses Lit Wet Fur Surface. Save writes the local JSON
overlay; coverage and groom assets remain separate. See [Materials](../../materials/README.md).

The optional Geometry (prototype) controls add a short shell coat to the verified player fur
surface. It is off by default. Coat length is a fraction of the bind-pose body's largest extent;
layer count, strand density and distance fade apply live. Shells follow the existing joint palette,
flatten when wet and use the same cutout coverage in colour and motion rendering. They retain the
body's shadows; individual hairs do not cast additional shadows. Silhouette fins are not included.

Short strands are generated deterministically along the groom into a mipmapped 512-square
RGBA8 data texture. RG stores signed UV slopes around byte 128; B stores low-contrast strand
variation around the same neutral value. World-position/UV derivatives carry those slopes through
skinning, mirrored UVs and scale. Minification, distance and grazing-angle fades suppress unresolved
detail. Wetness reduces the surface detail. FP16 handles bounded amplitudes and grain; derivative
frames and normal reconstruction remain FP32.

Fine normals affect direct material lighting and the existing wet coat. Shadow comparisons,
probe bias, cached GI and prepass normals retain the smooth surface. Subtle colour grain keeps
some texture under flat indirect lighting. Original rendering keeps its own material path.

The fur lighting adds a broad anisotropic dielectric highlight along the groom and a restrained,
warm forward/wrap scattering response. It uses the existing directional sets and eight point lights,
with the same light blending, sunlight override and point falloff. Added directional lighting uses
the full shadow visibility without the legacy diffuse floor. Local prefiltered reflection captures
supply indirect highlights through a groom-dependent lookup normal; the BRDF retains the original
shading cosine. Cached GI supplies warm scattering across the coat and a dielectric reflection
fallback where captures are absent. This remains light-driven in shade and interiors, without an
unshadowed sun contribution or a constant ambient glow. It adds no GI or shadow lookup, but samples
the existing reflection atlas on fur. Wetness reduces the dry-fur response.
The implementation uses the [anisotropic GGX equations](https://google.github.io/filament/Filament.html#materialsystem/anisotropicmodel),
with FP32 frames, distributions, visibility denominators and HDR accumulation; bounded Fresnel,
scattering and tint calculations use FP16 where supported. Static world shader variants exclude
the fur declarations and functions entirely. The surface material approximates a short coat;
the optional shells add strand geometry without modelling transport through the body.

[`lighting/profiles/rac1/fur.json`](lighting/profiles/rac1/fur.json) labels fur triangles in the
verified body material, grouped by UV island. Groom directions use +U right and +V down. Small
UV polygons refine the groom and exclude the nose and claws in original atlas pixels. The profile
covers fur on the head, ears, arms, torso, feet and tail, excluding eyes, nose, mouth, teeth,
claws and equipment. Directions are an initial atlas-space groom; shared and mirrored UVs still
can be refined independently of the strand texture.

At load, `renderer/fur_map.cpp` generates an RGBA8 map: R is coverage, GB is a signed unit UV
direction multiplied by coverage and encoded as `0.5 + 0.5 * direction`, A is 255. No game pixels
are stored in the profile. Game identity, body class, material, atlas dimensions, vertex/index
counts and a UV signature must match. Overrides and unknown layouts opt out. A static vertex
selection excludes non-fur islands; two texels of map padding prevent bare UV seams without
spilling onto equipment. Shared vertices between fur and excluded islands are refused. The range
and live-palette checks exclude attachments, other materials and UI copies. Diagnostics are
session-only and default off.

## Thin glass

In enhanced mode, the verified NTSC-U Veldin and green ships have panes fitted to their animated canopies.
Select the canopy surface in Material Studio to edit reflections, clear transmission and its linear RGB tint.
The RAC1 game profile owns the verified fits. PAL retains retail geometry; NTSC replacement meshes
receive panes only when their complete layout matches.
See [materials](../../materials/README.md) for shared editing and saved overrides.

## Foliage

Enhanced Vulkan supports reviewed thin-leaf materials through `material-overrides.json`. Texture-content hashes select materials; ordinary cutouts,
trunks, metal and blended effects retain their existing response. The initial shared rac1
profile covers nine Novalis leaf/fern textures. Fresh PAL and NTSC exports copy that profile;
automatic bake preparation refreshes existing exported profiles. Replacement artwork opts out
unless explicitly reviewed.

Thin-sheet diffuse transmission shares energy with surface diffuse reflection. The original
paint supplies transmitted hue; Beer-Lambert absorption uses an authored optical thickness.
Rough GGX supplies dielectric highlights (F0 0.04, 25% wax coverage to preserve painted colour). Directional and Forward+ point/spot lights
use the existing light bank. Early-lit and fast blended leaves reuse front-side shadow visibility
on both sides. The full per-fragment path uses light-facing shadow bias on backlit leaves and
keeps external blockers. Local lights retain their existing unshadowed policy. Alpha, depth, mesh
positions and the original texture are unchanged. No extra render target or texture is added;
four bounded controls occupy two packed words in the GPU material record. The 144-byte record
also carries shared optical controls so changes in finish do not split compatible draw batches.

Rules match `texture_rgba_sha256` and original cutout eligibility. Optical properties are
`foliage.transmission` (0-1), `foliage.thickness` (0-4), `foliage.normal_bend` (0-1) and
`surface.roughness` (0.35-1). The hash covers little-endian dimensions then top-row-first RGBA8,
independently of PNG compression. Fern/clump selections use zero bend. The unified material
inspector previews, saves and resets these values; runtime-only changes preserve probe bakes.
Legacy `foliage-materials.json` exports remain readable during migration.

Front-side indirect light keeps the existing GI/AO path. Backside indirect transmission,
coloured transmitting shadows and diffusion through thick tissue are not modeled. This is
surface shading, not a screen-space blur or a change to baked transport. Run the synthetic
`foliage` and `foliage_gpu` CTests for identity, parameter, optical and shadow checks.

## Normals

The shared prepass writes smooth view-space normals for early GI and GTAO. Depth supplies
positions/horizons, never reconstructed normals. Colour passes read cached GI/shadows and use
smooth normals for direct light, with consistent skinning, scaling and camera-facing orientation.
Early lighting blends the same four cache cells for indirect light and shadow visibility.
On Android, a compute pass reconstructs this lighting for each pixel of the depth/normal
prepass. Opaque colour passes read the packed result; translucent surfaces and views without
a resolved cache retain surface-aware interpolation in the fragment shader.
The indirect-only debug view samples probes per fragment so gaps in coverage appear black.
Invalid normals use a neutral fallback. Raster derivatives only orient normals to visible
triangles; grazing-angle constraints prevent flips beneath surfaces and GTAO self-occlusion.
No extra normal texture is needed.

The prepass uses RGBA8 normals (four bytes per render pixel), with matching depth and MSAA
coverage. It preserves the existing sky/background and reuses depth for world colour.
Original rendering retains the minimal depth-only path. Probe formats and bake transport
are unchanged.

## Probe coverage

In **Enhanced Developer Settings > Diagnostics**, toggle **Probe coverage** to view sparse coverage
in cyan, dense coverage in green and uncovered surfaces in magenta. The toggle applies for the
current session.

## Main directional light

Open **Enhanced Developer Settings > Lighting & shadows > Main directional light** to override
the primary light's direction or linear RGB colour. Both controls update live. The colour applies
to direct lighting, including water highlights and atmospheric scattering. Baked indirect light,
reflection captures and the original vertex colours still contribute to the level's appearance.

## Gameplay rim lighting

Gameplay rim lighting uses cached GI colour and smooth normals, fading toward front-facing
surfaces within a brightness cap. It uses the cache's ambient estimate where local probe coverage
is missing and requires no extra probe samples or render targets. Ratchet, attachments, pickups,
crates, enemies, NPCs and tool targets use the class list in `port/game/rac1/gameplay_lighting.h`;
Going Commando's identified ones (Ratchet, the vendor, crates, the ammo pickup) are its profile's
(`port/game/rac2/profile.cpp`).
Enhanced Settings toggles it; Advanced saves live strength/falloff controls. Higher falloff
narrows the edge. Reflections stay separate from diffuse texture/vertex tint, including chrome
overlays such as Clank's, keeping dark materials readable.
Optional Rim shadow lift in Advanced brightens rims in dim surroundings. It applies a shared
linear RGB gain `clamp((max(luminance / 0.18, 0.000001))^(exponent - 1), 1, maximum_gain)` before
the existing rim brightness limit. This preserves RGB ratios and leaves zero GI black.
The default exponent is 0.09 and maximum gain is 7.10; lift is on by default. Exponent 1 or maximum
gain 1 reproduces the unlifted rim. Lighting brighter than 18% linear grey is unchanged.

Level exports preserve authored normals for terrain, ties, shrubs and mobys. Older exports
flattened terrain and static meshes, so re-extract those levels to restore smooth shading.
Changed mesh files require a matching probe bake under the existing source-fingerprint checks.

## Water

Novalis (NTSC-U and PAL) [enhanced water](docs/water.md) prepares `water.bin` and `water.mesh`
beside the manifest during lighting preparation. The bake stores banks, rest heights,
dense mesh and outlets. Compute adds Ratchet's ripples and bank reflections; cached
lighting preserves the painted blue textures.

## Unshadowed local lights

Enhanced Vulkan uses Forward+ for point and spot lights. The original eight game slots and up to
4096 authored lights share a table; each 16x16 tile stores complete bitmasks without truncation.
Opaque receivers use the prepass depth range. Transparent and MSAA receivers use
depth-independent masks; secondary cameras and offscreen compute receivers evaluate all lights
when masks do not match. Light tables below 16 entries bypass compute culling. Directional and
Ratchet shadows are unchanged; local lights do not cast shadows or contribute to baked GI.
Native point lights remain available to enhanced material fallbacks without probe data.
Volumetric lighting still uses the original point-light bank.

The authoring entry point is
`lighting::SceneLighting::set_local_lights(span<enhanced::LocalLight>)`. It copies a complete
level-local snapshot safely from the authoring thread, applied at a frame boundary. Positions
and ranges use game world units, RGB is nonnegative linear radiance, intensity multiplies RGB,
and spot angles are inner/outer half-angles in radians (`0 <= inner <= outer < pi/2`). Direction
points outward from the spotlight and is normalized on upload. Built-in and authored surface
lights share a soft inverse-square-shaped attenuation with a fourth-power range window. It
retains the original brightness at half range and fades to zero with zero slope at the original
radius. Spots add a smooth cosine transition between their cones; equal angles select a hard
cone. Invalid snapshots return a descriptive error and preserve the previous lights. Level
release clears authored lights.

FP16 remains enabled for bounded shading weights and material responses. Do not narrow authored
HDR radiance to FP16: values above 65504 overflow, and an infinite colour multiplied by a zero
lighting weight can produce NaNs. Authored radiance, accumulation, positions and culling stay
FP32; the GPU regression includes an extreme HDR light and a back-facing receiver to guard this
boundary. Very bright lights may still expose FP16 weight quantisation or loss of tiny
contributions. If banding appears, investigate those bounded weights before widening the whole
renderer to FP32.

`set_local_light_reference(true)` selects the all-light reference for tests and profiling; it
defaults off.

`local_lights` checks CPU/GPU attenuation, full masks, overlap, transparent receivers and view
changes. Run `local_lights_test --benchmark` for warmed all-light versus tiled GPU timings at
several counts. These synthetic scenes measure culling/shading cost, not a full gameplay frame.

### Object light authoring

This work-in-progress feature is compiled out by default. Configure with
`-DOPENRAC_LIGHT_AUTHORING=ON` for the **Enhanced graphics** foldout in
**Developer > Object Viewer** and runtime attached-light profiles. The general viewer and
existing Forward+ lighting remain available without it.

Add point/spot lights and edit colour, intensity, range, cones and move/rotate/range gizmos.
Lights can attach to the object root or a named bone. Reparenting preserves placement;
**Move to bone origin** clears the local offset. Attachments follow the displayed bone pose.
The preview uses production Forward+ with neutral fill, original textures, alpha and emission;
it omits level GI, reflections and per-light shadows. Unsaved edits affect only the preview.

**Save profile** applies additive lights to every instance of that object type, including
emitters outside the camera. Shared definitions live in
`lighting/profiles/<game>/object-lights.json`, copied into every level export and standalone
bundle. Export-root and traditional level overrides can supply the same file; active mod roots
have highest priority. The viewer displays its save destination. Drafts are per destination and
object type; Reload discards only the selected object's draft. Save merges other definitions
and atomically replaces the file; failure retains the previous file.

Version-1 JSON contains an `objects` map keyed by scene layer and model name, such as
`mobys/<model>.glb`; terrain keys also include the level. Each light has `name`, `type`
(`point`/`spot`), `bone` (empty for root), `enabled`, `position`, `direction`, `colour`, `intensity`,
`range`, `inner_angle` and `outer_angle`. Position/direction are object/bone local, range is in
game world units, and cone angles are radians. Only authored metadata is saved.

`object-viewer.json` in the working folder exposes the selection, pose, camera, visible controls
and optional lights to diagnostic tools. `OPENRAC_OVERLAY=object-viewer` opens it in developer mode.

### Lighting graph

Vulkan early lighting, Forward+ light masks, reflection-probe masks and diffuse-probe
shortlist/tile selection declare their inputs and output ranges to the frame graph.
The existing kernels and selection rules are unchanged, including secondary-camera
shortlists and translucent masks. The graph orders producer writes and later reads
on the existing command buffer.

Hi-Z remains optional and off by default.
