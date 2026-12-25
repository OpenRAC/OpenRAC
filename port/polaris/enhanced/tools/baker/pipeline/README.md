# Baker pipeline

Owns automatic level admission, shared worker scheduling, cache identity, logs and publication.
The entry point is `pipeline.h`; `pipeline_internal.h` describes controller-owned state.
JSON helpers and staged file replacement are shared with the preparation/output stages.

It is one part of the baker program, not a library of its own.

## Interface

- `bake_json.h`: Bounded JSON and source identities shared by native level preparation and planning.
- `coordinator.h`: Native admission and shared tracing for multiple levels, with Python preparation
  callbacks.
- `coordinator_internal.h`: Private session records and per-level stream adapters for the bake
  coordinator.
- `coordinator_protocol.h`: Bounded JSON-lines framing and escaped strings for native/Python bake
  coordination.
- `pipeline.h`: Automatic native enhanced baking from exported levels, with in-process water source
  decoding.
- `pipeline_internal.h`: Owned configuration, cache operations and line-based diagnostics for the
  automatic native pipeline.
- `stage_file.h`: Local staged output replacement for native level preparation.

## Depends on

The rest of the baker, `polaris/enhanced/lighting`, `polaris/enhanced/tools/water`, `assets` and `common`; see the
[baker's Depends on](../README.md#depends-on).

## State and threads

See the [baker's Threads and memory](../README.md#threads-and-memory).

## Errors

See the [baker's failure recovery](../README.md#assets-verification-and-failure-recovery).

## Configuration

The baker's options, the level's `probe-bake.json`, and `OPENRAC_LAUNCHER_VERSION`, which the
launcher sets so the logs name its version
([docs/port/DEBUGGING.md](../../../../../../docs/port/DEBUGGING.md)).

## Tests

See the [baker's Verification](../README.md#verification).

## Further reading

See the [baker overview](../README.md) for flow, ownership, formats and verification.
