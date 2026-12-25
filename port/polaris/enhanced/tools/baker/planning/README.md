# Baker planning

Builds local GI regions from gameplay evidence, collision coverage and lighting transitions.
`automatic_plan.h` assembles the plan; `region_plan.h` owns partitioning and `floor_matching.h`
retains deterministic matching against the playable floor graph.

It is one part of the baker program, not a library of its own.

## Interface

- `automatic_plan.h`: Resolved resident scene inspection to the automatic native plan, without a
  client exchange.
- `batch_grids.h`: Grid allocations and placement evidence shared by batch transport and validation.
- `coverage_hints.h`: GI coverage hints from a level's profile, fitted to its collision.
- `coverage_stage.h`: Surface-coverage requests share the batch's existing native process and
  collision loader.
- `final_plan.h`: Native final plan assembly and resume identity.
- `floor_matching.h`: Spatially indexed floor evidence shared by GI fitting and reflection
  placement.
- `region_plan.h`: Automatic native region planning before grid alignment, relocation and lighting
  transport.
- `region_plan_internal.h`: Typed, level-local planning state shared by seed, coverage and integer
  partition stages.
- `region_plan_json.h`: Bounded JSON input and numeric report helpers shared by native region
  planning stages.
- `structure_hints.h`: Structure hints: the grids planned over a level's structures, their hash, and
  their preview.
- `surface_apron.h`: Samples playable and visible surfaces for free probe placement.

## Depends on

The rest of the baker, `polaris/enhanced/lighting`, `assets` and `common`; see the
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
