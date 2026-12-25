# Game frontend

The native game's window, scene capture, input and frame pacing. Game memory is read while
capturing a tick; rendering consumes the captured scene and does not read live game memory.

## Interface

- `../frontend.h`: window lifecycle, scene collection, interpolation and image transfers.
- `state.h`: internal scene, presentation and lifetime state shared by the frontend files.
- `frame.cpp`: one tick, step by step. `tick_2d.cpp` reads its 2D, `tick_scenery.cpp` its
  scenery; `kept_tick.cpp` keeps them and `tick_log.cpp` logs them.
- `moby_reader.h`: the tick's mobys: `moby_poses.cpp` which are drawn and in what pose,
  `moby_models.cpp` their models and places, `moby_look.cpp` their light and shadow,
  `moby_extras.cpp` the ones the port adds.
- `world.cpp`: the level in use; `particles.cpp`: its particles and sky sprites.
- `interpolation.cpp`: the frames between ticks; `motion_log.cpp`: what moved in them.
- `render_worker.h`: persistent worker with one accepted job, including the running job.
- `scene_frame.cpp`: world target setup, lighting and temporal reconstruction.
- `scene_interpolation.cpp`: camera, object, joint and shadow interpolation.
- `scene_effects.cpp`: captured strip, callback and particle interpolation.
- `effect_attachment.h`: transform history for attachments, including objects with no mesh.
- `scenery_capture.h`: owned scenery records; camera visibility leaves shadow casters resident.
- `sleeping_mobys.h`: far mobys the game leaves asleep, animated in the picture only.
- `scene_hud.cpp`: captured HUD data, offscreen menu objects and retained backgrounds.

Physical effect attachments use the parent's displayed transform. Directly captured quads start
at its current tick; marked strips in a delayed display list start at its previous tick. A strip
marked position-only (what is drawn on the hero, his weapon and his shield) moves by its parent's
move alone, its world offsets kept. Callback ownership alone leaves world-space trails and beams
unchanged.
Explicit particle position anchors also apply before a new slot has interpolation history.
Rigid sprites retain their world offsets and orientation while following the displayed anchor.

## Depends on

The common, runtime, platform, scene, renderer and enhanced libraries. Window events use SDL.
The worker uses the standard threading library and the port's `JoiningThread`. It captures the
producer's floating-point environment before thread startup and restores it before every job,
including rounding and denormal handling on the supported toolchains.

## State and threads

The window thread captures game callbacks into `Kept`. The optional Vulkan worker shares that
immutable snapshot and owns a copy of the graphics settings. Scene recording receives
`SceneRenderState`, which holds the level, renderer, and retained GPU state. The frontend pins
those resources until completion and checks exclusive snapshot ownership before capturing again.

At most one render job is accepted at once. While the worker records and presents a frame, the
window thread can run the next simulation tick and prepare its camera, moby poses and display list.
`frame()` consumes the `PreparedTick` after the previous job completes. It reuses decoded commands
only while the recorder serial and revision still match. Level changes and flight transitions take
exclusive graphics ownership before changing resources.

A mutex and condition variable publish job completion before the window thread consumes the output.
`queue_frame()` hands the worker the scene snapshot, drawable size and prepared ImGui draw data.
The worker records and presents eligible Vulkan frames. `finish_render()` collects the output and
completes presentation for frames that need window-thread work, including iOS surface recovery,
live overlay callbacks and captures. Queue submission still uses two GPU frame slots.
Legacy SDK views and mods declaring native Vulkan access use window-thread rendering. New view-only
mods keep their callbacks on the game thread and use the render worker.

Level changes, texture uploads, image readbacks, display changes, pause redraws and shutdown
respect this boundary. Upload callbacks during simulation retain owned bytes until the next
capture. Readbacks finish and present the pending frame first. Interpolated redraws finish before
returning to pacing; they cannot accumulate a queue. A pending tick frame can be presented one
simulation tick later, trading bounded latency for overlapping CPU work.

## Errors

The worker catches render exceptions, reports the frame, submission site, exception type and
message where available, and rejects later jobs. Normal shutdown drains
the current frame and releases the renderer and Vulkan device on the graphics thread before
destroying the SDL window. After a fatal worker error, the window thread releases those resources
once recording has stopped.

## Configuration

Vulkan uses the render worker by default. `OPENRAC_RENDER_THREAD=0` selects window-thread rendering
for debugging and comparisons. Graphics
settings are copied with each snapshot; player-facing settings are unchanged. `render snapshot ms`
and `render thread wait ms` in the debug dump measure snapshot preparation and producer wait.
`render preparation ms` measures the next tick's CPU camera/object/pose capture before that wait;
it overlaps the previous frame's render sections and is not part of the current frame's scene lap.
See [debugging](../../../../docs/port/DEBUGGING.md) for run and capture switches.

## Tests

`frontend_geometry` checks attachment transforms, rotation, nonuniform scale and singular axes.
`effect_attachment` checks meshless anchors, missing and reused history, newborn sprites,
orientation and rigid/nonrigid quad blending. `rac2_effect_attachment` checks intact, floating
and invalid callback owners; `rac2_moby_view` checks nanotech positions and particle owners for
all three releases. `effect_quad` checks that RAC1 quads leave physical attachments unset.

`render_worker` checks owned input, slot reuse, publication, captured-owner release, exception
reporting, inherited rounding and joining at destruction. `stats`, `frame_counter`, `settings`
and `env` cover profiling and configuration. `scenery_capture` covers offscreen caster residency,
persistent hiding, draw-distance limits and owned matrix capture. `sleeping_mobys` covers the
game's activity test, which sequences loop and the sleeping mobys' looped keys. Game integration checks need locally extracted data:
compare matching views with Vulkan validation, including menu readbacks, render-size changes
and quitting with a frame pending.

## Further reading

[Port design](../../../../docs/port/DESIGN.md) and
[Vulkan backend](../../../polaris/backends/vulkan/README.md).
