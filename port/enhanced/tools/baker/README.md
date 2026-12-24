# Enhanced baker

`openrac-enhanced-baker` prepares exported levels for enhanced rendering. It owns water preparation,
interior source generation, diffuse GI and reflection capture in one native process. The launcher
uses this same automatic pipeline; baking needs no Python executable or game window.

```sh
openrac-enhanced-baker --bake-all --levels-dir /exports/ntsc --output-dir /cache/ntsc --jobs 0 --update
```

Use an output directory outside the exported levels. `--update` retains verified matching bakes
and replaces stale data only after a successful bake. `--dry-run` lists validated destinations.
`--threads`, `--jobs` and `--memory-mib` control resources; `--rays`, `--bounces` and `--compression`
override transport or encoding. Source inputs are retained by level export. Missing inputs or a
required water profile need a fresh export.

It is not the lighting code it drives ([lighting/](../../lighting/README.md)) and runs no part
of the game.

Per-level `lighting-environments.json` sources can override ceiling-light colour,
intensity, spacing, size, search height, radiance limit, minimum surface clearance and
independent upward and downward emission.
See [authored interior environments](../../docs/RAC1_PROBE_GI.md#authored-interior-environments)
for the common profile format.

To regenerate interior samples and diagnostics without tracing probes, run
`python prepare_interior_lights.py --baker /path/to/openrac-enhanced-baker --level-dir /exports/level_01 --output-dir /cache/interior-review`.
This uses the level's retained gameplay and its authored environment settings through the
same native preparation stage as a bake.

## Interface

- `batch.h`: The offline tool's prepared-level batch and verification result.
- `batch_command.h`: The shared per-level batch entry point for standalone and coordinated native
  baking.
- `probe_device.h`: Headless HDR format detection for the local bake device, without a rendering
  context.
- `probe_rounding.h`: Shared runtime arithmetic guard for cached and newly written probe
  verification.

The headers of [pipeline/](pipeline/README.md), [sources/](sources/README.md),
[planning/](planning/README.md) and [output/](output/README.md) are listed in their READMEs, and
[Source layout](#source-layout) says what each directory does.

## Depends on

`enhanced/lighting` (the bake), `enhanced/tools/water`, `scene`, `assets`, `materials`,
`platform` and `common`. It is the program `openrac-enhanced-baker`
(`port/cmake/EnhancedBaker.cmake`), built with `OPENRAC_PROBE_BAKER`; Embree 4 is the
third-party library it needs.

## State and threads

See [Threads and memory](#threads-and-memory): one worker pool serves every admitted level, and
each level's controller owns its scene and outputs.

## Errors

See [Assets, verification and failure recovery](#assets-verification-and-failure-recovery): a failed
level keeps its logs and the installed bake, and the program exits nonzero.

## Configuration

The command-line options above and each level's `probe-bake.json`
([lighting/README.md](../../lighting/README.md#level-settings)).

## Tests

See [Verification](#verification).

## Further reading

[Probe GI](../../docs/RAC1_PROBE_GI.md) and [water](../../docs/water.md).

## Whole-game lighting review

Use this workflow for RAC1 and RAC2. The current baker owns automatic probe placement; review
the completed placement and rendered lighting before adding authored coverage. A successful
bake establishes valid assets, not that every gameplay view looks good.

### 1. Establish a reproducible baseline

Build the game and baker from the revision under review. Prepare current exports with the
matching game/disc profiles, then bake into a new baseline directory. Keep that export and bake
together: preparation can write lighting inputs beside the exported manifest. Use a separate
export copy and output directory for candidates so the baseline remains reproducible.

Record the game/disc, source commit, exporter format, baker identity, profile changes, quality
options and graphics settings. Keep the batch result and per-level verification records.
Distinguish verified scenes with no geometry or disabled features from missing or failed bakes.
After a baker or profile change, revalidate caches before using them as the current baseline.

### 2. Audit final placement, not preliminary bounds

Use the following evidence for each level:

| Evidence | What to inspect |
|---|---|
| `bake-all-result.json`, `openrac-bake.json`, `bake-result.json` | Completion, identity and registered assets. Check scene-specific feature availability. |
| `sparse.orpg.regions.json` and its registered `.orpg` files | Sparse fallback and legacy data import metadata. Decode compressed assets through the native readers. |
| `spatial-watershed.json` and its connection chunks | Reachable layered basins, portals, rejected spans and fitted volumes. Check that the report describes production placement rather than an experimental preview. |
| `placement-islands.json` | Sample positions, basin ownership and the association between basins and final grids. |
| `environment-placement-report.json` | Reflection receiver misses, ownership conflicts, tolerated misses, and the separate area-weighted surface audit. |
| `gi-coverage-hints.json`, when produced | Verified support at samples used to fit authored GI hints. |
| Interior inference and emission reports, when produced | Lighting-label ambiguity, emitter candidates. Missing optional reports mean unavailable evidence, not zero defects. |

The baker stores large `spatial-watershed.json` and
`environment-placement-report.json` reports as `.json.gz` siblings. Small reports
and bake manifests stay as plain JSON. The preview and audit tools accept either
form, and the preview decompresses watershed connection chunks on demand.
Large interior inference and prepared collision reports use the same format.
The baker reuses them in either form.

`openrac-enhanced-baker --pack-runtime-bake BAKE_ROOT OUTPUT [--with-diagnostics]`
publishes a separate gameplay cache from a completed full-game bake. By default
it leaves the detailed diagnostics in the source bake. New game bakes contain the
sparse fallback and standalone free-placement lookup, which also lights the
reflection captures. Legacy bakes can still be packaged with their regional assets.
The port automatically selects the packaged lookup.
Verified mod variants retain their original cache keys and are included in the
package. Update the full source bake and publish a new package after a change.
The baker refuses in-place updates of a runtime package. The GI audit samples
the standalone free lookup in either an authoring bake or runtime package.

`seed-plan.json` remains useful for inputs and planning diagnostics. Its `regions` list is not
the authoritative list of final watershed grids: it can be empty while the verified bake
registers dense grids. Axis-aligned bounds also do not describe rotated grids or establish
usable probe support. Do not treat preliminary region counts or bounds hits as GI coverage.

Run the read-only report reader against one completed level:

```sh
python3 port/enhanced/tools/baker/lighting_review.py audit <bake>/level_02 \
  --baker port/build/enhanced/openrac-enhanced-baker --output build/maktar-audit.json
```

On Windows, add `.exe` to the baker path. `--output` writes a new UTF-8 report and refuses to
overwrite an existing file. The optional `--baker` enables grid header inspection, including
native decompression of LZ4 assets and all three rotation components. Without it, only registered
file presence and report metadata are inspected. Neither mode reruns payload verification,
checks current cache compatibility or measures usable GI support; those results remain explicit
unknowns. Registration, report versions and cross-report game/level identities are checked.

Generate a bounded receiver set from the matching export and production watershed reports:

```sh
python3 port/enhanced/tools/baker/lighting_review.py receivers \
  <exports>/level_02 <bake>/level_02 build/maktar-receivers.json
python3 port/enhanced/tools/baker/lighting_review.py audit <bake>/level_02 \
  --baker port/build/enhanced/openrac-enhanced-baker \
  --gi-receivers build/maktar-receivers.json --output build/maktar-support.json
```

`receivers` selects up to 32 collision triangle centres per basin near ownership floors. Geometric
normals face the nearest floor plus one unit. For basins without such candidates, it projects
watershed **span floors**, rather than air-cell heights, onto walkable collision triangles and
uses upward-facing geometric normals. `--per-basin N` changes the budget. Selection is deterministic
for unchanged inputs and budgets; exceeding the native 16,384-receiver limit fails with a request
to lower the budget rather than silently dropping basins.

The JSON records per-basin supplements, unvisited basin IDs, the scene identity and SHA-256 hashes
of the manifest, collision and placement reports. It requires a verified bake with matching
game, disc version, level and manifest hash, and rejects modded bakes whose collision overrides
are unavailable to this command. This checks manifest identity, not full source/cache freshness;
keep the original export/bake pair unchanged. No collision match leaves a basin explicitly
unvisited. No matches anywhere is an error, not a successful coverage audit. Output files are
created exclusively and existing files are preserved. Generation does not measure GI support,
create authored volumes or change lighting.

For a verified `scene` strategy whose resolved settings explicitly disable dense regions,
`receivers` instead samples exported terrain and static tie instances. It applies each instance's
world transform, then uses a fixed-hash reservoir weighted by triangle area. Each selected
triangle contributes both geometric face normals. `--scene-samples N` sets the total budget
(default 1,024; even values from 2 through 16,384). Geometry and placement hashes accompany the
selection. This handles RAC2's Feltzin, Hrugis, Gorn and Wupash scenes without inventing walkable
basins or relying on Wupash's minimal collision mesh. Missing watershed reports in ordinary
gameplay bakes still fail; they do not automatically activate scene sampling.

These samples include hidden faces and do not test alpha cutouts, visibility, moving ships or
flight paths. Basin counts are `null`, meaning not applicable, rather than zero visited basins.
Sparse-only support is expected for this explicit strategy; missing support remains a finding.
Per-view counts still retain the actual sparse classification. Appearance needs runtime review.

Run generation and native support auditing across an export/bake pair with:

```sh
python3 port/enhanced/tools/baker/lighting_review.py batch <exports> <bakes> build/rac2-review \
  --baker port/build/enhanced/openrac-enhanced-baker
```

Use `--level N` repeatedly to select levels, or omit it to discover the union of exported scenes,
baked scenes and entries in `bake-all-result.json`. Explicitly selected or scheduled missing
levels remain failures. `--per-basin N` controls receiver budgets for every level. The output
must be a new directory separate from both inputs; an existing directory is never overwritten.

The runner processes levels sequentially and continues after individual failures. It saves
`summary.json` before starting and after each level using a temporary file and replacement.
Pending entries remain visible if interrupted; start a new output directory for another run.
Per-level `receivers.json`, `audit.json` and `findings.json` retain the full evidence, including
geometry and view results for missing/sparse-only receivers. The summary records the native
baker's SHA-256, aggregate receiver/view counts, unsampled basins and separate reflection metrics.

Statuses are `pending`, `audited`, `empty` or `failed`. `empty` requires a verified empty bake,
a matching manifest hash and an export with zero geometry triangles; it does not mean missing GI.
Scenes with disabled GI or unavailable required placement evidence fail rather than silently
receiving a successful coverage result. Explicit scene-wide sparse GI uses the static-surface
sampler above even when authored hints add dense grids. The expected support and sampling method
appear in each summary entry. When the bake registers a structure placement report, `findings.json`
includes its interior and exterior receiver coverage and sampled miss positions. The native
scene-wide sample treats sparse as sufficient, while structure coverage measures local dense support.
Aggregate `gi_counts_by_expected_support` separates scene-wide sparse GI from levels that expect
dense coverage, while `gi_counts` retains the combined raw measurements.
`complete` means all scheduled levels were attempted.
Exit status is 1 if any level failed and 0 otherwise; coverage findings remain in the reports
and do not change the exit status. **Audited does not mean visually approved**. As with individual
audits, this command does not rebake or establish current source/cache compatibility.

To measure GI support, supply explicit surface receivers to the native command, or pass the same
file to `lighting_review.py audit` with `--baker BAKER --gi-receivers RECEIVERS.json`:

```sh
openrac-enhanced-baker --audit-gi <bake>/level_02 --receivers receivers.json
```

```json
{
  "version": 1,
  "game_version": "rac2-ntsc",
  "level": 2,
  "normal_bias": 0.5,
  "view_bias": 0.5,
  "receivers": [{"position": [10, 20, 30], "normal": [0, 0, 1]}]
}
```

The command decodes the final registered GPU assets, including LZ4 and compressed texture planes,
and samples each receiver with the existing CPU capture reference. It preserves the three-grid
limit, valid-support ranking, rotated grids, visibility and sparse fallback. Normals are normalized;
positions must be finite world coordinates. Supply 1 through 16,384 receivers. The two optional
biases default to 0.5 world units and accept values from 0 through 16; match runtime settings when
comparing captures. An optional `selection` object is copied to the report to retain sampling
budget, input hashes and domain limitations.

JSON output includes per-receiver results for five reference view directions, contribution
weights, linear irradiance, confidence and coverage. Counts are **receiver/view pairs**, classified
as dense-only, mixed dense/sparse, sparse-only or missing. Classification follows actual blending,
not brightness: valid black or occluded dense light does not become a sparse fallback or a missing
sample. Inspect confidence and irradiance separately when judging darkness. The command writes
only stdout, rejects inconsistent registry/asset identities, and does not rebake or alter sources.

This is an offline CPU reference, not proof of runtime camera residency, temporal region fades or
GPU pixel coverage. A bounded collision-surface sample is a proxy for rendered surfaces; record
unvisited basins and excluded geometry. Follow up missing or sparse-only results with runtime
coverage views before adding authored grids.

Keep GI support, reflection receiver coverage and reflection surface coverage separate. Zero
uncovered reflection receivers does not imply that every visible wall or object is strongly
covered. Likewise, reflection placement reports do not establish diffuse GI coverage.

### 3. Select representative views from the completed layout

Build a review queue with views inside reachable basins and on both sides of important portals.
Include distinct elevations, indoor/outdoor transitions, narrow passages, shafts, water/shore
boundaries and gameplay paths outside ordinary floor coverage. Add views near reported failures,
weak reflection surfaces and lighting-label conflicts. Space arenas and level-wide reflection
profiles need ship routes and views of distant geometry rather than floor-only sampling.

Choose camera positions in collision-checked free space; a basin centroid can lie inside geometry.
Use basin IDs as references within one bake, not as stable identities across rebakes. Retain world
positions, camera facing, relevant surface normals and a stable review-task ID for comparisons.
Record a sampling budget and unvisited areas so a short route is not reported as full coverage.

Today these views can be selected in the offline inspector and stored in the
[Meat Proxy Review queue](../../../../docs/port/DEBUGGING.md#meat-proxy-review).
Automated watershed-based camera selection is a tooling follow-up, not an existing command.

### 4. Capture and classify problems

Capture Enhanced combined lighting and its GI coverage diagnostic from the saved cameras. Use
direct/indirect views to investigate suspect lighting, and Classic captures as references for
mood and readability. Keep camera, aspect, output resolution, settings and capture timing fixed;
allow loading and temporal history to settle. Flag animation or gameplay differences separately.

Classify each issue before changing profiles:

- **Missing usable GI:** inspect final grids, probe validity, selection and visibility. A dark
  surface with valid coverage may instead have insufficient light sources.
- **Reflection support:** distinguish receiver misses, weak surface coverage and material response.
- **Lighting mood or leakage:** inspect environment labels, actual emitters, doorway connectivity
  and directional lights.
- **Material response:** check emission, glass/transmission and roughness separately from GI.

For a numerical GI audit, use `--audit-gi` with representative surface positions and normals.
The existing hint checks cover only their fitted samples. Whole-level receiver selection and
automatic camera-route generation remain follow-ups. Confirm offline findings with runtime
coverage views rather than recreating shader selection in Python.

### 5. Make targeted corrections and compare

Let watershed placement handle ordinary reachable spaces. Add authored coverage or shaft hints
only for demonstrated gaps visible from playable space. A collision receiver, watershed floor,
or unobstructed close-up camera is not evidence that the player can see the surface. Before
authoring a fix, save a standing-height view on a confirmed gameplay route (for example near a
crate, vendor or spawn), check the continuous ground path and sightline, and confirm the floor
in the running game. Compare Enhanced, coverage and Classic from that same view. Inside-prop,
buried and other inaccessible views are diagnostic only; do not add coverage or fill lights
just to improve them. Neighbor checks must also use gameplay-visible views.

Change interior environments, emitters, directional lights or
materials when the defect is lighting rather than allocation. Do not blend Classic diffuse
lighting into Enhanced to match the reference.

Rebake affected candidate levels and recapture the saved views. Compare support at the same
world-space receivers, reflection metrics, memory cost and adjacent surfaces for leaks or spill.
When placement samples change, report unmatched samples instead of comparing basin IDs or
silently dropping them. Keep numerical verification and visual verdicts separate.

`lighting_review.py suggest` and `draft` can assist with interior lighting labels. `compare`
reports final registry audits for watershed bakes and suppresses preliminary-bounds coverage
verdicts. It also reports unmatched floor positions when sampling changes. Its older-format
bounds comparison is labelled as nominal containment. Attach native receiver measurements with
`audit --gi-receivers`; neither comparison alone approves the appearance or usable GI coverage
of an entire level.

For RAC2, the existing [26-level tours](../../../../docs/port/REGRESSION.md#the-tours-of-going-commando-and-up-your-arsenal)
provide loading/gameplay regression checks. They are not comprehensive lighting routes.
The older `port/tools/regress/survey.py` is RAC1-only and surveys pass visibility; extending it
for RAC2 should use the production watershed evidence above, not just scattered floor triangles.
Retain unresolved cases in the review queue, and commit accepted corrections to the matching
tracked profiles rather than only to local exports.

## Bake outputs and inspection

Lossless LZ4 storage compression defaults on in the baker and launcher. Each published
`.orpg` or `.orpe` file uses a checksummed LZ4 frame when it reduces the file size.
Filenames and GPU payloads are preserved, and readers accept both plain and wrapped assets.
Use `--no-lz4-assets` to write plain assets, or configure `-DOPENRAC_BAKE_LZ4=OFF`
to build without the codec. Cache readiness follows the current baker's storage default.

GI and reflection placement share the **Layered watershed** graph. Each reachable free-space
basin owns its GI allocations and one reflection photograph. The production graph and fitted
volumes are described in `spatial-watershed.json`. Its `connections` index points at
`spatial-connections-â€¦` chunks, which the preview loads when picking cells. Keep that directory
beside `bake-preview.html` for offline picking. Older bakes can still supply inline edges or
generate an explicitly labelled prototype for comparison.

Spans follow reachable floor/water evidence, with separate elevations in each XY column.
Collision bounds free intervals and checks graph edges; air analysis extends to four player
heights (capped at 16 units), while submerged spans extend towards the trusted waterline.
`ceiling: null` means no roof was found in the analysis range, not that a physical cap exists.
Lateral clearance, edge apertures, peak persistence and shared-view refinement define basins,
independently of authored lighting labels. Portals are connected patches of checked crossings.

Select **Layered watershed** in **Pick** to inspect cells, spans, ceiling limits and basin
contacts, or choose a basin from the layered-region controls. **Height bands** offers middle,
all and absolute-height slices; **Span columns** exposes the vertical intervals. **F**
frames the selected basin. Copy JSON is scoped to that basin and the picked cell/span.
Production island IDs are the same basin IDs used by the fitted volumes.

To inspect reflection captures, influence boxes and linked receivers over the collision mesh:

```sh
openrac-enhanced-baker --debug-preview-from /cache/ntsc/level_01 --level-dir /exports/ntsc/level_01
```

Open `bake-preview.html` in the bake directory. Switch between **Reflections**, **GI probes** and
**Watershed** at the top. The page works offline and includes exported collision geometry,
so keep the preview and its data local. Use `--no-prototypes` to skip regenerating experimental
placement overlays. A native `--batch-output` run can generate the page with `--debug-preview`.

Use **Pick** above the scene to select captures, GI grids, watershed islands, collision pieces,
area routes, cells or portals. **F** frames the selection. The **Inspector** copies the selected record,
including probe dimensions and classification counts for GI, and influence and projection bounds
for reflection. **Display** groups overlays and opacity sliders. Use **Reset camera** above the
scene to restore the default camera. The selected view, camera and movement speed are remembered
per preview path.
Hold the right mouse button and scroll to adjust fly speed. Ordinary scrolling zooms.

In **GI probes**, open **Structure hints** to author a group of collision pieces. Use **Pick
pieces** to add surfaces to the selected group, choose its viewport colour, and place interior
or exterior seeds at the perspective camera position. Seed coordinates are editable. **Frame
structure** centres the grouped pieces and seeds. Drafts can be imported or downloaded as
`structure-hints.json`, and previews load that file from the level export when present.
For visible surfaces missing from collision, generate a preview with
`--debug-preview-from BAKE_DIR --level-dir LEVEL_DIR --render-geometry`. Choose **Geometry
source â†’ Render mesh**, add a structure and click a surface. Each click selects the whole placed
tie, shrub or static moby, or the terrain primitive, and expands the selection across shared
triangle edges and material boundaries. Render picks mark the side facing the camera for
free-probe coverage. Each structure can
contain up to 4,096 collision or render picks. New picks store compact triangle fingerprints so
re-exported geometry can be checked without storing all vertex coordinates. Render picks do not
require interior or exterior seeds. The editor removes redundant render selections while preserving
their combined connected-surface coverage. Put the downloaded
`structure-hints.json` beside the level manifest
or in the tracked level profile and rebake. The free-placement report lists these receivers
under `authored_surfaces`. Collision picks continue to supply the structure grid planner.
Use **Edit selection** to pick geometry. Hold the left mouse button and drag to paint selections.
Hover shows the triangles that will be added in green;
Alt-click removes the selected connected surface, with the affected triangles highlighted in red.
Alt-drag still orbits the viewport. Individual selection seeds can also be removed in the list.
Set **Interior probe spacing** and **Exterior probe spacing** independently in world units.
Smaller spacing means denser probes. The JSON fields are `interior_spacing` and
`exterior_spacing`. Both are optional. A legacy `spacing` value supplies the previous defaults
and the analysis voxel pitch. With no legacy value, the default probe spacings are 3 inside
and 8 outside. Clearing either control restores its default.
Run `openrac-enhanced-baker --structure-preview PREVIEW_DIR --level-dir LEVEL_DIR` to check
seed clearance, enclosure, direct contacts and the proposed probes before baking. Generate a
debugger page for that output with `--debug-preview-from PREVIEW_DIR --level-dir LEVEL_DIR
--no-prototypes`. Contact additions are coral, rejected seeds are red, and the structure's
planned interior and exterior probes can be shown separately from baked grids.

Scene-strategy bakes retain their coarse grid and add the fitted structure boxes. Exterior seeds
identify nearby air and visible exterior faces. Interior seeds flood connected air cells near
the structure through collision-checked links. The exterior band limits exterior candidates.
Modded bakes use the prepared `bake-inputs/collision.glb` when present. If it changes a picked
triangle's index, piece ID or vertices, update the pick against the replacement collision before baking.
Interior candidates use an independent eight-unit distance to selected surfaces. Interior faces
need a clear path from the reachable air, so connected corridors can be lit around corners.
The voxel pitch is finer than the output probe spacing. Interior links require player clearance.
The baker uses the shared 3D clearance watershed, refines basins by surface visibility,
and fits each region with the shared GI box fitter. The debugger
shows the fitted boxes and probe positions. Interior boxes retain one probe step of padding
around the supported lattice and drop empty outer planes beyond it. Probes require collision-clear
support from their assigned cells, and relocations must stay on the approved side. `structure-placement.json` records
the cells, basins, boxes and same-side support sampled after transport.

For a straight vertical shaft, open **GI probes** â†’ **GI coverage hints**.

1. Set two points inside the openings and choose horizontal and vertical spacing in world units.
   **Pick start** and **Pick end** use collision. In top view, enter Z first to pick XY in that
   plane. **Move start**, **Move end**, or a click on an endpoint shows its handles. Drag an arrow
   along one axis or a square within a plane.
2. **Preview fit** estimates the grid and probe count in the background. **Frame preview** brings
   the grid into view. **Individual probes** shows both baked and preview positions. Red marks
   show a failed fit or a gap measured by the last bake.
3. **Link level folder** selects the export containing `manifest.json`. The editor checks its
   game, version and level. **Save hints** updates `probe-bake.json` and preserves its other
   settings. The browser remembers the folder and may ask for permission again on **Load profile**.
   With a browser that lacks folder access, use **Load profile** and **Download probe-bake.json**
   to edit the copy beside the manifest. Rebake after saving.

Each `regions.coverage_hints` entry stores `start` and `end` XYZ coordinates plus
`horizontal_spacing` and `vertical_spacing`. The baker searches up to 32 world units sideways
for walls, bridges isolated openings backed by neighbouring hits, and checks the finished grid
at the requested spacing. `gi-coverage-hints.json` records fit failures, budget limits and
measured gaps.

Automatic dense GI grids can grow by one probe layer per face when nearby visible surfaces
sample mainly coarse GI in a grid's fade band. The planner targets a 90% dense blend and checks
the per-grid probe budget before growing a volume. The bake log reports the added probes.

**Geometry** switches between solid shading, feature edges, wireframe and hidden geometry.
Overlays behind collision fade by default. **Playable evidence** shows gameplay anchors,
manual evidence boxes and swimming entries. Hollow markers identify water surface samples.

**Area routes** shows the diagnostic room-and-entrance graph. Open areas have reachable centres
and routes to checked entrances. Isolated areas appear as outline circles. Collision and clearance
checks constrain walking, swimming and shore connections. The medial distance field helps centre
narrow passages. Route generation is separate from production probe placement.

Failed batches can be previewed from their `.level_NN.partial` directories. **Placement failures**
marks uncovered receivers in red, locality conflicts in amber and incompatible ownership in
purple. Use **Previous/Next failure** to navigate the full list and **Copy failure JSON** to inspect
the receiver and candidate volumes. Candidates can appear before a reflection capture is baked.

A profile can supply optional `playable_areas` boxes with world-space `minimum` and `maximum`
triples. Only supported floor samples inside the boxes can become anchors. Keep the height bounds
tight to the intended floor. An empty array clears inherited boxes. Authored swimming areas
require a collision-checked entry from reachable land or a reachable basin floor.

For emissive review, look up a saved task against the level exports:

```sh
openrac-enhanced-baker --inspect-emissive-task EXPORTS REVIEW.json TASK_ID > picks.json
python label_emissive_capture.py picks.json capture.png labelled.svg
```

The report samples 81 rays through the saved NTSC camera and orders the material hits by
distance from the screen centre. It includes stable model and slot selectors, texture hashes,
and matching bindings in the current level. The labelled capture uses the same camera and
the uncropped game picture. The lookup uses exported geometry, including initial moby
placements, so confirm animated or scripted surfaces in the rendered capture.

## Source layout

| Location | Responsibility |
|---|---|
| `main.cpp`, `batch_command.cpp`, `batch.cpp` | CLI dispatch and one resident scene per level |
| `pipeline/` | Scheduling, progress, JSON, cache ownership and atomic publication |
| `sources/` | Profiles, scene conversion, emission, interiors and source fingerprints |
| `planning/` | Gameplay evidence, coverage, region partitioning and floor matching |
| `output/` | Verified GI/reflection files and reports |
| `probe_device.cpp` | Headless compression-format selection using local Vulkan dispatch |
| `../water/` | Native water decoding and numerical baking |
| `../../lighting/` | Embree traversal, sampling, map integration, codecs and shared asset formats |

The Python files are checkout-only reference implementations and comparison tests. They are not
shipped in launcher bundles. `bake_all.py`, `bake_level.py` and `seed_regions.py` can still be run
from a checkout. Standalone native commands remain available for inspection, source preparation,
interior inference, single-grid verification and water baking; see `--help`.

## Pipeline

1. Prepare native water fields and explicit emission definitions.
2. Check source/profile identities and admit levels within the memory budget.
3. Infer enclosed spaces, interior emission boosts and ceiling lights.
4. Load one transport scene and plan local GI coverage from gameplay evidence.
5. Bake and verify the sparse fallback, then place and capture free probes.
6. Capture reflections using the verified GI field, then generate GGX roughness mips.
7. Check source content again, verify all registered assets and publish the level atomically.

`probe-bake.json` beside the exported manifest is the per-level configuration, copied from the
matching tracked profile during export. Shared emission and moby definitions come from
`port/enhanced/lighting/profiles`, or `--profiles-dir`. The [example profile](probe-bake.example.json)
shows transport controls. Runtime activation uses the same profile interpretation.

The default `"strategy": "gameplay"` plans local grids and reflection captures around reachable
floors. `"scene"` instead bakes a single coarse grid over scene bounds for background scenes.
Coarse bounds normally enclose local regions with 128 units of padding; scene bounds are used
when local coverage is absent. Allocation bounds do not limit ray visibility.

Whitelisted gameplay placements anchor the reachable collision-floor graph. Clearance samples
follow sloping floors at the player radius, including curved tunnel floors. The floor graph
uses the coarse grid with half-spacing refinement only around failed links between physical
components. Fine samples keep the same collision/clearance checks, sample budget and authored
lighting boundaries; already connected areas retain the coarse grid.
The layered graph defines region ownership for both GI and reflection placement. A basin starts
with one oriented box. Feasible boxes are never split for a smaller volume score. GI grids split
only to meet grid-dimension/resource limits; reflection boxes split only to meet their configured
maximum extent. Adjacent parts merge whenever one feasible box can contain their combined support.
Every graph cell remains assigned; allocation failures stop publication rather than dropping cells.

Fitting searches yaw, pitch and roll using geometric seeds and bounded angular refinement.
Overlap with other basins contributes to orientation selection and is reported as a diagnostic;
it does not independently create additional volumes. Physical ceilings and the exterior height
policy expand finalized reflection influence without adding boxes or changing the photograph.
Expansion is bounded where it would newly engulf neighbouring receiver regions.

Each basin selects a render-clear capture cell near its interior centre. All its influence boxes
reference that photograph and share a parallax proxy enclosing their geometry. The surface audit
below measures remaining gaps without changing this allocation. The same rules apply to all levels.
Authored non-floor GI allocations remain supported for shafts and other explicit coverage.

The debug view exposes influence-region selection, all regions served by a capture, a
separate parallax-proxy overlay and minimal capture JSON with region references. Clicking
an influence-box edge selects its region and associated photograph.
Fit trials use PCA, hull-edge and diameter seeds followed by deterministic angular refinement.
This is a bounded approximate fit, not a proof of the globally minimum box. Legacy floor-only
placement helpers remain exercised by reference tests; production uses the shared layered graph.

The default transport uses 256 primary rays and 256 independent emitter samples per probe.
Finite emitters use multiple importance sampling with primary and bounce rays. Authored normals
never decide collision sidedness. Distance moments stop at 1.5 cell diagonals; radiance and
occupancy rays see the full scene. Both sparse and local grids store filtered distance moments.

Emission is explicit: reviewed texture identities and per-level definitions supply runtime and
bake intensity. Bright-material audits do not automatically create emitters. Generated interior
lights use enclosure and lighting-set evidence with configurable brightness limits. See the
[interior lighting description](../../../../docs/port/RAC1_INTERIOR_INFERENCE.md).

## Brick diffuse GI

Terrain and moving receivers use the same flat perfect spatial hash. Bricks are 16, 8, 4 or
2 world units wide. A brick with more than 16 overlapping candidates subdivides during
baking, with crowded 4-unit bricks splitting into 2-unit subcells. Each occupied brick points
to a shared candidate list. At most three exact hash queries find the leaf; radial weights,
facing and depth visibility use the actual receiver.

To build and inspect the lookup separately from the verified bake,

From the repository root on Windows, with the Vulkan development build and Novalis already baked:

```powershell
$baker = 'port/build/release/openrac-enhanced-baker.exe'
$base = 'build/rac1-ntsc-data/probes/ntsc'
$level = 'assets/port/rac1/ntsc/level_01'
$out = 'build/rac1-ntsc-data/brick-gi-prototype'
New-Item -ItemType Directory -Force $out | Out-Null
& $baker --bake-bricks "$base/level_01" "$out/imported-r095.orpb" 0.95
& $baker --bake-free-bricks "$base/level_01" $level "$out/free-r125.orpb" 1.25
```

The imported run keeps the existing captures. The free run places new captures over floor
witnesses at varying spacing, checks headroom, and adds elevated captures where space allows.
It also samples rendered surfaces visible from playable floors. Where a receiver has no
nearby capture on its visible side with a clear ray to it, the baker seeds a local capture.
Long sightlines sample the skyline and other distant surfaces beyond the local apron. Their
captures cover a wider area as viewing distance increases, with the same line-of-sight test.
Going Commando level exports retain sampled positions from their streamed in-engine cutscenes
in `bake-inputs/cutscene-cameras.json`. The free-placement bake traces from these positions to
cover nearby sets and distant backgrounds, with separate cutscene coverage counts in its report.
The automatic bake builds this lookup from available playable floors, cutscene cameras and
authored render picks, including spherical levels. The camera file is part of the bake identity,
so replacing it rebuilds the captures. Re-export older levels to include their camera positions.
The free bake uses the base bake's transport settings and publishes the relocated world positions,
radii, and captured atlas tiles together in one `.orpb`. The runtime also accepts earlier
free-placement bakes with a sibling `.orpg`. A checksum covers
the lookup, and a separate fingerprint binds it to the exact sparse and registered dense captures.
The runtime needs the addressed atlas tiles resident in the Vulkan Enhanced build. Free placement
uploads its own captures, the sparse grid and the storage-buffer lookup.
The runtime interpolates that sparse grid in open space and blends to it at the edges of local
probe influence. A fully supported local result retains its depth-based occlusion.
Reflection capture and verification sample the free-probe field and sparse fallback. The game
loads brick lookups from both authoring and packaged bakes. Older regional-only bakes are imported
into a brick lookup for compatibility; the sparse level grid provides the fallback for a failed
lookup.

Set `OPENRAC_PROBE_BRICKS` to the absolute path of the sidecar to override automatic lookup and
launch with the original `--probes` directory. Use `OPENRAC_PROBE_BRICKS=0` for sparse-only GI. Reflection captures
continue to use the original bake. `OPENRAC_PROBE_BRICK_DEBUG` selects candidate count (1),
contributors within radius (2), coverage (3), overflow above sixteen (4), or brick faces (5).
Coverage is green for local probe influence, blue for sparse fallback, and magenta for neither.
`OPENRAC_PROBE_SPHERES=1` shows capture centres, with marker size scaled by influence radius.

The baker includes probes overlapping a 0.375-unit apron around each brick. Complete candidate
lists may contain up to 48 probes. Crowded lists exceeding that limit are reduced to 32, prioritizing
the strongest visible lighting support to sampled surface receivers and filling spare entries using
radial weight at the centre and corners. Neighbouring leaves of clipped lists are marked at bake
time. Only these leaves require tetrahedral interpolation across their boundaries, with at most
four lists. The shader merges duplicate IDs and evaluates each unique probe once. Complete lists
elsewhere use a single lookup and the usual distance, facing and visibility weights. Version 7
lookups preserve their original boundary interpolation until rebaked.
To convert older, pre-variable-brick packages offline without repeating light transport:

```sh
openrac-enhanced-baker --hash-bricks probe-bricks.orpb hashed.orpb
```

The converter reports the lookup and packed asset sizes before and after conversion.

```powershell
$env:OPENRAC_DIRECT = '1'
$env:OPENRAC_ENHANCED = '1'
$env:OPENRAC_GL_API = 'vulkan'
$env:OPENRAC_PROBE_BRICKS = (Resolve-Path "$out/free-r125.orpb").Path
& port/build/release/openrac-rac1-ntsc.exe --data build/rac1-ntsc-data --levels assets/port/rac1/ntsc --probes $base --window --no-card --skip-movies --level 1
```

```powershell
ctest --test-dir port/build/release --output-on-failure -R '^(probe_bricks|probe_bricks_vulkan|probe_gpu_vulkan)$'
```

The CPU test compares the index with brute force at random and boundary points. The Vulkan
test compares shader output with an exhaustive loop and checks that missing and occluded
receivers remain distinct. Both baker commands write a JSON summary to stdout with candidate
counts for occupied cells, the uncapped maximum and capped share, lookup and atlas bytes, bake time, and coverage at three heights
above floor witnesses. The free report also counts surface samples without nearby line-of-sight
support on floors, walls, ceilings, and authored water, before adding surface captures and after
baking and relocating all captures. It reports distant surfaces separately. These offline ray tests
approximate the shader's depth visibility.

## Reflection surface coverage

For planar levels, the native batch traces a bounded set of views from playable floor samples and uses the
same visible surface points for dense GI fitting and reflection placement. Prepared water
strips supply additional interface hits without blocking rays to the bed. Automatic GI grids
can grow by a probe layer. A reflection volume can grow by up to two units per face for a
surface its basin's capture can see, provided the expansion does not claim another basin's
sampled space. A bounded number of smaller influence boxes can reuse that same capture where
growing the original box would cross a basin boundary. Capture positions and parallax boxes
stay fixed. The placement report counts weak or missing reflection support and missing or
sparse-only GI on these sampled points.

After choosing reflection captures, the baker samples rendered triangles and water interfaces.
Collision and render visibility from reachable floor columns identify the relevant side of each
surface; sealed cavities and unseen background surfaces do not become coverage targets.
Adaptive triangle subdivision, alpha-cutout checks and conservative sample footprints reduce
missed narrow faces. This is sampled coverage, rather than a proof over every rendered pixel.

This audit is read-only. It never refits, subdivides, adds or moves influence boxes, photographs,
projection proxies or GI allocations. Gaps remain visible in the report instead of generating
independent surface patches. Opaque surfaces select influences half a unit toward the visible
geometric side; projection uses the actual surface position.

The placement report records area-weighted strong, weak and uncovered coverage using the runtime
0.75-unit blend margin, plus region and distinct-capture overlap counts. The preview's Reflection
mode has **Surface coverage** and **Include strongly covered surfaces** controls: red means missing,
orange means fading, blue marks strong samples inside more than two regions, and green means
strong coverage. The preview retains at most 50,000 diagnostic samples; aggregate statistics use
the complete sample set.

`--refresh-reflection-coverage BAKE_DIR --level-dir LEVEL_DIR` refreshes only the coverage audit report. It leaves the encoded reflection asset and all
placement metadata unchanged. Use the matching, unchanged level export for that bake.
Android defers this read-only surface audit during normal baking. Run the refresh command to
generate the surface coverage diagnostics when needed.

## Threads and memory

One fixed worker pool serves all admitted levels. `--jobs 0` admits up to one level per four
workers on desktop. Android defaults to using all CPU cores and admits one level per three
workers, rounded up. Reservations are bounded by half physical RAM unless `--memory-mib` is supplied.
Reservations control admission, not a hard resident-memory limit.

`bake-all-result.json` records `elapsed_seconds` for each completed level, including preparation,
baking, verification and publication. Times begin at admission, exclude scheduler queue time, and
can overlap when multiple levels run together. Failed levels also retain their elapsed time.

The sparse grid verifies before free captures begin. Source identities are shared between stages,
with full content checks before tracing and after baking.

## Assets, verification and failure recovery

GI colour uses BC6H on supporting desktop adapters or ASTC HDR 8x8 on supporting adapters such as
Android devices. Unsupported hardware uses packed R11G11B10F. `--compression auto|bc6h|astc|none`
selects the policy. Canonical depth maps use RG16 UNORM mean/spread: 256 bytes per probe,
plus 16 bytes of FP32 ranges. Upload converts depth to local moments for hardware bilinear
filtering and FP32 variance reconstruction;
relocation/classification remains RGBA16F.

A GI probe has a 6x6 interior plus one border texel on each side. BC6H shares endpoints across its
four physical blocks to preserve border pairs exactly. ASTC permits at most 0.5% linear RGB border
error relative to source luminance, with a floor for dark colours. Reflection faces have mip
padding, box-projection metadata and a separate uncompressed BRDF lookup. Stored payloads are
ready for GPU upload; the port does not recompress them.

Each level publishes `sparse.orpg`, `sparse.orpg.regions.json`, `probe-bricks-standalone.orpb`
when free probes exist, `environment.orpe` when enabled, `bake-result.json` and `openrac-bake.json`. Diagnostic JSON, probe text reports,
`batch.log` and the version-wide `probe-bake.log` remain available for inspection. Format and
algorithm versions invalidate old caches; there is no result migration.

Saved files must match their expected size and SHA-256. In-memory format, identity, coverage and
runtime-rounding checks still run. Density verification uses the runtime three-volume selection
and restores fine grids when reduced overlap changes lighting beyond the error budget.

A failed level retains partial grids and logs while preserving the installed bake. Replacing a
level uses a recoverable previous directory; the cache lock prevents simultaneous writers. On
Windows, atomic renames tolerate brief sharing locks. Other admitted levels can continue after
one fails. Restart the game to load new data.

Finite probe density and angular resolution can still leak light. Interiors approximate the
original lighting mood and may remain too dark. Static bakes do not track changing geometry or
emission. Sparse coverage ends at its allocation bounds.

## Verification

Run the baker's Python tests and the native CTest groups after configuring the port:

```sh
python -m unittest discover -s port/enhanced/tools/baker -v
ctest --test-dir port/build/release -R 'probe_|bake_|baker_tool_pin|enhanced_baker|enhanced_water_sources' --output-on-failure
```

The native launcher-flow tests use synthetic exports to cover source preparation, water, emission,
cache invalidation, interruption, background scenes and publication. Codec tests compare worker
counts, paired borders, runtime rounding and malformed input.
Two characterisation tests pin today's results for a refactor: `enhanced_baker_pin`
(`test_baker_pin.py`) hashes what the commands print and write, and `baker_tool_pin`
(`enhanced/tests/tools/baker_pin.cpp`) hashes the liquid surfaces and the fingerprints.
