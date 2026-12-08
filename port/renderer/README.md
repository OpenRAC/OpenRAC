# renderer

The port's GPU renderer, library `openrac_renderer`: OpenGL 4.1 core,
shaped after OpenGOAL's renderer
([docs/port/OPENGOAL_NOTES.md](../../docs/port/OPENGOAL_NOTES.md), sections 3
to 5) and built on what [docs/port/RENDERER.md](../../docs/port/RENDERER.md)
records about how Ratchet & Clank draws. **No emulation**: nothing here models
the console's GS, vector units, VIF or DMA. Each of the game's subsystems has
a renderer that draws its kind of thing on the GPU.

It is not the window (`port/platform` opens it, and the Vulkan backend on it), not the game's
frame loop or the handoff to the render worker (the
[game frontend](../game/common/frontend/README.md)), and not the level viewer
([viewer/](../viewer/README.md)).

## Interface

`renderer.h` is the frame coordinator; `math.h` holds shared rendering math.
Implementation files are grouped by responsibility:

| Directory | Responsibility |
|---|---|
| `frame/` | Frame phases, surface chains, colour snapshots and subsystem contracts |
| `gl/` | GL interface, shader programs, framebuffers, warmup and program caching |
| `textures/` | Texture conversion, packs, pooling and filtering |
| `direct/` | Direct packet rendering and register definitions |
| `effects/`, `debug/` | Effects, shadows and diagnostic geometry |
| `settings/` | Rendering settings and the optimisation registry |
| `graph/`, `vulkan/` | CPU graph planning and Vulkan execution, through MoltenVK on Apple platforms |
| `world/`, `ui/`, `shaders/` | World rendering, overlays and shader sources |

| File | What | OpenGOAL's |
|---|---|---|
| `frame/colour_graph.h`, `frame/colour_graph_backend.h` | world colour phases, explicit shared reads and refraction snapshots; ordered bucket or prepared draw callbacks with Vulkan graph dependencies | |
| `renderer.h` | `Renderer` runs a list of `BucketRenderer`s each frame in the game's drawing order (sky, terrain, ties, shrubs, mobys, particles, HUD); `FrameInput` carries each bucket's packets and the camera | `OpenGLRenderer`, `BucketRenderer`, `SharedRenderState` |
| `direct/direct.h` | the direct renderer: GIF packets (PACKED, REGLIST, IMAGE, A+D) of the 2D path turned into draw calls. `GifInterpreter` (CPU) assembles primitives and groups them by GPU state; `DirectRenderer` translates that state to GL: blend equation, depth test, alpha test with the double draw for fail modes, scissor, fog, texture | `DirectRenderer` |
| `textures/texture_pool.h` | every texture as RGBA8 on the GPU, found by the base pointer in the game's TEX0 used as an **identifier**: textures converted ahead of time are `place`d there; images the game sends with IMAGE transfers are converted when first drawn and cached by content; `prepare` makes a level's textures at its load (`texture-prepare`, RENDER_PERF.md) | `TexturePool` |
| `textures/masked_pictures.h` | pictures the game makes of two others and a mask (the map's gray and yellow maps): the game's host C hands the two over, and the texture pool dumps and replaces those two, then puts the pack's pictures together by the mask | |
| `textures/texture.h` | conversions to RGBA8: PSMCT32/24/16, PSMT8 and PSMT4 (and their "H" forms) with CLUTs in CSM1 order, TEXA alpha; the chip's block layout only for a texture uploaded in one format and read in another | `texture_conversion.h` |
| `direct/gs.h` | the GS registers and the GIF tag as fields (public hardware documentation) | `common/dma/gs.h` |
| `frame/frame_record.h`, `frame/ui_records.h` | the frame recorder's commands, recordings and anchors (docs/port/FRAME_RECORDER.md), and the 2D layer's records (`UiQuad`, `UiItem`, `UiImage`); CPU only | |
| `direct/draw_state.h` | a 2D draw's GPU state in native values (blend coefficients and modes, alpha and depth tests, texture combine, scissor, write mask, target ids); no GS register | |
| `frame/subsystems.h` | placeholders for terrain (tfrag), ties, shrubs, mobys, sky and particles, each documenting what it must draw | `TFragment`, `Tie3`, `Shrub`, `Merc2`, `Sky`, `Sprite3` |
| `debug/debug_lines.h` | Unlit visible/hidden wireframes and finite camera/shadow clip geometry; GPU resources are created only when diagnostics draw | |
| [`graph/`](graph/README.md) | CPU-only pass/resource declarations, hazard validation and fixed-order barrier planning; used by Vulkan shadow, surface, lighting, water, colour and temporal passes | |
| `gl/gl.h` | the GL functions used, loaded through the context's loader; no generated loader | glad |
| `settings/render_opt.h` | the optimisation registry: every render optimisation by name, its default and its tolerance, switched off with `OPENRAC_RENDER_OPT_OFF` to compare it with its reference path; its own library, `openrac_render_opt` ([cmake/Render.cmake](../cmake/Render.cmake)), so that it builds without a window ([docs/port/RENDER_PERF.md](../../docs/port/RENDER_PERF.md)) | |
| `effects/ambient_occlusion.h` | `AmbientOcclusion`, the frame's post-process hook for ambient occlusion: `Renderer` runs the one registered with `set_ambient_occlusion` after the world's depth prepass (for the world's lighting) or after its last pass (composited), when the frame asks (`FrameInput::gtao`). The enhanced renderer's GTAO implements it (`enhanced/renderer/gtao.h`) and the game programs register it, so the renderer includes nothing of `enhanced/` | |
| `settings/gtao_settings.h` | `GtaoSettings`, the ambient occlusion's settings the frame carries and the player's settings keep | |
| `gl/shader.h`, `gl/framebuffer.h`, `math.h` | GLSL programs (`#version 410 core`, samplers `tex_T<n>` bound to unit n), off-screen targets, column-major matrices with a reversed-depth projection | `Shader`, `FramebufferTexturePair` |
| `gl/program_cache.h` | the driver's binaries of the programs `Shader` built (OpenGL and ES), in memory and on disk, so that a program built again from the same sources (each level, each run) is loaded instead of compiled | |

The renderer passes named surface, colour and temporal inputs between phases. Prepared scene draws
give the colour graph the texture reads used by each pass, including shadow maps and refraction
snapshots. Vulkan uses those reads to plan barriers. OpenGL executes the passes in order. The
[game frontend](../game/common/frontend/README.md) owns the handoff to the render worker.

Shaders are in `shaders/` and compiled into the library
([cmake/Window.cmake](../cmake/Window.cmake)). Feature markers (`// openrac_mode: ...`) select
exact variants on native OpenGL/ES (`gl/shader_variants.h`) and Vulkan, including MoltenVK.
OpenGL keeps logical uniform locations stable while switching native constant-only programs;
observed combinations are cached and warmed at later loads. Unseen combinations compile before
their draw rather than using a generic shader. See [shader feature variants](../../docs/port/RENDER_PERF.md#shader-feature-variants).

`ui/` is a library of its own, `openrac_renderer_ui` ([ui/README.md](ui/README.md)): what the game
programs draw over the game's picture with this GL (ImGui's draw lists on the Vulkan renderer's
window, the on-screen pad, the frame-rate counter, the debug menu's picture), kept apart so that
the renderer needs neither ImGui nor the platform's touch pad.

### Conventions (RENDERER.md, section 5)

- **Reversed depth**: the depth buffer is cleared to 0 and tested GEQUAL; the
  chip's Z, bigger nearer, goes straight to GL's window depth.
- **Colour 0x80 = 1.0** when modulating: the direct shader works in the chip's
  units (texel × vertex / 128, alpha 0x80 opaque) and writes alpha / 128.
- **No sample, no pixel**: the chip fills a pixel when its integer coordinates
  are inside the primitive and the scissor; a 2D primitive whose box holds no
  such point (between two rows, or slid barely past the screen's edge) is left
  out, as the chip draws nothing of it. Drawn bigger than 512 x 448, GL would
  fill the window pixels between the samples (the air meter's line at the
  right edge after it slid away).
- **Alpha-test fail modes** (FB_ONLY, ZB_ONLY, RGB_ONLY) by drawing twice:
  passing pixels with every write, then failing ones with only what the mode
  keeps; ATST NEVER draws once with the fail mode's writes.
- **Textures** are converted once and identified by their base pointer, never
  by an address in a model of the chip's 4 MB memory.

### Placeholders and gaps

`world/` holds the world renderers converted from ReRAC: terrain (tfrag) and
ties, with the game's level of detail, culling and fog replayed on the CPU
(`tfrag_lod.h`, `tie_lod.h`, `fog.h`); `draw_data.h` also defines the inputs
of shrubs, mobys, sky, particles and water, which have no renderer yet. The
placeholders (`frame/subsystems.h`) draw nothing yet: they need the game's
camera, visibility and lights, which come with the decompiled frame loop.
The level viewer ([viewer/](../viewer/README.md)) already draws the extracted
terrain, ties, shrubs, moby bind poses and sky.

The direct renderer covers the registers the 2D path uses. Not drawn
differently yet: region clamp and repeat (drawn as clamp), CSM2 CLUTs,
uploads into the middle of a buffer, local-to-local GS copies (ignored, as in
OpenGOAL), partial frame-buffer masks (a channel is masked only when all its
bits are), DATE, dithering. The hand-off from the game (which bytes reach
`FrameInput`, DESIGN.md section 4, item 3) is still open.

## Depends on

`renderer` sits in layer 3 of [port/tools/layering/rules.tsv](../tools/layering/rules.tsv), with
`renderer/world` and `renderer/vulkan` (which may include `renderer`; `renderer/vulkan` may also
include `renderer/world`) and `materials`. Below it, `common` (the log, statistics, profiler,
breadcrumbs, `Result`, `env.h`) and, in `world/profile.h`, `assets` (`assets/version.h`). One known
exception points up the other way: `platform/window.cpp` opens the Vulkan backend itself
(`renderer/vulkan/vkgl.h`). The CMake target `openrac_renderer` (`port/cmake/Window.cmake`) links
`openrac_common`, `openrac_sharp_cells` (`textures/sharp_cells.cpp`), `openrac_renderer_graph`
(`graph/`, [port/cmake/Render.cmake](../cmake/Render.cmake)) and, when `OPENRAC_VULKAN` is on,
`openrac_renderer_vulkan`. Third-party: xxHash's headers; OpenGL is loaded through the context's
loader (`gl/gl.h`, no generated loader). The Vulkan backend's libraries are listed in
[vulkan/README.md](vulkan/README.md), and `ui/`'s in [ui/README.md](ui/README.md).

## State and threads

- The program that draws owns the `Renderer`; the `Renderer` owns its `BucketRenderer`s (added in
  drawing order with `add`) and their GL objects, which `release()` frees while the context is
  still current.
- The GL calls run on the thread that holds the context. The images of the native effect quads are
  decoded on the game's thread (`renderer.h`). The
  [game frontend](../game/common/frontend/README.md) hands the frame to the render worker.
- The planning state of `graph/` is described in [graph/README.md](graph/README.md), and the Vulkan
  backend's in [vulkan/README.md](vulkan/README.md).

## Errors

`Renderer::init`, `add` and `add_game_renderers` return false (or null) and fill a `std::string`
with the reason. The colour recording calls (`record_colour` and the ones behind it) return
`Result`; `Renderer` turns a failed one into a `std::runtime_error`. `gl/shader.cpp` returns a
program's compile or link error as a message, and logs the driver's program log as an error on
Vulkan. The graph's failures are in [graph/README.md](graph/README.md#errors).

## Configuration

The optimisation registry (`settings/render_opt.h`) reads `OPENRAC_RENDER_OPT_OFF`. Single
optimisations have their own switches read through `common/stats.h`'s probes, among them
`OPENRAC_DEPTH_REUSE_OFF` (`renderer.cpp`), `OPENRAC_SHADOW_SCISSOR_OFF` and
`OPENRAC_EFFECT_PAIRS_OFF` (`effects/`), and `OPENRAC_SHADER_PACKAGE_STRICT`,
`OPENRAC_GPU_DRIVEN_OFF` and the Vulkan backend's other switches
([vulkan/README.md](vulkan/README.md)). The graph's `OPENRAC_RENDER_GRAPH_DUMP` is in
[graph/README.md](graph/README.md#configuration). The ambient occlusion's settings
(`settings/gtao_settings.h`) come with the frame. All variables:
[docs/port/DEBUGGING.md](../../docs/port/DEBUGGING.md).

## Tests

`renderer_texture` (conversions, layout, pool), `renderer_gif` (the
interpreter), `render_opt` and `render_opt_environment` (the registry's table and
`OPENRAC_RENDER_OPT_OFF`) run anywhere; `renderer_direct` draws packets into a framebuffer
and checks pixels, through SDL's offscreen driver (Mesa's llvmpipe without a
GPU), and reports itself skipped when no OpenGL 4.1 context can be made.

The main groups, beyond those:

- `renderer_math`, `renderer_shader`, `shader_package`, `program_cache`, `gl_shader_variants`,
  `gl_warmup`: the math, the shader programs, their packages, variants and caches.
- `world_lod`, `world_gl_smoke`, `world_profile` (`tests/world/`): the world renderers' level of
  detail, culling and fog against the rules their headers document, and their shaders and a frame on
  a real OpenGL 4.1 context.
- `frame_graph`, `frame_context`, `graph_submission`, `graph_breadcrumbs` and the other graph
  tests: listed in [graph/README.md](graph/README.md#tests).
- `colour_graph`, `depth_combine`, `shadow_graph`, `temporal_graph`, `frame_record`: the frame's
  phases and the recorder.
- The `vulkan_*` tests and `render_equivalence_*`
  ([port/cmake/Render.cmake](../cmake/Render.cmake)): the Vulkan backend, and the registry's
  optimisations checked on against off.

## Further reading

- [docs/port/RENDERER.md](../../docs/port/RENDERER.md): how Ratchet & Clank draws, and the
  conventions above (section 5).
- [docs/port/OPENGOAL_NOTES.md](../../docs/port/OPENGOAL_NOTES.md), sections 3 to 5: OpenGOAL's
  renderer, which this one is shaped after.
- [docs/port/RENDER_PERF.md](../../docs/port/RENDER_PERF.md): the optimisation registry, texture
  preparation and shader variants.
- [docs/port/FRAME_RECORDER.md](../../docs/port/FRAME_RECORDER.md): the frame recorder.
