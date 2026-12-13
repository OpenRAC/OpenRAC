# Baker output

Owns encoded GI output, adaptive-density verification, reflection capture and final registration.
`batch_output.h` consumes traced grids without copying their maps. Every pending output finishes
before `batch_registration.cpp` can register the level.

It is one part of the baker program, not a library of its own.

## Interface

- `batch_output.h`: Owned grid preparation for bounded compression, density validation and verified
  publication.
- `batch_registration.h`: Runtime registries for a fully verified probe batch.
- `debug_preview.h`: The baker's debug outputs: the HTML preview of a bake and the spatial placement
  report.
- `density_stage.h`: The baker's probe density stage: checks the reduced probe field against its
  receivers.
- `environment_stage.h`: Optional per-level reflection bake following successful GI read-back
  verification.
- `gi_hint_report.h`: Coverage report published after the hinted grids have been verified.
- `gi_support_audit.h`: Audits the GI support of a finished bake at chosen surface points.
- `probe_output.h`: Owned probe-file payloads and unchanged runtime-rounding verification for
  synchronous or queued output.
- `report.h`: Coverage reports and output files for offline probe tools.
- `structure_placement_report.h`: The report of a structure bake: the GI support that the baked
  structure grids give.

## Depends on

The rest of the baker, `enhanced/lighting`, `scene`, `assets` and `common`; see the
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
