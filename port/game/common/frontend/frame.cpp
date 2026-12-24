// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// One tick of the windowed game, a slice of frontend/state.h: frame() and its steps, in the order
// it runs them. It reads the window's events, uses the world the game draws, reads the game's state
// and its camera, follows a scripted run (OPENRAC_TRACE, OPENRAC_CONTROL_FRAMES), logs and dumps
// what the switches ask for, poses the live mobys, lights the scene, keeps the tick (Kept) with
// its 2D path (direct_packets, the display list's direct GIF data), its effects and its quads, and
// draws the tick's own frame or leaves it to between (frontend/interpolation.cpp draws the kept
// tick). The game addresses it reads are rac1's until each game's profile answers them.
//
// Only the thread that opened the window runs it, once a tick, as with the state it reads
// (state.h).

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <format>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

#include "common/env.h"
#include "common/log.h"
#include "common/parallel.h"
#include "common/profiler.h"
#include "common/stats.h"
#include "debug_menu.h"
#include "debug_overlay.h"
#include "scene/gold_case_preview.h"
#include "scene/pickup_preview.h"
#include "scene/vendor_preview.h"
#ifdef OPENRAC_LIGHT_AUTHORING
#include "enhanced/lighting/object_lights.h"
#endif
#include "frontend.h"
#include "game/common/frontend/draw_coverage.h"
#include "game/common/frontend/effects_dump.h"
#include "game/common/frontend/energy_effects.h"
#include "game/common/frontend/geometry.h"
#include "game/common/frontend/hero_shadows.h"
#include "game/common/frontend/input_latency.h"
#include "game/common/frontend/list_stream.h"
#include "game/common/frontend/menu_layers.h"
#include "game/common/frontend/scenery_capture.h"
#include "game/common/frontend/state.h"
#include "game/common/frontend/view_mobys.h"
#include "game/common/frontend/water_interactions.h"
#include "game/common/moby_proc.h"
#include "mod_menu.h"
#include "mod_ui.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "options_menu.h"
#include "platform/performance_hint.h"
#include "platform/pump.h"
#include "renderer/direct/direct.h"
#include "renderer/effects/effects.h"
#include "renderer/effects/shadows.h"
#include "renderer/renderer.h"
#include "renderer/world/fog.h"
#include "scene/hero_shadow.h"
#include "scene/level_renderer.h"
#include "scene/moby_pose.h"
#include "scene/moby_shadow.h"
#include "scene/preview_transform.h"
#include "scene/visual_frame.h"

namespace openrac::frontend {

namespace {

// Bound consecutive omitted pictures so a heavily loaded game still presents regularly.
constexpr int kMostSkipped = 3;

// A range of frames, both ends included.
struct FrameRange {
    // The first frame of the range.
    std::uint64_t first = 0;
    // The last frame of the range.
    std::uint64_t last = 0;

    // Returns whether `frame` is in the range.
    [[nodiscard]] bool holds(std::uint64_t frame) const { return frame >= first && frame <= last; }
};

// Returns the range `var` names, N or N-M, read as std::strtoull reads each end; nothing when it is
// unset. For OPENRAC_DUMP_DRAWS and OPENRAC_FRAME_LOG.
std::optional<FrameRange> env_frames(env::Var var) {
    const std::optional<std::string> text = env_string(var);

    // The switch is unset.
    if (!text) {
        return std::nullopt;
    }

    // N alone is the range of one frame.
    // NOLINTNEXTLINE(misc-const-correctness): strtoull writes it through a char**
    char* end = nullptr;
    FrameRange range;

    range.first = std::strtoull(text->c_str(), &end, 10);
    range.last = *end == '-' ? std::strtoull(end + 1, nullptr, 10) : range.first;

    return range;
}

// Returns the 32-bit word at game address `at`, mirrors folded; 0 when it is past `ram`'s end.
std::uint32_t word_at(std::span<const std::uint8_t> ram, std::uint32_t at) {
    std::uint32_t w = 0;

    at = openrac_guest_ram_address_for_size(at, static_cast<std::uint32_t>(ram.size()));

    // A word past the end of the game's memory reads 0.
    if (at + 4 <= ram.size()) {
        std::memcpy(&w, ram.data() + at, 4);
    }

    return w;
}

// What the game is doing for the frame recorder's warnings: the level program loaded and the game's
// touch context (play, menu, a weapon's upgrade as "dialog", a scene), set by capture_2d_path
// before it walks the list. The dropped-anchor warning is told a few times in each of these, not
// 20 times a session: a session's first 20 were all spent on the front end and its movies, so a
// screen reached later (a weapon's upgrade) logged none whatever it dropped.
struct RecorderSituation {
    // The level program loaded, -1 for the boot program.
    int level = -1;
    // The game's touch context, "-" when it reports none.
    std::string context;

    // Two situations are the same when both fields are.
    bool operator==(const RecorderSituation&) const = default;
};

// The situation the recorder's warnings are told for now. Written and read on the game's thread
// (capture_2d_path, note_recorder_drops).
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the frame's free functions carry no state pointer (11.4)
RecorderSituation g_recorder_situation;

// Returns the situation the game is in now: the level program `level` and the game's touch context.
RecorderSituation recorder_situation(int level) {
    RecorderSituation s;

    s.level = level;
    s.context = "-";

    // A game that reports its touch context names it in the warnings.
    if (openrac_game_touch != nullptr) {
        const char* context = nullptr;
        const char* hints[OPENRAC_TOUCH_HINTS_MAX] = {};

        // A context with no name keeps "-".
        if (openrac_game_touch(&context, hints) >= 0 && context != nullptr && *context != '\0') {
            s.context = context;
        }
    }

    return s;
}

// Whether the dropped-anchor warning is told now: at most kTimes in a row of frames in one
// situation; a new situation is told again.
bool tell_dropped_anchors() {
    constexpr int kTimes = 5;
    static RecorderSituation told_for{-2, {}};
    static int left = 0;

    // A new situation is told again from the start.
    if (!(g_recorder_situation == told_for)) {
        told_for = g_recorder_situation;
        left = kTimes;
    }

    // The warnings for this situation are spent.
    if (left <= 0) {
        return false;
    }

    --left;

    return true;
}

// An effect quad's marker in the DIRECT data (openrac_game_effect_quad_marker) and the first
// context's TEST and ZBUF in effect there; zbuf_seen when the list had set ZBUF by then.
using QuadMark = DecodedDisplayList::QuadMark;

// Logs the first commands of `recording`, each with the tag it was placed at (`places`) or why it
// was dropped; `tags` are the tags the walk reached.
void log_command_places(
    const renderer::FrameRecording& recording,
    std::span<const std::uint32_t> tags,
    std::span<const std::size_t> places
) {
    // A malformed recording can contain many commands; the first eight bound each warning's detail.
    constexpr std::size_t kMostDetails = 8;

    // The first kMostDetails commands, each placed or dropped.
    for (std::size_t n = 0; n < std::min(places.size(), kMostDetails); ++n) {
        const renderer::FrameCommand& command = recording.commands[n];

        // Report surviving commands too, so a partial match identifies its successful anchor.
        if (places[n] != renderer::kDropped) {
            log::warn(
                "frame recorder: command {} {} anchor {:08x} at tag {}",
                n,
                renderer::frame_op_name(command.op),
                command.anchor,
                places[n]
            );
            continue;
        }

        const char* reason = "inherits dropped predecessor";

        // An anchor can be missing entirely or already behind the forward-only search cursor.
        if (command.anchor != 0) {
            const bool found = std::find(tags.begin(), tags.end(), command.anchor) != tags.end();

            reason = found ? "tag only before preceding placement" : "no tag reached";
        }

        log::warn(
            "frame recorder: command {} {} anchor {:08x} dropped: {}",
            n,
            renderer::frame_op_name(command.op),
            command.anchor,
            reason
        );
    }
}

// Reports actual placement drops, including anchors that exist only earlier in walk order.
void note_recorder_drops(
    const renderer::FrameRecording& recording,
    std::span<const std::uint32_t> tags,
    std::span<const std::size_t> places,
    std::uint32_t chain
) {
    const std::size_t dropped =
        static_cast<std::size_t>(std::count(places.begin(), places.end(), renderer::kDropped));
    stats::gauge("recorder anchors missed", static_cast<double>(dropped));

    // Told as the dropped anchors are (tell_dropped_anchors): a few in a row in each level and game
    // context, so that a screen reached late in a session is still told.
    if (dropped == 0 || !tell_dropped_anchors()) {
        return;
    }

    log::warn(
        "frame recorder: {} of {} commands dropped (chain {:08x}, recording {}, {} tags; frame {}, "
        "level {}, {})",
        dropped,
        recording.commands.size(),
        chain,
        recording.serial,
        tags.size(),
        g->index,
        g_recorder_situation.level,
        g_recorder_situation.context
    );

    // The commands' detail only for a situation's first drop: those told after it in the same
    // situation are mostly the same list sent again.
    static RecorderSituation detailed_for{-2, {}};

    // A situation already detailed is told without the detail.
    if (g_recorder_situation == detailed_for) {
        return;
    }

    detailed_for = g_recorder_situation;

    log_command_places(recording, tags, places);
}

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

// OPENRAC_UI_RESIDUAL: logs the fixed packet a REF or REFS tag at `tag_at` sends (`qwc` quadwords
// at `addr`), each packet once.
void note_ui_residual_ref(std::uint32_t tag_at, std::uint32_t addr, std::uint32_t qwc) {
    // OPENRAC_UI_RESIDUAL: each fixed packet the list refers to is logged once.
    if (env::flag(env::Var::UiResidual)) {
        // OPENRAC_UI_RESIDUAL: each fixed packet the list refers to, once, so the
        // game's routine that sent it can be found by its address.
        static std::vector<std::uint64_t> noted_refs;
        const std::uint64_t key = (static_cast<std::uint64_t>(addr) << 16) | qwc;

        // Each packet once, at most 600 in a run.
        if (std::find(noted_refs.begin(), noted_refs.end(), key) == noted_refs.end()
            && noted_refs.size() < 600) {
            noted_refs.push_back(key);
            log::info(
                "ui residual ref: tag at {:#x} sends {:#x} ({} quadwords)", tag_at, addr, qwc
            );
        }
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

    // Appends the data of `tag` at `tag_at` and returns the next tag's address, 0 when the chain
    // ends. `after` is the address right after the tag.
    std::uint32_t follow(const ChainTag& tag, std::uint32_t tag_at, std::uint32_t after) {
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
                note_ui_residual_ref(tag_at, addr, qwc);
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
        for (int steps = 0; tag_at != 0 && steps < 20000; ++steps) {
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

            tag_at = follow(tag, tag_at, after);
        }
    }
};

// Captures the display list at `chain`, after the `earlier` lists of the last picture, as one VIF
// stream with each tag's address and offset.
//
// The GIF data a frame's display list sends straight to the GS (VIF DIRECT): the 2D path (HUD,
// menus, text, fades). The chain is followed as the DMA controller follows a source chain (the
// tag's upper half goes to VIF, as the game's lists are sent with TTE), and the VIF codes that feed
// VU1 (UNPACK, MPG and the rest) are stepped over by their sizes: what VU1 draws, the world, has
// renderers of its own.
TickDisplayList capture_display_list(
    std::span<const std::uint8_t> ram, std::uint32_t chain, std::span<const std::uint32_t> earlier
) {
    TickDisplayList list;

    list.root =
        openrac_guest_ram_address_for_size(chain, static_cast<std::uint32_t>(ram.size())) & ~0xFu;

    ListCapture capture{ram, list, draw_coverage::armed()};
    // Every tag's address and where its data starts in `vif`: where the frame recorder's commands
    // anchored to it go (docs/port/FRAME_RECORDER.md, section 4).
    // The lists of the picture sent before this one (program/picture_lists.h), then this one,
    // walked into one stream in that order: the tags of all of them place the recording's commands.
    std::vector<std::uint32_t> roots(earlier.begin(), earlier.end());

    roots.push_back(chain);

    // Each list, the earlier ones first.
    for (const std::uint32_t root : roots) {
        capture.walk(root);
    }

    return list;
}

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

// Returns the bits a pixel of GS format `psm` takes in an image transfer: 32 for PSMCT32 and
// any format not listed (documented: the GS's pixel storage modes).
std::uint32_t transfer_pixel_bits(std::uint32_t psm) {
    // The formats an image in the list is sent in.
    switch (psm) {
        case 0x00:  // PSMCT32
            return 32;
        case 0x01:  // PSMCT24
            return 24;
        case 0x02:  // PSMCT16
        case 0x0A:  // PSMCT16S
            return 16;
        case 0x13:  // PSMT8
            return 8;
        case 0x14:  // PSMT4
            return 4;
        // Any other format is read as 32 bits a pixel.
        default:
            return 32;
    }
}

// The state direct_packets keeps while it walks one captured list, and the steps it reads the
// list with. Made and dropped by one call of direct_packets, on the thread that calls it.
struct ListDecoder {
    // The GS registers the strips are drawn with, as the DIRECT data before them leaves them (A+D
    // writes), and the strip being unpacked: its GIF tag at VU address 0, then ST (V2-32) at 1,
    // RGBA (V4-8) at 2 and positions (V3-32) at 3, drawn by an MSCAL (func_L00_001FDE48's packet).
    // The GS keeps two contexts of TEX0, TEX1, CLAMP, ALPHA and TEST: a strip whose PRIM has CTXT
    // set is drawn with the second (Oltanis's ice draws its second layer so, another texture
    // blended half over the first).
    struct Context {
        // The context's TEX0, TEX1, CLAMP, ALPHA, TEST and ZBUF as last written (ALPHA from 0x44
        // until set).
        std::uint64_t tex0 = 0;
        std::uint64_t tex1 = 0;
        std::uint64_t clamp = 0;
        std::uint64_t alpha = 0x44;
        std::uint64_t test = 0;
        std::uint64_t zbuf = 0;
        // True once the list has set ZBUF.
        bool zbuf_seen = false;
    };

    // The list walked, read only; direct_packets's caller owns it and its parts below.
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
    // The 2D path's GIF packets, in `decoded`.
    std::vector<std::uint8_t>& gif;
    // Whether the coverage report records what the list starts and unpacks.
    const bool covering = draw_coverage::armed();
    // The recording this list was built with, and where each of its commands goes in `vif`.
    std::vector<std::size_t> command_vif;
    // The next recorded command to run.
    std::size_t next_command = 0;

    std::array<Context, 2> contexts{};  // The GS's two contexts.
    std::uint64_t reg_prim = 0;         // PRIM as last written.
    std::uint64_t reg_fogcol = 0;       // FOGCOL as last written.
    bool strip_context = false;         // The strip's PRIM has CTXT set.
    // Scoped parent of vertices in a display list produced one tick before the captured mobys.
    std::uint32_t previous_effect_parent = 0;
    // The parent moves the strip by its position alone.
    bool previous_effect_parent_position_only = false;
    // The fog line the liquid grid's packet gives the strip program (build_interpolated_dma_packet,
    // func_L02_002A52D0, unpacks it to VU addresses 0x3AC to 0x3AF): the view context's fog_mul
    // (0x3AC.w), screen_bias with fog_add in w (0x3AE), then the far and near F (0x3AF.x, .y).
    // A strip whose GIF tag turns the GS fog on gets F per vertex from it, as the world programs
    // compute theirs (renderer/world/fog.h). Bit i of vu_fog_set: VU address 0x3AC + i unpacked.
    std::array<std::uint32_t, 16> vu_fog{};
    // The fog terms unpacked, a bit each.
    unsigned vu_fog_set = 0;
    // The strip program's clip matrix (GameProfile::strip_cut_program): VU addresses 0x3A8 to
    // 0x3AB as unpacked (bit i: 0x3A8 + i), and the copy its load entry last read into registers.
    const std::optional<host::GameProfile::StripCutProgram> cut_program =
        g->render.profile->strip_cut_program();
    std::array<float, 16> vu_clip{};                      // The clip planes unpacked.
    unsigned vu_clip_set = 0;                             // The clip planes unpacked, a bit each.
    std::optional<std::array<float, 16>> vu_clip_loaded;  // The clip its load entry last read.

    bool strip_fog = false;                    // The strip's PRIM turns the GS fog on.
    bool strip_blend_disabled = false;         // The strip's tag clears PRIM.ABE.
    const std::uint8_t* strip_st = nullptr;    // Its texture coordinates, in `vif`.
    const std::uint8_t* strip_rgba = nullptr;  // Its colours, in `vif`.
    const std::uint8_t* strip_xyz = nullptr;   // Its positions, in `vif`.
    std::uint32_t strip_count = 0;             // Its vertices, from its GIF tag.
    bool strip_tag = false;                    // A strip's GIF tag was unpacked.
    std::uint32_t surface = 0;                 // The water surface the next strips draw.

    renderer::EffectUvMotion uv_motion{};  // The water surface's UV motion.
    std::array<float, 4> uv_offsets{};     // The two textures' UV offsets.
    bool second_texture = false;           // The strip draws the surface's second texture.
    // The images sent through the DIRECT data (BITBLTBUF, TRXREG, then IMAGE data), latest per
    // destination block: a strip takes the ones at its TEX0's blocks.
    std::uint64_t reg_bitbltbuf = 0;
    // TRXREG as last written.
    std::uint64_t reg_trxreg = 0;
    // The images by destination block.
    std::unordered_map<std::uint32_t, renderer::ImageUpload> images;
    // The image the open transfer fills, in `images`; null for none.
    renderer::ImageUpload* filling = nullptr;
    // The open transfer's size in bytes.
    std::size_t filling_bytes = 0;
    // Each context's FRAME width in pixels, as the list sets it (the picture's until it does).
    std::array<std::uint32_t, 2> frame_width{512, 512};
    std::size_t image_left = 0;  // IMAGE data a tag announced that runs on into the next DIRECT
    // The scenery markers bracket the strips drawn before the native shrub or moby pass.
    std::optional<std::size_t> strips_at_world;
    // The strips before the first scenery marker.
    std::optional<std::size_t> strips_after_early_effects;
    std::size_t direct_at = 0;  // where the DIRECT being read starts in the 2D data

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
          gif(decoded.packets) {}

    // Writes the walked VIF stream to the file OPENRAC_DUMP_VIF names, if any.
    void dump_vif() const {
        // OPENRAC_DUMP_VIF=FILE: the walked VIF stream, written as it is.
        if (const std::optional<std::string> dump = env_string(env::Var::DumpVif)) {
            // A file that cannot be made is left unwritten, without a word.
            // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): closed two lines down
            if (std::FILE* f = std::fopen(dump->c_str(), "wb")) {
                std::fwrite(vif.data(), 1, vif.size(), f);
                std::fclose(f);  // NOLINT(cppcoreguidelines-owning-memory): opened above
            }
        }
    }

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

    // Opens the image transfer that BITBLTBUF and TRXREG describe, the latest for its block.
    void start_image() {
        const auto transfer = renderer::gs::Bitbltbuf::decode(reg_bitbltbuf);
        renderer::ImageUpload image;

        image.dbp = transfer.dbp;
        image.dbw = transfer.dbw;
        image.dpsm = transfer.dpsm;
        image.generated = transfer.generated;
        image.width = static_cast<std::uint32_t>(reg_trxreg & 0xFFF);
        image.height = static_cast<std::uint32_t>((reg_trxreg >> 32) & 0xFFF);
        const std::uint32_t bits = transfer_pixel_bits(image.dpsm);

        filling_bytes = static_cast<std::size_t>(image.width) * image.height * bits / 8;
        renderer::ImageUpload& slot = images[image.dbp];

        slot = std::move(image);
        filling = &slot;
    }

    // Reads one field of the water surface's UV motion from its marker word `value`.
    void read_uv_motion_field(std::uint64_t value) {
        const auto field = static_cast<unsigned>((value >> 32) & 0xFFFF);
        const auto bits = static_cast<std::uint32_t>(value);

        // Field 0 is the amplitude, 1 the phase, 2-5 the two textures'
        // offsets.
        if (field == 0) {
            uv_motion.enabled = true;
            uv_motion.amplitude = std::bit_cast<float>(bits);
        } else if (field == 1) {
            uv_motion.phase = bits;
        } else if (field < 6) {
            uv_offsets[field - 2] = std::bit_cast<float>(bits);
        }
    }

    // Reads a NOP write's word `value`: the port's markers (world, scenery passes, mobys, effect
    // quads, water surfaces and their UV motion, the parent of the next strips).
    void read_marker(std::uint64_t value) {
        // Only explicitly attached strips follow a delayed parent transform.
        if ((value >> 48) == OPENRAC_PREVIOUS_EFFECT_PARENT_MARKER) {
            previous_effect_parent = static_cast<std::uint32_t>(value);
            previous_effect_parent_position_only =
                (value & OPENRAC_PREVIOUS_EFFECT_PARENT_POSITION_ONLY) != 0;
        }

        // The world's marker begins the world's strips.
        if ((value >> 48) == renderer::GifInterpreter::kWorldMarker && !strips_at_world) {
            strips_at_world = decoded.strips.size();
        }

        const std::uint64_t marker = value >> 48;
        const bool shrubs_started = marker == OPENRAC_WORLD_SHRUBS_MARKER && strips_at_world;

        // The first scenery marker closes the early effects pass.
        if (!strips_after_early_effects
            && (shrubs_started || marker == OPENRAC_WORLD_MOBYS_MARKER)) {
            strips_after_early_effects = decoded.strips.size();
        }

        // A moby marker.
        if ((value >> 48) == renderer::GifInterpreter::kMobyMarker) {
            // Mobys drawn while the frame is a buffer narrower than the
            // picture go into a texture (the cockpit screen's Fizzwidget,
            // 256 x 256 at page 0x1DF), whatever their camera's field of view.
            decoded.texture_mobys.push_back(
                {static_cast<std::uint32_t>(value),
                 static_cast<std::uint32_t>(value >> 32) & 0xFFFFu,
                 frame_width[(reg_prim >> 9) & 1] < 512}
            );
        }

        // An effect quad's marker, a water surface (0x5754) or one of its UV
        // motion fields (0x5755).
        if ((value >> 48) == OPENRAC_EFFECT_QUAD_MARKER) {
            decoded.quad_marks.push_back(
                {static_cast<std::uint32_t>(value),
                 contexts[0].test,
                 contexts[0].zbuf,
                 contexts[0].zbuf_seen}
            );
        } else if ((value >> 48) == 0x5754) {
            // A water surface's id (host water.c's marker).
            surface = static_cast<std::uint32_t>(value);
            uv_motion = {};
            uv_offsets = {};
        } else if ((value >> 48) == 0x5755) {
            // One field of the water surface's UV motion.
            read_uv_motion_field(value);
        }
    }

    // Sets the register `reg` of one of the GS's two contexts to `value`; other registers do not
    // change what the strips are drawn with.
    void set_context_register(std::uint64_t reg, std::uint64_t value) {
        // The context registers, each with the first context's number and the second's after it
        // (documented: the GS manual's register numbers).
        switch (reg) {
            // TEX0 of each context.
            case 0x06:
            case 0x07:
                contexts[reg - 0x06].tex0 = value;
                break;
            // CLAMP of each context.
            case 0x08:
            case 0x09:
                contexts[reg - 0x08].clamp = value;
                break;
            // TEX1 of each context.
            case 0x14:
            case 0x15:
                contexts[reg - 0x14].tex1 = value;
                break;
            // ALPHA of each context.
            case 0x42:
            case 0x43:
                contexts[reg - 0x42].alpha = value;
                break;
            // TEST of each context.
            case 0x47:
            case 0x48:
                contexts[reg - 0x47].test = value;
                break;
            // ZBUF of each context.
            case 0x4E:
            case 0x4F:
                contexts[reg - 0x4E].zbuf = value;
                contexts[reg - 0x4E].zbuf_seen = true;
                break;
            // FRAME of each context: its width in 64-pixel units.
            case 0x4C:
            case 0x4D:
                frame_width[reg - 0x4C] = static_cast<std::uint32_t>((value >> 16) & 0x3F) * 64;

                // A FRAME away from the draw buffer (page 0) and the display buffer (page
                // 0x70): the first render to a texture.
                if (decoded.first_offscreen == SIZE_MAX && (value & 0x1FF) != 0
                    && (value & 0x1FF) != 0x70) {
                    decoded.first_offscreen = direct_at;
                }

                break;
            // Other registers do not change what the strips are drawn with.
            default:
                break;
        }
    }

    // Sets the GS register an A+D write names (`address`) to `value`, as the strips read them.
    void set_register(std::uint64_t value, std::uint64_t address) {
        // The GS register the A+D write sets (documented: the GS manual's register
        // numbers).
        switch (address & 0xFF) {
            // NOP: the port's markers.
            case 0x7F:
                read_marker(value);
                break;
            // BITBLTBUF: where the next image goes.
            case 0x50:
                reg_bitbltbuf = value;
                break;
            // TRXREG: the next image's size.
            case 0x52:
                reg_trxreg = value;
                break;
            // TRXDIR: the transfer starts.
            case 0x53:
                // Only a transfer from the host (XDIR 0) carries an image in the list.
                if ((value & 3) == 0) {
                    start_image();
                }

                break;
            // PRIM.
            case 0x00:
                reg_prim = value;
                break;
            // FOGCOL.
            case 0x3D:
                reg_fogcol = value;
                break;
            // The registers each context has, and those that do not change the strips.
            default:
                set_context_register(address & 0xFF, value);
                break;
        }
    }

    // Reads a PACKED tag's data (`nloop` times `nreg` qwords, descriptors in `hi`) from `p` in the
    // DIRECT's bytes `direct`, and moves `p` past what it read.
    void read_packed(
        std::span<const std::uint8_t> direct,
        std::size_t& p,
        std::uint64_t hi,
        std::uint32_t nloop,
        std::uint32_t nreg
    ) {
        const std::uint8_t* d = direct.data();
        const std::size_t size = direct.size();

        // Each qword, until the tag's data or the DIRECT ends.
        for (std::uint32_t i = 0; i < nloop * nreg && p + 16 <= size; ++i, p += 16) {
            // Only A+D writes (descriptor 0xE) set a register.
            if (((hi >> (4 * (i % nreg))) & 0xF) != 0xE) {
                continue;
            }

            std::uint64_t value = 0;
            std::uint64_t address = 0;

            std::memcpy(&value, d + p, 8);
            std::memcpy(&address, d + p + 8, 8);

            set_register(value, address);
        }
    }

    // Reads an IMAGE tag's `nloop` qwords from `p` in the `size` bytes at `d` into the open
    // transfer, and moves `p` past them.
    void read_image_data(
        const std::uint8_t* d, std::size_t size, std::size_t& p, std::uint32_t nloop
    ) {
        const std::size_t bytes = std::min(static_cast<std::size_t>(nloop) * 16, size - p);
        // Image data runs on into the next DIRECT only for a transfer the game opened (as
        // the direct renderer reads it): without one this is not GIF data, and the next
        // DIRECT is read from its first tag.
        const bool open = filling != nullptr && filling->data.size() < filling_bytes;

        image_left = open ? static_cast<std::size_t>(nloop) * 16 - bytes : 0;

        // An open transfer takes the image data until the transfer's size is reached.
        if (open) {
            const std::size_t take = std::min(bytes, filling_bytes - filling->data.size());

            filling->data.insert(filling->data.end(), d + p, d + p + take);
        }

        p += bytes;
    }

    // Hands the start of a DIRECT's `size` bytes at `d` to the image transfer the last DIRECT left
    // open. Returns the bytes it took.
    std::size_t continue_image(const std::uint8_t* d, std::size_t size) {
        std::size_t p = 0;

        // IMAGE data the last DIRECT announced comes first.
        if (image_left > 0) {
            const std::size_t bytes = std::min(image_left, size);

            // An open transfer takes the data until the transfer's size is reached.
            if (filling != nullptr && filling->data.size() < filling_bytes) {
                const std::size_t take = std::min(bytes, filling_bytes - filling->data.size());

                filling->data.insert(filling->data.end(), d, d + take);
            }

            image_left -= bytes;
            p = bytes;
        }

        return p;
    }

    // Reads one DIRECT's GIF data (`size` bytes at `d`) for the registers, markers and images.
    void track_direct(const std::uint8_t* d, std::size_t size) {
        std::size_t p = continue_image(d, size);

        // Each GIF tag of the DIRECT, with its data.
        while (p + 16 <= size) {
            std::uint64_t lo = 0;
            std::uint64_t hi = 0;

            std::memcpy(&lo, d + p, 8);
            std::memcpy(&hi, d + p + 8, 8);
            p += 16;
            const std::uint32_t nloop = static_cast<std::uint32_t>(lo & 0x7FFF);
            const std::uint32_t flg = static_cast<std::uint32_t>((lo >> 58) & 3);

            const std::uint32_t nreg = static_cast<std::uint32_t>((lo >> 60) & 0xF) == 0
                                           ? 16
                                           : static_cast<std::uint32_t>((lo >> 60) & 0xF);

            // PACKED (FLG 0): NLOOP times NREG qwords, each written to the register its descriptor
            // names.
            if (flg == 0) {
                read_packed({d, size}, p, hi, nloop, nreg);
            } else if (flg == 1) {
                // REGLIST (FLG 1): NLOOP times NREG double words, packed two to a qword.
                p += ((static_cast<std::size_t>(nloop) * nreg + 1) / 2) * 16;
            } else {
                // IMAGE (FLG 2 and 3): NLOOP qwords of image data.
                read_image_data(d, size, p, nloop);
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
            || (!r.untextured && r.image >= recording->images.size())) {
            return;
        }

        renderer::EffectStrip strip;

        strip.first = static_cast<std::uint32_t>(decoded.strip_vertices.size());
        strip.count = r.count;
        strip.native = true;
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

        // A strip the game's VU program cuts keeps the clip planes loaded.
        if (r.game_cut && vu_clip_loaded) {
            strip.vu_cut = true;
            strip.vu_clip = *vu_clip_loaded;
        }

        // A fogged strip carries the fog as recorded.
        if (r.fogged) {
            strip.fogged = true;
            strip.fog = {(1.0f / renderer::world::kNear) * r.fog[0], r.fog[1], r.fog[2], r.fog[3]};
            strip.fog_colour = r.fog_colour;
        }

        // A textured strip's image is kept once a tick, by its hash and pixels.
        if (!r.untextured) {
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
        if (decoded.world_marker == SIZE_MAX) {
            decoded.world_marker = gif.size();
        }

        // The strips before the world are counted once.
        if (!strips_at_world) {
            strips_at_world = decoded.strips.size();
        }
    }

    // Marks where the mobys of a list of their own (command `c`) go, and keeps them.
    void own_mobys_command(const renderer::FrameCommand& c) {
        // The first such command marks where those mobys go.
        if (decoded.moby_marker == SIZE_MAX) {
            decoded.moby_marker = gif.size();
        }

        decoded.texture_mobys.push_back(
            {static_cast<std::uint32_t>(c.value),
             static_cast<std::uint32_t>(c.value >> 32) & 0xFFFFu,
             frame_width[(reg_prim >> 9) & 1] < 512}
        );
    }

    // Reads recorded command `c` where it falls in the 2D stream: the world's and the mobys' places,
    // the early effects' end, the strips' parent, native strips and effect quad markers.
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
                // Only after the world has started, as OPENRAC_WORLD_SHRUBS_MARKER's.
                if (strips_at_world && !strips_after_early_effects) {
                    strips_after_early_effects = decoded.strips.size();
                }

                break;
            // The moby whose effects the next strips follow.
            case renderer::FrameOp::EffectParent:
                previous_effect_parent = c.index;
                previous_effect_parent_position_only = (c.value & 1u) != 0;
                break;
            // Mobys of a list of their own, drawn at their marker into a narrow frame (under
            // 512 wide) or anywhere.
            case renderer::FrameOp::Mobys:
                own_mobys_command(c);
                break;
            // A native strip.
            case renderer::FrameOp::Strip:
                native_strip(c);
                break;
            // An effect quad's marker, with the GS test and depth state in effect now.
            case renderer::FrameOp::EffectQuad:
                decoded.quad_marks.push_back(
                    {c.index, contexts[0].test, contexts[0].zbuf, contexts[0].zbuf_seen}
                );
                break;
            // Other commands place nothing in the 2D stream.
            default:
                break;
        }
    }

    // The recorded commands that go before `vif` offset `upto`: each a splice of the 2D stream at
    // its end so far, and what the window reads of the world, the mobys and the effect quads there
    // (as it read the markers the host C wrote into the list).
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

            decoded.splices.push_back({gif.size(), index});

            run_command(c);
        }
    }

    // Notes where the world's marker and the first moby marker fall in the 2D data: a DIRECT of
    // `imm` qwords at `at` that is one A+D write to the NOP register.
    void note_direct_markers(std::size_t at, std::uint32_t imm) {
        // A marker is one PACKED A+D write: a DIRECT of two qwords, the GIF tag and the write.
        if (imm != 2) {
            return;
        }

        std::uint64_t value = 0;
        std::uint64_t address = 0;

        std::memcpy(&value, vif.data() + at + 16, 8);
        std::memcpy(&address, vif.data() + at + 24, 8);

        // Only an A+D write to the NOP register (0x7F) carries a marker word.
        if ((address & 0xFF) != 0x7F) {
            return;
        }

        // The world's marker (renderer::GifInterpreter::kWorldMarker): one PACKED A+D write to
        // the NOP register, put where the game's terrain pass runs.
        if (decoded.world_marker == SIZE_MAX
            && (value >> 48) == renderer::GifInterpreter::kWorldMarker) {
            decoded.world_marker = direct_at;
        }

        // The first moby marker (renderer::GifInterpreter::kMobyMarker): where the game drew
        // mobys of a list of their own (GameProfile::own_mobys_split_the_2d).
        if (decoded.moby_marker == SIZE_MAX
            && (value >> 48) == renderer::GifInterpreter::kMobyMarker) {
            decoded.moby_marker = direct_at;
        }
    }

    // Keeps the DIRECT of `imm` qwords at `at` for the 2D path and reads it, and moves `at` past
    // it. False when it runs past the list's end.
    bool read_direct(std::size_t& at, std::uint32_t imm) {
        const std::size_t size = std::size_t{imm == 0 ? 65536u : imm} * 16;

        // A DIRECT that runs past the list's end ends the walk.
        if (at + size > vif.size()) {
            return false;
        }

        // Each DIRECT's data stays a DIRECT of its own (NOP NOP NOP DIRECT, then the data), so
        // the direct renderer reads every one from its first tag.
        const std::uint32_t head[4] = {0, 0, 0, 0x50000000u | (imm & 0xFFFF)};

        direct_at = gif.size();

        note_direct_markers(at, imm);

        gif.insert(
            gif.end(),
            reinterpret_cast<const std::uint8_t*>(head),
            reinterpret_cast<const std::uint8_t*>(head) + sizeof(head)
        );
        gif.insert(gif.end(), vif.data() + at, vif.data() + at + size);
        track_direct(vif.data() + at, size);
        at += size;

        return true;
    }

    // Notes the strip parts an UNPACK of `count` V`vn`-`vl` vectors to VU `address` holds: the
    // strip's GIF tag, its coordinates, colours or positions, at `data`.
    void note_strip_unpack(
        std::uint32_t address,
        std::uint32_t vn,
        std::uint32_t vl,
        std::uint32_t count,
        const std::uint8_t* data
    ) {
        // A V4-32 of one qword at address 0 is a strip's GIF tag.
        if (vn == 3 && vl == 0 && count == 1 && address == 0) {
            // A strip's GIF tag: a triangle strip (PRIM 4) of NLOOP vertices.
            std::uint64_t tag = 0;

            std::memcpy(&tag, data, 8);
            strip_tag = ((tag >> 47) & 7) == 4 && (tag & 0x7FFF) >= 3;
            strip_count = static_cast<std::uint32_t>(tag & 0x7FFF);
            second_texture = ((tag >> 56) & 1) != 0;
            // PRIM's FGE (bit 5): the tag's PRIM when PRE is set, else the register's.
            const std::uint64_t prim = ((tag >> 46) & 1) != 0 ? tag >> 47 : reg_prim;

            strip_fog = ((prim >> 5) & 1) != 0;
            strip_context = ((prim >> 9) & 1) != 0;
            strip_blend_disabled = ((tag >> 46) & 1) != 0 && ((prim >> 6) & 1) == 0;
            strip_st = strip_rgba = strip_xyz = nullptr;
        } else if (strip_tag && address == 1 && vn == 1 && vl == 0 && count == strip_count) {
            // The strip's texture coordinates (V2-32 at 1).
            strip_st = data;
        } else if (strip_tag && address == 2 && vn == 3 && vl == 2 && count == strip_count) {
            // Its colours (V4-8 at 2).
            strip_rgba = data;
        } else if (strip_tag && address == 3 && vn == 2 && vl == 0 && count == strip_count) {
            // Its positions (V3-32 at 3).
            strip_xyz = data;
        }
    }

    // Keeps the fog terms and clip planes among `count` V4-32 qwords unpacked to VU `address` from
    // `data`.
    void keep_vu_terms(std::uint32_t address, std::uint32_t count, const std::uint8_t* data) {
        // Each qword unpacked, at its VU address.
        for (std::uint32_t q = 0; q < count; ++q) {
            const std::uint32_t at_vu = (address + q) & 0x3FF;

            // VU addresses 0x3AC-0x3AF hold the fog terms (assumed).
            if (at_vu >= 0x3AC && at_vu <= 0x3AF) {
                const std::uint32_t i = at_vu - 0x3AC;

                std::memcpy(
                    &vu_fog[static_cast<std::size_t>(i) * 4],
                    data + static_cast<std::size_t>(q) * 16,
                    16
                );
                vu_fog_set |= 1u << i;
            }

            // VU addresses 0x3A8-0x3AB hold the clip planes the cutting program reads
            // (assumed).
            if (cut_program && at_vu >= 0x3A8 && at_vu <= 0x3AB) {
                const std::uint32_t i = at_vu - 0x3A8;

                std::memcpy(
                    &vu_clip[static_cast<std::size_t>(i) * 4],
                    data + static_cast<std::size_t>(q) * 16,
                    16
                );
                vu_clip_set |= 1u << i;
            }
        }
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

        // Data that runs past the list's end is not read.
        if (at + size <= vif.size()) {
            const std::uint32_t address = imm & 0x3FF;
            const std::uint8_t* data = vif.data() + at;

            note_strip_unpack(address, vn, vl, count, data);

            // V4-32 data may hold the fog terms or the clip planes the VU program reads.
            if (vn == 3 && vl == 0) {
                keep_vu_terms(address, count, data);
            }
        }

        at += size;
    }

    // Gives `strip` the GS fog when its tag turns fog on and the strip program's fog terms are set.
    void fog_strip(renderer::EffectStrip& strip) const {
        static const bool& strip_fog_off = stats::probe(
            "OPENRAC_STRIP_FOG_OFF", "reference: the effect strips drawn without the GS fog"
        );

        // A fogging strip, with fog terms 0, 2 and 3 set (mask 0xD), unless the switch
        // turns fog off.
        if (strip_fog && (vu_fog_set & 0xD) == 0xD && !strip_fog_off) {
            // UpdateViewContext's terms (renderer/world/fog.h): the slope per integer unit
            // is fog_mul over the near plane, the offset fog_add.
            const float fog_mul = std::bit_cast<float>(vu_fog[3]);

            strip.fogged = true;
            strip.fog =
                {(1.0f / renderer::world::kNear) * fog_mul,
                 std::bit_cast<float>(vu_fog[11]),
                 std::bit_cast<float>(vu_fog[12]),
                 std::bit_cast<float>(vu_fog[13])};
            strip.fog_colour = static_cast<std::uint32_t>(reg_fogcol & 0xFFFFFF);
        }
    }

    // Adds the images the list uploaded to the palette and texture blocks of `gs`'s TEX0 to the
    // tick's uploads, as `strip`'s.
    void strip_uploads(renderer::EffectStrip& strip, const Context& gs) {
        const std::uint32_t tbp = static_cast<std::uint32_t>(gs.tex0 & 0x3FFF);
        const std::uint32_t cbp = static_cast<std::uint32_t>((gs.tex0 >> 37) & 0x3FFF);

        // The strip's palette and texture blocks, whose uploads it needs.
        for (const std::uint32_t block : {cbp, tbp}) {
            auto found = images.find(block);

            // A block the list uploaded goes with the strip.
            if (found != images.end() && found->second.data.size() > 0) {
                // The first upload of the strip marks where its uploads start.
                if (strip.uploads < 0) {
                    strip.uploads = static_cast<int>(decoded.uploads.size());
                }

                decoded.uploads.push_back(found->second);
                strip.upload_count++;
            }
        }
    }

    // Adds the unpacked strip's vertices to the tick's.
    void unpacked_vertices() {
        // Each vertex: 12 bytes of position, 8 of coordinates and 4 of colour.
        for (std::uint32_t k = 0; k < strip_count; ++k) {
            renderer::EffectVertex v;

            std::memcpy(&v.x, strip_xyz + static_cast<std::size_t>(k) * 12, 12);
            std::memcpy(&v.s, strip_st + static_cast<std::size_t>(k) * 8, 8);
            std::memcpy(&v.rgba, strip_rgba + static_cast<std::size_t>(k) * 4, 4);
            decoded.strip_vertices.push_back(v);
        }
    }

    // Adds the strip the unpacks built to the tick's, drawn with `gs` by the program call
    // `command` at `imm`.
    void unpacked_strip(std::uint32_t command, std::uint32_t imm, const Context& gs) {
        renderer::EffectStrip strip;

        strip.first = static_cast<std::uint32_t>(decoded.strip_vertices.size());
        strip.count = strip_count;
        strip.tex0 = gs.tex0;
        strip.tex1 = gs.tex1;
        strip.clamp = gs.clamp;
        strip.alpha = gs.alpha;
        strip.test = gs.test;
        strip.z_masked = gs.zbuf_seen && ((gs.zbuf >> 32) & 1) != 0;
        strip.z_written = gs.zbuf_seen && ((gs.zbuf >> 32) & 1) == 0;
        strip.blend_disabled = strip_blend_disabled;
        strip.second_context = strip_tag && strip_context;

        // A call of the cutting program's cut address cuts the strip by the clip loaded.
        if ((command == 0x14 || command == 0x15) && cut_program && (imm & 0x3FF) == cut_program->cut
            && vu_clip_loaded) {
            strip.vu_cut = true;
            strip.vu_clip = *vu_clip_loaded;
        }

        strip.surface = surface;
        strip.previous_parent = previous_effect_parent;
        strip.previous_parent_position_only = previous_effect_parent_position_only;
        strip.uv_motion = uv_motion;
        fog_strip(strip);

        const auto uv_at = second_texture ? 2u : 0u;

        strip.uv_motion.offset = {uv_offsets[uv_at], uv_offsets[uv_at + 1]};

        // The second texture scrolls the other way (assumed).
        if (second_texture) {
            strip.uv_motion.amplitude = -strip.uv_motion.amplitude;
        }

        strip_uploads(strip, gs);
        unpacked_vertices();
        decoded.strips.push_back(strip);
    }

    // Draws the strip the unpacks built at the VU1 program call `command` at `imm`, and notes the
    // start for the coverage report.
    void call_program(std::uint32_t command, std::uint32_t imm) {
        const std::size_t strips_before = decoded.strips.size();
        const Context& gs = contexts[strip_tag && strip_context ? 1 : 0];

        // A strip with its tag, coordinates, colours and positions all unpacked.
        if (strip_tag && strip_st != nullptr && strip_rgba != nullptr && strip_xyz != nullptr) {
            unpacked_strip(command, imm, gs);
        }

        // The coverage report notes each program start.
        if (covering) {
            draw_coverage::start(
                command, imm, decoded.strips.size() > strips_before, gs.alpha, gs.test, gs.tex0
            );
        }

        strip_tag = false;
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
        } else if ((command == 0x14 || command == 0x15 || command == 0x17)
                   && decoded.before_world == SIZE_MAX) {
            // MSCAL, MSCALF or MSCNT (0x14, 0x15, 0x17) before the world's split is known.
            // The first VU1 program the frame starts: the 2D data so far comes before the world.
            decoded.before_world = gif.size();
        }

        // A call of the cutting program's load address, with all four clip planes set, loads the
        // clip.
        if ((command == 0x14 || command == 0x15) && cut_program
            && (imm & 0x3FF) == cut_program->load && vu_clip_set == 0xF) {
            vu_clip_loaded = vu_clip;
        }

        // A VU1 program call draws the strip the unpacks built.
        if (command == 0x14 || command == 0x15 || command == 0x17) {
            call_program(command, imm);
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

    // Walks the whole list into `decoded`.
    void decode() {
        dump_vif();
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

// Walks the captured VIF stream `list` into `decoded`: the 2D path's GIF data, the effect strips,
// their images and uploads, and the markers. `recording`: the frame recorder's commands to splice
// in, if the list matched one.
void direct_packets(
    const TickDisplayList& list,
    const renderer::FrameRecording* recording,
    DecodedDisplayList& decoded
) {
    ListDecoder decoder(list, recording, decoded);

    decoder.decode();
}

// Whether two strips draw the same vertices in the same order.
bool same_strip_place(
    const renderer::EffectStrip& a,
    const renderer::EffectStrip& b,
    const std::vector<renderer::EffectVertex>& vertices
) {
    // Strips of different lengths, or past the vertex list, are never one tile drawn twice.
    if (a.count != b.count || a.first + a.count > vertices.size()
        || b.first + b.count > vertices.size()) {
        return false;
    }

    // One moved vertex means the second strip is another shape, not a second layer.
    for (std::uint32_t k = 0; k < a.count; ++k) {
        const renderer::EffectVertex& u = vertices[a.first + k];
        const renderer::EffectVertex& v = vertices[b.first + k];

        // A second layer of one tile repeats each position exactly.
        if (u.x != v.x || u.y != v.y || u.z != v.z) {
            return false;
        }
    }

    return true;
}

// Draws each second-context strip before the first-context strip right before it on the same
// vertices (GameProfile::second_context_strip_first).
void second_context_strips_first(
    std::vector<renderer::EffectStrip>& strips, const std::vector<renderer::EffectVertex>& vertices
) {
    // Each strip is checked against the one before it, in the game's order.
    for (std::size_t i = 1; i < strips.size(); ++i) {
        // Only a first-context then second-context pair on one tile swaps, and it swaps once.
        if (strips[i].second_context && !strips[i - 1].second_context
            && same_strip_place(strips[i - 1], strips[i], vertices)) {
            std::swap(strips[i - 1], strips[i]);
            ++i;
        }
    }
}

// The inverse of a view matrix (a rotation and a translation, column-major).
renderer::Mat4 rigid_inverse(const renderer::Mat4& m) {
    renderer::Mat4 r{};

    // The rotation's transpose.
    for (int i = 0; i < 3; ++i) {
        // Row and column swap.
        for (int j = 0; j < 3; ++j) {
            r[4 * j + i] = m[4 * i + j];
        }
    }

    // The translation, turned back by the transpose.
    for (int i = 0; i < 3; ++i) {
        r[12 + i] = -(r[i] * m[12] + r[4 + i] * m[13] + r[8 + i] * m[14]);
    }

    r[15] = 1.0f;

    return r;
}

// The game mode word, as the game's front end names it (rac1: port/game/rac1/host/front_end.c); 6
// in the boot program is the flight between planets. 0 for a game without one.
std::uint32_t game_mode_address() {
    return openrac_game_front_end != nullptr ? openrac_game_front_end->game_mode : 0;
}

}  // namespace

// The generation the first native-quad marker in a 2D list names (ui_quad): an A+D write of
// kUiQuadMarker to the NOP register. None when the list has no marker.
std::optional<std::uint32_t> marker_generation(std::span<const std::uint8_t> packets) {
    // Each 8-byte word followed by its register byte, the A+D layout of a GIF qword (documented).
    for (std::size_t at = 0; at + 9 <= packets.size(); at += 8) {
        std::uint64_t value = 0;

        std::memcpy(&value, packets.data() + at, 8);

        // A marker word (top 16 bits) written to the NOP register (0x7F) carries the generation in
        // bits 24-29.
        if ((value >> 48) == renderer::GifInterpreter::kUiQuadMarker && packets[at + 8] == 0x7F) {
            return static_cast<std::uint32_t>(value >> 24) & 0x3F;
        }
    }

    return std::nullopt;
}

bool route_window_events() {
    SDL_Event event;

    // Every event the window has queued, until none is left or it closes.
    while (platform::poll_event(event)) {
        // The window was closed.
        if (event.type == SDL_EVENT_QUIT) {
            return false;
        }

        const bool consumed = window_key(event) || debug_overlay::event(event)
                              || debug_menu::event(event, openrac_game_loaded_overlay());
        debug_overlay::camera_debug_event(event);

        // Consumed by the port's own keys or menus, the event never reaches the game.
        if (consumed) {
            continue;  // the window's own keys; the debug overlay's; the port's debug menu (debug_menu.h)
        }

        g->input.handle_event(event);
    }

    apply_mouse_capture();

    return true;
}

namespace {

// Reads the window's events: the game's input from them, the window's own keys, the overlay's
// and the debug menu's, then the settings their menus changed. False once the window was closed.
bool read_window_events() {
    // The window was closed while its events were read.
    if (!route_window_events()) {
        return false;
    }

    // A controls file changed beside the game (the launcher) is applied within a second.
    g->controls.poll(static_cast<double>(SDL_GetTicks()) / 1000.0);
    g->input.update();
    input_latency::sampled(g->input.pad(0).buttons);  // [debug tools] OPENRAC_INPUT_LATENCY

    // The controllers connected are remembered beside the controls, for the launcher.
    if (g->input.take_devices_changed()) {
        g->controls.remember(g->input.devices());
    }

    // The port's rows on the game's Video options page (options_menu.h), and the overlay's drawer
    // and menus: a changed one is applied. Before the debug menu, which adds its entry to the
    // Options list options_menu gives the game.
    const bool changed = options_menu::update(openrac_game_loaded_overlay());

    // A setting changed in the overlay or on the Video options page is applied now, and so is a
    // swap that no longer fits: a refresh rate read since may draw one frame a tick (wanted_swap).
    if (debug_overlay::take_settings_changed() || changed || wanted_swap() != g->swap_asked) {
        apply_settings();
    }

    debug_menu::update(openrac_game_loaded_overlay(), g->index);
    // A start or travel a mod asked for (interface 1.8), where the developer menu starts a level.
    mods::play_update();
    debug_overlay::meat_proxy_review_update();
    // The mods' entries go after the Planets entry debug_menu put in the same list (mod_menu.h).
    mod_menu::update(openrac_game_loaded_overlay());
    // The mods' items in the main menu and their pages of the game's widgets (mod_ui.h).
    mod_ui::update(openrac_game_loaded_overlay());

    return true;
}

// Uses the world the game draws now: the level loaded (`level`, -1 the boot program), or one of
// the boot program's worlds.
int world_to_draw(std::span<const std::uint8_t> ram, int level) {
    // A backdrop borrows just the map's scenery. The menu still owns its program and 2D list.
    if (g->backdrop.drawing && g->render.profile->level_is_menus(level)) {
        return g->backdrop.cycle.level;
    }

    // A game with flights between planets says which flight world is shown.
    if (openrac_game_flight != nullptr) {
        // A flight in play draws its flight world, numbered from -2 down.
        if (const int flight = openrac_game_flight(); flight >= 0) {
            return -2 - flight;
        }
    }

    // The boot program's worlds: the flight between planets (game mode 6), else the title world.
    // A flight between planets also plays inside a planet's program. The game draws it by the ship's
    // state (dispatch_game_state_update): the planet in the take-off (0), the landing (8) and while
    // the ship leaves along its path (3, 7); space only in state 4 (DrawSpaceFlightFrame), whose
    // world is the flight world's. The mode there is the level's own copy of the word
    // (openrac_game_mode), not the boot program's.
    int world = -1;

    // The level loaded is the world; outside one, game mode 6 draws the flight world (-2).
    if (openrac_game_has_level(level)) {
        world = level;
    } else if (word_at(ram, game_mode_address()) == 6) {
        // The boot program in the flight between planets.
        world = -2;
    }

    std::uint32_t level_mode = 0xFFFFFFFFu;

    // A planet's program in the ship's flight mode (6), whose front end names the ship's state
    // word.
    if (world >= 0 && openrac_game_front_end != nullptr && openrac_game_front_end->ship_state != 0
        && openrac_game_mode != nullptr && openrac_game_mode(&level_mode) != 0 && level_mode == 6) {
        const std::uint32_t ship = word_at(ram, openrac_game_front_end->ship_state);

        // Ship state 4 is the flight in space, drawn with the flight world (seen in game code:
        // DrawSpaceFlightFrame).
        if (ship == 4) {
            world = -2;
        }
    }

    return world;
}

// Uses the requested world after graphics ownership returns.
void use_world(std::span<const std::uint8_t> ram, int level) {
    const int world = world_to_draw(ram, level);
    // The flight between planets plays while the game reads the next level from the disc; its
    // number is already the level word's. Its files are read meanwhile, not after the flight.
    int next_level = -1;

    // During a flight between planets, the level word names the next level.
    if (world == -2 && openrac_game_front_end != nullptr && openrac_game_front_end->level != 0) {
        const std::uint32_t next = word_at(ram, openrac_game_front_end->level);

        // A level number past the game's levels is not loaded.
        if (next < static_cast<std::uint32_t>(openrac_game_front_end->levels)) {
            next_level = static_cast<int>(next);
        }
    }

    // A game whose loading screen is a world of its own (Up Your Arsenal's ship, level 97) draws
    // that one's mobys there, not a flight world's (the game draws no other layer).
    const int loading = world == -2 ? g->render.profile->loading_world() : -1;

    use_level(loading >= 0 ? loading : world);
    load_prop_meshes();

    // The next level's files are read during the flight.
    if (next_level >= 0) {
        preload_level(next_level);
    }
}

// Puts the camera the game's world renderers drew with this tick into `state`, if they ran.
void copy_world_camera(host::GameState& state) {
    // A tick whose world renderers did not run keeps the camera the game holds.
    if (g->world_camera) {
        state.camera_position = g->world_camera->camera_position;
        state.forward = g->world_camera->forward;
        state.left = g->world_camera->left;
        state.up = g->world_camera->up;
        state.tan_half_fov_x = g->world_camera->tan_half_fov_x;
        state.tan_half_fov_y = g->world_camera->tan_half_fov_y;
        state.fog_colour = g->world_camera->fog_colour;
        state.fog_near = g->world_camera->fog_near;
        state.fog_far = g->world_camera->fog_far;
        state.fog_near_f = g->world_camera->fog_near_f;
        state.fog_far_f = g->world_camera->fog_far_f;
        state.background_colour = g->world_camera->background_colour;
        state.moby_view = g->world_camera->moby_view;

        // A level's world under a menu's moby context: its mobys, not the menu's in the globals.
        if (g->world_under_menu) {
            state.mobys = g->world_camera->mobys;
            state.nanotech_orbs = g->world_camera->nanotech_orbs;
        }
    }
}

// Consumes the camera only when committing the captured tick.
void take_world_camera(host::GameState& state) {
    copy_world_camera(state);
    g->world_camera.reset();
    g->world_under_menu = false;
}

// Logs the camera this tick is drawn from (OPENRAC_CAM_LOG). `world_ran`: the game's world
// renderers ran this tick.
void log_camera(const host::GameState& state, bool world_ran) {
    // OPENRAC_CAM_LOG: the camera each frame is drawn from (position, forward, up), in the log.
    static const bool& cam_log =
        stats::probe("OPENRAC_CAM_LOG", "the camera each tick is drawn from, in the log");

    // Only while the switch is on.
    if (cam_log) {
        log::info(
            "cam {} {:.3f} {:.3f} {:.3f} f {:.4f} {:.4f} {:.4f} u {:.4f} {:.4f} {:.4f} world {}",
            g->index,
            state.camera_position[0],
            state.camera_position[1],
            state.camera_position[2],
            state.forward[0],
            state.forward[1],
            state.forward[2],
            state.up[0],
            state.up[1],
            state.up[2],
            world_ran ? 1 : 0
        );
    }
}

// Reads where a scripted run is (g_route): the level, the game mode and when the player got
// control.
void follow_route(std::span<const std::uint8_t> ram, int level) {
    // The game mode (the loaded level's copy, or the boot program's word) and control (Route).
    std::uint32_t mode = 0;
    const bool in_level = openrac_game_has_level(level);

    // Outside a level, or without its own mode, the boot program's mode word is read.
    if (!(in_level && openrac_game_mode != nullptr && openrac_game_mode(&mode) != 0)) {
        mode = game_mode_address() != 0 ? word_at(ram, game_mode_address()) : 0;
    }

    g_route.level = in_level ? level : -1;
    g_route.mode = static_cast<int>(mode);

    // A mode that cannot be skipped forgets when skipping became possible.
    if (!skippable()) {
        g_route.skippable_from = -1;
    } else if (g_route.skippable_from < 0) {
        // Else the first frame it became possible is kept.
        g_route.skippable_from = static_cast<std::int64_t>(g->index);
    }

    // Control is found once: the first tick of kControlHold in play in a row.
    if (g_route.control < 0) {
        g_route.streak = in_level && mode == 0 ? g_route.streak + 1 : 0;

        // Enough ticks in play in a row: the player has control.
        if (g_route.streak >= kControlHold) {
            g_route.control = static_cast<std::int64_t>(g->index);
            log::info("control at frame {} (level {})", g->index, level);
        }
    }
}

// The OPENRAC_TRACE file, opened on first use (nullptr: no trace).
std::FILE* trace_file() {
    // NOLINTNEXTLINE(misc-const-correctness): the trace is written through it (write_trace_line)
    static std::FILE* trace = [] {
        const std::optional<std::string> path = env_string(env::Var::Trace);
        // NOLINTNEXTLINE(misc-const-correctness): returned as the trace, written through it
        std::FILE* f = path && !path->empty() ? std::fopen(path->c_str(), "w") : nullptr;

        // A trace file that cannot be made is said once.
        if (path && f == nullptr) {
            log::warn("OPENRAC_TRACE: cannot write {}", *path);
        }

        return f;
    }();

    return trace;
}

// The part of the last tick's trace line after "c" (the level onwards), which a kept picture
// repeats.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the trace's free functions carry no state pointer (11.4)
std::string g_trace_rest;

// Writes one line of OPENRAC_TRACE: the window frame and the frames since control, then `rest`.
void write_trace_line(std::FILE* trace, const std::string& rest) {
    std::string line = std::format(
        "{{\"f\":{},\"c\":{}",
        g->index,
        g_route.control < 0 ? std::string("null")
                            : std::to_string(static_cast<std::int64_t>(g->index) - g_route.control)
    );
    line += rest;
    std::fwrite(line.data(), 1, line.size(), trace);
    std::fflush(trace);  // a crash keeps every tick before it
}

// Writes this tick's line of OPENRAC_TRACE. `draws`: the layers the game drew (frame()).
void trace_tick(const host::GameState& state, std::uint32_t draws) {
    // OPENRAC_TRACE=FILE: one JSON line a window frame, for port/tools/regress
    // (docs/port/REGRESSION.md): f the window frame, c frames since control (null before), lv the
    // level (-1 the boot program), m the game mode, cam/fw the camera's position and forward row,
    // hp/hr/hs the hero's position, rotation and state, mb the live mobys, dr the layers the game
    // drew, k 1 on a frame that kept the last picture (trace_kept).
    if (std::FILE* trace = trace_file()) {
        const auto num = [](float v) {
            return std::isfinite(v) ? std::format("{:.4f}", v) : std::string("null");
        };
        const auto vec = [&](const float* v) {
            return std::format("[{},{},{}]", num(v[0]), num(v[1]), num(v[2]));
        };
        std::string line = std::format(
            ",\"lv\":{},\"m\":{},\"cam\":{},\"fw\":{}",
            g_route.level,
            g_route.mode,
            vec(state.camera_position.data()),
            vec(state.forward.data())
        );
        float hp[3]{};
        float hr[3]{};
        std::int32_t hs = 0;

        // A game that reports its hero adds the hero's place, turn and state.
        if (openrac_game_hero != nullptr && openrac_game_hero(hp, hr, &hs) != 0) {
            line += std::format(",\"hp\":{},\"hr\":{},\"hs\":{}", vec(hp), vec(hr), hs);
        }

        line += std::format(",\"mb\":{},\"dr\":{}", state.mobys.size(), draws);
        g_trace_rest = line;
        write_trace_line(trace, line + "}\n");
    }
}

// The trace line of a frame that kept the last picture (keep_picture): the last tick's values
// again, marked k. Without it a run ending on such a frame looked to the regress runner as if it
// stopped short of its route (Gaspar).
void trace_kept() {
    // Only once a trace is open and a tick has written its line.
    if (std::FILE* trace = trace_file(); trace != nullptr && !g_trace_rest.empty()) {
        write_trace_line(trace, g_trace_rest + ",\"k\":1}\n");
    }
}

// Whether a scripted run is over: OPENRAC_CONTROL_FRAMES frames after control.
bool run_over() {
    // OPENRAC_CONTROL_FRAMES=N: the run ends N frames after control (a route's length).
    static const std::int64_t control_frames = env::integer(env::Var::ControlFrames, -1);

    // The run's length is counted from control, once both are known.
    if (control_frames >= 0 && g_route.control >= 0
        && static_cast<std::int64_t>(g->index) >= g_route.control + control_frames) {
        log::info("{} frames after control: the run ends", control_frames);
        return true;
    }

    return false;
}

// Writes the game's main memory at the frame OPENRAC_DUMP_RAM names.
void dump_ram(std::span<const std::uint8_t> ram) {
    // OPENRAC_DUMP_RAM=FRAME: the game's active main memory at that frame, to ram_FRAME.bin.
    static const std::optional<std::uint64_t> dump_ram = env_frame(env::Var::DumpRam);

    // Only the frame the switch names is written.
    if (dump_ram && g->index == *dump_ram) {
        const std::string path = std::format("ram_{}.bin", g->index);

        // A file that cannot be made is left unwritten, without a word.
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): closed two lines down
        if (std::FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fwrite(ram.data(), 1, ram.size(), f);
            std::fclose(f);  // NOLINT(cppcoreguidelines-owning-memory): opened above
            log::info("main memory written to {}", path);
        }
    }
}

// Logs the game's state for bring-up (OPENRAC_DEBUG, each 100 ticks): the level, the camera, the
// front end's words and the pad, the fog, the effects, the sky and the particles drawn.
// NOLINTNEXTLINE(readability-function-size): its words are rac1's addresses and front end offsets, owned by P3-02
void log_tick_state(
    std::span<const std::uint8_t> ram, const host::GameState& state, int level, std::uint32_t draws
) {
    log::info(
        "frame {}: level {}, camera {:.1f} {:.1f} {:.1f}, forward {:.2f} {:.2f} {:.2f}, "
        "fov {:.3f}, {} mobys, layers drawn {:#x}",
        g->index,
        level,
        state.camera_position[0],
        state.camera_position[1],
        state.camera_position[2],
        state.forward[0],
        state.forward[1],
        state.forward[2],
        state.tan_half_fov_y,
        state.mobys.size(),
        draws
    );

    // A game with a front end table gives its mode, dialog, level and pad words.
    if (const openrac_front_end* fe = openrac_game_front_end) {
        // The first pad's block: +0x100 the sticks, +0x194 its socket, +0x198 its state,
        // +0x1A0 the buttons held, +0x1A4 the raw word.
        // The level's own game mode (openrac_game_mode: rac1's level copy of its mode word, 6 in
        // the ship's landing, 2 in a cutscene, 0 in play), or -1 outside a level.
        std::uint32_t level_mode = 0xFFFFFFFFu;

        // A game with no level mode, or outside a level, reads -1.
        if (openrac_game_mode == nullptr || openrac_game_mode(&level_mode) == 0) {
            level_mode = 0xFFFFFFFFu;
        }

        log::info(
            "  mode {} level mode {} dialog kind {} step {} level word {} title exit {} pad {:#x}",
            static_cast<int>(word_at(ram, fe->game_mode)),
            static_cast<int>(level_mode),
            static_cast<int>(word_at(ram, fe->dialog)),
            static_cast<int>(word_at(ram, fe->dialog + 0x1C)),
            static_cast<int>(word_at(ram, fe->level)),
            static_cast<int>(word_at(ram, fe->title_exit)),
            word_at(ram, fe->pad + 0x1A4)
        );
        float axes[4]{};

        std::memcpy(axes, ram.data() + fe->pad + 0x100, sizeof axes);
        log::info(
            "  pad socket {} state {} held {:#x}, right {:.3f} {:.3f}, left {:.3f} {:.3f}",
            word_at(ram, fe->pad + 0x194),
            word_at(ram, fe->pad + 0x198),
            word_at(ram, fe->pad + 0x1A0),
            axes[0],
            axes[1],
            axes[2],
            axes[3]
        );
    }

    log::info(
        "  fog colour {:.0f} {:.0f} {:.0f}, depth {:.0f} to {:.0f}, F {:.0f} to {:.0f}",
        state.fog_colour[0] * 255,
        state.fog_colour[1] * 255,
        state.fog_colour[2] * 255,
        state.fog_near,
        state.fog_far,
        state.fog_near_f,
        state.fog_far_f
    );

    // A game whose profile reads MobyProc's draw distance counts the mobys it culls.
    if (state.moby_view) {
        // How many of the live mobys MobyProc's distance test leaves undrawn, and fades.
        std::size_t culled = 0;
        std::size_t fading = 0;

        // Each live moby whose 0x100-byte record is in memory.
        for (const host::LiveMoby& m : state.mobys) {
            // A record past the end of the game's memory is not read.
            if (m.address + 0x100 > ram.size()) {
                continue;
            }

            const auto fade = g->render.profile->moby_distance_fade(ram.data() + m.address, state);

            culled += fade ? 0 : 1;
            fading += fade && *fade < 0x80 ? 1 : 0;
        }

        log::info(
            "  moby draw cap {} units, near plane {:.0f}: {} of {} mobys beyond their draw "
            "distance, {} fading",
            state.moby_view->draw_cap,
            state.moby_view->near_plane,
            culled,
            state.mobys.size(),
            fading
        );
    }

    static const std::optional<std::uint64_t> fx_dump = env_frame(env::Var::FxDump);

    // OPENRAC_FX_DUMP=FRAME: each effect quad, for the 100 ticks from that frame.
    if (fx_dump && g->index >= *fx_dump && g->index < *fx_dump + 100) {
        // One line for each quad.
        for (const renderer::EffectQuad& e : g->effects) {
            log::info(
                "    quad {:.1f} {:.1f} {:.1f} {:.2f} | {:.1f} {:.1f} {:.1f} | "
                "{:.1f} {:.1f} {:.1f} | {:.1f} {:.1f} {:.1f} rgba {:#x} "
                "st {:.2f},{:.2f} {:.2f},{:.2f} tex0 {:#x} alpha {:#x} clamp {:#x}",
                e.corner[0][0],
                e.corner[0][1],
                e.corner[0][2],
                e.corner[0][3],
                e.corner[1][0],
                e.corner[1][1],
                e.corner[1][2],
                e.corner[2][0],
                e.corner[2][1],
                e.corner[2][2],
                e.corner[3][0],
                e.corner[3][1],
                e.corner[3][2],
                e.rgba[0],
                e.st[0][0],
                e.st[0][1],
                e.st[3][0],
                e.st[3][1],
                e.tex0,
                e.alpha,
                e.clamp
            );
        }
    }

    // The first sky sprite: its record's colour at +4, size at +0x1C and alpha at +3 (assumed).
    if (!g->sky_sprites.empty()) {
        const auto& [r, tex0] = g->sky_sprites.front();
        float size = 0.0f;

        std::memcpy(&size, r.data() + 0x1C, 4);
        log::info(
            "  {} sky sprites; the first RGBA {:#x} size {:.3f} TEX0 {:#x} ALPHA {:#x}",
            g->sky_sprites.size(),
            r[4] | r[5] << 8 | r[6] << 16 | static_cast<std::uint32_t>(r[7]) << 24,
            size,
            tex0,
            r[3]
        );
    }

    // The particles counted by their kind, the low two bits of the record's second byte (assumed).
    if (!g->particles.empty()) {
        int kinds[4] = {0, 0, 0, 0};

        // Each particle's kind.
        for (const State::Particle& p : g->particles) {
            kinds[p.record[1] & 3]++;
        }

        log::info(
            "  {} particles (sprites {}, flat {}, lines {}, ribbons {})",
            g->particles.size(),
            kinds[0],
            kinds[1],
            kinds[2],
            kinds[3]
        );
    }

    // The first effect quad, with its GS state.
    if (!g->effects.empty()) {
        const renderer::EffectQuad& e = g->effects.front();

        log::info(
            "  {} effect quads; the first at {:.1f} {:.1f} {:.1f}, "
            "TEX0 {:#x}, ALPHA {:#x}, RGBA {:#x}",
            g->effects.size(),
            e.corner[0][0],
            e.corner[0][1],
            e.corner[0][2],
            e.tex0,
            e.alpha,
            e.rgba[0]
        );
    }

    // rac1's load stage, retries and sound state words (assumed: these addresses are rac1's).
    log::info(
        "  load stage {:#x} retries {} snd state {:#x}",
        word_at(ram, 0x0015EF48),
        word_at(ram, 0x0015EFBC),
        word_at(ram, word_at(ram, 0x001517D0) + 8) & 0xFFFF
    );
}

// Logs one moby `m` near the hero, `d` away (log_mobys_near_hero): its state, animation, place and
// the words it updates and draws with.
void log_near_moby(std::span<const std::uint8_t> ram, const host::LiveMoby& m, float d) {
    const std::uint8_t* b = ram.data() + m.address;
    float sphere[4];
    float t = 0.0f;

    std::memcpy(sphere, b, sizeof sphere);
    const std::uint32_t anim = g->render.profile->moby_anim_fields();
    const std::uint32_t update_at = g->render.profile->moby_update();
    const std::uint32_t pvars_at = g->render.profile->moby_pvars();

    std::memcpy(&t, b + anim + 4, 4);
    log::info(
        "moby {} class {} at {:#x}: state {} mode {:#06x} seq {} frame {} t {:.2f} "
        "pos {:.2f} {:.2f} {:.2f} dist {:.2f} radius {:.2f} "
        "update {:#x} pvars {:#x} draw {} {} {:#x}",
        g->index,
        m.class_id,
        m.address,
        b[0x20],
        static_cast<unsigned>(b[0x34] | b[0x35] << 8),
        b[anim + 2],
        b[anim],
        t,
        m.matrix[12],
        m.matrix[13],
        m.matrix[14],
        d,
        sphere[3],
        word_at(ram, m.address + update_at),
        word_at(ram, m.address + pvars_at),
        b[0x30],
        b[0x31],
        static_cast<unsigned>(b[0x32] | b[0x33] << 8)
    );
}

// Logs the mobys near the hero (OPENRAC_MOBY_LOG).
void log_mobys_near_hero(std::span<const std::uint8_t> ram, const host::GameState& state) {
    // OPENRAC_MOBY_LOG=N[:RADIUS]: every N ticks, the mobys within RADIUS game units of the hero
    // (default 20) in the log: class, address, state, mode bits, animation, position, the distance,
    // the collision radius and the update function, for seeing what an object is doing.
    static const std::optional<std::string_view> moby_log = env::value(env::Var::MobyLog);

    // N read as std::atoi read it, held to int's range, where atoi's answer was undefined.
    static const std::int64_t moby_every =
        std::min<std::int64_t>(env::read_integer(moby_log, 10, 0), std::numeric_limits<int>::max());

    // Every N ticks, while the switch is set.
    if (moby_every > 0 && g->index % static_cast<std::uint64_t>(moby_every) == 0) {
        // NOLINTNEXTLINE(bugprone-unchecked-optional-access): moby_every is 0 when it is unset
        const std::size_t colon = moby_log->find(':');

        const float radius =
            colon != std::string_view::npos
                // NOLINTNEXTLINE(bugprone-unchecked-optional-access): set, as above
                ? static_cast<float>(env::read_number(moby_log->substr(colon + 1), 0.0))
                : 20.0f;
        const host::LiveMoby* hero = nullptr;

        // The hero is the moby of class 0.
        for (const host::LiveMoby& m : state.mobys) {
            // The first class 0 moby is the hero.
            if (m.class_id == 0) {
                hero = &m;
                break;
            }
        }

        // Each moby within the radius of the hero.
        for (const host::LiveMoby& m : state.mobys) {
            // No hero, or a record past the end of the game's memory: nothing to log.
            if (hero == nullptr || m.address + 0x100 > ram.size()) {
                continue;
            }

            const float dx = m.matrix[12] - hero->matrix[12];
            const float dy = m.matrix[13] - hero->matrix[13];
            const float dz = m.matrix[14] - hero->matrix[14];
            const float d = std::sqrt(dx * dx + dy * dy + dz * dz);

            // A moby beyond the radius is left out.
            if (d > radius) {
                continue;
            }

            log_near_moby(ram, m, d);
        }
    }
}

// Returns the mods' materials (interface 1.23) on this frame's live mobys, by address: the level's
// whole list of them (`listed` of `mobys`, not the extra ones), so that one the game removed drops
// its material (mods::moby_materials).
std::unordered_map<std::uint32_t, mods::MobyMaterial> mod_materials(
    const std::vector<host::LiveMoby>& mobys, std::size_t listed
) {
    std::vector<mods::LiveMobyId> live;

    live.reserve(listed);

    // Each listed moby by address and class, as the mods' list checks them.
    for (std::size_t i = 0; i < listed && i < mobys.size(); ++i) {
        live.push_back({mobys[i].address, mobys[i].class_id});
    }

    std::unordered_map<std::uint32_t, mods::MobyMaterial> out;

    // One material a moby, for the lookup in pose_mobys.
    for (const mods::MobyMaterial& material : mods::moby_materials(live)) {
        out.insert_or_assign(material.moby, material);
    }

    return out;
}

// Puts a mod's material on a moby's instance, render-only: its rgb multiplies the tint (0xFF a
// channel as it is), and the material goes to mesh.frag (platinum) by Instance::mod_material.
// Energy (interface 1.25) multiplies only its share of rgb (OPENRAC_MOBY_MATERIAL_ENERGY_BODY), which
// mesh.frag takes back out for its rim and glow packets; its level stays with the effects
// (energy_effects.h). Paint (interface 1.34) multiplies all of rgb, which mesh.frag lays over the
// texel's grey; its glow level goes with the material (scene::kModMaterialPaint + the level).
void apply_mod_material(scene::Instance& instance, const mods::MobyMaterial& material) {
    // 0xRRGGBB: a byte a channel, red highest.
    constexpr float kChannelMax = 255.0f;
    constexpr int kRedShift = 16;
    constexpr int kGreenShift = 8;
    constexpr std::uint32_t kByte = 0xFF;
    const std::uint32_t kind = OPENRAC_MOBY_MATERIAL_KIND(material.material);

    const float share =
        kind == OPENRAC_MOBY_MATERIAL_ENERGY ? OPENRAC_MOBY_MATERIAL_ENERGY_BODY : 1.0f;
    const auto channel = [&](int shift) {
        const float value = static_cast<float>((material.rgb >> shift) & kByte) / kChannelMax;
        return 1.0f - share + share * value;
    };
    instance.tint[0] *= channel(kRedShift);
    instance.tint[1] *= channel(kGreenShift);
    instance.tint[2] *= channel(0);
    instance.mod_material = static_cast<std::uint16_t>(kind);

    // Paint carries a glow level (bits 8-11) and an optional accent colour in its material word.
    if (kind == OPENRAC_MOBY_MATERIAL_PAINT) {
        constexpr int kLevelShift = 8;
        constexpr std::uint32_t kLevelMask = 0xF;
        constexpr int kAccentRedShift = 20;
        constexpr int kAccentGreenShift = 16;
        constexpr int kAccentBlueShift = 12;
        constexpr std::uint32_t kNibble = 0xF;
        const std::uint32_t level = (material.material >> kLevelShift) & kLevelMask;
        // An accent (1.38): each channel's nibble as a 0xRRGGBB top nibble, for paint_material.
        const bool accent = (material.material & OPENRAC_MOBY_MATERIAL_PAINT_ACCENT) != 0;

        const std::uint32_t accent_rgb =
            ((material.material >> kAccentRedShift & kNibble) << 20)
            | ((material.material >> kAccentGreenShift & kNibble) << 12)
            | ((material.material >> kAccentBlueShift & kNibble) << 4);
        instance.mod_material = scene::paint_material(level, accent, accent_rgb);
    }
}

// The point lights' sum for one moby (moby_point_light): their colours, their weighted directions,
// the direction of the last light counted, and how many reach the moby.
struct PointLightSum {
    std::array<float, 3> colour{};     // The lights' colours, each times its weight.
    std::array<float, 3> direction{};  // The unit directions, each times its weight.
    std::array<float, 3> single{};     // The last light's unit direction.
    int count = 0;                     // The lights that reach the moby.
};

// Sums the eight point lights at `points` (0x20 bytes each) that reach a moby whose sphere centre
// is `centre`, as moby_point_light describes, weighting the directions by `rules`.
PointLightSum sum_point_lights(
    const std::uint8_t* points, const std::array<float, 4>& centre, scene::PointLightRules rules
) {
    PointLightSum sum;

    // Each of the eight point lights, 0x20 bytes each.
    for (std::uint32_t i = 0; i < 8; ++i) {
        std::array<float, 8> light{};

        std::memcpy(light.data(), points + static_cast<std::size_t>(i) * 0x20, sizeof(light));
        std::uint64_t xy = 0;

        std::memcpy(&xy, points + static_cast<std::size_t>(i) * 0x20 + 0x10, sizeof(xy));

        // A light whose x and y are both 0 is left out.
        if (xy == 0) {
            continue;
        }

        const float reach = light[7] * 1024.0f;
        std::array<float, 3> away{};
        float squared = 0.0f;

        // The vector from the light to the moby, in the moby's units (x 1024).
        for (int c = 0; c < 3; ++c) {
            away[c] = centre[c] - light[4 + c] * 1024.0f;
            squared += away[c] * away[c];
        }

        // A light out of reach, or at the moby's centre, gives nothing.
        if (!(squared - reach * reach <= 0.0f) || squared <= 0.0f) {
            continue;
        }

        const float distance = std::sqrt(squared);
        const float weight = 1.0f - distance * (1.0f / 1024.0f / light[7]);

        // Going Commando weights a direction by its colour's (r + g + b) x 0.332, Ratchet & Clank
        // by the light's 1 - distance / reach (boot 0x2122A8, vmaddaw by the weight in w).
        const float pull =
            rules == scene::PointLightRules::ByLuminance
                ? (light[0] * weight + light[1] * weight + light[2] * weight) * 0.33203125f
                : weight;

        // The colour and the pull toward each light, over the three components.
        for (int c = 0; c < 3; ++c) {
            sum.colour[c] += light[c] * weight;
            sum.single[c] = away[c] / distance;
            sum.direction[c] += sum.single[c] * pull;
        }

        ++sum.count;
    }

    return sum;
}

// Returns the third light the moby program gives a moby from the point lights (Going Commando's
// MobyProc; Ratchet & Clank's at boot 0x211808 is the same but for the weights): the eight after
// the light bank's 16 sets, {colour, falloff, position, reach}, a light whose x and y are both 0
// left out (0x2A51C8). Each light within reach of the moby's sphere centre (+0x00, units of
// 1/1024) gives its colour times 1 - distance / reach, from it towards the moby (0x2A5810). One is
// the light as it is, its colour at least 0; several are summed, the directions weighted as
// `rules` says (sum_point_lights) and normalised (0x2A5960). Returns the colour (w 0) and world
// direction (w 0), or nothing when no light reaches the moby.
std::optional<std::array<float, 8>> moby_point_light(
    std::span<const std::uint8_t> ram, gaddr bank, std::uint32_t moby, scene::PointLightRules rules
) {
    constexpr std::uint32_t kPoints = 16 * 0x40;

    // The eight point lights after the 16 sets, and the moby's sphere, must be in memory.
    if (bank == 0 || bank + kPoints + 8 * 0x20 > ram.size() || moby + 0x10 > ram.size()) {
        return std::nullopt;
    }

    std::array<float, 4> centre{};

    std::memcpy(centre.data(), ram.data() + moby, sizeof(centre));
    const PointLightSum sum = sum_point_lights(ram.data() + bank + kPoints, centre, rules);
    const std::array<float, 3>& colour = sum.colour;
    std::array<float, 3> direction = sum.direction;
    const std::array<float, 3>& single = sum.single;
    const int count = sum.count;

    // No light reaches the moby.
    if (count == 0) {
        return std::nullopt;
    }

    // One light alone gives its own direction, unweighted.
    if (count == 1) {
        direction = single;
    }

    std::array<float, 8> out{};

    // The colour is never negative.
    for (int c = 0; c < 3; ++c) {
        out[c] = std::max(colour[c], 0.0f);
    }

    const float length = std::sqrt(
        direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]
    );

    // Lights that cancel out leave no direction to light from.
    if (!(length > 0.0f) || !std::isfinite(length)) {
        return std::nullopt;
    }

    // The direction made unit, after the colour.
    for (int c = 0; c < 3; ++c) {
        out[4 + c] = direction[c] / length;
    }

    return out;
}

// The live mobys of one tick, as pose_mobys reads them for keep_tick: each one drawn and its
// address and joints, the joint palette they index, the hero's shadow, and the mobys the game
// drew into a texture.

// "Draw distance: Original": ShrubProc's choice for the tick, from the camera the game's world
// renderers drew with (`world_ran`, not under a menu; read then, State::world_shrubs); none to
// keep the last tick's, empty at any other step (the shrubs' distances alone, scaled:
// LevelScene::choose_scenery). Read at the end of the tick instead, the main menu's own camera
// culled every shrub of the title world (the tanks and lights by the hangar).
std::optional<std::vector<host::ShrubDraw>> shrub_draws(
    std::span<const std::uint8_t> ram, bool world_ran
) {
    // At any other draw distance setting the shrubs take their own distances: an empty choice.
    if (!settings::get().original_draw_distance()) {
        return std::vector<host::ShrubDraw>{};
    }

    // A tick whose world did not run keeps the last tick's choice.
    if (!world_ran) {
        return std::nullopt;
    }

    // The choice read while the world renderers ran is the one used.
    if (g->world_shrubs) {
        return g->world_shrubs;
    }

    const profiling::Zone trace("Shrub draws");

    return g->render.profile->shrub_draws(ram, openrac_game_loaded_overlay());
}

// Logs, once a level, which visibility the scenery culls of `result` use (`mask_read`: the
// occlusion mask) and the caps they read, for a player's log.
void log_scenery_culls(
    const scene::GameScenery& result, bool mask_read, std::uint32_t tie_cap, float shrub_cap
) {
    // Once a level: which visibility the culls use and the caps they read, for a player's log.
    static int logged_level = -100;

    // Logged once each level.
    if (logged_level != g->loaded) {
        logged_level = g->loaded;
        log::info(
            "level {}: scenery culls from the game's records: occlusion mask {}, {} ties, {} "
            "shrubs, {} terrain fragments; caps {} (ties) and {:.0f} (shrubs); draw distance {}",
            g->loaded,
            mask_read ? "read" : "unavailable",
            result.tie_hidden.size(),
            result.shrub_hidden.size(),
            result.terrain_occlusion.size(),
            tie_cap,
            shrub_cap,
            settings::get().draw_distance == 0 ? std::string("Unlimited")
                                               : std::format("{}%", settings::get().draw_distance)
        );
    }
}

// Logs what the scenery culls of `result` leave out, every 100 ticks while OPENRAC_SCENERY_LOG is
// on; `mask`: the occlusion mask read, if any.
void log_scenery_left_out(
    const scene::GameScenery& result,
    const std::optional<scene::Pvs::Mask>& mask,
    std::uint32_t tie_cap,
    float shrub_cap
) {
    // OPENRAC_SCENERY_LOG: what the culls above leave out, every 100 ticks.
    static const bool& scenery_log = stats::probe(
        "OPENRAC_SCENERY_LOG", "the ties, shrubs and terrain the game's culls leave out"
    );

    // Each 100 ticks, while the switch is on.
    if (scenery_log && g->index % 100 == 0) {
        const auto out = [](const std::vector<std::uint8_t>& v) {
            return std::count_if(v.begin(), v.end(), [](std::uint8_t b) { return b != 0; });
        };
        std::size_t seen_bits = 0;
        std::size_t terrain_seen = 0;

        // The bits the mask leaves visible.
        if (mask) {
            // Each byte's set bits.
            for (const std::uint8_t b : *mask) {
                seen_bits += static_cast<std::size_t>(std::popcount(b));
            }
        }

        // A terrain fragment is drawn when the mask shows it and it is not too far.
        for (std::size_t i = 0; i < result.terrain_occlusion.size(); ++i) {
            terrain_seen += (!mask || scene::Pvs::visible(*mask, result.terrain_occlusion[i]))
                                    && !(i < result.terrain_far.size() && result.terrain_far[i])
                                ? 1
                                : 0;
        }

        log::info(
            "scenery {}: mask {} of 1024 bits; ties {} of {} left out; shrubs {} of {} left out; "
            "terrain {} of {} fragments drawn; caps {} and {:.0f}; draw distance {}%",
            g->index,
            seen_bits,
            out(result.tie_hidden),
            result.tie_hidden.size(),
            out(result.shrub_hidden),
            result.shrub_hidden.size(),
            terrain_seen,
            result.terrain_occlusion.size(),
            tie_cap,
            shrub_cap,
            settings::get().draw_distance
        );
    }
}

// Captures the ties and shrubs as the game holds them, one per loaded instance
// (GameProfile::scenery_matrices), when the world ran this tick; none for a game that never moves
// them, or when the words do not point at as many records in memory.
std::optional<scene::GameScenery> scenery_matrices(
    std::span<const std::uint8_t> ram, bool world_ran, const host::GameState& state
) {
    const auto words = g->render.profile->scenery_matrices();

    // The world did not run: the last tick's scenery stays.
    if (!world_ran) {
        return std::nullopt;
    }

    auto sway = g->render.profile->scenery_sway(ram, openrac_game_loaded_overlay());

    // A game that never moves its scenery gives the wind alone, when anything sways.
    if (words[0] == 0 && words[1] == 0) {
        // No sway and no moves: nothing to give.
        if (sway[0].empty() && sway[1].empty()) {
            return std::nullopt;
        }

        scene::GameScenery swaying;

        swaying.sway = std::move(sway);
        return swaying;
    }

    auto captured = capture_scenery(
        ram,
        words,
        state,
        settings::get().draw_distance_scale(),
        {g->render.level.instances[static_cast<std::size_t>(scene::Layer::Ties)].size(),
         g->render.level.instances[static_cast<std::size_t>(scene::Layer::Shrubs)].size()},
        g->render.profile->scenery_matrices_level(),
        g->render.profile->tie_cap_after_records(),
        {g->render.level.tie_classes, g->render.profile->game_distance_ties()}
    );

    hide_near_terrain(
        captured.scenery, g->render.profile->near_terrain(), g->loaded, state.camera_position
    );

    const auto& result = captured.scenery;
    const std::uint32_t tie_cap = captured.tie_cap;
    const float shrub_cap = captured.shrub_cap;
    std::optional<scene::Pvs::Mask> mask;

    // A game whose profile names an occlusion mask culls by it.
    if (occlusion_address() != 0) {
        // A mask past the end of the game's memory is not read.
        if (const gaddr m = occlusion_in_ram(); m + sizeof(scene::Pvs::Mask) <= ram.size()) {
            mask.emplace();
            std::memcpy(mask->data(), ram.data() + m, mask->size());
        }
    }

    log_scenery_culls(result, mask.has_value(), tie_cap, shrub_cap);
    log_scenery_left_out(result, mask, tie_cap, shrub_cap);
    captured.scenery.sway = std::move(sway);

    return std::move(captured.scenery);
}

// A mod definition's framing for display path `path`, or null for the game's own framing: no
// definition, or a frame the mod left at scale 0.
const openrac_visual_frame* definition_frame(const mods::VisualDefinition* definition, int path) {
    return definition != nullptr && definition->style.frames[path].scale > 0
               ? &definition->style.frames[path]
               : nullptr;
}

// Reads the live mobys this tick: which are drawn, how (blend, light, colour, the camera they
// were drawn with) and in what pose, and the hero's shadow. Mobys the game drew but did not list
// are added to `state`. `world_ran`, `only_own_camera`: the world renderers ran this tick, and
// only mobys with a camera of their own were drawn without them; `under_menu`: that world is a
// level's under a menu (world_under_menu); `debug`: OPENRAC_DEBUG.
// NOLINTNEXTLINE(readability-function-size): its rac1 branches run all through it, owned by P3-02
TickMobys pose_mobys(
    std::span<const std::uint8_t> ram,
    host::GameState& state,
    std::span<const MarkedMobys> texture_mobys,
    bool world_ran,
    bool only_own_camera,
    bool under_menu,
    bool debug
) {
    const profiling::Zone trace("Pose mobys");

    // The lobby may draw a private list (a skin preview), never the map's live objects.
    if (g->backdrop.drawing) {
        if (g->moby_cameras.empty()) {
            return {};
        }

        under_menu = true;
        only_own_camera = true;
    }

    // Draw distance (settings.h) for MobyProc's distance test (host::moby_proc_distance_fade).
    if (state.moby_view) {
        state.moby_view->scale = settings::get().draw_distance_scale();
    }

    // Split screen: the state each view's world was drawn with since the last capture, at the
    // same draw distance (recorder::view_camera).
    std::array<std::optional<host::GameState>, renderer::kFrameViews> view_states = g->view_states;
    std::uint8_t tested_views = 0;
    int views_drawn = 0;

    // Each view of a split screen drawn since the last capture.
    for (std::uint32_t n = 0; n < renderer::kFrameViews; ++n) {
        // A view not drawn this capture is left out.
        if (view_states[n]) {
            tested_views = static_cast<std::uint8_t>(tested_views | (1u << n));
            ++views_drawn;

            // A view with a moby view is tested at the same draw distance.
            if (view_states[n]->moby_view) {
                view_states[n]->moby_view->scale = settings::get().draw_distance_scale();
            }
        }
    }

    // Active distance at Match: the mobys the game leaves asleep loop their animation in the
    // picture (frontend/sleeping_mobys.h). Read from the game's memory, never written to it.
    const bool animate_sleeping = !settings::get().original_active_distance;

    // A new level, or the setting turned off, forgets the sleeping mobys.
    if (g->sleeping_level != g->loaded || !animate_sleeping) {
        g->sleeping_mobys.reset();
        g->sleeping_level = g->loaded;
    }

    // The sleeping mobys are followed only while the setting asks for it.
    if (animate_sleeping) {
        std::vector<std::uint32_t> addresses;

        addresses.reserve(state.mobys.size());

        // The addresses of the live mobys.
        for (const host::LiveMoby& m : state.mobys) {
            addresses.push_back(m.address);
        }

        g->sleeping_mobys.tick(
            ram,
            addresses,
            {state.camera_position[0], state.camera_position[1], state.camera_position[2]},
            g->render.profile->moby_anim_fields(),
            world_ran && !under_menu,
            g->render.profile->moby_update()
        );
    }

    // The live mobys, by class, each in the pose its animation fields give (scene/moby_pose.h):
    // its joint palette goes to the scene, which skins the class's mesh with it. OPENRAC_ANIM=0
    // draws every moby in its bind pose.
    static const bool animate = env::flag(env::Var::Anim);
    auto replacements = mods::moby_visuals();
    // Read before the mobys the game drew but did not list are added below.
    const auto materials = mod_materials(state.mobys, state.mobys.size());
    namespace cases = scene::gold_case_preview;

    cases::cases.clear();

    // In rac1, gold weapon cases show their replacement item over the nearest case box.
    if (g->render.level.game == "rac1") {
        // Each live moby that is a case's source.
        for (const auto& moby : state.mobys) {
            // A moby that is not a case's item is skipped.
            if (!cases::source(moby.class_id)) {
                continue;
            }

            const auto visual =
                std::find_if(replacements.begin(), replacements.end(), [&](const auto& v) {
                    return v.moby == moby.address && v.height > 0 && v.oclass > 0;
                });

            // A case with no replacement item shown is skipped.
            if (visual == replacements.end()) {
                continue;
            }

            auto anchor = moby.matrix;
            float nearest = 1.0f;

            // The nearest case box (class 304) within one unit, by its squared distance across.
            for (const auto& box : state.mobys) {
                // Only case boxes anchor the item.
                if (box.class_id == 304) {
                    const float dx = box.matrix[12] - moby.matrix[12];
                    const float dy = box.matrix[13] - moby.matrix[13];
                    const float distance = dx * dx + dy * dy;

                    // A box further than the nearest so far is skipped.
                    if (distance >= nearest) {
                        continue;
                    }

                    nearest = distance;
                    const float yaw = std::atan2(box.matrix[1], box.matrix[0]);

                    anchor = renderer::identity();
                    anchor[0] = anchor[5] = std::cos(yaw);
                    anchor[1] = std::sin(yaw);
                    anchor[4] = -anchor[1];
                    anchor[12] = box.matrix[12];
                    anchor[13] = box.matrix[13];
                    anchor[14] = box.matrix[14] + 1.8f;
                }
            }

            cases::cases.push_back(
                {moby.address,
                 moby.class_id,
                 visual->oclass,
                 {anchor[12], anchor[13], anchor[14]},
                 anchor}
            );
        }
    }

    std::vector<scene::Instance> live;
    std::vector<std::uint32_t> live_addresses;
    std::vector<int> live_joints;
    std::vector<scene::LevelScene::JointColumns> palette;
    std::vector<renderer::ShadowCapsule> shadows;
    std::uint32_t shadow_moby = 0;
    scene::MobyShadowState shadow_state;
    std::vector<renderer::ShadowSet> shadow_sets;
    const bool hero_in_sets = g->render.profile->hero_shadow_in_sets();
    std::vector<Kept::TargetMoby> target_mobys;
    // The point lights' third light of each moby they reach, where the game lights mobys by them;
    // as many as the shader's moby_point_lights holds (mesh.vert).
    std::vector<std::array<float, 8>> point_lit;
    constexpr std::size_t kPointLitMobys = 32;
    const scene::PointLightRules point_rules = g->render.profile->point_light_rules();

    const gaddr point_bank = point_rules != scene::PointLightRules::None ? light_bank_in_ram() : 0;

    // A moby to pose: its address and joints, and its instance (in target_mobys or in live).
    struct PoseJob {
        // The moby's address in game memory.
        std::uint32_t address = 0;
        // The joints its pose fills.
        int joints = 0;
        // True when the instance is in target_mobys, false when in live.
        bool target = false;
        // The instance's index in that list.
        std::size_t index = 0;
    };

    std::vector<PoseJob> pose_jobs;
    std::array<std::optional<renderer::Vec3>, 2> water_hands{};
    // Mobys the game drew into a texture, and the ones it drew that are not in its list. The game
    // renders some mobys into a target the 2D layer then copies onto the screen: the vendor's item
    // and salesman screens (ReRAC interaction.md 9.3), the page menus' widgets (the 3D Ratchet and
    // the item previews, ReRAC menu_models.rs). It sets a zoom of 1.0 for them instead of the
    // frame's 0.63: a moby drawn with a wider tangent than the frame's goes into the texture at its
    // marker. The zoom does not reach the moby program's scales: drawn with it, the models sat at
    // the targets' edges at a third of their size, as ReRAC found too; they are drawn with the
    // frame's focal lengths (the frame camera's GameState::focal_x). A moby not in the list (the
    // vendor's own) is read from its address, with its bangles (GameProfile::add_moby); with the
    // frame's camera (the item's hologram over the vendor) it is drawn in the world.
    const std::size_t listed = state.mobys.size();
    std::unordered_map<std::uint32_t, const host::GameState*> into_texture;
    // Over a world drawn under a menu (`under_menu`): the menu's mobys, drawn on the screen at their
    // markers in the 2D path with their own cameras, after the world.
    std::unordered_map<std::uint32_t, const host::GameState*> on_screen;
    std::array<float, 2> frame_focal{};

    {
        const auto drawn = [&](std::uint32_t address) {
            return std::any_of(
                state.mobys.begin(), state.mobys.end(), [&](const host::LiveMoby& m) {
                    return m.address == address;
                }
            );
        };
        // A level's world under a menu is not the frame's camera: the menu's own cameras are
        // (frontend/menu_layers.h).
        std::vector<float> own_tans;
        own_tans.reserve(g->moby_cameras.size());

        // The tangent of each own camera's view.
        for (const auto& [address, camera] : g->moby_cameras) {
            own_tans.push_back(camera.tan_half_fov_x);
        }

        const FrameZoom zoom = frame_zoom(world_ran && !under_menu, state.tan_half_fov_x, own_tans);

        // The world's camera gives the frame's focal lengths.
        if (zoom.camera == FrameZoom::kWorld) {
            frame_focal = {state.focal_x, state.focal_y};
        } else if (zoom.camera >= 0) {
            // Else the narrowest own camera does, when there is one.
            const host::GameState& narrowest =
                g->moby_cameras[static_cast<std::size_t>(zoom.camera)].second;
            frame_focal = {narrowest.focal_x, narrowest.focal_y};
        }

        // Mobys the 2D path drew with lists of their own (the last list read: Going Commando's is
        // a tick behind its mobys), into a narrow buffer (`narrow`) or anywhere.
        const auto marked = [&](std::uint32_t address, bool narrow) {
            return std::ranges::any_of(texture_mobys, [&](const MarkedMobys& m) {
                return (m.narrow || !narrow) && address >= m.first
                       && address < m.first + m.count * 0x100u;
            });
        };
        const bool narrow_buffers = g->render.profile->own_mobys_into_narrow_buffers();

        // Each own camera's moby goes into a texture, on the screen, or into the world.
        for (const auto& [address, camera] : g->moby_cameras) {
            OwnCameraLayer layer =
                narrow_buffers && marked(address, true) && frame_focal[0] > 0.0f
                    ? OwnCameraLayer::Texture
                    : own_camera_layer(
                          camera.tan_half_fov_x, zoom, frame_focal[0] > 0.0f, under_menu
                      );

            // A moby first drawn this tick, which the list (a tick behind) does not show yet: not
            // in the world this frame. Its layer is known from the next list. Placed in the world,
            // Fizzwidget showed for a frame as a head over the ship's canopy where level 0's closing
            // scene cuts to the cockpit; retail draws him only into the screen's buffer. Into the
            // texture it is drawn only at a marker, so it waits a frame.
            if (narrow_buffers && layer == OwnCameraLayer::World && !marked(address, false)) {
                layer = OwnCameraLayer::Texture;
            }

            // The layer decides which map the moby goes in.
            switch (layer) {
                // Drawn into the target at its marker.
                case OwnCameraLayer::Texture:
                    into_texture.emplace(address, &camera);
                    break;
                // Drawn on the screen with its own camera.
                case OwnCameraLayer::Screen:
                    on_screen.emplace(address, &camera);
                    break;
                // Placed in the world's view below.
                case OwnCameraLayer::World:
                    break;
            }

            // A moby the list did not draw is added by the profile.
            if (!drawn(address)) {
                g->render.profile->add_moby(ram, address, state.mobys);
            }
        }
    }
    openrac_infobot_presentation infobot_presentation{};

    const bool presenting_infobot =
        openrac_game_play_host && openrac_game_play_host->infobot_presentation
        && openrac_game_play_host->infobot_presentation(&infobot_presentation);
    const auto ship_parts = g->render.level.ship_shadows
                                ? g->render.profile->space_shadow_parts(ram, state)
                                : std::array<std::uint32_t, 14>{};
    const auto hero_rig = read_hero_shadow_rig(
        openrac_game_front_end,
        g->loaded,
        g->render.scene.hero_shadow_enabled() || presenting_infobot,
        g->render.profile->shadow_directions() != 0
    );

    const bool inspect_bones = debug_overlay::picker_snapshot_needed();
#ifdef OPENRAC_LIGHT_AUTHORING
    auto attached_catalog = enhanced_graphics_available()
                                ? enhanced::current_object_lights(g->render.level.game)
                                : nullptr;

    // A catalogue with no objects has no lights to attach.
    if (attached_catalog && attached_catalog->objects.empty()) {
        attached_catalog.reset();
    }
#endif
    // Also while it glides back: a moby behind the game's camera stays until the view turns away.
    const bool free_camera = debug_overlay::free_camera_drawn();
    // The view a draw distance exception is culled by: the game's own draw distance. Made once.
    std::optional<host::GameState> game_distance_view;
    // Every view of a split screen drawn in this capture: each moby tested from each view's camera
    // (frontend/view_mobys.h), each instance's views kept (Kept::live_views).
    const bool per_view = world_ran && !free_camera && views_drawn >= 2;
    std::array<std::optional<host::GameState>, renderer::kFrameViews> view_distance_views;
    std::vector<std::uint8_t> live_views;
    // The mobys the mods draw with a mesh of their own (interface 1.33), by address.
    const std::vector<mods::MobyModelDraw> model_draws = mods::moby_models_drawn();
    std::unordered_map<std::uint32_t, const mods::MobyModelDraw*> model_overrides;
    std::map<std::pair<int, std::uint32_t>, const mods::MobyModelDraw*> class_overrides;
    // The mods' materials on whole classes (interface 1.34), by class and scope.
    std::map<std::pair<int, std::uint32_t>, mods::MobyMaterial> class_materials;

    // Each class material a mod set, by class and scope.
    for (const mods::ClassMaterialDraw& draw : mods::class_materials()) {
        class_materials.emplace(std::make_pair(draw.oclass, draw.scope), draw.material);
    }

    // Each mesh a mod set: on one moby (scope 0) or on a whole class.
    for (const mods::MobyModelDraw& draw : model_draws) {
        // Scope 0 names one moby by its address.
        if (draw.scope == 0) {
            model_overrides.emplace(draw.address, &draw);
        } else {
            class_overrides.emplace(std::make_pair(draw.oclass, draw.scope), &draw);
        }
    }

    // Each live moby the game holds this tick, the listed ones first and the extra stand-ins after.
    for (std::size_t index = 0; index < state.mobys.size(); ++index) {
        // NOLINTNEXTLINE(misc-const-correctness): set under OPENRAC_LIGHT_AUTHORING
        bool light_only = false;
        const host::LiveMoby& m = state.mobys[index];

        // The Infobot presentation hides the hero and what he owns.
        if (presenting_infobot && (hero_rig.owns(m.address) || m.class_id == 0)) {
            continue;
        }

        // A replacement with class -1 hides the moby.
        if (std::any_of(replacements.begin(), replacements.end(), [&](const auto& v) {
                return v.moby == m.address && v.oclass == -1;
            })) {
            continue;
        }

        const bool extra = index >= listed;

        // Hidden (mode bits 0x81): MobyProc does not draw it (the parked ship while the landing one
        // comes down, Clank's spare parts, Umbris's water plates, whose wave grid is drawn instead).
        if (m.address + 0x36 <= ram.size() && (ram[m.address + 0x34] & 0x81) != 0) {
            continue;
        }

        // A draw distance (+0x32) of 0: MobyProc's distance test never passes, so the game never draws
        // it. Volumes and blockers the levels place as mobys (Veldin's grey box behind the start, the
        // walls of Kalebo III's landing) are such: untextured, they showed as solid grey walls.
        if (!extra && m.address + 0x34 <= ram.size()
            && (ram[m.address + 0x32] | ram[m.address + 0x33]) == 0) {
            continue;
        }

        // Beyond its draw distance, or wholly behind the near plane: MobyProc does not draw it
        // (GameProfile::moby_distance_fade, which gives the fade of the ones it draws). Pokitaru
        // places two mobys of class 1161 with a turn of -5 pi, past the reach of the game's sine;
        // their rows come out thousands long and their spheres thousands of units away, so the
        // game never draws them, while drawn here they covered the sky in cyan. A moby the game
        // draws with a camera of its own (the menus', the vendor's) is not the world camera's to
        // cull or fade.
        const bool own_camera =
            std::any_of(g->moby_cameras.begin(), g->moby_cameras.end(), [&](const auto& c) {
                return c.first == m.address;
            });

        // Hidden when the world's moby pass ran, though shown again by the frame's end: MobyProc
        // did not draw it (Up Your Arsenal's Aquatos hides the Hacker Skidd holds around that pass
        // alone, so it does not show behind his double in his scenes).
        if (!extra && !own_camera
            && std::binary_search(g->world_hidden.begin(), g->world_hidden.end(), m.address)) {
            continue;
        }

        std::optional<std::uint8_t> distance_fade = std::uint8_t{0x80};
        std::uint8_t drawn_views = kEveryView;

        // A listed world moby drawn with the world's camera is culled and faded by its draw
        // distance.
        if (!extra && world_ran && m.address + 0x34 <= ram.size() && !own_camera) {
            // The freecam flies away from the game's camera, whose depth and sides it is not: a
            // moby behind Ratchet is in its view. Kept by its draw distance from the game's camera
            // in any direction, the window's own view of the freecam culls the rest.
            // A class in the game's draw distance exceptions (port/game/<game>/draw_distance.tsv)
            // keeps the game's own draw distance at every Draw distance.
            // The test from `seen`, or from `kept`, its copy at the game's own draw distance.
            const auto fade_from = [&](const host::GameState& seen,
                                       std::optional<host::GameState>& kept) {
                const host::GameState* view = &seen;

                // A class that keeps the game's draw distance is tested at scale 1.
                if (seen.moby_view && g->render.profile->keeps_game_draw_distance(m.class_id)) {
                    // The copy at the game's draw distance is made once a tick.
                    if (!kept) {
                        kept = seen;
                        kept->moby_view->scale = 1.0f;
                    }

                    view = &*kept;
                }

                return free_camera
                           ? host::moby_free_camera_reach(ram.data() + m.address, *view)
                           : g->render.profile->moby_distance_fade(ram.data() + m.address, *view);
            };

            // Split screen: tested from each view's camera.
            if (per_view) {
                // Split screen drawn in one capture: in the views whose own camera's test it
                // passes, at the strongest of their fades (frontend/view_mobys.h).
                const ViewFade seen = fade_in_views(tested_views, [&](std::uint32_t n) {
                    return fade_from(*view_states[n], view_distance_views[n]);
                });
                distance_fade = seen.fade;
                drawn_views = seen.views;
            } else {
                distance_fade = fade_from(state, game_distance_view);
            }
        }

        // A moby the distance test drops is not drawn, unless a light on it still reaches the
        // picture.
        if (!distance_fade) {
#ifdef OPENRAC_LIGHT_AUTHORING
            // An unseen mesh may still carry a light whose sphere reaches visible receivers.
            const auto model = g->render.level.moby_classes.find(m.class_id);

            // A moby whose class has no model, or no catalogue, has no light to keep.
            if (!attached_catalog || model == g->render.level.moby_classes.end()) {
                continue;
            }

            const auto key = enhanced::object_light_key(
                g->render.level, scene::Layer::Mobys, model->second.first
            );
            const auto lights = attached_catalog->objects.find(key);

            // A model with no enabled light is left out.
            if (lights == attached_catalog->objects.end()
                || std::none_of(
                    lights->second.begin(), lights->second.end(), [](const auto& light) {
                        return light.enabled;
                    }
                )) {
                continue;
            }

            light_only = true;
            drawn_views = kEveryView;
#else
            continue;
#endif
        }

        // A tick of own-camera mobys alone draws only those.
        if (only_own_camera
            && std::none_of(g->moby_cameras.begin(), g->moby_cameras.end(), [&](const auto& c) {
                   return c.first == m.address;
               })) {
            continue;
        }

        // A mesh a mod draws this moby with instead (interface 1.33): for the moby it was set on
        // (its address and its class), in the scene when the mod's model was read into it; until
        // then the moby keeps its class's model. It does not need its class to be in the level's.
        const mods::MobyModelDraw* mod_model = nullptr;
        std::uint32_t mod_model_index = 0;
        // The moby's own override first, then its class's in the moby's scope: a moby the game draws
        // with a camera of its own (a menu's, the vendor's: own_camera) is of the menu scope, the
        // others of the world's.
        const mods::MobyModelDraw* wanted = nullptr;

        // The moby's own mesh, set on its address and class.
        if (const auto draw = model_overrides.find(m.address);
            draw != model_overrides.end() && draw->second->oclass == m.class_id) {
            wanted = draw->second;
        } else if (const auto class_draw = class_overrides.find(
                       {m.class_id, own_camera ? OPENRAC_MODEL_MENU : OPENRAC_MODEL_WORLD}
                   );
                   class_draw != class_overrides.end()) {
            // Else its class's mesh in its scope.
            wanted = class_draw->second;
        }

        // A mod's mesh, if any, draws in place of the class's model.
        if (wanted != nullptr) {
            // A hidden mesh hides the moby.
            if (wanted->hidden) {
                continue;
            }

            const auto mesh =
                std::find_if(g->prop_models.begin(), g->prop_models.end(), [&](const auto& held) {
                    return held.first == wanted->mesh;
                });

            // A mesh not read into the scene yet leaves the class's model.
            if (mesh != g->prop_models.end()) {
                mod_model = wanted;
                mod_model_index = mesh->second;
            }
        }

        const auto replacement =
            std::find_if(replacements.rbegin(), replacements.rend(), [&](const auto& v) {
                return v.moby == m.address && g->render.level.moby_classes.contains(v.oclass);
            });
        const auto definition = replacement == replacements.rend()
                                    ? nullptr
                                    : mods::visual_definition(replacement->oclass);
        // NOLINTBEGIN(readability-avoid-nested-conditional-operator): its rac1 branch is owned by P3-02
        const int native_replacement_class =
            replacement == replacements.rend() ? -1
            : g->render.level.game == "rac1"
                ? scene::vendor_preview::model_class(replacement->oclass)
                : replacement->oclass;
        // NOLINTEND(readability-avoid-nested-conditional-operator)
        const int replacement_class =
            definition ? definition->style.source_class : native_replacement_class;
        // The class whose preview framing applies where a definition keeps the game's framing.
        const int preview_class = definition ? definition->style.source_class
                                  : replacement != replacements.rend() ? replacement->oclass
                                                                       : -1;
        const bool replaced =
            replacement != replacements.rend()
            && (scene::preview_replaces_class(
                    replacement->oclass, m.model_class, m.class_id, into_texture.contains(m.address)
                )
                || (cases::source(m.class_id) && replacement->height > 0));
        auto cls =
            g->render.level.moby_classes.find(replaced ? replacement->oclass : m.model_class);

        // A model class the level lacks falls back to the moby's own class.
        if (cls == g->render.level.moby_classes.end() && !m.model_only) {
            cls = g->render.level.moby_classes.find(m.class_id);
        }

        // A class with no model and no mod mesh is not drawn.
        if (cls == g->render.level.moby_classes.end() && mod_model == nullptr) {
            continue;
        }

        scene::Instance instance{cls->second.first, m.matrix, {1, 1, 1, 1}};

        // A moby drawn as its own class takes the texture scroll the game gave that class's data.
        if (std::int16_t st[2]{}; openrac_game_moby_uv_scroll != nullptr && !replaced
                                  && mod_model == nullptr && cls->first == m.class_id
                                  && openrac_game_moby_uv_scroll(m.address, st) != 0) {
            instance.uv_scroll =
                {static_cast<float>(st[0]) / 4096.0f, static_cast<float>(st[1]) / 4096.0f};
        }

        // A moby drawn in another palette of its class (Up Your Arsenal's +0x7E: the multiplayer
        // troopers in their team's colour): the level's copy of the model wearing it, when it has one.
        if (m.palette > 0 && !replaced && cls != g->render.level.moby_classes.end()) {
            const auto copy = g->render.level.palette_models.find({instance.model, m.palette});

            // The level built that palette's copy: draw it instead of the class's own colours.
            if (copy != g->render.level.palette_models.end()) {
                instance.model = copy->second;
            }
        }

        const bool native_gold =
            replaced && replacement->height == 0
            && scene::vendor_preview::normal_weapon_class(replacement_class) != replacement_class
            && scene::vendor_preview::normal_weapon_class(replacement_class) == m.class_id;
        // A styled copy of a world moby's own mesh retains the game's native pose and size.
        const bool native_variant = definition && replacement_class == m.model_class
                                    && replacement->height == 0 && !m.model_only && !own_camera
                                    && !into_texture.contains(m.address)
                                    && !on_screen.contains(m.address);
        const bool custom_pose = replaced && !native_gold && !native_variant;
        const bool replacement_pose = custom_pose || native_gold;
        const std::optional<host::GoldBoltReads> bolt_reads = g->render.profile->gold_bolt_reads();

        const bool native_bolt_pickup = bolt_reads && replaced && !definition
                                        && replacement->height > 0 && replacement_class == 0x46E
                                        && scene::pickup_preview::equipment_source(m.class_id)
                                        && !own_camera;

        // A rac1 Gold Bolt pickup (class 0x46E) is posed as the game's GoldBoltUpdate poses it
        // (assumed).
        if (native_bolt_pickup) {
            // Read the same class scale and animation constants used by
            // GoldBoltUpdate, rather than fitting the bolt into weapon bounds.
            const auto word = [&](std::uint32_t address) {
                std::uint32_t value = 0;

                // A read past the game's memory gives 0.
                if (address + 4 <= ram.size()) {
                    std::memcpy(&value, ram.data() + address, 4);
                }

                return value & 0x1FFFFFFu;
            };
            const auto number = [&](std::uint32_t address) {
                float value = 0;

                // A read past the game's memory gives 0.
                if (address + 4 <= ram.size()) {
                    std::memcpy(&value, ram.data() + address, 4);
                }

                return std::isfinite(value) ? value : 0.0f;
            };
            const auto constants =
                openrac_relocate_level_data(bolt_reads->constants_level, bolt_reads->constants);
            static float class_scale = 0;

            // The class scale of a live Gold Bolt (class 1134), kept across ticks.
            for (const auto& bolt : state.mobys) {
                // Only a Gold Bolt's class header has the scale.
                if (bolt.class_id == 1134) {
                    const auto bolt_class = word(bolt.address + 0x24);

                    // A bolt with a class header gives its scale at +0x24.
                    if (bolt_class) {
                        class_scale = number(bolt_class + 0x24);
                    }

                    // The first bolt with a scale is enough.
                    if (class_scale > 0) {
                        break;
                    }
                }
            }

            // No live bolt gave a scale: the level's moby table is searched.
            if (class_scale <= 0) {
                // Collected level mobys retain their class header until reused.
                const auto first = word(bolt_reads->moby_table);
                const auto end = word(bolt_reads->moby_table_end);

                // A table of whole 0x100-byte records inside the game's memory.
                if (first && end > first && end <= ram.size() && (end - first) % 0x100 == 0) {
                    // Each moby record, its class id at +0xA6.
                    for (auto at = first; at < end; at += 0x100) {
                        std::int16_t id = 0;

                        std::memcpy(&id, ram.data() + at + 0xA6, 2);

                        // A Gold Bolt with a class header gives the scale.
                        if (id == 1134 && word(at + 0x24)) {
                            class_scale = number(word(at + 0x24) + 0x24);
                            break;
                        }
                    }
                }
            }

            renderer::Vec3 home{m.matrix[12], m.matrix[13], m.matrix[14] - 1};

            // The bolt's place is the level's placed moby of its class under it.
            if (const auto source = g->render.level.moby_classes.find(m.class_id);
                source != g->render.level.moby_classes.end()) {
                // Each moby the level placed.
                for (const auto& placed :
                     g->render.level.instances[static_cast<int>(scene::Layer::Mobys)]) {
                    // A placed moby of the class within 0.1 units across is the bolt's home.
                    if (placed.model == source->second.first
                        && std::hypot(placed.matrix[12] - home[0], placed.matrix[13] - home[1])
                               < .1f) {
                        home = {placed.matrix[12], placed.matrix[13], placed.matrix[14]};
                        break;
                    }
                }
            }

            // Advance with native simulation time, independently of a weapon's
            // spin rate and the window refresh rate.
            struct Clock {
                // The tick the clock last moved on; none yet.
                std::uint64_t tick = ~0ull;
                // The simulation seconds the bolt has turned for.
                float seconds = 0;
            };

            static std::map<std::pair<int, std::uint32_t>, Clock> clocks;
            auto& clock = clocks[{g->loaded, m.address}];

            // The clock moves once a tick, only while the world runs outside a menu.
            if (clock.tick != g->index && world_ran && !under_menu) {
                clock.seconds += number(bolt_reads->frame_seconds);
            }

            clock.tick = g->index;
            instance.matrix = scene::pickup_preview::native_gold(
                home,
                clock.seconds,
                class_scale * number(constants),
                number(constants + 4),
                number(constants + 8),
                {number(constants + 0x10),
                 number(constants + 0x14),
                 number(constants + 0x18),
                 number(constants + 0x1C)}
            );
            instance.world_sphere = {};
        }

        // A replacement posed by the port fits and places the item.
        if (custom_pose && !native_bolt_pickup) {
            const bool infobot = replacement_class == 0x2EE;
            const bool panel = into_texture.contains(m.address);

            const bool generic_vendor =
                !infobot && replacement_class != 0x46E && replacement->height == 0;
            const auto& target = g->render.level.models[instance.model];
            const auto& low = infobot && target.preview_bounds ? target.preview_min : target.min;
            const auto& high = infobot && target.preview_bounds ? target.preview_max : target.max;

            // An Infobot faces the camera it is drawn with.
            if (infobot && !cases::source(m.class_id)) {
                const host::GameState* camera = &state;

                // A moby drawn into a texture faces that texture's camera.
                if (const auto own = into_texture.find(m.address); own != into_texture.end()) {
                    camera = own->second;
                } else if (const auto shown = on_screen.find(m.address); shown != on_screen.end()) {
                    // Else a moby drawn on the screen faces its own camera.
                    camera = shown->second;
                }

                instance.matrix = scene::facing_preview(
                    m.matrix,
                    camera->camera_position,
                    camera->forward,
                    panel ? camera->up : renderer::Vec3{0, 0, 1}
                );
            }

            float wanted_height = replacement->height;
            const auto original = g->render.level.moby_classes.find(m.model_class);
            float target_extent = high[2] - low[2];

            // No height asked: the item takes the height of the model it replaces.
            if (wanted_height == 0 && original != g->render.level.moby_classes.end()) {
                const auto& model = g->render.level.models[original->second.first];

                wanted_height = model.max[2] - model.min[2];

                // An Infobot panel and a vendor's item fit 0.72 of the model's largest side.
                if ((infobot && panel) || generic_vendor) {
                    // The native gun's pivot and bind bounds do not frame a tall, animated bot.
                    // Fit its entire idle cycle within a square, leaving room for the labels.
                    wanted_height = 0.72f
                                    * std::max(
                                        {model.max[0] - model.min[0],
                                         model.max[1] - model.min[1],
                                         model.max[2] - model.min[2]}
                                    );
                    target_extent =
                        generic_vendor
                            ? std::max({high[0] - low[0], high[1] - low[1], high[2] - low[2]})
                            : std::max(high[1] - low[1], high[2] - low[2]);
                }
            }

            // A model of a measurable size is scaled to the size wanted, against the moby's own
            // scale.
            if (target_extent > 0.0001f && wanted_height > 0) {
                const float basis = replacement->height > 0
                                        ? std::sqrt(
                                              instance.matrix[8] * instance.matrix[8]
                                              + instance.matrix[9] * instance.matrix[9]
                                              + instance.matrix[10] * instance.matrix[10]
                                          )
                                        : 1.0f;
                const float scale = wanted_height / (target_extent * std::max(basis, 0.0001f));

                // The scale goes on each of the three axis columns.
                for (int col = 0; col < 3; ++col) {
                    // Each component of the column.
                    for (int row = 0; row < 3; ++row) {
                        instance.matrix[col * 4 + row] *= scale;
                    }
                }
            }

            // A generic vendor's item is placed at the centre of the model it replaces.
            if (generic_vendor && original != g->render.level.moby_classes.end()) {
                const auto& model = g->render.level.models[original->second.first];

                const auto center = renderer::transform_point(
                    m.matrix,
                    {(model.min[0] + model.max[0]) * 0.5f,
                     (model.min[1] + model.max[1]) * 0.5f,
                     (model.min[2] + model.max[2]) * 0.5f}
                );

                // The centre is the item's place.
                for (int axis = 0; axis < 3; ++axis) {
                    instance.matrix[12 + axis] = center[axis];
                }
            }

            // An Infobot panel's item and a vendor's item are centred on their bounds.
            if ((infobot && panel) || generic_vendor) {
                // Each of the three world axes.
                for (int axis = 0; axis < 3; ++axis) {
                    // The bounds' centre along each of the model's axes.
                    for (int local = 0; local < 3; ++local) {
                        instance.matrix[12 + axis] -=
                            instance.matrix[local * 4 + axis] * (low[local] + high[local]) * 0.5f;
                    }
                }
            }
        }

        const bool case_preview = g->render.level.game == "rac1" && replaced
                                  && cases::source(m.class_id) && replacement->height > 0
                                  && !own_camera;

        // A rac1 pickup replaced by another item takes the pickup preview's pose.
        if (g->render.level.game == "rac1" && replaced && !native_bolt_pickup
            && scene::pickup_preview::should_adjust(
                m.class_id,
                definition ? replacement->oclass : replacement_class,
                replacement->height,
                own_camera
            )) {
            namespace pickup = scene::pickup_preview;
            const auto& shape = g->render.level.models[instance.model];

            const renderer::Vec3 center{
                (shape.min[0] + shape.max[0]) * .5f,
                (shape.min[1] + shape.max[1]) * .5f,
                (shape.min[2] + shape.max[2]) * .5f
            };
            float angle = 0;

            // The moby's spin angle at +0x48, when the record is in memory (assumed).
            if (m.address + 0x4c <= ram.size()) {
                std::memcpy(&angle, ram.data() + m.address + 0x48, sizeof angle);
            }

            // Every item but the Infobot (class 0x2EE, 750) stands upright and turns around Z.
            if (replacement_class != 0x2EE) {
                // Gold Bolts tumble around randomized X/Y axes. Equipment instead
                // stands upright and turns around Z, with its own saved orientation.
                const float scale = std::sqrt(
                    instance.matrix[0] * instance.matrix[0]
                    + instance.matrix[1] * instance.matrix[1]
                    + instance.matrix[2] * instance.matrix[2]
                );
                const renderer::Vec3 position{
                    instance.matrix[12], instance.matrix[13], instance.matrix[14]
                };
                instance.matrix = renderer::identity();
                instance.matrix[0] = instance.matrix[5] = std::cos(angle) * scale;
                instance.matrix[1] = std::sin(angle) * scale;
                instance.matrix[4] = -std::sin(angle) * scale;
                instance.matrix[10] = scale;

                // The item keeps its place.
                for (int axis = 0; axis < 3; ++axis) {
                    instance.matrix[12 + axis] = position[axis];
                }
            }

            const auto* frame = definition_frame(
                definition.get(),
                m.class_id == 750 ? OPENRAC_VISUAL_ANIMATED_PICKUP : OPENRAC_VISUAL_WORLD
            );
            const auto adjustment = frame != nullptr
                                        ? scene::visual_frame(*frame)
                                        : pickup::get(replacement_class, m.class_id == 750);
            instance.matrix = pickup::apply(instance.matrix, center, angle, adjustment);
            instance.world_sphere = {};
        }

        // A rac1 gold weapon case shows its replacement item at the case's anchor.
        if (case_preview) {
            const auto& shape = g->render.level.models[instance.model];

            const renderer::Vec3 center{
                (shape.min[0] + shape.max[0]) * .5f,
                (shape.min[1] + shape.max[1]) * .5f,
                (shape.min[2] + shape.max[2]) * .5f
            };
            const auto* frame = definition_frame(definition.get(), OPENRAC_VISUAL_DISPLAY_CASE);
            auto entry =
                frame != nullptr ? scene::visual_frame(*frame) : cases::get(replacement_class);

            // Every item uses the case's axes and center, independently of the
            // gold weapon originally displayed in this slot.
            const auto slot =
                std::find_if(cases::cases.begin(), cases::cases.end(), [&](const auto& c) {
                    return c.address == m.address;
                });

            // A case the table knows gives its axes and centre.
            if (slot != cases::cases.end()) {
                instance.matrix = slot->anchor;
                const float yaw = std::atan2(instance.matrix[1], instance.matrix[0]);
                const float x = entry.model.x;
                const float y = entry.model.y;

                entry.model.x = x * std::cos(yaw) - y * std::sin(yaw);
                entry.model.y = x * std::sin(yaw) + y * std::cos(yaw);
                const float scale = 1.5f
                                    / std::max(
                                        {shape.max[0] - shape.min[0],
                                         shape.max[1] - shape.min[1],
                                         shape.max[2] - shape.min[2],
                                         .001f}
                                    );

                // The scale goes on each of the three axis columns.
                for (int col = 0; col < 3; ++col) {
                    // Each component of the column.
                    for (int row = 0; row < 3; ++row) {
                        instance.matrix[col * 4 + row] *= scale;
                    }
                }
            }

            // A spinning item turns half a degree a tick, its roll kept under 10800 degrees.
            if (entry.model.spin) {
                entry.model.roll += float(g->index % 21600) * 0.5f;
            }

            instance.matrix = scene::pickup_preview::apply(instance.matrix, center, 0, entry);
            instance.world_sphere = {};
        }

        // A mod's mesh replaces the model, at the moby's place times the mesh's own matrix.
        if (mod_model != nullptr) {
            // A mesh of a mod's draws in place of the moby's model (interface 1.33, moby_model_slot).
            instance.model = mod_model_index;
            instance.matrix = renderer::multiply(m.matrix, mod_model->matrix);
        }

        instance.lighting_only = light_only;
        instance.gameplay_essential = g->render.profile->gameplay_essential(m.class_id);
        instance.occlusion = m.occlusion;

        // Extra stand-ins and mobys drawn into textures are never culled by the PVS.
        if (extra || into_texture.contains(m.address)) {
            instance.occlusion = scene::Pvs::kAlways;
        }

        // Authored bounds do not cover debug stand-ins or replacement meshes (a mod's mesh, here,
        // has its own).
        if (mod_model == nullptr && !custom_pose && !cls->second.second
            && g->render.level.overridden_models == 0) {
            instance.world_sphere = m.world_sphere;
        }

        // A moby drawn as another model (scene/moby_skin.h): its class's logic, the skin's look, at
        // the skin's scale. Its pose is the skin's own animation, below.
        const scene::MobySkin* skin = nullptr;

        // A moby skin needs the moby's 0x100-byte record in memory.
        if (!g->moby_skins.empty() && m.address + 0x100 <= ram.size()) {
            const int id = g->render.profile->moby_spawn_id(ram.data() + m.address);

            skin = scene::moby_skin(g->moby_skins, id, m.class_id);

            // A moby the skins list gets the skin's look.
            if (skin != nullptr) {
                instance.model = skin->model;
                instance.world_sphere = {};

                // The scale goes on the 12 axis entries, not the translation.
                for (int i = 0; i < 12; ++i) {
                    instance.matrix[static_cast<std::size_t>(i)] *= skin->scale;
                }
            }
        }

        // How MobyProc blends it (ReRAC's MobyBlend, from the game's moby draw). Its vertex alpha is
        // its alpha byte (+0x23) times its distance fade (GameProfile::moby_distance_fade: the last 16
        // units of its draw distance) >> 7. Mode bit 0x200 (+0x34) adds it; the fade below 0x80 or
        // mode bit 8 blends it with the fading alpha test (blend 3: Z written from As 0x08, so a
        // far moby comes in gradually instead of at once); else a vertex alpha below 0x80 blends it
        // at that alpha (the explosions' flashes start at 0x20..0x40 and fade out; a fireball can
        // be spawned below 0x80).
        if (m.address + 0x36 <= ram.size()) {
            // The alpha at which a menu's model shows whole: half of the game's full 0x80.
            constexpr unsigned kMenuFadeEnd = 0x40;
            const std::uint8_t* b = ram.data() + m.address;
            const unsigned mode = b[0x34] | b[0x35] << 8;
            const unsigned fade = distance_fade.value_or(0x80);
            const unsigned alpha = (fade * b[0x23]) >> 7;

            // Its shine distance (+0x73, 0x18 for a class with metal packets, 32 for the Gadgetron
            // logo) for the metal pass, in the tie-only `lights` slot as -1 - distance (mesh.vert).
            if (b[0x73] != 0) {
                instance.lights = -1 - static_cast<int>(b[0x73]);
            }

            // Mode bit 0x200 adds it.
            if ((mode & 0x200) != 0) {
                instance.blend = 2;
                instance.tint[3] = static_cast<float>(alpha) / 128.0f;
            } else if (fade < 0x80 || (mode & 8) != 0) {
                // A distance fade or mode bit 8 blends it with the fading alpha test.
                instance.blend = 3;
                instance.tint[3] = static_cast<float>(alpha) / 128.0f;
            } else if (own_camera && alpha < kMenuFadeEnd) {
                // A menu's model (the vendor's item) fades in as one piece, in half the game's
                // time (render only: the game ramps the byte by 3 a tick, 43 ticks (measured), and
                // its byte is untouched). Fully clear, it lays no depth.
                instance.blend = 1;
                instance.tint[3] = static_cast<float>(alpha) / static_cast<float>(kMenuFadeEnd);
                instance.fades_whole = alpha > 0;
            } else if (alpha < 0x80 && !own_camera) {
                // A world moby below full alpha, blended at it.
                instance.blend = 1;
                instance.tint[3] = static_cast<float>(alpha) / 128.0f;
            }
        }

        // Its light word (+0x38: set 0, set 1, the cross-fade) and ambient colour (+0x3C), as
        // MobyProc reads them to light it.
        if (!g->render.level.light_sets.empty() && m.address + 0x100 <= ram.size()) {
            const std::uint8_t* b = ram.data() + m.address;

            instance.moby_light =
                {static_cast<float>(b[0x38]),
                 static_cast<float>(b[0x39]),
                 static_cast<float>(b[0x3A]) / 256.0f,
                 1.0f};
            // w: with mode bit 0x10, 1 + its glow word's RGB (+0x90 in Ratchet & Clank), which
            // MobyProc's glow list draws its glow packets in; 0 without (a 24-bit integer is exact
            // in a float).
            const std::uint32_t at = g->render.profile->moby_glow_word();

            const std::uint32_t glow =
                static_cast<std::uint32_t>(b[at] | b[at + 1] << 8 | b[at + 2] << 16);
            instance.moby_ambient =
                {b[0x3C] / 128.0f,
                 b[0x3D] / 128.0f,
                 b[0x3E] / 128.0f,
                 (b[0x34] & 0x10) != 0 ? static_cast<float>(glow) + 1.0f : 0.0f};

            // Up to kPointLitMobys mobys near a point light take it.
            if (point_bank != 0 && point_lit.size() < kPointLitMobys) {
                // A moby with no point light near it takes none.
                if (const auto light = moby_point_light(ram, point_bank, m.address, point_rules)) {
                    point_lit.push_back(*light);
                    instance.moby_light[0] += 256.0f * static_cast<float>(point_lit.size());
                }
            }
        }

        // Preserve explicit gameplay colour writes while that RGB is still
        // current. Countdown crates restore their saved colour between flashes;
        // once restored they automatically resume normal GI. No class whitelist.
        if (m.address + 0x3f <= ram.size()) {
            const auto* b = ram.data() + m.address;
            const unsigned colour = b[0x3c] | b[0x3d] << 8 | b[0x3e] << 16;

            // A colour the game's script wrote and still holds keeps it, marked by w -1.
            if (g->scripted_moby_colours.matches(g->loaded, m.address, colour)) {
                instance.moby_light[3] = -1.0f;
            }
        }

        // A rac1 vendor preview drawn with its own camera turns as the preview table says.
        if (g->render.level.game == "rac1" && own_camera && replacement != replacements.rend()
            && replacement->height == 0 && !into_texture.contains(m.address)
            && !on_screen.contains(m.address)) {
            namespace preview = scene::vendor_preview;
            const auto* frame = definition_frame(definition.get(), OPENRAC_VISUAL_PREVIEW);
            const auto a = frame != nullptr ? scene::visual_frame(*frame).model
                                            : preview::get(preview::key(preview_class, true));
            const auto& shape = g->render.level.models[instance.model];

            const renderer::Vec3 pivot{
                (shape.min[0] + shape.max[0]) * .5f,
                (shape.min[1] + shape.max[1]) * .5f,
                (shape.min[2] + shape.max[2]) * .5f
            };
            float spin_angle = 0;

            // The moby's spin angle at +0x48, when the record is in memory (assumed).
            if (m.address + 0x4c <= ram.size()) {
                std::memcpy(&spin_angle, ram.data() + m.address + 0x48, sizeof spin_angle);
            }

            instance.matrix = preview::can_hologram_basis(instance.matrix, replacement_class);
            instance.matrix = preview::orient(
                preview::freeze_spin(instance.matrix, spin_angle, a.spin), a, pivot, true
            );

            // A preview with a pivot turns around it, seen from the camera the moby is drawn with.
            if (a.pivot_enabled) {
                auto view = state.view();

                // The camera of the moby's own, if it has one.
                for (const auto& [address, camera] : g->moby_cameras) {
                    // The moby's own camera.
                    if (address == m.address) {
                        view = camera.view();
                        break;
                    }
                }

                instance.matrix = preview::spin_pivot(
                    instance.matrix, a.spin ? spin_angle : 0, a, {view[0], view[4], view[8]}
                );
            }
        }

        // Drawn by the game with a camera of its own: placed so the world's camera sees it where
        // that camera did (M' = V_world^-1 V_own M), as ReRAC draws the menu's frame objects.
        for (const auto& [address, camera] : g->moby_cameras) {
            // A moby drawn into a texture keeps its own camera's space.
            if (into_texture.contains(m.address)) {
                break;
            }

            // A moby drawn with its own camera at full light is one of the 2D layer's.
            if (address == m.address && instance.moby_light[3] == 1.0f) {
                // One of the 2D layer's: in a picture wider than the game's it is cut at the game's
                // picture's sides (mesh.vert), where those parked beside the screen stay unseen.
                instance.moby_light[3] = 2.0f;
            }

            // A moby of another camera's space is never culled with the world's.
            if (address == m.address) {
                instance.world_sphere = {};  // this object belongs to another camera's space
                instance.occlusion = scene::Pvs::kAlways;
            }

            // Drawn on the screen with its own camera: not placed in the world's.
            if (address == m.address && on_screen.contains(m.address)) {
                break;
            }

            // A moby whose camera differs from the world's is moved into the world's view.
            if (address == m.address
                && (camera.camera_position != state.camera_position
                    || camera.forward != state.forward)) {
                instance.matrix = renderer::multiply(
                    rigid_inverse(state.view()), renderer::multiply(camera.view(), instance.matrix)
                );
                break;
            }
        }

        // A mod's material on it (interface 1.23), wherever it is drawn: the world or a target.
        if (const auto material = materials.find(m.address); material != materials.end()) {
            apply_mod_material(instance, material->second);
        } else if (const auto by_class = class_materials.find(
                       {m.class_id, own_camera ? OPENRAC_MODEL_MENU : OPENRAC_MODEL_WORLD}
                   );
                   by_class != class_materials.end()) {
            // Its class's (interface 1.34), when it has none of its own.
            apply_mod_material(instance, by_class->second);
        }

        // NOLINTNEXTLINE(misc-const-correctness): set under OPENRAC_LIGHT_AUTHORING
        bool attached_bones = false;
#ifdef OPENRAC_LIGHT_AUTHORING
        // A moby whose model has lights fixed to its bones needs those joints posed.
        if (attached_catalog && !attached_catalog->objects.empty()) {
            const auto lights = attached_catalog->objects.find(
                enhanced::object_light_key(g->render.level, scene::Layer::Mobys, instance.model)
            );
            attached_bones =
                lights != attached_catalog->objects.end()
                && std::any_of(lights->second.begin(), lights->second.end(), [](const auto& light) {
                       return light.enabled && !light.bone.empty();
                   });
        }
#endif

        // Unweighted joints are needed only by bone attachments or explicit developer inspection.
        const auto& model = g->render.level.models[instance.model];

        int joints = 0;

        // A preview's pose numbers the model's bones when it has any; else the model's joints, or
        // all its bones when they are needed.
        if (replacement_pose) {
            joints = model.preview_poses.empty() ? 0 : int(model.bones.size());
        } else {
            joints = std::max(
                model.joints, (inspect_bones || attached_bones) ? int(model.bones.size()) : 0
            );
        }

        // A mod's mesh is rigid: the game's palette would number another mesh's joints wrongly.
        if (mod_model != nullptr) {
            joints = 0;
        }

        // A skinned moby takes the skin's pose, not the game's.
        if (skin != nullptr) {
            // The skin's animation for the class's sequence, from when the sequence began.
            const int sequence = ram[m.address + g->render.profile->moby_anim_fields() + 2];

            const auto pose =
                animate ? scene::prop_rig_palette(
                              skin->rig,
                              scene::moby_skin_animation(*skin, sequence),
                              scene::moby_skin_seconds(g->moby_skins, m.address, sequence),
                              true
                          )
                        : std::vector<std::array<float, 16>>{};
            joints = 0;

            // An animation with no pose at this time leaves the moby unposed.
            if (!pose.empty()) {
                instance.palette = static_cast<int>(palette.size());
                palette.insert(palette.end(), pose.begin(), pose.end());
                joints = static_cast<int>(pose.size());
            }
        } else if (animate && replacement_pose && !model.preview_poses.empty()) {
            // A replaced moby with preview poses cycles them one a tick.
            const auto& pose = model.preview_poses[g->index % model.preview_poses.size()];

            instance.palette = int(palette.size());
            palette.insert(palette.end(), pose.begin(), pose.end());
        }

        // Each 100 ticks, the hero (class 0) is logged.
        if (debug && g->index % 100 == 0 && m.class_id == 0) {
            // The hero, for bring-up: where he is and what his animation fields and pose say.
            const auto pose = scene::moby_palette(ram, m.address);
            const std::uint8_t* b = ram.data() + m.address;
            const std::uint32_t anim = g->render.profile->moby_anim_fields();
            float t = 0.0f;

            std::memcpy(&t, b + anim + 4, 4);
            bool finite = !pose.empty();

            // A pose is finite when every number in it is, and under 1e6.
            for (const auto& f : pose) {
                // Each row of the joint's matrix.
                for (const auto& row : f) {
                    // Each number of the row.
                    for (const float x : row) {
                        finite = finite && std::isfinite(x) && std::fabs(x) < 1.0e6f;
                    }
                }
            }

            log::info(
                "  hero at {:#x}: position {:.2f} {:.2f} {:.2f}, scale {:.3f}, "
                "keys {}:{} -> {}:{} t {:.3f}, {} joints posed ({} in the mesh), {}, mode {:#x}",
                m.address,
                m.matrix[12],
                m.matrix[13],
                m.matrix[14],
                m.matrix[0],
                b[anim + 2],
                b[anim],
                b[anim + 3],
                b[anim + 1],
                t,
                pose.size(),
                joints,
                finite ? "finite" : "NOT finite",
                static_cast<unsigned>(b[0x34] | b[0x35] << 8)
            );
        }

        // Its pose, evaluated after the loop with the others' on several threads.
        if (animate && joints > 0 && skin == nullptr && !replacement_pose) {
            const bool target = into_texture.contains(m.address) || on_screen.contains(m.address);

            pose_jobs.push_back(
                {m.address, joints, target, target ? target_mobys.size() : live.size()}
            );
        }

        // Only world instances attach to water; menu and render-to-texture previews keep their poses.
        instance.floats_on_water = g->render.profile->floats_on_water(m.class_id)
                                   && instance.moby_light[3] < 1.5f
                                   && !into_texture.contains(m.address);

        // A moby the list draws into a texture goes with that target, not into the world.
        if (const auto t = into_texture.find(m.address); t != into_texture.end()) {
            target_mobys.push_back({m.address, instance, *t->second});

            // A rac1 vendor preview (no height) keeps the item class its picture shows.
            if (g->render.level.game == "rac1" && replacement != replacements.rend()
                && replacement->height == 0) {
                const auto* frame = definition_frame(definition.get(), OPENRAC_VISUAL_INSET);

                target_mobys.back().preview_item_class =
                    frame != nullptr ? replacement->oclass : preview_class;
                if (frame != nullptr) {
                    target_mobys.back().visual_frame = *frame;
                }
            }

            target_mobys.back().camera.focal_x = frame_focal[0];
            target_mobys.back().camera.focal_y = frame_focal[1];
            continue;
        }

        // A moby drawn on the screen with a camera of its own goes with that camera.
        if (const auto t = on_screen.find(m.address); t != on_screen.end()) {
            target_mobys.push_back({m.address, instance, *t->second, true});
            continue;
        }

        const bool owned_by_hero = hero_rig.owns(m.address);

        // Keep the body fallback for games without an attachment callback or during state transitions.
        instance.hero_shadow_anchor = hero_rig.anchors(m.address, m.class_id == 0 && !extra);
        instance.ship_shadow_anchor = ship_parts.front() != 0 && m.address == ship_parts.front();
        instance.ship_shadow_part =
            ship_parts.front() != 0 && m.address != 0
            && std::find(ship_parts.begin(), ship_parts.end(), m.address) != ship_parts.end();
        instance.hero_shadow_caster =
            (owned_by_hero || instance.hero_shadow_anchor || instance.ship_shadow_part)
            && openrac_game_has_level(g->loaded) && instance.moby_light[3] < 1.5f
            && instance.tint[3] > 0;
        instance.gameplay_essential |=
            owned_by_hero || instance.hero_shadow_anchor || instance.ship_shadow_part;
        instance.hero = owned_by_hero || instance.hero_shadow_anchor;

        // A rac1 vendor preview drawn with its own camera moves by the preview's offset, in pixels
        // at its depth.
        if (g->render.level.game == "rac1" && own_camera && replacement != replacements.rend()
            && replacement->height == 0) {
            namespace preview = scene::vendor_preview;
            const auto* frame = definition_frame(definition.get(), OPENRAC_VISUAL_PREVIEW);
            const auto a = frame != nullptr ? scene::visual_frame(*frame).model
                                            : preview::get(preview::key(preview_class, true));

            const auto eye = renderer::transform_point(
                state.view(), {instance.matrix[12], instance.matrix[13], instance.matrix[14]}
            );
            const float pixel = std::abs(eye[2]) / std::max(state.focal_x, 1.0f);

            // The offset along the camera's left and up axes.
            for (int axis = 0; axis < 3; ++axis) {
                instance.matrix[12 + axis] +=
                    pixel * (-a.x * state.left[axis] - a.y * state.up[axis]);
            }

            instance.world_sphere = {};
        }

        live_joints.push_back(instance.palette >= 0 ? joints : 0);

        // Each lit level moby casts its own shadow (moby_light w over 1.5 is UI); the hero's goes
        // here too only where the profile says so, else on its own below.
        if ((hero_in_sets || !instance.hero_shadow_anchor)
            && g->render.profile->shadow_directions() != 0 && openrac_game_has_level(g->loaded)
            && animate && !extra && instance.moby_light[3] < 1.5f && instance.tint[3] > 0.0f) {
            const auto directions = OPENRAC_DATA(g->render.profile->shadow_directions());

            const auto cast =
                g->render.profile->shadow_slab_on_up_axis()
                    ? scene::moby_shadow_state_on_axis(ram, m.address, directions, state.view())
                    : scene::moby_shadow_state(ram, m.address, directions, state.view());

            // A moby whose shadow is off this tick casts none.
            if (cast.enabled) {
                // A sleeping moby's shadow takes the pose it is drawn in.
                const auto keys =
                    animate_sleeping ? g->sleeping_mobys.keys(ram, m.address) : std::nullopt;
                auto capsules = scene::moby_shadows(
                    ram, m.address, m.matrix, cast.scale, keys ? &*keys : nullptr
                );

                // Each 100 ticks, the shadow is logged.
                if (debug && g->index % 100 == 0) {
                    log::info(
                        "Moby shadow {:#x} class {}: {} proxies, slot {}, extrusion {:.2f} {:.2f} "
                        "{:.2f}, slab {:.3f}..{:.3f}, scale {:.3f}",
                        m.address,
                        m.class_id,
                        capsules.size(),
                        cast.direction_index,
                        cast.extrusion[0],
                        cast.extrusion[1],
                        cast.extrusion[2],
                        cast.heights[0],
                        cast.heights[1],
                        cast.scale
                    );
                }

                // A moby with no shadow proxies adds no set.
                if (!capsules.empty()) {
                    shadow_sets.push_back(
                        {m.address, std::move(capsules), cast.extrusion, cast.heights}
                    );
                }
            }
        }

        // Else the hero's anchor casts his shadow, with his props and interpolation.
        if (!hero_in_sets && g->render.profile->shadow_directions() != 0
            && openrac_game_has_level(g->loaded) && animate && instance.hero_shadow_anchor
            && instance.moby_light[3] < 1.5f && instance.tint[3] > 0.0f) {
            const auto directions = OPENRAC_DATA(g->render.profile->shadow_directions());

            shadow_state = scene::moby_shadow_state(ram, m.address, directions, state.view());

            // The game draws the hero's shadow this tick.
            if (shadow_state.enabled) {
                shadows = scene::moby_shadows(ram, m.address, m.matrix, shadow_state.scale);
                shadow_moby = m.address;
            }

            // Each 100 ticks, the hero's shadow is logged.
            if (debug && g->index % 100 == 0) {
                log::info(
                    "Hero shadow: {} proxies, slot {}, table {:#x}, "
                    "extrusion {:.2f} {:.2f} {:.2f}, slab {:.3f}..{:.3f}, scale {:.3f}",
                    shadows.size(),
                    shadow_state.direction_index,
                    directions,
                    shadow_state.extrusion[0],
                    shadow_state.extrusion[1],
                    shadow_state.extrusion[2],
                    shadow_state.heights[0],
                    shadow_state.heights[1],
                    shadow_state.scale
                );
            }
        }

        // In rac1's level 1 with enhanced graphics, the hero's palms disturb the water (assumed:
        // joints 56 and 76).
        if (animate && instance.hero_shadow_anchor && g->render.game.starts_with("rac1-")
            && g->loaded == 1 && enhanced_graphics_available() && settings::get().enhanced_graphics
            && settings::get().modern_water) {
            const auto pose = scene::moby_pose_matrices(ram, m.address);
            // Ratchet's two palm roots, identified by their finger children in the
            // extracted class-0 skeleton; joint 56 also carries the wrench attachment.
            // NOLINTNEXTLINE(readability-identifier-naming): in a rac1 branch, owned by P3-02
            constexpr std::array<unsigned, 2> palms{56, 76};

            // Each of the two palms.
            for (unsigned hand = 0; hand < palms.size(); ++hand) {
                // A skeleton with fewer joints has no such palm.
                if (palms[hand] >= pose.size()) {
                    continue;
                }

                const auto& translation = pose[palms[hand]][3];

                const auto point = renderer::transform_point(
                    m.matrix,
                    {translation[0] / 1024.f, translation[1] / 1024.f, translation[2] / 1024.f}
                );

                // A palm whose place is not finite is not used.
                if (std::all_of(point.begin(), point.end(), [](float value) {
                        return std::isfinite(value);
                    })) {
                    water_hands[hand] = point;
                }
            }
        }

        // Per-view drawing gives each moby the views it is drawn in.
        if (per_view) {
            live_views.resize(live.size(), kEveryView);
            live_views.push_back(drawn_views);
        }

        live.push_back(instance);
        live_addresses.push_back(m.address);
    }

    // An Infobot presentation of a special item plays that item's clip at the presentation's
    // anchor.
    if (!only_own_camera && !under_menu && presenting_infobot
        && infobot_presentation.special_item) {
        const auto found = g->special_pickup_clips.find(infobot_presentation.special_item);

        // An item with no clip loaded draws nothing.
        if (found != g->special_pickup_clips.end()) {
            const auto& clip = found->second;

            // Items 407, 37 and 1002 face the camera (assumed: their clips are made facing it).
            const bool face_camera = infobot_presentation.special_item == 407
                                     || infobot_presentation.special_item == 37
                                     || infobot_presentation.special_item == 1002;
            const float angle = infobot_presentation.yaw - (face_camera ? 0 : clip.yaw);
            auto anchor = renderer::identity();

            anchor[0] = anchor[5] = std::cos(angle);
            anchor[1] = std::sin(angle);
            anchor[4] = -anchor[1];

            // An item that faces the camera stands upright first.
            if (face_camera) {
                anchor = renderer::multiply(anchor, clip.upright);
            }

            // The anchor's place.
            for (int axis = 0; axis < 3; ++axis) {
                anchor[12 + axis] = infobot_presentation.position[axis];
            }

            int index = 0;

            // Each actor of the clip at the clip's frame for this time.
            for (const auto& actor : clip.actors) {
                const auto tick = std::min(
                    std::size_t(std::max(0.0f, infobot_presentation.time) * clip.fps),
                    actor.frames.size() - 1
                );
                const auto& frame = actor.frames[tick];
                renderer::Vec3 relative{};

                // The actor's place relative to the clip's origin, scaled.
                for (int axis = 0; axis < 3; ++axis) {
                    relative[axis] =
                        (frame.position[axis] - clip.origin[axis]) * infobot_presentation.scale;
                }

                scene::Instance instance;

                instance.model = actor.model;
                instance.matrix = renderer::multiply(
                    anchor,
                    renderer::multiply(
                        renderer::translation(relative),
                        renderer::scale(actor.scale * infobot_presentation.scale)
                    )
                );

                // An actor with a pose takes palette slots for it.
                if (!frame.pose.empty()) {
                    instance.palette = int(palette.size());
                    palette.insert(palette.end(), frame.pose.begin(), frame.pose.end());
                }

                instance.occlusion = scene::Pvs::kAlways;
                instance.moby_light = {0, 0, 0, 1};
                instance.gameplay_essential = true;
                live.push_back(instance);
                live_addresses.push_back(0xFFFFFD00u + unsigned(index++));
                live_joints.push_back(0);
            }
        }
    }

    // The plain Infobot presentation draws the Infobot model, opened by the presentation's amount.
    if (!only_own_camera && !under_menu && g->infobot_pickup_model >= 0 && openrac_game_play_host
        && openrac_game_play_host->infobot_presentation) {
        openrac_infobot_presentation presentation{};

        // A presentation of a special item is drawn by its clip above.
        if (openrac_game_play_host->infobot_presentation(&presentation)
            && !presentation.special_item) {
            const auto id = std::uint32_t(g->infobot_pickup_model);
            const auto& model = g->render.level.models[id];
            const auto& poses = g->infobot_pickup_poses;

            // No poses were loaded for the Infobot: it is not drawn.
            if (!poses.empty()) {
                scene::Instance bot;

                bot.model = id;
                auto anchor = renderer::identity();

                // The anchor's place.
                for (int axis = 0; axis < 3; ++axis) {
                    anchor[12 + axis] = presentation.position[axis];
                }

                bot.matrix =
                    scene::facing_preview(anchor, state.camera_position, state.forward, {0, 0, 1});
                const float scale =
                    1.2f * presentation.scale / std::max(model.max[2] - model.min[2], 0.001f);
                const renderer::Vec3 center{
                    (model.min[0] + model.max[0]) * 0.5f,
                    (model.min[1] + model.max[1]) * 0.5f,
                    model.min[2]
                };

                // The scale and the centring move each of the three axis columns.
                for (int col = 0; col < 3; ++col) {
                    // Each component of the column.
                    for (int row = 0; row < 3; ++row) {
                        bot.matrix[col * 4 + row] *= scale;
                        bot.matrix[12 + row] -= bot.matrix[col * 4 + row] * center[col];
                    }
                }

                // Open the display. Reverse the same poses to close;
                // the presentation's world anchor never moves or flies away.
                const auto frame = std::size_t(
                    std::clamp(presentation.openness, 0.0f, 1.0f) * float(poses.size() - 1)
                );
                auto pose = poses[frame];
                const auto root = renderer::inverse_affine(pose[0]).value_or(renderer::identity());

                // Each joint is made relative to the root joint.
                for (auto& joint : pose) {
                    joint = renderer::multiply(root, joint);
                }

                bot.palette = int(palette.size());
                palette.insert(palette.end(), pose.begin(), pose.end());
                bot.occlusion = scene::Pvs::kAlways;
                bot.moby_light = {0, 0, 0, 1};
                // Native class 750 uses glow RGB 0x8C8C8C. These unlit packets
                // contain the cyan eye/chest textures; zero makes them black.
                bot.moby_ambient[3] = float(0x8C8C8C) + 1.0f;
                bot.gameplay_essential = true;
                live.push_back(bot);
                live_addresses.push_back(0xFFFFFE00u);
                live_joints.push_back(0);
            }
        }
    }

    // The mods' props (interface 1.12): their meshes where the mods posed them, lit as a moby of the
    // level is, identified across frames by a key no game address takes.
    if (!only_own_camera && !under_menu) {
        const std::vector<mods::PropDraw> props = mods::props_drawn();

        // Each prop a mod drew this tick.
        for (std::size_t i = 0; i < props.size(); ++i) {
            const auto model =
                std::find_if(g->prop_models.begin(), g->prop_models.end(), [&](const auto& m) {
                    return m.first == props[i].mesh;
                });

            // A prop whose mesh is not loaded is not drawn.
            if (model == g->prop_models.end()) {
                continue;
            }

            renderer::Mat4 place = props[i].matrix;

            // Fixed to a moby's joint (interface 1.18, prop_attach): drawn only while that moby is,
            // at the joint's frame as the moby is drawn now, times the prop's offset there.
            if (props[i].attached_moby != 0) {
                const auto moby =
                    std::find_if(state.mobys.begin(), state.mobys.end(), [&](const auto& m) {
                        return m.address == props[i].attached_moby;
                    });

                // A prop fixed to a moby not drawn this tick is not drawn either.
                if (moby == state.mobys.end()
                    || std::find(live_addresses.begin(), live_addresses.end(), moby->address)
                           == live_addresses.end()) {
                    continue;
                }

                const auto pose = scene::moby_pose_matrices(ram, moby->address);

                // A joint the moby's pose does not have leaves the prop out.
                if (props[i].attached_joint < 0
                    || static_cast<std::size_t>(props[i].attached_joint) >= pose.size()) {
                    continue;
                }

                // Its rows are the images of the joint's axes, then its place in packed units.
                const auto& f = pose[static_cast<std::size_t>(props[i].attached_joint)];

                const renderer::Mat4 joint{
                    f[0][0],
                    f[0][1],
                    f[0][2],
                    0.0f,
                    f[1][0],
                    f[1][1],
                    f[1][2],
                    0.0f,
                    f[2][0],
                    f[2][1],
                    f[2][2],
                    0.0f,
                    f[3][0] / 1024.0f,
                    f[3][1] / 1024.0f,
                    f[3][2] / 1024.0f,
                    1.0f,
                };
                // The joint's frame in the world, its axes made unit again: the moby's own scale
                // (Ratchet's is about 0.15) stays out, so the offset and the prop's mesh are in the
                // game's units.
                renderer::Mat4 frame = renderer::multiply(moby->matrix, joint);

                // Each of the three axis columns is made unit length.
                for (int c = 0; c < 3; ++c) {
                    const float* axis = &frame[4 * static_cast<std::size_t>(c)];

                    const float length =
                        std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);

                    // A collapsed axis (shorter than 1e-6) is left as it is rather than divided by
                    // nothing.
                    if (length > 1e-6f) {
                        // The axis's three components.
                        for (int r = 0; r < 3; ++r) {
                            frame[4 * static_cast<std::size_t>(c) + static_cast<std::size_t>(r)] /=
                                length;
                        }
                    }
                }

                place = renderer::multiply(frame, props[i].matrix);
                mods::prop_placed(props[i].id, place);  // where the mod's prop_frame finds it
            }

            scene::Instance instance{model->second, place, props[i].tint};

            instance.moby_light = {0.0f, 0.0f, 0.0f, 1.0f};
            instance.occlusion = scene::Pvs::kAlways;
            instance.blend = props[i].blend;
            // A skin the mod gave it (interface 1.33): the mesh's joints, one matrix each in the
            // scene's palette, in the mesh's own coordinates as mesh.vert applies them, a joint the
            // mod left out as it is stored (identity). A mesh with no skin takes none.
            int joints = 0;

            // A skin is applied only to a mesh the level has loaded.
            if (props[i].skin && model->second < g->render.level.models.size()) {
                joints = g->render.level.models[model->second].joints;
            }

            // A skinned mesh takes its palette slots: the mod's matrices, then identity for joints
            // the mod left out.
            if (joints > 0) {
                instance.palette = static_cast<int>(palette.size());
                const auto& skin = *props[i].skin;

                const scene::LevelScene::JointColumns stored{
                    1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1
                };

                // One matrix for each of the mesh's joints.
                for (std::size_t j = 0; j < static_cast<std::size_t>(joints); ++j) {
                    palette.push_back(j < skin.size() ? skin[j] : stored);
                }
            } else if (props[i].animation >= 0) {
                // A prop playing an animation takes its rig's pose instead.
                // A skinned prop in its animation (prop_animate): its palette after the mobys'.
                const auto rig =
                    std::find_if(g->prop_rigs.begin(), g->prop_rigs.end(), [&](const auto& r) {
                        return r.first == props[i].mesh;
                    });

                // A mesh with no rig of its own plays nothing.
                if (rig != g->prop_rigs.end()) {
                    const auto pose = scene::prop_rig_palette(
                        rig->second, props[i].animation, props[i].seconds, props[i].loop
                    );

                    // An animation with no pose at this time leaves the prop unskinned.
                    if (!pose.empty()) {
                        instance.palette = static_cast<int>(palette.size());
                        palette.insert(palette.end(), pose.begin(), pose.end());
                        joints = static_cast<int>(pose.size());
                    }
                }
            }

            // Blended props are drawn with the mobys' blended groups; 0xFFFFFF00 plus the prop's id
            // is its address.
            if (instance.blend != 0) {
                // A glow or a spark: drawn with the mobys' blended groups, no shadow.
                live.push_back(instance);
                live_addresses.push_back(0xFFFFFF00u + static_cast<std::uint32_t>(props[i].id));
                live_joints.push_back(joints);
                continue;
            }

            // A prop casts the hero's kind of shadow (a board under his feet goes with his): in the
            // Enhanced shadow map as his equipment does, and, while the game draws his shadow, as
            // one capsule along the mesh's longer side, half its shorter side thick.
            instance.hero_shadow_caster = openrac_game_has_level(g->loaded);

            // Only while the game draws the hero's shadow, and only for a mesh the level has
            // loaded.
            if (shadow_moby != 0 && model->second < g->render.level.models.size()) {
                const scene::Model& mesh = g->render.level.models[model->second];

                const renderer::Vec3 size{
                    mesh.max[0] - mesh.min[0], mesh.max[1] - mesh.min[1], mesh.max[2] - mesh.min[2]
                };
                // The mesh's up is its shortest side; the capsule runs along the longest.
                int along = 0;
                int across = 0;

                // The longest of the three sides.
                for (int k = 1; k < 3; ++k) {
                    along = size[k] > size[along] ? k : along;
                }

                int up = along == 0 ? 1 : 0;

                // The shortest of the other two sides.
                for (int k = 0; k < 3; ++k) {
                    up = k != along && size[k] < size[up] ? k : up;
                }

                across = 3 - along - up;
                renderer::Vec3 a{};
                renderer::Vec3 b{};

                // Both ends start at the mesh's centre.
                for (int k = 0; k < 3; ++k) {
                    a[k] = b[k] = 0.5f * (mesh.min[k] + mesh.max[k]);
                }

                const float radius = 0.5f * size[across];

                a[along] = mesh.min[along] + radius;
                b[along] = mesh.max[along] - radius;
                renderer::ShadowCapsule capsule;

                capsule.a = renderer::transform_point(place, a);
                capsule.b = renderer::transform_point(place, b);
                // The matrix's scale along the side the radius was measured on.
                const renderer::Vec3 o = renderer::transform_point(place, renderer::Vec3{});
                renderer::Vec3 unit{};

                unit[across] = 1.0f;
                const renderer::Vec3 u = renderer::transform_point(place, unit);

                const float scale = std::sqrt(
                    (u[0] - o[0]) * (u[0] - o[0]) + (u[1] - o[1]) * (u[1] - o[1])
                    + (u[2] - o[2]) * (u[2] - o[2])
                );
                capsule.radius_a = capsule.radius_b = radius * scale;
                capsule.segments_a = capsule.segments_b = 8;
                shadows.push_back(capsule);
            }

            live.push_back(instance);
            live_addresses.push_back(0xFFFFFF00u + static_cast<std::uint32_t>(props[i].id));
            live_joints.push_back(joints);
        }
    }

    // The poses: each a pure function of the game's memory, evaluated in parallel (the costliest
    // part of reading the scene, about 1.5 ms a tick for 180 mobys on a phone's fast core), then
    // given palette slots in the loop's order, as one thread gave them.
    std::vector<std::optional<scene::AnimKeys>> sleeping_keys(pose_jobs.size());

    // Sleeping mobys take their resting keys first, on this thread, as the pose jobs read them.
    if (animate_sleeping) {
        // One set of keys for each pose job.
        for (std::size_t i = 0; i < pose_jobs.size(); ++i) {
            sleeping_keys[i] = g->sleeping_mobys.keys(ram, pose_jobs[i].address);
        }
    }

    std::vector<std::vector<assets::rac1::JointMatrix>> poses(pose_jobs.size());

    parallel::for_each(pose_jobs.size(), [&](std::size_t i) {
        poses[i] = sleeping_keys[i]
                       ? scene::moby_palette(ram, pose_jobs[i].address, *sleeping_keys[i])
                       : scene::moby_palette(ram, pose_jobs[i].address);
    });

    // The poses take their palette slots in the loop's order.
    for (std::size_t k = 0; k < pose_jobs.size(); ++k) {
        const PoseJob& job = pose_jobs[k];
        const auto& pose = poses[k];

        // A moby with no pose keeps no palette.
        if (pose.empty()) {
            continue;
        }

        scene::Instance& instance = job.target ? target_mobys[job.index].instance : live[job.index];

        instance.palette = static_cast<int>(palette.size());

        // A moby the list draws into a texture keeps its joint count with its target.
        if (!job.target) {
            live_joints[job.index] = job.joints;
        }

        // One column set for each of the moby's joints, identity past the pose's end.
        for (int j = 0; j < job.joints; ++j) {
            // Columns: the images of the axes, then the translation, which the palette has in
            // packed units (the mesh is in packed units / 1024).
            scene::LevelScene::JointColumns c{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

            // A joint past the pose's end stays identity.
            if (static_cast<std::size_t>(j) < pose.size()) {
                const auto& f = pose[static_cast<std::size_t>(j)];

                // The three axis columns.
                for (int i = 0; i < 3; ++i) {
                    c[4 * i + 0] = f[i][0];
                    c[4 * i + 1] = f[i][1];
                    c[4 * i + 2] = f[i][2];
                    c[4 * i + 3] = 0.0f;
                }

                c[12] = f[3][0] / 1024.0f;
                c[13] = f[3][1] / 1024.0f;
                c[14] = f[3][2] / 1024.0f;
                c[15] = 1.0f;
            }

            palette.push_back(c);
        }
    }

    // Mobys drawn in every view when the views are drawn one by one.
    if (per_view) {
        live_views.resize(live.size(), kEveryView);
    }

    // During flight the local maps belong to the visible hull. The challenge menu
    // can leave the hull hidden and Ratchet's regular shadow rig visible.
    const bool flying =
        ship_parts.front() != 0 && std::any_of(live.begin(), live.end(), [](const auto& instance) {
            return instance.ship_shadow_anchor && instance.hero_shadow_caster;
        });

    // A ship in the level: only the parts of the hull in use cast the hero's shadow.
    if (ship_parts.front() != 0) {
        // A part casts only while it matches whether the ship flies.
        for (auto& instance : live) {
            instance.hero_shadow_caster &= instance.ship_shadow_part == flying;
        }
    }

    return {
        std::move(live),
        std::move(live_addresses),
        std::move(live_joints),
        std::move(palette),
        std::move(shadows),
        shadow_moby,
        shadow_state,
        std::move(shadow_sets),
        std::move(target_mobys),
        water_hands,
        std::move(point_lit),
        shrub_draws(ram, world_ran && !under_menu),
        scenery_matrices(ram, world_ran && !under_menu, state),
        std::move(live_views)
    };
}

// Gives the scene this tick's fog (`state`'s), with a mod's scene air mixed over it.
void give_scene_fog(const host::GameState& state) {
    // A mod's scene air (openrac_api.scene_air) over the game's fog: in the picture only.
    std::array<float, 3> fog_colour = state.fog_colour;
    float fog_near = state.fog_near;
    float fog_far = state.fog_far;
    float fog_near_f = state.fog_near_f;
    float fog_far_f = state.fog_far_f;

    // A mod's scene air with fog mixes its fog over the game's by its weight.
    if (const auto air = mods::scene_air(); air && (air->flags & OPENRAC_AIR_FOG) != 0) {
        const float w = air->weight;

        const auto mix = [w](float a, float b) {
            return a + (b - a) * w;
        };

        // The three colour channels.
        for (int i = 0; i < 3; ++i) {
            fog_colour[i] = mix(fog_colour[i], air->fog_colour[i]);
        }

        // The game's depths are its units x 1024; F is 255 for none, 0 for all fog.
        fog_near = mix(fog_near, air->fog_near * 1024.0f);
        fog_far = mix(fog_far, air->fog_far * 1024.0f);
        fog_near_f = mix(fog_near_f, 255.0f);
        fog_far_f = mix(fog_far_f, 255.0f * (1.0f - air->fog_thickness));
    }

    g->render.scene.set_fog(fog_colour, fog_near, fog_far, fog_near_f, fog_far_f);
}

// Gives the scene the light sets and point lights of the light bank in `ram`.
void give_light_bank(std::span<const std::uint8_t> ram) {
    // The light bank as the game holds it now (16 sets of 0x40 bytes; the executable's, each
    // level's copy elsewhere): the level loader fills it from the gameplay file, and the game changes
    // sets at run time (the page menus write set 14 for their frame mobys, fog zones the hero's).
    if (const gaddr bank = light_bank_in_ram(); bank != 0) {
        // The 16 light sets of 0x40 bytes each fit in the game's memory (assumed: the bank's
        // layout).
        if (bank + 16 * 0x40 <= ram.size()) {
            std::vector<float> sets(std::size_t{16} * 16);

            std::memcpy(sets.data(), ram.data() + bank, sets.size() * sizeof(float));
            g->render.scene.set_light_sets(sets);

            // The 8 point lights of 0x20 bytes each follow the sets, when they fit (assumed).
            if (bank + 16 * 0x40 + 8 * 0x20 <= ram.size()) {
                std::array<float, 64> points{};

                std::memcpy(
                    points.data(), ram.data() + bank + std::size_t{16} * 0x40, sizeof(points)
                );
                g->render.scene.set_point_lights(points);
            }
        }
    }
}

// Gives the scene this tick's fog and the lights as the game holds them.
void light_scene(std::span<const std::uint8_t> ram, const host::GameState& state) {
    give_scene_fog(state);

    // The scene has its own baked light sets. No lobby lights or occlusion mask apply.
    if (g->backdrop.drawing) {
        return;
    }

    give_light_bank(ram);

    // The game's occlusion mask, which picks retail's fallback outside the baked grid.
    std::optional<scene::Pvs::Mask> occlusion;

    // A game whose profile names an occlusion mask gives it to the scene.
    if (occlusion_address() != 0) {
        const gaddr mask = occlusion_in_ram();

        // A mask past the end of the game's memory is not read.
        if (mask + sizeof(scene::Pvs::Mask) <= ram.size()) {
            occlusion.emplace();
            std::memcpy(occlusion->data(), ram.data() + mask, occlusion->size());
        }
    }

    g->render.scene.set_game_pvs(occlusion);
}

// Drops everything the last level's ticks kept in `k`, for a new level.
void drop_level(Kept& k) {
    k.has_state = false;
    k.live.clear();
    k.live_views.clear();
    k.addresses.clear();
    k.joints.clear();
    k.shadows.clear();
    k.shadow_moby = 0;
    k.shadow_sets.clear();
    k.shrubs.clear();
    k.scenery = {};
    k.prev_scenery = {};
    k.level = g->loaded;
    // A new level's frames cost what they cost: the system forgets the last level's
    // (performance_hint.h).
    platform::workload_reset();
    g->water_impulses.clear();
}

// Keeps in `k` the paces into the tick about to become the last one and that tick's matrices,
// spheres and poses; `adjacent`: this tick came right after it.
void keep_paces(Kept& k, bool adjacent) {
    // The moves into the tick about to become the last one, from the one before it: the pace each
    // moby and the eye kept (geometry.h kept_pace).
    k.camera_pace.reset();

    // The eye's pace is known only from two ticks in a row.
    if (adjacent && k.has_state && k.has_prev_state) {
        const auto& p0 = k.prev_state.camera_position;
        const auto& p1 = k.state.camera_position;

        k.camera_pace = renderer::Vec3{p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
    }

    k.prev_paces.clear();

    // Each moby kept last tick, and the tick before, gives its pace.
    for (std::size_t i = 0; adjacent && i < k.live.size() && i < k.addresses.size(); ++i) {
        const auto before = k.prev_matrices.find(k.addresses[i]);

        // A moby new this tick has no pace.
        if (before != k.prev_matrices.end()) {
            const auto& m0 = before->second;
            const auto& m1 = k.live[i].matrix;

            k.prev_paces[k.addresses[i]] = {m1[12] - m0[12], m1[13] - m0[13], m1[14] - m0[14]};
        }
    }

    k.prev_state = k.state;
    k.has_prev_state = k.has_state && adjacent;
    k.prev_matrices.clear();
    k.prev_spheres.clear();
    k.prev_poses.clear();

    // Each moby of the last tick, when it came right before this one, keeps its matrix, sphere and
    // pose.
    for (std::size_t i = 0; adjacent && i < k.live.size() && i < k.addresses.size(); ++i) {
        k.prev_matrices[k.addresses[i]] = k.live[i].matrix;
        k.prev_spheres[k.addresses[i]] = k.live[i].world_sphere;

        // A posed moby keeps its palette slot and joint count by address and model.
        if (i < k.joints.size() && k.joints[i] > 0 && k.live[i].palette >= 0) {
            k.prev_poses[pose_key(k.addresses[i], k.live[i].model)] =
                {k.live[i].palette, k.joints[i]};
        }
    }
}

// Keeps the level's background layers in `k` under the Infobot's pickup screen, whose tick may
// not have drawn them (`draws`).
void keep_pickup_background(Kept& k, std::uint32_t draws) {
    // Movie transitions can leave a tick without world layers. The portable
    // Infobot presentation keeps its current level visible on both sides.
    if (openrac_game_play_host && openrac_game_play_host->pickup_background
        && openrac_game_play_host->pickup_background()) {
        constexpr std::uint32_t kBackground =
            (1u << static_cast<unsigned>(renderer::Bucket::Sky))
            | (1u << static_cast<unsigned>(renderer::Bucket::Terrain))
            | (1u << static_cast<unsigned>(renderer::Bucket::Ties))
            | (1u << static_cast<unsigned>(renderer::Bucket::Shrubs));

        // A pickup screen whose world layers did not all run keeps them anyway; said once a run.
        if ((draws & kBackground) != kBackground) {
            static bool noted = false;

            // Said once a run.
            if (!noted) {
                log::info("Infobot pickup: keeping level background (native layers {:#x})", draws);
                noted = true;
            }
        }

        k.draws |= kBackground;
    }
}

// Keeps this tick's shadows and palette in `k` (from `mobys`), the last tick's as where they move
// from when it came right before (`adjacent`).
void keep_shadows(Kept& k, TickMobys& mobys, bool adjacent) {
    k.prev_palette = std::move(k.palette);
    k.prev_shadows = std::move(k.shadows);
    k.prev_shadow_moby = k.shadow_moby;
    k.prev_shadow_sets = std::move(k.shadow_sets);

    // A captured-pose gap has no valid one-tick interpolation endpoint.
    if (!adjacent) {
        k.prev_palette.clear();
        k.prev_shadows.clear();
        k.prev_shadow_moby = 0;
        k.prev_shadow_sets.clear();
    }

    k.shadows = std::move(mobys.shadows);
    k.shadow_moby = mobys.shadow_moby;
    k.prev_shadow_state = k.shadow_state;
    k.shadow_state = mobys.shadow_state;
    k.shadow_sets = std::move(mobys.shadow_sets);
    k.water_hands = mobys.water_hands;
}

// Keeps in `k` whether the hero is in the air and whether the game's mode is a cutscene's or
// normal play's, read from `ram` and the game.
void keep_modes(Kept& k, std::span<const std::uint8_t> ram) {
    k.hero_airborne = g->render.profile->hero_state() != 0
                          ? scene::hero_airborne(
                                ram,
                                OPENRAC_DATA(g->render.profile->hero_state()),
                                g->render.profile->hero_air_frames()
                            )
                          : std::nullopt;
    std::uint32_t mode = 0;
    // The level's mode while a real-time cutscene plays (the profile's). Movies bypass world
    // reconstruction.
    const auto cutscene_mode = g->render.profile->cutscene_mode();
    const bool has_mode = openrac_game_mode != nullptr && openrac_game_mode(&mode) != 0;

    k.cutscene = has_mode && cutscene_mode && mode == *cutscene_mode;
    // Both games report mode zero for normal play; the quick select's mode plays on under the
    // wheel (profile.h quick_select_mode). Unknown modes retain the native lens.
    const auto quick_select_mode = g->render.profile->quick_select_mode();

    k.gameplay_camera =
        has_mode && (mode == 0 || (quick_select_mode && mode == *quick_select_mode));
}

// Keeps in `k` the shrubs and scenery the tick read (`mobys`'s), the last tick's scenery matrices
// when it came right before (`adjacent`), and the ties the mods hide.
void keep_scenery(Kept& k, TickMobys& mobys, bool adjacent) {
    // A tick that read the shrubs keeps them.
    if (mobys.shrubs) {
        k.shrubs = std::move(*mobys.shrubs);
    }

    // A tick that read the scenery keeps it, and the last tick's matrices when that tick came right
    // before.
    if (mobys.scenery) {
        k.prev_scenery = adjacent ? std::move(k.scenery.matrices)
                                  : std::array<std::vector<std::array<float, 12>>, 2>{};
        k.scenery = std::move(*mobys.scenery);
    }

    k.scenery.mod_hidden_ties = mods::hidden_ties();
}

// Keeps in `k` the mods' haze patches drawn this tick.
void keep_mod_haze(Kept& k) {
    k.haze.clear();

    // The mods' haze patches drawn this tick, as position, radius and strength.
    for (const mods::HazeDraw& h : mods::haze_drawn()) {
        k.haze.push_back({h.position[0], h.position[1], h.position[2], h.radius, h.strength});
    }
}

// Keeps this tick's scene for the frames drawn until the next one (Kept), the last tick's as
// where they move from, and counts the tick.
void keep_tick(
    std::span<const std::uint8_t> ram,
    const host::GameState& state,
    std::uint32_t draws,
    TickMobys&& mobys
) {
    const profiling::Zone trace("Capture world");

    // What this tick drew, kept for the frames drawn until the next one (between): the scene
    // then moves from the last tick's camera and mobys to this one's.
    Kept& k = *g->kept;

    // A new level drops everything the last level's ticks kept.
    if (k.level != g->loaded || k.backdrop != g->backdrop.drawing) {
        drop_level(k);
    }

    const bool adjacent = g->index == k.frame + 1;

    keep_paces(k, adjacent);

    k.water_impulses.swap(g->water_impulses);
    g->water_impulses.clear();

    // Water reacts to projectiles that moved between two ticks in a row.
    if (adjacent && k.has_state) {
        water_projectile_impulses(*g->render.profile, state.mobys, k.state.mobys, k.water_impulses);
    }

    keep_shadows(k, mobys, adjacent);

    keep_scenery(k, mobys, adjacent);
    k.backdrop = g->backdrop.drawing;

    // The level program's camera mode has no bearing on a menu flight.
    if (k.backdrop) {
        k.gameplay_camera = k.cutscene = false;
        k.hero_airborne.reset();
    } else {
        keep_modes(k, ram);
    }
    k.state = state;
    k.has_state = true;
    k.live = std::move(mobys.live);
    k.live_views = std::move(mobys.live_views);
    k.target_mobys = std::move(mobys.target_mobys);
    k.texture_variants = g->render.profile->texture_variants(ram);
    k.addresses = std::move(mobys.addresses);
    k.joints = std::move(mobys.joints);
    k.palette = std::move(mobys.palette);
    k.draws = draws;

    keep_pickup_background(k, draws);

    keep_mod_haze(k);

    k.has_camera = state.forward[0] != 0.0f || state.forward[1] != 0.0f || state.forward[2] != 0.0f;
    // A 2D path of 0x40000 bytes or more holds a page menu's read-back picture
    // (kMenuSnapshotBytes).
    g->render.last_tick_menu =
        k.before_world >= 0x40000;  // the last tick's, read before this one's is kept
    k.frame = g->index++;
}

// The current tick's packet data is cheap to capture even when its world pose will be dropped.
struct TickPackets {
    // The 2D path's GIF bytes.
    std::vector<std::uint8_t> packets;
    // The vertices of the effect strips.
    std::vector<renderer::EffectVertex> strip_vertices;
    // The effect strips decoded from the 2D path.
    std::vector<renderer::EffectStrip> strips;
    // The byte of `packets` where the world goes.
    std::size_t before_world = 0;
    // The native quads the list's markers name, kept in State::ui_kept; null when none is named.
    const std::vector<renderer::UiQuad>* named_quads = nullptr;
    // The frame recorder's commands this list was built with, and where they go in `packets`.
    renderer::FrameRecording recording;
    std::vector<renderer::FrameSplice> splices;
    // The split-screen views the game drew last (Kept::views).
    std::vector<renderer::FrameView> views;
    // The heat haze of the strips that sample the game's frame copy through a mask of their own
    // (renderer::frame_copy_haze), drawn natively with the mods' patches (Haze).
    std::vector<std::array<float, 5>> haze;
    // The runs of mobys the list draws with cameras of their own, some into narrow targets.
    std::vector<MarkedMobys> texture_mobys;
};

// How many of `splices` (in order) go before the world, the 2D path split at `before_world`: those
// before that byte, and those at it recorded before the recording's World command.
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

// Decodes the display list `list` into its 2D packets, strips, uploads and the recording it
// matched.
// `preview`: a decode ahead of the tick, which leaves the recorder's commands in place.
DecodedDisplayList decode_display_list(
    const TickDisplayList& list, const renderer::FrameRecorder& recorder, bool preview = false
) {
    const profiling::Zone trace("Decode display list");
    DecodedDisplayList decoded;
    const auto captured = recorder.capture(list.root, list.tag_addresses, preview);

    decoded.recorder_serial = captured.serial;
    decoded.recorder_revision = recorder.capture_revision();
    const auto* recorded = captured.matched;

    direct_packets(list, recorded, decoded);
    decoded.matched_recording = recorded != nullptr;
    decoded.quad_generation = marker_generation(decoded.packets);

    // A matched recording is the list's, with its splices placed by the decode.
    if (recorded != nullptr) {
        decoded.recording = *recorded;

        // A recording still open takes the capture's serial.
        if (recorded == captured.pending) {
            decoded.recording.serial = captured.serial;
        }
    } else if (captured.standalone) {
        // A recording made with no anchors is drawn whole at the 2D path's start.
        // A recording made with no anchors (a frame the game hands over in commands alone): drawn
        // in call order, at the 2D path's start.
        decoded.recording = *captured.latest;
        decoded.recording.serial = captured.serial;

        // Each command splices in at offset 0, in call order.
        for (std::size_t i = 0; i < decoded.recording.commands.size(); ++i) {
            decoded.splices.push_back({0, static_cast<std::uint32_t>(i)});
        }
    }

    take_views(decoded, captured.latest);

    return decoded;
}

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

// Offsets from decode are relative to the captured list. Append uploads in decode order and
// reuse the first matching native image, including images already used by the tick's quads.
void commit_strip_resources(DecodedDisplayList& decoded, State& owner) {
    // The first images of the tick are taken whole.
    if (!decoded.images.empty() && owner.effect_images.empty()) {
        owner.effect_images = std::move(decoded.images);
    } else if (!decoded.images.empty()) {
        merge_images(decoded, owner);
    }

    // A list with no uploads leaves the tick's uploads as they are.
    if (decoded.uploads.empty()) {
        return;
    }

    // The first uploads of the tick are taken whole.
    if (owner.effect_uploads.empty()) {
        owner.effect_uploads = std::move(decoded.uploads);
        return;
    }

    const auto upload_base = static_cast<int>(owner.effect_uploads.size());

    // Later strips' upload indices move past the uploads already kept.
    for (auto& strip : decoded.strips) {
        // A negative index means the strip has no uploads.
        if (strip.uploads >= 0) {
            strip.uploads += upload_base;
        }
    }

    owner.effect_uploads.insert(
        owner.effect_uploads.end(),
        std::make_move_iterator(decoded.uploads.begin()),
        std::make_move_iterator(decoded.uploads.end())
    );
}

// Where capture_2d_path reads the 2D path: the chain the game sent (`chain`, after the lists
// `earlier`), and the tick prepared ahead of it, if any (`prepared`).
struct ShownList {
    std::uint32_t chain;                     // The chain the game sent.
    std::span<const std::uint32_t> earlier;  // The lists sent before it this tick.
    PreparedTick* prepared;                  // The tick prepared ahead, or none.
};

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
// images and uploads to the tick.
DecodedDisplayList decode_2d_path(
    std::span<const std::uint8_t> ram, const ShownList& list, int level
) {
    // The 2D path: the frame's direct GIF data, drawn by the direct renderer.
    // RAC1 keeps two alternating list buffers and the sent list is one tick behind; Deadlocked
    // submits the title's list through VIF1 DMA without that RAC1 buffer-index convention, and
    // so does Going Commando: their profiles say so (sends_display_list).
    const bool sent_chain = g->render.profile->sends_display_list();

    const std::uint32_t shown =
        sent_chain ? list.chain : g->render.profile->shown_chain(ram, level);

    const std::uint32_t root =
        openrac_guest_ram_address_for_size(shown, static_cast<std::uint32_t>(ram.size())) & ~0xFu;
    const std::span<const std::uint32_t> preceding =
        sent_chain ? list.earlier : std::span<const std::uint32_t>{};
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
                                             : capture_display_list(ram, shown, preceding);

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

    commit_strip_resources(decoded, *g);

    return decoded;
}

// Logs the strip `i` of `strips` when it is within five of a frame-copy or 0x54 alpha strip.
void log_haze_strip(
    const std::vector<renderer::EffectStrip>& strips,
    const std::vector<renderer::EffectVertex>& strip_vertices,
    std::size_t i
) {
    const renderer::EffectStrip& s = strips[i];

    const bool near_copy = std::ranges::any_of(
        std::span(strips).subspan(i, std::min<std::size_t>(5, strips.size() - i)),
        [](const renderer::EffectStrip& c) { return c.frame_copy || ((c.alpha & 0xFF) == 0x54); }
    );

    // Strips far from any frame-copy strip are left out of the log.
    if (!near_copy) {
        return;
    }

    const renderer::EffectVertex v0 = s.count > 0 && s.first < strip_vertices.size()
                                          ? strip_vertices[s.first]
                                          : renderer::EffectVertex{};
    log::info(
        "  strip {}: count {} tex0 {:#x} alpha {:#x} test {:#x} copy {} uploads {} "
        "noblend {} v0 ({:.3f} {:.3f} {:.3f}) st ({:.3f} {:.3f}) rgba {:#010x}",
        i,
        s.count,
        s.tex0,
        s.alpha,
        s.test,
        s.frame_copy,
        s.upload_count,
        s.blend_disabled,
        v0.x,
        v0.y,
        v0.z,
        v0.s,
        v0.t,
        v0.rgba
    );
}

// Logs the frame-copy strips of the tick (OPENRAC_HAZE_LOG, at most 12 ticks a run), and returns
// whether it did. `draws`: the layers the game drew; `level`: the program loaded.
bool log_haze_strips(
    const std::vector<renderer::EffectStrip>& strips,
    const std::vector<renderer::EffectVertex>& strip_vertices,
    std::uint32_t draws,
    int level
) {
    // Up Your Arsenal's heat haze (the Galactic Rangers' dropship's thrusters): each mask and
    // frame-copy pair is a round patch of the native haze over the world, sized by the window's
    // own projection, instead of two squares blended by the destination alpha.
    static const bool& haze_log = stats::probe(
        "OPENRAC_HAZE_LOG", "the frame-copy strips and their heat haze patches, in the log"
    );
    static int haze_logged = 0;

    const bool log_haze = haze_log && haze_logged < 12
                          && std::ranges::any_of(
                              strips,
                              [](const renderer::EffectStrip& s) {
                                  return s.frame_copy || ((s.alpha & 0xFF) == 0x54);
                              }
                          );

    // At most 12 ticks of the frame-copy strips are logged a run.
    if (log_haze) {
        ++haze_logged;
        log::info(
            "haze frame {}: {} strips, draws {:#x}, level {}", g->index, strips.size(), draws, level
        );

        // Each strip within five of a frame-copy or 0x54 alpha strip is logged.
        for (std::size_t i = 0; i < strips.size(); ++i) {
            log_haze_strip(strips, strip_vertices, i);
        }
    }

    return log_haze;
}

// Logs the heat haze patches the tick added to `haze` after `haze_before`, with the strips left,
// when `log` is set.
void log_haze_patches(
    const std::vector<std::array<float, 5>>& haze,
    std::size_t haze_before,
    std::size_t strips_left,
    bool log
) {
    // The patches this tick added, after the strips.
    if (log) {
        log::info("  -> {} haze patches, {} strips left", haze.size() - haze_before, strips_left);

        // Each patch this tick added, for the log.
        for (std::size_t i = haze_before; i < haze.size(); ++i) {
            const auto& p = haze[i];

            log::info(
                "  patch ({:.2f} {:.2f} {:.2f}) radius {:.3f} strength {:.4f}",
                p[0],
                p[1],
                p[2],
                p[3],
                p[4]
            );
        }
    }
}

// Gives a quad marked in the list the TEST and ZBUF in effect at its marker, and counts it in
// `marked`; a native quad keeps its own.
void apply_quad_registers(
    renderer::EffectQuad& q, std::uint64_t test, std::uint64_t zbuf, std::size_t& marked
) {
    // A native quad's material is its whole state: the list's registers are not its own.
    if (q.native) {
        return;
    }

    q.test = test;
    q.zbuf = zbuf;
    q.registers = test != 0;
    ++marked;
}

// The TEST and ZBUF the last tick's markers gave one GS state; ambiguous when two markers
// disagreed.
struct QuadRegisters {
    // TEST, then ZBUF.
    std::uint64_t test;
    std::uint64_t zbuf;
    // True once two markers of the state gave different registers.
    bool ambiguous;
};

// Applies the registers of the markers `marks` that name this tick's quads, and returns those
// the last tick's markers gave each GS state; counts the quads marked and the stale marks.
std::map<std::array<std::uint64_t, 4>, QuadRegisters> registers_by_state(
    std::span<const QuadMark> marks, std::size_t& quads_marked, std::size_t& marks_stale
) {
    // A quad's marker holds its tick's generation (12 bits) above bit 20 and its index below it.
    const std::uint32_t generation = g->effect_generation & 0xFFF;
    const std::uint32_t last_generation = (g->effect_generation - 1) & 0xFFF;

    std::map<std::array<std::uint64_t, 4>, QuadRegisters> by_state;

    // Each marker names a quad of this tick, of the last tick, or of neither.
    for (const QuadMark& m : marks) {
        const std::uint32_t index = m.marker & 0xFFFFF;
        const std::uint64_t zbuf = m.zbuf_seen ? m.zbuf : 0;

        // A marker of this tick names its quad directly.
        if ((m.marker >> 20) == generation && index < g->effects.size()) {
            apply_quad_registers(g->effects[index], m.test, zbuf, quads_marked);
        } else if ((m.marker >> 20) == last_generation && index < g->effect_states_before.size()) {
            // A last tick marker records the registers by its quad's GS state.
            const auto [at, added] = by_state.try_emplace(
                g->effect_states_before[index], QuadRegisters{m.test, zbuf, false}
            );

            // Two quads of one state drawn with different registers leave that state undecided.
            if (!added && (at->second.test != m.test || at->second.zbuf != zbuf)) {
                at->second.ambiguous = true;
            }
        } else {
            // A marker of an older tick, or past the quads kept, is counted as stale.
            ++marks_stale;
        }
    }

    return by_state;
}

// Gives the effect quads the list marks (`marks`) the GS registers in effect there; `debug`: the
// stale marks are said in the log.
void mark_effect_quads(std::span<const QuadMark> marks, bool debug) {
    // The effect quads the list marks (openrac_game_effect_quad_marker) take the TEST and ZBUF in
    // effect there: Going Commando's flight sparks and flames test alpha GEQUAL 0x60, and the
    // pixels that pass write Z. A list of this tick marks this tick's quads. Going Commando's list
    // is the last tick's (the game builds the next while one is sent), so it marks the last tick's
    // quads: each of this tick's takes the registers of the last tick's quads drawn with the same
    // TEX0, TEX1, CLAMP and ALPHA, when they all had the same (a quad new in this tick, or one whose
    // state the last tick drew with two TESTs, is drawn as before: no alpha test, no Z).
    std::size_t quads_marked = 0;
    std::size_t marks_stale = 0;

    const auto by_state = registers_by_state(marks, quads_marked, marks_stale);

    // Each of this tick's quads takes the registers its state had last tick, when that is clear.
    if (!by_state.empty()) {
        // Only a quad whose state was drawn with one set of registers takes them.
        for (renderer::EffectQuad& q : g->effects) {
            const auto found = by_state.find({q.tex0, q.tex1, q.clamp, q.alpha});

            // A state the last tick drew with two sets of registers is left as before.
            if (found != by_state.end() && !found->second.ambiguous) {
                apply_quad_registers(q, found->second.test, found->second.zbuf, quads_marked);
            }
        }
    }

    // Stale marks are said only in the debug log.
    if (debug && marks_stale > 0) {
        log::info(
            "frame {}: {} effect quad marks name another tick's quads ({} applied)",
            g->index,
            marks_stale,
            quads_marked
        );
    }

    stats::gauge("effect quads marked", double(quads_marked));
}

// Keeps the UI quads of this tick by generation, and returns the kept ones the list names
// (`quad_generation`), if any; `debug`: a generation no longer kept is said in the log.
const std::vector<renderer::UiQuad>* named_ui_quads(
    std::optional<std::uint32_t> quad_generation, bool debug
) {
    // The markers in a list index the quads of the tick that built it, and the list shown is the
    // one the last tick built (the game builds the next while this one is sent), one tick behind
    // the new quads; FadeToBlack sends an old list again. Drawn with this tick's quads,
    // a marker would name another quad whenever they changed, and the HUD and menus would flash
    // for a tick. So each marker names its tick's generation (ui_quad); the quads of the last four
    // ticks that drew any are kept, and the list is drawn with the ones it names.
    if (!g->ui_quads.empty()) {
        // Six bits of generation, kept in four slots by its low two bits.
        const std::uint32_t ui_generation = g->ui_generation & 0x3F;

        g->ui_kept[ui_generation & 3] = {ui_generation, std::move(g->ui_quads)};
        ++g->ui_generation;
    }

    const std::vector<renderer::UiQuad>* named_quads = nullptr;

    // The list names a generation: the quads of that tick are drawn with it.
    if (const auto named = quad_generation) {
        // The kept slot of that generation, if any still holds quads.
        for (const auto& [kept_generation, quads] : g->ui_kept) {
            // Only a slot that holds the named generation's quads stands in.
            if (kept_generation == *named && !quads.empty()) {
                named_quads = &quads;
            }
        }

        // A generation no longer kept leaves the last quads to stand in; said in the debug log.
        if (debug && !named_quads) {
            log::info(
                "frame {}: the 2D list names the quads of generation {}, no longer kept; the last "
                "ones stand in",
                g->index,
                *named
            );
        }
    }

    return named_quads;
}

// Returns where the world goes in the tick's 2D path of `packet_bytes` bytes (0: under all of
// it), from the markers of `decoded`; `draws`: the layers the game drew.
std::size_t world_split(
    std::span<const std::uint8_t> ram,
    int level,
    std::uint32_t draws,
    const DecodedDisplayList& decoded,
    std::size_t packet_bytes
) {
    std::size_t before_world = decoded.before_world;
    const std::size_t first_offscreen = decoded.first_offscreen;
    const std::size_t world_marker = decoded.world_marker;
    const std::size_t moby_marker = decoded.moby_marker;

    // The menu's first world marker comes after its flat picture. Its private lists stay above it.
    if (g->backdrop.drawing && world_marker != SIZE_MAX) {
        return std::min(world_marker, packet_bytes);
    }

    // Only a level's frame is ordered so: the boot program (title, main menu) starts VU1 programs
    // of its own before its 2D path, and draws its world natively, all of its 2D path after it.
    // A frame with mobys and no VU1 program in its chain (the vendor's menu: its frozen world, then
    // the vendor, which the port draws natively, then its screens rendered to textures and put on
    // the monitors): what comes before the first render to a texture is the picture under the mobys.
    // A level's frame whose terrain was drawn has the world's marker where it was (put by the
    // terrain pass, rac1/host/render_native.c): the split is there, or at a VU1 program started
    // before it. The first VU1 program alone was too fragile: the port's world renderers send
    // none, and the first is the world text's sprite pass (func_001F7B70), which runs only while
    // there is any. On Kerwan in play there was none: all of the 2D path, the HUD with it, was
    // taken as coming before the world and drawn under it. On Rilgar the split moved from frame
    // to frame, and the HUD and the sea's layers flickered.
    if (world_marker != SIZE_MAX) {
        before_world = std::min(before_world, world_marker);
    }

    // A frame with mobys (OPENRAC_DRAW_MOBYS) and no split splits at its first render to a texture.
    if (before_world == SIZE_MAX && (draws & 0x10u) != 0) {
        before_world = first_offscreen;
    }

    // A game whose menus draw their mobys on the screen late in their 2D path (Going Commando's
    // Ship Shack: its frame saved to a texture first, then its panels, then the ship): what comes
    // before them is under them, wherever the first render to a texture was.
    if (moby_marker != SIZE_MAX && g->render.profile->own_mobys_split_the_2d()) {
        before_world = moby_marker;
    }

    // The flight between planets is drawn as the boot program draws it, also when it starts from a
    // planet whose level program is still loaded (world_to_draw: the flight's world): split there,
    // the planet's name was taken as coming before the world and the stars hid it.
    // A loading screen with a world of its own (GameProfile::loading_world): its frame's clear and
    // stars are under its mobys. It splits at the world's marker its moby pass put in the boot
    // program's list; a list the game resends while it reads the disc, which ends before that
    // pass's marker, has the world over all of it.
    // A loading screen of 2D alone (Up Your Arsenal's Vid-comic transition) has no moby pass to split
    // at: its 2D goes over the world's clear.
    const bool loading =
        g->render.profile->loading_world() >= 0 && world_to_draw(ram, level) == -2
        && (openrac_game_loading_draws_world == nullptr || openrac_game_loading_draws_world() != 0);

    // A loading screen with no world marker has the world over all of its 2D path.
    if (loading && world_marker == SIZE_MAX) {
        before_world = packet_bytes;
    }

    return (openrac_game_has_level(level) && world_to_draw(ram, level) >= 0) || loading
               ? std::min(before_world, packet_bytes)
               : 0;
}

// Keeps this tick's 2D path (the display list's direct GIF data, from `list.chain` where the game
// sends it so, else the list the game's profile says is shown in the program `level`) and where its
// world goes in it. Returns the native quads its markers name, if they are still kept.
TickPackets capture_2d_path(
    std::span<const std::uint8_t> ram,
    const ShownList& list,
    int level,
    std::uint32_t draws,
    bool debug
) {
    TickPackets k;

    start_draw_dump();

    DecodedDisplayList decoded = decode_2d_path(ram, list, level);
    auto& strips = decoded.strips;
    auto& strip_vertices = decoded.strip_vertices;
    auto& packets = decoded.packets;

    k.recording = std::move(decoded.recording);
    k.splices = std::move(decoded.splices);
    k.views = std::move(decoded.views);
    k.texture_mobys = std::move(decoded.texture_mobys);

    // Some games' second-context layer shows under the first-context one on the console.
    if (g->render.profile->second_context_strip_first()) {
        second_context_strips_first(strips, strip_vertices);
    }

    // The strips that sample the game's frame copy are drawn from the window's own picture.
    for (renderer::EffectStrip& strip : strips) {
        strip.frame_copy =
            strip.upload_count == 0 && g->render.profile->frame_copy_texture(strip.tex0);
    }

    const bool log_haze = log_haze_strips(strips, strip_vertices, draws, level);

    const std::size_t haze_before = k.haze.size();

    // Any world layer drawn (0x1F: tick_picture.h kWorldLayers) turns the frame-copy strips into
    // haze.
    if ((draws & 0x1Fu) != 0) {
        renderer::frame_copy_haze(strips, strip_vertices, k.haze);
    }

    log_haze_patches(k.haze, haze_before, strips.size(), log_haze);

    mark_effect_quads(decoded.quad_marks, debug);

    const std::vector<renderer::UiQuad>* named_quads =
        named_ui_quads(decoded.quad_generation, debug);

    k.strip_vertices = std::move(strip_vertices);
    k.strips = std::move(strips);
    k.packets = std::move(packets);

    k.before_world = world_split(ram, level, draws, decoded, k.packets.size());
    k.named_quads = named_quads;

    return k;
}

// Whether a tick's 2D path sends the chip an image (defined below, with its reasons).
bool sends_image(std::span<const std::uint8_t> packets);

// Logs the kept tick's effect strips (`k`'s) for the debug log: their counts, the first one's
// state, and those sent before the world's mobys by their GS state.
void log_effect_strips(const Kept& k) {
    int bare = 0;

    // A strip with no upload of its own draws with a texture sent earlier.
    for (const auto& st : k.strips) {
        bare += st.upload_count == 0 ? 1 : 0;
    }

    log::info(
        "  {} strips ({} vertices, {} without their texture's upload), the first TEX0 {:#x} "
        "ALPHA {:#x}",
        k.strips.size(),
        k.strip_vertices.size(),
        bare,
        k.strips.front().tex0,
        k.strips.front().alpha
    );
    // The ones sent before the world's mobys (EffectStrip::before_mobys), drawn with the
    // liquids, by their GS state.
    std::map<std::tuple<std::uint64_t, std::uint64_t, bool>, int> early;

    // Strips sent before the world's mobys are counted by their GS state.
    for (const auto& st : k.strips) {
        // Only the strips drawn with the liquids count here.
        if (st.before_mobys) {
            ++early[{st.alpha, st.test, st.z_masked}];
        }
    }

    // One line for each GS state.
    for (const auto& [state, count] : early) {
        log::info(
            "    {} strips before the mobys: ALPHA {:#x} TEST {:#x}{}",
            count,
            std::get<0>(state),
            std::get<1>(state),
            std::get<2>(state) ? ", depth masked" : ""
        );
    }
}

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

// Decides how this tick's frames start (frontend/tick_picture.h): the last frame standing, the last
// frame under the tick's 2D, or a cleared frame. `level`: the level program loaded.
void choose_repeat_frame(int level, bool debug) {
    Kept& k = *g->kept;

    const TickPicture picture = g->tick_pictures.choose(
        {k.draws,
         k.has_camera,
         openrac_game_has_level(level) != 0,
         k.packets.size(),
         k.before_world,
         g->render.frame.id() != 0,
         level}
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

    // The picture stands, but the chip still took the images the tick's list sent: kept, a block
    // the game sends once is there when a later tick draws from it.
    if (g->render.repeat_frame && g->hud && g->render.profile->repeated_ticks_send_images()
        && sends_image(k.packets)) {
        g->hud->retain_uploads(k.packets);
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

// Draws the quads a moby's draw callbacks drew this tick (EffectQuad::parent) in its mod's energy
// colour (interface 1.25, energy_effects.h), when a mod draws it as energy. The particles took
// theirs in particle_quads.
void energy_callback_quads() {
    const auto energy_mobys = mods::energy_materials();

    // No mod draws a moby as energy: the quads keep their colour.
    if (energy_mobys.empty()) {
        return;
    }

    // Each quad a moby's callback drew takes that moby's energy look.
    for (renderer::EffectQuad& quad : g->effects) {
        const auto found = quad.parent != 0 ? energy_mobys.find(quad.parent) : energy_mobys.end();

        // A quad of no moby, or of one no mod draws as energy, is left as it is.
        if (found == energy_mobys.end()) {
            continue;
        }

        // A material with no energy look leaves the quad as it is.
        if (const auto look = energy::look_of(found->second.material, found->second.rgb)) {
            energy::apply(quad, *look, false);
        }
    }
}

// Keeps in `k` the last tick's corners of its effect quads that carry an id, for the frames drawn
// between ticks to move each from.
void keep_effect_corners(Kept& k) {
    // The last tick's corners of the quads that carry an id, when it was the tick before this
    // one: a frame drawn between ticks moves each from there, as the mobys move (scene_hud.cpp's
    // set_packets). Kept effects of an older tick, or of a tick that kept no world, move nothing.
    k.prev_effect_corners.clear();

    // Only a profile that moves effect quads between ticks, and only from the tick right before.
    if (g->render.profile->interpolates_effect_quads() && k.effects_frame + 1 == k.frame) {
        // Each kept quad with an id gives its corners.
        for (const renderer::EffectQuad& e : k.effects) {
            // A quad with no id is not followed from tick to tick.
            if (e.id != 0) {
                auto& corners = k.prev_effect_corners[e.id];

                std::memcpy(corners.data(), e.corner, sizeof(e.corner));
            }
        }
    }
}

// Keeps the world effects, the sky and the particles the game drew this tick, and the native
// quads its 2D list names (`named_quads`, capture_2d_path), and clears what was gathered.
void keep_effects(
    std::span<const std::uint8_t> ram,
    const host::GameState& state,
    const std::vector<renderer::UiQuad>* named_quads
) {
    const profiling::Zone trace("Capture effects");

    Kept& k = *g->kept;

    // The game's quads as the next tick's list marks them, by index (capture_2d_path).
    g->effect_states_before.clear();

    // Each quad, by the GS state the next tick's markers look it up with.
    for (const renderer::EffectQuad& e : g->effects) {
        g->effect_states_before.push_back({e.tex0, e.tex1, e.clamp, e.alpha});
    }

    effect_textures();  // before the sky's sprites go in front of the effect quads
    sky_sprite_quads(state);
    particle_quads(ram, state);
    energy_callback_quads();
    keep_effect_corners(k);

    const bool sky_adjacent = k.effects_frame + 1 == k.frame;

    k.effects_frame = k.frame;
    ++g->effect_generation;
    k.effects = std::move(g->effects);
    k.effect_uploads = std::move(g->effect_uploads);
    // The last tick's sky shells, when it was the tick before this one, for a frame drawn between
    // ticks to turn each from (scene_hud.cpp), as the mobys move from theirs: the loading screen's
    // stars and galaxy turn a little each pass (SkyDraw's copy, 0x003CE568).
    k.prev_sky_shells = k.sky_shells;
    k.prev_sky_shell_mask = sky_adjacent ? k.sky_shell_mask : 0u;
    k.effect_images = std::move(g->effect_images);
    k.sky_shells = g->sky_shells;
    k.sky_shell_mask = std::exchange(g->sky_shell_mask, 0u);
    k.sky_shells_under_sprites = std::exchange(g->sky_shells_under_sprites, 0u);

    // The list's own tick's quads (above). The game's FadeToBlack (after a story card, between
    // scenes) sends the last display list again for each of its frames, with its black over it,
    // and draws nothing itself: its markers still name the tick that built it, which is kept.
    // Without those quads the card's two lines were left out and only the band behind them was
    // drawn, a blue strip across the picture for the fade's two frames. A list whose tick is no
    // longer kept keeps the quads last drawn; a list without markers does not look at them.
    if (named_quads) {
        k.ui_quads = *named_quads;
    }

    g->ui_quads.clear();
    g->effects.clear();
    g->effect_uploads.clear();
    g->effect_images.clear();
    g->particles.clear();
    g->sky_sprites.clear();
}

// Reports what this tick drew: in the log (OPENRAC_FRAME_LOG) and to the debug overlay.
void report_tick(std::span<const std::uint8_t> ram, int level) {
    Kept& k = *g->kept;
    // OPENRAC_FRAME_LOG=FROM-TO: what each tick in that range drew, in the log.
    static const std::optional<FrameRange> frame_log = env_frames(env::Var::FrameLog);

    // Only ticks in the range asked for are logged.
    if (frame_log && frame_log->holds(k.frame)) {
        log::info(
            "tick {}: draws {:#x} camera {} 2D bytes {} before world {} quads {} effects {} "
            "mobys {}",
            k.frame,
            k.draws,
            k.has_camera,
            k.packets.size(),
            k.before_world,
            k.ui_quads.size(),
            k.effects.size(),
            k.live.size()
        );
    }

    // [debug tools] What the game holds this tick, for the overlay and the dump.
    debug_overlay::tick(
        {g->render.game.c_str(),
         ram,
         level,
         &k.state,
         k.draws,
         k.frame,
         k.packets.size(),
         k.ui_quads.size(),
         k.effects.size(),
         k.strips.size(),
         k.live.size()}
    );
}

// Whether a tick's 2D path sends the chip an image (an A+D write of TRXDIR 0, host to chip): the
// texture exists in the window only when that frame is drawn, as the 2D path's interpreter keeps
// the image it carries (GifInterpreter::image_data). The game sends many once (rac1: the Galactic
// Map's and the mission page's planet picture), so left out, it was never seen and the picture
// stayed empty or half drawn. A false match only keeps a frame that could have been left out.
bool sends_image(std::span<const std::uint8_t> packets) {
    // An A+D write is one GIF qword: the register's value in its low 8 bytes, the register's
    // address in the byte after them (documented: the GS manual's A+D packing).
    constexpr std::size_t kQwordBytes = 16;
    constexpr std::size_t kAddressByte = 8;
    // TRXDIR's XDIR field (bits 0-1) for a transfer from the host to the chip (documented).
    constexpr std::uint32_t kHostToLocal = 0;

    // Every qword is read as one: a GIF tag or image data read so is the false match above.
    for (std::size_t at = 0; at + kQwordBytes <= packets.size(); at += kQwordBytes) {
        std::uint64_t value = 0;

        std::memcpy(&value, packets.data() + at, sizeof(value));

        // A transfer to the chip: its image follows in the packets.
        if (packets[at + kAddressByte] == renderer::gs::kTrxdir
            && renderer::gs::bits(value, 0, 2) == kHostToLocal) {
            return true;
        }
    }

    return false;
}

// A skipped gameplay picture still applies its uploads; menu/background copies need a drawn frame.
bool retain_tick_uploads() {
    const Kept& tick = *g->kept;

    // A tick that sends no image upload has nothing a skipped frame would lose.
    if (!sends_image(tick.packets)) {
        return true;
    }

    return g->hud && (tick.draws & OPENRAC_DRAW_TERRAIN) != 0
           && g->hud->retain_uploads(tick.packets);
}

// Whether the tick's own frame is left out because the tick came late. Counts and warns.
bool leave_late_frame() {
    // The tick's own frame (when frames are drawn between ticks, part way from the last tick's
    // scene, by the refresh it is shown at). A tick that comes more than a tick late (set_tick: the
    // machine draws frames slower than the game ticks) is not drawn, so that drawing never slows
    // the game's time: the next tick's frame shows where the game got to. At most three in a row,
    // so that a picture still comes; a machine slower than that runs the game slow, as it must.
    // Said when it goes on (a quarter of a hundred ticks' frames left out), not for the odd tick
    // that comes late after the system held the program up.
    static int ticks = 0;
    static int left_out = 0;
    static int said = 0;

    // Each hundred ticks, the count of frames left out is judged and begun again.
    if (++ticks >= 100) {
        // A quarter of the hundred left out is said, at most three times a run.
        if (left_out >= 25 && said++ < 3) {
            log::warn(
                "a frame takes longer to draw ({:.1f} ms) than a game tick lasts ({:.1f} ms): "
                "{} of the last {} ticks' frames were left out to keep the game's speed. "
                "A lower render scale or fewer samples a pixel would help.",
                pacing.cost * 1000.0,
                pacing.period.count() * 1000.0,
                left_out,
                ticks
            );
        }

        ticks = 0;
        left_out = 0;
    }

    // A late tick is left out while the skip limit allows and its uploads can be kept.
    if (pacing.late > pacing.period && g->skipped < kMostSkipped && g->kept->has_camera
        && g->index > 1 && retain_tick_uploads()) {
        ++g->skipped;
        ++left_out;
        return true;
    }

    g->skipped = 0;

    return false;
}

// Applies owned uploads after the previous render job releases graphics ownership.
bool begin_capture(State& owner) {
    // A completed handoff releases every render job's scene owner before capture can mutate it.
    if (owner.kept.use_count() != 1) {
        log::error("cannot capture scene while a render job still owns it");
        return false;
    }

    // Deferred uploads belong to this frame, after the previous snapshot has finished.
    if (owner.render.renderer && !owner.pending_images.empty()) {
        run_graphics([&] {
            // Each image the last tick sent goes to the renderer before this one changes the scene.
            for (const auto& image : owner.pending_images) {
                owner.render.renderer->textures().upload(image);
            }
        });
    }

    // What the game sent during the last tick goes again once that tick's list has been replayed.
    owner.pending_images = std::move(owner.images_after_list);
    owner.images_after_list.clear();

    return read_window_events();
}

// Uses prepared CPU values only while their level remains loaded.
host::GameState captured_state(
    std::span<const std::uint8_t> ram, int level, std::optional<PreparedTick>& prepared
) {
    // A level transition invalidates the interpretation of the previously prepared instances.
    if (prepared && prepared->level != g->loaded) {
        prepared.reset();
    }

    // A menu supplies its own camera. Private preview lists are resolved by pose_mobys.
    if (g->backdrop.drawing) {
        return g->backdrop.camera();
    }

    // Synchronous frames and transitions still capture after acquiring graphics ownership.
    return prepared ? std::move(prepared->state) : g->render.profile->read_state(ram, level);
}

// Draws the tick's own frame, or leaves it to between when the frame cap holds it back.
void draw_tick_frame() {
    // The frame cap may hold the tick's own frame back: the tick is never made to wait for it. The
    // frame is then drawn between ticks, when it is due (between), or not at all when the next
    // tick comes first (a cap under the game's tick rate).
    if (!frame_due(std::chrono::steady_clock::now()) && retain_tick_uploads()) {
        pacing.first_pending = true;
        return;
    }

    pacing.first_pending = false;
    draw_kept(true);
}

// One tick as frame() reads it from the game: its memory, state and prepared capture, the program
// loaded, the layers drawn, how its world ran, and OPENRAC_DEBUG.
struct TickRead {
    std::span<const std::uint8_t> ram;      // The game's memory.
    host::GameState& state;                 // The game's state this tick.
    std::optional<PreparedTick>& prepared;  // The tick prepared ahead, if any.
    int level;                              // The level program loaded (-1: the boot program).
    std::uint32_t draws;                    // The layers the game drew.
    bool world_ran;                         // The world renderers ran.
    bool only_own_camera;                   // Only mobys with a camera of their own were drawn.
    bool under_menu;                        // The world is a level's under a menu.
    const bool* debug = nullptr;            // OPENRAC_DEBUG's switch, set once it is read.
};

// Follows the tick `tick` read: the world's camera, the log, the route, the trace and the scripted
// view, then dumps the game's memory. Returns false once the run's frames are done.
bool follow_tick(const TickRead& tick) {
    take_world_camera(tick.state);
    log_camera(tick.state, tick.world_ran);
    follow_route(tick.ram, tick.level);
    trace_tick(tick.state, tick.draws);
    scripted_view(tick.state.forward.data());

    // The run's frames are done.
    if (run_over()) {
        return false;
    }

    dump_ram(tick.ram);

    return true;
}

// Logs the tick for bring-up (OPENRAC_DEBUG, whose switch `tick` takes) and the mobys near the
// hero, and returns its 2D path, read from `chain` after the lists `earlier`.
TickPackets capture_tick_packets(
    TickRead& tick, std::uint32_t chain, std::span<const std::uint32_t> earlier
) {
    // OPENRAC_DEBUG: the game's state each 100 frames, for bring-up.
    static const bool& debug =
        stats::probe("OPENRAC_DEBUG", "the game's state each 100 ticks, in the log");

    tick.debug = &debug;

    // The state is logged once each 100 ticks.
    if (debug && g->index % 100 == 0) {
        log_tick_state(tick.ram, tick.state, tick.level, tick.draws);
    }

    log_mobys_near_hero(tick.ram, tick.state);

    return capture_2d_path(
        tick.ram,
        {chain, earlier, tick.prepared ? &*tick.prepared : nullptr},
        tick.level,
        tick.draws,
        debug
    );
}

// Ends the tick `tick` without a picture when no picture is drawn (OPENRAC_NO_RENDER) or a late
// tick catches up, keeping the uploads of its 2D path (`packets`). Returns whether it ended.
bool skip_tick(const TickRead& tick, const TickPackets& packets) {
    // OPENRAC_NO_RENDER: no picture is ever drawn, so the tick ends here as a skipped one does,
    // with the list walked (draw coverage, the list stream) but no mobys posed. Game logic poses
    // the mobys it needs itself (openrac_game_moby_chain), so its memory stays the same.
    static const bool no_render = env::flag(env::Var::NoRender);

    // Catch up before posing hundreds of objects for a picture that will never be displayed.
    const bool catch_up = pacing.late > pacing.period && g->skipped < kMostSkipped && g->index > 1
                          && tick.world_ran && (tick.draws & OPENRAC_DRAW_TERRAIN) != 0 && g->hud
                          && g->hud->retain_uploads(packets.packets);

    // Either way no picture is drawn this tick, so the poses wait.
    if (no_render || catch_up) {
        g->skipped += catch_up ? 1 : 0;
        ++g->index;
        g->ui_quads.clear();
        g->moby_cameras.clear();
        g->world_hidden.clear();
        g->view_states = {};
        g->effects.clear();
        ++g->effect_generation;
        g->effect_states_before.clear();
        g->effect_uploads.clear();
        g->effect_images.clear();
        // effect_quad's notes of the cleared quads go with them: effect_textures() would read
        // them against the next tick's quads.
        g->effect_texture_ids.clear();
        g->effect_hashed.clear();
        g->effect_sources = {};
        g->particles.clear();
        g->sky_sprites.clear();
        g->sky_shell_mask = 0;
        g->sky_shells_under_sprites = 0;
        return true;
    }

    return false;
}

// Keeps the gameplay camera of a world under a menu (`under_menu`) or a pause, or the one a world
// drawn in play (`world_ran`) had, for the next pause.
void keep_pause_camera(bool under_menu, bool world_ran) {
    // The pause menu runs in a mode of its own, but the world under it (the picture of the frame
    // it took, or a level's world drawn live under it) is the level's, seen with the camera it was
    // paused with: a gameplay camera when the game was paused from play. A freeze screen's world
    // (Ratchet & Clank's mode 4: help, prompts, a mod's own freeze) is the same: the level drawn
    // again as it stopped, with the lens it had.
    std::uint32_t mode_now = 0;
    const auto pause_mode = g->render.profile->pause_mode();
    const auto freeze_mode = g->render.profile->freeze_mode();
    const bool has_mode_now = openrac_game_mode != nullptr && openrac_game_mode(&mode_now) != 0;

    const bool paused =
        has_mode_now
        && ((pause_mode && mode_now == *pause_mode) || (freeze_mode && mode_now == *freeze_mode));

    // Under a menu or a pause, the world keeps the gameplay camera it was paused with.
    if (under_menu || paused) {
        g->kept->gameplay_camera = g->paused_from_play;
    } else if (world_ran) {
        // A world drawn in play keeps its camera for the next pause.
        g->paused_from_play = g->kept->gameplay_camera;
    }
}

// Returns whether the game says it drew this tick's world only to read its frame back
// (openrac_game_play's world_read_back); false for a game that never does.
bool world_read_back() {
    return openrac_game_play_host != nullptr && openrac_game_play_host->world_read_back != nullptr
           && openrac_game_play_host->world_read_back() != 0;
}

// Keeps the tick's 2D path (`packets`) and where its world goes; `under_menu`: a level's world
// under a menu.
void keep_packets(TickPackets& packets, bool under_menu) {
    g->kept->packets = std::move(packets.packets);
    g->kept->strip_vertices = std::move(packets.strip_vertices);
    g->kept->strips = std::move(packets.strips);
    g->kept->haze.insert(g->kept->haze.end(), packets.haze.begin(), packets.haze.end());
    g->kept->before_world = bytes_before_world(packets.before_world, under_menu);
    g->kept->splices_before_world =
        splices_before_world(packets.recording, packets.splices, g->kept->before_world);
    g->kept->recording = std::move(packets.recording);
    g->kept->splices = std::move(packets.splices);
    g->kept->views = std::move(packets.views);
}

// Keeps effects and schedules the committed tick (`tick`, its 2D path naming `named_quads`) unless
// pacing leaves it out. `scene`: the measurement of reading the tick (common/stats.h), ended before the frame is drawn.
bool finish_tick(
    const TickRead& tick,
    const std::vector<renderer::UiQuad>* named_quads,
    std::optional<stats::Scope>& scene
) {
    choose_repeat_frame(tick.level, *tick.debug);
    {
        const stats::Scope part("effects read");
        keep_effects(tick.ram, tick.state, named_quads);
    }
    report_tick(tick.ram, tick.level);
    scene.reset();

    // A late simulation tick may deliberately leave its displayed frame out.
    if (leave_late_frame()) {
        return true;
    }

    draw_tick_frame();

    return !g->render_failed;
}

// Poses the mobys of the tick `tick`, lights and keeps its scene and 2D path (`packets`), and
// finishes it. `part` and `scene`: the measurements of reading the tick (common/stats.h).
bool pose_and_finish(
    const TickRead& tick,
    TickPackets& packets,
    std::optional<stats::Scope>& part,
    std::optional<stats::Scope>& scene
) {
    part.emplace("moby poses");
    TickMobys mobys = tick.prepared && tick.prepared->mobys ? std::move(*tick.prepared->mobys)
                                                            : pose_mobys(
                                                                  tick.ram,
                                                                  tick.state,
                                                                  packets.texture_mobys,
                                                                  tick.world_ran,
                                                                  tick.only_own_camera,
                                                                  tick.under_menu,
                                                                  *tick.debug
                                                              );
    g->moby_cameras.clear();
    g->world_hidden.clear();
    g->view_states = {};
    stats::gauge("render preparation ms", tick.prepared ? tick.prepared->seconds * 1000.0 : 0.0);
    part.emplace("lights");
    light_scene(tick.ram, tick.state);
    g->render.scene.set_moby_point_lights(mobys.point_lit);
    g->render.scene.set_point_light_rules(g->render.profile->point_light_rules());
    part.emplace("tick kept");
    keep_tick(tick.ram, tick.state, tick.draws, std::move(mobys));
    g->kept->world_under_menu = tick.under_menu;
    g->kept->world_read_back = tick.world_ran && world_read_back();
    g->kept->overlay_phase = mods::overlay_phase();
    keep_pause_camera(tick.under_menu, tick.world_ran);
    keep_packets(packets, tick.under_menu);
    part.reset();

    return finish_tick(tick, packets.named_quads, scene);
}

// Notes what the profile reads while the effects dump records (`state`: the prepared tick's, of
// the program `level`), and turns the reads off the tick after it ends.
void note_diagnostics(std::span<const std::uint8_t> ram, int level, const host::GameState& state) {
    static bool noting = false;  // the profile's diagnostics run (the game's thread, at its vsync)

    // The profile's diagnostics run while the effects dump records, and once more to stop them.
    if (const bool recording = effects_dump::armed(); recording || noting) {
        const host::DiagnosticsInput diagnostics{
            [](std::uint32_t address) { return OPENRAC_DATA(address); }, openrac_game_diagnostics
        };
        noting = recording;

        // A recording notes what the profile reads; the tick after it ends turns the reads off.
        if (recording) {
            effects_dump::note(g->render.profile->diagnostics(ram, level, state, diagnostics));
        } else {
            g->render.profile->diagnostics_off(diagnostics);
        }
    }
}

// Captures and decodes the display list (`chain`, after the lists `earlier`) of the program
// `level` ahead of the tick, and poses its mobys, into `prepared`.
void prepare_scene(
    std::span<const std::uint8_t> ram,
    std::uint32_t chain,
    std::span<const std::uint32_t> earlier,
    int level,
    PreparedTick& prepared
) {
    const bool world_ran = g->world_camera.has_value();
    const bool only_own_camera = !world_ran && !g->moby_cameras.empty();
    const bool under_menu = world_ran && g->world_under_menu;

    copy_world_camera(prepared.state);
    const bool debug = stats::probe("OPENRAC_DEBUG", "the game's state each 100 ticks, in the log");
    const bool sent_chain = g->render.profile->sends_display_list();
    const auto root = sent_chain ? chain : g->render.profile->shown_chain(ram, level);

    prepared.display_list =
        capture_display_list(ram, root, sent_chain ? earlier : std::span<const std::uint32_t>{});

    // Coverage reports and an unfinished view need the final commands at commit.
    if (!draw_coverage::armed() && g->recorder.prepare_capture()) {
        prepared.decoded = decode_display_list(prepared.display_list, g->recorder, true);
    }

    // Own-camera mobys need the markers of the committed list, which event handling can replace.
    if (g->moby_cameras.empty()) {
        prepared.mobys =
            pose_mobys(ram, prepared.state, {}, world_ran, only_own_camera, under_menu, debug);
    }
}

}  // namespace

bool prepare_frame(
    std::span<const std::uint8_t> ram, std::uint32_t chain, std::span<const std::uint32_t> earlier
) try {
    const profiling::Zone trace("Prepare next scene");

    // A preparation belongs to the tick and lists that produced it.
    if (g) {
        g->prepared_tick.reset();
    }

    // Synchronous frames have no job to overlap. A list-only run leaves moby poses to the game.
    static const bool no_render = env::flag(env::Var::NoRender);

    // No window state, no job to run alongside, or no picture at all: nothing to prepare.
    if (!g || !render_pending() || no_render) {
        return true;
    }

    const int level = openrac_game_loaded_overlay();

    // Loading and flight transitions need exclusive graphics ownership before changing level resources.
    if (level < 0 || g->backdrop.requested || g->backdrop.drawing
        || world_to_draw(ram, level) != g->loaded) {
        return true;
    }

    // Late ticks may discard their world snapshot after retaining the packet uploads.
    if (pacing.late > pacing.period && g->skipped < kMostSkipped && g->world_camera) {
        return true;
    }

    const auto started = std::chrono::steady_clock::now();
    PreparedTick prepared;
    prepared.level = g->loaded;
    prepared.state = g->render.profile->read_state(ram, level);
    note_diagnostics(ram, level, prepared.state);
    prepare_scene(ram, chain, earlier, level, prepared);

    prepared.seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    g->prepared_tick = std::move(prepared);
    return true;
} catch (const std::exception& failure) {
    g->render_failed = true;
    log::error("cannot prepare next frame: {}", failure.what());
    return false;
} catch (...) {
    g->render_failed = true;
    log::error("cannot prepare next frame: unknown exception");
    return false;
}

bool frame(
    std::span<const std::uint8_t> ram,
    std::uint32_t chain,
    std::span<const std::uint32_t> earlier,
    std::uint32_t draws
) {
    const profiling::Zone trace("Capture tick");

    // No window was opened (a headless run): the tick goes on without a picture.
    if (!g) {
        return true;
    }

    // The game tick opens its own measurements before draining the previous graphics job.
    if (render_pending() || g->render_failed) {
        return false;
    }

    // The window was closed.
    if (!begin_capture(*g)) {
        return false;
    }

    // [debug tools] Reading the tick from the game's memory, in parts: the "scene" row of the
    // overlay and of a performance capture (debug_overlay::begin times what is left of it).
    std::optional<stats::Scope> scene(std::in_place, "scene");

    // The level program loaded now (-1: the boot program, title and menus), as the port knows it.
    const int level = openrac_game_loaded_overlay();

    begin_backdrop_tick(level);
    use_world(ram, level);

    // The menu emitted no terrain pass. Only its private lists can supply mobys.
    if (g->backdrop.drawing) {
        draws = kLevelLayers;
        g->world_camera.reset();
        g->world_under_menu = false;
    }

    auto prepared = std::exchange(g->prepared_tick, std::nullopt);
    std::optional<stats::Scope> part(std::in_place, "game state");
    host::GameState state = captured_state(ram, level, prepared);

    part.reset();
    // The world is drawn from the camera the game's world renderers used, not from whatever the
    // camera globals hold at the end of the frame (the page menu sets its own camera, at
    // (256, 256, 64) facing +x, to draw its frame objects, as ReRAC notes).
    // A tick on which the world renderers did not run but mobys were drawn with a camera of their
    // own (a page menu's frame objects): only those are drawn, as the game drew no others (the
    // pause page skips the Goodies frame while it has none).
    const bool world_ran = g->world_camera.has_value();
    const bool only_own_camera = !world_ran && !g->moby_cameras.empty();
    const bool under_menu = world_ran && g->world_under_menu;
    TickRead tick{ram, state, prepared, level, draws, world_ran, only_own_camera, under_menu};

    // The run's frames are done.
    if (!follow_tick(tick)) {
        return false;
    }

    TickPackets packets = capture_tick_packets(tick, chain, earlier);

    // A tick that draws no picture ends here.
    if (skip_tick(tick, packets)) {
        return true;
    }

    return pose_and_finish(tick, packets, part, scene);
}

bool keep_picture() {
    // No window was opened (a headless run): there is no picture to keep.
    if (!g) {
        return true;
    }

    // The window was closed.
    if (!read_window_events()) {
        return false;
    }

    // The blank is a window frame as a drawn tick is: the scripted presses (OPENRAC_PRESS), the
    // shots and the run's end count them. Not counted, a script waiting on a frame number during
    // such a wait (the boot's) waited for ever.
    ++g->index;
    trace_kept();

    // The run's frames are done.
    if (run_over()) {
        return false;
    }

    // The console shows its frame buffer as it is: the picture stands and nothing is drawn again.
    // Drawn again, the kept tick's 2D read the textures a load had written over since (the flight's
    // planet name came out as a solid block and its planet striped, before the landing).
    g->render.repeat_frame = true;
    draw_kept(false, true);

    return !g->render_failed;
}

}  // namespace openrac::frontend
