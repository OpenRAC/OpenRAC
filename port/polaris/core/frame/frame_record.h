// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The native frame recorder's data (docs/port/FRAME_RECORDER.md): the ordered commands a game's
// host C appends through openrac/frame.h, the records they carry, and where each command goes in
// the game's display list (anchors matched against the list's tag addresses: section 4). CPU only:
// the 2D renderer draws it (polaris/features/direct).
//
// Only the game's thread records and matches (the window's tick capture runs on it); a matched
// recording is copied into the tick the window keeps, so render jobs read their own copy.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/result.h"
#include "polaris/assets/textures/image_upload.h"
#include "polaris/core/frame/ui_records.h"
#include "polaris/core/math.h"
#include "polaris/features/direct/draw_state.h"
#include "polaris/features/effects/effect_state.h"

namespace openrac::renderer {

// What a recorded command does; each one's fields are named on its line.
enum class FrameOp : std::uint8_t {
    World,       // the world (sky, terrain, ties, shrubs) is drawn here; `index` the layers
    WorldMobys,  // the world's moby pass starts here
    Mobys,       // a moby list with its own camera: `value` = count << 32 | list address
    UiQuad,      // ui_quads[index], with the state they carry
    UiItem,      // ui_items[index]
    Fill,        // a flat rectangle: rect (or whole), rgba, blend
    Clear,       // colour and/or depth of the target: rgba, clear
    Picture,     // picture `index` (a port id; kImagePicture: images[value]) over rect, rgba, blend
    Snapshot,    // the frame drawn so far kept as picture `index`
    TargetBegin,  // draws go into panel `index` (a port id >= kRecordedTargets), width x height
    TargetEnd,    // back to the screen
    Scissor,      // what follows is cut to rect (or the whole target)
    WorldShrubs,  // the world's shrub pass starts here: effect strips before it come first
    // Strips follow attachment `index`'s parent (0 ends it); value bit 0: position only.
    EffectParent,
    WaterSurface,  // effect strips after it draw the game's water surface `index` (0 ends it)
    WaterMotion,   // water_motions[index]: how the textures of the water strips after it move
    HudSide,       // what follows goes out to the HUD's side `index` (0 ends it); value bit 0
                   // stretches what crosses the middle, bit 1 parts it at value >> 2 instead
    Wide,          // `index` 1: what follows covers the whole target, as a fade does; 0 ends it
    Unclipped,     // `index` 1: what follows is not cut at the picture's sides; 0 ends it
    PictureBand,   // `index` 1: a full-width scissor stays the picture's with "HUD: Edges"; 0 ends
    LastFrame,     // the frame the window last drew with its world in, over the whole target
    ViewBegin,     // the world that follows is split-screen view `index`'s, into rect
    ViewEnd,       // the open view ends (FrameRecording::views has its camera)
    ScreenEffect,  // screen_effects[index], a native post pass over the target as drawn so far
    Strip,         // strips[index]: a world effect strip with its native material
    Upload,        // uploads[index]: an image the 2D layer's quads after it sample by its place
};

// A screen effect (openrac_frame_screen_effect, docs/port/SCREEN_EFFECTS.md): the game's values;
// polaris/features/effects/screen_effect.h draws it.
enum class ScreenEffectKind : std::uint8_t {
    None,    // no effect
    Glow,    // the pixels whose alpha passes the threshold, tinted, blurred and added back
    Soften,  // the frame blurred and mixed back over itself
};

// One screen effect's values as the game gave them.
struct ScreenEffect {
    ScreenEffectKind kind = ScreenEffectKind::None;  // Which effect.
    std::uint32_t tint = 0x80808080u;                // 0xAABBGGRR, 0x80 = 1.0
    std::uint32_t threshold = 0;    // Glow: alpha (0x80 = 1.0) a pixel must be above
    std::uint32_t strength = 0x80;  // how much of the blurred copy goes back, 0x80 = all
    std::uint8_t blur = 0;          // extra blur passes at the largest size (0 to 2)
    std::uint32_t depth = 0;  // Soften: the game's depth the blur starts behind; 0: the whole frame
    // With a depth: the game's near and far planes, in world units.
    float near_plane = 0.0f, far_plane = 0.0f;

    // Weighed by distance: the target's depth is read.
    [[nodiscard]] bool reads_depth() const {
        return kind == ScreenEffectKind::Soften && depth != 0;
    }

    bool operator==(const ScreenEffect&) const = default;
};

// A world effect strip as the game's host C gave it (openrac_frame_strip): `count` vertices from
// strip_vertices[first], drawn as a triangle strip with `state` and, unless untextured,
// images[image].
struct StripVertex {
    float x, y, z;       // Position in world space.
    float s, t;          // Texture coordinates.
    std::uint32_t rgba;  // 0xAABBGGRR, 0x80 = 1.0
};

// One world effect strip's record (openrac_frame_strip).
struct StripRecord {
    std::uint32_t first = 0, count = 0;  // Its vertices in strip_vertices.
    EffectState state{};                 // Its native material.
    std::uint32_t image = 0;             // index in FrameRecording::images
    bool untextured = false;             // No texture is sampled.
    bool liquid = false;        // drawn with the world's liquids, before the shrubs and the mobys
    bool chain_depth = false;   // state.depth_write holds only where the place in the list is early
    bool second_layer = false;  // the second of two layers over the same vertices
    bool frame_copy = false;    // samples the picture drawn so far, no image
    bool game_cut = false;      // cut with `cut`, as the game cuts it
    bool tested = false;        // its pixels take the material's alpha test
    std::array<float, 16> cut{};   // the matrix the game cuts with, by columns
    bool fogged = false;           // Whether `fog` applies.
    std::array<float, 4> fog{};    // slope per unit of view depth, offset, lower and upper bound
    bool fog_inverse = false;      // `fog` is an offset and a slope over the view depth
    std::uint32_t fog_colour = 0;  // The fog colour.
};

// How a water surface's textures move (openrac_frame_water_motion): the wave's size and phase, and
// the UV offsets of its two texture layers.
struct WaterMotion {
    float amplitude = 0.0f;          // The wave's size, in texture units.
    std::uint32_t phase = 0;         // The game's wave counter.
    std::array<float, 4> offsets{};  // S and T of the first layer, then of the second.

    bool operator==(const WaterMotion&) const = default;
};

// Returns the command's contract name for recorder diagnostics, or "Unknown" for an invalid value.
const char* frame_op_name(FrameOp op);

// FrameCommand::clear bits.
inline constexpr std::uint8_t kClearColour = 1, kClearDepth = 2;

// A Picture command whose picture is the recording's images[value] (openrac_frame_picture_image).
inline constexpr std::uint32_t kImagePicture = 0xFFFFFFFFu;
// The snapshot a zoom of the frame is drawn from (openrac_frame_zoom).
inline constexpr std::uint32_t kZoomPicture = 0xFFFFFFFEu;

// A command outside every local-player view; otherwise `view` indexes this recording's views.
inline constexpr std::uint32_t kNoFrameView = UINT32_MAX;

// One recorded command: what it does and the values that op reads.
struct FrameCommand {
    FrameOp op = FrameOp::World;  // What the command does.
    // The game's display-list write pointer when the command was recorded (openrac_frame_anchor),
    // 0 for none: where it goes among what the list still draws.
    std::uint32_t anchor = 0;
    std::uint32_t index = 0;  // The op's index (see FrameOp).
    std::uint64_t value = 0;  // The op's value (see FrameOp).
    // TargetBegin: the place in the game's texture memory the panel is sampled at, 0 for none.
    std::uint32_t block = 0;
    // Capture-time owner, independent of whether the ViewBegin anchor reaches the submitted list.
    std::uint32_t view = kNoFrameView;
    // Set only after submission validation schedules this effect on its owner's framebuffer.
    bool view_effect_prepared = false;
    // Fill, Picture, Scissor: x0, y0, x1, y1 in the game's 2D screen pixels; `whole` for the whole
    // target (rect not read). `wide`: on a target wider than the picture, the whole target rather
    // than the picture's middle.
    std::array<float, 4> rect{};
    std::array<float, 4> part{0.0f, 0.0f, 1.0f, 1.0f};    // Picture: the part of it drawn, 0 to 1.
    bool whole = true;                                    // The whole target; rect not read.
    bool wide = false;                                    // The whole of a wide target.
    std::uint32_t rgba = 0x80808080u;                     // 0xAABBGGRR, 0x80 = 1.0
    BlendMode blend = BlendMode::Opaque;                  // How it blends with the target.
    std::uint8_t clear = 0;                               // kClear*
    std::uint16_t width = 0, height = 0;                  // TargetBegin
    float screen_width = 512.0f, screen_height = 448.0f;  // the game's 2D screen for rect
    // Fill: a depth of its own (openrac_frame_fill_depth). `depth_bits` 0 is the plain fill, which
    // neither tests nor writes depth; else `depth_value`, out of a `depth_bits`-bit buffer, is
    // compared by `depth` and stored when `depth_write`. `writes`: the colour channels written.
    DepthTest depth{};
    bool depth_write = false;            // Fill: store its depth.
    std::uint8_t depth_bits = 0;         // Fill: the depth buffer's bits; 0 for none.
    std::uint32_t depth_value = 0;       // Fill: its depth.
    std::uint8_t writes = kWriteColour;  // kWrite* bits

    bool operator==(const FrameCommand&) const = default;
};

// A flat rectangle with a depth of its own (openrac_frame_fill_depth), in native values: `rect`
// x0, y0, x1, y1 of the game's 2D screen (null: the whole target), `wide` as FrameCommand's;
// `depth` out of a `depth_bits`-bit buffer (16, 24 or 32, bigger nearer), compared by `compare`
// and stored when `write_depth`; `writes` the colour channels (kWrite* bits). Empty for another
// bit count, a depth the buffer cannot hold, another comparison than Always, GreaterEqual or
// Greater, or channels outside kWriteColour: the caller draws its own way.
std::optional<FrameCommand> depth_fill_command(
    const float* rect,
    std::uint32_t rgba,
    BlendMode blend,
    bool wide,
    std::uint32_t depth,
    int depth_bits,
    DepthCompare compare,
    bool write_depth,
    std::uint8_t writes
);
// The number of local-player pictures the split-screen compositor retains.
inline constexpr std::uint32_t kFrameViews = 4;

// The camera a split-screen view was drawn with (the game's, read at its first World): the eye,
// its axes (forward, left, up, unit) and the tangents of half its fields of view.
struct FrameViewCamera {
    Vec3 position{};              // The eye.
    Vec3 forward{1, 0, 0};        // Unit forward axis.
    Vec3 left{0, 1, 0};           // Unit left axis.
    Vec3 up{0, 0, 1};             // Unit up axis.
    float tan_half_fov_x = 0.0f;  // Tangent of half the horizontal field.
    float tan_half_fov_y = 0.0f;  // Tangent of half the vertical field.

    bool operator==(const FrameViewCamera&) const = default;
};

// A split-screen view of a recording (openrac_frame_view_begin / _end).
struct FrameView {
    // The view's id.
    std::uint32_t view = 0;
    // x0, y0, x1, y1 in the game's 2D screen pixels (screen_width x screen_height).
    std::array<float, 4> rect{};
    // The game's 2D screen size the rect is in.
    float screen_width = 512.0f, screen_height = 448.0f;
    FrameViewCamera camera;   // The camera the view was drawn with.
    bool has_camera = false;  // True once `camera` is set.
    // The layers drawn in this view (OPENRAC_DRAW_*, one bit a Bucket): its World calls' and those
    // the game said it drew while the view was open (openrac_game_draw), separate from other
    // players' layer masks.
    std::uint32_t layers = 0;
    // Layout setup without a World call must not replace a full-screen frame with cached views.
    bool has_world = false;
    // Submitted screen-effect payload indices, in order, applied before this picture is composited.
    std::vector<std::uint32_t> screen_effects;

    // Returns whether the view id, screen and rectangle can be placed in a render target.
    [[nodiscard]] bool valid() const;

    // Returns the rectangle as fractions of the screen; requires valid().
    [[nodiscard]] std::array<float, 4> relative_rect() const;

    // Returns whether both views can belong to one retained layout: equal ids keep their rectangle,
    // and different ids occupy disjoint rectangles, independent of the screen's pixel dimensions.
    [[nodiscard]] bool compatible_with(const FrameView& other) const;

    bool operator==(const FrameView&) const = default;
};

struct FrameSplice;

// Conditions required to execute isolated native view effects without reordering other colour work.
struct FrameViewContext {
    bool has_camera = false;        // A usable world camera is available for the view pass.
    bool composite_colour = false;  // Composite bloom/grading would precede global effects.
};

// One recording: the commands of one pass of the game's frame code, in call order, and their
// records.
struct FrameRecording {
    std::uint64_t serial = 0;  // 0: never closed
    // A producer-announced build identity, independent of coincident tag addresses; 0: legacy mode.
    std::uint32_t list_root = 0;
    // The build's generation, counted by the recorder; 0: legacy mode.
    std::uint64_t list_generation = 0;
    std::vector<FrameCommand> commands;        // The commands, in call order.
    std::vector<UiQuad> ui_quads;              // The UiQuad commands' records.
    std::vector<UiItem> ui_items;              // The UiItem commands' records.
    std::vector<ImageUpload> uploads;          // The Upload commands' images.
    std::vector<UiImage> images;               // Pictures and strip images.
    std::vector<StripRecord> strips;           // The Strip commands' records.
    std::vector<StripVertex> strip_vertices;   // The strips' vertices.
    std::vector<WaterMotion> water_motions;    // The WaterMotion commands' records.
    std::vector<ScreenEffect> screen_effects;  // The ScreenEffect commands' records.
    // The split-screen views drawn in it, in the order they ended; none for a full-screen frame.
    std::vector<FrameView> views;
    // A submission contract failure is reported by the render worker before drawing any of the
    // frame.
    std::string view_error;

    // True when the recording has no commands.
    [[nodiscard]] bool empty() const { return commands.empty(); }

    // True when any command has an anchor.
    [[nodiscard]] bool anchored() const;
    // Empties the recording and its build identity.
    void clear();
    // Rebuilds drawable views from submitted World commands and schedules their terminal post
    // effects. Failure leaves commands/views unchanged: orphan effects or interleaved drawing need
    // richer scoping.
    [[nodiscard]] Result<void> resolve_views(std::span<const FrameSplice> submitted);
    // Rejects unproved render contexts for scheduled view effects; unscoped/panel effects are
    // unchanged.
    [[nodiscard]] Result<void> validate_view_effect_context(FrameViewContext context) const;
};

// Where a command of a recording goes: before byte `offset` of the window's 2D stream.
struct FrameSplice {
    std::size_t offset = 0;     // Byte offset in the 2D stream.
    std::uint32_t command = 0;  // Index of the command in the recording.

    bool operator==(const FrameSplice&) const = default;
};

// Records the frame commands the game's code sends, and keeps the last kKept closed recordings for
// the display lists that draw with them.
class FrameRecorder {
public:
    // The recording being made, and the anchor its next commands take.
    FrameRecording& open() {
        ++m_capture_revision;
        return m_open;
    }

    // Sets the anchor the next commands take.
    void set_anchor(std::uint32_t anchor) { m_anchor = anchor; }

    // The anchor the next commands take.
    [[nodiscard]] std::uint32_t anchor() const { return m_anchor; }

    // The game's 2D screen the next commands' coordinates are in (openrac_frame_screen); kept
    // across recordings.
    void set_screen(float width, float height);

    // The game's 2D screen size the next commands' coordinates are in.
    [[nodiscard]] std::array<float, 2> screen() const { return m_screen; }

    // Split screen: view `view` starts (ending an open one); the open view's camera (the first
    // given is kept: the one its world was drawn with); layers the game draws in the open view (its
    // sky, ties, shrubs and mobys, which need no World call of their own); the open view ends.
    void view_begin(std::uint32_t view, const std::array<float, 4>& rect);
    void view_camera(const FrameViewCamera& camera);
    void view_layers(std::uint32_t layers);
    void view_end();

    // True while a split-screen view is open.
    [[nodiscard]] bool view_open() const { return m_view_open; }

    // Appends `command` with the current anchor; returns its index.
    std::uint32_t push(FrameCommand command);

    // Starts a fresh build at `root`, retiring commands from its previous use even if this build
    // records nothing. Other buffers remain eligible for late/resent submission. The game calls
    // this only at its actual list reset/swap, before recording any commands of the new build.
    void begin_list(std::uint32_t root);

    // Appends an effect and its command to the same recording, including at the command limit.
    void push_screen_effect(const ScreenEffect& effect);

    // Keeps the open recording when nonempty and forgets the anchor. In producer-owned mode this
    // snapshots the current build without losing earlier commands when capture splits the build;
    // otherwise it starts another legacy recording. Empty owned builds still retire old ownership.
    void close();

    // Snapshots an owned build for CPU decode. Legacy commands can be previewed in place and
    // close once at commit. An unfinished view needs its final commands before it can be decoded.
    bool prepare_capture();

    // Counts the changes made to the recorder's recordings.
    [[nodiscard]] std::uint64_t capture_revision() const { return m_capture_revision; }

    // What a capture found: the recordings a list draws with.
    struct Capture {
        const FrameRecording* matched;  // The recording the list matched, or null.
        const FrameRecording* latest;   // The open preview, or the one closed last.
        const FrameRecording* pending;  // Open legacy recording in a read-only preview.
        std::uint64_t serial;           // The serial the capture shows.
        bool standalone;                // Nothing matched; the last has no anchors.
    };

    // Finds the recordings a display list built at `root` with `tags` draws with. With `preview`,
    // an open legacy recording may be used in place.
    [[nodiscard]] Capture capture(
        std::uint32_t root, std::span<const std::uint32_t> tags, bool preview = false
    ) const;

    // The kept recording a display list draws with: the most recent one (non-empty) any of whose
    // anchors is one of `tags` (the list's DMA tag addresses, in walk order). Null for none.
    [[nodiscard]] const FrameRecording* match(std::span<const std::uint32_t> tags) const;

    // Matches the build that owns `root`, then requires anchor membership as before. Once the
    // producer announces list builds, numerical tag coincidence alone cannot choose a recording.
    // Legacy producers that announce none retain the tag-only matching behavior.
    [[nodiscard]] const FrameRecording* match(
        std::uint32_t root, std::span<const std::uint32_t> tags
    ) const;

    // The recording closed last (latest_serial()), anchored or not and whichever a list matches, or
    // null. Its views are the split-screen views the game drew last: a game that sends each
    // player's view in a display list of its own closes one view a capture, while the list that
    // capture walks is the one sent before, built with an older recording.
    [[nodiscard]] const FrameRecording* latest() const;

    // The serial of the recording closed last (0 before any).
    [[nodiscard]] std::uint64_t latest_serial() const { return m_serial; }

    // Forgets every recording and the recorder's state, except the build generation counter.
    void reset();

    // How many closed recordings are kept.
    static constexpr std::size_t kKept = 4;
    // The most commands one recording holds before it starts over.
    static constexpr std::size_t kMostCommands = 1u << 20;

private:
    // Matches as the public match(), and tries `pending` (an open recording) first.
    const FrameRecording* match(
        std::uint32_t root, std::span<const std::uint32_t> tags, const FrameRecording* pending
    ) const;
    FrameRecording m_open;                       // The recording being made.
    std::array<FrameRecording, kKept> m_kept{};  // The closed recordings, by slot.
    std::uint64_t m_serial = 0;                  // The serial of the last closed.
    std::uint32_t m_anchor = 0;                  // The anchor the next commands take.
    // Build generations are monotonic for this recorder; reset clears ownership but not this clock.
    std::uint64_t m_list_generation = 0;
    // Counts changes; see capture_revision().
    std::uint64_t m_capture_revision = 0;
    // True after a producer opts into list ownership; legacy matching cannot reappear on empty
    // builds.
    bool m_owns_lists = false;
    // Only a push changes a build's captured payload; empty ticks must not evict a valid resend.
    bool m_open_dirty = false;
    std::array<float, 2> m_screen{512.0f, 448.0f};  // The game's 2D screen size.
    bool m_view_open = false;                       // True while a view is open.
};

// For each command of `recording`, the index of the tag of `tags` it goes before, or kDropped. A
// command goes before the first tag, from the one the command before it went to, whose address is
// its anchor. One whose anchor is not found there is dropped: the list never reached the place it
// was recorded at (a list the game sent again, cut short). One with no anchor goes where the command before it went, including kDropped (the
// list's start for the first). Non-decreasing, kDropped aside.
inline constexpr std::size_t kDropped = static_cast<std::size_t>(-1);
// Places `recording`'s commands among `tags`, as the comment above kDropped says.
std::vector<std::size_t> place_commands(
    const FrameRecording& recording, std::span<const std::uint32_t> tags
);

}  // namespace openrac::renderer
