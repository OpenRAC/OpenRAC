# Baker sources

Resolves level profiles and exports immutable transport geometry, material emission and interior
sources. Runtime activation shares `activation.h` and `probe_fingerprint.h`; native-only preparation
uses the same authored settings before planning begins.

Its scene files (`level_scene`, `probe_grid`, `probe_fingerprint`, `scene_geometry`, `activation`,
`liquids`) are the library `openrac_probe_scene`, which `openrac_enhanced_viewer` also links; the
rest is part of the baker program.

## Interface

- `activation.h`: A level's bake profile: which probes activate where, the playable area, the bake
  strategy, and the loader of probe assets.
- `emission_audit.h`: Read-only emission inventory over decoded terrain, ties and shrubs; brightness
  never creates emitters.
- `emission_catalog.h`: Validated emission catalog matching, keyed by exact exported PNG content
  rather than brightness.
- `emission_migration.h`: Works out mesh emission for a level and moves it into the material
  catalog.
- `emission_prepare.h`: Explicit emission profile preparation shared by automatic bakes and
  standalone diagnostics.
- `emission_review.h`: Inspects one task of an emissive review and prints what the review camera
  sees.
- `emission_textures.h`: Prepares the image assets referenced by one material profile.
- `interior_inputs.h`: Owned collision and authored transition inputs shared by native preparation
  stages.
- `interior_prepare.h`: Per-level native interior preparation before the GI scene is fingerprinted
  or loaded.
- `interior_sources.h`: Optional bake-only sidecar adapter for inferred interior sources.
- `interior_stage.h`: The enhanced baker's interior inference stage, independent of its command-line
  dispatch.
- `level_scene.h`: Exported probe transport and conversion statistics; allocation and identity have
  separate headers.
- `liquids.h`: The liquid surfaces of Going Commando and Up Your Arsenal, read as emitting triangles
  for the bake.
- `probe_fingerprint.h`: Probe cache identities shared by bake preparation and runtime activation.
- `probe_grid.h`: Probe allocations for whole levels, world-space bounds and exact lattice
  endpoints.
- `scene_geometry.h`: Static render geometry conversion used by the probe scene exporter.

## Depends on

`polaris/enhanced/lighting`, the baker's pipeline helpers, `scene`, `materials`, `assets` and
`common`; see the
[baker's Depends on](../README.md#depends-on).

## State and threads

See the [baker's Threads and memory](../README.md#threads-and-memory).

## Errors

See the [baker's failure recovery](../README.md#assets-verification-and-failure-recovery).

## Configuration

Nothing of its own: it reads the baker's options and the level's `probe-bake.json`.

## Tests

See the [baker's Verification](../README.md#verification).

## Further reading

See the [baker overview](../README.md) for flow, ownership, formats and verification.
