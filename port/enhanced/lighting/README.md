# Baked probe lighting

Probe GI requires Vulkan, enhanced rendering enabled at startup and a verified level bake.
Otherwise original lighting applies and Enhanced controls are disabled, retaining saved settings.
Core Vulkan optimisations work in either mode. Interiors can still be too dark.
Enhanced scenes also share [atmosphere and fog transport](../docs/atmosphere.md).
See the [probe baking tools](../tools/baker/README.md) for pipeline details.

It is not the code that draws the probes (`viewer/probe_lighting.h`, in [the enhanced
README](../README.md)) or the baker program ([tools/baker/](../tools/baker/README.md)).

## Interface

- `bake.h`: The lighting baker's interface: the scene it bakes (triangles, textures, materials), its
  settings, and the calls that bake probes and environment captures.
- `bake_alignment.h`: Offline probe alignment within fixed coverage bounds, before individual
  relocation.
- `bake_integration.h`: Portable offline integration kernel; no Embree or platform-specific vector
  types.
- `bake_lz4.h`: LZ4 compression of baked lighting assets, and the reader that loads an asset whether
  it is compressed or not, with size limits on both.
- `bake_material.h`: Alpha-only material queries shared by traversal and emitter sampling.
- `bake_math.h`: Shared arithmetic for offline scene, material and transport code.
- `bake_output_queue.h`: Bounded asynchronous output work with caller-owned, submission-ordered
  diagnostics.
- `bake_scene.h`: Embree acceleration shared by the offline level bake.
- `bake_transport.h`: Deterministic two-sided transport and occupancy for offline probes.
- `bake_workers.h`: Persistent offline workers shared by GI grids and environment capture stages.
- `embree_device.h`: The configuration every Embree device of the offline baker is made with.
- `environment.h`: GPU-ready reflection faces, GGX levels and their spatial influence boxes.
- `environment_bake.h`: Static reflection capture after the final diffuse GI assets have been
  verified.
- `environment_filter.h`: Seam-aware GGX reflection filtering and the matching split-sum BRDF
  integral.
- `environment_floor_map.h`: The floor map of the environment bake: the supported floor samples
  where reflection captures may stand, grouped into connected spaces.
- `environment_gi.h`: The GI that reflection captures sample: a spatial lookup over the decoded GI
  volumes, with coarse bins that limit which regions the CPU scores.
- `environment_neighbourhood.h`: Floor distances between reflection captures and their receivers,
  with collision-checked shortcuts through open space, and the receiver assignment built on them.
- `environment_placement.h`: Places the reflection captures of a level on its supported floor.
- `environment_placement_internal.h`: The environment placement's shared helpers: receiver heights,
  line-of-sight and clearance tests, and the box a capture covers.
- `environment_probe_merge.h`: Reflection capture merge policy and its borrowed placement inputs.
- `environment_probe_merge_internal.h`: Reflection capture replacement state, shared only by the
  offline placement implementation.
- `environment_water_internal.h`: Joins the reflection receivers generated over water to the floor
  graph they can be reached from.
- `gpu_transport.h`: Probe transport on a Vulkan ray-query device, with the CPU baker's paths and
  random sequences.
- `interior_inference_internal.h`: Private collision queries shared by floor sampling and
  enclosed-air propagation.
- `interior_lights.h`: Bounded offline lighting sources inferred from labelled interior floor
  samples.
- `interiors.h`: Interior inference for the lighting bake: the collision triangles, the level's
  transitions and light sources, and the indoor cells and regions found from them.
- `object_lights.h`: Per-object additive lights, shared by the authoring viewer and gameplay.
- `parallel_each.h`: Deterministic parallel loops for planning stages that write one slot per index.
- `probe_astc.h`: Owned ASTC HDR encoder reused across independent tiles and images on one worker.
- `probe_astc_constraints.h`: Worker-owned interpolation constraints for paired ASTC probe borders.
- `probe_atlas.h`: Writes the header of a probe atlas asset, the layout the GPU reads probe planes
  in.
- `probe_bc6.h`: Offline BC6H tiles with a shared endpoint palette for octahedral border pairs.
- `probe_compression_tile.h`: Shared bordered-tile addressing for both offline HDR encoders.
- `probe_density.h`: Offline simplification against full-density directional lighting and
  visibility.
- `probe_depth.h`: Local mean/spread decoding shared by CPU asset checks and legacy ASTC upload
  fallback.
- `probe_depth_encode.h`: Offline local mean/spread packing; native RG16 UNORM channels are the
  default.
- `probe_field_sampling.h`: Bounded receiver batches shared by adaptive reference sampling and
  candidate-field comparison.
- `probe_fit.h`: Searches for the rotation of a probe grid that best fits a set of points.
- `probe_regions.h`: Probe regions: the selector that picks the dense probe grids near the camera
  each frame, and sampling that blends the grids a receiver falls in.
- `probe_texture.h`: GPU texture formats shared by probe files, CPU verification and GPU uploads.
- `probe_texture_encode.h`: Offline HDR encoding; encoded planes remain directly uploadable by the
  game.
- `probes.h`: Light probes: the grid frame, one probe's stored light, the probe volume asset, and
  the CPU sampler that the GPU shaders match.
- `room_backbone.h`: The backbone of a room layout: one hub per open area joined by its entrance
  routes, and the repair of gaps in its floor.
- `room_distance_field.h`: The horizontal distance from a point to the nearest wall, and the field
  of those distances over a room's floor.
- `room_layout.h`: Bounded playable space and an unsigned-distance-field medial graph.
- `spatial_link_tiles.h`: Storage for the spatial watershed's link records, kept on disk so large
  levels fit in memory.
- `spatial_placement.h`: The spatial placement of a level's lighting volumes: the watershed field,
  the GI and reflection volume plans fitted to it, and the reflection captures placed in it.
- `spatial_volume_fit.h`: Fits GI and reflection volumes to the basins of the spatial watershed,
  within the format's volume and probe budgets.
- `spatial_watershed.h`: The watershed of a level's open space: cells, links, basins and the portals
  between basins, used to place lighting volumes.
- `surface_coverage.h`: Two-sided collision coverage expansion used before dense-region
  partitioning.
- `surface_coverage_internal.h`: Private two-sided coverage queries; the immutable BVHs outlive
  every seed flood in one request.

## Depends on

`common`; `scene` and `enhanced/renderer` for the object lights (`object_lights.h`); and the
Vulkan backend's command recording for the GPU bake (`gpu_transport.cpp`). Its CMake libraries:
`openrac_lighting` (the probe and reflection files, read by the game), and, built with
`OPENRAC_PROBE_BAKER`, `openrac_probe_bake` and `openrac_interior_inference` (the bake).
Third-party: Embree 4 and threads for the bake, LZ4 for the files, Arm's astc-encoder and
Compressonator's BC6H encoder for compression, and Vulkan with glslang for the GPU bake
(`OPENRAC_GPU_BAKE`).

## State and threads

The file readers keep no state: the caller owns what they return, and the game calls them on the
probe lighting's read thread. The bake runs on the persistent worker pool of `bake_workers.h`,
owned by the baker; each bake stage borrows its scene and settings for the call.

## Errors

The file readers and most bake stages throw `std::runtime_error` with the reason. The worker pool
and output queue return `Result`. The baker catches the error and logs it with the level.

## Configuration

Each level's `probe-bake.json` ([Level settings](#level-settings)), the baker's options
([Bake a level](#bake-a-level)), and the `OPENRAC_PROBE_*` and `OPENRAC_GPU_BAKE` variables in
[docs/port/DEBUGGING.md](../../../docs/port/DEBUGGING.md).

## Tests

The `probe_*`, `environment_*`, `room_*`, `spatial_*` and `interior_*` tests in
[tests/](../tests/), and the Python checks in [Checks and references](#checks-and-references).

## Further reading

[Probe GI](../docs/RAC1_PROBE_GI.md) and
[interior inference](../../../docs/port/RAC1_INTERIOR_INFERENCE.md).

## Build

`OPENRAC_ENHANCED_RENDERING` builds in by default; the `enhanced` preset uses release settings
in a separate folder. Enable it through Mods > **Enhanced graphics**, `enhanced_rendering = 1`,
`OPENRAC_ENHANCED=1` or `OPENRAC_PROBE_GI`. It is off at runtime by default; OpenGL uses original lighting.

`python3 tools/build_port.py --probe-baker` statically links pinned Embree 4 into
`openrac-enhanced-baker`, as shipped by the launcher, without separate Embree/TBB libraries.
Alternatively use `-DOPENRAC_PROBE_BAKER=ON` with an installed Embree 4; Windows needs its DLLs
on PATH. Python needs no extra packages; the game does not use Embree.

## In the launcher

Mods > **Enhanced graphics** selects Vulkan for the current disc and runs `probe-bake`
on first use and after re-exporting levels:

```sh
openrac-enhanced-baker --bake-all --levels-dir <levels> \
  --output-dir <data>/probes/<version> --jobs 0 --update
```

`--jobs 0` admits up to one level per four available bake threads. One native process shares its
tracing workers across admitted levels; estimated scene reservations are capped by half physical
RAM, or `--memory-mib`. This controls admission rather than enforcing a hard resident-memory cap.
`--update` compares exports, level format, baker and options against `openrac-bake.json`, replacing
stale data only after verification. The game uses `--probes <data>/probes/<version>` to load
`level_NN/sparse.orpg`; missing/currently invalid bakes retain original lighting.

## Bake a level

After extracting your own disc, run from the repository root:

```sh
openrac-enhanced-baker --bake-all \
  --levels-dir build/native-ntsc-data/port/ntsc \
  --output-dir build/probe-gi/new-batch --jobs 1
```

Use a fresh output directory outside the source level. Settings, emission and planning feed one
native process, which expands enclosed coverage with two-sided collision rays and shares its
converted scene/Embree data across all grids. Registration waits
for every file's readback, runtime-rounding and sparse-grid comparison checks. Source changes
before loading, after planning or after baking abort the batch.

Failures retain logs without registering partial results; existing batches stay intact. Restart
running games to load new data. `batch.log` contains diagnostics; each probe file has a `.txt` report.
Automatic bakes record the launcher version and compiled baker version/commit in `probe-bake.log`
and each level's `batch.log`. CLI runs without a launcher report its version as unknown.

Outputs include `sparse.orpg`, `region-NNN.orpg`, `sparse.orpg.regions.json`,
planning reports, logs and `bake-result.json` with format/bake versions.
`--rays` and `--bounces` set quality for the whole batch.

Clustering caches eligible pair scores in a priority queue, recomputing only changed pairs.
Stable IDs preserve best-first ties; generations reject stale entries without changing bounds,
source assignments or coverage checks.

To bake every exported level in one version, use a fresh output root:

```sh
openrac-enhanced-baker --bake-all \
  --levels-dir build/native-ntsc-data/port/ntsc \
  --output-dir build/probe-gi/all-levels --jobs 0
```

Each `level_XX` uses its own settings. Automatic admission shares the worker pool; failures retain logs and
allow remaining levels to continue. `bake-all-result.json` records results; any failure returns
nonzero. `--dry-run` lists levels without writing. Options include `--rays`, `--bounces`, `--compression`, `--memory-mib` and `--threads`.

`--threads N` sets the native compute-worker budget: 1 serialises pool work, 0 selects automatically.
Workers share acceleration data and preserve bytes/identity.
Whole-field GI validation uses the same workers, with ordered error reduction and bounded comparison buffers.
`probe_bake_parallel_test --benchmark` checks equality and timing with one, two, four and automatic
threads on synthetic data, without launching the game.

The default is 256 primary rays and 256 independent emitter samples per probe. A level profile
(`rays`) or `--rays` can raise the sample count.

Finite emissive surfaces and ceiling rectangles use multiple importance sampling: explicit light
samples share power-heuristic weights with primary sphere rays and cosine-weighted bounce rays.
Point lights retain their full discrete contribution. A separate Embree tree finds transparent
ceiling emitters without changing occlusion, relocation or distance moments. Mesh emission uses
geometric normals and the same texture and room gains as explicit sampling. Older bake revisions
require regeneration.

Embree separates opaque/cutout geometry. Unit-alpha opaque textures skip callbacks at cutoffs
up to 0.5; other cutouts filter bilinear alpha during traversal. Zero-alpha textured triangles
are omitted only for positive cutoffs. Untextured acceptance, materials and emitter order stay intact.

Sunlight and emitter visibility use occlusion queries that stop at the first
accepted blocker. Sun rays are unbounded; emitter rays end just before the
sampled light. Transport and probe placement still use closest hits. Each
primary ray shares its first hit between GI and distance moments: transport
stays unbounded, while moments clamp distance to the grid's visibility range
(normally 1.5 times the cell diagonal).

Exports need `bake-inputs/`. Re-extract older exports or pass
`--disc <owned-local-disc.iso>` for planning. Gaspar lava also needs exported
overlay/core inputs or a prepared legacy surface. Keep inputs and bakes local
and untracked; PAL and NTSC need their own exports.

## Level settings

`probe-bake.json` overrides defaults; only `"version": 1` and changed values are needed.
The CPU baker defaults to adaptive sampling with 64 to 512 primary rays, split visibility,
progressive Sobol directions and nearby mesh-light sampling. It checks convergence after
64, 128 and 256 rays. Once lighting converges, the remaining rays trace first hits for
visibility. Set `rays` in the profile or pass `--rays` for a fixed budget with global
light sampling. GPU probe baking requires a fixed budget. At runtime, `OPENRAC_PROBE_RAYS`
selects the fixed budget to verify.
The [example](../tools/baker/probe-bake.example.json) lists defaults. Delete it and any mod profile
to reset. CLI/runtime overrides win; `--print-profile` shows resolved settings. Baking never edits
the profile: retain it as an input record and rebake sparse/dense together after input changes.

`sunlight_direction` normalises a world-space travel vector, e.g. `[0, 1, -1]` points downward
toward +Y (Z is height). Zero/nonfinite vectors fail; omission or `null` keeps authored directions.
Runtime direct sun, cascades, grounded Ratchet shadows and baked sun bounces share it. Fill and
airborne shadows retain their directions. Rebake after changes.

The [Novalis NTSC profile](profiles/rac1-ntsc/level_01/probe-bake.json) sets sky intensity 0.5,
sky weight 0.3, sunlight direction and 8/3-unit dense spacing, two-thirds of the standard 4 units.
The PAL profiles (`profiles/rac1-pal/`) start as copies of NTSC-U's: the levels' classes, textures
and coordinates are expected to match; check a PAL bake before tuning them apart.
Going Commando (NTSC-U) bakes with the same defaults; its level profiles set the scene strategy
where there are no floor anchors and `light_set` where the scenery takes another directional set
than 0. Its exports carry
their gameplay copy from format 17 (`bake-inputs/gameplay.bin`, tag `rac2-v1`): the planner and
interior inference read its environment transitions (header word 0x84, records as RAC1's) and light
bank (0x04) through `assets/world/gameplay.cpp`, and seed local grids from the placements of the
classes in [`profiles/rac2/moby-seeds.json`](profiles/rac2/moby-seeds.json). Its emission catalog
(`profiles/rac2-ntsc/emission-materials.json`) and fur profile (`profiles/rac2/fur.json`) are its
own; it has no water profile, and its liquids (lava) have no bake input. Its flights (levels 95 to 98) have no collision and bake
one coarse grid over the scene.

In Dobbo Orbit, the baker uses the exported gameplay data to identify the ties and shrubs
owned by destructible buildings. It omits those pieces from baked GI and reflections so
the ground receives bounce light after a building is destroyed. Older Dobbo Orbit bakes
need to be regenerated. Re-export the level first if its gameplay file is missing.

Export copies `profiles/<game>-<version>/level_NN/probe-bake.json`; launcher bundles include these
profiles. Baker/runtime read the exported copy without a checkout. Missing profiles use defaults.
Re-export and rebake after tracked settings change. Profiles contain no extracted meshes/bakes.

| Setting | Default |
| --- | --- |
| Placement strategy | `gameplay` |
| Sparse / dense spacing | 256 / 4 units |
| Probe map | 6x6 texels, 8x8 with border |
| Rays / bounces | 1,024 / 3 |
| Sky intensity / sky colour weight | 1 / 0.7 |
| Sunlight RGB scale | `[1, 1, 1]` |
| Sunlight direction | Authored light sets |
| Terrain vertex albedo | `true` |
| Terrain vertex albedo strength | `0.5` |
| Distance exponent / inside fraction | 32 / 0.75 |
| Relocation | 4 attempts within 45% of minimum spacing |

`sunlight_scale` multiplies primary sun RGB in runtime lighting and baked
bounces; each channel accepts 0 to 4. Equal channels change strength without
changing colour. `terrain_vertex_albedo` keeps authored terrain lighting as a
material tint for the bake and for terrain paths that use the tint. Both settings require a rebake.

`"strategy": "scene"` selects one coarse GI volume around all baked geometry and initial moby
receivers, padded by one cell. It uses `sparse_spacing` and the normal lighting, emission,
relocation and visibility settings. It skips gameplay seeds, local volumes, ceiling-light
generation and floor-based reflection capture placement, even if those features are enabled
in other profile fields. Background scenes use this strategy. Sky-only scenes without static
geometry produce a verified empty result because they have no surfaces to light.

The default `"strategy": "gameplay"` uses floor-seeded placement. The optional `regions`
section in `probe-bake.json` controls its local probe placement:

```json
{
  "version": 1,
  "regions": {
    "enabled": true,
    "coarse_bounds": "local_regions",
    "coarse_padding": 128,
    "padding": 8,
    "vertical_padding": 4,
    "max_probes": 4096,
    "max_regions": 1024,
    "no_moby_seeds": false,
    "no_geometry_coverage": false,
    "geometry_max_rise": 32,
    "geometry_padding": 3
  }
}
```

Only `version` is required. Coarse allocation uses local-region bounds plus 128-unit padding,
snapped outward; `"scene"`, or no local regions, uses scene bounds. Tracing remains unbounded.
`regions.enabled: false` selects sparse-only; space levels can widen sparse spacing.

Seeds include lighting volumes, markers, crates, bolts, pistons and enemies, covering piston
travel/jump clearance. Airborne markers use separate ground/actor bands; known piston travel
stays continuous. Height-preserving merges before/after classification keep taller regions
from expanding lower neighbouring footprints.

Indoor cells need walkable support, mostly overhead coverage and walls in five of eight
directions within 32 units. They extend to the first ceiling with at least one probe cell of
surface support. Connected growth can fill marker gaps within the seed's floor-height band,
checking walls. Outdoor/unresolved seeds keep their heights; roof-only overhangs do not qualify.

Indoor/outdoor boundaries partition regions before bounded merging and overlapping budget splits.
Spacing, height/probe limits, 1,024 regions and 256 MiB remain fixed. Enclosure work is capped at
4,096 samples per seed. `geometry_max_rise` limits added height; higher ceilings report incomplete
coverage and missing ceilings stay unresolved. Classification changes neither transport/lighting
inputs nor creates lights from light-bank IDs.

`seed-plan.json` includes indoor and unresolved/outdoor sample counts,
connected cells added, height caps and sampling-cap diagnostics. Dense regions
are split with overlap. `seed-plan.json` records skipped seeds and limits;
enemy patrol routes are excluded. The all-level bake cache includes planner
scripts, per-level region/bake settings and emission/interior sidecars, so changes invalidate cached
layouts even when the native baker executable has not changed.
`seed_regions.py` can inspect or replace regions for an existing sparse bake, saving the previous list.

Use `regions.authored` for local volumes outside the automatic floor graph, such as a
swingshot path or a tall arena. Each entry takes `bounds` as world-space minimum XYZ then
maximum XYZ, and `spacing` as a scalar or XYZ. The baker aligns these bounds outward to
the specified probe spacing. Authored volumes are added to automatic coverage and count
towards the same region and per-volume probe budgets. Automatic floor fitting uses the
level's dense spacing independently of authored volumes.

The optional top-level `look_regions` list scales Enhanced diffuse lighting within world-space
boxes. Each box takes `bounds`, a `feather` in world units and a `diffuse_gain`. A gain of
zero can fade a shaft into darkness. Material emission is evaluated separately.

Enhanced direct lighting uses one main light across the level. A level's
`directional-lighting.json` enables its shared fill with `{"version": 1, "fill_light": true}`.
A missing file or `false` disables the fill by default. This runtime setting can be changed in
an existing export without rebaking.
In Enhanced Developer Settings, **Fill light** can use the level default or override it for the
session. **Custom shadow cascade allocation** lets the main light use one to four cascades and
the fill use zero to three, up to four in total. Set `"shadow_cascades": {"main": 4, "fill": 0}`
in `directional-lighting.json` to give a level its own allocation. With both lights on and no
authored allocation, the default is two main cascades and one fill cascade. Zero fill cascades
leaves the fill unshadowed. On ship levels, the local fill shadow needs a spare slot. Set
`"ship_shadows": false` for a fill-lit level that uses the regular character shadow path.
The renderer initializes both lights from the level's first authored set.
Optional `main` and `fill` objects set level defaults for `colour` (linear RGB, 0 through 1),
`intensity` (0 through 64) and `direction` (world-space ray travel). Use **Copy directional lights
JSON** in Enhanced Developer Settings to export the current values.
The developer intensity sliders multiply the level defaults. With a colour override active, the
slider scales the override colour directly.
Each light also accepts `shadow_distance` in world units from 16 through 1024. Without a level
value, the main light uses 256 units and the fill uses 128. Both distances can be overridden in
Enhanced Developer Settings and are included in the copied JSON when set.
The optional `directional_light_gains` object sets their `primary` and `fill` gains and enables
the authored backlight response. Its static receivers use directional lights and probe GI.
In-game colour overrides replace the corresponding profiled colour.

Use Classic captures as visual references only. Fix Enhanced lighting through probe placement,
baked light sources and, where appropriate, emissive materials. Do not blend Classic diffuse
lighting into Enhanced to match a reference. Review the resulting Enhanced bake from the
same camera and check adjacent surfaces for spill and leaks.

For authored fill, `area_lights` takes bake-only rectangles with a world-space `position`,
perpendicular half-edges `axis_u` and `axis_v`, and linear RGB `radiance`. The cross product
of the half-edges points toward the lit side. Geometry occludes these lights during the bake.

## Formats and compatibility

Only **file format 5, bake revision 5** is supported. Rebake older data.
Each texel integrates a regular 2x2 angular footprint, including emission.
Irradiance and distance moments combine the four directions before normalising.
The footprint softens visibility boundaries; thin walls can still leak.

Patterns cache by resolution/rounding mode; rotations and bounce/emitter directions stay
per-probe. Portable C++ integrates four texels together in unchanged accumulation order.
Exponent 32 uses repeated squaring, others `pow`; no SIMD library or fast-math flags are needed.

Upright grid frames rotate XY cell coordinates while rays and irradiance directions stay in world space.
Relocation is stored in the grid frame for direct GPU upload; CPU reference offsets are world-space.

Format 8 headers contain game/level identity, scene/settings hashes, colour/depth encoding and grid/atlas
layout. Values are little-endian; texture planes upload without repacking:

| Plane | Format | Contents |
| --- | --- | --- |
| Irradiance | BC6H, ASTC HDR 8x8 or R11G11B10F | E^(1/5), including map borders |
| Mean / spread | RG16 UNORM | 16-bit normalized mean and spread channels, including exact map borders |
| Metadata | RGBA16F | Total offset XYZ, validity and individual-relocation status |
| Depth ranges | RGBA32F per probe | Mean minimum, mean range, spread scale and ray-distance cap |

Volumes use rows of 64 probe tiles, with unused packed tiles zeroed. Runtime keeps
file bytes for upload/streaming; Vulkan still needs a staging copy. Inspection reports
count these padded GPU planes separately from the file header. CPU tools
can expand maps. Sampling blends sqrt(E), squares back to E and divides by pi
once for diffuse shading. Distances and biases use game units; Z is height.

The baker selects BC6H on supporting desktop Vulkan devices, or ASTC HDR 8x8 when
available. Irradiance needs ASTC HDR; devices with neither colour format keep R11G11B10F.
`--compression auto|none|bc6h|astc` overrides selection for validation. Device encoding is part
of cache identity; unsupported colour assets require a local rebake.

Each 6x6 irradiance map and its gutter occupies one 8x8 tile. BC6H shares endpoints and
paired indices across its four blocks. ASTC constrains decoded border pairs to at most 0.5%
linear RGB difference relative to source luminance (floor 0.0001). RGBA16F metadata is unchanged.
Reflection faces and roughness levels start on block boundaries; the 64x64 BRDF lookup remains a separate uncompressed plane.
Canonical 6x6 depth maps use an 8x8 RG16 UNORM tile with exact octahedral gutters: 256 bytes
plus 16 bytes of FP32 ranges per probe, compared with 512 bytes for raw RG32F moments.
A symmetric square-root mean curve and square-root spread curve preserve endpoint and small-variance
precision within each probe's fitted ranges. The shader inverts them with quadratic arithmetic.
Two hardware gathers supply the four mean/spread samples without bit unpacking.
The sampler applies the law of total variance in FP32 and bounds each tap's variance by
mean * (ray cap - mean). Version 6 raw moments and version 7 RG8/ASTC depth files remain
readable; noncanonical maps keep raw moments.

Reflection BC6H uses a bounded 0.2-quality endpoint search; ASTC uses the medium preset.
ASTC 8x8 can lose more directional colour detail than BC6H, especially near strong emitters.

Automatic emission matching hashes texture files on the shared bake workers with a 64 KiB read
buffer per worker. Floor matching uses sorted spatial queries, preserving the original nearest
floor tie-breaking and region height bounds.

GI and reflection colour compression shares the bake worker pool. Workers encode independent
8x8 tiles into fixed output offsets, keeping paired GI borders together. ASTC workers claim
one tile at a time to balance expensive searches, reusing their codec context across images.
Scheduling leaves encoded bytes and bake settings unchanged. Adaptive-density reference and
candidate compression uses the same shared workers.

New GI and reflection files use a streaming SHA-256 readback check before publication,
with file size checked first. Format and value validation uses the encoded bytes already in
memory. This avoids a second complete file buffer; it does not measure lighting quality.

## Bake lighting

Default sky light is `0.3 * primary directional colour + 0.7 * sky_intensity * sky`.
`sky_weight` changes that mix. Terrain, ties, shrubs and selected static mobys
block and bounce light. Moving objects receive GI without updating the bake.

Runtime and bake share emission textures and colours for lamps, energy
spheres, Orxon ooze/windows and Gaspar lava. `probe-emission.json` overrides
emission; ordinary prelighting is not emission. Animated liquids are averaged,
and prepared legacy lava takes priority to avoid double counting.

Export and standalone bundles include `probe-emission.json`. `static_mobys` permits reviewed
initial scenery meshes; manifest/placement `bake_static` flags take precedence. Animated meshes
stay excluded. Scalar `runtime_intensity` multiplies the whole texture, without masks or RGB tint.
The old `intensity` key is rejected: refresh old exports and rebake.

Optional `bake_intensity` overrides transport only, defaults to runtime intensity and bypasses
automatic interior boosts. Novalis mushrooms use runtime intensity 1 and bake intensity 4:
the rigid underside emits into the bake; the animated cap retains runtime emission.

Material catalogs also support constant mesh emission. A model and material slot can use a
measured linear RGB value for the bake, while the game still draws the original emissive
texture. See the [material configuration](../../materials/README.md#configuration) for the
texture and mesh modes, their cutout defaults, and the migration command.

Per-material `contrast` in `probe-emission.json` ranges from 1 to 4 (default 1). After linear
filtering/optional vertex tint, emission RGB gains `(luminance / 0.18)^(contrast - 1)` before
intensity. Higher values darken below-middle-grey emission and brighten highlights, preserving
hue, black, alpha and diffuse colour. Runtime/bake use the same curve; Novalis mushrooms use 1.5,
others 1. Rebake/reload after changes, e.g. `{"runtime_intensity": 1, "bake_intensity": 4, "contrast": 1.5}`.

The version's `material-overrides.json` catalog can identify reviewed PNG content by SHA-256,
independent of level and texture numbering. Export and bake preparation publish the material
catalog alongside a compatibility `probe-emission.json` sidecar. Per-level values, including
explicit zero, override defaults.
`_catalog_defaults` lets existing exports refresh tracked defaults while retaining local authoring.
Changed texture content needs a reviewed identity; brightness never implies emission.

For emission generated from game textures, put an authored 8-bit grayscale PNG in
`emission-masks/` beside the profile's `material-overrides.json`. Add its recipe to
`emission-textures.json`:

```json
{
  "version": 1,
  "textures": [{
    "output": "yellow-light-emission.png",
    "mask": "yellow-light-mask.png",
    "mode": "source",
    "source": "textures/tie_0039.png"
  }]
}
```

The native baker reads `source` from the local export. It must match the mask size.
`source` keeps the texture's RGB detail. `tint` multiplies it by an RGB `colour` in
0â€“255, and `solid` uses that colour without a source texture. The mask scales the
encoded RGB channels from black to full colour. Optional `gain` scales those channels
before they are clamped. The output is opaque.

In `source` mode, `cyan_range` can replace `mask`. Give two increasing thresholds
in the range 0–255. The score is the lesser of the green and blue channels minus
the red channel. The weight rises smoothly between the thresholds.

Use `materials/<layer>/textures/<output>` as the level-relative `emission.texture`.
The baker installs the generated image and its material layer before checking the
bake cache. The game and the baker use that same image with their respective
emission intensities. Keep generated colour textures in the local export.
Independently authored colour PNGs can still be installed from `material-textures/`.

`vertex_colour` uses ties'/shrubs' original instance light-slot colours in runtime and transport,
not base mesh colour. An empty object marks reviewed ordinary material without overriding glTF emission.

Each bake writes `emission-audit.json` listing fully bright static surfaces and whether
they have a definition. Undefined entries are review candidates, not proof of emission.
Dynamic scripted brightness and glow packets retain their runtime paths; moving geometry
is not silently converted into static bake sources.

### Emission GI gains

`surface_emission_scale` in `probe-bake.json` defaults to 1. This gain
multiplies direct and bounced GI from all geometric emissive surfaces, including
explicit `bake_intensity` values, after interior boosts. It leaves visible emission,
sky, sunlight, point lights and generated ceiling area lights unchanged.
Changing it requires a rebake.

`surface_emission_regions` in the same profile supplies room-local absolute gains:

```json
"surface_emission_regions": [
  {"minimum": [135, 83, 30], "maximum": [158, 105, 42], "scale": 8}
]
```
Only emissive triangles fully contained in a box use its gain; later matching boxes
win. Veldin uses this box for Ratchet's garage, including its green panels and blue
instruments. Reused textures outside the garage retain the global 1x gain. These
overrides affect neither visible glow nor generated ceiling area lights.

Probes include visible direct light from emissive surfaces, finite point emitters
and generated ceiling area lights, even with zero surface bounces. These sources
also illuminate bounce surfaces. Explicit source sampling applies finite shadow
visibility and the receiving cosine during probe-map integration; adding ray-hit
emission again would count the same direct energy twice. Analytic sun direct
lighting remains a runtime contribution.

The offline baker separates scene validation/Embree ownership (`bake_scene.*`),
materials and sky (`bake_material.*`), transport (`bake_transport.*`), and probe
workers (`bake.cpp`). `bake_integration.*` contains the portable texel kernel.

`bake_alignment.*` previews 27 shared offsets with up to 64 deterministic probes before
relocation. A full-grid check must improve mean capped squared clearance, penalising near/inside
placements. Short two-sided rays estimate clearance; paired crossing parity estimates occupancy,
ignoring authored normals. Anchored outer faces preserve coverage/counts/atlases. Alignment and
relocation share the cell-local offset limit; failed aligned probes retry their original positions.

The baker derives normals from triangles. Runtime uses camera-facing normals,
receiver biases and distance moments to limit leaks; thin walls can still leak.

## Interior lighting

[Interior inference](../../../docs/port/RAC1_INTERIOR_INFERENCE.md) uses transition-labelled
collision samples to boost emitters within bounds and generate finite ceiling lights.
`probe-interiors.json` is prepared beside the export. Setting `regions.interior_lighting` to
`false` in `probe-bake.json` removes generated sidecars and skips preparation; explicit sidecars
remain authoritative. Missing labels produce no lights. Runtime emission appearance is unchanged.

Ceiling targets convert reflected radiance to irradiance by pi, matching diffuse E/pi. Existing
emitter estimates use those units before reducing fill. Rectangles face inward along geometric
ceiling normals averaged over a 3 by 3 footprint, independently of winding/sunlight.

## Dense regions

Vulkan retains up to 1,024 local regions in 256 MiB, bounded by device texture limits.
Atlases start 128 tiles wide and widen to fit height, placing complete 64-tile baked rows side by
side without decoding/repacking. GPU frustum culling ranks squared camera-to-bounds distance,
breaking ties by region ID. The nearest 128 visible regions share a lookup; 16x16 tiles hold
128-bit candidate masks. Fragments visibility-test and normalise at most three local volumes.
Incomplete support and regions outside the lookup use the level's sparse grid.

Secondary cameras build their own lookup. Transparent receivers use that lookup
without opaque-depth tile rejection. When GPU selection or atlas capacity is
insufficient, the CPU chooses three camera-visible regions and fades changes.

`<sparse.orpg>.regions.json` loads automatically. `OPENRAC_PROBE_REGIONS` selects
another list (`0` disables it); paths are relative to the list.
`OPENRAC_PROBE_DENSE` adds one explicit region.

The geometry-aware planner preserves padding and only merges boxes whose
rectangular union introduces no extra spatial volume. This retains smaller local
coverage instead of filling empty corners between overlapping seed boxes. More
regions can duplicate support probes and incur atlas row padding; the planner's
resident-byte report includes that cost. Capacity changes require a new bake.

Level loading hashes the source scene once for the sparse/dense asset set. Each
asset still validates its version, level, bake settings and scene fingerprint.

On R&C2 spherical worlds, the automatic baker reads the gravity centre from the
retained gameplay data and samples the outer terrain shell for dense GI and
automatic reflections. Enclosed areas beneath the shell need separate placement.
Older exports that lack `bake-inputs/gameplay.bin` need to be re-exported for
radial placement. The launcher upgrades unchanged legacy bake profiles for
Dobbo Orbit, Damosel Orbit, and Jamming Array during lighting preparation.

## Controls

Set `OPENRAC_PROBE_GI` to the sparse bake before launching. With valid probes,
F4 toggles enhanced lighting. The Enhanced menu also provides:

- Enhanced graphics controls probe lighting; Modern shadows has its own toggle.
- GI/GTAO strength (default 1) and normal/view biases (default 0.5 units).
- Probe spheres: cyan sparse, green dense, gold relocated, magenta invalid.
  Gold marks individual relocation only; shared grid alignment retains cyan or green.
  Existing metadata stores this without extra GPU storage. Vulkan uploads records once;
  compute filters range/frustum/selection and compacts indirect draws. Fades and faint hidden
  spheres need no per-frame CPU scan/upload. A CPU reference supports checks/fallback;
  GPU debug triangles are not counted.
- Ceiling area lights: source-coloured rectangles and cyan emitting-direction
  arrows from the completed bake report, with faint hidden edges.

GTAO mainly darkens indirect light. Modern shadows retain 10% directional/fill
light. Ratchet casts along sunlight when grounded and downward when airborne,
with an extra footprint cue in shade. See the
[debugging guide](../../../docs/port/DEBUGGING.md) for environment options.

## Checks and references

```sh
python -m unittest discover -s port/enhanced/tools/baker
```

Native fixtures cover formats, baking, CPU/GPU sampling, regions, shadows,
GTAO and feature gating. CI checks normal/enhanced builds with synthetic data,
software Vulkan and Embree.

Details: [GI](../docs/RAC1_PROBE_GI.md),
[sun shadows](../docs/RAC1_SUN_SHADOW.md),
[Ratchet's shadow](../docs/RAC1_HERO_SHADOW.md).
[NVIDIA RTXGI-DDGI](https://github.com/NVIDIAGameWorks/RTXGI-DDGI) informed
irradiance encoding and blending.

## Local region planning

The planner merges boxes only when their union adds no coverage. It then partitions
full-strength coverage into disjoint cores with a one-cell border. Adjacent volumes
share two-cell blend bands; thin grids retain their partial-strength support.
The baker reads integer `lattice_bounds` directly, avoiding floating-point expansion.
Shared grid alignment and individual probe relocation run after merging and partitioning.

Six world-axis orders are compared by duplicated coverage and probe count. A local
refinement favours larger boxes and penalises regions where three or more blend bands
meet. It preserves coverage, fade support and the per-volume budget, but does not
impose a strict two-volume limit. Seed reports include overlap, probe counts and cost.

With probe spheres enabled, yellow wireframes show each local volume containing the
player; cyan shows the sparse grid if none does. Bounds follow the player's render
snapshot independently of camera selection and relocation. Hidden edges are faint.

Optional [Tracy profiling](../../../docs/port/PROFILING.md) covers the native baker's
Embree construction, placement, transport and integration on each worker.

`OPENRAC_PROBE_SPHERES=all` shows every GI volume bound and nearby resident probe positions,
independently of lighting selection. It uses the CPU diagnostic filter; normal lighting is unchanged.

## Environment reflections

Reflection probes default on for gameplay levels with exported collision and gameplay data.
Set `environment_probes.enabled` to `false` in a level's `probe-bake.json` to opt out.
After all GI grids verify, the baker captures static HDR surroundings using the runtime GI
reference, shadowed sun, visible emission and the skybox. Bake-only emission gains affect
transport, not visible surfaces.
Water and authored chrome/glass packets use these captures in enhanced mode.

The Bake Debugger's **Author reflection volumes** section writes
`environment_probes.authored_volumes` in `probe-bake.json`. For a local volume, enter
world-axis-aligned `minimum` and `maximum` coordinates. The box defines the influence and the
parallax proxy. A level can also include one entry with `"bounds": "level"` to enclose the render
geometry and baked GI grids. Both volume types accept an optional `origin` and default their
capture to the centre. A local capture must be inside its box.

An authored list replaces floor-based placement. Set it to an empty list to use automatic
placement. Older `global_probe` settings remain readable and appear as a whole-level entry in
the editor. Preparing lighting refreshes shipped volumes while they match their installed
defaults. Save or download the profile, then rebake to create the new captures.

Captures sit near floor-space centres, normally 3 units above their actual supporting floor.
Low ceilings can lower them to 2.55 units. The shared playable-floor analysis keeps walls,
separate storeys, authored lighting boundaries and above/below swimming-water domains separate.
It connects supported walking and jumping routes; shallow wading water shares dry-floor spaces.
See [placement and adaptive density](../tools/baker/README.md#environment-captures).

Placement and pruning retain coverage at floor, body and head height. Close visible captures
must merge or relocate until at least `minimum_capture_spacing` (6 units) apart. Walls, separate
storeys and water media exempt pairs. Other merges require 85% shared receiver area and similar
GI signatures: Rec.709 luminance within 2:1 plus 0.02, and Oklab distance at most 0.06 at a common
18% luminance. These are placement heuristics, not comparisons of finished cubemaps.
Every accepted merge preserves coverage within the placement tolerances. Automatic placement drops
unsafe captures and leaves uncovered areas to local GI. For automatic placement, explicitly
setting `environment_probes.enabled` to `true` requires complete coverage and fails the bake
if conflicts remain.

`maximum_probes` defaults to 512 as a safety limit. Captures use 128x128 source faces and 128 GGX
samples. `environment.orpe` version 6 stores a GPU-ready compressed HDR atlas, oriented influence and
parallax bounds, and a split-sum BRDF lookup. Seven saved GGX levels span 64x64 to 1x1; the source
128x128 level is filtered but omitted from storage. Roughness is clamped to the first retained
level's 1/7 value. Runtime validates scene/settings and every GI payload before upload.

Conservative 16x16 screen tiles select candidates from all 512 captures. Pixels blend two
box-projected captures, fading to local GI outside influence bounds. Opaque depth does not cull
reflection candidates because water/glass can lie on either side. Missing compute selection uses
the full reference loop. Masks persist until the view or capture data changes; metadata uploads
once. Reflection bindings use units 21-23, separate from water deformation's units 18-20.

Captures omit moving objects, transparent effects and recursive reflections. Upright boxes
approximate irregular rooms, and floor inference does not replay gameplay physics. Local GI
provides broad fallback colour and brightness, without sharp reflected objects. Placement,
coverage and atlas details are recorded in `environment-placement-report.json` and
`environment-report.json`.

Enhanced > Diagnostics > **Environment probes** displays captured reflections on mirror spheres
and cyan influence boxes. **Medial axis** shows orange centre paths, dashed orange jump arcs,
pink junctions and white component centres. Hidden edges remain faintly visible. These controls
do not change lighting or selection.

## Reflection material controls

In enhanced mode, every authored chrome/glass packet uses a PBR specular layer: box-projected
GGX environment reflections plus shadowed GGX directional highlights and local point highlights.
The original painted/diffuse layer, packet alpha, distance fade and emission remain intact. Missing
reflection coverage uses local normal-dependent GI, converted from irradiance to a broad reflection
with the material's Fresnel response. Chrome keeps its original effect only when neither GI nor
reflection data covers the receiver. This does not add refraction or convert painted surfaces into
metals.

Enhanced > **Reflection materials** exposes session-only roughness, normal-incidence reflectivity
(F0), strength and reset controls for each profile. Chrome profiles also expose linear reflection
tint and an authored-opacity multiplier. Water uses its profile for reflections and direct highlights.

| Profile | Roughness | Reflectivity (F0) | Strength |
| --- | --- | --- | --- |
| Water | 0.22 | 0.02037 | 1 |
| Chrome | 0.25 | 0.65 | 1 |
| Glass | 0.08 | 0.04 | 1 |
| Stylised | 0.35 | 0.12 | 0.65 |
| Clank | 0.26 | 0.65 | 1 |
| Wrench | 0.18 | 0.75 | 1 |

`metal_glass` selects Glass. `metal_stylised`/`metal_stylized` select Stylised; other chrome uses
Chrome, with Clank/wrench defaults selected by authored object class. **Object overrides** lists
loaded objects with chrome packets and can force any chrome profile for that class, including
its glass packets. Automatic restores the authored selection; clearing overrides resets every class.
Stylised exceptions are explicit, never inferred from texture colour. Controls do not change bakes.


## Retail anchoring

Going Commando and Up Your Arsenal share the original moby ambient floor. Going Commando's
enhanced terrain uses directional lights and probes. Its original vertex lighting and dynamic
point lights are used in the original rendering mode.

- A live moby's original ambient colour (+0x3C, 0x80 = 1.0) is the floor of its diffuse GI: the
  ambient multiplies gamma-encoded texels, so its linear equivalent (its 2.2 power) is compared with
  `indirect / pi` and only the missing luminance is added, in the ambient's hue. Brighter GI (sky,
  bounces, emitters, lava) stays as baked.
- Up Your Arsenal terrain with `terrain_vertex_albedo` uses the ratio of shaded lighting to
  unshadowed sunlight and unoccluded GI at the same point. Sunlit ground keeps its original
  brightness. Cast shade keeps about a third of the sun (`0.1 + 0.9 x 0.28`) instead of a tenth,
  as the original lighting had no cast shadows.

Both apply to the combined view only; the diagnostic views (`OPENRAC_PROBE_VIEW`) are unchanged.

## Colour correction

Enhanced Settings > Post Processing enables AgX by default at 0.25 EV. Exposure spans -4 to +4
stops; Brightness adds `(brightness - 0.5) * 1.6` EV, defaulting to the neutral midpoint. The
settings are `agx_preview`, `agx_exposure` and `agx_brightness`. Original graphics, OpenGL and
loading/menu snapshots bypass the pass.

The shader transforms world colour after FSR/motion blur and before native HUD rendering. It
decodes sRGB, applies exposure and a log-domain sigmoid with 40% hue blending, then encodes sRGB
once, preserving alpha. A separate source image prevents attachment feedback; no CPU readback
is used. Existing RGBA8 buffers have already clipped highlights, so this SDR treatment cannot
recover HDR detail.

AgX matrices are adapted from Google Filament's `ToneMapper.cpp` at
`be858f42ab95cf0ba6e224ac2dc3950bdb172080` (Apache-2.0); see
[the retained licence](../renderer/agx-LICENSE.txt) and the third-party notices.

## Lighting for edited levels

In the launcher, turn on Mods for Play, then prepare lighting under Enhanced
Graphics. Preparation uses the same packed levels and enabled override packs as
Play, including each enabled ship destination. Repacking or changing the
enabled overrides makes the affected lighting due for preparation. Original
levels and previously baked edits keep separate cache entries.
