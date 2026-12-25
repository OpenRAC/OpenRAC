# polaris/backends/vulkan

The port's main graphics backend, on every platform: [polaris/gpu](../../gpu/README.md), the
interface every renderer draws through, carried out with Vulkan (`VulkanBackend`,
[draw/gpu_backend.h](draw/gpu_backend.h)). [polaris/backends/opengl](../opengl/README.md) draws only where
Vulkan 1.1 cannot start. The backend keeps the state of the next draw
in Vulkan's own types; `draw/gpu_native.h` turns the interface's words into them. The comment at the
top of [vk.h](vk.h) says how its objects and rows map onto Vulkan.

Tests may put the backend into any state with OpenGL's own calls, in `tests/gl_calls`, which
turns OpenGL's numbers into Vulkan's. The game has none of them.

It needs Vulkan 1.1 or later. A device of Vulkan 1.3 is tier T2. A device of 1.1 or 1.2 is tier T1:
dynamic rendering and synchronization2 come from their extensions, where it has them
(`commands/render_passes.h` draws with render pass objects where it lacks the first),
extended dynamic state and pipelines linked from parts are off, and on 1.1 no vertex shader picks
a viewport (the sun's cascades are drawn as separate targets). The log says `vulkan: tier T1` or
`T2`. `OPENRAC_VULKAN_VERSION=1.1` makes a newer device run as T1, for tests.

On macOS and iOS the launcher labels this renderer **Metal**. The application loads its
bundled MoltenVK. The **macOS MoltenVK smoke** workflow
runs offscreen and swapchain presentation tests when dispatched manually.
[remote-mac.sh](../../../tools/remote-mac.sh) checks the bundled loader and records
the output on a target Mac.

## Interface

- [vk.h](vk.h): `openrac::vk`, the backend as the window and the frontend see it: `open` and
  `close`, `present`, the swap interval, the GPU-driven instance calls, the presents' timing (`present_timing`,
  `wait_for_present`) and the counters the debug tools read.
- [pipelines/shader_compiler.h](pipelines/shader_compiler.h): GLSL made into SPIR-V with glslang,
  with what an OpenGL program would answer about its uniforms and blocks.

Missing packaged graphics shaders use an embedded magenta/black error shader in both development
and release builds. Known vertex shaders preserve the geometry; unknown vertex interfaces draw a
viewport diagnostic. Strict package checks still fail. Configuration and tests are documented in
[openrac-shader-compiler](../../../tools/shader_compiler/README.md).

The implementation is split by responsibility:

- `graph/` owns Vulkan graph imports, execution, validation and prepared pass recording.
- `commands/` lowers native commands and submissions; `context/` owns device setup.
- `pipelines/`, `resources/` and `draw/` handle compilation, allocations and draw recording.
- `presentation/` handles the swapchain, HDR and frame pacing; `passes/` holds native compute
  passes.
- `cache/` and `diagnostics/` contain persistent caches, frame capture and profiling.

The public entry points and shared backend declarations remain beside this README.

| File | What it holds |
|---|---|
| [graph/graph_execution.cpp](graph/graph_execution.cpp), [graph/graph_imports.cpp](graph/graph_imports.cpp) | Ordered plan execution and canonical allocation imports |
| [graph/graph_immediate_work.cpp](graph/graph_immediate_work.cpp), [graph/graph_image_work.cpp](graph/graph_image_work.cpp) | Native buffer and image transfers, mip generation and attachment clears declared before recording |
| [graph/graph_pipeline.cpp](graph/graph_pipeline.cpp) | Active pass contracts, binding validation and pipeline command lowering |
| [graph/graph_state_translation.cpp](graph/graph_state_translation.cpp) | Context-independent stage, access and barrier translation shared by frame rendering and the baker |
| [graph/graph_states.cpp](graph/graph_states.cpp), [graph/graph_buffer_execution.cpp](graph/graph_buffer_execution.cpp) | Frame-owned transitions and buffer-only plans on independent devices |
| [commands/graph_queue.cpp](commands/graph_queue.cpp), [commands/native_command_encoder.cpp](commands/native_command_encoder.cpp) | Native queue submission and command recording boundaries |
| [vk_internal.h](vk_internal.h) | The state (`Context`, the one `g`) the files share, and the functions each file offers the others, grouped by the file that defines them |
| [vk_objects.h](vk_objects.h) | The types and constants of the backend's objects: buffers, textures, programs, frames |
| [vk_pipeline_keys.h](vk_pipeline_keys.h) | Pipelines by their key, those made ahead, and the state a command buffer holds |
| [vk.cpp](vk.cpp) | `g`, `open`, `close`, `present` and the rest of `vk.h` |
| [commands/vk_commands.cpp](commands/vk_commands.cpp) | Work deferred to the frame's end, the frame's ring, the two command buffers (`upload`, `main`, and `present` for the copy to the screen under `vk-tight-sync`) and the order between them (each barrier's stages: RENDER_PERF.md, "R-08"), GPU timing, submission, render targets, the passes (under `attachment-discard` recorded into a secondary buffer, so that their load and store operations follow what was dropped) and clears |
| [commands/vk_upload_ring.cpp](commands/vk_upload_ring.cpp) | The frame's ring of upload memory and the textures' staging buffers |
| [commands/vk_submit.cpp](commands/vk_submit.cpp) | A frame's command buffers begun, timed, ended and submitted |
| [commands/render_passes.cpp](commands/render_passes.cpp) | `vkCmdBeginRendering` with render pass and framebuffer objects, for a device without dynamic rendering |
| [resources/vk_resources.cpp](resources/vk_resources.cpp) | Images, views, pixel uploads and mip chains, samplers, buffers on the GPU and their texel views |
| [pipelines/vk_pipelines.cpp](pipelines/vk_pipelines.cpp) | Vertex formats, fixed-function state, and the pipeline of a draw |
| [pipelines/vk_pipeline_tables.cpp](pipelines/vk_pipeline_tables.cpp) | The tables that find a pipeline or a descriptor set by its key |
| [pipelines/vk_pipeline_prewarm.cpp](pipelines/vk_pipeline_prewarm.cpp) | Pipelines made ahead of their first draw on worker threads, and the manifest of their keys |
| [pipelines/vk_descriptors.cpp](pipelines/vk_descriptors.cpp) | Descriptor sets |
| [pipelines/vk_compute.cpp](pipelines/vk_compute.cpp) | Compute dispatches and memory barriers |
| [draw/vk_draw.cpp](draw/vk_draw.cpp) | One draw recorded with the current state; includes `draw/gpu_draw.inc` and `draw/gpu_materials.inc` |
| [draw/gpu_materials.inc](draw/gpu_materials.inc) | The native material path: material records and textures indexed by the draw |
| [pipelines/programs.cpp](pipelines/programs.cpp), [pipelines/programs.h](pipelines/programs.h) | Shaders and programs, linking and uniform writes |
| [draw/multisample_blit.inc](draw/multisample_blit.inc) | Single-sample colour copied into MSAA targets by a fullscreen draw, with caller state restored |
| [draw/gpu_draw.inc](draw/gpu_draw.inc) | GPU-driven instances: culling on the GPU and indirect draws |
| [resources/objects.cpp](resources/objects.cpp) | What the backend does with textures, buffers, vertex arrays and framebuffers: uploads, copies, reads, binds and deletes |
| [presentation/vk_present.cpp](presentation/vk_present.cpp) | The default framebuffer, the swapchain and its present mode, moving on to the next frame, presenting (the picture's waiting copy composed straight into the screen under `present-single-copy`) |
| [context/driver_quirks.h](context/driver_quirks.h), [.cpp](context/driver_quirks.cpp) | Every rule for one vendor's driver: which GPUs, what changes, why. Add new ones here, with a case in `tests/driver_quirks_test.cpp` |
| [context/vk_device.cpp](context/vk_device.cpp) | The physical and logical device, the surface, and teardown |
| [context/vk_instance.cpp](context/vk_instance.cpp) | The instance and the validation layer |
| [context/vk_pipeline_cache.cpp](context/vk_pipeline_cache.cpp) | The pipeline cache and the SPIR-V cache on disk |
| [context/vk_frames.cpp](context/vk_frames.cpp) | The frames' objects and the dummy resources |
| [cache/spirv_cache_file.h](cache/spirv_cache_file.h), [.cpp](cache/spirv_cache_file.cpp) | The SPIR-V cache: what glslang made of each program and stage, in memory and in its file beside the pipeline cache, and the encoding of a compiled program |
| [cache/pipeline_cache_file.h](cache/pipeline_cache_file.h), [.cpp](cache/pipeline_cache_file.cpp) | The pipeline cache's files in that envelope: the driver's data, and the manifest of the keys made, with each key's program identity and age |
| [presentation/hdr_output.cpp](presentation/hdr_output.cpp), [shaders/hdr_encode.comp](shaders/hdr_encode.comp) | HDR output ([HDR.md](../../../../docs/port/HDR.md)): the HDR swapchain, the pass that writes the frame into it, and the HDR metadata |
| [presentation/surface_format.h](presentation/surface_format.h) | Picks the swapchain's format and colour space from what the surface offers (no GPU code, so tests can check it) |
| [resources/vma.cpp](resources/vma.cpp) | The Vulkan Memory Allocator's implementation, compiled once |

### Graph imports

`GraphExecution` borrows resources through `import_image`, `import_buffer` and
`import_attachment`. `InitialContents::Preserve` retains valid incoming contents;
`InitialContents::Discard` requires producers to define them before any read.
These policies describe graph contents, not immediate GPU clears. Texture imports
use actual allocation identity and layout. Attachments accept one colour or depth
aspect; unsupported aspects and external layouts return an error.

### Graph transfers

`GraphExecution::copy_buffer_to_image` uses typed imported handles and an explicit
transfer-read byte range. Its work pass must declare the destination transfer write;
a later export supplies shader visibility. The command is valid only during a work
callback, checks bounds/format/texel alignment and records no extra barriers. Water's
graph and the legacy `copy_buffer_to_texture` share the native copy recorder.

### Compute graph inputs

`GraphExecution::capture_compute_reads` captures sampled images, texel buffers and uniform
blocks from the bound compute shader, using the descriptor path's texture lookup.
Storage reads and writes remain explicit pass declarations. `ComputeInputs::UniformBlocks`
omits samplers for shortlist branches that only read metadata. A failed capture leaves
the caller's pass unchanged. Loose uniforms and immutable
dummy descriptors stay backend-owned. Sampled images capture their complete mip chains
under the backend's one-layout-per-image tracker.

Read-only ring views retain their actual offsets and share one allocation identity.
A buffer subsequently bound for writable storage is promoted to stable storage,
including when it was already sampled earlier in the frame. Recording adds no
submissions, CPU waits or copies beyond existing buffer uploads.

### Graphics graph inputs

The backend implements `polaris/core/frame/colour_graph_backend.h`; the core renderer
includes that contract rather than Vulkan headers. Native colour and snapshot
declarations stay in this module, and compatibility recording stays in renderer.

`GraphExecution::capture_graphics_reads` captures the bound graphics program's
samplers, uniform ranges and read-only storage ranges. Both vertex and fragment
reader scopes are retained. Capture is transactional, and rejects compute programs.
Callers must declare any writable storage separately. Graphics samplers import
complete mip chains under the backend's one-layout-per-image tracker, as do compute
samplers. Writable-image imports retain their single-level contract.

### Temporal graph recording

`graph/temporal_graph.h` declares synchronous temporal raster, complete colour blit and
opaque native-compute phases. Raster inputs are explicit; read-only graphics storage
and palettes are captured once at object-motion shader setup. Overwrite and preserved
outputs have different contracts, and final display attachments remain available to
the HUD. No allocation or submission is added by these helpers.

`graph/graph_presentation.h` is the backend's private acquired-image bridge. It records the
compiled transfer and PRESENT transitions on the command buffer already chosen by the
presentation path. Swapchain ownership and semaphore waits stay with the context.
Vulkan uses graph dependency planning for temporal recording.

Temporal composition joins compatible temporal phases in a shared plan. Native SDK
dispatches flush the pending section before returning their success or failure;
fallback copies, blur and colour grading can then form the next section. SDK-private
histories and barriers remain opaque. FSR declares compute access. ASR declares both
fragment and compute sampling, with a native output that can be written by either pipeline.
Late overlays, HUD and acquired-image
presentation retain their existing boundaries.

`PreparedRaster` retains each pass's loose uniforms, sampler/block bindings and
framebuffer attachment descriptions. Execution installs those values and restores
later preparation values afterward, including on callback failure. Owners and
callbacks remain alive until the synchronous scope returns. Displayed-frame
history advances only after the complete temporal scope succeeds.

### Frame capture

`diagnostics/frame_capture.h` requests and reads a CPU-only frame-wide diagnostic on the owning
graphics thread. The existing executors append declarations at pass entry and after
nested work. Presentation compiles the capture, independently of the GPU submission.
`OPENRAC_RENDER_GRAPH_DUMP=1` logs one nonempty capture. Disabled capture retains no
source declarations. See [frame-wide diagnostics](../../core/graph/README.md)
for opaque boundaries and the limits of the captured model.

### Prepared surface recording

`graph/surface_batch.h` joins existing surface graph declarations within the synchronous
`renderer::run_surface_chain` scope. `graph/surface_batch_internal.h` owns the temporary
plan, image bindings and callbacks. Each compute work pass prepares one immutable
`PreparedDispatch`; multiple dispatches require separate declared passes. Graphics
and native-compute callbacks opt into deferred recording through `run_prepared`.

The collector rejects undeclared draws, copies, clears, barriers and submissions
during preparation. Compute setup may upload independent inputs and create frame
descriptors, but sampled-image transitions and GPU dispatches wait for the shared
compile. GPU timing surrounds execution rather than setup. Ordinary recording uses
the same dispatch helper without collecting packets.

`graph/surface_copy.cpp` declares complete depth/stencil copies, sample-zero depth resolves
and averaged normal-colour resolves. Native copy/resolve commands retain their
original coverage and formats. `graph/attachment_copy.h` shares their command emitters with
the backend's blits, so graph transitions do not duplicate native barriers.
Sources, destinations, extents and sample conversions
validate before the shared section executes.

Texture uploads declare the affected subresource before copying. Standalone compute-to-texture
copies declare the source bytes and export the destination for sampling. Readback transfers
export the staging range for host access before the caller waits and maps it. Copies to
mod-owned images preserve the mod's layout at the external boundary.

The sky scope joins shadows, atmosphere transport and sky composition. Late shadows join the surface
scope, followed by the first contiguous opaque/cutout world batch. Explicit early-cache reads
connect that batch to its compute producer. Bindless descriptors require a declared sampled image
and mip range. Immediate draws capture their bound materials with their other inputs. Ordered world
draws can declare late selections in a nested export, and reuse the read within the current raster
scope. An export without a barrier keeps pending indirect draws batched. Blended work retains the
original batch boundaries. Deferred callbacks borrow frame/provider state only until their enclosing
call returns. Native bind caches are invalidated when restoring raster state. Failed preparation or
compilation returns an error to the existing frame boundary. It does not retry a partially prepared
frame.

Native shadow composition uses `GraphExecution`, including the existing wrapped
static-depth offset, R32F storage output and sampled export. Its descriptors, push
constants and image owners are captured before compilation. No shadow-only barrier
executor remains.

`GraphExecution::run_ordered` records whole bucket callbacks that inherit the last
ordered callback's outgoing graphics state. The first callback starts from its
captured entry state; the scope publishes the last outgoing state. It does not
replace `run_prepared`, whose low-level draws require their captured bindings.
`world_colour.cpp` retains world-layer and blend order. Effects prepare simulation
and geometry before joining refraction copies and their sampled colour/depth reads.

`ColourAttachments::Colour` declares depth-free sky blending; ordinary world phases
retain colour/depth preservation. Descriptor-only graphics reads also use prepared
callbacks, so transport visibility can join the same plan as sky attachment writes.

`BucketRenderer::record_colour` declares ordinary bucket draws or prepares known
effect geometry before retaining its draw metadata. With opted-in temporal hooks,
the last supported world/effects sequence joins opaque snapshots, refraction and
motion/reconstruction inputs in one section. Nested `temporal_chain` calls finish
pending work before returning to the history owner. Native SDK decisions still
flush synchronously; unsupported providers and HUD retain their boundaries.

`run_surface_setup` finishes pending declarations and suspends collection around
material setup. Cold water simulation can then finish its borrowed callbacks and
transfers synchronously before effect snapshots enter the next shared section.

## Depends on

`polaris/gpu` (the interface it carries out), `renderer` (`polaris/core/gpu_draw.h`) and `common`
(the log, the statistics, `float_encoding.h`). Below them, SDL3 for the window's surface. The third-party libraries it wraps: volk (Vulkan's functions),
the Vulkan Memory Allocator, and glslang (in `pipelines/shader_compiler.cpp` only). The CMake target
is `openrac_renderer_vulkan` (`port/cmake/Window.cmake`).

Each program retains its last complete graphics pipeline key. Repeated draws compare that key
before hashing a context-cache lookup. Relinking or deleting a program clears its retained
pipeline before retirement. The context cache and pipeline pre-warm path remain available.

Shadow-depth combination uses the CPU [frame planner](../../core/graph/README.md) to declare its sampled
inputs, storage output and exported sampling state. `GraphExecution` records those dependencies on
the existing command buffer; `graph/graph_states.cpp` translates barriers and updates the legacy
layout tracker. The dispatch, descriptors and frame-slot ownership are unchanged.

`graph/graph_execution.h` runs synchronous pass callbacks against borrowed image and storage-buffer
allocations. It validates the complete subgraph before execution, records exact image or buffer
barriers, and exports consumer states on the existing queue. GTAO's prepass, optional Hi-Z,
horizon and filter integration uses this executor.

Mesh material records select base, emission and edge-aware upscaled colour textures from the
same bindless array, so changing the upscaled texture does not split compatible indirect batches.
Cache readiness stays a shared uniform to keep its fragment branch uniform within a batch.
Sampler and mip-view identity remain part of each array entry. Non-material shaders retain
ordinary descriptor bindings.

Rendering tests may explicitly enable `vk::test_reuse_programs`. A bounded context-local pool
retains immutable modules, layouts and pipelines across fresh links only when the complete
SPIR-V and layout modes match. Uniforms and descriptor state always start fresh. The pool is off
for player launches, bypassed by cache/lifecycle equivalence cases, and released before device
teardown. The focused support test checks pixel equality, uniform reset and driver-call savings.
Shadow and probe matrices also reuse these objects. `sun_shadow_test --gpu --fresh-programs`
(or `--gpu-reference --fresh-programs`) and `probe_gpu_test --fresh-programs` run the same checks
with fresh objects for performance and correctness comparisons.

## State and threads

All of the backend's state is one `Context`, reached through `detail::g` (`vk_internal.h`): made
by `open()` and destroyed by `close()`, null while the backend is closed. Only one backend is open
at a time, with one host thread accessing it. The frontend's render worker records an owned world
snapshot while the game simulates its next tick. The window thread builds UI and sends its draw data
and the drawable size to the worker for composition and presentation. Mods that need the native
Vulkan queue keep recording and submission on the game thread. GPU submission keeps its existing
two-frame queue; recording a world snapshot adds no submission. Resource changes, readbacks and
shutdown drain the worker first. The one asynchronous callback is `on_event`, which SDL calls from
its event thread when an Android app returns to the foreground; it only sets `surface_lost`, which
is atomic. Two frames are in flight: each frame slot's objects are reused, and its deferred work
run, once its fence has signalled. A static buffer of 64 KiB or more lives in device memory from its
first draw and its CPU copy is let go; a reader of its bytes reads them back with a command buffer
of its own (`buffer_bytes`, [RENDER_PERF.md](../../../../docs/port/RENDER_PERF.md), "R-05"). Turning
`g` into an object the backend passes around is P3-03 of the restructure
([PROGRESS.md](../../../../docs/restructure/PROGRESS.md)). While a pass is open under
`attachment-discard`, `Frame::main` is that pass's secondary command buffer; the pass's end gives
the frame's own back (`OpenPass`).

`Context::recorded` (a `RecordedState`) is what the frame's main command buffer holds of a draw's
state: the viewports, scissors, blend constants and stencil states last set, and the descriptor
sets with their layout and offset, the push constant, the vertex buffers and the index buffer last
bound. A draw records only what differs from it (the registry's `vk-state-skip`); the pipeline is
`Context::bound_pipeline`. It is forgotten at every begin of rendering and of the command buffers,
so nothing is trusted across passes, and a change of pipeline layout forgets the sets. Code that
records graphics state or binds into `main` outside `draw()` must forget it too.

The draw finds its pipeline in `Context::pipelines`, a `PipelineTable` (each pipeline once, found
by a hash of its key's bytes and a compare of the whole key, or by the key as a string on the
reference path), and its descriptor set in `Program::set_cache`; its temporary arrays are
`Context::scratch`'s, kept for their capacity, so a draw that finds both allocates nothing (the
registry's `vk-draw-cache`). A deleted program's pipelines leave the table with it.

Worker threads (one to four) build pipelines ahead (`PipelinePrewarm`, R-10). When a program
links, the keys earlier runs used (`PipelineManifest`) are queued. One mutex guards the queue and
results. The drawing thread takes a finished key, waits for a queued one, and builds the rest
itself. A level load waits for the queue (`vk::finish_pipelines`). The backend's close joins
the workers first.

The game keeps a deleted program's modules, layouts and pipelines (`vk::keep_programs`, the
registry's `vk-program-keep`, `test_program_cache.cpp`). The next link of the same SPIR-V and
layout takes them under its new serial, so a level's load makes no pipelines again.

A shader's feature modes (`// openrac_mode: ...`) are mandatory specialisation constants
(`mode_sources` in `programs.cpp`). Writing one updates CPU-only values in the pipeline key.
A draw compiles or waits for its exact variant; it never uses a generic shader. The manifest warms
observed variants on later runs. Programs with modes do not prewarm unspecialised shader parts.

With `vk-pipeline-library` (desktop), the workers also build each program's two shader parts. A
draw with an unknown key links four parts (`PipelineLibraries`) at once; the whole pipeline is
built on a worker and swapped in at a frame's start (`collect_prewarm`). The manifest and
pipeline cache are saved on `Context::cache_saver` at each load, every two minutes, and at close.

Built-in programs load from the build-generated shader package before consulting the writable SPIR-V
cache. The CPU-only [shader compiler](../../../tools/shader_compiler/README.md) assembles the supported
variants, emits SPIR-V and reflection, and puts its compressed archive in `libopenrac-shaders`, one
shared library that every program loads. Device-specific pipeline creation and prewarming stay here.
Material texture-array capacity is specialization constant 901, alongside the clip-space and
feature-mode constants.

`Context::spirv_cache` keeps development-time compiler results between runs (R-12), by hashes of
the final sources and compiler/package fingerprint. It is read at open and written at close,
beside the pipeline cache, and off when that cache is off. Built-in package loading remains on.
Missing variants can compile when `OPENRAC_SHADER_RUNTIME_COMPILER` is enabled; the standalone and
Android presets disable this fallback. `OPENRAC_SHADER_PACKAGE_STRICT=1` also refuses fallback and
bypasses the writable cache when checking packaged coverage.

The CPU compiler backends in `pipelines/shader_backend.cpp` and
`pipelines/native_shader_backend.cpp` share glslang initialization and reflection without a
Vulkan context. Development compilation retains stage-specific diagnostics after a failed link.
The pinned glslang dependency uses its translation arena for temporary SPIR-V operands through
[`glslang-operand-pool.patch`](../../../cmake/glslang-operand-pool.patch), applied by CMake.

`Context::persistent_sets` keeps, from frame to frame, the descriptor sets that bind only
textures, samplers and the ring (R-14, `vk-persistent-descriptors`), keyed by the program's serial
and each image's `Image::serial`, which is never reused, so a set of a deleted texture is never
found again; the least recently bound are freed past 4,096.

With `vk-extended-dynamic-state` on (off by default, R-11), the cull, front face, depth and
stencil state (`FixedState`) leaves the pipeline's key and the draw records it as Vulkan 1.3
dynamic state, through the same tracker.

## Errors

`open()` returns false with a message when Vulkan cannot start (the window then says why and does
not open). Recording, submission, fence and pool-reset failures stop the frame through
its existing exception boundary. A failed submit is never marked submitted or waited on. Shader
object failures leave the program unlinked with a diagnostic log. Descriptor allocation retries
only exhausted or fragmented existing pools; other failures and failures in a fresh pool stop
recording. Upload allocation failures cannot return null staging memory to callers.

Invalid texture extents, mip shifts, buffer update ranges and compute dispatch sizes are rejected
before unsafe arithmetic or driver calls. Native compute rejects image aliases involving a write
before changing layouts; duplicate read-only imports remain valid. The backend notes the first thing
it refused (`Refusal`), for the tests. Optional resource operations still return their documented failure values.
Single-sample colour copied into MSAA targets uses a fullscreen draw rather than an invalid Vulkan
image blit, including retained loading/menu backgrounds and flipped copies. The GPU-driven path
throws `std::runtime_error` when a page's fixed capacity is exceeded. With the validation layer on,
its messages go to the log and its errors are counted. The pipeline cache's file reports a damaged
file in its `SavedCache` and a failed save as false with a message (`cache/pipeline_cache_file.h`);
`context/vk_pipeline_cache.cpp` logs both as warnings, and the run goes on building its pipelines afresh.

## Configuration

Read at start. [DEBUGGING.md](../../../../docs/port/DEBUGGING.md) lists them, except the two
GPU-driven references, which [RAC1_GPU_DRIVEN.md](../../../../docs/port/RAC1_GPU_DRIVEN.md) lists:

- `OPENRAC_VULKAN_VALIDATION` (`vk.cpp`): Khronos' validation layer.
- `OPENRAC_VULKAN_PIPELINE_CACHE` (`context/vk_pipeline_cache.cpp`): where pipelines are cached between
  runs, or off; the pipeline manifest (R-10) and the SPIR-V cache (R-12) sit beside that file. The
  cache file is named after a key that hashes this directory's sources (`OPENRAC_VK_PIPELINE_KEY`,
  `port/cmake/Window.cmake`), so a build whose pipeline code changed starts a fresh cache. Programs
  that save the same file at once (tests run in parallel) each write their own temporary file and
  rename it into place, and a file that is not one whole save is dropped on reading
  (`cache/pipeline_cache_file.h`), since a damaged cache draws wrong colours.
- `OPENRAC_VK_UNIFORM_REUSE_OFF` (`vk_objects.h`), `OPENRAC_GPU_DRIVEN_OFF` (`vk.cpp`),
  `OPENRAC_GPU_MATERIALS_OFF` (`draw/gpu_materials.inc`): the reference paths the faster ones are
  measured against, as statistics probes.
- `OPENRAC_GPU_MARKERS` (`commands/vk_submit.cpp`, `context/vk_instance.cpp`): names the timed
  GPU passes for profilers, in a build configured with `-DOPENRAC_GPU_MARKERS=ON`.

## Tests

The renderer's tests run on this backend (`port/cmake/Window.cmake`), with the validation layer
where it is installed (Mesa's lavapipe in CI).

- `renderer_direct`, `renderer_shader`, `touch_overlay`, `imgui_draw`, `viewer`:
  every call the renderers make, carried out here.
- `vulkan_uniform`, `vulkan_uniform_reference`: uniform uploads and descriptor reuse, with the
  reuse on and off (`OPENRAC_VK_UNIFORM_REUSE_OFF`); a state bounce (A, B, A) draws A's pipeline
  and set again, deleting one program's pipelines leaves the others' usable, and cull and front
  face toggled in one pass draw alike as dynamic and as baked state, and a texture deleted and
  replaced never draws through the old one's set.
- `vulkan_failure`: injected shader, descriptor and submit failures, bounded upload sizes,
  framebuffer completeness and conflicting native-compute image imports, on an 8x8 offscreen target.
- `render_opt_vulkan`: the render counters of `SubmissionCounters` follow a fixed scene's draws
  (every draw a draw command, one submit a frame), printed for the reports of
  [RENDER_PERF.md](../../../../docs/port/RENDER_PERF.md).
- `vulkan_present_timing`: the device opened with each presentation extension switched off
  (`vk::Config`), and presenting.
- `vulkan_present`: the one copy to the screen against the two it replaces, drawn into stand-ins of
  the screen and compared byte for byte, and a draw after the blit making the copy first.
- `vulkan_buffer`: a static buffer drawn, rewritten in part, filled again and read as a uniform block, frame after frame, under the reference path, device memory and
  the staging copy (`static-buffers-*`); the mirror let go and nothing through the ring.
- `pipeline_cache_file`: the cache's file read back whole, a damaged one dropped, and writer threads
  and writer processes saving one file at once leaving one whole save; the manifest read back, and
  one of another key size, cut short or of another magic dropped. It needs no GPU.
- `spirv_cache`: a program from the SPIR-V cache is the program glslang makes, word for word; a
  damaged, stale or colliding entry gives nothing. It needs no GPU.
- `vulkan_prewarm`: a second run's draws make none of the first run's pipelines (the worker made
  them), and nothing is made ahead for a program no longer built, with the entry off, or from a
  damaged manifest.
- `early_lighting_vulkan`, `probe_gpu_vulkan`, `hero_shadow_vulkan`, `sun_shadow_vulkan`,
  `sun_shadow_filter_reference_vulkan`, `gtao_vulkan`, `gtao_horizon_vulkan`,
  `enhanced_rendering_vulkan`, `enhanced_rendering_off_vulkan`: the enhanced rendering's passes on
  Vulkan.

## Further reading

- [vk.h](vk.h): how the backend's objects, programs, state and rows map onto Vulkan.
- [docs/port/ANDROID.md](../../../../docs/port/ANDROID.md): why the port has a Vulkan renderer, and
  the custom drivers it serves.
- [docs/port/RAC1_GPU_DRIVEN.md](../../../../docs/port/RAC1_GPU_DRIVEN.md): the GPU-driven instances
  and the native material path.
- [docs/port/DEBUGGING.md](../../../../docs/port/DEBUGGING.md): the variables above, and the
  counters (`vk::submission_counters()`).
- [docs/port/RENDER_PERF.md](../../../../docs/port/RENDER_PERF.md): every render counter and gauge,
  where it is counted, the timed sections, and the optimisation registry.
