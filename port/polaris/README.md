# Polaris

The port's renderer, all in this folder. It draws with Vulkan
([backends/vulkan/](backends/vulkan/README.md)), or with OpenGL
([backends/opengl/](backends/opengl/README.md)) on devices without Vulkan 1.1. The main library is
`openrac_renderer`. It is shaped after the renderer of
[OpenGOAL](https://github.com/open-goal/jak-project) and built on what [docs/port/RENDERER.md](../../docs/port/RENDERER.md)
records about how Ratchet & Clank draws. **No emulation**: nothing here models
the console's GS, vector units, VIF or DMA. Each of the game's subsystems has
a renderer that draws its kind of thing on the GPU.

It is not the window (`port/platform` opens it, and the Vulkan backend on it), not the game's
frame loop or the handoff to the render worker (the
[game frontend](../game/common/frontend/README.md)), and not the level viewer
([viewer/](../viewer/README.md)).

## Interface

`core/renderer.h` is the frame coordinator; `core/math.h` holds shared rendering math.

| Directory | Responsibility |
|---|---|
| [`gpu/`](gpu/README.md) | The renderer's own interface to the graphics card: programs, draws and passes. Every renderer draws through it |
| `backends/` | The code that carries `gpu/` out: [`backends/vulkan/`](backends/vulkan/README.md) (MoltenVK on Apple platforms) and [`backends/opengl/`](backends/opengl/README.md). The only place with a graphics API's calls |
| `core/` | The frame, the GLSL programs and the off-screen targets |
| `core/frame/` | Frame phases, surface chains, colour snapshots and subsystem contracts |
| [`core/graph/`](core/graph/README.md) | The plan of a frame's passes, on the CPU |
| `core/settings/`, `core/debug/` | Rendering settings, the optimisation registry, diagnostic geometry |
| [`features/scene/`](features/scene/README.md) | A level and its live mobys |
| `features/direct/`, [`features/ui/`](features/ui/README.md) | The game's 2D layer; what the port draws over the picture |
| `features/effects/`, `features/world/` | Effects and shadows; the world's fog, GS state and record buffers |
| `assets/textures/` | Texture conversion, packs, pooling and filtering |
| `shaders/` | Shader sources |
| [`enhanced/`](enhanced/README.md) | Enhanced rendering |

| File | What | OpenGOAL's |
|---|---|---|
| `core/frame/colour_graph.h`, `core/frame/colour_graph_backend.h` | world colour phases, explicit shared reads and refraction snapshots; ordered bucket or prepared draw callbacks with Vulkan graph dependencies | |
| `core/renderer.h` | `Renderer` runs a list of `BucketRenderer`s each frame in the game's drawing order (sky, terrain, ties, shrubs, mobys, particles, HUD); `FrameInput` carries each bucket's draws and the camera | `OpenGLRenderer`, `BucketRenderer`, `SharedRenderState` |
| `features/direct/direct.h` | the 2D layer. `UiPainter` (`ui_painter.h`, CPU) turns the recorder's commands into draws grouped by state; `DirectRenderer` draws them: blend, depth test, alpha test with the double draw for fail modes, scissor, fog, texture | `DirectRenderer` |
| `assets/textures/texture_pool.h` | every texture as RGBA8 on the GPU, found by the base pointer in the game's TEX0 used as an **identifier**: textures converted ahead of time are `place`d there; images the recorder keeps are converted when first drawn and cached by content; `prepare` makes a level's textures at its load (`texture-prepare`, RENDER_PERF.md) | `TexturePool` |
| `assets/textures/masked_pictures.h` | pictures the game makes of two others and a mask (the map's gray and yellow maps): the game's host C hands the two over, and the texture pool dumps and replaces those two, then puts the pack's pictures together by the mask | |
| `assets/textures/texture.h` | conversions to RGBA8: PSMCT32/24/16, PSMT8 and PSMT4 (and their "H" forms) with CLUTs in CSM1 order, TEXA alpha; the chip's block layout only for a texture uploaded in one format and read in another | `texture_conversion.h` |
| `features/direct/gs.h` | the GS registers as fields (public hardware documentation), for the state the games name in them | `common/dma/gs.h` |
| `core/frame/frame_record.h`, `core/frame/ui_records.h` | the frame recorder's commands, recordings and anchors (docs/port/FRAME_RECORDER.md), and the 2D layer's records (`UiQuad`, `UiItem`, `UiImage`); CPU only | |
| `features/direct/draw_state.h` | a 2D draw's GPU state in native values (blend coefficients and modes, alpha and depth tests, texture combine, scissor, write mask, target ids); no GS register | |
| `core/debug/debug_lines.h` | Unlit visible/hidden wireframes and finite camera/shadow clip geometry; GPU resources are created only when diagnostics draw | |
| [`core/graph/`](core/graph/README.md) | CPU-only pass/resource declarations, hazard validation and fixed-order barrier planning; used by Vulkan shadow, surface, lighting, water, colour and temporal passes | |
| [`gpu/`](gpu/README.md) | the drawing calls the renderers are written in, carried out by [`backends/vulkan/`](backends/vulkan/README.md), or by [`backends/opengl/`](backends/opengl/README.md) on devices without Vulkan 1.1 | |
| `core/settings/render_opt.h` | the optimisation registry: every render optimisation by name, its default and its tolerance, switched off with `OPENRAC_RENDER_OPT_OFF` to compare it with its reference path; its own library, `openrac_render_opt` ([cmake/Render.cmake](../cmake/Render.cmake)), so that it builds without a window ([docs/port/RENDER_PERF.md](../../docs/port/RENDER_PERF.md)) | |
| `features/effects/ambient_occlusion.h` | `AmbientOcclusion`, the frame's post-process hook for ambient occlusion: `Renderer` runs the one registered with `set_ambient_occlusion` after the world's depth prepass (for the world's lighting) or after its last pass (composited), when the frame asks (`FrameInput::gtao`). The enhanced renderer's GTAO implements it (`polaris/enhanced/renderer/gtao.h`) and the game programs register it, so the renderer includes nothing of `polaris/enhanced/` | |
| `core/settings/gtao_settings.h` | `GtaoSettings`, the ambient occlusion's settings the frame carries and the player's settings keep | |
| `core/shader.h`, `core/framebuffer.h`, `core/math.h` | GLSL programs (`#version 410 core`, samplers `tex_T<n>` bound to unit n), off-screen targets, column-major matrices with a reversed-depth projection | `Shader`, `FramebufferTexturePair` |

The renderer passes named surface, colour and temporal inputs between phases. Prepared scene draws
give the colour graph the texture reads used by each pass, including shadow maps and refraction
snapshots. The backend uses those reads to plan barriers. The
[game frontend](../game/common/frontend/README.md) owns the handoff to the render worker.

Shaders are in `shaders/` and compiled into the library
([cmake/Window.cmake](../cmake/Window.cmake)). Feature markers (`// openrac_mode: ...`) select
exact variants; an unseen one compiles before its first draw rather than using a generic shader. See
[shader feature variants](../../docs/port/RENDER_PERF.md#shader-feature-variants).

`features/ui/` is a library of its own, `openrac_renderer_ui` ([ui/README.md](features/ui/README.md)): what the game
programs draw over the game's picture (ImGui's draw lists on the Vulkan renderer's
window, the on-screen pad, the frame-rate counter, the debug menu's picture), kept apart so that
the renderer needs neither ImGui nor the platform's touch pad.

### Conventions (RENDERER.md, section 5)

- **Reversed depth**: the depth buffer is cleared to 0 and tested GEQUAL; the
  chip's Z, bigger nearer, is the depth written.
- **Colour 0x80 = 1.0** when modulating: the direct shader works in the chip's
  units (texel × vertex / 128, alpha 0x80 opaque) and writes alpha / 128.
- **No sample, no pixel**: the chip fills a pixel when its integer coordinates
  are inside the primitive and the scissor; a 2D primitive whose box holds no
  such point (between two rows, or slid barely past the screen's edge) is left
  out, as the chip draws nothing of it. Drawn bigger than 512 x 448, the GPU would
  fill the window pixels between the samples (the air meter's line at the
  right edge after it slid away).
- **Alpha-test fail modes** (FB_ONLY, ZB_ONLY, RGB_ONLY) by drawing twice:
  passing pixels with every write, then failing ones with only what the mode
  keeps; ATST NEVER draws once with the fail mode's writes.
- **Textures** are converted once and identified by their base pointer, never
  by an address in a model of the chip's 4 MB memory.

### Placeholders and gaps

`features/world/` holds what the level scene ([polaris/features/scene/](features/scene/README.md)) shares with the backend: the fog
line (`fog.h`), the GS alpha and depth test values (`gs_pass.h`) and the record buffers (`gpu.h`).
The scene draws the world.

The 2D layer covers the registers the games' 2D uses. Not drawn as the console
does: region clamp and repeat (drawn as clamp), CSM2 CLUTs,
uploads into the middle of a buffer, local-to-local GS copies (ignored, as in
OpenGOAL), partial frame-buffer masks (a channel is masked only when all its
bits are), DATE, dithering.

## Depends on

`renderer` sits in layer 3 of [port/tools/layering/rules.tsv](../tools/layering/rules.tsv), with
`polaris/features/world` and `polaris/backends/vulkan` (which may include `renderer`; `polaris/backends/vulkan` may also
include `polaris/features/world`) and `materials`. Below it, `common` (the log, statistics, profiler,
breadcrumbs, `Result`, `env.h`) and, in `features/world/profile.h`, `assets` (`assets/version.h`). One known
exception points up the other way: `platform/window.cpp` opens the Vulkan backend itself
(`polaris/backends/vulkan/vk.h`). The CMake target `openrac_renderer` (`port/cmake/Window.cmake`) links
`openrac_common`, `openrac_sharp_cells` (`assets/textures/sharp_cells.cpp`), `openrac_renderer_graph`
(`core/graph/`, [port/cmake/Render.cmake](../cmake/Render.cmake)) and `openrac_renderer_vulkan`.
Third-party: xxHash's headers. The Vulkan backend's libraries are listed in
[vulkan/README.md](backends/vulkan/README.md), and `features/ui/`'s in [ui/README.md](features/ui/README.md).

## State and threads

- The program that draws owns the `Renderer`; the `Renderer` owns its `BucketRenderer`s (added in
  drawing order with `add`) and their GPU objects, which `release()` frees while the device is
  still open.
- The drawing calls run on one thread, the render thread. The images of the native effect quads are
  decoded on the game's thread (`core/renderer.h`). The
  [game frontend](../game/common/frontend/README.md) hands the frame to the render worker.
- The planning state of `core/graph/` is described in [graph/README.md](core/graph/README.md), and the Vulkan
  backend's in [vulkan/README.md](backends/vulkan/README.md).

## Errors

`Renderer::init` and `add` return false (or null) and fill a `std::string`
with the reason. The colour recording calls (`record_colour` and the ones behind it) return
`Result`; `Renderer` turns a failed one into a `std::runtime_error`. `core/shader.cpp` returns a
program's compile or link error as a message, and logs the driver's program log as an error. The graph's failures are in [graph/README.md](core/graph/README.md#errors).

## Configuration

The optimisation registry (`core/settings/render_opt.h`) reads `OPENRAC_RENDER_OPT_OFF`. Single
optimisations have their own switches read through `common/stats.h`'s probes, among them
`OPENRAC_DEPTH_REUSE_OFF` (`core/renderer.cpp`), `OPENRAC_SHADOW_SCISSOR_OFF` and
`OPENRAC_EFFECT_PAIRS_OFF` (`features/effects/`), and `OPENRAC_SHADER_PACKAGE_STRICT`,
`OPENRAC_GPU_DRIVEN_OFF` and the Vulkan backend's other switches
([vulkan/README.md](backends/vulkan/README.md)). The graph's `OPENRAC_RENDER_GRAPH_DUMP` is in
[graph/README.md](core/graph/README.md#configuration). The ambient occlusion's settings
(`core/settings/gtao_settings.h`) come with the frame. All variables:
[docs/port/DEBUGGING.md](../../docs/port/DEBUGGING.md).

## Tests

`renderer_texture` (conversions, layout, pool), `ui_painter` (the 2D
layer's draws), `render_opt` and `render_opt_environment` (the registry's table and
`OPENRAC_RENDER_OPT_OFF`) run anywhere; `renderer_direct` draws into a framebuffer
and checks pixels, through SDL's offscreen driver (Mesa's lavapipe without a
GPU), and reports itself skipped when Vulkan cannot start.

The main groups, beyond those:

- `renderer_math`, `renderer_shader`, `shader_package`: the math, the shader programs and their package.
- `world_fog` (`tests/world/`): the fog line against the rules its header documents.
- `frame_graph`, `frame_context`, `graph_submission`, `graph_breadcrumbs` and the other graph
  tests: listed in [graph/README.md](core/graph/README.md#tests).
- `colour_graph`, `depth_combine`, `shadow_graph`, `temporal_graph`, `frame_record`: the frame's
  phases and the recorder.
- The `vulkan_*` tests and `render_equivalence_*`
  ([port/cmake/Render.cmake](../cmake/Render.cmake)): the Vulkan backend, and the registry's
  optimisations checked on against off.

## Further reading

- [docs/port/RENDERER.md](../../docs/port/RENDERER.md): how Ratchet & Clank draws, and the
  conventions above (section 5).
- [docs/port/RENDER_PERF.md](../../docs/port/RENDER_PERF.md): the optimisation registry, texture
  preparation and shader variants.
- [docs/port/FRAME_RECORDER.md](../../docs/port/FRAME_RECORDER.md): the frame recorder.
