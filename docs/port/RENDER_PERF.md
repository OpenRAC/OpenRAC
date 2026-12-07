# What drawing costs: the counters and the optimisation registry

The port draws every level at native resolution with every upscaled feature, in full detail. The
render packages of the restructure (phase R, [PROGRESS.md](../restructure/PROGRESS.md)) lower what
drawing that same picture costs; none of them changes a pixel unless its entry below states a
tolerance the maintainers accepted, and none brings back the PS2's level of detail, draw distance or
fog distance, adds a placeholder or a skipped draw, or delays a visible update.

Two rules decide whether such a change pays:

- **Counts and bytes decide, milliseconds inform.** The counters below are exact: the same work
  gives the same numbers on any machine. A package's pass or fail is the counter it names; the
  milliseconds are reported beside it, as a median of at least five runs with the spread.
- **Every optimisation can be switched off.** Each one is an entry of the registry, so its
  reference path stays and can be compared with it frame by frame.

## The optimisation registry

[`port/renderer/settings/render_opt.h`](../../port/renderer/settings/render_opt.h) holds one table of every render
optimisation: its name, what it makes cheaper, whether it is on by default, and its tolerance.

- The draw code asks `render_opt::enabled(Opt::...)` and takes the reference path (the code as it
  was before the optimisation) when it is off. The question is one array read after the first call,
  so a draw may ask it each time.
- `OPENRAC_RENDER_OPT_OFF=name,name` switches the named entries off for a run, and
  `OPENRAC_RENDER_OPT_OFF=all` every one. Spaces around a name and empty items are ignored; a name
  that is no entry's is logged as a warning and switches nothing. The variable is read once, at the
  first question ([DEBUGGING.md](DEBUGGING.md)).
- `render_opt::set` and `render_opt::reset` switch entries between frames for the tests and the
  benchmark.
- The tolerance is zero (byte-identical frames) unless the entry says how many of a frame's pixels
  may differ and by how much in a channel. A tolerance is the maintainers' to accept, in the
  package's report.

Shader arithmetic has one FP16 path, enabled by default on Vulkan devices supporting
`shaderFloat16`. It covers eligible colour, lighting, probe GI, GTAO and water
calculations. Positions, depth reconstruction, shadow comparisons, probe visibility, water
normal derivatives, shadow-filter weights/accumulation and specular angles retain FP32.
Shader interfaces and storage layouts are unchanged. OpenGL and unsupported Vulkan devices use FP32. Set
`OPENRAC_RENDER_OPT_OFF=shader-float16` to use FP32 renderer arithmetic. FSR's vendor history
filtering has its separate `fsr-float16` entry; disable both entries for an entirely FP32 run.
The shader-float16 equivalence check permits a difference of 2/255 per channel, measured on the
synthetic enhanced scenarios on Mesa llvmpipe. This is a rounding tolerance,
not a promise of identical pixels; strict algebraic GTAO references run in FP32.

The twelve older `*_OFF` switches of [RAC1_GPU_DRIVEN.md](RAC1_GPU_DRIVEN.md) stay what they are;
no optimisation adds an environment variable of its own.

A new entry is an enumerator of `render_opt::Opt` and a row of the table in `render_opt.cpp` at the
same place, and a section on this page: what it changes, the counter it lowers with its numbers
before and after, and how its frames are shown to be the same.

A lossy entry also follows the Enhanced setting "Effects detail" (the presets set it): it is on
only at its highest detail or below. `probe-fast-blended`,
`shadow-far-alternate` and `water-mesh-coarse` are on at Medium and Low. `blended-early-light`
and `shadow-far-quarter` are on at Low. Early Lit cache quality has its own setting and presets
select Normal. `set()` in the tests switches a registry entry on at any detail.

| Name | Default | Tolerance | What it does |
|---|---|---|---|
| `registry-selftest` | on | none (exact) | Draws nothing. The entry the registry's own tests and the equivalence harness's switch. |
| `vk-draw-clock` | on | none (exact) | The Vulkan draw reads the clock for `vk_draw_ms` only while the debug tools measure (R-03). |
| `vk-state-skip` | on | none (exact) | The Vulkan draw records dynamic state and binds only when they differ from what its command buffer holds (R-03). |
| `static-buffers-device-local` | on | none (exact) | A static GL buffer of 64 KiB or more gets device memory at its first draw and lets its CPU copy go ([R-05](#r-05-static-buffers-in-device-memory)). |
| `static-buffers-force-staging` | off | none (exact) | With the entry above, fills that memory by a staging copy even where device memory is mappable, so the tests take that path on every machine ([R-05](#r-05-static-buffers-in-device-memory)). |
| `texture-prepare` | on | none (exact) | A level's textures are created, uploaded and mipped at its load (`LevelScene::upload`), not by the first draw that uses them ([R-13](#r-13-a-levels-textures-made-at-its-load)). |
| `vk-draw-cache` | on | none (exact) | The Vulkan draw finds its pipeline by a hashed fixed key and its descriptor set through arrays kept for their capacity, with no heap allocation ([R-04](#r-04-an-allocation-free-draw)). |
| `gpu-resident-instances` | on | none (exact) | Static instances are registered in device memory at the level's upload; a view's GPU-driven batch of them sends only its planes, PVS and a group record ([R-15](#r-15-static-instances-resident-on-the-gpu)). |
| `camera-visibility-reuse` | on | two pixels per 1280x720, maximum channel delta 41 | Depth and colour share GPU visibility while the view, instances and recording remain unchanged. |
| `shadow-static-cache` | off | none (exact) | A sun cascade's static casters are kept in a cache target and copied into the shadow atlas while the cascade's key is unchanged; only the mobys are drawn over them. Off: the copy costs more GPU time than it saves on both measured machines ([R-18](#r-18-a-static-shadow-cache-shipped-off)). |
| `shadow-draw-cache` | on | none (exact) | Static shadow index ranges and material classification are prepared at level upload. Visibility, instance selection and cascade matrices remain live; mobys retain the original path. |
| `shadow-scroll-reuse` | on, experiment only | none (exact) | Reuse static cascade texels; disabling it redraws under the same fixed projection. |
| `present-single-copy` | on | none (exact) | The frontend's blit of the picture into the window waits and becomes one blit into the screen, where nothing else touches the window first ([R-07](#r-07-one-copy-to-the-screen)). |
| `vk-tight-sync` | on | none (exact) | Vulkan barriers name the stages and accesses they order, and only the copy to the screen waits for the swapchain image ([R-08](#r-08-barriers-that-name-their-stages)). |
| `pipeline-prewarm` | on | none (exact) | The pipelines earlier runs made are made again on a worker thread once their program links, from a manifest beside the pipeline cache ([R-10](#r-10-pipelines-made-ahead-on-a-worker)). |
| `present-timing` | off | none (exact) | Vulkan presents numbered and waited on, so the backend can say when one reached the screen; the FIFO latest-ready mode for the uncapped mode without tearing ([R-09](#r-09-presentation-timing)). |
| `vk-extended-dynamic-state` | off | none (exact) | Cull, front face, depth and stencil state recorded by the draw as Vulkan 1.3 dynamic state instead of baked into each pipeline; off because the synthetic scene has no program drawn with more than one such state ([R-11](#r-11-fixed-state-as-dynamic-state-shipped-off)). |
| `moby-pose-in-place` | on | none (exact) | `set_instances` writes the mobys' poses into their groups when they and their order are unchanged, and `set_palette` sends nothing when the joints are unchanged ([R-16](#r-16-mobys-posed-in-place)). |
| `shadow-atlas-discard` | on | none (exact) | The shadow atlas pass neither loads nor stores its unsampled colour and its stencil ([R-16](#r-16-mobys-posed-in-place), lane RB's note). |
| `spirv-disk-cache` | on | none (exact) | What glslang made of each program and stage is kept beside the pipeline cache, so a warm start and a level load run no glslang ([R-12](#r-12-spir-v-kept-between-runs)). |
| `vk-persistent-descriptors` | on | none (exact) | On the path without bindless materials, a descriptor set binding only textures, samplers and the frame's ring is kept across frames instead of made each frame ([R-14](#r-14-descriptor-sets-kept-across-frames)). |
| `vk-last-pipeline` | on | none (exact) | Each program keeps its last graphics pipeline and the whole key it was found by; a draw with the same key takes it back before hashing the key or looking it up ([vk-last-pipeline](#vk-last-pipeline-a-programs-last-pipeline)). |
| `vk-draw-check-reuse` | on | none (exact) | A draw with the same pass, attachments and attachment use as the last checked draw skips the check against the pass's declaration ([vk-draw-check-reuse](#vk-draw-check-reuse-one-check-per-draw-state)). |
| `vk-sampled-image-reuse` | on | none (exact) | Graphics draws reuse the resolved view and sampler for a texture unit when its image allocation, mip range and sampler parameters match. Layout checks and image read tracking still run for each draw. |
| `vk-material-record-fast-path` | on | none (exact) | Native material pages skip texture capacity lookups when all sampler roles fit. Packed records hash two 32-bit words at a time while retaining exact record comparison and one index per indirect draw. |
| `fsr-motion-batch` | on | none (exact) | Enhanced Vulkan with FSR only: the object-motion pass instances consecutive objects of one geometry and material from one pose buffer instead of one draw per object ([fsr-motion-batch](#fsr-motion-batch-object-motion-in-batches)). |
| `gtao-direct-depth` | on | none (exact) | GTAO's colour composite (levels without an active probe bake) samples the prepass's own depth instead of a copy of it ([gtao-direct-depth](#gtao-direct-depth-the-composite-without-a-depth-copy)). |
| `vk-buffer-direct-fill` | on | none (exact) | Supplied buffer data replaces the CPU mirror without a preceding zero fill; complete subdata replacements do not recover obsolete bytes. |
| `fsr-palette-reuse` | on | none (exact) | Previous displayed joint matrices retain texture storage and skip unchanged uploads. |
| `water-step-barriers` | on | none (exact) | Adjacent water solver substeps share one memory dependency instead of recording it twice. |
| `shadow-dry-shaders` | on | none (exact) | Dry casters use shadow vertex variants without unused water attachment code. |
| `probe-translucent-tiles` | on | none (exact) | Blended lighting uses depth-independent tile masks over the same selected probe regions. |
| `shadow-frame-reuse` | on | none (exact) | Early lighting uses the current shadows already rendered before atmospheric transport. |
| `motion-blur-unique-seeds` | on | none (exact) | Later jump-flood passes test each distinct propagated source once per receiver. |
| `motion-blur-setup-reuse` | on | none (exact) | Unchanged flood uniforms persist between frames without setup-only program switches. |
| `shadow-geometry-cull` | on | none (exact) | Opaque terrain omits conservative chunks outside the shadow map and submits compatible ranges together. |
| `effect-quad-shader` | on | none (exact) | Material-approved surface-zero quads omit water vertex, reflection and probe machinery while retaining atmosphere. |
| `effect-setup-reuse` | on | none (exact) | Water constants and per-program atmosphere bindings are set once per effects pass. |
| `water-mesh-reuse` | on | none (exact) | Reuses immutable rest-height candidates and bit-matching water subdivision plans; Z selection, UVs and colours stay live. |
| `effect-strip-shader` | on | none (exact) | Material-approved surface-zero strips without UV animation use the existing plain effect shader. |
| `fsr-object-history-reuse` | on | none (exact) | Retains history nodes for surviving object identities and erases vanished identities each displayed frame. |
| `moby-glow-skip` | on | none (exact) | The mobys' two glow draws leave out the triangles with no glow packet vertex, whose every fragment they would discard ([moby-glow-skip](#moby-glow-skip-glow-draws-without-the-faces-they-discard)). |
| `vk-pipeline-library` | on | none (exact) | A new pipeline is linked at once from parts built ahead; a worker builds the optimised one and swaps it in. Desktop only ([vk-pipeline-library](#vk-pipeline-library-pipelines-linked-from-parts)). |
| `gl-state-warmup` | on | none (exact) | OpenGL: saves each draw state per driver and draws it once into a private target at level load, so driver recompiles happen there ([OpenGL's states behind the loading screen](#opengls-states-behind-the-loading-screen)). |
| `opaque-depth-gequal` | on | none (exact) | Opaque colour over the reused prepass depth tests GEQUAL instead of EQUAL. Every surface it draws is in the prepass, so the same fragments pass; Adreno keeps its low-resolution Z (LRZ) on for GEQUAL without depth writes and turns it off for EQUAL ([opaque-depth-gequal](#opaque-depth-gequal-lrz-over-the-reused-depth)). |
| `vertex-position-stream` | on | none (exact) | A level's vertex positions sit in a tight buffer of their own, 12 bytes a vertex instead of 72. Shadow, depth and velocity passes, and a tile GPU's binning, read positions only ([vertex-position-stream](#vertex-position-stream-a-tight-buffer-for-positions)). |
| `shadow-far-alternate` | on at Medium and Low detail | 25% of pixels, any value (measured: see the section) | The sun's cascades 1 to 3 are drawn every other frame, 1 in turn with 2 and 3, while this frame's receivers fit the cascade as it was drawn. A kept cascade is sampled with the matrix it was drawn with ([shadow-far-alternate](#shadow-far-alternate-far-cascades-every-other-frame)). |
| `motion-blur-half-flood` | on | 1% of pixels by at most 32 | Motion blur quality Performance: the blur's jump flood runs on a half-resolution seed grid, a quarter of its pixels in every pass. The first flood offers every render pixel of a cell, and the gather still tests each display pixel against the trail. |
| `vk-program-keep` | on | none (exact) | Vulkan: a deleted program's shader modules, layouts and pipelines are kept, and the next link of the same shaders takes them. A level's load links the programs of the level before, so it makes no pipelines again ([vk-program-keep](#vk-program-keep-pipelines-kept-across-level-loads)). |
| `water-mesh-coarse` | on at Medium and Low detail | 5% of pixels by at most 64 | Enhanced water: each baked shape is split again at load to one unit instead of half a unit, the same midpoints, about a quarter of the triangles. On the Odin 3 the water's 283k triangles a frame bound the effects pass (1.5 ms at any render scale). Waves keep their shading per pixel; only the surface's shape is coarser. |
| `water-strip-cull` | on | none (exact) | Enhanced water: a strip whose box, grown by four units for the waves, lies outside the view is not drawn. The game sends water strips the camera cannot see, and each one costs its dense triangles' vertex work and binning. |
| `early-lighting-quarter` | on at Normal cache quality | 5% of pixels by at most 64 | Early lighting (GI and the near cascades' look-up) runs once per 4x4 pixels instead of 2x2, a quarter of the compute work; the colour passes pick the nearest of the cell's samples as before. Lighting edges are coarser. |
| `blended-early-light` | on at Low detail | 25% of pixels, any value | The static blended passes (the soft fringes of leaves and bushes, glass) read the early lighting the opaque passes cached, from the cached surface they lie on, and that of the nearest cached surface where they lie on none (the original lighting only with no cached surface around). The fringes then match their opaque cores. Probe light per blended pixel costs about 2.5 ms at native 1080p on the Odin 3. |
| `shadow-far-quarter` | on at Low detail | 25% of pixels, any value | With `shadow-far-alternate`, a frame draws one far sun cascade in turn (1, 2, 1, 3): cascade 1 every other frame, 2 and 3 every fourth, each kept while this frame's receivers fit inside it as drawn. On the Odin 3 at native 1080p cascades 2 and 3 together cost about 1.5 ms in the frames that draw them. |
| `vk-pass-tape` | on, Adreno before 650 | none (exact) | A deferred pass's commands are kept on the CPU and recorded into the frame's own buffer at the pass's end, not into a secondary buffer. Adreno before 650 turns its low-resolution Z off for a pass run from a secondary buffer ([vk-pass-tape](#vk-pass-tape-lrz-on-older-adreno)). |

Its tests are `render_opt` (the table, and the parsing of the variable: a name, a list, `all`, an
unknown name kept apart; it runs in the headless preset too) and `render_opt_environment` (the
variable as ctest sets it, read and applied, with its warning).

## The counters

The Vulkan backend counts what it records as it records it, into `vkgl::SubmissionCounters`
([`vkgl.h`](../../port/renderer/vulkan/vkgl.h)): cumulative from the moment a context opens, read
by a test or the benchmark with `vkgl::submission_counters()`. Each count is an add where the work
happens, with no clock, no allocation and no test of whether anyone is looking. Once per frame,
`present()` publishes them as gauges of the frame (`stats::gauge`), which the F3 overlay shows and
`--debug-dump` writes ([DEBUGGING.md](DEBUGGING.md), "The frame dump"); that publication is the one
place that asks whether the debug tools are measuring.

A gauge shows the frame's own part of a counter, or, where the table says "total", the counter as
it stands. The last column names the package of phase R whose result the counter decides.

| Gauge | Frame or total | What it counts | Counted in | Decides |
|---|---|---|---|---|
| `vk_cmds_recorded` | frame | Every `vkCmd*` recorded, the kinds below added up | each call site | R-03 |
| `vk_cmds_bind_pipeline` | frame | `vkCmdBindPipeline` | `vkgl_draw.cpp`, `vkgl_pipelines.cpp`, `gpu_draw.inc` | R-03 |
| `vk_cmds_bind_descriptors` | frame | `vkCmdBindDescriptorSets` and `vkCmdPushConstants` | the same | R-03, R-14 |
| `vk_cmds_bind_buffers` | frame | `vkCmdBindVertexBuffers` and `vkCmdBindIndexBuffer` | `vkgl_draw.cpp` | R-03 |
| `vk_cmds_dynamic_state` | frame | `vkCmdSetViewport`, `vkCmdSetScissor`, `vkCmdSetBlendConstants`, the three `vkCmdSetStencil*` | `vkgl_draw.cpp` | R-03, R-11 |
| `vk_cmds_draw` | frame | `vkCmdDraw`, `vkCmdDrawIndexed`, `vkCmdDrawIndexedIndirect` | `vkgl_draw.cpp`, `vkgl_commands.cpp` | R-03 |
| `vk_cmds_barrier` | frame | `vkCmdPipelineBarrier` | every barrier | R-08 |
| `vk_cmds_copy` | frame | `vkCmdCopy*`, `vkCmdBlitImage`, `vkCmdResolveImage` | `vkgl_resources.cpp`, `vkgl_gl.cpp`, `vkgl_present.cpp`, `gpu_draw.inc` | R-07 |
| `vk_cmds_dispatch` | frame | `vkCmdDispatch` | `vkgl_pipelines.cpp`, `gpu_draw.inc` | |
| `vk_cmds_render_pass` | frame | `vkCmdBeginRendering` and `vkCmdEndRendering` | `vkgl_commands.cpp`, `vkgl_gl.cpp` | R-06 |
| `vk_cmds_query` | frame | `vkCmdWriteTimestamp`, `vkCmdResetQueryPool` (the GPU timers) | `vkgl_commands.cpp` | |
| `vk_cmds_other` | frame | `vkCmdClearAttachments` and the debug labels | `vkgl_commands.cpp` | |
| `vk_pipelines_created` | total | Graphics and compute creations on the drawing thread; excludes prewarm workers | `vkgl_internal.h` | R-10, R-11 |
| `vk_pipelines_created_after_warmup` | total | Of those, the ones made after the warm-up `vkgl::begin_pipeline_warmup(N)` started (N frames after the benchmark's level upload); 0 until it is called | the same | R-10 |
| `vk_pipelines_linked` | total | Pipelines a draw linked from parts (vk-pipeline-library); not in `vk_pipelines_created` | `vkgl_pipelines.cpp` | vk-pipeline-library |
| `vk_mode_pipelines` | total | Pipelines specialised with a program's modes: compiled for their first draw; subsequent draws reuse the exact variant | `vkgl_pipelines.cpp` | mandatory shader variants |
| `vk_descriptor_sets_allocated` | frame | Descriptor sets allocated, the material pages' included | `vkgl_pipelines.cpp`, `gpu_materials.inc` | R-14 |
| `vk_descriptor_writes` | frame | `VkWriteDescriptorSet` entries written | `vkgl_pipelines.cpp`, `gpu_materials.inc`, `gpu_draw.inc` | R-14 |
| `vk_render_passes` | frame | Render passes begun | `vkgl_commands.cpp`, `vkgl_gl.cpp` (a depth resolve) | R-06, R-07 |
| `vk_attachment_load_bytes` | frame | Bytes the passes read in: each attachment whose load op is LOAD, its texel bytes times the render area times its samples (a depth and stencil image once, loaded when either aspect is) | `vkgl_commands.cpp`, `vkgl_gl.cpp` | R-06 |
| `vk_attachment_store_bytes` | frame | Bytes written back: each attachment whose store op is STORE, and a resolve's target, measured the same way | the same | R-06 |
| `vk_barriers` | frame | Pipeline barriers recorded | every barrier | R-08 |
| `vk_barriers_all_commands` | frame | Of those, the ones with `ALL_COMMANDS` as their source or destination stage | every barrier | R-08 |
| `vk_submits` | frame | `vkQueueSubmit`: one per frame, and one per read-back (`glReadPixels`, `glFinish`) | `vkgl_commands.cpp` | R-08 |
| `vk_frames_presented` | total | Frames ended by `present()` | `vkgl_present.cpp` | |
| `vk_fullscreen_copies` | frame | Copies, blits and resolves whose destination is the default framebuffer's size or the screen's | each copy | R-07 |
| `vk_barrier_all <site> in <section>` | frame | The `ALL_COMMANDS` barriers by the code that recorded them (`graph pass`, `graph image`, `buffer writes`, `image layout`, ...) and the section open then | every barrier | R-08 |
| `vk_pass_end <why> in <section>` | frame | Render passes ended before the frame's end, by what ended them (`target`, `copy`, `sample`, `compute`, `barrier`, `submit`, `present`, `other`: `PassEnd`) and the stats section open then; on a tiled GPU each one stores the attachments and the next pass loads them | `end_rendering` and its callers | R-06 |
| `vk_fullscreen_copy in <section>` | frame | The full-screen copies above, by the section open then | `count_copy` | R-07 |
| `vk_ring_bytes` | frame | Bytes taken from the frame's upload ring (vertices, indices, uniforms, texels); the older `vk_ring_kb` is the same in KiB | `vkgl_commands.cpp` | R-05, R-15 |
| `vk_texture_creations` | frame | Images made: textures, render targets, the default framebuffer, mip chains made again | `vkgl_resources.cpp` | R-13 |
| `vk_texture_upload_bytes` | frame | Texel bytes staged for upload into images | `vkgl_resources.cpp` | R-13 |
| `vk_buffer_static_bytes_host_visible` | total | Bytes of the buffers that stopped changing and got memory of their own, where that memory is host-visible (`vmaGetAllocationMemoryProperties`) | `vkgl_resources.cpp` | R-05 |
| `vk_cpu_mirror_bytes` | total | The bytes of the CPU copies the backend keeps of GL's buffers, now | `vkgl_gl.cpp` | R-05 |
| `vk_buffer_zero_fill_bytes` | frame | CPU buffer-mirror bytes zeroed by `glBufferData` | `vkgl_gl.cpp` | vk-buffer-direct-fill |
| `vk_buffer_mirror_restore_bytes` | frame | Discarded CPU buffer-mirror bytes recovered from mapped, staged or device memory | `vkgl_resources.cpp` | vk-buffer-direct-fill |
| `vk_gpu_payload_bytes` | frame | Bytes the CPU writes for the GPU-driven instances: each batch's view and instances as `gpu_make_batch` builds them, and the page header, groups, commands and payload `gpu_record` copies into the mapped input page | `gpu_draw.inc` | R-15 |
| `vk_shader_compiles` | total | glslang runs: each shader checked at `glCompileShader`, each program compiled at `glLinkProgram`, the GPU-driven and material programs | `shader_compiler.cpp` | R-12 |
| `shader_compile_s` | total | The seconds those runs took | `shader_compiler.cpp` | R-12 (informs) |
| `pipeline_compile_s` | total | Driver pipeline creation seconds, including overlapping prewarm work | `vkgl_internal.h` | informs |
| `pipeline_creation_calls` | total | Backend driver creation attempts, including speculative and failed calls | `vkgl_internal.h` | informs |

The gauges the backend published before (`vk_draws`, `vk_draw_api_calls`, `vk_pipelines_made`,
`vk_ring_kb`, `vk_uniform_*`, `vk_descriptor_sets`, `vk_gpu_*`, `vk_draw_ms`, `vk_present_ms`,
`vk_wait_ms`) are unchanged.

`render_opt_vulkan` draws a fixed scene (six full-screen triangles a frame for three frames, on the
64 by 64 default framebuffer of a hidden window) and checks that the counters follow: every draw is
a recorded draw command, the commands recorded are at least the draws, and each frame without a
read-back is one submit. It prints the counters, as the section on R-01 below quotes them.

## Time per pass

Every pass the frame runs is a `stats::Scope` ([common/stats.h](../../port/common/stats.h)): CPU
time always, GPU time as well (`stats::kGpu`) where the backend has timestamp queries. Each
timed section is a row of the F3 overlay and of each frame in `--debug-dump`. The milliseconds
inform; on a shared machine they are noise beside the counters.

When a context opens, the Vulkan backend reads its queue's `timestampValidBits` and the device's
`timestampPeriod` and logs one line, `vulkan: gpu timestamps: yes (64 valid bits, 1 ns a tick)` or
`vulkan: gpu timestamps: no (...)`; the gauge `vk_gpu_timestamps` is 1 or 0 each frame. With no
timestamps the GPU columns stay empty and the CPU columns are still there.

The sections, by where they are taken:

| Where | Sections | GPU time |
|---|---|---|
| The frontend (`game/common/frontend.cpp`) | `render`, `swap` | no |
| `Renderer::render` (`renderer/renderer.cpp`) | `frame clear`, `world depth prepass`, `probe coverage selection`, `world opaque colour`, one per bucket renderer (its name), `texture retire` | the prepass, selection and opaque colour, and each renderer that does not time itself; `frame clear` and `texture retire` are CPU work |
| GTAO (`enhanced/renderer/gtao.cpp`) | `gtao`, `GTAO depth copy`, `GTAO horizons`, `GTAO filter` | yes, but `gtao` |
| Early lighting (`enhanced/viewer/early_lighting.cpp`) | `early GI and cascades` | yes |
| `LevelScene` (`scene/level_*`, `scene/shadow_*`) | `shadow atlas`, `sun0 map` to `sun3 map`, `Ratchet shadow`, `shadow clear`, `sky colour`, one per layer | yes, as `OPENRAC_SUN_TIMING_DETAIL` chooses for the cascades |
| The GPU-driven culling (`renderer/vulkan/draw/gpu_draw.inc`) | `GPU instance visibility` | yes |
| The Vulkan present (`renderer/vulkan/presentation/vkgl_present.cpp`) | `vulkan present` (acquire, the copy to the screen, submit, present), `vulkan frame wait` (the fence of the frame two back) | no |

`frame clear`, `texture retire`, `vulkan present` and `vulkan frame wait` came with R-01; the rest
were there. Not timed on their own yet, because their files belong to other packages:
`LevelScene::upload` (a level's upload, at the level's load), and `LevelScene::set_palette` and
`set_instances` with its `build_groups` (the moby joint palette and instance groups, which the
frontend's `draw_kept` hands the scene before its `render` section opens), so no section holds their
time. `LevelScene::prepare_shadows` (the cascades' culling on the CPU) runs inside the pass that
calls it and is counted in that pass's time. PROGRESS.md's follow-ups list them for the scene's
packages.

## R-01: the counters, the timers and the registry

**What changed.** The registry (`renderer/settings/render_opt.h`, the entry `registry-selftest`), the
counters of `vkgl::SubmissionCounters` and their gauges, the four CPU sections above and the
timestamp line. No draw, submit or image changes: every count is an add beside the call it counts,
and the gauges are written only while the debug tools measure.

**Equivalence.** Nothing draws differently, so the proof is the existing image tests passing
unchanged: on the Mac every Vulkan test of the release preset (`viewer_vulkan`, whose fixtures
compare CPU and GPU frames byte for byte with their draw and triangle counts, `vulkan_uniform`,
`vulkan_uniform_reference`, `renderer_*_vulkan`, `sun_shadow_*`, `hero_shadow_vulkan`, `gtao_*`,
`early_lighting_vulkan`, `probe_gpu_vulkan`, `enhanced_rendering_*`), and the same again with
`OPENRAC_RENDER_OPT_OFF=all`; on box1 the whole release preset, the OpenGL tests included (they
skip on the Mac, which has no GL context in an agent's session).

**The counters on `render_opt_vulkan`'s scene** (six triangles a frame, three frames, 64 by 64).
Before R-01 none of these existed; the older gauges are unchanged. The counts are the same on both
machines; the attachment bytes differ because each device has its own depth format
(`VK_FORMAT_D32_SFLOAT_S8_UINT`, 8 bytes, on MoltenVK; `VK_FORMAT_D24_UNORM_S8_UINT`, 4 bytes, on
the NVIDIA driver), so a counter is compared on one machine, before against after.

| Counter | Mac (M5 Max, MoltenVK 1.4.2, macOS 27.0) | box1 (GTX 1070, NVIDIA 580.178.04, Vulkan 1.4.312, Manjaro) |
|---|---|---|
| `vk_cmds_recorded` | 165 | 165 |
| `vk_cmds_draw` | 18 | 18 |
| `vk_cmds_dynamic_state` | 108 | 108 |
| `vk_cmds_bind_descriptors` | 18 | 18 |
| `vk_cmds_bind_pipeline` | 3 | 3 |
| `vk_cmds_barrier` | 9 | 9 |
| `vk_cmds_render_pass` | 6 | 6 |
| `vk_cmds_query` | 3 | 3 |
| `vk_render_passes` | 3 | 3 |
| `vk_attachment_load_bytes` | 98,304 | 49,152 |
| `vk_attachment_store_bytes` | 147,456 | 98,304 |
| `vk_barriers`, of them `ALL_COMMANDS` | 9, 9 | 9, 9 |
| `vk_submits` | 3 | 3 |
| `vk_descriptor_sets_allocated`, `vk_descriptor_writes` | 3, 0 | 3, 0 |
| `vk_pipelines_created` (total) | 1 | 1 |
| `vk_texture_creations` (total: the dummy image, the default colour and depth) | 3 | 3 |
| `vk_shader_compiles` (total) | 3 | 3 |

Already visible: of 165 commands for 18 draws, 108 are dynamic state set again before every draw
(six a draw) and 18 descriptor binds of an unchanged set, which is what R-03 removes.

**Milliseconds, as information.** The five image tests `vulkan_uniform`, `viewer_vulkan`,
`renderer_shader_vulkan`, `renderer_direct_vulkan` and `world_gl_smoke_vulkan`, one after another,
five runs each (the first run on the Mac starts with a cold pipeline cache): on the Mac 0.93 s
before and 0.93 s after (median; 0.91 to 2.05 and 0.91 to 1.95), on box1 1.46 s before and 1.44 s
after (1.45 to 1.49 and 1.43 to 1.45). No change beyond the noise.

Measured with:

```sh
cd port && cmake --preset release && cmake --build --preset release
OPENRAC_GL_API=vulkan OPENRAC_VULKAN_VALIDATION=1 ./build/release/render_opt_test --vulkan
ctest --preset release -R '^(vulkan_uniform|viewer_vulkan|renderer_shader_vulkan|renderer_direct_vulkan|world_gl_smoke_vulkan)$'
```

The synthetic benchmark and the equivalence test, with the baseline table and the commands for
real levels, are R-02's, below.

## The synthetic scene, the benchmark and the equivalence test

Three test programs on one synthetic scene, all in a hidden window: nothing is shown, no picture is
written, no retail data is read.

**The scene** ([`port/tests/render_fixture.h`](../../port/tests/render_fixture.h)) is built in
memory from a seed, with no clock: 4,000 static instances (ties and shrubs) whose 70 meshes add up
to about 1,000,000 triangles, 140 materials (two to a mesh; every tenth a cutout, every
seventeenth blended), 600 RGBA8 textures of 32 to 256 texels a side with their mip chains, 300 live
mobys of 46 skinned classes with an 8-joint palette each (one in ten blended), terrain, a sun, and a
fifth of the static instances small (0.3 units) and 1,200 to 2,400 units past the end of the
camera's walk, under one pixel there at 1080p. It is drawn through `LevelScene` and the renderer's
buckets as the frontend's `draw_kept` draws a level: each frame the mobys' palette and instances
are handed to the scene (`set_palette`, `set_instances`) and the renderer runs. Between two ticks
the mobys are blended from one tick to the next, as the frontend blends them.

The scenarios (`--scenario`): `walk` (the camera walks corner to corner, the mobys move), `static-mobys`
(the camera still), `turn` (the camera turns on the spot), `between` (three pictures between two
ticks, a quarter of a tick apart), `reupload` (the level uploaded again halfway, as a level change
does). A later package adds a scenario when its change needs one.

**The benchmark**, `openrac_render_bench` ([`port/tests/render_bench.cpp`](../../port/tests/render_bench.cpp)),
draws a scenario at `--size` (1920x1080 by default) for `--frames` pictures after `--warmup`
pictures and prints one JSON line per frame (its sections with CPU and GPU milliseconds, its
counters, every gauge) and a summary line (the picture times' median, 95th percentile and maximum,
the first picture after the upload, and the counters of the load, the warm-up and the measured
frames). It counts the heap allocations its drawing thread makes inside each frame's render call
(`bench_heap_allocs`) by replacing the global `operator new` in that program only. Options:
`--enhanced on|off` (sun cascades and GTAO), `--gpu-driven on|off`, `--materials on|off`
(the native material path against the individual one), `--cache cold|warm` (a private pipeline
cache folder, removed at exit; warm draws the run twice in one process and reports the second),
`--opt-off LIST`, `--camera`, `--between K`, `--msaa N`, `--tris N`, `--seed N`, and `--level DIR`
for an extracted level. `render_bench_smoke` runs ten frames of it at 640x360.

**The runner**, [`port/tools/perf/render_bench.py`](../../port/tools/perf/render_bench.py), runs the
benchmark over a matrix, five times a setting, checks that the counters come out the same in every
run, and prints the counters per frame, the run totals and the milliseconds (the median of the runs,
lowest to highest). The reduced matrix (the default) is the base setting (walk, cold cache,
GPU-driven, materials) and one change of it at a time; `--full` is every combination of Enhanced,
GPU-driven, materials, cache and camera. Results go to `port/build/render-bench/` (ignored by git).
`--compare BEFORE AFTER` prints two saved results with a percentage per counter, and
`--compare-opt NAME` the matrix with registry entry NAME on and off, the table each later
package's report gives.

**The equivalence test**, `render_equivalence_vulkan`
([`port/tests/render_equivalence_test.cpp`](../../port/tests/render_equivalence_test.cpp)), draws
the reduced scene at 80 by 45, eight frames a scenario, under the validation layer.
The first and last frame use High shadows and the others Medium, retaining both resize directions.
It first checks that the scene is drawn at all (more than 5% of its first frame is over the clear colour),
then draws every scenario twice, Enhanced off and on, and requires identical frames: every later
proof rests on the driver drawing alike twice. One verified default run is retained per scenario
and mode. Each registry entry then draws the opposite of its default state and compares against
those frames with the entry's tolerance, byte for byte unless it states one. Default-off entries
and environment overrides use the same rule. This avoids repeating unchanged default draws while
retaining every on/off comparison and discarded-attachment check. Baseline determinism uses
fresh scenes. Each registry entry builds its own renderer with the selected shader configuration,
then reuses it across scenarios; the reupload scenario still replaces its scene resources.
Discard checks likewise use separate renderers for poisoned and retained attachments, sharing
each renderer across scenarios while keeping exact frame comparisons.
The self-test entry is compared as well, as the harness's check of itself: its reference path is in
the fixture (`SceneRenderer::selftest_reference_path`). The validation layer must report nothing.

Vulkan tests use private shader/pipeline caches under the build's `test-cache/vulkan`.
A CTest fixture removes only those cache files before the tests start. Fresh scene instances
can then reuse compiled shaders without reading a player's cache or another test's manifest.
Explicit cache overrides remain intact. Cache and presentation tests share a CTest resource lock;
equivalence and sun-shadow image tests may overlap other work, with two Mesa rendering workers
per process. CI runs at most two test processes. Probe, GTAO, horizon-reference and scrolling-shadow
matrices occupy both worker slots to bound memory use or retain CPU throughput.
Only the probe matrix also limits Mesa to two workers while running alone; the other exclusive
matrices retain Mesa's default worker count.
The equivalence scene uses two registry shards. A required setup fixture verifies fresh-scene
determinism, synchronous versus batched capture, and poisoned versus retained attachments once
for both shards. Reference draws create fresh driver objects; paired draws may reuse immutable
objects and must match those independent pixels. It writes ephemeral RGBA8 baselines under the
build's `test-cache`. Readers check executable identity, device/driver, initial optimisation
settings, shape and checksum; a failed setup prevents consumers running.
Baselines are regenerated each CTest run, not checked-in
goldens or a persistent cross-device cache.

Optimisations absent from the generic scene have explicit owners in
[`render_equivalence_policy.h`](../../port/tests/render_equivalence_policy.h). Required focused
tests exercise temporal motion/history, blur, water simulation/effects, presentation and MSAA.
The scene shards retain both enhanced and compatibility runs, every scenario and every frame
for the remaining entries. `ctest --preset enhanced -L render-equivalence --parallel 2` includes
the setup, focused fixtures and both halves. `--opt NAME` remains available for scene-owned
entries; feature-owned names report the CTest command that exercises their implementation.

Scene comparisons opt into a bounded, context-local pool of immutable Vulkan program objects.
Reused bytecode and layout modes must match exactly; each GL link still resets uniforms and
descriptors. Cache/compilation/lifecycle comparisons bypass the pool, and player launches never
enable it. Ordinary frames are copied exactly into an RGBA8 snapshot atlas, then read back once
per scenario. The deliberate depth-pass readback remains to exercise recording splits.

Rendering test logs report phase wall time, glslang time, driver pipeline creation time,
compile counts and test program reuse. Drawing includes readback; it is not a GPU-only timing.
Driver compilation may overlap on prewarm workers, so its durations need not add up to wall time.
Driver calls include speculative prewarming; `pipelines` counts drawing-thread creations.
Enhanced CI prints these timings from its JUnit report, including successful tests.

Local WSL software Vulkan (Mesa 26.0.8/LLVM 21.1.8), cold Mesa caches, validation,
`GALLIVM_PERF=nopt` and two CTest slots: the equivalence command took 1,351.09 s before and
765.63 s after. The latter includes the shared setup and required feature fixtures, replacing
scene runs that did not exercise those features. The longest scene shard fell from 1,350.32 s
to 222.31 s; its partner took 205.20 s. These are single samples of test wall time, not game GPU
timings or a cross-driver guarantee. Scene-owned entries keep all seven scenarios, eight frames
and both rendering modes, with their existing tolerances.

The spatial GTAO matrix also opts into immutable program retention after its fresh-driver
lazy-quality compilation assertions. `gtao_test --fresh-programs` runs the same rendering checks
without retention for paired timings. Two alternating cold-cache software Vulkan pairs with
validation, `GALLIVM_PERF=nopt` and two Mesa workers averaged 107.62 s fresh versus 66.11 s
retained. Driver creation calls fell from 253-254 to 49; all scene assertions were preserved.
These local test timings varied with host load and are not game GPU measurements.

Linux CI also retains Mesa's driver-keyed shader cache between runs, capped at 1 GiB per job.
The enhanced Ubuntu job uses `GALLIVM_PERF=nopt` to reduce Mesa's LLVM compilation cost for
these short runs. Shaders, geometry, validation and image comparisons still execute. Its cache
is separate from normal-compiler runs.
The GTAO horizon-reference test clears this override: its long arithmetic matrix benefits from
optimised shader execution more than shorter compilation.

Surface-normal checks share scene setup across authored normal signs, retaining separate mesh
data and all skinning, cutout and MSAA cases. Effects-only checks load lighting metadata without
compiling unused scene meshes. GTAO builds each quality kernel on first use, so tests and games
that use one quality do not compile the other. Its image tests retain compatible scene setup
across qualities, keeping every size, MSAA case and quality-switch comparison.
The shadow reference test retains production reference-filter coverage; standalone kernels
unaffected by that switch run in the normal test.
Probe receiver-normal checks share shaders and probe textures across six separate meshes,
retaining both windings, all authored normal signs and both camera sides.

A one-pixel negative-control error at 80 by 45 was rejected in all 14 scenario/mode comparisons.

## The baseline

`python3 port/tools/perf/render_bench.py --synthetic --reduced --sections`, release preset
(RelWithDebInfo), 1920x1080, 60 measured frames after 10, five runs a setting, on 2026-10-23:

- **Mac**: Apple M5 Max, macOS 27.0, MoltenVK 1.4.2 (Vulkan 1.4.357 in `vulkaninfo`).
- **box1**: NVIDIA GeForce GTX 1070, driver 580.178.04, Vulkan 1.4.312, Manjaro Linux (kernel 6.18).

The counts are the same on both machines and in every run, except where a device's own choices
enter: the attachment bytes (MoltenVK's depth format is `D32_SFLOAT_S8_UINT`, 8 bytes a texel;
NVIDIA's `D24_UNORM_S8_UINT`, 4) and the heap allocations (the C++ libraries differ: libc++ on the
Mac, libstdc++ on box1). Each counter is compared on one machine, before against after.

Per measured frame, both machines (Mac / box1 where they differ):

| Counter | base (walk, cold) | enhanced | gpu-driven off | materials off |
|---|---|---|---|---|
| draw calls (the renderer's) | 1,460 | 2,934 | 1,459.6 | 1,460 |
| triangles | 1,390,692 | 6,996,294 | 767,778 | 1,390,692 |
| `vk_cmds_recorded` | 174 | 287 | 17,554.6 | 14,654 |
| `vk_cmds_draw` | 10 | 16 | 1,459.6 | 1,460 |
| `vk_cmds_dynamic_state` | 60 | 96 | 8,757.8 | 8,760 |
| `vk_cmds_bind_descriptors` | 31 | 45 | 4,378.9 | 1,461 |
| `vk_render_passes` | 1 | 4 | 1 | 1 |
| `vk_attachment_store_bytes` | 24,883,200 / 16,588,800 | 187,895,808 / 125,263,872 | as base | as base |
| `vk_barriers`, of them `ALL_COMMANDS` | 10, 5 | 27, 22 | 5, 5 | 10, 5 |
| `vk_fullscreen_copies` | 0 | 2 | 0 | 0 |
| `vk_ring_bytes` | 169,984 | 181,096 | 482,102 | 175,504 |
| `vk_descriptor_sets_allocated`, `vk_descriptor_writes` | 5, 615 | 13, 676 | 4, 612 | 939, 3,755 |
| `vk_texture_upload_bytes` (the moby palette) | 163,840 | 163,840 | 163,840 | 163,840 |
| `vk_gpu_payload_bytes` | 2,839,984 | 9,824,307 | 0 | 2,839,984 |
| `bench_heap_allocs` | 7,103 / 7,118 | 16,191 / 16,231 | 7,102 / 7,117 | 12,787 / 12,802 |

Per run, both machines:

| Counter | base (walk, cold) | enhanced | warm cache | materials off |
|---|---|---|---|---|
| pipelines made in the load and warm-up | 7 | 16 | 4 | 6 |
| pipelines made in the measured frames | 0 | 0 | 0 | 0 |
| `vk_texture_creations` in the warm-up (each texture twice: its image, then its mip chain) | 1,201 | 1,208 | 1,201 | 1,201 |
| texel bytes uploaded in the warm-up | 58,949,632 | 58,949,636 | 58,949,632 | 58,949,632 |
| glslang runs in the load | 38 | 69 | 38 | 15 |

The static camera, the pictures between ticks and the half size give the base's counts, but the
attachment bytes at half size (a quarter).

Milliseconds, information only (median of five runs, lowest to highest):

| Timing | Mac base | Mac enhanced | box1 base | box1 enhanced |
|---|---|---|---|---|
| picture (CPU: the render call and present) | 0.81 (0.79 to 0.82) | 1.86 (1.85 to 1.87) | 1.10 (1.09 to 1.11) | 3.12 (3.12 to 3.17) |
| first picture after the upload | 71.9 (70.2 to 75.5) | 123.2 (122.9 to 124.3) | 116.0 (115.2 to 116.7) | 190.3 (189.3 to 1,613.9) |
| the upload | 108.8 (108.0 to 114.5) | 547.6 (542.3 to 578.2) | 185.1 (184.6 to 191.8) | 644.3 (639.1 to 653.5) |
| glslang in the load, seconds | 0.07 | 0.19 | 0.14 | 0.36 |

On a warm cache the first picture is 43.8 ms on the Mac and 95.0 ms on box1 (cold: 71.9 and 116.0).

GPU time per pass, box1 (median of the first run's frames; a dash where the pass is timed by its
parts): ties solid 0.092 ms, shrubs 0.091, terrain 0.078, mobys opaque 0.076, mobys glow 0.065,
GPU instance visibility 0.035; with Enhanced, the depth prepass 0.152, the shadow atlas 0.267,
early GI and cascades 0.135, world opaque colour 0.112, GTAO 1.30 (depth copy 0.378, horizons
0.530, filter 0.387). At half size (960x540) the world passes take the same GPU time (ties solid
0.090 against 0.092, mobys opaque 0.072 against 0.076): on this scene they are bound by vertices,
not by pixels. The frame wait is 0.001 ms in the base setting and 0.29 ms with Enhanced: the GPU
keeps up with the CPU except in Enhanced mode on box1. On the Mac the GPU column is only meaningful
for a pass of its own (the shadow atlas 0.162 ms, GTAO's horizons 0.138 and filter 0.119, the
culling 0.025): MoltenVK's timestamps inside one render pass read about 0.002 ms whatever the pass
draws, since a tiled GPU runs a pass's draws together.

CPU time per pass, Mac / box1 (base): mobys 0.357 / 0.640 ms, ties 0.086 / 0.143, shrubs 0.072 /
0.112, terrain 0.004 / 0.009, GPU instance visibility 0.018 / 0.124.

### Which numbers decide which gate

- **G1** (R-22, R-23, R-24) is not decided by the synthetic scene: it needs the maintainers' E1
  numbers from a real level (the submit and present share of the game thread's frame). The bench
  gives the CPU side here: the render call and present take 0.81 ms (Mac) and 1.10 ms (box1) at
  1,460 draws, far from 6 ms.
- **G2** (R-20, Hi-Z occlusion) asks for world passes bound by vertices with many instances hidden,
  or overdraw above two fragments a pixel. The half-size test shows the world passes vertex-bound
  on box1; how many instances are hidden needs a real level (level_12) and an indoor one, with
  Enhanced on.
- **G4** (R-17) is R-16's report: the moby layer's CPU per between-frame. The base gives mobys
  0.357 ms (Mac) and 0.640 ms (box1) of CPU per picture at 300 mobys, and the `between x3`
  setting the same per picture; R-16 measures it again.
- Each firm package's own counter is in the tables above: `vk_cmds_recorded` and its kinds (R-03),
  `bench_heap_allocs` (R-04), `vk_ring_bytes` and the host-visible bytes (R-05),
  `vk_attachment_store_bytes` (R-06), `vk_fullscreen_copies` (R-07), `vk_barriers_all_commands`
  (R-08), the pipelines after the warm-up (R-10, R-11), the glslang runs (R-12), the textures made
  in the warm-up (R-13), the descriptor sets and writes with materials off (R-14),
  `vk_gpu_payload_bytes` (R-15).

### The maintainers' commands for real levels

The level is the editor's port export of it (`manifest.json` beside `placements.json`,
`extractor/port.py`); with the release preset built:

```sh
python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_01 --reduced --sections --label level_01
python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_12 --reduced --sections --label level_12
# one setting by hand, as JSON lines
port/build/release/openrac_render_bench --level assets/port/rac1/pal/level_12 --enhanced on --frames 300
# a package's entry on and off on a real level
python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_12 --compare-opt NAME
```

On a real level the camera walks its bounds from one corner to the other, and the live mobys are
300 of the level's own classes, each walking a circle the seed places (the game's own mobys need
the game running, which the benchmark does not).

## R-03: no clock per draw, state and binds recorded when they change

**What changed** (`renderer/vulkan/draw/vkgl_draw.cpp`, `vkgl_internal.h`, `vkgl_commands.cpp`):

- `vk-draw-clock`. Every draw read `Clock::now()` twice for `measures.draw_s`. Its only readers are
  the gauges `vk_draw_ms` and `vk_draw_us_each`, published only while `stats::enabled()`, so the
  clock is now read only then; `vk_draws` still counts every draw. The `OPENRAC_FRAME_COST` line
  does not show `draw_s` and is unchanged.
- `vk-state-skip`. Every draw that was not merged into an indirect batch recorded six dynamic-state
  commands (viewport, scissor, blend constants, stencil reference, compare and write masks) and
  bound its descriptor set, the material set and its push constant, its vertex buffers and its
  index buffer, whether or not the command buffer held them. `Context::recorded`, a
  `RecordedState`, remembers what was last recorded into the frame's main command buffer, and a
  draw records only the commands whose values differ (compared by their bytes, so the blend
  constants' -0 and +0 stay apart). Vulkan keeps that state for the life of a command buffer; the
  tracker is forgotten at every begin of rendering and every begin of the command buffers, which
  is more often than Vulkan needs, and a change of pipeline layout forgets the sets and the push
  constant. The pipeline was tracked already (`Context::bound_pipeline`).
- The `OPENRAC_GPU_MARKERS` read in the timed scopes (REPORT C4) already goes through
  `common/env.h` since P2-20, and is compiled only with `-DOPENRAC_GPU_MARKERS=ON`; nothing changed
  there.

**The counter**, per measured frame of `render_bench.py --synthetic --compare-opt vk-state-skip`
(the entry off, then on), 1920x1080, five runs a setting. The counts are the same on the Mac and on
box1, and in every run:

| Setting | `vk_cmds_recorded` | `vk_cmds_dynamic_state` | `vk_cmds_bind_descriptors` |
|---|---|---|---|
| base (walk, cold; also warm, static, between, half size) | 174 to 98 (-43.7%) | 60 to 6 (-90.0%) | 31 to 27 (-12.9%) |
| enhanced | 287 to 194 (-32.4%) | 96 to 24 (-75.0%) | 45 to 44 (-2.2%) |
| gpu-driven off | 17,554.6 to 3,293.1 (-81.2%) | 8,757.8 to 6 (-99.9%) | 4,378.9 to 1,475.6 (-66.3%) |
| materials off | 14,654 to 2,982 (-79.7%) | 8,760 to 6 (-99.9%) | 1,461 to 1,461 (0%) |

Draw commands, draw calls, triangles, render passes, barriers, submits, ring bytes, descriptor sets
and writes, and pipelines are the same with the entry on and off. With materials off every draw
has a descriptor set of its own (one per texture binding), so its binds stay: that is R-14's.
`bench_heap_allocs` is unchanged (the per-draw allocations are R-04's). `vk-draw-clock` changes no
counter.

**Milliseconds, as information** (the picture's CPU time, median of five runs, entry off to on):

| Setting | Mac | box1 |
|---|---|---|
| base | 0.81 to 0.82 | 1.09 to 1.06 |
| enhanced | 1.95 to 1.99 | 3.23 to 3.31 |
| gpu-driven off | 1.28 to 0.93 (-27%) | 1.69 to 1.17 (-31%) |
| materials off | 1.32 to 1.11 (-16%) | 1.64 to 1.28 (-22%) |

Where the GPU-driven batches already merge the draws (base, enhanced) the difference is in the
noise; on the per-draw paths a quarter of the picture's CPU time goes. `vk-draw-clock` on against
off is within the noise on both machines (Mac within 1%, box1 between -11% and +14% on pictures of
about 1.1 ms).

**Equivalence.** `render_equivalence_vulkan` compares both entries on and off in every scenario,
Enhanced off and on, byte for byte, under the validation layer: identical, no validation message,
on both machines, and again with `OPENRAC_GPU_DRIVEN_OFF=1` and with `OPENRAC_GPU_MATERIALS_OFF=1`
(run by hand, the per-draw paths where the tracker skips most). The tracker's risk is a wrong
viewport, scissor or stencil state in some draw; the image tests that exercise those passed
unchanged with the entries on and with `OPENRAC_RENDER_OPT_OFF=all`: `vulkan_uniform`,
`renderer_direct_vulkan` (2D, scissor-heavy), `sun_shadow_vulkan` (indexed viewports) and the
rest of the Vulkan set. The fixture gained no scenario: the per-draw modes above are its scene
with thousands of state changes a frame.

Measured with:

```sh
python3 port/tools/perf/render_bench.py --synthetic --compare-opt vk-state-skip
python3 port/tools/perf/render_bench.py --synthetic --compare-opt vk-draw-clock
OPENRAC_GL_API=vulkan OPENRAC_VULKAN_PIPELINE_CACHE=off OPENRAC_VULKAN_VALIDATION=1 \
  OPENRAC_GPU_DRIVEN_OFF=1 ./port/build/release/render_equivalence_test
```

On real levels the maintainers' command is
`python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_12 --compare-opt vk-state-skip`.

## R-04: an allocation-free draw

**What changed** (`renderer/vulkan/pipelines/vkgl_pipelines.cpp`, `vkgl_draw.cpp`, `vkgl_internal.h`,
`vkgl_gl.cpp`), all behind `vk-draw-cache`:

- **The pipeline lookup.** `pipeline_for` turned its `PipelineKey` (376 bytes) into a
  `std::string` at every draw, one heap allocation, to look it up in an
  `unordered_map<std::string>`. `PipelineTable` keeps each pipeline once with two indexes: a flat
  table of slots found by a 64-bit hash of the key's bytes (FNV-1a over its 8-byte words, then
  SplitMix64's finaliser), which compares the whole key on a hit, so a collision can never return
  another key's pipeline; and the string index, which the reference path still uses. The key is
  zeroed whole before it is filled, so its padding is part of what is compared. A deleted
  program's pipelines leave both indexes (`erase_program`).
- **The temporaries.** The draw's list of sampled textures and `descriptors()`'s blocks, key,
  writes and infos were vectors made each time. They are now `Context::scratch`'s, cleared and
  filled again so their capacity stays. A program's sets of the frame are `Program::set_cache`:
  the keys' words in one array and a fixed table of 512 slots, compared word for word on a hash
  hit, cleared with the frame (its capacity kept) and holding at most 256 sets, as the map it
  stands beside did. The reference path is the code as it was, sharing the frame's reset and the
  uniform upload (`begin_program_sets`), `descriptor_key` and `write_set` with the cached one.
- The 8-bit index emulation, which no renderer reaches (REPORT C6), logs a warning the first
  time a draw takes it.

Not done as the brief planned, for the maintainers to note: there is **no state epoch**. A draw
still fills its pipeline key and its set's key, and finds them in the tables. Skipping that work
when no GL setter ran would also need a bump from every input the keys read that no setter
touches: a buffer's ring slice, a uniform upload, the frame's ring, `glDeleteBuffers` turning an
input into the default one, a texture specified again with another format, and the indexed
viewports (set in `vkgl.cpp`, outside R-04's paths). A missed bump draws with a wrong pipeline or
a stale set; the allocation the brief targets is gone without that risk. For the same reason the
per-program sampler list and the vertex-input description are not cached: neither allocated.

**The counters**, per measured frame of `render_bench.py --synthetic --compare-opt vk-draw-cache`
(the entry off, then on), 1920x1080, five runs a setting:

| Setting | `bench_heap_allocs`, Mac | per draw, Mac | `bench_heap_allocs`, box1 | per draw, box1 |
|---|---|---|---|---|
| base (walk, cold; also warm, static, between, half size) | 7,103 to 1,235 | 4.87 to 0.85 | 7,118 to 1,250 | 4.88 to 0.86 |
| enhanced | 16,917 to 2,272 | 5.77 to 0.77 | 16,957 to 2,312 | 5.78 to 0.79 |
| gpu-driven off | 7,102 to 1,235 | 4.87 to 0.85 | 7,117 to 1,250 | 4.88 to 0.86 |
| materials off | 12,787 to 33 | 8.76 to 0.02 | 12,802 to 48 | 8.77 to 0.03 |

On the individual path (materials off) the draw allocates nothing: what is left is about 30 a
frame outside the draws. With the native material path about 1,200 a frame are left, less than one
a draw; they are made outside R-04's files (`gpu_materials.inc`'s page of material records, filled
again each frame, and the GPU-driven batches of `gpu_draw.inc`), and PROGRESS.md lists them.

`vk_pipelines_created` (7 in the load and warm-up, 16 Enhanced, 0 in the measured frames),
`vk_descriptor_sets_allocated` (5 a frame, 13 Enhanced, 939 materials off) and
`vk_descriptor_writes` (615, 681, 3,755) are the same with the entry on and off on both machines:
the same keys give the same pipelines and sets, and no two keys were merged. Every other counter
is unchanged too.

**Time, as information.** `vk_draw_us_each` (the backend's CPU time a draw, median of 3 runs of 60
frames), off to on: Mac 0.344 to 0.258 microseconds (base), 0.490 to 0.324 (materials off); box1
0.610 to 0.485, 0.673 to 0.544. The picture's CPU time, median of five runs, off to on: Mac 0.87 to
0.76 ms (base), 2.03 to 1.79 (Enhanced), 1.15 to 0.93 (materials off); box1 1.29 to 1.18 ms
(GPU-driven off) and 1.41 to 1.21 (materials off).

**Equivalence.** `render_equivalence_vulkan` compares the entry on and off in every scenario,
Enhanced off and on: identical on both machines, with no validation message, and again by hand
with `OPENRAC_GPU_DRIVEN_OFF=1` and with `OPENRAC_GPU_MATERIALS_OFF=1`. `vulkan_uniform` gained the
cache's own test, written before the change and passing on the code before it: for a blend factor,
a depth function, a vertex attribute's format and a bound texture, states A and B draw different
pixels and, after A, B, A with no draw between, the draw is A's again and makes no new pipeline;
then a program whose pipeline was made before the others' is deleted and every state is drawn
again (the validation layer reports a destroyed pipeline bound: a first version of
`erase_program` built on `std::remove_if` destroyed the wrong pipelines, and this check is what
fails on it). `vulkan_uniform`, `vulkan_uniform_reference` (`OPENRAC_VK_UNIFORM_REUSE_OFF`) and
the rest of the Vulkan set pass with the entry on and with `OPENRAC_RENDER_OPT_OFF=all`.

Measured with:

```sh
python3 port/tools/perf/render_bench.py --synthetic --compare-opt vk-draw-cache
./port/build/release/openrac_render_bench --materials off --opt-off vk-draw-cache
```

On real levels the maintainers' command is
`python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_12 --compare-opt vk-draw-cache`.

## R-05: static buffers in device memory

**What changed.** A GL buffer filled by `glBufferData` with a static usage (`GL_STATIC_DRAW`,
`_READ`, `_COPY`) and of 64 KiB or more gets a copy of its own at its first draw
(`vkgl_resources.cpp`, `make_resident`). Before, it went through the frame's ring for three frames
and then into host-visible memory, which a discrete GPU without resizable BAR reads over the bus
at each draw. Where the device's largest device-local heap has a mapped memory type (unified
memory: Apple silicon, integrated GPUs; or resizable BAR), the copy is one mapped allocation
written in place: device memory already, nothing to copy. Elsewhere it is device-only memory,
filled by a copy from a staging buffer in the recording's `upload` command buffer, which runs
before `main` draws and is ordered before it by the barrier at the end of `upload`.

Once the copy exists, the buffer's CPU copy (its mirror) is let go. Every reader of its bytes calls
`buffer_bytes`, which reads them back first and keeps them from then on:

| Reader | Where | Served by |
|---|---|---|
| `glBufferSubData` (the rest of the buffer stays) | `vkgl_gl.cpp` | the read-back; the buffer then leaves the at-once path and takes the three-frame rule, as before |
| A per-instance attribute, copied into the ring each frame (`persistent = false`) | `resolve` | the read-back |
| 8-bit indices, widened to 16 bits on the CPU | `vkgl_draw.cpp` | the read-back |
| A uniform block shorter than its declaration, padded on the CPU (`block_buffer`) | `vkgl_pipelines.cpp` | `glBindBufferBase(GL_UNIFORM_BUFFER)` reads it back and keeps that buffer's mirror for good |
| The GPU-driven instances' bounds and payload (`gpu_make_batch`) | `gpu_draw.inc` | not needed: those buffers are drawn per instance and never get a copy of their own, so their mirror stays |

The read-back takes the bytes from mapped memory, or from the staging buffer while the copy it
feeds is not submitted yet, or else with a command buffer of its own: a barrier behind every
earlier transfer, a copy to a mapped buffer, a submit with its own fence and a wait. It leaves the
frame's command buffers, GPU-driven pages and descriptor sets as they are, so it may happen in the
middle of a draw. The backend has no `glGetBufferSubData`, `glMapBuffer` or `glCopyBufferSubData`.

Registry: `static-buffers-device-local` (on); `static-buffers-force-staging` (off) takes the staging
path on a mappable device too, wherever the device has device-only memory (MoltenVK has).

**The counters.** `openrac_render_bench --warmup 3 --frames 10` (1920x1080, the base setting), the
load, the three frames after it and the ten measured frames, master at `51188bc3` against R-05; the
same in all five runs on each machine:

| Counter | Mac before | Mac after | box1 before | box1 after |
|---|---|---|---|---|
| `vk_ring_bytes`, three frames after the upload | 73,402,848 | 57,821,184 | 73,402,848 | 57,821,184 |
| `vk_cpu_mirror_bytes` after those frames | 5,710,008 | 516,120 | 5,710,008 | 516,120 |
| `vk_buffer_static_bytes_host_visible` added in those three frames | 0 | 5,193,888 | 0 | 0 |
| the same added in the measured frames (the old three-frame rule) | 5,193,888 | 0 | 5,193,888 | 0 |
| `vk_ring_bytes`, `vk_submits`, `vk_barriers` per measured frame | 169,984, 1, 10 | the same | 169,984, 1, 10 | the same |

The ring takes 15,581,664 bytes fewer in the first three frames: three copies of the scene's
5,193,888 bytes of static vertices and indices. The mirror falls by the same 5,193,888 bytes; the
516,120 left are the dynamic and instance buffers. On box1 (no resizable BAR) the static buffers
are now in device-only memory: 0 host-visible bytes, against 5,193,888 before. On the Mac
(unified memory) the same bytes are host-visible before and after, as expected; they arrive
three frames earlier. The gain is RAM everywhere and bus traffic on a discrete GPU without
resizable BAR; nothing on Apple GPUs. With Enhanced on the mirror falls from 14,010,556 to
8,816,668 bytes and the ring by the same 15,581,664. Once the scene has settled the per-frame
counters are the same as before, so `render_bench.py --synthetic --compare-opt
static-buffers-force-staging` (and `static-buffers-device-local`) show +0.0 percent on every
counter of their tables; the table does not list the mirror and host-visible totals, which the
bench's summary line carries.

Milliseconds, information only (median of five runs, lowest to highest), the picture's CPU time,
against master at `51188bc3`: Mac 1.93 (1.58 to 2.13) before, 2.09 (1.70 to 2.43) after, with the
Mac under other load; box1 1.12 (1.11 to 1.13) before, 1.13 (1.12 to 1.28) after. Within the
spread; the `--compare-opt` runs on box1 agree within 3 percent but for one row (14 percent, its
own spread).

**Equivalence.** `render_equivalence_vulkan` draws both entries on and off in every scenario,
Enhanced off and on, the level re-upload included: identical frames (0 pixels differ) on both
machines. `vulkan_buffer` (new) draws a 128 KiB static vertex buffer and index buffer and reads
the picture back after the first frames, after `glBufferSubData` in the first frame and later,
after `glBufferData` again, through 8-bit indices and as a uniform block, under the reference
path, the change and the staged change; it checks that the change's first frame takes neither
buffer through the ring and keeps no mirror, and that the staged path puts nothing in host-visible
memory. Its pixel checks passed before the change. `viewer_vulkan` and the other Vulkan image
tests pass unchanged, with `OPENRAC_RENDER_OPT_OFF=all` too; on box1 the OpenGL tests ran and
pass.

Commands:

```sh
cd port && cmake --preset release && cmake --build --preset release
ctest --preset release -R "vulkan|viewer|renderer|render_" --output-on-failure
python3 tools/perf/render_bench.py --synthetic --compare-opt static-buffers-force-staging
./build/release/openrac_render_bench --warmup 3 --frames 10
./build/release/openrac_render_bench --warmup 3 --frames 10 --opt-off static-buffers-device-local
```

On real levels (the maintainers'): `openrac_render_bench --level assets/port/rac1/pal/level_12
--warmup 3 --frames 10`, with and without `--opt-off static-buffers-device-local`, and the summary
line's `warmup` counters.

## R-10: pipelines made ahead on a worker

**What changed** (`renderer/vulkan/pipelines/vkgl_pipelines.cpp`, `vkgl_internal.h`, `vkgl_device.cpp`,
`pipeline_cache_file.*`, the new `cache_file.*`), behind `pipeline-prewarm`:

- **The manifest.** Every pipeline key the drawing thread makes is recorded with its program's
  identity: a hash of its SPIR-V stages and of whether it uses the material pages and dynamic
  uniforms (its layout), so the same shaders with the same defines are the same program in the
  next run whatever their GL names. At close the manifest is saved beside the pipeline cache
  (`<cache>.manifest`), in the envelope the cache uses, now one helper for both
  (`cache_file.h`: magic, length, FNV-1a hash, a temporary file and a rename). Its data says its
  format (`kManifestFormat`, which R-11 raises) and its key size, so another build's manifest is
  dropped whole. Each key carries the runs since one made or used it; a key unused for eight runs
  (a program no longer built) leaves the manifest, which holds at most 4,096 keys. Another build's
  manifest is removed with its cache.
- **The worker.** When a program links, the manifest's keys of its identity are queued for a
  worker thread (`PipelinePrewarm`, a `JoiningThread` the backend stops and joins first at close).
  It calls only `vkCreateGraphicsPipelines`, into the shared `VkPipelineCache` (internally
  synchronised), through `create_graphics_pipeline`, the creation split out of `pipeline_for`, so
  both threads make the same pipeline from the same key. A draw that needs a key the worker has
  made takes it into `Context::pipelines`; a key still queued is moved to the front and waited
  for, and one being made is waited for, so no key is made twice (a wait is never longer than the
  drawing thread's own compile would have been, plus the one job ahead of it); any other key is
  made as before. Nothing is skipped and no other pipeline stands in. A program's release takes
  its jobs back and waits for the one being made before its modules go.
- The trigger is the program's link, so the hooks are in `vkgl_gl.cpp` (`link_program`,
  `release_program`, one call each), and the tests wait for the worker through
  `vkgl::wait_for_pipeline_prewarm()` (`vkgl.h`): both outside the package's listed files, for the
  maintainers to note.

**The counter.** On the synthetic scene `vk_pipelines_created_after_warmup` is 0 before and after
in every setting: the warm-up of ten pictures already holds every first use. What the pre-warm
moves is the pipelines the drawing thread makes in the load and the warm-up, per run, of
`render_bench.py --synthetic --compare-opt pipeline-prewarm` (the entry off, then on; five runs):

| Setting | Mac | box1 |
|---|---|---|
| warm cache (the run drawn twice in one process; the second reported) | 4 to 0 | 4 to 0 |
| base, cold (a new process with no cache and no manifest) | 7 to 7 | 7 to 7 |
| enhanced, cold | 16 to 16 | 16 to 16 |

A first run on a new machine (cold) has nothing to make ahead, and says so. In the warm run the
four pipelines of the programs linked again are made on the worker. Every other counter is the
same with the entry on and off. `vulkan_prewarm` covers a new process: a first run draws three
states of a program and closes, and the second run's draws make none of the three.

**Time, as information** (the first picture after the upload, median of five runs, off to on):
warm cache Mac 14.5 to 13.7 ms, box1 6.7 to 6.7 ms; cold base Mac 22.4 to 22.5, box1 30.4 to
30.6; the upload itself is unchanged (Mac 142.6 to 142.3 ms warm). On the synthetic scene the
saving is small because the pipeline cache already makes the warm compiles cheap; a real level
with its tens of programs is the maintainers' measurement (below).

**Equivalence.** `render_equivalence_vulkan` compares the entry on and off in every scenario,
Enhanced off and on, byte for byte: identical on both machines, no validation message, and again
by hand with `OPENRAC_GPU_DRIVEN_OFF=1` and `OPENRAC_GPU_MATERIALS_OFF=1`. The pipelines are made
by the same function from the same keys. `vulkan_prewarm` (new) checks the second run, a run of
another program (nothing made ahead), the entry switched off (nothing made ahead) and a damaged
manifest (dropped, the draws make their own); it passed ten runs in a row on both machines.
`pipeline_cache_file` gained the manifest's checks (read back; another key size, cut short or
another magic dropped; a key of the wrong size not saved). Built with `-fsanitize=thread` on the
Mac, `vulkan_prewarm_test`, `vulkan_uniform_test`, `render_opt_test --vulkan` and
`pipeline_cache_file_test` ran with no ThreadSanitizer report.

Measured with:

```sh
python3 port/tools/perf/render_bench.py --synthetic --compare-opt pipeline-prewarm
ctest --preset release -R '^vulkan_prewarm$' --repeat until-fail:10
```

On real levels the maintainers' commands are two runs of the game on the same build (the first
writes the manifest), or
`python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_12 --compare-opt pipeline-prewarm`
(its warm-cache setting).

## R-11: fixed state as dynamic state, shipped off

**What changed** (`renderer/vulkan/pipelines/vkgl_pipelines.cpp`, `vkgl_draw.cpp`, `vkgl_internal.h`,
`vkgl_device.cpp`, `pipeline_cache_file.h`), behind `vk-extended-dynamic-state`, which ships
**off**:

- `PipelineKey` holds the cull mode, front face, depth test, depth write, depth compare, stencil
  test and stencil ops as one `FixedState`, which `fixed_state()` computes from the GL state for
  both paths, and says whether that state is dynamic. With the entry on, on a device of Vulkan 1.3
  (whose core extended dynamic state needs no feature: `vulkaninfo` gives the Mac's MoltenVK device
  API 1.4.357 with `extendedDynamicState = true`, box1's NVIDIA device 1.4.312 with the same), the
  key holds none of it, the pipeline declares the seven EDS1 states dynamic, and the draw records
  them through R-03's tracker, each command left out when the command buffer holds its value. A
  pipeline that bakes the state, bound after one that does not, makes the tracker forget it. Blend
  state, the vertex stride, primitive restart and the topology stay baked (MoltenVK's caveats on
  EDS2 and EDS3). The GPU-driven batches compare the fixed state before they merge two draws.
- The manifest's format is 2 (the key changed), so an R-10 manifest is dropped once.

**The counter.** `vk_pipelines_created` on a cold cache, per run, entry off to on, the same on both
machines:

| Setting | Pipelines (load and warm-up) | `vk_cmds_dynamic_state` per frame | `vk_cmds_recorded` per frame |
|---|---|---|---|
| base | 7 to 7 | 6 to 18 | 99 to 111 |
| enhanced | 16 to 16 | 24 to 57 | 198 to 231 |
| gpu-driven off | 4 to 4 | 6 to 18 | 3,294 to 3,306 |
| materials off | 6 to 6 | 6 to 18 | 2,983 to 2,995 |

No program of the synthetic scene is drawn with two different cull, depth or stencil states, so
the key had no such multiplicity to remove; the draws then record the state as commands too. As
the brief says for that case, the entry ships off. The per-program split of the keys was not
measured (the benchmark reports totals). A real level, whose shadow and depth-prepass passes may
draw one program with several depth states, is the maintainers' run:
`python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_12 --compare-opt vk-extended-dynamic-state`.
If it lowers the pipelines there, the entry's default can change in one line of `render_opt.cpp`.

**Time, as information.** The first picture after the upload and the picture time are within the
noise with the entry on and off on both machines (cold base: Mac 19.5 to 20.7 ms, box1 24.0 to
24.3 ms; picture Mac 0.717 to 0.712 ms, box1 0.981 to 1.004 ms).

**Equivalence.** `render_equivalence_vulkan` compares the entry on and off in every scenario,
Enhanced off and on: identical on both machines, no validation message (a dynamic state left unset
is one), and again by hand with `OPENRAC_GPU_DRIVEN_OFF=1` and `OPENRAC_GPU_MATERIALS_OFF=1`.
`vulkan_uniform` gained a case that draws one triangle a pixel five times in one pass with culling
and the front face toggled between the draws, with the entry on and off, and requires the same
pixels and the ones each winding gives.

## R-12: SPIR-V kept between runs

**What changed** (`renderer/vulkan/pipelines/shader_compiler.cpp`, the new `spirv_cache_file.*`, two calls in
`vkgl_device.cpp`), behind `spirv-disk-cache`:

- The open backend keeps a `SpirvCache`: each program `compile_program` made (its SPIR-V and the
  reflection the backend reads, encoded field by field) and each stage `check_stage` found to
  compile. An entry is found by a 64-bit FNV-1a hash of what was compiled (its kind, its sources
  after the defines were spliced in, and the compiler: glslang's version and the version of the
  backend's compile options, `kOptionsVersion`, raised with any change to them), and is taken only
  when a second hash of the same text, read from the other end, and its length match too: a
  collision of the key cannot hand one shader another's code. A failed compile is never kept.
- The cache is read when the backend opens, from `<pipeline cache>.spirv` in `cache_file.h`'s
  envelope (another format or another compiler drops it whole; another build's file goes with its
  pipeline cache), and written back at close when anything was added, never in a frame. With the
  pipeline cache off (`OPENRAC_VULKAN_PIPELINE_CACHE=off`) it keeps none. Only sources the port
  itself compiles are kept.

**The counter.** `vk_shader_compiles` (glslang runs) in the load, per run, of
`render_bench.py --synthetic --compare-opt spirv-disk-cache` (entry off, then on), the same on both
machines:

| Setting | glslang runs | `shader_compile_s`, Mac | `shader_compile_s`, box1 |
|---|---|---|---|
| warm cache (the second run in one process) | 38 to 0 | 0.03 to 0 | 0.05 to 0 |
| base, cold | 41 to 36 | 0.08 to 0.07 | 0.16 to 0.18 |
| enhanced, cold | 72 to 60 | 0.21 to 0.21 | 0.47 to 0.35 |
| materials off, cold | 18 to 17 | 0.05 to 0.05 | 0.10 to 0.10 |

A warm start runs no glslang. Even a cold run compiles fewer, because one load links some programs
more than once. **Time, as information** (median of five runs): the warm load takes 139 to 106 ms
on the Mac and 194 to 141 ms on box1; the first picture is unchanged (Mac 14.0 to 13.9 ms). On the
synthetic scene glslang's own time is small (R-02's baseline: 0.07 s on the Mac cold); a real
level's twenty-odd variants of `mesh.frag`, doubled for early lighting, are the maintainers'
measurement: two runs of the game on one build, comparing `vk_shader_compiles` and
`shader_compile_s` in `--debug-dump`.

**Equivalence**, in its strongest form here:

- `spirv_cache` (new, no GPU): a vertex and fragment pair, again with a define spliced in, and a
  compute stage, compiled by glslang, encoded as the cache keeps them and decoded, are the same
  program word for word and field for field, and compiling again gives the same words; a damaged
  encoding is no program; a saved cache reads back; a file cut short, with a byte changed or made
  by another compiler, and an entry whose key matches without its check, give nothing, so the
  program is compiled afresh.
- The Vulkan test set run twice in a row on one cache file (the second run's programs all from the
  cache, a 5.7 MB `.spirv`): every test passed both times on both machines, but
  `render_opt_vulkan`, whose check that the counters count a compile met a cache with nothing to
  compile; it now switches the entry (and R-10's pre-warm, which had the same effect on its
  pipeline count) off for its own draws.
- `render_equivalence_vulkan` uses a private cache, so its `spirv-disk-cache` comparison exercises
  cache hits against fresh compilation while requiring the same output pixels.

Measured with:

```sh
python3 port/tools/perf/render_bench.py --synthetic --compare-opt spirv-disk-cache
OPENRAC_VULKAN_PIPELINE_CACHE=/tmp/warm/pipelines.bin ctest --preset release -R "_vulkan$|vulkan_" -E render_equivalence -j 1   # twice
```

## R-14: descriptor sets kept across frames

**What changed** (`renderer/vulkan/pipelines/vkgl_pipelines.cpp`, `vkgl_internal.h`, `vkgl_resources.cpp`,
one loop in `vkgl_device.cpp`), behind `vk-persistent-descriptors`. Where the bindless material
path is off (older GPUs, Intel Macs, some Android devices; here `--materials off`), every texture
binding of every frame was a `vkAllocateDescriptorSets` and a `vkUpdateDescriptorSets`, because a
program's sets were dropped at each new frame: their key named the frame's ring. The uniforms are
a dynamic uniform buffer, so the ring's part of the key is one of its chunks, which live as long as
the backend.

- A set whose buffers are all ring chunks or the dummy buffer, and whose texel views are the dummy
  ones, is kept in `PersistentSets`, from pools that free one set at a time, under its per-frame
  key plus the program's serial (new at each link) and each sampled image's serial.
- `Image::serial` is new, given by `make_image` and never reused. A texture deleted and replaced,
  whose views may get the old Vulkan handles, therefore never finds the old set; that set is never
  bound again and leaves when evicted.
- At 4,096 sets the one bound longest ago, if no frame in flight may bind it, is freed (a bounded
  LRU in place of the per-frame cap of 256). A set naming a GL buffer or a texture buffer, whose
  handle may be given out again, is made each frame as before.
- Push descriptors (`VK_KHR_push_descriptor`) were the brief's alternative; they still write every
  descriptor at every draw, so `vk_descriptor_writes` would not fall, and kept sets were chosen.

**The counters**, per measured frame, entry off to on, 1920x1080; the counts are the same on the
Mac and box1:

| Setting | `vk_descriptor_sets_allocated` | `vk_descriptor_writes` | `vk_descriptor_reuses` (Mac) |
|---|---|---|---|
| materials off, Enhanced off | 939 to 1 | 3,756 to 4 | 522 to 1,460 |
| materials off, Enhanced on | 1,688 to 1,198 | 16,864 to 14,923 | 1,249 to 1,739 |
| base (materials on) | 5 to 1 | 616 to 604 | 1,456 to 1,460 |

With Enhanced the sets that stay are those of the passes that bind a GL uniform or storage buffer
(the probes' and the cascades' blocks), which may die with their handles reused, so they are made
each frame as before. `vk_cmds_bind_descriptors` and `bench_heap_allocs` are unchanged.

**Time, as information** (the picture's CPU time, median of five runs, off to on): materials off,
Enhanced off, Mac 0.88 to 0.81 ms, box1 1.107 to 1.044 ms; with Enhanced Mac 2.15 to 2.15, box1
3.111 to 3.089; base unchanged on both.

**Equivalence.** `render_equivalence_vulkan` compares the entry on and off in every scenario,
Enhanced off and on, byte for byte, in the default configuration and by hand with
`OPENRAC_GPU_MATERIALS_OFF=1` (the path the entry acts on) and `OPENRAC_GPU_DRIVEN_OFF=1`:
identical on both machines, no validation message. `vulkan_uniform` gained the case this design
risks, written before the change: eight rounds of a texture drawn, deleted and destroyed, and a
texture of another colour made and drawn, each requiring the new colour. `vulkan_uniform` and
`vulkan_uniform_reference` (`OPENRAC_VK_UNIFORM_REUSE_OFF`) pass; `vulkan_uniform`'s count of
sets made in a frame now allows a later round to find its sets kept.

Measured with:

```sh
python3 port/tools/perf/render_bench.py --synthetic --compare-opt vk-persistent-descriptors
./port/build/release/openrac_render_bench --materials off --opt-off vk-persistent-descriptors
OPENRAC_GL_API=vulkan OPENRAC_VULKAN_PIPELINE_CACHE=off OPENRAC_VULKAN_VALIDATION=1 \
  OPENRAC_GPU_MATERIALS_OFF=1 ./port/build/release/render_equivalence_test
```

On a real level, on a device without bindless or with `OPENRAC_GPU_MATERIALS_OFF=1`:
`python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_12 --compare-opt vk-persistent-descriptors`.

## R-13: a level's textures made at its load

**What changed** (`renderer/texture_pool.*`, `scene/level_renderer.cpp`, `tests/render_fixture.h`):

- `texture-prepare`. A texture of the pool was made by the first draw that used it
  (`TexturePool::gl_texture`: `glGenTextures`, `glTexImage2D`, `glGenerateMipmap`, the sampler
  parameters), so the first frame after a level change made every texture it saw, each an image, a
  staging copy and a blit chain in that frame's upload command buffer on Vulkan. That code is now
  `create_gl`, the one place a pool texture is made, and `TexturePool::prepare(handles)` runs it
  for every handle that has no GL texture yet. `LevelScene::upload` hands it every texture its
  materials draw with (colour and emission images, white where there is none) after its buffers,
  before it returns: while the level loads and no frame is shown. The uploads go in batches of at
  most 32 MiB of texels with a `glFinish` between two, and the load logs one verbose line
  (`level textures: 601 made at the load, 54.7 MiB uploaded, 72.9 MiB with mip chains, 2 batches`
  on the synthetic scene). Off, every texture is made at its first draw, as before.
- Not changed: textures made lazily by anything else (the HUD's, particles', uploaded and field
  textures) stay lazy; no placeholder and no per-frame budget (both would show). PR #43's 2x
  colours are still built at a texture's first draw with an edge-aware filter: they follow the
  frame's filter setting and each bind's wrap modes, which the load does not know.
- Lifetime: level textures were never evicted (`end_frame` drops only uploaded and field
  textures), so making them early changes when they appear, not how long they live. Memory: all of
  a level's material textures are resident from the load on, seen or not: 72.9 MiB with mip
  chains on the synthetic scene (600 textures; 54.7 MiB as uploaded).
- The fixture's `reupload` made the scene's textures again only in name: `LevelScene::release`
  keeps its texture handles, so a second upload into the same object appended 600 new handles and
  the materials drew the first ones. `SceneRenderer::reupload` now makes a new `LevelScene`, as the
  frontend's `use_level` does, so the scenario makes the level's textures again (1,201 images in its
  reload frame, before 1).

**The counter.** The benchmark publishes the counters once a present, so a frame's gauges also hold
whatever the load did since the last present; the summary's `load` and `warmup` counters are taken
by `vkgl::submission_counters()` around `SceneRenderer::open` and are exact. The warm-up is the
level's first ten frames. `render_bench.py --synthetic --compare-opt texture-prepare` (entry off,
then on), 1920x1080, five runs a setting, the same on the Mac and box1 and in every run:

| Setting | textures created in the first ten frames | texel bytes uploaded in them |
|---|---|---|
| base (walk, cold), warm cache, static camera, between x3, gpu-driven off, materials off, half size | 1,201 to 1 (the moby palette) | 58,949,632 to 1,638,400 (the palette, ten frames) |
| enhanced | 1,208 to 7 (the palette and six images of the Enhanced passes, made at their first frame) | 58,949,636 to 1,638,400 |

The level textures made inside the first ten frames go from 600 (1,200 images: each texture's
image, then its mip chain's) to 0, and their bytes from 57,311,236 to 0; the load makes them
instead (load counters: 3 images to 1,203). Every per-frame counter of the measured frames is the
same with the entry on and off (draws, triangles, commands, ring bytes, descriptor writes, heap
allocations).

On the `reupload` scenario (`openrac_render_bench --scenario reupload --warmup 0 --frames 40`,
the level uploaded again before frame 20), no frame after a load's first made a texture, entry on
or off: the synthetic camera sees all 600 materials in its first frame, so the whole cost is in that
frame. On a real level the camera finds materials as it moves, so with the entry off textures are
also made in later frames; with it on none are.

**Milliseconds, as information** (median of five runs, lowest to highest; entry off to on):

| Timing | Mac (M5 Max, MoltenVK) | box1 (GTX 1070) |
|---|---|---|
| the level's upload | 117.6 (116.1 to 121.0) to 206.1 (203.3 to 208.3) | 187.6 (186.1 to 194.9) to 303.2 (300.7 to 308.8) |
| its first picture | 76.4 (71.0 to 81.5) to 22.2 (22.0 to 22.9) | 133.1 (123.3 to 136.7) to 29.8 (28.8 to 30.4) |
| upload and first picture | 194.0 to 228.3 | 320.7 to 333.0 |
| the first picture after the reupload | 40.0 (39.7 to 43.2) to 13.9 (13.5 to 14.0) | 98.6 (89.5 to 103.2) to 6.8 (6.8 to 8.9) |

The first picture of a level loses 54 ms on the Mac and 103 ms on box1, and the load gains about
88 and 116 ms: the same work moved out of the frame loop, plus the two batches' `glFinish` waits.
The picture time of the measured frames is unchanged (within the noise on both machines).

**Equivalence.** `render_equivalence_vulkan` draws `texture-prepare` on and off in every scenario,
Enhanced off and on, the `reupload` one included (its first frames after the load are compared),
byte for byte under the validation layer: identical, no validation message, on the Mac and box1.
The whole release preset passes on both (the OpenGL tests, `viewer`, `viewer_es` and
`renderer_texture` among them, on box1; they skip on the Mac), and the headless preset on the Mac.
The change reaches the GL and GLES paths through the pool: `viewer`, `viewer_es` and
`renderer_texture` are the tests to run on a machine with a GL context.

Measured with:

```sh
python3 port/tools/perf/render_bench.py --synthetic --compare-opt texture-prepare
OPENRAC_GL_API=vulkan port/build/release/openrac_render_bench --scenario reupload --warmup 0 --frames 40
OPENRAC_GL_API=vulkan port/build/release/openrac_render_bench --scenario reupload --warmup 0 --frames 40 --opt-off texture-prepare
OPENRAC_LOG=verbose OPENRAC_GL_API=vulkan port/build/release/openrac_render_bench --frames 1 --warmup 0
```

On real levels the maintainers' commands are
`python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_01 --compare-opt texture-prepare`
(the warm-up rows) and the same for level_12.

## R-06: attachments a pass does not keep

**What changed.** The Vulkan backend carries out `glInvalidateFramebuffer`, for a framebuffer
object (colour 0, depth, stencil, depth-stencil) and for the default framebuffer (`GL_COLOR`,
`GL_DEPTH`, `GL_STENCIL`); before, it was not in the backend's table and the optional function was
null there. Dynamic rendering fixes a pass's store operations when the pass begins, before the
renderer says what it no longer needs, so a pass's draws are recorded
into a secondary command buffer (`main` points at it while the pass is open) and the pass is begun
in the frame's command buffer when it ends, with its operations chosen then
(`vkgl_commands.cpp`, `begin_deferred` and `end_deferred`):

- an aspect let go since the pass's last draw or clear is stored `DONT_CARE`;
- an aspect let go outside its pass (after the pass that drew it ended) is loaded `DONT_CARE` by
  the next pass on it;
- a draw or a clear after the call makes the attachment live again in the same pass, and a copy,
  blit, upload or depth resolve into an image makes it whole, so new data is never dropped.

`renderer/gl/gl.cpp` loads OpenGL ES's optional functions on the Vulkan backend too, so the
renderer's call at the end of the frame (`renderer.cpp`, the frame's depth and stencil) reaches the
backend. `renderer/gl/gl.h` does not change. Each pass records one command more
(`vkCmdExecuteCommands`, counted as other).

**What each pass reads and keeps.** The passes the synthetic scene's frame runs, from the
backend's own choice of operations (1920x1080, MSAA 1); the depth image is `D32_SFLOAT_S8_UINT` on
the Mac and `D24_UNORM_S8_UINT` on box1, one image for depth and stencil:

| Pass | Attachment | Loaded from | Stored for |
|---|---|---|---|
| Enhanced off: the frame (clear, sky, world, effects, HUD) | colour | cleared | the copy to the screen, and the next frame when it keeps its colour |
| | depth, stencil | cleared | nobody: let go at the frame's end (renderer.cpp), now not stored |
| Enhanced on, 1: the frame's clear, background and sky, until the shadow atlas begins | colour | cleared | pass 3 |
| | depth, stencil | cleared | pass 3 loads them; the world's depth prepass clears them in that pass after the sky's draws |
| Enhanced on, 2: the shadow atlas (3072 by 3072) | colour (RGBA8) | loaded | stored, though no pass samples it (follow-up for the scene's lane) |
| | depth | cleared | the world's colour passes sample it |
| | stencil | loaded (not cleared), so the whole depth image is read in | stored with depth |
| Enhanced on, 3: the world's depth prepass, then its opaque colour | colour | pass 1 | pass 4 |
| | depth, stencil | pass 1 | GTAO's depth copy and early lighting read the depth; pass 4 tests against it |
| Enhanced on, 4: blended work, effects, HUD | colour | pass 3 | the copy to the screen |
| | depth, stencil | pass 3 | nobody: let go at the frame's end, now not stored |
| MSAA 4: the frame | colour (4 samples) | cleared | the resolve's copy after the pass (R-07 moves it into the pass) |
| | depth, stencil (4 samples) | cleared | nobody: now not stored |

GTAO's passes and early lighting are compute dispatches and copies, not render passes, so they
have no attachments here. The present copy reads the frame's colour (R-07).
The scene renderer owns world and shadow attachments; see its
[module guide](../../port/scene/README.md#renderer-implementation).

**The counters.** `openrac_render_bench --warmup 3 --frames 10`, the registry entry off and on,
per measured frame, the same in all five runs (the counts are the same on both machines; the bytes
follow each machine's depth format):

| Setting | Mac store bytes, off / on | box1 store bytes, off / on | load bytes (both, unchanged) | passes |
|---|---|---|---|---|
| Enhanced off | 24,883,200 / 8,294,400 | 16,588,800 / 8,294,400 | 0 | 1 |
| Enhanced on | 187,895,808 / 171,307,008 | 125,263,872 / 116,969,472 | Mac 163,012,608, box1 108,675,072 | 4 |
| MSAA 4 | 99,532,800 / 33,177,600 | 66,355,200 / 33,177,600 | 0 | 1 |
| Enhanced on, MSAA 4 | 577,732,608 / 511,377,408 | 357,507,072 / 324,329,472 | Mac 445,022,208, box1 274,563,072 | 6 |

The depth and stencil stores of the passes nothing reads later are gone: 66.7 percent of the
frame's stores on the Mac and 50 percent on box1 without Enhanced, 8.8 and 6.6 percent with it,
where the shadow atlas and the passes before the last keep theirs. The loads do not change on this
scene: every pass that loads reads what an earlier pass of the frame stored for it.
`vk_cmds_recorded` grows by one a pass (98 to 99 a frame; 194 to 198 with Enhanced). A desktop
GPU gains nothing from this; a tiled one (Apple, Adreno) writes that much less to memory, which
the maintainers confirm with a capture (below).

Milliseconds, information only (median of five runs, lowest to highest), the picture's CPU time
off / on: Mac 0.87 (0.82 to 0.89) / 0.84 (0.82 to 0.87), Enhanced 2.01 / 2.13; box1 1.13 (1.12 to
1.27) / 1.12 (1.11 to 1.16), Enhanced 3.16 / 3.16. No change beyond the noise from recording each
pass into a secondary buffer.

**Discard validation.** Attachment discard is unconditional. The baseline fixture renders
every scenario in compatibility and enhanced modes, verifies deterministic pixels, and compares
those pixels against fresh runs with `vkgl::test_poison_discards(true)`. Poisoning replaces
discarded contents with garbage so later reads change the output and fail the comparison.
The Vulkan image tests (`renderer_*_vulkan`, `gtao_vulkan`,
`early_lighting_vulkan`, `enhanced_rendering_vulkan`, `sun_shadow_*`, `probe_gpu_vulkan`,
`viewer_vulkan`) pass with the entry on and with `OPENRAC_RENDER_OPT_OFF=all`. On box1 the OpenGL
tests ran too; R-06's one change in shared code (`renderer/gl/gl.cpp`) loads nothing new on an OpenGL
context.

Commands:

```sh
cd port && cmake --preset release && cmake --build --preset release
ctest --preset release -R "vulkan|viewer|renderer|gtao|early_lighting|enhanced_rendering|shadow|render_" --output-on-failure
```

**On a tiled GPU (the maintainers').** The gain is bandwidth on Apple GPUs and Adreno, which the
counters model but cannot measure. With Xcode on the Mac: build the release preset, run
`openrac_render_bench --enhanced on --frames 300` (or the game on level_12) under Instruments' Metal
System Trace or an Xcode GPU frame capture (Product, Profile, Metal System Trace; or the Debug
Navigator's Capture GPU Workload on the running program), once as is and once with
`OPENRAC_RENDER_OPT_OFF=attachment-discard`, and compare the render encoders' store actions (the
depth attachment's `Don't Care` against `Store`) and the memory-bandwidth counters (bytes written
by the GPU per frame). On Android, AGI's frame profiler shows the same as each render pass's
store operations and the GPU's external write bandwidth.

## R-15: static instances resident on the GPU

**What changed** (`renderer/vulkan/draw/gpu_draw.inc`, `vkgl.h`, `vkgl.cpp`, `vkgl_internal.h`,
`scene/level_instances.cpp`):

- `gpu-resident-instances`. For every group of terrain, ties and shrubs and every view (the camera,
  its PVS pass, each shadow view), `gpu_make_batch` copied each instance's 120 bytes of data and 32
  of bounds into the page payload, and `gpu_record` copied the payload again into the mapped input
  page, every frame, though static instances never change after the upload. `build_groups` now
  registers each static group once (`vkgl::gpu_register_instances`): its candidates, in the
  culling's 38-word layout, are appended to one array, which the first batch that needs it copies
  into a device-local storage buffer through the ring. A batch of a registered, unchanged buffer
  (its GL version) writes only the view, 58 words, and a group record whose first word carries
  `kGpuResidentBit`; the cull shader reads such a group's candidates from a fourth storage binding.
  The moby layer, regrouped each frame, keeps the payload copy.
- Lifetime: `LevelScene::release` calls `gpu_release_instances`; the device copy is destroyed by the
  frame slot's deferred list, after the slot that last bound it has retired. One recording binds one
  resident copy; a batch that would need a newer one (a level uploaded in the middle of a recording)
  takes the payload path for that recording. Ordered compaction, unknown bounds staying visible, the
  UI bypass and the shadow views' own planes are unchanged: the shader reads the same words from
  another buffer.
- The instance vertex buffers stay (the CPU path and the per-instance shadow paths draw from them),
  and so does the AMD persistent-buffer workaround of `vkgl_draw.cpp`.

**The counter**, per measured frame of `render_bench.py --synthetic --compare-opt
gpu-resident-instances` (entry off, then on), 1920x1080, five runs a setting, the same on the Mac
and box1 and in every run:

| Setting | `vk_gpu_payload_bytes` |
|---|---|
| base (walk, cold; also warm, static, between x3, materials off, half size) | 2,839,984 to 407,376 (-85.7%) |
| enhanced (camera, PVS pass and four sun cascades) | 9,824,306.9 to 1,310,295.5 (-86.7%) |
| gpu-driven off | 0 to 0 |

What is left is the views' 58 words and the moby layer's copied instances. Draw calls, triangles,
`vk_gpu_instance_batches`, `vk_gpu_instance_candidates`, `vk_gpu_completed_draws`,
`vk_gpu_completed_visible_instances` and `vk_gpu_completed_triangles` are the same with the entry on
and off: the same set is drawn. `vk_ring_bytes` per frame is unchanged (169,984; Enhanced 181,108):
the payload goes into the mapped input pages, not the ring; the resident copy is staged through the
ring once, in the first frame that draws (about 0.6 MB on this scene). `vk_descriptor_writes` is one
more per page with the entry on or off (616 base, before 615): the fourth binding is always written,
the input page standing in when no resident words are read. The glslang runs counted in the load go
from 38 to 41 with the entry on (cold cache): registering asks whether GPU-driven drawing is
active, which builds the three culling programs at the load instead of at the first frame. The
scene has 4,000 static instances; a scene of 8,000, as the brief named, needs the bench's instance
count, which `openrac_render_bench` does not offer yet.

**Milliseconds, as information** (the picture's CPU time, median of five runs, entry off to on):

| Setting | Mac (M5 Max, MoltenVK) | box1 (GTX 1070) |
|---|---|---|
| base | 0.84 to 0.80 | 1.15 to 1.00 |
| enhanced | 2.03 to 1.80 | 3.22 to 3.22 |
| static camera | 0.84 to 0.78 | 1.15 to 0.99 |
| materials off | 1.12 to 1.07 | 1.30 to 1.17 |

**Equivalence.** `render_equivalence_vulkan` draws the entry on and off in every scenario, Enhanced
off and on, the `reupload` one included (the level released and uploaded again while two frames are
in flight, the lifetime this design must get right), byte for byte under the validation layer:
identical, no validation message, on the Mac and box1. `viewer_vulkan`'s fixtures (stable
compaction, PVS changes, descriptor rollover, CPU against the GPU reference of
`tests/gpu_draw_reference.h`) and `hero_shadow_vulkan`, `sun_shadow_vulkan`,
`early_lighting_vulkan` and `probe_gpu_vulkan`, which consume the same batches, pass with the entry
on and with `OPENRAC_RENDER_OPT_OFF=all`. The whole release preset passes on both machines (the
OpenGL tests on box1), the headless preset on the Mac. The change is Vulkan's only: no GL test is
reached.

Measured with:

```sh
python3 port/tools/perf/render_bench.py --synthetic --compare-opt gpu-resident-instances
OPENRAC_GL_API=vulkan OPENRAC_VULKAN_PIPELINE_CACHE=off OPENRAC_VULKAN_VALIDATION=1 ./port/build/release/render_equivalence_test
```

On real levels the maintainers' command is
`python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_12 --compare-opt gpu-resident-instances`
(level_12's 7,468 instances: the research's 1.1 MB a view).

## R-18: a static shadow cache, shipped off

**What changed** (`scene/level_renderer.*`, `enhanced/viewer/sun_shadow.h`,
`tests/render_fixture.h`, `enhanced/tests/sun_shadow_test.cpp`):

- `shadow-static-cache`. With Enhanced graphics the shadow atlas (3072 by 3072) is cleared and every
  caster is drawn into the four sun cascades and the hero map each frame. With the entry on,
  `LevelScene` keeps a second depth target in the atlas's layout. For each cascade a
  `StaticShadowKey` holds what its static casters (terrain, ties, shrubs) depend on: the snapped
  view-projection, the caster volume (the receiver footprint, which culls the casters), whether the
  hero's casters are the hero map's, and a generation bumped by an upload and by `set_instances` of
  a static layer. A cascade whose key changed has its rectangle of the cache cleared and its static
  casters drawn again, with the atlas's own shaders, matrices and indexed viewports; then the atlas
  starts as an unscaled depth copy of the cache (`glBlitFramebuffer`, which the Vulkan backend
  carries out as `vkCmdCopyImage` of the depth aspect: the GL table gains nothing) and only the
  mobys and the hero map are drawn over it. The reversed depth test keeps the nearest of the cached
  and the new fragments, the same as drawing all of them in one pass, cutouts included (the same
  discards).
- Not done: staggering cascade updates over frames and reusing a cascade whose key changed (both
  show stale shadows), and caster culling against the camera's visible region (the cache's content
  must not depend on the camera).
- Found while doing it: the static caster set does not depend on the snapped matrix alone. The
  receiver culling (`sun_cascades`'s caster volume, `OPENRAC_SUN_RECEIVER_CULL_OFF` turns it off)
  follows the unsnapped camera, so any camera movement changes every cascade's key:
  `sun_shadow_test` shows a camera moved 0.0001 units keeping two of four snapped matrices and none
  of the four keys.
- New gauges, published by the atlas each frame with the entry on or off: `vk_shadow_draws` and
  `vk_shadow_triangles` (the atlas's draws and triangles) and `shadow_static_rerenders` (cascades
  whose static casters were drawn: 4 without the cache).

**The counters and the GPU time**, Enhanced on, 1920x1080, 60 measured frames after 10, five runs a
setting, the entry switched on in a measurement build (`openrac_render_bench` can only switch an
entry off, so `render_bench.py --compare-opt` cannot show a default-off entry on):

| Scenario | `vk_shadow_draws` | `vk_shadow_triangles` | `shadow_static_rerenders` | shadow atlas GPU ms, Mac | box1 |
|---|---|---|---|---|---|
| static camera, mobys moving (`static-mobys`), off | 755 | 3,976,950 | 4 | 0.131 (0.130 to 0.132) | 0.236 (0.235 to 0.236) |
| the same, on (every cascade a hit) | 184 | 432,000 | 0 | 0.237 (0.236 to 0.237) | 2.259 (2.259 to 2.259) |
| walk, off | 844 | 4,440,140 | 4 | 0.159 (0.158 to 0.159) | 0.316 (0.315 to 0.318) |
| walk, on (every cascade a miss) | 844 | 4,440,140 | 4 | 0.399 (0.398 to 0.401) | 2.433 (2.424 to 2.552) |
| `creep` (a hundredth of a unit a tick), on | 755 to 756 | | 4 | | |

The draws and triangles fall by 76 and 89 percent on a hit, the same on both machines, but the
copy of the whole depth image (3072 by 3072: 75.5 MB each way at the Mac's 8-byte depth, 37.7 MB at
box1's 4-byte depth and stencil) costs more than the draws: the atlas's GPU time grows 1.8 times on
the Mac and 9.6 times on box1, where copying the NVIDIA depth-stencil image is slow. With a moving
camera every cascade misses and the copy is added to the full redraw. The picture's CPU time
(information) on the static camera falls from 1.50 to 1.35 ms on the Mac and grows from 3.44 to
5.03 ms on box1 (its frame waits for the GPU). So the entry ships off, as the brief requires when
the GPU time is not lower. What could make a cache pay is a cheaper composition (copying only the
four cascade rectangles, or a depth pass that samples the cache) and a cache key without the
camera-dependent caster volume (drawing the cached static layer against the snapped square map,
which changes the atlas's content outside the receiver footprint and so needs the maintainers'
acceptance): follow-ups in PROGRESS.md.

**Equivalence.** `render_equivalence_vulkan` compares the entry on against off in every scenario,
the new `creep` one included (cascades that stay or move by a texel), static camera with moving
mobys, the reupload, Enhanced off and on, byte for byte under the validation layer: identical, no
validation message, on the Mac and box1. The frames compared are the final pictures, which sample
every cascade; reading the atlas back in the test is not done (the test program is outside R-18's
paths). `sun_shadow_vulkan`, `sun_shadow_filter_reference_vulkan`, `hero_shadow_vulkan` and the
whole release preset pass on both machines (on box1 one GLES test, `renderer_shader_es`, failed once
in a full run and passed alone twice, beside NVIDIA Xid faults; see R-05's note), the headless preset
on the Mac.

The benchmark now accepts `--opt-on shadow-static-cache` as well as
`--opt-off shadow-static-cache`, without changing the renderer's default.

Static shadow caching remains disabled by default. On Radeon 780M (AMD driver 26.5.2),
a synthetic 1920x1080 Vulkan run with Enhanced enabled gave these shadow-stage GPU medians:

| Camera | Cache off | Cache on | Cascades rebuilt with cache on |
|---|---:|---:|---:|
| Static, moving mobys | 1.176 ms | 1.523 ms | 0 of 4 |
| Walk | 1.469 ms | 2.569 ms | 4 of 4 |
| Creep | 0.857 ms | 1.890 ms | 4 of 4 |

Three runs per setting, 10 warm-up and 60 measured frames, alternating on/off order.
Times sum cache updates, depth copy, dynamic atlas and completion; the parent timer was
unavailable. Static-camera draws fell from 934 to 184, but composition outweighed that
saving. These synthetic results do not establish performance on other scenes or devices.
Empty animated-layer submissions preserve cache keys; real caster removal still invalidates them.

```sh
OPENRAC_GL_API=vulkan port/build/release/openrac_render_bench --enhanced on --scenario static-mobys --frames 60 --warmup 10 --opt-on shadow-static-cache
# Repeat with --opt-off shadow-static-cache and with walk / creep.
```

**Profiling reminder.** Whenever static shadow caching is enabled, check how often it is
invalidated alongside GPU timings. Inspect `shadow_static_rerenders` (0 means all four
cascades were reused; 4 means all were rebuilt), and the `shadow static matrix changes`,
`shadow static volume changes`, `shadow static generation changes`, and
`shadow static fresh target` gauges to identify why it misses. Report hit/miss behaviour
with the camera movement and scene changes: a cache enabled for every frame may still
save no rendering work if it is repeatedly invalidated.

## Prepared static shadow draws

`shadow-draw-cache` prepares static shadow ranges at level upload, merging adjacent opaque ranges
and keeping material references for cutouts/partial opacity. Two variants preserve solid-depth
vertex-alpha/tint requirements; reloads rebuild them. Visibility, instances, cascade matrices
and dynamic mobys remain live. This cache owns no GPU resources/images; `shadow-static-cache`
remains off.

`OPENRAC_RENDER_OPT_OFF=shadow-draw-cache` restores original classification.
`render_equivalence_test --opt shadow-draw-cache` requires identical pixels through camera motion,
reloads and interpolated pictures.

## Scrolling static shadows (experimental)

`OPENRAC_SCROLLING_SHADOWS=1` enables independent Vulkan toroidal caches for all four sun cascades.
Opaque terrain/ties/shrubs retain static depth; camera movement updates exposed strips, split at
wrap seams. Cutouts and moving/skinned objects redraw in the atlas. Compute unwraps static depth
and combines reversed depth with each dynamic rectangle into R32F. Ratchet retains its special
shadow; allocation/composition failures fall back per cascade. This is off by default.

Projection scale/depth stay fixed during reuse. Sun, geometry or required extent changes refresh
each cache; moves beyond map width redraw it fully. Cached projections can sample differently
from the ordinary atlas. A hold interval up to one texel, limited by coverage margin, prevents jitter
updates. Quality changes recreate targets. Extra colour/depth and combined-depth textures cost
84–112 MiB on High or 21–28 MiB on Medium, depending on depth format. Merges process every texel.

`OPENRAC_RENDER_OPT_OFF=shadow-scroll-reuse` redraws all maps with the same projections.
`render_equivalence_test --opt shadow-scroll-reuse` checks exact pixels and four active compositions
across High/Medium/High transitions. GPU tests cover nonzero rectangles and negative wrap offsets.

Debug counters: `shadow scroll active` (all four), `shadow scroll active cascades`,
`shadow scroll updated texels`, `shadow scroll capacity texels`, `shadow scroll regions`,
`shadow scroll full refresh`, and per-cascade `shadow scroll 0 updated texels` through
`shadow scroll 3 updated texels`. CPU/GPU scopes separate updates from composition.

Novalis opening view on Radeon 780M: enhanced rendering, FSR Performance, GI/GTAO 1,
1960×1470, VSync off, 500 settled ticks. Mean complete shadow-pass GPU time, including composition:

| Quality | Ordinary atlas | Four cached cascades |
|---|---:|---:|
| High | 2.36 ms | 1.80 ms |
| Medium | 1.95 ms | 1.24 ms |

FPS changed 69.8 to 71.5 (High) and 70.2 to 74.2 (Medium); these single matching runs do not guarantee
gameplay gains. Fixed-view static updates reached zero; movement still updates strips.
CPU shadow time changed 1.37 to 1.14 ms (High), 1.39 to 1.12 ms (Medium). Separate Tracy captures measured
four-map merges at 0.613 ms GPU (High) and 0.184 ms (Medium).

## R-07: one copy to the screen

**What changed.** The frontend's `present()` (`game/common/frontend.cpp`, not edited) clears the
window black and blits the frame's picture into a box of it; the Vulkan backend then copied the
window, an image of its own, into the swapchain image, flipped. Two full-screen reads and writes
of the picture each frame. Under `present-single-copy` the blit into the default framebuffer waits
(`PendingPresent`, `vkgl_gl.cpp`'s `hold_present_copy`) when the pass before it into that
framebuffer only cleared its colour and holds nothing yet: that pass is dropped unrecorded and its
clear colour kept. `present_to_screen` then clears the swapchain image to that colour and blits the
picture into it with the box turned upside down (`compose_into`). The composition is exact when
the second copy was 1:1 and NEAREST and both images hold the same numbers, so it is used when the
swapchain is the window's size and its format is `B8G8R8A8_UNORM` or `R8G8B8A8_UNORM` (the
window's is `R8G8B8A8_UNORM`).

Everything else makes the waiting copy first, as `glBlitFramebuffer` would have recorded it (a
clear, then the blit; `make_present_copy`), and carries on as before:

| What comes after the blit | Where it is caught |
|---|---|
| A draw or a clear into the window (ImGui, the debug overlay, the touch overlay, the FPS counter's blit) | the window's image barrier as its pass begins (`barrier()` in `vkgl_commands.cpp`) |
| `glReadPixels` of the window, a copy or blit from it or into it | the same barrier, to a transfer layout |
| A draw, a clear, an upload or a blit into the picture | the picture's barrier to any layout but a read |
| A frame that ends with no screen shown (no window, a minimised one, a lost surface) | `advance()`, as the next frame begins |
| A screen of another size or format | `present_to_screen`, before its copy |

The waiting copy needs a pass that can be dropped, which only `attachment-discard`'s deferred
passes are (R-06): with that entry off, the copy never waits. The picture's image is held by the
waiting copy, so a picture made again before the present stays alive until then.

**The counters.** `vk_fullscreen_copies` counts the copy to the screen, which exists only where
the window has a swapchain: none of the headless tests or the benchmark's hidden window has one,
so a normal frame's 2 to 1 (the box's blit, when it fills the window, and the window's copy, now
one blit) is the maintainers' to see, and with an overlay drawn after the blit the frame stays at 2
(the waiting copy is made first). On the synthetic scene's benchmark every counter is unchanged,
on and off (`render_bench.py --synthetic --compare-opt present-single-copy`, Mac and box1): it
presents nothing to a screen. `vulkan_present` prints the copies of one frame, on and off: 0 and
0 on both machines, for the same reason. The picture's CPU time on that bench, as information:
Mac within 1.5 percent either way, box1 within the spread of its runs. The bytes a frame no longer copies are the window's: 8,294,400 at
1080p (one read and one write of an RGBA8 image).

**Equivalence.** The headless default framebuffer has no swapchain and `glReadPixels` reads it:
`renderer_direct_vulkan`, `imgui_gl_vulkan` and `touch_overlay_vulkan`, which draw into it after
blits, pass unchanged. `vulkan_present` (new) has the backend draw the copy that waits into two
`B8G8R8A8` stand-ins of the screen, the single way and the two-step way, and compares them byte for
byte: a picture of four flat colours scaled into an inset box, flipped with LINEAR and not flipped
with NEAREST; then an overlay drawn into the window after the blit makes the copy at once, and the
window reads back as it does with the entry off. `render_equivalence_vulkan` compares the entry on
and off in every scenario: identical on the Mac and on box1 (its scenarios present nothing to a
screen, so this shows that the entry changes nothing else).

The real swapchain path is covered only by this stand-in and by a maintainer's look at the window:
the letterbox bars black, the picture the right way up, the overlays (F3, the pause menu, the touch
controls) drawn over it, a window resized and moved between displays of other scales, and
fullscreen.

**Not done: the MSAA resolve inside its pass** (the brief's part 2, `msaa-resolve-in-pass`). It is
left for a package of its own: [PROGRESS.md](../restructure/PROGRESS.md)'s follow-ups say what it
needs.

## R-08: barriers that name their stages

**What changed.** Five barriers waited on and for every stage (`ALL_COMMANDS`), and the frame's
one submit waited for the swapchain image at `ALL_COMMANDS`, so the uploads, the culling dispatches
and all of the frame's rendering waited for the presentation engine, though only the copy to the
screen needs its image. Under `vk-tight-sync` each barrier names the stages and accesses it orders,
and the copy to the screen goes into a command buffer of its own (`present_cmd`), submitted as a
second batch of the same `vkQueueSubmit`; that batch alone waits for the acquire, at the transfer
stage where it first touches the image. One submit a frame still: a second `vkQueueSubmit` was not
needed, so its cost on MoltenVK does not arise. The barriers stay core Vulkan 1.0
(`vkCmdPipelineBarrier`): the narrower masks need nothing of synchronization2, which the device
does not enable, so no device needs the old path for want of a feature.

**Every barrier** (`vk-tight-sync` on; off, each is `ALL_COMMANDS` to `ALL_COMMANDS` with memory
read and write, as before, but the mip chain's, which was transfer to `ALL_COMMANDS`):

| Where | Source stages and accesses | Destination stages and accesses | Resource | What it orders |
|---|---|---|---|---|
| `barrier()` out of and into a layout (`vkgl_commands.cpp`, `scope_of`), every image transition | the old layout's use: `UNDEFINED` top of pipe, nothing; `TRANSFER_SRC` transfer read; `TRANSFER_DST` transfer write; `SHADER_READ_ONLY` the vertex, fragment and compute shaders' reads; `COLOR_ATTACHMENT` colour output read and write; `DEPTH_STENCIL_ATTACHMENT` early and late tests and colour output, depth read and write and colour write | the new layout's use, the same table | one image, all its levels | the earlier use of the image (a copy, a sampling, a pass's loads, stores and resolves) before its next one, and the layout change between them; a pass into the same layout again still waits for the last pass's writes |
| End of `upload` (`submit`) | transfer and compute shader; transfer write, shader write | draw indirect, vertex input, vertex, fragment and compute shaders, transfer; indirect, index, vertex attribute, uniform and shader reads, shader write, transfer read and write | memory | `upload`'s copies (texture uploads, mip chains, R-05's staging copies) and the culling's dispatches before `main`'s indirect draws, vertex and index fetches, uniform and texel reads, compute and copies |
| `swapchain_barrier`, `UNDEFINED` to `TRANSFER_DST` (`vkgl_present.cpp`) | transfer; nothing | transfer; transfer write | the swapchain image | the acquire (waited for at the transfer stage) before the clear or blit into the image |
| `swapchain_barrier`, `TRANSFER_DST` to itself | transfer; transfer write | transfer; transfer write | the swapchain image (or a stand-in) | R-07's clear before the blit that overlaps it |
| `swapchain_barrier`, `TRANSFER_DST` to `PRESENT_SRC` | transfer; transfer write | bottom of pipe; nothing | the swapchain image | the copy before the present, which the batch's signal semaphore orders for the presentation engine |
| `generate_mipmaps`' last barrier (`vkgl_resources.cpp`) | transfer; transfer read and write | transfer; transfer read and write | the levels above the last | the chain's blits before the `barrier()` that follows at once and moves every level to be sampled, out of `TRANSFER_DST` at the transfer stage |
| `glMemoryBarrier` (`vkgl_pipelines.cpp`) | vertex, fragment and compute shaders; shader write | the same shaders, draw indirect, vertex input, transfer; shader and uniform reads, shader write, indirect, vertex attribute, index and transfer reads | memory | compute's writes before whatever reads them next: a shader, a draw's buffers, a copy into an image |
| A graph pass's entry (`GraphExecution::Recording::enter`), one command for the whole pass | the union of its transitions' stages; a buffer whose earlier use is not known waits for compute shaders and transfer when it is only read, and for every stage that uses buffers when it is written | the pass's own stages | the pass's images and buffer ranges, and memory when it reads a buffer | every transition of the pass and the barrier that makes earlier buffer writes visible, in one `vkCmdPipelineBarrier` instead of one each |
| `make_buffer_writes_visible` (`vkgl_commands.cpp`) | compute shader and transfer; shader and transfer writes | the shaders, draw indirect, vertex input, transfer; their reads | memory | every GPU buffer write so far before the read-only buffer imports that carry no barrier of their own |

The other barriers were narrow already and are unchanged: the GPU-driven culling's
(`gpu_draw.inc`), `copy_buffer_to_texture`'s and R-05's read-back. `grep ALL_COMMANDS
port/renderer/vulkan/*.cpp` finds the reference paths only (`vk-tight-sync` off) and one
case of `scope_of` that no layout the backend uses reaches. An imported image in `GENERAL` whose
earlier use is not known still waits on every stage (two a frame on Novalis with Enhanced
graphics); `vk_barrier_all <site> in <section>` says where each such barrier was recorded.

**The counters.** `openrac_render_bench --warmup 3 --frames 10` (1920x1080), per measured frame, off
/ on:

| Setting | `vk_barriers` | `vk_barriers_all_commands` | `vk_submits` | `vk_cmds_recorded` | picture CPU ms (information) |
|---|---|---|---|---|---|
| Enhanced off, before (master) | 10 | 5 | 1 | 99 | 0.77 |
| Enhanced off, R-08 | 10 | 0 | 1 | 99 | 0.77 |
| Enhanced off, R-08 with the entry off | 10 | 5 | 1 | 99 | 0.76 |
| Enhanced on, before | 27 | 22 | 1 | 198 | 1.77 |
| Enhanced on, R-08 | 27 | 0 | 1 | 198 | 1.78 |
| Enhanced on, R-08 with the entry off | 27 | 22 | 1 | 198 | 1.77 |

On the Mac; the counts are the same on box1 (R-02's baseline gives box1 the same 5 and 22, and
the barriers do not depend on the device), where the benchmark could not run once the logged-in
session it draws in had ended. `render_bench.py --synthetic --compare-opt vk-tight-sync` on the
Mac: `vk_barriers_all_commands` -100 percent in every setting, every other counter +0.0 percent,
the picture's CPU time within 2.3 percent either way.

`vk_submits` stays 1 a frame: the copy to the screen, where there is one, is a second batch of the
same submit. The real gain, the GPU no longer idle at the start of a frame waiting for the
presentation engine and up to a frame less latency in the vsync modes, cannot be counted headless.

The maintainers measure it: with RenderDoc on box1 (or Xcode's Metal System Trace on the Mac),
capture a few frames of the game on level_12 at vsync on, once as is and once with
`OPENRAC_RENDER_OPT_OFF=vk-tight-sync`, and read the time between the queue's wait on the acquire
semaphore and the first dispatch or draw of the frame (RenderDoc's Timeline and its event list;
in Xcode, the gap before the first compute encoder of the frame's command buffer). With the entry
on, the frame's work starts before the acquire completes and only the last blit waits.

**Equivalence.** A synchronisation change is not proven by images alone: (a) the Vulkan tests ran
with the validation layer and its synchronisation validation (`VK_LAYER_ENABLES=
VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT`) on the Mac, with no `SYNC-HAZARD`
and no validation error reported; box1 has no validation layer installed (`vulkaninfo` lists
none), so there the tests ran without it and the table is the review, and (b) `render_equivalence_vulkan` draws the entry on and off in every
scenario: identical frames. The table above is the review that a reader repeats line by line.

## R-19: the zero-coverage cull, measured and not landed

The CPU reference of the test and its test landed; the cull in the GPU culling did not, because
its frames are not byte-identical on MoltenVK. Its code (the cull shader's test, the view's matrix
and viewport, the camera and shadow views filling them in, a registry entry
`cull-zero-coverage`) is kept as a patch outside the repository for the maintainers
(`~/RACSwarm/api-agents/restructure/R-19-zero-coverage-gpu.patch`, three commits on top of
`ca9bf0d5`); the numbers below are that patch's.

**What landed** (`renderer/gl/gpu_draw.h`, `tests/cull_coverage_test.cpp`, `cmake/Render.cmake`):

- The argument. An instance's triangles lie inside its bounds. With all eight corners in front of
  the eye (clip w above 1e-6) the projection keeps them inside the convex hull of the projected
  corners, so inside their rectangle in the view's pixels. With one sample a pixel the samples are
  the pixel centres (k + 0.5); widened by 1/8 pixel for the vertex snapping (Vulkan guarantees at
  least a sixteenth) and the projection's float error, a rectangle that holds no centre on one axis
  lights nothing, so dropping the instance changes no pixel. Bounds reaching behind the eye and
  multisampled views (samples may sit anywhere in a pixel) are kept; the GPU-driven path draws only
  triangle lists (`gpu_submit_draw`), and the UI bypass and the transparent order would be
  unchanged (the test comes after the PVS and plane tests; the ordered compaction drops without
  reordering).
- `covers_a_sample` in `gpu_draw.h` is the CPU reference, and `GpuCullView` carries what it needs
  (`coverage`, `clip`, `viewport`, `samples`; nothing fills them in yet, and the payload is
  unchanged).
- `cull_coverage` (new, every preset, no GPU): of 20,000 random bounds of a hundredth to two pixels
  over a 1080p picture, 3,442 are dropped, and a software rasteriser (pixel centres, edges
  included) lights no centre with any of 6 random triangles inside each.

**What the patch does**: the cull shader's `coversSample` makes the reference's operations in the
same order after the PVS and plane tests; a view's payload grows from 58 to 79 words (the clip
matrix, the viewport, a flag); the camera's view gets the frame's view-projection and the target's
size (none on a multisampled target), each shadow map its matrix and its atlas rectangle or own
target; vkgl leaves the test out when the bound target has more than one sample.

**The counters** (per frame, mean of 60 measured frames of the walk at 1080p, the same on the Mac
and box1 and in every run: the decisions are the compute shader's, the same on both devices):

| Setting | `vk_gpu_completed_visible_instances` | `vk_gpu_completed_triangles` | `vk_gpu_completed_draws` |
|---|---|---|---|
| Enhanced off, MSAA 1 | 6,184.6 to 4,649.7 (-24.8%) | 782,988 to 576,074 (-26.4%) | 1,459.7 to 1,426.6 |
| Enhanced on (camera and four cascades), MSAA 1 | 9,274.5 to 7,002.8 (-24.5%) | 2,002,775 to 1,610,382 (-19.6%) | 2,378.2 to 2,324.4 |
| MSAA 4, Enhanced off and on | unchanged | unchanged | unchanged |

That is the fixture's mix (a fifth of its static instances sub-pixel at the walk's end), not a
level's: on real levels expect a few percent of instances, more in the far cascades. Picture CPU
time (information, median of 60 frames): Mac 0.679 to 0.691 ms, box1 0.970 to 0.985 ms (base);
Enhanced Mac 1.556 to 1.546, box1 3.774 to 3.608.

**Equivalence: exact on box1, not on the Mac.** With the patch, `render_equivalence_vulkan`
compares the entry on against off in all twelve scenarios under the validation layer. On box1 (NVIDIA) every frame is
byte-identical. On the Mac (MoltenVK) most scenarios differ by 1 to 10 pixels of 57,600 (worst
channel 4 base, up to 27 with Enhanced), the same with the cull applied to the static camera layers
only, and the same at a margin of 3/8 pixel; at 1/2 pixel nothing differs, because at that margin
every rectangle holds a centre and nothing is culled. The CPU reference finds no culled bounds with
a lit centre, and the two devices cull the same instances, so on Apple's GPU fragments are made at
positions the argument does not allow (a rasteriser whose effective sample positions are about half
a pixel from the centres the Vulkan specification gives). The brief counts such a failure as a bug
in the argument, not a tolerance to widen. A default-off entry would still fail
`render_equivalence_vulkan` on every Mac (the test switches each entry on), so the GPU part is not
landed until the MoltenVK behaviour is understood (follow-up in PROGRESS.md).

Measured with:

```sh
./port/build/release/cull_coverage_test
OPENRAC_GL_API=vulkan OPENRAC_VULKAN_PIPELINE_CACHE=off OPENRAC_VULKAN_VALIDATION=1 ./port/build/release/render_equivalence_test
# the counters, with the patch applied, per setting
OPENRAC_GL_API=vulkan port/build/release/openrac_render_bench --frames 60 --warmup 10 --camera walk --msaa 1 [--enhanced on] [--opt-off cull-zero-coverage]
```

On real levels (the maintainers', with the patch applied):
`port/build/release/openrac_render_bench --level assets/port/rac1/pal/level_12 --enhanced on --frames 300`,
with and without `--opt-off cull-zero-coverage`, reading the `vk_gpu_completed_*` gauges.
## R-09: presentation timing

**What changed** (the backend; the frontend's use of it is not done, below):

- The device is given `VK_KHR_present_id` and `VK_KHR_present_wait` where it offers them and the
  backend has a window, and the FIFO latest-ready present mode (`VK_KHR_` or `VK_EXT_
  present_mode_fifo_latest_ready`). The log says which it got (`vulkan: present ids yes, present
  waits yes, latest-ready mode no`). `vkgl::Config` has `present_id`, `present_wait` and
  `fifo_latest_ready`, all on, so that a test can open the device without each.
- Under `present-timing` each present carries an id, counted from 1 for each swapchain.
  `vkgl::present_timing()` (`vkgl.h`) says whether the device and swapchain support it and when
  the most recent present was seen finished, on the steady clock; it polls the wait with no
  timeout and never blocks. `vkgl::wait_for_present(timeout)` waits at most that long, for a caller
  that sleeps anyway (the frame pacer). The time is when the backend saw the present finished, so
  it is late by at most the time between the poll and the refresh; a pacer that waits on it in its
  sleep sees it within the wait's own latency.
- The uncapped mode without tearing (swap interval 0) on a screen without `IMMEDIATE` takes FIFO
  latest-ready before `MAILBOX`; `IMMEDIATE` stays first, and the other intervals are as before.
- The wait in `vkAcquireNextImageKHR` is measured each frame. `present()` publishes the gauges
  `acquire_wait_s`, `present_wait_supported` and `present_time_known` while the debug tools
  measure.

`present-timing` is off by default: it changes when frames are shown, not what they show, and
whether that is smoother is for the maintainers to measure. With it off nothing is numbered and
the present modes are as before; the extensions are still asked of the device, which changes
nothing a frame does.

**Counters.** None of the draw counters moves; this package is not about them. The gauges exist
and read 0 on both machines in the tests, whose hidden windows have no surface, so no device there
is given the extensions. `render_equivalence_vulkan` draws the entry on and off in every scenario:
identical on the Mac and box1.

**The frontend's use of it is not done.** The pacing (`game/common/frontend/interpolation.cpp`,
`swapped`) would take the visible time as its display phase where it is known, in place of
nothing (it keeps no phase on Vulkan today and paces by the shared deadline), with the cost EMA as
before. `game/common` does not include or link the Vulkan backend: it sees the renderer only
through `renderer/gl/gl.h` and `platform/window.h`, so the time has to reach it through one of them
(a `platform::Window` call that asks the backend, say), which is outside this package's paths.
[PROGRESS.md](../restructure/PROGRESS.md)'s follow-ups record it with the pure function and test
it needs.

**Tests.** `vulkan_present_timing` (new) opens the backend five times, with the three extensions
allowed, each switched off in turn and none, presents three frames each time, asks for the timing
after each (nothing known, and asking never blocks) and closes: passes on the Mac and box1 under
the validation layer.

**What the maintainers measure.** With a window on a 60, 144 and 240 Hz display, the game run on
Vulkan with `OPENRAC_PACING=1` logs each frame shown, its time, its alpha, its kind, the refresh
interval and the draw cost: once as is and once with the entry switched on (a build where
`present-timing` defaults on, or a test hook; `OPENRAC_RENDER_OPT_OFF` only switches entries
off), read the spread of the frame-to-frame times and of the alphas at a steady camera, and the F3
overlay's `present_wait_supported`, `present_time_known` and `acquire_wait_s`. A smaller spread with
the entry on is the gain; no number is claimed here.


## R-16: mobys posed in place

**What changed** (`scene/level_renderer.*`, `tests/render_fixture.h`,
`tests/render_equivalence_test.cpp`, `port/tools/layering/rules.tsv`):

- `moby-pose-in-place`. Every frame the frontend's `draw_kept` hands the scene the live mobys
  (`set_instances`), and every frame the moby groups went to the idle list and `build_groups`
  regrouped them all: a list per key found by a linear search, a copy of each group's instances,
  bounds for every instance, the buffers sent. Between two ticks, and at a tick that changes no
  membership, the mobys and their order are the same, so the groups are too. `set_instances` now
  remembers where `build_groups` put each moby (`remember_mobys`: its key, group, place and the
  sphere its bounds came from); a call with the same keys in the same order (and the same
  `OPENRAC_MOBY_SPHERE_CULL_OFF`) writes each moby's attributes into its place (`rewrite_mobys`),
  recomputes its bounds only when its pose or sphere changed, refreshes its GPU bounds and sends
  each group's buffer from that storage. Any other call, a membership change among them, regroups
  as before; the order of groups and of instances inside them is `build_groups`' by construction
  (the in-place path never reorders). `build_groups` itself finds a key's list through a hash map
  now (a refactor commit: the same lists). `set_palette` sends nothing when the texture holds the
  same joints bit for bit. The blend of poses (`blend_matrix`) is untouched, and the frontend's
  `draw_kept` needed no change: the scene detects the unchanged layout itself, so no per-tick call
  was added.
- `moby instances`, `layer instances` and `moby palette` are CPU sections now (R-01's follow-up).
- `shadow-atlas-discard` (lane RB's note, R-06's follow-up). The 3072 by 3072 shadow atlas pass
  loaded and stored an RGBA8 colour attachment nothing samples, and loaded its whole depth image
  because only the depth was cleared. With the entry on the pass lets the colour go before it
  (`glInvalidateFramebuffer`), clears the stencil with the depth, and lets the colour and the
  stencil go after it; only the sampled depth is stored. Put here rather than in R-18, which had
  landed already.
- A leak found on the way: `renderer::FrameBuffer` frees its GL objects only in `release()`, and
  `LevelScene` let its shadow atlas, sun maps, hero map and static shadow cache go with a plain
  reset, so each level release kept them on the GPU (about 650 MB an Enhanced scene in the
  equivalence test, which ran box1's 8 GB out of device memory). `release_target` releases them
  first; the test's GPU memory now stays at about 280 MB.
- The fixture gained the scenario `churn` (three pictures between ticks; a seventh of the mobys left
  out at each tick, a different seventh each tick, none between), the case the in-place path must
  hand back to the regrouping; the equivalence test applies it.

**The counters**, `render_bench.py --synthetic --compare-opt moby-pose-in-place` (entry off, then
on), 1920x1080, five runs a setting, every counter the same in every run:

| Setting | `bench_heap_allocs` per frame, Mac | box1 |
|---|---|---|
| base (walk, cold), between x3, warm cache, static camera, half size | 1,304 to 1,235 (-69) | not taken (box1's GPU was held by another lane's run) |
| enhanced, three pictures between ticks | 2,337 to 2,268 (-69) | 2,383 to 2,314 (-69) |
| materials off | 102 to 33 (-69) | not taken |

The 69 allocations a frame were the moby layer's (the whole frame's difference: every other
counter is +0.0 percent); with the entry on the in-place path makes none once its vectors have their
size. The bytes sent for the mobys are the same (each group's buffer is sent whole, as before:
`glBufferData` keeps the GL driver's orphaning, which a partial write would lose); what goes is the
second copy, the regrouping and the bounds of unmoved mobys.

`shadow-atlas-discard`, per Enhanced frame (60 measured frames, five runs):

| Counter | Mac (MoltenVK, 8-byte depth) | box1 (NVIDIA, 4-byte depth) |
|---|---|---|
| `vk_attachment_load_bytes` | 163,013,000 to 49,766,400 (-69.5%) | 108,675,000 to 33,177,600 (-69.5%) |
| `vk_attachment_store_bytes` | 171,307,000 to 133,558,000 (-22.0%) | 116,969,000 to 79,220,700 (-32.3%) |

**Milliseconds, as information** (Enhanced on, three pictures between ticks, median of five runs,
lowest to highest; entry off to on):

| Timing | Mac | box1 |
|---|---|---|
| `moby instances` (CPU) | 0.0144 (0.0125 to 0.0230) to 0.0056 (0.0053 to 0.0062) | 0.0228 (0.0225 to 0.0232) to 0.0120 (0.0118 to 0.0122) |
| `moby palette` (CPU) | 0.0059 to 0.0060 | 0.0201 to 0.0201 |
| `shadow atlas` (GPU), `shadow-atlas-discard` | 0.0877 (0.0860 to 0.0881) to 0.0708 (0.0702 to 0.0754) | 0.2662 (0.2657 to 0.2673) to 0.2678 (0.2673 to 0.2683) |
| the picture (CPU) | 1.57 to 1.61 | 3.07 to 3.07 |

The moby layer's CPU cost on this scene (300 mobys of 46 classes) was already small: 0.014 ms
(Mac) and 0.023 ms (box1) a between-frame, now 0.006 and 0.012. That is far under G4's 0.1 ms, so
on the synthetic scene R-17's gate stays closed; the maintainers' machine and a real level decide
it. On the tiled Apple GPU the atlas pass is a fifth faster without the colour and stencil traffic;
on the discrete NVIDIA GPU it is the same.

**Equivalence.** `render_equivalence_vulkan` compares both entries on against off in every
scenario, the new `churn` (membership changing at ticks) and `between` (rewrites between ticks)
included, translucent mobys (one in ten) among them, Enhanced off and on, byte for byte under the
validation layer: identical, no validation message, on the Mac and box1. The whole release preset
passes on the Mac (`gtao_vulkan`, whose test changes `OPENRAC_MOBY_SPHERE_CULL_OFF` between two
`set_instances` of the same mobys, found that the switch must force a regrouping; it does), the
headless preset too. The change reaches the GL path through the scene: `viewer` and `viewer_es`
are the tests to run on a machine with a GL context.

Measured with:

```sh
python3 port/tools/perf/render_bench.py --synthetic --compare-opt moby-pose-in-place
OPENRAC_GL_API=vulkan port/build/release/openrac_render_bench --frames 60 --warmup 10 --enhanced on --between 3 [--opt-off moby-pose-in-place|shadow-atlas-discard]
```

On real levels: `python3 port/tools/perf/render_bench.py --level assets/port/rac1/pal/level_12 --compare-opt moby-pose-in-place`
(the `moby instances` section with `--sections`), and the same with `shadow-atlas-discard`.

## vk-last-pipeline: a program's last pipeline

From PR #47. Each `Program` keeps the last graphics pipeline its draws found and the whole
`PipelineKey` it was found by (`Program::last_pipeline`, `last_pipeline_key`). `pipeline_for`
builds the key as before and, when its bytes equal the kept key, returns that pipeline before
hashing the key or looking it up in `Context::pipelines` or the pre-warm worker. A relink or a
delete of the program clears it before its pipelines are retired (`release_program`), so a kept
pipeline is never one the table no longer holds. Off, every draw looks its key up as before
(`vk-draw-cache`'s path, or its reference). No counter changes: the draw does the same Vulkan work
either way, and the saving is the CPU time of the hash and the table probe in `vk_draw_ms`.

**Equivalence.** `render_equivalence_vulkan` draws the entry on and off in every scenario,
Enhanced off and on, byte for byte under the validation layer. `vulkan_uniform` has the author's
test of alternating depth and blend states through one program.

## vk-draw-check-reuse: one check per draw state

Each Vulkan draw checks that its colour and depth targets, and how it uses them (colour writes,
depth test and write, stencil), match what its graph pass declared (`validate_pipeline_draw`).
A pass's declaration does not change while it records, so the result only depends on the pass,
the two images and those flags. The last passed check is kept; a draw with the same values skips
the walk over the declaration. Nothing recorded changes. On rac2 Oozla under callgrind (Turnip
Adreno 630 shim) the check fell from about 650 to 130 instructions a draw, about 8% of the
draw's own CPU cost; the many small effect draws gain the most.

**Equivalence.** `render_equivalence_vulkan` draws the entry on and off, byte for byte.

## vk-pipeline-library: pipelines linked from parts

Before, the first draw of a new state compiled a whole pipeline mid-frame (tens of ms on desktop
drivers). Now it works like DXVK (`vkgl_pipelines.cpp`, `vkgl_device.cpp`):

- A pipeline is built from four parts: vertex input, pre-raster (vertex shader), fragment
  (fragment shader, depth) and output (blend, formats). Fixed state is dynamic, so a program
  usually needs one pair of shader parts.
- Parts are shared between keys: each is keyed by its own fields only (`library_key`), so each
  is created with its own state only and null pointers for the rest. NVIDIA's driver took the
  vertex input given to a shared output part into every pipeline linked with it, which drew the
  wrong vertices (six Vulkan tests on a GTX 1070; llvmpipe ignores it).
- When a program links, the workers compile its two shader parts behind the loading screen.
- A draw with a new key links the parts at once (fast linking, under 1 ms). A worker then builds
  the optimised whole pipeline, and the next frame swaps it in (`collect_prewarm`). The key goes
  into the manifest, so the next run builds it whole ahead.
- Needs `VK_EXT_graphics_pipeline_library` with fast linking. Off on Android. The log says
  `pipelines linked from parts at a draw: yes/no`. If the driver refuses a part, the draw builds
  the whole pipeline as before.

`vk_pipelines_linked` counts links (they are not in `vk_pipelines_created`).
**Equivalence:** `render_equivalence_vulkan` and `vulkan_prewarm`, on and off, byte for byte.

## Pipelines behind the loading screen

The pre-warm now runs one to four workers (half the CPU threads), and a level load ends with
`vkgl::finish_pipelines()` (`game/common/frontend/world.cpp`), which waits for the queue. So the
pipelines from earlier runs are built during the loading screen, not in the first frames. The
manifest and pipeline cache are saved on a background thread at each load and every two minutes,
so a crash or a kill from the launcher no longer loses them.

## OpenGL's states behind the loading screen

A GL driver silently recompiles a program the first time it is drawn with new state that changes
its machine code: target formats and samples, blend, colour mask, vertex formats. Program
binaries (`program_cache.h`) do not cover this.

`renderer/gl/gl_warmup.cpp` wraps the draw and state calls. A draw in a new state is saved with its
program's sources (`program_cache::Key`) to `<cache>/gl_states/<driver>.bin`. A known state costs
one compare. States not seen for eight runs are dropped.

At each level load, `gl_warmup::warm()` draws each saved state once: one empty triangle into a
private 4x4 target with the same formats. It then restores all GL state it changed. The game's
own targets are never touched. Programs not built by `Shader::build` are skipped.

## fsr-motion-batch: object motion in batches

From PR #47, enhanced Vulkan with FSR only. FSR's object-motion pass
([port/enhanced/fsr3/README.md](../../port/enhanced/fsr3/README.md)) uploads each frame's current
and previous poses into one buffer and instances consecutive objects that share a geometry and a
material run (`scene::MotionSubmission::Batched`). Off, it draws each object on its own
(`MotionSubmission::Individual`) with the same pose history, depth and alpha coverage; this was
`OPENRAC_FSR_MOTION_BATCH_OFF` before it joined the registry. The synthetic scene does not run
FSR, so `render_equivalence_vulkan` compares it only as a switch that changes nothing there;
`fsr3_motion` (enhanced preset) draws the two submissions and compares their motion targets.

## moby-glow-skip: glow draws without the faces they discard

From the performance captures of an Ayn Odin 3. The mobys' glow passes (`kMobyGlow`, drawn
before and after the translucent ones) draw every primitive of every moby again, and
`mesh.frag` discards each fragment whose vertex is not a glow packet's (`v_glow != glow_pass`):
on most models that is all of them, so the passes cost their vertex work and draw calls for
nothing. `LevelScene::upload` marks each primitive that has at least one glow packet vertex
(`light_slot < -1.5`, `Primitive::glow_vertices`, kept when its indices run past the level's),
and `draw_layer` leaves the others out of the glow passes. Of a primitive it keeps, only the
triangles with a glow vertex are drawn there: `upload` copies them, in their order, after the
level's indices (`Primitive::glow_first`, `glow_count`; none when every triangle glows), since a
capture of Eudora still drew 144k triangles a frame in the glow passes against 150k in the opaque
one. A PVS-compacted index buffer draws its primitives whole. Off, every primitive is drawn there
whole, as before.

**Equivalence.** Exact by construction: a primitive or triangle left out has no vertex the
fragment shader would keep in a glow pass (`v_glow` is flat, so a triangle takes its provoking
vertex's, whichever vertex that is), so no fragment, depth or blend write changes; the triangles
kept are drawn in their order. The draw calls and
triangles of the glow passes fall (`draw_calls`, `triangles` of the `mobys` layer).

## gtao-direct-depth: the composite without a depth copy

`RenderTarget::depth_texture` is the surface prepass's own depth, never the colour target's
attachment, so GTAO's colour composite (the path of a level without an active probe bake) samples
it directly; before, it blitted depth and stencil into a copy of its own. Radeon 610M, level 03 at
1920x1080, Enhanced on, `openrac_render_bench --level`: `GTAO depth copy` 0.96 ms gone, the
picture 32.58 against 31.22 ms. Frames identical in `render_equivalence_vulkan`.

`probe-selection-direct-depth` lets the Vulkan probe selector sample the world attachment
after a depth-only prepass when it is already a single-sample texture. MSAA and external
depth hooks retain the copy or resolve. `surface_normals` compares colour and depth pixels
and checks the sampled texture for both paths.

`blur-only-skip-inputs` omits the float-depth pass when motion blur runs without
reconstruction. It also skips the pre-particle colour copy when water cannot use it.
Motion blur still reads the raw world depth, and the HUD receives reconstructed display
depth. `fsr3_frame` compares output with the option disabled and checks the captured passes.

## Buffer uploads and motion history

`vk-buffer-direct-fill` initializes a buffer mirror from supplied bytes without first zeroing it.
Full replacements skip recovery of discarded bytes; partial updates still recover untouched data.
The required mirror-to-upload copy remains. The buffer regression removes 262,144 redundant zero
writes and 131,072 recovered bytes in its respective fixtures, with identical pixels.

`fsr-palette-reuse` retains texture storage and exact previous displayed joint matrices. Unchanged
palettes skip uploads; changed row counts reallocate and partial-row padding stays zero.
`fsr-object-history-reuse` retains surviving identity nodes, removes vanished objects and clears on
reset. Neither changes the temporal endpoints used by object motion.

## Water solver and effect geometry

`water-step-barriers` records one dependency between adjacent solver substeps. Read/write ordering
and simulated time remain unchanged. `water-mesh-reuse` caches immutable rest-height candidates
and subdivision plans; live Z, UVs and colours remain live. Cache identity includes every input
that determines topology, and invalidation retains the original mesh path.

`effect-quad-shader` and `effect-strip-shader` use ordinary effect programs only for approved
materials without water or animated-UV requirements. `effect-setup-reuse` binds unchanged water
and atmosphere resources once per pass. Material callbacks may change buffer bindings; the core
upload restores its own VBO before writing. GPU fixtures cover a callback that binds scratch
storage, optional-program failure and switching between material and ordinary draws.

## Shadow submission

`shadow-frame-reuse` shares the current frame's already-rendered shadow maps between atmosphere
and early lighting. It does not reuse older poses or cascade transforms.
`shadow-dry-shaders` omits water attachment work for dry casters. Wet/deformed casters retain their
full programs. `shadow-geometry-cull` rejects conservative terrain chunks outside each map and
submits compatible opaque ranges together. Alpha-tested ranges retain material order and coverage.
No caster bounds, map resolution, filter, bias or distance is reduced by these switches.

## Compute setup and probe lookup

Native compute imports declare renderer-owned images to the render graph.
Read-only images reuse established states; writable resources receive their required dependency.

`probe-translucent-tiles` supplies conservative, depth-independent region masks to blended
receivers. The same resident volumes, ordering, three-volume limit and visibility rules apply.
Opaque receivers retain depth-aware selection. This avoids copying an opaque depth assumption
onto water or particles that occupy a different depth in the same tile.

`early-probe-setup` prepares receiver-invariant normal/oct-map and atlas terms outside probe-corner
loops. Corner visibility and distance terms stay inside. Probe formats, weights, filtering and
leak rejection are unchanged. Exact CPU/GPU comparisons include rotated grids, wide atlases,
nonlinear irradiance, invalid probes and biased receivers.

## Motion blur

`motion-blur-unique-seeds` tests each distinct propagated source once in later jump-flood passes.
`motion-blur-setup-reuse` retains unchanged setup uniforms without switching programs solely to
upload them again. Candidate order, quality settings and temporal validity remain unchanged.

## Shader variants

Bounded variants remove work fixed for a whole draw or dispatch. World programs distinguish
static/skinned, solid/cutout/translucent and wet/dry materials. Effect programs omit HUD-only work
but retain authored fog when volumetric transport is disabled. GTAO selects full/half resolution
and normal-texture availability; atmosphere selects whether local volumes exist. Motion blur
separates target-relative and camera-relative velocity, and texture reconstruction specializes
four wrap combinations.

Probe shortlist and tile selection use separate programs so tile dispatches do not carry the
8 KiB sort scratch. Failure to compile either restores the combined program. Variants are keyed
by finite feature choices, never continuous settings, material identity or resolution. Per-pixel
alpha, probe visibility, shadow tests, history rejection and water boundaries remain dynamic.
The optional local-water sampling variant defaults off because it regressed on the measured GPU.

Representative FP32 SPIR-V comparisons, not driver machine-code sizes or speed guarantees:

| Fixture | Words before/after | Conditional branches before/after |
|---|---:|---:|
| Effect fragment | 2017 / 1289 | 12 / 7 |
| Static alpha fragment | 2211 / 1393 | 22 / 12 |
| GTAO full resolution | 5258 / 4849 | 31 / 26 |
| GTAO half resolution | 5258 / 5146 | 31 / 29 |

## Rigid depth/normal prepass

Rigid world draws use dedicated vertex programs without skinning/palette work. Cutouts still
sample authored alpha, and wet surfaces retain displacement. Normals preserve authored smoothing
and are oriented toward the camera. Finite, nonzero derivative planes remain valid even for
close-camera triangles; a small derivative magnitude alone must not reject them. Static/skinned,
both normal signs and MSAA are covered by the regression tests.

## AgX output reuse

The direct AgX path transforms existing storage outputs in place where format, ownership and
synchronization permit it. It does not remove required scene snapshots for refraction, temporal
history or consumers still sampling the previous image. Unsupported paths retain their original
resolve/copy. CPU and Vulkan references compare the same colour transform and output alpha.

## Separate Vulkan draw integer

`vk-draw-uniform` moves one explicitly marked scalar vertex integer into four bytes of push
constants. Water uses this for `water_first_triangle`; changing it no longer dirties the whole
uniform block. Commands capture its value, and indirect batch identity includes its bits.
There is no extra vertex stream or GPU allocation. Arrays, other types, shared-stage uniforms,
native compute/material programs and failed optional compilation retain the original uniform.
OpenGL reads the ordinary declaration. Restart or reload programs when switching the option.

## Validation and measured scope

The equivalence fixtures compare original and optimized paths with Vulkan validation, resource
churn, reuploads, moving objects and enhanced lighting on/off. Dedicated tests cover water state,
mesh reconstruction, wetness, particles, cutouts, MSAA, palette history and shader variants.
FP32 fallback and enhanced-disabled builds exercise supported alternatives. The camera visibility
reuse entry retains its explicitly listed pixel tolerance; exactness is not claimed beyond each
registry entry's contract.

Selected warmed Novalis opening measurements on Radeon 780M, 1128x634 internal and 2256x1269
output, FP16, low shadows, medium volumetrics, unchanged FSR/GTAO/blur, validation off:

| Change | Scope | Reference / retained median (ms) |
|---|---|---:|
| Split probe kernels | Whole probe selection GPU | 0.387 / 0.306 |
| Fixed shader variants | Opaque plus following glow GPU | 3.441 / 2.894 |
| Fixed shader variants | GTAO horizons GPU | 1.149 / 1.035 |
| Receiver setup reuse | Early GI/cascades GPU | 1.049 / 1.025 |
| Separate draw integer | Effect strips CPU | 1.642 / 1.470 |
| Separate draw integer | Effect strips GPU | 1.253 / 1.212 |

Each pair is the median of five alternating warmed runs. GPU scopes are summed within each of
the last 100 complete frame windows before taking the median; nested scopes must not be added.
Raw clocks vary: receiver setup improved in three raw pairs and all five shadow-normalized
pairs, while the separate integer improved in four raw pairs. Total effects CPU was essentially
unchanged. These support pass-specific savings, not an overall FPS promise. Other levels,
GPUs and drivers can differ. Native Windows Vulkan was exercised; Android/macOS hardware and
OpenGL execution require their own validation.

## Tile-based GPUs

Phone GPUs (Arm Mali, Qualcomm Adreno, Apple, Imagination) bin each pass's geometry and keep its
attachments in tile memory; what they pay for is vertex binning and the bytes a pass loads from
and stores to memory, not the pixels it shades. `vkgl::tile_based()` says whether the device is
one: the vendor ID decides, and `OPENRAC_TILE_BASED=1` or `0` overrides it, so a desktop GPU can
run the same paths. The capture report's `gpu passes` line records it.

- **`shadow-depth-only`.** The shadow atlas, the static shadow cache and the scrolling caches
  are a float depth image alone. Before, each also had an RGBA8 colour and a stencil attachment
  that nothing read, which a tile-based GPU cleared and stored every frame.
- **`msaa-pass-resolve`.** A blit that resolves a whole multisampled colour image into a
  single-sampled one of the same size and format, while the multisampled image's pass is still
  open, becomes that pass's resolve attachment. The samples never leave tile memory; before,
  the pass stored them and a separate resolve read them back.
- **`fsr-reactive-r8`.** The upscaler's reactive mask is one R8 channel instead of RGBA8; the
  upscaler reads only its red channel.
- **`motion-blur-adaptive-samples`.** The blur's gather takes two samples a display pixel of
  each trail's length (at least 8) instead of always `motion_blur_samples` (two thirds of it
  along the receiver's own trail): a short trail no longer samples the same texels many times.
  Not byte-identical: on Novalis while turning, up to about 20% of pixels differ, under 0.2% by
  more than 4 of 255 and none by more than 32; the trails look the same.
- **`attachment-untouched`.** A deferred Vulkan pass whose draws and clears never touch an
  attachment (no colour write, no depth or stencil test, no clear) gives it the load and store
  operation NONE (`VK_EXT_load_store_op_none` or `VK_KHR_load_store_op_none`): the attachment
  is neither read in nor written back, and keeps what it held. Before, such a pass loaded and
  stored it anyway, for example the display depth in the copy to the screen. Byte-identical.
- **`pass-render-area`.** A deferred Vulkan pass's render area is the rectangle its draws
  (their scissors, or their indexed viewports) and clears touched, so it loads and stores only
  that rectangle. When the first thing in the pass is a clear of that whole rectangle, the pass
  begins cleared instead of loading it (the clear stays in the pass, so its value is the one
  seen). A clear the pass begins with, and an in-pass resolve, make the area the whole target.
  Byte-identical.
- **`overwrite-discard`.** The temporal targets a full-screen draw overwrites whole (camera
  motion, its depth copy, the reactive mask), the blur's velocity and jump flood targets, and
  the display under the copying blur gather are let go (`glInvalidateFramebuffer`) before the
  draw, so the pass does not load them. Byte-identical; the equivalence test's poison mode
  checks that nothing reads what was let go.
- **Arm ASR.** On a Qualcomm (Snapdragon) GPU the temporal module upscales with Arm Accuracy Super
  Resolution (`port/enhanced/asr/README.md`), whose fragment passes suit these GPUs better than
  FSR 3.1's compute passes. `OPENRAC_TEMPORAL_UPSCALER=asr` or `fsr3` chooses either one on any
  GPU; the capture report's `enhanced` line names the one in use.
- **Pass timing.** Timestamps written inside an open render pass on a tile-based GPU measure
  the binning, not the shading, so the capture's per-pass GPU column reads about zero there.
  A recording ends the pass around each GPU timer in one frame of ten (every frame with
  `OPENRAC_GPU_PASS_TIMING`): those frames give each section's own time, at the cost of extra
  loads and stores, and are left out of the frame's GPU time.

- **`probe-fast-blended`.** Blended static passes (glass, water, foliage) and the mobys' glow,
  translucent and effect passes read probe light from
  the best volume alone, without each probe's depth test, and filter shadows with four taps.
  Not byte-identical (Enhanced may be lossy here): in the equivalence test at most 0.28% of a
  frame's pixels differ, by up to 26 of 255. The cheaper light exists only in the static
  blended shader variant and a mesh variant for the mobys' blended passes, which these passes use
  whenever the entry is on.
  `OPENRAC_PROBE_FAST_OFF` turns it off too.

The registry entries above, except `motion-blur-adaptive-samples` and `probe-fast-blended`, are
lossless:
`render_equivalence_vulkan --opt <name>` compares frames with each one on and off with no
tolerance. The scrolling static shadow caches above
would save the most binning on these GPUs, but they are not the default there: their texel-snapped
cascades and unfitted caster bounds change the shadows' pixels (`sun_shadow_vulkan` with
`OPENRAC_TILE_BASED=1`), so they stay behind `OPENRAC_SCROLLING_SHADOWS`.

## Vulkan render graph

Vulkan declares dependencies for shadow caches and combination, surface depth/normals,
GTAO, tiled lighting and probes, water, world colour and temporal processing.
The graph is the only Vulkan recording path for these passes. OpenGL retains its
compatibility path. Hi-Z remains optional and defaults off.

Compatible work shares a compiled plan. Native SDK dispatches execute before their
success/failure decision is consumed; SDK-private histories and barriers stay opaque.
Unknown providers use separate scoped graphs. HUD drawing and presentation retain
explicit boundaries and existing queue submissions.

`surface_chain`, `sky_chain`, `colour_graph`, `shadow_graph` and `temporal_graph`
check output, ordering, partial preservation and rejection before GPU execution.
`vkgl::submission_counters().surface_chains` counts completed shared sections.
The graph changes dependency planning, not shader algorithms or render resolution.

Shader specialisation is unconditional: the former `shader-variants` registry switch and
generic shader reference paths have been retired. Other optimisation switches retain their
independent on/off comparisons.

Static colour shaders (`OPENRAC_STATIC_COLOUR`: terrain, ties, shrubs) leave out the mods'
materials, which only mobys carry. On Adreno 630 (Turnip) the world fragment shaders drop
from 834-900 to 115-193 instructions; the picture does not change.

## opaque-depth-gequal: LRZ over the reused depth

With a depth prepass, the opaque colour passes draw over its depth with writes off. They tested
EQUAL. Qualcomm's driver turns Adreno's low-resolution Z (LRZ, the coarse early depth test before
the fragment shader) off for EQUAL; Mesa's Turnip does the same, matching it
([Turnip LRZ](https://gitlab.freedesktop.org/mesa/mesa/-/merge_requests/16014)). GEQUAL
(reversed depth: nearer or equal) keeps LRZ valid when depth writes are off.

The picture is the same: every surface the reused passes draw is in the prepass with the same
positions, so no fragment is nearer than the depth there, and GEQUAL passes exactly the ones EQUAL
does. Should a prepass vertex shader round a depth a little farther than the colour one, GEQUAL
still draws that fragment where EQUAL would leave a hole. The passes that write depth (surface
layers, blended passes) are unchanged. The Graphics sweep measures it on a device (its step with
the entry off); the equivalence test compares frames with it on and off.

## vk-pass-tape: LRZ on older Adreno

A pass picks its load and store operations at its end, so its draws are first recorded into a
secondary command buffer. Adreno before 650 (610 to 640, most low-end phones) turns its
low-resolution Z (LRZ) off for a pass run from a secondary buffer
([Qualcomm](https://docs.qualcomm.com/bundle/publicresource/80-78185-2/topics/mobile_best_practices.md),
[Mesa's tu_lrz.cc](https://gitlab.freedesktop.org/mesa/mesa/-/blob/main/src/freedreno/vulkan/tu_lrz.cc)).

With the entry on there, the pass's commands are kept on the CPU (`CommandTape`) and recorded
into the frame's buffer when the pass ends. The commands and their order are the same, so the
picture is the same. On Turnip's Adreno 630 (drm-shim, no GPU) the world pass gets LRZ: its
first 16 draws write it, later ones are tested against it. Keeping the commands costs about
0.1 ms of CPU a frame on a desktop CPU, so other GPUs keep secondary buffers.
`OPENRAC_PASS_TAPE=1` or `0` forces it; `pass_tape_vulkan` compares frames with it on and off.

## vertex-position-stream: a tight buffer for positions

A level vertex is 72 bytes: position, normal, colour, texture coordinate and more, interleaved. The
shadow, depth and velocity passes read the position alone, and so does the binning pass a tile GPU
runs before every render pass. With the wide vertex each of them pulls 72 bytes through the cache
for the 12 it uses. Arm's guide asks for a
[position stream of its own](https://developer.arm.com/documentation/101897/latest/Vertex-shading/Attribute-layout)
for this reason.

With the entry on, the level upload writes the positions a second time into a tight buffer and
attribute 0 reads from it. The other attributes stay where they were. The values are the same
floats, so the picture is the same; the cost is 12 bytes of memory a vertex. The Graphics sweep has
a step with the entry off.

## shadow-far-alternate: far cascades every other frame

The sun has four cascades. The nearest and Ratchet's map are drawn every frame. Cascades 1 to 3
cover far ground where a shadow moves little between two frames, yet they are most of the atlas's
vertex work. With the entry on, a frame keeps cascades 2 and 3 as the last frame drew them, and the
next frame keeps cascade 1, so each frame draws about half of the far work. Insomniac's own engine,
Cyberpunk 2077 and Unreal update far cascades at a lower rate for the same reason.

A cascade is kept only when it is safe:

- The last frame drew it into the atlas (never kept two frames running).
- Every corner of this frame's slice lies inside the cascade as drawn, by the filter's margin. The
  far cascades' caster volumes reach 1/16 of their radius further (`kFarCascadeSlack`) so that a
  walking or turning camera still fits; a fast turn does not, and then the cascade is drawn.
- The static layers, the hero's map and the atlas are what they were.
- The static shadow cache and the scrolling caches are off (they fill the atlas their own way).

A kept cascade is sampled with the matrix it was drawn with, so its shadows stay where they were
drawn. What changes: a moving object's shadow in cascades 1 to 3 is one frame late.

The atlas holds the nearest cascade and the hero's map at the top and cascades 1 to 3 in a row
below. A frame that keeps some draws two passes, each cleared with a scissor first and covering only
its own rectangles: on a tile GPU the kept rectangles are neither loaded nor stored. The
`shadow_far_kept` gauge counts the kept cascades; the Graphics sweep has a step with the entry off.

Measured on Novalis in the cloud container (software Vulkan, 480x270), walking: 4.3 million shadow
triangles a frame with the entry off, 3.6 and 2.5 million in turn with it on; 47 MB of attachments
stored a frame against 37 MB on average. The picture differs on 2 to 3% of the pixels, by at most
12 of 255.

## vk-program-keep: pipelines kept across level loads

A level's load deletes the level renderer's shader programs and links them again. The shaders are
the same text from level to level, but each link gave the program a new serial, and the pipelines
are keyed by it. So every load made all pipelines again: on the title screen, on the flight to a
planet and on the planet itself. With Enhanced graphics the shaders are large, and a phone's driver
takes about 150 ms for each pipeline it has not cached.

With the entry on, the game asks the backend to keep programs (`vkgl::keep_programs`). A deleted
program's modules, layouts, pipelines and parts wait in a pool of up to 128. A link whose SPIR-V,
layout and descriptor types match takes them and renames their keys to its serial. Uniform values
and descriptor sets are never kept: the new program starts from zero, as OpenGL asks. The pre-warm
then queues only what the program still misses. The oldest kept program is destroyed when the pool
is full. The tests' own retention (`vkgl::test_reuse_programs`) shares the pool and is unchanged.

Measured in the cloud container (software Vulkan, Enhanced graphics, Low), pipelines and parts made
at a level's load:

| Load | Entry off | Entry on |
|---|---|---|
| Title screen (first of the run) | 131 in 19.4 s | 131 in 19.3 s |
| Flight to the planet | 131 in 19.1 s | 26 in 0.10 s |
| Novalis | 135 in 18.6 s | 16 in 0.46 s |

The frames are the same bytes. The `vk_program_reuses` gauge counts the links that took kept
objects. Its test is `render_equivalence_support`.

## Shader feature variants

OpenGL, OpenGL ES and Vulkan graphics fix all feature modes named by their shaders in
`// openrac_mode: name name ...` comments. In Vulkan, these scalar integer declarations become
specialisation constants at link time:

```glsl
layout(constant_id = 1003) const int probe_mode = 0;
```

Their GL names and setters address CPU-only values used in the pipeline key. The shader has
no uniform branch for these modes. Every observed value remains specialised, including modes
with more than four values. There is no generic pipeline fallback or switch to disable variants.
Per-draw material buffer fields and ordinary runtime data remain runtime data.

An unseen variant is compiled for its first draw, which can stall that frame. Its exact key is
recorded in the manifest, so later runs prewarm the observed variants behind the loading screen.
Programs with modes never prewarm unspecialised shader library parts. A failed variant link
reports its compiler error instead of compiling an all-features shader. Programs with no modes
have one shader variant. MoltenVK receives the same specialisation constants as other Vulkan
drivers; `OPENRAC_GL_API=metal` selects this Vulkan path.

`vulkan_uniform` checks exact pixels, values beyond the former four-value limit, `INT_MAX` and
reuse across frames. `vulkan_prewarm` checks cold and warm contexts with and without graphics
pipeline libraries.

On native OpenGL and ES, `shader_variants` replaces the same marked declarations with GLSL
`const int` values before the driver sees any source. The initial zero-valued program is an exact
variant. Feature setters update CPU values; the next draw or dispatch binds the exact native
program. Logical uniform and block locations remain stable, and ordinary runtime values are
replayed when a variant changes. Partial array writes preserve untouched elements. World instancing
uses the same hooks. Compute programs can declare feature modes through the same marker.

Observed GL feature combinations are saved beside the driver's program binaries and compiled
or loaded when the shader is rebuilt. Warm-up replays the observed sampler and block bindings
even before the renderer first sets them, and restores native values after drawing.
A failed cached variant is skipped during warm-up
and retried if a draw requests it. If the requested exact variant fails, the draw is skipped.
Binary caching can be disabled without disabling exact variants.
An individual native program cannot be hot-reloaded independently of its feature group; feature
shader source changes require a rebuild. Programs without feature modes keep ordinary hot reload.

`gl_shader_variants` and `gl_shader_variants_es` check constant-only driver reflection, values
beyond four combinations, `INT_MAX`, matrix and array replay, uniform block bindings, world
instancing, compute dispatch, state warm-up and loading observed combinations from the cache.
macOS OpenGL 4.1 skips the compute portion; MoltenVK uses the Vulkan tests instead.
