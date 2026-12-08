// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The optimisation registry: one table of every optimisation of what drawing costs, each with a
// name, what it does, whether it is on by default and how far its frames may differ from its
// reference path's, and one place to switch any of them off. docs/port/RENDER_PERF.md is the
// glossary of the counters each one lowers.
//
// An optimisation keeps its reference path (the code as it was before it) for as long as it is
// registered: the draw code asks enabled() and takes the reference path when it is off.
// OPENRAC_RENDER_OPT_OFF=name,name (or all) switches entries off for a run, so that the
// equivalence test (tests/render_equivalence_test.cpp) and the benchmark can render a scene with
// an entry on and off and compare the frames. The twelve older *_OFF switches of
// docs/port/RAC1_GPU_DRIVEN.md stay what they are; no optimisation adds a variable of its own.
//
// A new entry is an enumerator of Opt and a row of the table in render_opt.cpp at the same place.

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openrac::renderer::render_opt {

// The Enhanced graphics setting "Effects detail" (the presets set it): a lossy entry is on only
// at its level or below.
enum class EffectsDetail : std::uint8_t {
    Low,
    Medium,
    High
};

// The optimisations, one per entry of the table, in its order.
enum class Opt : std::uint8_t {
    RegistrySelftest,  // registry-selftest: no drawing; the tests' own entry
    VkDrawClock,       // vk-draw-clock: the Vulkan draw reads the clock only while measured
    VkStateSkip,       // vk-state-skip: Vulkan state and binds recorded only when they change
    StaticBuffersDeviceLocal,   // static-buffers-device-local
    StaticBuffersForceStaging,  // static-buffers-force-staging
    TexturePrepare,             // texture-prepare: a level's textures made at its load
    VkDrawCache,  // vk-draw-cache: Vulkan pipelines and descriptor sets found without allocating
    GpuResidentInstances,  // gpu-resident-instances: static instances kept on the GPU
    ShadowStaticCache,     // shadow-static-cache: static shadow casters kept between frames
    PresentSingleCopy,     // present-single-copy
    VkTightSync,           // vk-tight-sync
    PipelinePrewarm,       // pipeline-prewarm: a run's pipelines made again ahead, on a worker
    PresentTiming,         // present-timing
    // vk-extended-dynamic-state: cull, front face, depth and stencil not in the pipeline's key
    VkExtendedDynamicState,
    MobyPoseInPlace,     // moby-pose-in-place: mobys regrouped per tick, posed in place
    ShadowAtlasDiscard,  // shadow-atlas-discard: the atlas's colour and stencil not kept
    SpirvDiskCache,      // spirv-disk-cache: SPIR-V kept between runs, glslang not run again
    // vk-persistent-descriptors: descriptor sets of long-lived resources kept across frames
    VkPersistentDescriptors,
    VkLastPipeline,            // vk-last-pipeline: a program's last pipeline taken again by its key
    VkSampledImageReuse,       // vk-sampled-image-reuse: reuse image view and sampler lookups
    VkMaterialRecordFastPath,  // vk-material-record-fast-path: cheaper native material indexing
    ShadowDrawCache,  // shadow-draw-cache: static shadow ranges prepared with level geometry
    // shadow-scroll-reuse: retain static texels in the opt-in scrolling experiment
    ShadowScrollReuse,
    MotionBlurFastPath,  // motion-blur-fast-path: exact flood and colour-copy reductions
    FsrMotionBatch,      // fsr-motion-batch: FSR object motion drawn in pose-buffer batches
    MobyGlowSkip,        // moby-glow-skip: the glow pass leaves out primitives with no glow vertex
    GtaoDirectDepth,  // gtao-direct-depth: the colour composite samples the prepass depth, no copy
    VkBufferDirectFill,  // vk-buffer-direct-fill: supplied buffer bytes replace the mirror directly
    FsrPaletteReuse,  // fsr-palette-reuse: retain joint-history storage and skip unchanged uploads
    WaterStepBarriers,  // water-step-barriers: one dependency between adjacent simulation substeps
    // fsr-object-history-reuse: retain nodes for surviving temporal identities
    FsrObjectHistoryReuse,
    FsrFloat16,        // fsr-float16: vendor half-precision history filtering
    ShadowFrameReuse,  // shadow-frame-reuse: atmosphere and early lighting share this frame's maps
    ProbeTranslucentTiles,  // probe-translucent-tiles: depth-independent region masks for blending
    ShadowDryShaders,       // shadow-dry-shaders: omit unused water deformation for dry casters
    MotionBlurUniqueSeeds,  // motion-blur-unique-seeds: skip already-tested flood sources
    MotionBlurSetupReuse,   // motion-blur-setup-reuse: retain unchanged flood uniforms
    ShadowGeometryCull,  // shadow-geometry-cull: reject off-map chunks of single-instance terrain
    EffectQuadShader,    // effect-quad-shader: omit water machinery from ordinary quads
    EffectSetupReuse,    // effect-setup-reuse: bind unchanged material state once per pass
    WaterMeshReuse,      // water-mesh-reuse: retain immutable rest-height and topology lookups
    EffectStripShader,   // effect-strip-shader: plain shader for undeformed surface-zero strips
    ShadowStaticGeometryCull,  // shadow-static-geometry-cull: off-map rigid static ranges
    AgxDirectOutput,  // agx-direct-output: in-place colour transform on storage-capable outputs
    PrepassRigid,     // prepass-rigid: static dry depth/normal shaders without skinning
    EffectStaticControls,    // effect-static-controls: omit unused effect fragment paths
    WaterLocalShader,        // water-local-shader: specialise local-window water sampling
    ProbeSelectionVariants,  // probe-selection-variants: separate shortlist and tile kernels
    EarlyProbeSetup,         // early-probe-setup: prepare receiver atlas coordinates once per grid
    VkDrawUniform,           // vk-draw-uniform: opt-in vertex draw integer as a push constant
    ShaderFloat16,           // shader-float16: audited local mixed-precision arithmetic
    CameraVisibilityReuse,   // camera-visibility-reuse: depth and colour share GPU visibility
    ShadowDepthOnly,  // shadow-depth-only: the shadow maps hold depth alone, no colour or stencil
    FsrReactiveR8,    // fsr-reactive-r8: the upscaler's reactive mask is one R8 channel
    MsaaPassResolve,  // msaa-pass-resolve: a multisampled colour resolved by its own pass
    // motion-blur-adaptive-samples: two blur samples a pixel of trail, not always the most
    MotionBlurAdaptiveSamples,
    AttachmentUntouched,  // attachment-untouched: an attachment a pass leaves alone not loaded
    PassRenderArea,       // pass-render-area: a pass loads and stores only the rectangle it touched
    OverwriteDiscard,     // overwrite-discard: a target a full-screen pass overwrites is not loaded
    ProbeFastBlended,     // probe-fast-blended: cheaper probe light on blended passes
    // vk-pipeline-library: a new Vulkan pipeline linked from parts made ahead, the full one later
    VkPipelineLibrary,
    GlStateWarmup,  // gl-state-warmup: OpenGL's drawn states drawn once more at a level's load
    // opaque-depth-gequal: opaque colour over the prepass depth tests GEQUAL, not EQUAL
    OpaqueDepthGequal,
    // vertex-position-stream: positions in a tight vertex buffer of their own
    VertexPositionStream,
    ShadowFarAlternate,  // shadow-far-alternate: the far sun cascades drawn every other frame
    // motion-blur-half-flood: the blur's jump flood runs on a half-resolution seed grid (lossy)
    MotionBlurHalfFlood,
    // vk-program-keep: a deleted program's shader modules and pipelines wait for its next link
    VkProgramKeep,
    // water-mesh-coarse: Enhanced water subdivided to one unit, not half a unit (lossy, Medium)
    WaterMeshCoarse,
    // water-strip-cull: an Enhanced water strip outside the view, waves included, is not drawn
    WaterStripCull,
    // early-lighting-quarter: 4x4 cells for Normal Early Lit cache quality
    EarlyLightingQuarter,
    // blended-early-light: static blended passes reuse the opaque passes' early light (lossy, Low)
    BlendedEarlyLight,
    // shadow-far-quarter: one far sun cascade a frame, 2 and 3 every fourth frame (lossy, Low)
    ShadowFarQuarter,
    // probe-selection-direct-depth: sample the depth-only prepass directly
    ProbeSelectionDirectDepth,
    BlurOnlySkipInputs,  // blur-only-skip-inputs: omit reconstruction inputs with no consumer
    // vk-pass-tape: a deferred pass's commands go into the frame's buffer, not a secondary
    VkPassTape,
    VkDrawCheckReuse,  // vk-draw-check-reuse: a draw like the last one skips the attachment check
    GlStateSkip,       // gl-state-skip: OpenGL state and binds called only when they differ from current
};

// The number of entries: GlStateSkip is the last enumerator of Opt.
inline constexpr std::size_t kOptCount = static_cast<std::size_t>(Opt::GlStateSkip) + 1;

// The number of entries: VkDrawCheckReuse is the last enumerator of Opt.
inline constexpr std::size_t kOptCount = static_cast<std::size_t>(Opt::VkDrawCheckReuse) + 1;

// How far the frames an optimisation draws may differ from its reference path's. The default,
// zero, is byte-identical frames; anything else is a tolerance the maintainers accepted, named in
// the entry's package report.
struct Tolerance {
    double max_differing_fraction = 0.0;  // Of the frame's pixels, the share that may differ.
    int max_channel_delta = 0;            // How far one channel of a differing pixel may be off.

    // True for byte-identical frames: no pixel may differ.
    [[nodiscard]] bool exact() const {
        return max_differing_fraction == 0.0 && max_channel_delta == 0;
    }

    bool operator==(const Tolerance&) const = default;
};

// One optimisation and what a person needs to know to compare it against its reference path.
struct Entry {
    Opt opt;                       // Its enumerator, which is also its place in the table.
    std::string_view name;         // Its name in OPENRAC_RENDER_OPT_OFF, lower case with hyphens.
    std::string_view description;  // What it makes cheaper, in one line.
    bool default_on;               // Whether it is on when nothing switches it off.
    Tolerance tolerance;           // How far its frames may differ from the reference path's.
    // The highest effects detail it is on at (lossy entries); High: at every detail.
    EffectsDetail highest = EffectsDetail::High;
};

// What OPENRAC_RENDER_OPT_OFF's text names: the entries to switch off, whether it said all, and
// the names the table does not hold.
struct OffList {
    std::vector<Opt> off;              // The entries it names, in its order, each once.
    bool all = false;                  // It held the word all: every entry is off.
    std::vector<std::string> unknown;  // The names that are no entry's, in its order.
};

// Returns every entry, in the table's order, for listing them and checking the table.
[[nodiscard]] std::span<const Entry> entries();

// Returns the table's row of `opt`.
[[nodiscard]] const Entry& entry(Opt opt);

// Returns the entry named `name` (exactly, as entries() spells it), or null when there is none.
[[nodiscard]] const Entry* find(std::string_view name);

// Returns what `text` names: entry names and the word all, separated by commas, with spaces
// around each ignored and empty items skipped. A name the table does not hold goes into
// `unknown`. Reads nothing else; the reading behind OPENRAC_RENDER_OPT_OFF.
[[nodiscard]] OffList parse_off_list(std::string_view text);

// Returns whether `opt` is on: its default, unless OPENRAC_RENDER_OPT_OFF or set() switched it
// off, and for a lossy entry only at its effects detail or below unless set() switched it on. The
// variable is read at the first call of this or set(), and an unknown name in it is logged once as
// a warning and ignored.
//
// Hot path: after the first call, one test of an initialised static and one relaxed atomic load
// of an array element, so the draw path may ask it per draw. Any thread may call it.
[[nodiscard]] bool enabled(Opt opt);

// Switches `opt` on or off for the rest of the run, over its default and the variable. For the
// tests and the benchmark, which call it between frames on the thread that draws.
void set(Opt opt, bool on);

// Sets the effects detail the lossy entries follow (each frame, from the settings); High at start.
void set_effects_detail(EffectsDetail detail);
// Returns the effects detail set last.
[[nodiscard]] EffectsDetail effects_detail();

// Puts every entry back to its default with OPENRAC_RENDER_OPT_OFF applied, as the run began.
// For the tests and the benchmark, between frames.
void reset();

}  // namespace openrac::renderer::render_opt
