// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The 2D of a tick: the recorded commands in the order of the game's list, before and after the world.

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "common/env.h"
#include "common/log.h"
#include "common/profiler.h"
#include "common/stats.h"
#include "game/common/frontend/display_list.h"
#include "game/common/frontend/draw_coverage.h"
#include "game/common/frontend/frame_internal.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/list_stream.h"
#include "game/common/frontend/state.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "polaris/core/renderer.h"
#include "polaris/features/direct/direct.h"
#include "polaris/features/effects/effects.h"

namespace openrac::frontend {

std::size_t splices_before_world(
    const renderer::FrameRecording& recording,
    std::span<const renderer::FrameSplice> splices,
    std::size_t before_world
) {
    std::uint32_t world = UINT32_MAX;

    // The index of the recording's World command, or none past the end.
    for (std::size_t i = 0; i < recording.commands.size(); ++i) {
        // The first World command is where the world goes.
        if (recording.commands[i].op == renderer::FrameOp::World) {
            world = static_cast<std::uint32_t>(i);
            break;
        }
    }

    std::size_t n = 0;

    // Splices before the split byte, or at it and recorded before the World command, go first.
    while (n < splices.size()
           && (splices[n].offset < before_world
               || (splices[n].offset == before_world && splices[n].command < world))) {
        ++n;
    }

    return n;
}

namespace {

// Gives `decoded` its views from `last`, the recording closed last (none: no views), and resolves
// the recording's views and their effects.
void take_views(DecodedDisplayList& decoded, const renderer::FrameRecording* last) {
    // Split screen: the views come from the recording closed last, not from the one the list
    // matched. Up Your Arsenal's split-screen maps send each player's view in a list of its own
    // without waiting for a vertical blank, so each send ends a tick (openrac_game_dma_send): a
    // tick closes one player's view while the list it walks is the other player's, sent before.
    if (last != nullptr) {
        decoded.views = last->views;
    }

    const Result<void> view_submission = decoded.recording.resolve_views(decoded.splices);

    // The worker reports unsupported scoping before partial or whole-target effects run.
    if (!view_submission) {
        decoded.recording.view_error = view_submission.error().message;
    }

    // The views the window draws are the latest recording's: they take the effects scheduled on the
    // matched recording's own view of the same player.
    for (renderer::FrameView& drawn : decoded.views) {
        // Each recorded view of the same player gives its effects to the view drawn.
        for (const renderer::FrameView& own : decoded.recording.views) {
            // Only the recorded view of the same player gives its effects.
            if (own.view == drawn.view) {
                drawn.screen_effects = own.screen_effects;
            }
        }
    }
}

}  // namespace

DecodedDisplayList decode_display_list(
    const TickDisplayList& list, const renderer::FrameRecorder& recorder, bool preview
) {
    const profiling::Zone trace("Decode display list");
    DecodedDisplayList decoded;
    const auto captured = recorder.capture(list.root, list.tag_addresses, preview);

    decoded.recorder_serial = captured.serial;
    decoded.recorder_revision = recorder.capture_revision();
    const auto* recorded = captured.matched;

    walk_display_list(list, recorded, decoded);
    decoded.matched_recording = recorded != nullptr;

    // A matched recording is the list's, with its splices placed by the decode.
    if (recorded != nullptr) {
        decoded.recording = *recorded;

        // A recording still open takes the capture's serial.
        if (recorded == captured.pending) {
            decoded.recording.serial = captured.serial;
        }
    } else if (captured.standalone) {
        // A recording made with no anchors (a frame the game hands over in commands alone): drawn
        // whole and in call order, at the 2D path's start.
        decoded.recording = *captured.latest;
        decoded.recording.serial = captured.serial;

        // A world handed over so is its strips.
        if (g->render.profile->world_in_commands()) {
            take_recorded_strips(decoded.recording, decoded);
        }

        // Each command splices in at offset 0, in call order.
        for (std::size_t i = 0; i < decoded.recording.commands.size(); ++i) {
            decoded.splices.push_back({0, static_cast<std::uint32_t>(i)});
        }
    }

    take_views(decoded, captured.latest);

    return decoded;
}

namespace {

// Merges the images of `decoded` into the tick's (`owner`'s): each reuses a matching slot or is
// added after them, and the strips' image numbers move to the merged slots.
void merge_images(DecodedDisplayList& decoded, State& owner) {
    // Later images reuse a matching slot, and the strips' image numbers are moved to the merged
    // slots.
    std::vector<std::uint32_t> image_slots;

    image_slots.reserve(decoded.images.size());

    // Each image finds its match among the tick's images, or is added after them.
    for (auto& image : decoded.images) {
        const auto found = std::ranges::find_if(owner.effect_images, [&](const auto& existing) {
            return existing.hash == image.hash && existing.image == image.image;
        });
        const auto slot = static_cast<std::uint32_t>(found - owner.effect_images.begin()) + 1;

        // An image the tick has not seen yet goes on the end.
        if (found == owner.effect_images.end()) {
            owner.effect_images.push_back(std::move(image));
        }

        image_slots.push_back(slot);
    }

    // Each strip that draws an image moves to that image's merged slot.
    for (auto& strip : decoded.strips) {
        // Image 0 means the strip draws none.
        if (strip.image != 0) {
            strip.image = image_slots[strip.image - 1];
        }
    }
}

// Moves the images of `decoded`'s strips to the tick's, reusing a matching one, also one the tick's
// quads use already.
void commit_strip_images(DecodedDisplayList& decoded, State& owner) {
    // The first images of the tick are taken whole.
    if (owner.effect_images.empty()) {
        owner.effect_images = std::move(decoded.images);
    } else if (!decoded.images.empty()) {
        merge_images(decoded, owner);
    }
}

// Starts the OPENRAC_DUMP_DRAWS log of this frame's 2D draws.
void start_draw_dump() {
    // OPENRAC_DUMP_DRAWS=N or N-M: the frames whose 2D draws are logged.
    static const std::optional<FrameRange> dump_at = env_frames(env::Var::DumpDraws);

    // The switch picks the frames whose 2D draws are dumped.
    if (dump_at) {
        renderer::g_dump_draws = dump_at->holds(g->index);
    }

    // A dumped frame starts with a heading line.
    if (renderer::g_dump_draws) {
        log::info("frame {}: the 2D path's draws", g->index);
    }
}

// Walks and decodes the 2D path's display list of the program `level` (`list` names where it is
// read), reusing a decode made ahead of the tick while it still holds, and commits its strips'
// images to the tick.
DecodedDisplayList decode_2d_path(
    std::span<const std::uint8_t> ram, const ShownList& list, int level
) {
    // The 2D path: the frame's direct GIF data, drawn by the direct renderer.
    // RAC1 keeps two alternating list buffers and the sent list is one tick behind; Going Commando
    // and Up Your Arsenal submit the list through VIF1 DMA without that buffer-index convention:
    // their profiles say so (sends_display_list).
    const bool sent_chain = g->render.profile->sends_display_list();

    const std::uint32_t shown =
        sent_chain ? list.chain : g->render.profile->shown_chain(ram, level);

    const std::uint32_t root =
        openrac_guest_ram_address_for_size(shown, static_cast<std::uint32_t>(ram.size())) & ~0xFu;
    PreparedTick* prepared = list.prepared;
    const bool prepared_list = prepared && prepared->display_list.root == root;

    renderer::g_quads_sample_targets = g->render.profile->own_mobys_into_narrow_buffers();
    draw_coverage::begin_tick(level, g->index);
    // The game may have opened or closed a recording while completing the previous frame or
    // handling window events. Only reuse decoded commands while the producer still owns that list.
    g->recorder.close();
    const bool reuse = prepared_list && prepared->decoded
                       && prepared->decoded->recorder_serial == g->recorder.latest_serial()
                       && prepared->decoded->recorder_revision == g->recorder.capture_revision();
    const TickDisplayList display_list = prepared_list && (!prepared->decoded || reuse)
                                             ? std::move(prepared->display_list)
                                             : capture_display_list(ram, shown, g->sent_lists);

    // Record only the committed walk so previews cannot place native calls in an abandoned list.
    if (list_stream::armed()) {
        // The tag addresses of the committed walk, with their offsets in the stream.
        for (std::size_t tag = 0; tag < display_list.tag_addresses.size(); ++tag) {
            list_stream::place_tag(display_list.tag_addresses[tag], display_list.tag_offsets[tag]);
        }

        list_stream::write(g->index, g->loaded, display_list.vif);
    }

    stats::gauge("display list decoded early", reuse ? 1.0 : 0.0);
    auto decoded =
        reuse ? std::move(*prepared->decoded) : decode_display_list(display_list, g->recorder);

    // A list the recorder matched notes where its recorded calls landed.
    if (decoded.matched_recording) {
        g_recorder_situation = recorder_situation(level);
        note_recorder_drops(
            decoded.recording, display_list.tag_addresses, decoded.placements, shown
        );
    }

    commit_strip_images(decoded, *g);

    return decoded;
}

// Returns where the world goes in the tick's 2D path of `packet_bytes` bytes (0: under all of
// it), from what `decoded` holds; `draws`: the layers the game drew.
std::size_t world_split(
    std::span<const std::uint8_t> ram,
    int level,
    std::uint32_t draws,
    const DecodedDisplayList& decoded,
    std::size_t packet_bytes
) {
    const std::size_t world_at = decoded.world_at;
    const std::size_t mobys_at = decoded.mobys_at;

    // The menu's first world comes after its flat picture. Its private lists stay above it.
    if (g->backdrop.drawing && world_at != SIZE_MAX) {
        return std::min(world_at, packet_bytes);
    }

    // Only a level's frame is ordered so: the boot program (title, main menu) draws its world first and
    // all of its 2D path after it.
    // A level's frame whose terrain was drawn has the world recorded where it was.
    std::size_t before_world = world_at;

    // A frame with mobys (OPENRAC_DRAW_MOBYS) and no world (the vendor's menu: its frozen world, then
    // the vendor, then its screens drawn into panels on the monitors): what comes before the first
    // panel is the picture under the mobys.
    if (world_at == SIZE_MAX && (draws & 0x10u) != 0) {
        before_world = decoded.first_panel;
    }

    // A game whose menus draw their mobys on the screen late in their 2D path (Going Commando's
    // Ship Shack: its frame saved to a texture first, then its panels, then the ship): what comes
    // before them is under them, wherever the first panel was.
    if (mobys_at != SIZE_MAX && g->render.profile->own_mobys_split_the_2d()) {
        before_world = mobys_at;
    }

    // The flight between planets is drawn as the boot program draws it, also when it starts from a
    // planet whose level program is still loaded (world_to_draw: the flight's world): split there,
    // the planet's name was taken as coming before the world and the stars hid it.
    // A loading screen with a world of its own (GameProfile::loading_world): its frame's clear and
    // stars are under its mobys. It splits where its moby pass recorded the world in the
    // boot program's list; a list the game resends while it reads the disc, which ends before that
    // pass, has the world over all of it.
    // A loading screen of 2D alone (Up Your Arsenal's Vid-comic transition) has no moby pass to split
    // at: its 2D goes over the world's clear.
    const bool loading =
        g->render.profile->loading_world() >= 0 && world_to_draw(ram, level) == -2
        && (openrac_game_loading_draws_world == nullptr || openrac_game_loading_draws_world() != 0);

    // A loading screen with no recorded world has the world over all of its 2D path.
    if (loading && world_at == SIZE_MAX) {
        before_world = packet_bytes;
    }

    return (openrac_game_has_level(level) && world_to_draw(ram, level) >= 0) || loading
               ? std::min(before_world, packet_bytes)
               : 0;
}

}  // namespace

TickPackets capture_2d_path(
    std::span<const std::uint8_t> ram, const ShownList& list, int level, std::uint32_t draws
) {
    TickPackets k;

    start_draw_dump();

    DecodedDisplayList decoded = decode_2d_path(ram, list, level);
    auto& strips = decoded.strips;
    auto& strip_vertices = decoded.strip_vertices;

    k.recording = std::move(decoded.recording);
    k.splices = std::move(decoded.splices);
    k.views = std::move(decoded.views);
    k.texture_mobys = std::move(decoded.texture_mobys);

    // Any world layer drawn (0x1F: tick_picture.h kWorldLayers) turns the frame-copy strips into
    // haze.
    if ((draws & 0x1Fu) != 0) {
        renderer::frame_copy_haze(strips, strip_vertices, k.haze);
    }

    k.strip_vertices = std::move(strip_vertices);
    k.strips = std::move(strips);
    k.length = decoded.length;
    k.before_world = world_split(ram, level, draws, decoded, k.length);

    return k;
}

namespace {

// Logs the kept tick's effect strips (`k`'s) for the debug log.
void log_effect_strips(const Kept& k) {
    log::info(
        "  {} strips ({} vertices), {} of them before the mobys",
        k.strips.size(),
        k.strip_vertices.size(),
        std::ranges::count_if(k.strips, &renderer::EffectStrip::before_mobys)
    );
}

}  // namespace

// The widest this tick's scene is shown in: the shape its game framed it for, while the player has
// not expanded cutscenes. None in play. `cutscene`: the game's mode says a cutscene plays.
std::optional<float> framed_scene_aspect(bool cutscene) {
    // Expanded, a scene fills the picture as play does.
    if (settings::get().expanded_cutscenes) {
        return std::nullopt;
    }

    // A flight between planets counts where the game crops it as a scene (Going Commando).
    const bool flight =
        g->scene_crop_wanted && openrac_game_flight != nullptr && openrac_game_flight() >= 0;

    return cutscene || flight ? std::optional(g->render.profile->cutscene_aspect()) : std::nullopt;
}

void choose_repeat_frame(int level, bool debug) {
    Kept& k = *g->kept;

    const TickPicture picture = g->tick_pictures.choose(
        {k.draws,
         k.has_camera,
         openrac_game_has_level(level) != 0,
         k.length,
         k.before_world,
         g->render.frame.id() != 0,
         level,
         !g->render.profile->world_in_commands()}
    );
    // A movie's tick starts from a cleared frame: the game's picture before it does not show
    // around the movie.
    k.movie = g->movie_playing;

    // A picture that stands, or stays under the tick's 2D, keeps the shape it was drawn in.
    if (picture == TickPicture::Draw) {
        k.scene_aspect = framed_scene_aspect(k.cutscene);
    }

    // The scene crop moves at a camera cut, where its change is not seen (geometry.h).
    const bool cut = !k.has_prev_state
                     || camera_cut(
                         {k.prev_state.camera_position,
                          k.prev_state.forward,
                          k.prev_state.left,
                          k.prev_state.up},
                         {k.state.camera_position, k.state.forward, k.state.left, k.state.up},
                         k.camera_pace ? &*k.camera_pace : nullptr
                     );
    // A scene's end moves it too, so play does not start zoomed in.
    const SceneCrop crop =
        scene_crop_step(g->scene_crop, g->scene_crop_wanted, cut, k.scene_aspect.has_value());

    // Where it jumps, the frames between ticks do not blend it either.
    k.prev_scene_crop = crop.jumped ? crop.value : g->scene_crop.value;
    g->scene_crop = crop;
    k.scene_crop = crop.value;
    g->render.repeat_frame = !k.movie && picture == TickPicture::Repeat;
    g->render.overdraw = !k.movie && picture == TickPicture::Overdraw;

    // The picture stands, but the images the tick recorded are kept: one the game sends once is
    // there when a later tick draws from it.
    if (g->render.repeat_frame && g->hud && g->render.profile->repeated_ticks_send_images()) {
        g->hud->keep_images(k.recording, k.splices);
    }

    // A tick that does not draw afresh says how its frame starts, in the debug log.
    if (picture != TickPicture::Draw && debug) {
        log::info(
            "frame {}: {}",
            g->index,
            g->render.repeat_frame ? "the last frame stands" : "the 2D goes over the last frame"
        );
    }

    // Each 100 ticks, the debug log counts the tick's effect strips.
    if (debug && k.frame % 100 == 0 && !k.strips.empty()) {
        log_effect_strips(k);
    }
}

}  // namespace openrac::frontend
