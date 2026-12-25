# Baker output

Owns verified sparse GI output, free-probe placement, reflection capture and final registration.

It is one part of the baker program, not a library of its own.

## Interface

- `batch_registration.h`: Runtime registries for a fully verified probe batch.
- `debug_preview.h`: The baker's debug outputs: the HTML preview of a bake and the spatial placement
  report.
- `environment_stage.h`: Optional per-level reflection bake following successful GI read-back
  verification.
- `gi_hint_report.h`: Coverage report published after the free captures have been verified.
- `gi_support_audit.h`: Audits the GI support of a finished bake at chosen surface points.
- `probe_output.h`: Owned probe-file payloads and unchanged runtime-rounding verification for
  synchronous output.
- `report.h`: Coverage reports and output files for offline probe tools.
- `structure_placement_report.h`: The report of a structure bake: the GI support that the baked
  free captures give.

## Depends on

The rest of the baker, `polaris/enhanced/lighting`, `scene`, `assets` and `common`; see the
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
