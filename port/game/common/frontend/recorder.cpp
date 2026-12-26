// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The frame recorder's game-thread side (openrac/frame.h, docs/port/FRAME_RECORDER.md): each
// openrac_frame_* call appends a command to the open recording (State::recorder), with the records
// it carries; capture_2d_path (frame.cpp) closes it each tick and finds the recording the display
// list it walks was built with. Only the game's thread calls these, as the rest of the window's
// game-facing state (state.h).

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "frontend.h"
#include "game/common/frontend/effect_material.h"
#include "game/common/frontend/list_stream.h"
#include "game/common/frontend/state.h"
#include "openrac/game_copy.h"
#include "openrac/game_host.h"
#include "polaris/assets/textures/texture.h"
#include "polaris/assets/textures/texture_pool.h"

namespace openrac::frontend::recorder {
namespace {

// Decodes a game image for the recording; set by the window (set_image_resolver), read on the
// game's thread.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): set_image_resolver and the recorder's free functions carry no state pointer (11.4)
ImageResolver g_resolver;

// Returns the blend the low byte of `blend` names, or Mix for a value past the last blend.
renderer::BlendMode blend_mode(int blend) {
    const int mode = blend & 0xFF;

    // A value the renderer has no blend for draws as Mix.
    return mode >= 0 && mode <= static_cast<int>(renderer::BlendMode::Multiply)
               ? static_cast<renderer::BlendMode>(mode)
               : renderer::BlendMode::Mix;
}

// Gives the command `rect` (x0, y0, x1, y1), or the whole screen when `rect` is null.
void set_rect(renderer::FrameCommand& c, const float* rect) {
    c.whole = rect == nullptr;

    // A rectangle is copied; none leaves the command whole.
    if (rect != nullptr) {
        std::copy(rect, rect + 4, c.rect.begin());
    }
}

// The image `found` in the open recording's images, added once by its hash.
std::uint32_t keep_image(const renderer::UiImage& found) {
    auto& images = g->recorder.open().images;

    // An image already kept is found by its hash and pixels, and its index reused.
    for (std::size_t i = 0; i < images.size(); ++i) {
        // This image is the one kept at `i`.
        if (images[i].hash == found.hash && images[i].image == found.image) {
            return static_cast<std::uint32_t>(i);
        }
    }

    images.push_back(found);

    return static_cast<std::uint32_t>(images.size() - 1);
}

// Returns true when the window draws what is recorded: there is one, and the lists are not being
// written for the PS2 model (list_stream.h), which needs the game's own packets in them.
bool native() {
    return g != nullptr && !list_stream::armed();
}

// The strip record of `d`, drawn with `state`: its flags, fog and fog colour. Its image and its
// place in the recording's vertices are the caller's to set.
renderer::StripRecord strip_record(
    const openrac_frame_strip_desc& d, const renderer::EffectState& state
) {
    renderer::StripRecord out;

    out.state = state;
    out.untextured = (d.material.flags & OPENRAC_MATERIAL_UNTEXTURED) != 0;
    out.liquid = (d.flags & OPENRAC_STRIP_LIQUID) != 0;
    out.fogged = (d.flags & OPENRAC_STRIP_FOG) != 0;
    out.fog_inverse = (d.flags & OPENRAC_STRIP_FOG_INVERSE) != 0;
    out.tested = (d.flags & OPENRAC_STRIP_ALPHA_TEST) != 0;
    out.chain_depth = (d.flags & OPENRAC_STRIP_CHAIN_DEPTH) != 0;
    out.second_layer = (d.flags & OPENRAC_STRIP_SECOND_LAYER) != 0;
    out.frame_copy = (d.flags & OPENRAC_STRIP_FRAME_COPY) != 0;
    out.game_cut = (d.flags & OPENRAC_STRIP_GAME_CUT) != 0;
    std::ranges::copy(d.cut, out.cut.begin());
    std::copy(d.fog, d.fog + 4, out.fog.begin());
    // The fog colour is its low three bytes, red, green, blue.
    out.fog_colour = d.fog_colour & 0xFFFFFFu;

    return out;
}

// Appends `d`'s vertices to `vertices`.
void add_strip_vertices(
    const openrac_frame_strip_desc& d, std::vector<renderer::StripVertex>& vertices
) {
    // Each vertex: its position's three floats, its texture's two, and its colour.
    for (std::uint32_t k = 0; k < d.count; ++k) {
        const std::size_t n = k;

        vertices.push_back(
            {d.position[3 * n],
             d.position[3 * n + 1],
             d.position[3 * n + 2],
             d.st[2 * n],
             d.st[2 * n + 1],
             d.rgba[k]}
        );
    }
}

// The depth test the contract's `depth_test` names, or none for a value it does not name.
std::optional<renderer::DepthCompare> depth_compare(int depth_test) {
    // Only the tests the contract names; another value is refused, never guessed.
    switch (depth_test) {
        case OPENRAC_DEPTH_ALWAYS:  // the default, Always
            return renderer::DepthCompare::Always;
        case OPENRAC_DEPTH_GEQUAL:  // nearer or level with the buffer
            return renderer::DepthCompare::GreaterEqual;
        case OPENRAC_DEPTH_GREATER:  // nearer than the buffer
            return renderer::DepthCompare::Greater;
        // Any other value is not a test the contract names.
        default:
            return std::nullopt;
    }
}

}  // namespace

void set_image_resolver(ImageResolver resolver) {
    g_resolver = std::move(resolver);
}

renderer::UiImage effect_image(
    std::span<const std::uint8_t> ram, const openrac_game_ui_image& image
) {
    // Without the window's cache there is nothing to decode with: no image.
    if (!g_resolver) {
        return {};
    }

    return g_resolver(ram, image, renderer::interface_run::Category::Effects);
}

void begin() {
    // With no window open there is no recording to add to.
    if (g) {
        g->recorder.close();
    }
}

void end() {
    // With no window open there is no recording to add to.
    if (g) {
        g->recorder.close();
    }
}

void list_begin(gaddr root) {
    // Only an actual producer reset retires a buffer; empty window ticks must not do so.
    if (g && openrac_game_unseen == 0) {
        g->recorder.begin_list(root);
    }
}

void anchor(gaddr list_cursor) {
    // With no window open, or nobody to see it, there is no recording to add to.
    if (g && openrac_game_unseen == 0) {
        g->recorder.set_anchor(list_cursor);
    }
}

void world(unsigned layers) {
    // With no window open, or nobody to see it, there is no recording to add to.
    if (g && openrac_game_unseen == 0) {
        renderer::FrameCommand c;

        c.op = renderer::FrameOp::World;
        c.index = layers;
        g->recorder.push(c);
    }
}

void world_mobys() {
    // With no window open, or nobody to see it, there is no recording to add to.
    if (g && openrac_game_unseen == 0) {
        renderer::FrameCommand c;

        c.op = renderer::FrameOp::WorldMobys;
        g->recorder.push(c);
    }
}

bool mobys(std::span<const std::uint8_t> ram, gaddr list, int count) {
    // No window, or a count the command's 16 bits cannot hold.
    if (!g || count <= 0 || count > 0xFFFF) {
        return false;
    }

    // Nobody sees the picture: the game's draw is taken and dropped.
    if (openrac_game_unseen != 0) {
        return true;
    }

    mobys_drawn(ram, list, count);
    renderer::FrameCommand c;

    c.op = renderer::FrameOp::Mobys;
    // The count in bits 32-47, the list's address in the low 32.
    c.value = (static_cast<std::uint64_t>(count) & 0xFFFFu) << 32 | list;
    g->recorder.push(c);

    return true;
}

bool ui_item(std::span<const std::uint8_t> ram, const openrac_game_ui_item& item) {
    // The game sends its own packets instead, or no window is open.
    if (!native()) {
        return false;
    }

    // Nobody sees the picture: the game's draw is taken and dropped.
    if (openrac_game_unseen != 0) {
        return true;
    }

    renderer::UiItem out;

    std::memcpy(out.x, item.x, sizeof(out.x));
    std::memcpy(out.y, item.y, sizeof(out.y));
    std::memcpy(out.u, item.u, sizeof(out.u));
    std::memcpy(out.v, item.v, sizeof(out.v));
    std::memcpy(out.rgba, item.rgba, sizeof(out.rgba));
    std::memcpy(out.clip, item.clip, sizeof(out.clip));
    // An item that names no screen is on the console's 512 by 448 (assumed).
    out.screen_width = item.screen_width > 0.0f ? item.screen_width : 512.0f;
    out.screen_height = item.screen_height > 0.0f ? item.screen_height : 448.0f;
    out.flags = item.flags;
    out.side = item.side;
    // A place means something only for an item placed beside the picture.
    out.place = item.side != 0.0f || item.down != 0.0f ? item.place : 0u;
    std::memcpy(out.view, item.view, sizeof(out.view));
    out.down = item.down;
    out.line = item.line;

    // A host glyph page is already decoded. Keep it alive with its frame like any game page.
    if ((item.flags & OPENRAC_UI_GLYPH) && !item.image.bits) {
        const auto page = g->pictures.find(item.image.pixels);

        // The picture may be absent while a window is being recreated.
        if (page == g->pictures.end() || !page->second.image) {
            return false;
        }

        out.image = keep_image(page->second);
        // The page has colour and coverage already, so sample it as a tinted sprite.
        out.flags &= ~OPENRAC_UI_GLYPH;
    } else if ((item.flags & OPENRAC_UI_FLAT) == 0) {
        // No resolver: the item is left to the game's own packets.
        if (!g_resolver) {
            return false;
        }

        const renderer::UiImage found =
            g_resolver(ram, item.image, renderer::interface_run::Category::Interface);

        // An image that cannot be decoded leaves the item to the game.
        if (!found.image) {
            return false;
        }

        out.image = keep_image(found);
    }

    auto& items = g->recorder.open().ui_items;

    items.push_back(out);
    renderer::FrameCommand c;

    c.op = renderer::FrameOp::UiItem;
    c.index = static_cast<std::uint32_t>(items.size() - 1);
    g->recorder.push(c);

    return true;
}

bool ui_quad(const openrac_game_ui_rect& quad) {
    // The game sends its own packets instead, or no window is open.
    if (!native()) {
        return false;
    }

    // Nobody sees the picture: the game's draw is taken and dropped.
    if (openrac_game_unseen != 0) {
        return true;
    }

    auto& quads = g->recorder.open().ui_quads;

    quads.push_back(ui_quad_record(quad));
    renderer::FrameCommand c;

    c.op = renderer::FrameOp::UiQuad;
    c.index = static_cast<std::uint32_t>(quads.size() - 1);
    g->recorder.push(c);

    return true;
}

namespace {

// Records `bytes` of the game's memory at `address` as the image `image` describes.
void upload(renderer::ImageUpload image, std::span<const std::uint8_t> bytes) {
    image.data.assign(bytes.begin(), bytes.end());

    auto& uploads = g->recorder.open().uploads;
    renderer::FrameCommand c;

    uploads.push_back(std::move(image));
    c.op = renderer::FrameOp::Upload;
    c.index = static_cast<std::uint32_t>(uploads.size() - 1);
    g->recorder.push(c);
}

}  // namespace

bool texture(std::span<const std::uint8_t> ram, const openrac_frame_texture_desc& d) {
    constexpr std::uint32_t kPaletteSide = 16;  // A palette is 16 x 16 colours.
    constexpr std::size_t kPaletteBytes = std::size_t{kPaletteSide} * kPaletteSide * 4;
    constexpr unsigned kMostSide = 10;   // The console's largest texture, as a power of two.
    constexpr unsigned kBufferSide = 6;  // A buffer's width is counted in 64 texels.

    // The game sends its own packets instead, or it is no texture.
    if (!native() || d.width_log2 > kMostSide || d.height_log2 > kMostSide) {
        return false;
    }

    // Nobody sees the picture: the game's draw is taken and dropped.
    if (openrac_game_unseen != 0) {
        return true;
    }

    const std::size_t bytes = std::size_t{1} << (d.width_log2 + d.height_log2);

    // Both parts have to be whole in the game's memory.
    if (d.palette > ram.size() || ram.size() - d.palette < kPaletteBytes || d.texels > ram.size()
        || ram.size() - d.texels < bytes) {
        return false;
    }

    renderer::ImageUpload palette;

    palette.dbp = d.palette_block;
    palette.width = kPaletteSide;
    palette.height = kPaletteSide;
    upload(std::move(palette), ram.subspan(d.palette, kPaletteBytes));

    renderer::ImageUpload texels;

    texels.dbp = d.texel_block;
    texels.dbw = d.width_log2 > kBufferSide ? 1u << (d.width_log2 - kBufferSide) : 1u;
    texels.dpsm = renderer::gs::kPsmt8;
    texels.width = 1u << d.width_log2;
    texels.height = 1u << d.height_log2;
    upload(std::move(texels), ram.subspan(d.texels, bytes));

    return true;
}

bool strip(std::span<const std::uint8_t> ram, const openrac_frame_strip_desc& d) {
    // A strip needs a native recording, a resolver, its arrays, and from 3 vertices (one triangle)
    // to the most the contract allows.
    if (!native() || !g_resolver || d.count < 3 || d.count > OPENRAC_STRIP_MOST_VERTICES
        || d.position == nullptr || d.st == nullptr || d.rgba == nullptr) {
        return false;
    }

    // Nobody sees the picture: the game's draw is taken and dropped.
    if (openrac_game_unseen != 0) {
        return true;
    }

    const bool untextured = (d.material.flags & OPENRAC_MATERIAL_UNTEXTURED) != 0;
    const bool fogged = (d.flags & OPENRAC_STRIP_FOG) != 0;

    // The untextured shader has no fog line.
    // A flag the contract does not name is refused.
    if ((d.flags
         & ~(OPENRAC_STRIP_LIQUID | OPENRAC_STRIP_FOG | OPENRAC_STRIP_CHAIN_DEPTH
             | OPENRAC_STRIP_GAME_CUT | OPENRAC_STRIP_SECOND_LAYER | OPENRAC_STRIP_FRAME_COPY
             | OPENRAC_STRIP_FOG_INVERSE | OPENRAC_STRIP_ALPHA_TEST))
            != 0
        || (untextured && fogged)) {
        return false;
    }

    const std::optional<renderer::EffectState> state = effect_state(d.material);

    // A material the native effects cannot draw stays with the game.
    if (!state) {
        return false;
    }

    renderer::StripRecord out = strip_record(d, *state);

    // A textured strip needs its image decoded; a frame copy samples the picture instead.
    if (!untextured && !out.frame_copy) {
        const renderer::UiImage found = effect_image(ram, d.image);

        // An image that cannot be decoded leaves the strip to the game.
        if (!found.image) {
            return false;
        }

        out.image = keep_image(found);
    }

    auto& recording = g->recorder.open();

    out.first = static_cast<std::uint32_t>(recording.strip_vertices.size());
    out.count = d.count;
    add_strip_vertices(d, recording.strip_vertices);
    recording.strips.push_back(out);
    renderer::FrameCommand c;

    c.op = renderer::FrameOp::Strip;
    c.index = static_cast<std::uint32_t>(recording.strips.size() - 1);
    g->recorder.push(c);

    return true;
}

bool drawing() {
    return native();
}

void fill(const float* rect, std::uint32_t rgba, int blend) {
    // With no window open there is no recording to add to.
    if (!g) {
        return;
    }

    renderer::FrameCommand c;

    c.op = renderer::FrameOp::Fill;
    set_rect(c, rect);
    c.rgba = rgba;
    c.blend = blend_mode(blend);
    c.wide = (blend & OPENRAC_PICTURE_WHOLE) != 0 || rect == nullptr;
    g->recorder.push(c);
}

// The C contract's channel bits are the native ones, so `writes` passes through unchanged.
static_assert(
    OPENRAC_WRITE_RED == renderer::kWriteRed && OPENRAC_WRITE_GREEN == renderer::kWriteGreen
    && OPENRAC_WRITE_BLUE == renderer::kWriteBlue && OPENRAC_WRITE_ALPHA == renderer::kWriteAlpha
    && OPENRAC_WRITE_COLOUR == renderer::kWriteColour
);

// NOLINTNEXTLINE(readability-function-size): seven parameters, frontend.h's signature, kept for game_host.cpp in this pass
bool fill_depth(
    const float* rect,
    std::uint32_t rgba,
    int blend,
    std::uint32_t depth,
    int depth_bits,
    int depth_test,
    unsigned writes
) {
    // The game sends its own packets instead, as for the 2D layer's quads.
    if (!native()) {
        return false;
    }

    const std::optional<renderer::DepthCompare> compare = depth_compare(depth_test);

    // A depth test the contract does not name is refused.
    if (!compare) {
        return false;
    }

    // The low byte names the blend; OPENRAC_PICTURE_WHOLE is above it.
    const int mode = blend & 0xFF;

    // An unknown blend or write bit would otherwise draw as something the producer did not ask for.
    if (mode > static_cast<int>(renderer::BlendMode::Multiply)
        || (writes & ~(OPENRAC_WRITE_COLOUR | OPENRAC_WRITE_DEPTH)) != 0) {
        return false;
    }

    const auto c = renderer::depth_fill_command(
        rect,
        rgba,
        blend_mode(blend),
        (blend & OPENRAC_PICTURE_WHOLE) != 0 || rect == nullptr,
        depth,
        depth_bits,
        *compare,
        (writes & OPENRAC_WRITE_DEPTH) != 0,
        static_cast<std::uint8_t>(writes & OPENRAC_WRITE_COLOUR)
    );

    // A bit count or depth the buffer cannot hold leaves the rectangle to the caller.
    if (!c) {
        return false;
    }

    g->recorder.push(*c);

    return true;
}

void clear(std::uint32_t rgba, int what) {
    // No window, or a clear of nothing.
    if (!g || (what & (OPENRAC_CLEAR_COLOUR | OPENRAC_CLEAR_DEPTH)) == 0) {
        return;
    }

    renderer::FrameCommand c;

    c.op = renderer::FrameOp::Clear;
    c.rgba = rgba;
    // The two clear bits, colour and depth.
    c.clear = static_cast<std::uint8_t>(what & 3);
    c.wide = true;
    g->recorder.push(c);
}

void picture(std::uint32_t id, const float* rect, std::uint32_t rgba, int blend) {
    // With no window open there is no recording to add to.
    if (!g) {
        return;
    }

    renderer::FrameCommand c;

    c.op = renderer::FrameOp::Picture;
    c.index = id;

    // Pixels the host gave the picture go with the recording; otherwise it is a snapshot the back
    // end holds by id.
    if (const auto found = g->pictures.find(id); found != g->pictures.end()) {
        c.value = keep_image(found->second) + 1ull;
    }

    set_rect(c, rect);
    c.rgba = rgba;
    c.blend = blend_mode(blend);
    c.wide = (blend & OPENRAC_PICTURE_WHOLE) != 0;
    g->recorder.push(c);
}

void picture_image(
    std::span<const std::uint8_t> ram,
    const openrac_game_ui_image& image,
    const float* rect,
    std::uint32_t rgba,
    int blend
) {
    // No window, or nothing to decode the image with.
    if (!g || !g_resolver) {
        return;
    }

    const renderer::UiImage found =
        g_resolver(ram, image, renderer::interface_run::Category::Interface);

    // An image that cannot be decoded draws nothing.
    if (!found.image) {
        return;
    }

    renderer::FrameCommand c;

    c.op = renderer::FrameOp::Picture;
    c.index = renderer::kImagePicture;
    c.value = keep_image(found) + 1ull;
    set_rect(c, rect);
    c.rgba = rgba;
    c.blend = blend_mode(blend);
    c.wide = (blend & OPENRAC_PICTURE_WHOLE) != 0;
    g->recorder.push(c);
}

void picture_set(std::uint32_t id, const std::uint8_t* rgba, int width, int height) {
    // No window, no pixels, or an empty picture.
    if (!g || rgba == nullptr || width <= 0 || height <= 0) {
        return;
    }

    auto pixels = std::make_shared<renderer::Rgba8Image>(width, height);

    std::memcpy(pixels->pixels.data(), rgba, pixels->pixels.size());
    // The content and the id name it, so that the pool's texture follows the pixels.
    const std::uint64_t hash = renderer::hash_bytes(pixels->pixels.data(), pixels->pixels.size())
                               ^ (static_cast<std::uint64_t>(id) << 32);

    g->pictures[id] = {.hash = hash, .image = std::move(pixels), .passing = true};
}

void snapshot(std::uint32_t id) {
    // With no window open there is no recording to add to.
    if (g) {
        renderer::FrameCommand c;

        c.op = renderer::FrameOp::Snapshot;
        c.index = id;
        g->pictures.erase(id);
        g->recorder.push(c);
    }
}

void zoom(const float part[4], std::uint32_t rgba) {
    // With no window open there is no recording to add to.
    if (!g) {
        return;
    }

    snapshot(renderer::kZoomPicture);
    renderer::FrameCommand c;

    c.op = renderer::FrameOp::Picture;
    c.index = renderer::kZoomPicture;
    std::copy(part, part + 4, c.part.begin());
    c.rgba = rgba;
    c.blend = renderer::BlendMode::MixByTarget;
    c.wide = true;
    g->recorder.push(c);
}

void target_begin(std::uint32_t id, int width, int height, std::uint32_t block) {
    // Ids below kRecordedTargets are the renderer's own targets; with no window, no recording.
    if (g && id >= renderer::kRecordedTargets) {
        renderer::FrameCommand c;

        c.op = renderer::FrameOp::TargetBegin;
        c.index = id;
        c.block = block;
        // The command holds each side in 16 bits.
        c.width = static_cast<std::uint16_t>(std::clamp(width, 1, 0xFFFF));
        c.height = static_cast<std::uint16_t>(std::clamp(height, 1, 0xFFFF));
        g->recorder.push(c);
    }
}

void target_end() {
    // With no window open there is no recording to add to.
    if (g) {
        renderer::FrameCommand c;

        c.op = renderer::FrameOp::TargetEnd;
        g->recorder.push(c);
    }
}

void water_motion(const openrac_frame_water_motion_desc& motion) {
    // With no window open there is no recording to add to.
    if (g) {
        renderer::FrameRecording& recording = g->recorder.open();
        renderer::WaterMotion record;

        record.amplitude = motion.amplitude;
        record.phase = motion.phase;
        std::copy(std::begin(motion.offsets), std::end(motion.offsets), record.offsets.begin());
        recording.water_motions.push_back(record);
        placement(
            renderer::FrameOp::WaterMotion,
            static_cast<std::uint32_t>(recording.water_motions.size() - 1),
            0
        );
    }
}

void placement(renderer::FrameOp op, std::uint32_t index, std::uint64_t value) {
    // With no window open there is no recording to add to.
    if (g) {
        renderer::FrameCommand c;

        c.op = op;
        c.index = index;
        c.value = value;
        g->recorder.push(c);
    }
}

void screen(float width, float height) {
    // With no window open there is no recording to add to.
    if (g) {
        g->recorder.set_screen(width, height);
    }
}

void view_begin(int view, const openrac_frame_viewport& rect) {
    // No window, a view the contract does not have, or an empty or reversed rectangle.
    if (!g || view < 0 || view >= OPENRAC_FRAME_VIEWS || !(rect.x1 > rect.x0)
        || !(rect.y1 > rect.y0)) {
        return;
    }

    g->recorder.view_begin(static_cast<std::uint32_t>(view), {rect.x0, rect.y0, rect.x1, rect.y1});
}

void view_camera(std::span<const std::uint8_t> ram) {
    // No window, no view open, or no profile to read the game's camera with.
    if (!g || !g->recorder.view_open() || g->render.profile == nullptr) {
        return;
    }

    // The world of the open view is drawn now: the camera the game holds is the view's.
    const host::GameState state = g->render.profile->read_state(ram, openrac_game_loaded_overlay());
    renderer::FrameViewCamera camera;

    camera.position = state.camera_position;
    camera.forward = state.forward;
    camera.left = state.left;
    camera.up = state.up;
    camera.tan_half_fov_x = state.tan_half_fov_x;
    camera.tan_half_fov_y = state.tan_half_fov_y;
    g->recorder.view_camera(camera);
    // The state MobyProc tests this view's mobys from (pose_mobys): the first, as the camera.
    const auto& views = g->recorder.open().views;

    // Only the view's first camera is kept, and only for a view the frame has room for.
    if (!views.empty() && views.back().view < renderer::kFrameViews
        && !g->view_states[views.back().view]) {
        g->view_states[views.back().view] = state;
    }
}

void view_layers(unsigned layers) {
    // With no window open there is no recording to add to.
    if (g) {
        g->recorder.view_layers(layers);
    }
}

void view_end() {
    // With no window open there is no recording to add to.
    if (g) {
        g->recorder.view_end();
    }
}

void scissor(const float* rect) {
    // With no window open there is no recording to add to.
    if (g) {
        renderer::FrameCommand c;

        c.op = renderer::FrameOp::Scissor;
        set_rect(c, rect);
        g->recorder.push(c);
    }
}

// Records supported effects with bounded parameters before the renderer consumes the recording.
void screen_effect(const openrac_screen_effect& effect) {
    // Unknown kinds have no native pass and must not consume a payload slot.
    if (!g || (effect.kind != OPENRAC_SCREEN_GLOW && effect.kind != OPENRAC_SCREEN_SOFTEN)) {
        return;
    }

    renderer::ScreenEffect e;

    // The guard above leaves only the two kinds.
    e.kind = effect.kind == OPENRAC_SCREEN_GLOW ? renderer::ScreenEffectKind::Glow
                                                : renderer::ScreenEffectKind::Soften;
    e.tint = effect.tint;
    // Bounded: a threshold of a byte, a strength up to 0x100 (one), a blur of up to 2 steps.
    e.threshold = std::min(effect.threshold, 0xFFu);
    e.strength = std::min(effect.strength, 0x100u);
    e.blur = static_cast<std::uint8_t>(std::min(effect.blur, 2u));

    // Without two usable planes the game's depth says nothing: the whole frame is blurred alike.
    if (effect.near_plane > 0.0f && std::isfinite(effect.far_plane)
        && effect.far_plane > effect.near_plane) {
        e.depth = std::min(effect.depth, 0xFFFFFFu);
        e.near_plane = effect.near_plane;
        e.far_plane = effect.far_plane;
    }

    g->recorder.push_screen_effect(e);
}

}  // namespace openrac::frontend::recorder
