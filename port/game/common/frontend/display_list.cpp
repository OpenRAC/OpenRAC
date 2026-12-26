// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// See display_list.h. Tags and VIF codes are the PS2's (documented); what the game puts at a VU1
// address is noted where it is read.
#include "game/common/frontend/display_list.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/log.h"
#include "common/stats.h"
#include "game/common/frontend/draw_coverage.h"
#include "game/common/frontend/ram_words.h"
#include "openrac/guest.h"
#include "polaris/features/effects/effects.h"
#include "polaris/features/world/fog.h"

namespace openrac::frontend {

namespace {

// The width of the game's picture, in pixels.
constexpr std::uint32_t kPictureWidth = 512;

// Says once a run that the chain from `root` ran past `ram_bytes` of stream and was cut.
void note_looping_chain(std::uint32_t root, std::size_t ram_bytes) {
    static bool noted = false;

    // Said once a run.
    if (!noted) {
        noted = true;
        log::warn(
            "display list from {:#x} runs past {} bytes: a looping chain, cut", root, ram_bytes
        );
    }
}

// A DMA tag as the chain walk reads it (documented: the DMAC's source chain).
struct ChainTag {
    bool from_spr = false;   // Bit 31 of the address: the data is in the scratchpad.
    std::uint32_t addr = 0;  // The address, its low 4 bits and bit 31 cleared.
    std::uint32_t qwc = 0;   // Quadwords of data.
    std::uint32_t id = 0;    // The tag's ID (refe, cnt, next, ref, refs, call, ret, end).
};

// The display list being captured from game memory: the stream, each tag's address and offset,
// and where the data came from when the coverage report wants it.
struct ListCapture {
    // The game's memory, read only.
    std::span<const std::uint8_t> ram;
    // The list being built; owned by capture_display_list's caller.
    TickDisplayList& list;
    // Whether the coverage report notes where in game memory the data came from.
    bool covering = false;
    // The return addresses of the CALL tags of the chain walked now: a two-entry stack.
    std::uint32_t stack[2] = {0, 0};
    // Entries on the stack.
    int depth = 0;

    // Appends `bytes` of game memory at `at` to the stream.
    void append(std::uint32_t at, std::uint32_t bytes) {
        at = openrac_guest_ram_address_for_size(at, static_cast<std::uint32_t>(ram.size()));

        // Data past the end of the game's memory is not read.
        if (at + bytes <= ram.size()) {
            // The coverage report notes where in game memory the data came from.
            if (covering) {
                list.origins.emplace_back(list.vif.size(), at);
            }

            list.vif.insert(list.vif.end(), ram.data() + at, ram.data() + at + bytes);
        }
    }

    // A tag whose address has bit 31 set sends its data from the scratchpad (16 KB at 0x70000000
    // in game memory), where the game builds some packets (the page menus' 2D setup among them).
    void append_scratchpad(std::uint32_t at, std::uint32_t bytes) {
        at &= 0x3FF0;
        // NOLINTNEXTLINE(bugprone-casting-through-void): G, guest.h's macro, yields a void*
        const std::uint8_t* spr = static_cast<const std::uint8_t*>(G(0x70000000u));

        // Data past the 16 KB scratchpad is not read.
        if (at + bytes <= 0x4000u) {
            // The coverage report notes the scratchpad as the data's origin (0x70000000 and up).
            if (covering) {
                list.origins.emplace_back(list.vif.size(), 0x70000000u | at);
            }

            list.vif.insert(list.vif.end(), spr + at, spr + at + bytes);
        }
    }

    // Appends the data of `tag` and returns the next tag's address, 0 when the chain
    // ends. `after` is the address right after the tag.
    std::uint32_t follow(const ChainTag& tag, std::uint32_t after) {
        const std::uint32_t addr = tag.addr;
        const std::uint32_t qwc = tag.qwc;
        std::uint32_t next = 0;

        // The DMA tag's ID decides where its data is and where the chain goes (documented: the
        // DMAC's source chain).
        switch (tag.id) {
            case 0:  // refe
                tag.from_spr ? append_scratchpad(addr, qwc * 16) : append(addr, qwc * 16);
                next = 0;
                break;
            case 1:  // cnt
                append(after, qwc * 16);
                next = after + qwc * 16;
                break;
            case 2:  // next
                append(after, qwc * 16);
                next = addr;
                break;
            case 3:  // ref
            case 4:  // refs
                tag.from_spr ? append_scratchpad(addr, qwc * 16) : append(addr, qwc * 16);
                next = after;
                break;
            case 5:  // call
                append(after, qwc * 16);

                // A CALL deeper than the two-entry stack drops its return address.
                if (depth < 2) {
                    stack[depth++] = after + qwc * 16;
                }

                next = addr;
                break;
            case 6:  // ret
                append(after, qwc * 16);
                next = depth > 0 ? stack[--depth] : 0;
                break;
            default:  // end
                append(after, qwc * 16);
                next = 0;
                break;
        }

        return next;
    }

    // Walks the chain at `root` into the stream, tag by tag.
    void walk(std::uint32_t root) {
        std::uint32_t tag_at =
            openrac_guest_ram_address_for_size(root, static_cast<std::uint32_t>(ram.size()))
            & ~0xFu;

        stack[0] = 0;
        stack[1] = 0;
        depth = 0;

        // Each tag of the chain until it ends; 20000 tags at most, which no list the game builds
        // reaches (assumed).
        for (int steps = 0; tag_at != 0 && steps < 20'000; ++steps) {
            // Cursor helpers and RAM reads use the direct RAM view, including aliased NEXT
            // targets.
            list.tag_addresses.push_back(
                openrac_guest_ram_address_for_size(tag_at, static_cast<std::uint32_t>(ram.size()))
            );
            list.tag_offsets.push_back(list.vif.size());

            // A list holds no more data than game memory does: a chain that runs past that loops
            // (a tag that points back, from a bad pointer) and would grow `vif` by up to 1 MB a
            // tag, 20 GB over the steps, which takes the computer's memory with it. It is cut
            // there, once noted.
            if (list.vif.size() > ram.size()) {
                note_looping_chain(root, ram.size());
                break;
            }

            const std::uint32_t lo = word_at(ram, tag_at);
            const std::uint32_t raw_addr = word_at(ram, tag_at + 4);
            ChainTag tag;

            tag.from_spr = (raw_addr & 0x80000000u) != 0;
            tag.addr = raw_addr & 0x7FFFFFF0;
            tag.qwc = lo & 0xFFFF;
            tag.id = (lo >> 28) & 7;

            append(tag_at + 8, 8);  // the two VIF codes in the tag
            const std::uint32_t after = tag_at + 16;

            // A chain that goes on in the scratchpad is not followed. Only NEXT and CALL take the
            // next tag from ADDR; CNT, RET and END ignore it, the scratchpad bit too, and send
            // their payload inline from RAM.
            if (tag.from_spr && (tag.id == 2 || tag.id == 5)) {
                break;  // a chain continuing in the scratchpad: not followed
            }

            tag_at = follow(tag, after);
        }
    }
};

// Returns the bits of one field of an UNPACK whose VL is `vl`: 32, 16 or 8, and 16 for V4-5.
std::uint32_t unpack_field_bits(std::uint32_t vl) {
    // VL 0 to 2 are 32, 16 and 8 bits a field; V4-5 (VL 3) is read as 16 bits a vector.
    switch (vl) {
        case 0:
            return 32;
        case 1:
            return 16;
        case 2:
            return 8;
        // VL 3: V4-5, one 16-bit vector.
        default:
            return 16;
    }
}

// The state walk_display_list keeps while it walks one captured list, and the steps it reads the
// list with. Made and dropped by one call of walk_display_list, on the thread that calls it.
struct ListDecoder {
    // The list walked, read only; the caller owns it and its parts below.
    const std::vector<std::uint8_t>& vif;
    // Where each run of `vif` came from in game memory, for the coverage report.
    const std::vector<std::pair<std::size_t, std::uint32_t>>& origins;
    // Each tag's game address.
    const std::vector<std::uint32_t>& tag_addresses;
    // Where each tag's data starts in `vif`.
    const std::vector<std::size_t>& tag_vif;
    // The frame recorder's commands to splice in, or null; owned by the caller.
    const renderer::FrameRecording* recording;
    // What the walk fills; owned by the caller.
    DecodedDisplayList& decoded;
    // How far the 2D path has got, in `decoded`.
    std::size_t& length;
    // Whether the coverage report records what the list starts and unpacks.
    const bool covering = draw_coverage::armed();
    // The recording this list was built with, and where each of its commands goes in `vif`.
    std::vector<std::size_t> command_vif;
    // The next recorded command to run.
    std::size_t next_command = 0;

    // Scoped parent of vertices in a display list produced one tick before the captured mobys.
    std::uint32_t previous_effect_parent = 0;
    // The parent moves the strip by its position alone.
    bool previous_effect_parent_position_only = false;
    std::uint32_t surface = 0;  // The water surface the next strips draw.
    std::uint32_t view = 0;  // The view the next strips are drawn in, plus one (EffectStrip::view).

    renderer::EffectUvMotion uv_motion{};  // The water surface's UV motion.
    std::array<float, 4> uv_offsets{};     // The two textures' UV offsets.
    // The width of the panel being drawn into, in pixels; 0 for the screen.
    std::uint32_t panel_width = 0;
    // The recorded scenery passes bracket the strips drawn before the native shrub or moby pass.
    std::optional<std::size_t> strips_at_world;
    // The strips before the first scenery pass.
    std::optional<std::size_t> strips_after_early_effects;

    // Binds the walk to `list`, `recording` and `decoded`, which outlive it.
    ListDecoder(
        const TickDisplayList& list,
        const renderer::FrameRecording* recording,
        DecodedDisplayList& decoded
    )
        : vif(list.vif),
          origins(list.origins),
          tag_addresses(list.tag_addresses),
          tag_vif(list.tag_offsets),
          recording(recording),
          decoded(decoded),
          length(decoded.length) {}

    // Returns where a command placed at tag `t` goes in `vif`: dropped, at its tag, or at the end.
    [[nodiscard]] std::size_t command_offset(std::size_t t) const {
        // A dropped command stays dropped.
        if (t == renderer::kDropped) {
            return renderer::kDropped;
        }

        // A tag the walk reached gives its data's offset; any other goes at the end.
        if (t < tag_vif.size()) {
            return tag_vif[t];
        }

        return vif.size();
    }

    // Places the recording's commands at the tags they anchored to, as offsets in `vif`.
    void place_commands() {
        // A matched recording places its commands at the tags they anchored to.
        if (recording != nullptr) {
            decoded.placements = renderer::place_commands(*recording, tag_addresses);

            // Each command's tag becomes its offset in `vif`.
            for (const std::size_t t : decoded.placements) {
                command_vif.push_back(command_offset(t));
            }
        }
    }

    // Returns the game address the `vif` byte at `offset` came from, 0 for none noted.
    [[nodiscard]] std::uint32_t origin(std::size_t offset) const {
        const auto it = std::upper_bound(
            origins.begin(), origins.end(), offset, [](std::size_t o, const auto& run) {
                return o < run.first;
            }
        );
        return it == origins.begin()
                   ? 0
                   : std::prev(it)->second
                         + static_cast<std::uint32_t>(offset - std::prev(it)->first);
    }

    // Returns the slot (from 1) of the recording's image `image_index` among the images the tick
    // keeps, adding it at the end when the tick has not kept it yet.
    std::uint32_t kept_image(std::uint32_t image_index) {
        const renderer::UiImage& image = recording->images[image_index];
        std::size_t at = 0;

        // The image's slot among those the tick has already kept.
        while (
            at < decoded.images.size()
            && !(decoded.images[at].hash == image.hash && decoded.images[at].image == image.image)
        ) {
            ++at;
        }

        // An image the tick has not kept yet goes on the end.
        if (at == decoded.images.size()) {
            decoded.images.push_back(image);
        }

        return static_cast<std::uint32_t>(at + 1);
    }

    // Adds the native strip command `c` names (openrac_frame_strip) to the tick's strips, with its
    // vertices and image; a strip the recording does not hold whole is dropped.
    void native_strip(const renderer::FrameCommand& c) {
        // A native strip (openrac_frame_strip): its material and vertices as recorded,
        // in order with the chain's own strips, its image kept with the tick's.
        if (c.index >= recording->strips.size()) {
            return;
        }

        const renderer::StripRecord& r = recording->strips[c.index];

        // A strip whose vertices or image the recording does not hold is dropped.
        if (r.first > recording->strip_vertices.size()
            || r.count > recording->strip_vertices.size() - r.first
            || (!r.untextured && !r.frame_copy && r.image >= recording->images.size())) {
            return;
        }

        renderer::EffectStrip strip;

        strip.first = static_cast<std::uint32_t>(decoded.strip_vertices.size());
        strip.count = r.count;
        strip.untextured = r.untextured;
        strip.state = r.state;

        // A strip that chains depth writes it after the strips it chains with.
        if (r.chain_depth && r.state.depth_write) {
            strip.chain_depth = true;
            strip.state.depth_write = false;
        }

        strip.previous_parent = previous_effect_parent;
        strip.previous_parent_position_only = previous_effect_parent_position_only;
        strip.before_mobys = r.liquid;

        strip.cut = r.game_cut;
        strip.cut_matrix = r.cut;
        strip.frame_copy = r.frame_copy;
        strip.second_layer = r.second_layer;
        strip.tested = r.tested;
        strip.view = view;
        strip.surface = surface;
        strip.uv_motion = uv_motion;
        // The two layers move by offsets of their own, their waves opposite ways.
        strip.uv_motion.offset = r.second_layer ? std::array{uv_offsets[2], uv_offsets[3]}
                                                : std::array{uv_offsets[0], uv_offsets[1]};
        strip.uv_motion.amplitude *= r.second_layer ? -1.0f : 1.0f;

        // A fogged strip carries the fog as recorded.
        if (r.fogged) {
            strip.fogged = true;
            strip.fog_inverse = r.fog_inverse;
            // A line over the depth is per integer unit of it, as the world programs count.
            strip.fog =
                {(r.fog_inverse ? 1.0f : 1.0f / renderer::world::kNear) * r.fog[0],
                 r.fog[1],
                 r.fog[2],
                 r.fog[3]};
            strip.fog_colour = r.fog_colour;
        }

        // A textured strip's image is kept once a tick, by its hash and pixels.
        if (!r.untextured && !r.frame_copy) {
            strip.image = kept_image(r.image);
        }

        // The strip's vertices, in recorded order.
        for (std::uint32_t k = 0; k < r.count; ++k) {
            const renderer::StripVertex& v = recording->strip_vertices[r.first + k];

            decoded.strip_vertices.push_back({v.x, v.y, v.z, v.s, v.t, v.rgba});
        }

        decoded.strips.push_back(strip);
    }

    // Marks where a World command puts the world in the 2D path, and the strips before it.
    void world_command() {
        // The first World command marks where the world goes.
        if (decoded.world_at == SIZE_MAX) {
            decoded.world_at = length;
        }

        // The strips before the world are counted once.
        if (!strips_at_world) {
            strips_at_world = decoded.strips.size();
        }
    }

    // Marks where the mobys of a list of their own (command `c`) go, and keeps them.
    void own_mobys_command(const renderer::FrameCommand& c) {
        // The first such command marks where those mobys go.
        if (decoded.mobys_at == SIZE_MAX) {
            decoded.mobys_at = length;
        }

        decoded.texture_mobys.push_back(
            {static_cast<std::uint32_t>(c.value),
             static_cast<std::uint32_t>(c.value >> 32) & 0xFFFFu,
             panel_width != 0 && panel_width < kPictureWidth}
        );
    }

    // Takes the motion of the water surface's textures that command `c` names.
    void water_motion(const renderer::FrameCommand& c) {
        // A motion the recording does not hold leaves the surface as it is.
        if (c.index >= recording->water_motions.size()) {
            return;
        }

        const renderer::WaterMotion& motion = recording->water_motions[c.index];

        uv_motion.enabled = true;
        uv_motion.amplitude = motion.amplitude;
        uv_motion.phase = motion.phase;
        uv_offsets = motion.offsets;
    }

    // Reads recorded command `c` where it falls in the 2D stream: the world's and the mobys' places,
    // the early effects' end, the strips' parent and the strips.
    void run_command(const renderer::FrameCommand& c) {
        // What the window reads of the command at this point of the 2D stream.
        // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the other commands place nothing here
        switch (c.op) {
            // Where the world goes in the 2D path.
            case renderer::FrameOp::World:
                world_command();
                break;
            // The world's mobys end the early effects.
            case renderer::FrameOp::WorldMobys:
                // Only the first such command ends them.
                if (!strips_after_early_effects) {
                    strips_after_early_effects = decoded.strips.size();
                }

                break;
            // The world's shrubs end the early effects once the world has begun.
            case renderer::FrameOp::WorldShrubs:
                // Only after the world has started.
                if (strips_at_world && !strips_after_early_effects) {
                    strips_after_early_effects = decoded.strips.size();
                }

                break;
            // A panel is drawn into from here.
            case renderer::FrameOp::TargetBegin:
                panel_width = c.width;

                // The first one says where the picture under a menu's mobys ends.
                if (decoded.first_panel == SIZE_MAX) {
                    decoded.first_panel = length;
                }

                break;
            // Back to the screen.
            case renderer::FrameOp::TargetEnd:
                panel_width = 0;
                break;
            // The moby whose effects the next strips follow.
            case renderer::FrameOp::EffectParent:
                previous_effect_parent = c.index;
                previous_effect_parent_position_only = (c.value & 1u) != 0;
                break;
            // The water surface the next strips draw, not moving until told.
            case renderer::FrameOp::WaterSurface:
                surface = c.index;
                uv_motion = {};
                uv_offsets = {};
                break;
            // How that surface's textures move.
            case renderer::FrameOp::WaterMotion:
                water_motion(c);
                break;
            // Mobys of a list of their own, drawn into a narrow frame (under
            // 512 wide) or anywhere.
            case renderer::FrameOp::Mobys:
                own_mobys_command(c);
                break;
            // A native strip.
            case renderer::FrameOp::Strip:
                native_strip(c);
                break;
            // Other commands place nothing in the 2D stream.
            default:
                break;
        }
    }

    // The recorded commands that go before `vif` offset `upto`: each a splice of the 2D stream at
    // its end so far, and what the window reads of the world, and the mobys there.
    void run_commands(std::size_t upto) {
        // Each recorded command placed at or before `upto`, and every dropped one, in order.
        while (recording != nullptr && next_command < command_vif.size()
               && (command_vif[next_command] <= upto
                   || command_vif[next_command] == renderer::kDropped)) {
            const auto index = static_cast<std::uint32_t>(next_command++);
            const renderer::FrameCommand& c = recording->commands[index];

            // A command dropped from the list is passed over.
            if (command_vif[index] == renderer::kDropped) {
                continue;
            }

            decoded.splices.push_back({length, index});

            run_command(c);
        }
    }

    // Reads the DIRECT of `imm` qwords at `at`, and moves `at` and the 2D path past it. False when
    // it runs past the list's end.
    bool read_direct(std::size_t& at, std::uint32_t imm) {
        const std::size_t size = std::size_t{imm == 0 ? 65536u : imm} * 16;

        // A DIRECT that runs past the list's end ends the walk.
        if (at + size > vif.size()) {
            return false;
        }

        length += size;
        at += size;

        return true;
    }

    // Reads the UNPACK `command` of `num` vectors to VU `imm` at `at`, and moves `at` past its data.
    void read_unpack(std::size_t& at, std::uint32_t command, std::uint32_t imm, std::uint32_t num) {
        const std::uint32_t vn = (command >> 2) & 3;
        const std::uint32_t vl = command & 3;
        const std::uint32_t bits = unpack_field_bits(vl);
        const std::uint32_t count = num == 0 ? 256 : num;
        const std::uint32_t components = vl == 3 ? 1 : vn + 1;

        const std::size_t size =
            ((static_cast<std::size_t>(count) * components * bits + 31) / 32) * 4;

        // Only while draw coverage records, and only when the data is all in the list.
        if (covering && at + size <= vif.size()) {
            draw_coverage::unpack(imm & 0x3FF, vn, vl, count, origin(at), {vif.data() + at, size});
        }

        at += size;
    }

    // Reads the VIF code at `at` and what it carries, and moves `at` past them. False when the
    // code runs past the list's end, which ends the walk.
    bool step(std::size_t& at) {
        run_commands(at);
        std::uint32_t code = 0;

        std::memcpy(&code, vif.data() + at, 4);
        at += 4;
        const std::uint32_t command = (code >> 24) & 0x7F;
        const std::uint32_t imm = code & 0xFFFF;
        const std::uint32_t num = (code >> 16) & 0xFF;

        // STMASK (0x20) carries one word.
        if (command == 0x20) {
            at += 4;
        } else if (command == 0x30 || command == 0x31) {
            // STROW and STCOL (0x30, 0x31) carry four words.
            at += 16;
        } else if (command == 0x4A) {
            // MPG (0x4A): a VU program of NUM double words (0 is 256), noted for the coverage
            // report.
            const std::size_t size = std::size_t{num == 0 ? 256u : num} * 8;

            // Only while draw coverage records, and only when the program is all in the list.
            if (covering && at + size <= vif.size()) {
                draw_coverage::program(imm, {vif.data() + at, size});
            }

            at += size;
        } else if (command == 0x50 || command == 0x51) {
            // DIRECT and DIRECTHL (0x50, 0x51): IMM qwords of GIF data (0 is 65536), kept for the
            // 2D path.
            // A DIRECT that runs past the list's end ends the walk.
            if (!read_direct(at, imm)) {
                return false;
            }
        } else if (command >= 0x60) {
            // UNPACK (0x60 and up): NUM vectors of VN+1 components of VL's width, into VU memory at
            // IMM.
            read_unpack(at, command, imm, num);
        } else if (covering && (command == 0x14 || command == 0x15 || command == 0x17)) {
            // MSCAL, MSCALF or MSCNT (0x14, 0x15, 0x17): the coverage report notes the start.
            draw_coverage::start(command, imm);
        }

        return true;
    }

    // Marks the strips from the world's start to the early effects' end to go before the mobys.
    void mark_early_effects() {
        // Keep the early effects below the scenery, including partially blended surface layers.
        if (strips_after_early_effects) {
            const std::size_t from = strips_at_world.value_or(0);

            // Mark only strips collected in this display list.
            const auto end = std::min(*strips_after_early_effects, decoded.strips.size());

            // Each strip from the world's start to the early effects' end goes before the mobys.
            for (std::size_t i = from; i < end; ++i) {
                decoded.strips[i].before_mobys = true;

                // A strip that chains depth writes it, so the scenery after it tests against it.
                if (decoded.strips[i].chain_depth) {
                    decoded.strips[i].state.depth_write = true;
                }
            }
        }
    }

    // Reads the strips of the recording, and what they are drawn with, in the order of their calls.
    // A strip recorded in a view of a split screen is that player's alone.
    void take_strips() {
        // The commands that place something else are the caller's.
        for (const renderer::FrameCommand& c : recording->commands) {
            // NOLINTNEXTLINE(clang-diagnostic-switch-enum): the other commands say nothing of a strip
            switch (c.op) {
                case renderer::FrameOp::ViewBegin:
                    view = c.index + 1;
                    break;
                case renderer::FrameOp::ViewEnd:
                    view = 0;
                    break;
                case renderer::FrameOp::EffectParent:
                case renderer::FrameOp::WaterSurface:
                case renderer::FrameOp::WaterMotion:
                case renderer::FrameOp::Strip:
                    run_command(c);
                    break;
                // Not a strip's.
                default:
                    break;
            }
        }
    }

    // Walks the whole list into `decoded`.
    void decode() {
        place_commands();

        std::size_t at = 0;

        // Each VIF code of the list, with what it carries (VIF codes: documented).
        while (at + 4 <= vif.size()) {
            // A code that runs past the list's end ends the walk.
            if (!step(at)) {
                break;
            }
        }

        run_commands(SIZE_MAX);
        mark_early_effects();
    }
};

}  // namespace

TickDisplayList capture_display_list(
    std::span<const std::uint8_t> ram, std::uint32_t chain, TickDisplayList earlier
) {
    TickDisplayList list = std::move(earlier);

    list.root =
        openrac_guest_ram_address_for_size(chain, static_cast<std::uint32_t>(ram.size())) & ~0xFu;

    ListCapture capture{ram, list, draw_coverage::armed()};
    // Every tag's address and where its data starts in `vif`: where the frame recorder's commands
    // anchored to it go (docs/port/FRAME_RECORDER.md, section 4).
    // The tags of the picture's earlier lists, already in `list`, place commands with this one's.
    capture.walk(chain);

    return list;
}

void walk_display_list(
    const TickDisplayList& list,
    const renderer::FrameRecording* recording,
    DecodedDisplayList& decoded
) {
    ListDecoder decoder(list, recording, decoded);

    decoder.decode();
}

void take_recorded_strips(const renderer::FrameRecording& recording, DecodedDisplayList& decoded) {
    const TickDisplayList none;
    ListDecoder decoder(none, &recording, decoded);

    decoder.take_strips();
}

}  // namespace openrac::frontend
