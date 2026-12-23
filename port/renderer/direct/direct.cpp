// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The direct renderer's code (direct.h): the GIF interpreter and the bucket renderer that draws its
// groups, with the helpers they share: reading the packets' words, turning native clips into
// pixels, and the text of the draw dumps.

#include "renderer/direct/direct.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <utility>
#include <vector>

#include "common/env.h"
#include "common/log.h"
#include "common/stats.h"
#include "renderer/frame/raster_pass.h"
#include "renderer/gl/gl.h"
#include "renderer/textures/interface_run.h"
#include "renderer/textures/texture_pack.h"
#include "renderer_shaders.h"

namespace openrac::renderer {

using namespace openrac::gl;

namespace {

// A scissor this many lines tall or more covers the frame (the chip's frame is 448 lines; a game
// may leave a few out at the edges).
constexpr std::int64_t kFrameFillLines = 400;

// The nearest depth a world surface reaches in the window's 0 to 1 (bigger is nearer), unless it
// touches the near plane: past it lies the last 2^-16 of the range, a hair in front of that plane.
// Going Commando's Mini-Nuke flash is a whole-screen quad about 16 steps of 24-bit depth below
// the top.
constexpr double kNearestWorldDepth = 1.0 - 1.0 / 65536.0;

// The GS test compares against the depth buffer (GEQUAL or GREATER); ALWAYS and NEVER need none.
bool tests_depth(const DirectState& s) {
    return s.depth.enabled
           && (s.depth.compare == DepthCompare::GreaterEqual
               || s.depth.compare == DepthCompare::Greater);
}

// Converts an exclusive native clip to bounded inclusive pixels; malformed or empty clips stay
// empty.
PixelRect native_clip(
    std::span<const float, 4> rect, float sx, float sy, float width, float height
) {
    // Floating-point edges from the game must be finite before any integer conversion.
    if (!std::isfinite(sx) || !std::isfinite(sy)
        || !std::all_of(rect.begin(), rect.end(), [](float edge) { return std::isfinite(edge); })) {
        return {1, 0, 1, 0};
    }

    const float x0 = std::clamp(rect[0] * sx, 0.0f, width);
    const float x1 = std::clamp(rect[2] * sx, 0.0f, width);
    const float y0 = std::clamp(rect[1] * sy, 0.0f, height);
    const float y1 = std::clamp(rect[3] * sy, 0.0f, height);

    // A clip wholly outside the target must not become a one-pixel strip at its edge.
    if (x1 <= x0 || y1 <= y0) {
        return {1, 0, 1, 0};
    }

    return {
        static_cast<std::uint32_t>(std::floor(x0)),
        static_cast<std::uint32_t>(std::ceil(x1)) - 1,
        static_cast<std::uint32_t>(std::floor(y0)),
        static_cast<std::uint32_t>(std::ceil(y1)) - 1
    };
}

// The point `part` of the way from `a` to `b` along a quad's edge.
DirectVertex between(const DirectVertex& a, const DirectVertex& b, float part) {
    DirectVertex v = a;

    v.x = a.x + (b.x - a.x) * part;
    v.s = a.s + (b.s - a.s) * part;
    v.t = a.t + (b.t - a.t) * part;

    // Each colour channel, rounded.
    for (int i = 0; i < 4; ++i) {
        const float from = a.rgba[i];

        v.rgba[i] = static_cast<std::uint8_t>(std::lround(from + (b.rgba[i] - from) * part));
    }

    return v;
}

// Cuts an upright quad (its corners in a strip's order: left, right, left, right) to what lies
// between `left` and `right` in clip space. Returns whether anything is left of it.
bool cut_sides(DirectVertex (&corners)[4], float left, float right) {
    const float x0 = corners[0].x;
    const float x1 = corners[1].x;

    // Wholly past one of the sides.
    if (std::max(x0, x1) <= left || std::min(x0, x1) >= right) {
        return false;
    }

    // Both rows' ends come in to the sides.
    for (int row = 0; row < 4; row += 2) {
        const DirectVertex a = corners[row];
        const DirectVertex b = corners[row + 1];

        corners[row] = between(a, b, (std::clamp(x0, left, right) - x0) / (x1 - x0));
        corners[row + 1] = between(a, b, (std::clamp(x1, left, right) - x0) / (x1 - x0));
    }

    return true;
}

// A frame buffer is read back as a texture only in a colour format; an indexed texture (PSMT8,
// PSMT4) at the same address is a texture of its own that the game pages in there.
// The first pixel at or after a 12.4 position: the chip samples a pixel at its integer coordinates.
std::int64_t ceil16(std::int64_t v) {
    return v >= 0 ? (v + 15) / 16 : -((-v) / 16);
}

bool is_colour_format(std::uint8_t psm) {
    return psm == 0x00 || psm == 0x01 || psm == 0x02 || psm == 0x0A;
}

std::uint64_t read64(std::span<const std::uint8_t> data, std::size_t offset) {
    std::uint64_t v = 0;

    std::memcpy(&v, data.data() + offset, 8);
    return v;
}

std::uint32_t read32(std::span<const std::uint8_t> data, std::size_t offset) {
    std::uint32_t v = 0;

    std::memcpy(&v, data.data() + offset, 4);
    return v;
}

float as_float(std::uint32_t bits) {
    return std::bit_cast<float>(bits);
}

// TEST for the draw dumps: alpha test, its fail mode, destination alpha test, depth test.
std::string test_text(const gs::Test& t) {
    return std::format(
        "a{}{}/{:02x}/f{} d{}{} z{}{}",
        t.ate ? 1 : 0,
        static_cast<int>(t.atst),
        t.aref,
        static_cast<int>(t.afail),
        t.date ? 1 : 0,
        t.datm ? 1 : 0,
        t.zte ? 1 : 0,
        static_cast<int>(t.ztst)
    );
}

// Returns how many bytes of data follow `tag`: NLOOP times NREG quadwords (PACKED), NLOOP times
// NREG 64-bit words padded to whole quadwords (REGLIST), NLOOP quadwords (IMAGE, DISABLE).
std::size_t tag_data_size(const gs::GifTag& tag) {
    const std::size_t count = std::size_t{tag.nloop} * tag.nreg;

    // Each data format counts its own way.
    switch (tag.flg) {
        case gs::GifTag::kPacked:
            return count * 16;
        case gs::GifTag::kReglist:
            return ((count + 1) / 2) * 16;  // padded to whole quadwords
        case gs::GifTag::kImage:
        case gs::GifTag::kDisable:
            break;
    }

    return std::size_t{tag.nloop} * 16;
}

// The registers of drawing context 2, each with its copy in context 1.
constexpr std::array<std::pair<std::uint8_t, std::uint8_t>, 10> kSecondContext = {{
    {gs::kTex0_2, gs::kTex0_1},
    {gs::kTex2_2, gs::kTex2_1},
    {gs::kTex1_2, gs::kTex1_1},
    {gs::kClamp2, gs::kClamp1},
    {gs::kXyoffset2, gs::kXyoffset1},
    {gs::kScissor2, gs::kScissor1},
    {gs::kAlpha2, gs::kAlpha1},
    {gs::kTest2, gs::kTest1},
    {gs::kFrame2, gs::kFrame1},
    {gs::kZbuf2, gs::kZbuf1},
}};

}  // namespace

// ---- GifInterpreter ----

GifInterpreter::GifInterpreter(TexturePool& textures, DirectConfig config)
    : m_textures(textures),
      m_config(config) {
    // What the game's draw environment sets up (RENDERER.md section 5): the
    // picture centred at (2048, 2048) of the chip's coordinate space, the
    // whole screen as the scissor, 24-bit depth, the depth test passing.
    for (Context& c : m_context) {
        c.xyoffset =
            {static_cast<std::uint32_t>((2048 - config.screen_width / 2) << 4),
             static_cast<std::uint32_t>((2048 - config.screen_height / 2) << 4)};
        c.scissor =
            {0,
             static_cast<std::uint32_t>(config.screen_width - 1),
             0,
             static_cast<std::uint32_t>(config.screen_height - 1)};
        c.test.zte = true;
        c.test.ztst = gs::DepthTest::Always;
        c.zbuf.psm = 1;
    }
}

void GifInterpreter::clear() {
    m_gif_pending.clear();
    m_targets.clear();
    m_vertices.clear();
    m_flat_sprites.clear();
    m_draws.clear();
    m_hud_side = 0;
    m_hud_stretch = false;
    m_hud_split = -1;
    m_place = 0;
    m_place_first.clear();
    m_whole = false;
    m_picture = false;
    m_unclipped = false;
    m_recorded_target = 0;
    m_recorded_scissor_set = false;
    m_error.clear();
}

void GifInterpreter::carry(std::vector<DirectDraw> draws, std::vector<DirectVertex> vertices) {
    m_draws = std::move(draws);
    m_vertices = std::move(vertices);
}

bool GifInterpreter::fail(std::string message) {
    m_error = std::move(message);
    return false;
}

const gs::Prim& GifInterpreter::attributes() const {
    return m_use_prim_attributes ? m_prim : m_prmode;
}

const GifInterpreter::Context& GifInterpreter::context() const {
    return m_context[attributes().ctxt ? 1 : 0];
}

bool GifInterpreter::gif(std::span<const std::uint8_t> input) {
    // A tag whose data the last packet did not finish goes on in this one: the GIF keeps its
    // state between transfers (an image upload is often split over several VIF DIRECTs).
    std::vector<std::uint8_t> joined;
    std::span<const std::uint8_t> packet = input;

    // The bytes left over from the last packet come first.
    if (!m_gif_pending.empty()) {
        joined.swap(m_gif_pending);
        joined.insert(joined.end(), input.begin(), input.end());
        packet = joined;
    }

    std::size_t at = 0;

    // Read one tag and its data per pass, while a whole tag header is left.
    while (at + 16 <= packet.size()) {
        const gs::GifTag tag = gs::GifTag::decode(read64(packet, at), read64(packet, at + 8));
        const std::size_t tag_at = at;

        at += 16;

        const std::size_t size = tag_data_size(tag);

        // Data not all here is cut off, or (an open transfer's image data) runs on.
        if (at + size > packet.size()) {
            return cut_tag(tag, packet, tag_at);
        }

        const std::span<const std::uint8_t> data = packet.subspan(at, size);

        // Each data format of the tag is read its own way.
        switch (tag.flg) {
            case gs::GifTag::kPacked:
                read_packed(tag, data);
                break;
            case gs::GifTag::kReglist:
                read_reglist(tag, data);
                break;
            case gs::GifTag::kImage:
            case gs::GifTag::kDisable:
                image_data(data);
                break;
        }

        at += size;
    }

    // Bytes left after the last whole tag are not GIF data.
    if (at != packet.size()) {
        return fail(std::format("GIF packet of {} bytes ends inside a tag", packet.size()));
    }

    return true;
}

bool GifInterpreter::carry_tag(std::span<const std::uint8_t> packet, std::size_t from) {
    m_gif_pending.assign(packet.begin() + static_cast<std::ptrdiff_t>(from), packet.end());
    return true;
}

bool GifInterpreter::cut_tag(
    const gs::GifTag& tag, std::span<const std::uint8_t> packet, std::size_t from
) {
    const bool image = tag.flg == gs::GifTag::kImage || tag.flg == gs::GifTag::kDisable;

    // Image data runs on into the next DIRECT only for a transfer the game opened
    // (TRXDIR); without one this is not GIF data either.
    if (image && m_upload_bytes != 0) {
        return carry_tag(packet, from);
    }

    // A register tag (PACKED, REGLIST) cut off by the end of a VIF DIRECT, or image data with no
    // transfer open: the game's own packets always finish those inside the DIRECT (only a
    // transfer's image data runs on into the next one), so this is a transfer of something that
    // is not GIF data (a reference to memory the port has put other bytes in). Dropped, so that
    // the next DIRECT is read from its first tag again.
    // Outside a VIF DIRECT the packet is kept whole for the next call.
    if (!m_in_direct) {
        return carry_tag(packet, from);
    }

    log::debug(
        "a GIF register tag runs past the end of its DIRECT ({} bytes left): dropped",
        packet.size() - from
    );

    return true;
}

void GifInterpreter::read_packed(const gs::GifTag& tag, std::span<const std::uint8_t> data) {
    std::size_t at = 0;

    // With PRE set, the tag's PRIM field is written first.
    if (tag.pre) {
        write_prim(tag.prim);
    }

    // NLOOP loops of NREG registers, one quadword each.
    for (std::uint32_t loop = 0; loop < tag.nloop; ++loop) {
        // Each register of the tag's list in turn.
        for (std::uint32_t r = 0; r < tag.nreg; ++r) {
            const std::uint64_t lo = read64(data, at);
            const std::uint64_t hi = read64(data, at + 8);

            at += 16;
            packed_register(tag.reg(r), lo, hi);
        }
    }
}

void GifInterpreter::packed_register(std::uint32_t descriptor, std::uint64_t lo, std::uint64_t hi) {
    // Each packed descriptor decodes its quadword its own way.
    switch (descriptor) {
        case gs::kPackedPrim:
            write_prim(lo & 0x7FF);
            break;
        case gs::kPackedRgbaq:
            m_current.rgba[0] = static_cast<std::uint8_t>(lo);
            m_current.rgba[1] = static_cast<std::uint8_t>(lo >> 32);
            m_current.rgba[2] = static_cast<std::uint8_t>(hi);
            m_current.rgba[3] = static_cast<std::uint8_t>(hi >> 32);
            m_current.q = m_packed_q;
            break;
        case gs::kPackedSt:
            m_current.s = as_float(static_cast<std::uint32_t>(lo));
            m_current.t = as_float(static_cast<std::uint32_t>(lo >> 32));
            m_packed_q = as_float(static_cast<std::uint32_t>(hi));
            break;
        case gs::kPackedUv:
            m_current.u = gs::bits(lo, 0, 14);
            m_current.v = gs::bits(lo, 32, 14);
            break;
        case gs::kPackedXyzf2:
        case gs::kPackedXyzf3: {
            m_current.x = gs::bits(lo, 0, 16);
            m_current.y = gs::bits(lo, 32, 16);
            m_current.z = gs::bits(hi, 4, 24);
            m_current.fog = static_cast<std::uint8_t>(gs::bits(hi, 36, 8));
            const bool adc = gs::bits(hi, 47, 1) != 0;
            kick(descriptor == gs::kPackedXyzf2 && !adc);
            break;
        }
        case gs::kPackedXyz2:
        case gs::kPackedXyz3: {
            m_current.x = gs::bits(lo, 0, 16);
            m_current.y = gs::bits(lo, 32, 16);
            m_current.z = gs::bits(hi, 0, 32);
            const bool adc = gs::bits(hi, 47, 1) != 0;
            kick(descriptor == gs::kPackedXyz2 && !adc);
            break;
        }
        case gs::kPackedTex0_1:
        case gs::kPackedTex0_2:
        case gs::kPackedClamp1:
        case gs::kPackedClamp2:
            // These descriptors are the registers' own addresses.
            write_register(static_cast<std::uint8_t>(descriptor), lo);
            break;
        case gs::kPackedFog:
            m_current.fog = static_cast<std::uint8_t>(gs::bits(hi, 36, 8));
            break;
        case gs::kPackedAd:
            write_register(static_cast<std::uint8_t>(hi & 0xFF), lo);
            break;
        default:  // NOP, and the reserved 0xB
            break;
    }
}

void GifInterpreter::read_reglist(const gs::GifTag& tag, std::span<const std::uint8_t> data) {
    const std::size_t words = std::size_t{tag.nloop} * tag.nreg;

    // Each 64-bit word goes to the register its place in the list names.
    for (std::size_t i = 0; i < words; ++i) {
        const auto reg =
            static_cast<std::uint8_t>(tag.reg(static_cast<std::uint32_t>(i % tag.nreg)));

        // In a REGLIST the descriptor is the register's address;
        // A+D and NOP write nothing.
        if (reg != gs::kPackedAd && reg != gs::kPackedNop) {
            write_register(reg, read64(data, i * 8));
        }
    }
}

bool GifInterpreter::vif(std::span<const std::uint8_t> stream) {
    std::size_t at = 0;

    // Read one VIF code per pass, while a whole code is left.
    while (at + 4 <= stream.size()) {
        const std::uint32_t code = read32(stream, at);
        const std::size_t code_at = at;

        run_splices(code_at);
        at += 4;
        const std::uint32_t command = (code >> 24) & 0x7F;
        const std::uint32_t immediate = code & 0xFFFF;

        // Only DIRECT carries data the renderer reads; the other codes are stepped over.
        switch (command) {
            case 0x00:  // NOP
            case 0x01:  // STCYCL
            case 0x02:  // OFFSET
            case 0x03:  // BASE
            case 0x04:  // ITOP
            case 0x05:  // STMOD
            case 0x06:  // MSKPATH3
            case 0x07:  // MARK
            case 0x10:  // FLUSHE
            case 0x11:  // FLUSH
            case 0x13:  // FLUSHA
                break;
            case 0x20:  // STMASK, one word
                at += 4;
                break;
            case 0x30:  // STROW
            case 0x31:  // STCOL, four words
                at += 16;
                break;
            case 0x50:  // DIRECT
            case 0x51:  // DIRECTHL
                // A DIRECT that fails stops the stream.
                if (!vif_direct(stream, at, code_at, immediate)) {
                    return false;
                }

                break;
            default:
                return fail(
                    std::format(
                        "VIF command {:#04x} at {:#x} feeds a VU program; the direct "
                        "renderer reads only DIRECT data",
                        command,
                        code_at
                    )
                );
        }
    }

    return true;
}

bool GifInterpreter::vif_direct(
    std::span<const std::uint8_t> stream,
    std::size_t& at,
    std::size_t code_at,
    std::uint32_t immediate
) {
    const std::size_t size = std::size_t{immediate == 0 ? 65536u : immediate} * 16;

    // A DIRECT whose data runs past the stream is a broken stream.
    if (at + size > stream.size()) {
        return fail(std::format("VIF DIRECT at {:#x} runs past the stream", code_at));
    }

    m_in_direct = true;
    const bool read = gif(stream.subspan(at, size));

    m_in_direct = false;

    // A GIF packet that failed stops the stream too.
    if (!read) {
        return false;
    }

    at += size;

    return true;
}

void GifInterpreter::write_prim(std::uint64_t value) {
    m_prim = gs::Prim::decode(value);
    m_queued = 0;  // a PRIM write starts a new primitive
    m_strip_triangles = 0;
    m_state_dirty = true;
}

void GifInterpreter::write_register(std::uint8_t address, std::uint64_t value) {
    log_register(address, value);

    // The vertex registers, PRIM, the port's markers and a transfer's registers change no draw
    // state; the drawing state's registers mark it to be worked out again; the rest do nothing.
    if (write_vertex_register(address, value) || write_transfer_register(address, value)) {
        return;
    }

    // A register of the drawing state.
    if (write_state_register(address, value)) {
        m_state_dirty = true;
    }
}

void GifInterpreter::log_register(std::uint8_t address, std::uint64_t value) const {
    // With draw dumping on, the registers that place draws and transfers are logged.
    if (g_dump_draws
        && (address == gs::kFrame1 || address == gs::kFrame2 || address == gs::kTrxdir
            || address == gs::kXyoffset1 || address == gs::kScissor1 || address == gs::kTex0_1
            || address == gs::kTex0_2 || address == 0x19 || address == 0x41 || address == 0x4d)) {
        log::info(
            "reg {:#04x} = {:#018x} (bitbltbuf sbp {:#x} dbp {:#x} dbw {} trxpos {},{}->{},{} "
            "trxreg {}x{})",
            address,
            value,
            m_bitbltbuf.sbp,
            m_bitbltbuf.dbp,
            m_bitbltbuf.dbw,
            m_trxpos.ssax,
            m_trxpos.ssay,
            m_trxpos.dsax,
            m_trxpos.dsay,
            m_trxreg.rrw,
            m_trxreg.rrh
        );

        // A texture register is logged decoded too.
        if (address == gs::kTex0_1 || address == gs::kTex0_2) {
            const gs::Tex0 t = gs::Tex0::decode(value);

            log::info(
                "  tex0 tbp {:#x} psm {:#x} cbp {:#x} csa {} cld {}",
                t.tbp0,
                t.psm,
                t.cbp,
                t.csa,
                t.cld
            );
        }
    }
}

bool GifInterpreter::write_vertex_register(std::uint8_t address, std::uint64_t value) {
    // The vertex registers, PRIM and the markers.
    switch (address) {
        case 0x7F:  // NOP; the port's marker for a quad of the 2D layer drawn natively
            write_marker(value);
            return true;
        case gs::kPrim:
            write_prim(value);
            return true;
        case gs::kRgbaq:
            // RGBAQ holds one byte per colour channel in its low word.
            for (int i = 0; i < 4; ++i) {
                m_current.rgba[i] = static_cast<std::uint8_t>(value >> (i * 8));
            }

            m_current.q = as_float(gs::bits(value, 32, 32));
            return true;
        case gs::kSt:
            m_current.s = as_float(gs::bits(value, 0, 32));
            m_current.t = as_float(gs::bits(value, 32, 32));
            return true;
        case gs::kUv:
            m_current.u = gs::bits(value, 0, 14);
            m_current.v = gs::bits(value, 16, 14);
            return true;
        case gs::kXyzf2:
        case gs::kXyzf3:
            m_current.x = gs::bits(value, 0, 16);
            m_current.y = gs::bits(value, 16, 16);
            m_current.z = gs::bits(value, 32, 24);
            m_current.fog = static_cast<std::uint8_t>(gs::bits(value, 56, 8));
            kick(address == gs::kXyzf2);
            return true;
        case gs::kXyz2:
        case gs::kXyz3:
            m_current.x = gs::bits(value, 0, 16);
            m_current.y = gs::bits(value, 16, 16);
            m_current.z = gs::bits(value, 32, 32);
            kick(address == gs::kXyz2);
            return true;
        case gs::kFog:
            m_current.fog = static_cast<std::uint8_t>(gs::bits(value, 56, 8));
            return true;
        default:
            return false;
    }
}

void GifInterpreter::write_marker(std::uint64_t value) {
    // The low bits of a marker carry its argument.
    if ((value >> 48) == kUiQuadMarker && (value & 0xFFFFFFu) < m_ui_quads.size()) {
        native_quad(m_ui_quads[value & 0xFFFFFFu]);
    } else if ((value >> 48) == kFrameMarker) {
        draw_frame_snapshot();
    } else if ((value >> 48) == kHudSideMarker) {
        hud_side(
            static_cast<std::int32_t>(value & 0xFFFFFFFFu),
            (value & kHudStretch) != 0,
            (value & kHudSplit) != 0 ? static_cast<int>((value >> 34) & 0xFFFu) : -1
        );
    } else if ((value >> 48) == kWholeMarker) {
        m_whole = (value & 1u) != 0;
        m_state_dirty = true;
    } else if ((value >> 48) == kPictureMarker) {
        m_picture = (value & 1u) != 0;
        m_state_dirty = true;
    } else if ((value >> 48) == kUnclippedMarker) {
        // Draws from here keep the picture's place but not its sides' cut (low bit 1).
        m_unclipped = (value & 1u) != 0;
        m_state_dirty = true;
    } else if ((value >> 48) == kMobyMarker) {
        moby_draw(value);
    }
}

bool GifInterpreter::write_transfer_register(std::uint8_t address, std::uint64_t value) {
    // The registers of an image transfer.
    switch (address) {
        case gs::kBitbltbuf:
            m_bitbltbuf = gs::Bitbltbuf::decode(value);
            return true;
        case gs::kTrxpos:
            m_trxpos = gs::Trxpos::decode(value);
            return true;
        case gs::kTrxreg:
            m_trxreg = gs::Trxreg::decode(value);
            return true;
        case gs::kTrxdir:
            start_transfer(gs::bits(value, 0, 2));
            return true;
        default:
            return false;
    }
}

bool GifInterpreter::write_state_register(std::uint8_t address, std::uint64_t value) {
    // A register of context 2 is written as its context 1 copy is, into context 2.
    for (const auto& [second, first] : kSecondContext) {
        // This register's copy in context 1.
        if (address == second) {
            return write_context_register(m_context[1], first, value);
        }
    }

    // Context 1's registers, then the rest of the drawing state.
    if (write_context_register(m_context[0], address, value)) {
        return true;
    }

    // The registers the two contexts share.
    switch (address) {
        case gs::kPrmodecont:
            m_use_prim_attributes = (value & 1) != 0;
            break;
        case gs::kPrmode:
            m_prmode = gs::Prim::decode(value);
            break;
        case gs::kTexa:
            m_texa = gs::Texa::decode(value);
            break;
        case gs::kFogcol:
            m_fog_colour = gs::bits(value, 0, 24);
            break;
        default:
            // TEXCLUT, MIPTBP, TEXFLUSH, DIMX, DTHE, COLCLAMP, PABE, FBA,
            // SCANMSK, HWREG, SIGNAL, FINISH, LABEL: nothing a draw call
            // depends on yet (colour is always clamped; dithering is off).
            return false;
    }

    return true;
}

bool GifInterpreter::write_context_register(Context& c, std::uint8_t address, std::uint64_t value) {
    // Each register of a context, by its context 1 address.
    switch (address) {
        case gs::kTex0_1:
            c.tex0 = gs::Tex0::decode(value);
            clut_load(c.tex0);
            break;
        case gs::kTex2_1:
            write_tex2(c, value);
            break;
        case gs::kTex1_1:
            c.tex1 = gs::Tex1::decode(value);
            break;
        case gs::kClamp1:
            c.clamp = gs::Clamp::decode(value);
            break;
        case gs::kXyoffset1:
            c.xyoffset = gs::Xyoffset::decode(value);
            break;
        case gs::kScissor1:
            c.scissor = gs::Scissor::decode(value);
            break;
        case gs::kAlpha1:
            c.alpha = gs::Alpha::decode(value);
            break;
        case gs::kTest1:
            c.test = gs::Test::decode(value);
            break;
        case gs::kFrame1:
            write_frame(c, value);
            break;
        case gs::kZbuf1:
            c.zbuf = gs::Zbuf::decode(value);
            break;
        default:
            return false;
    }

    return true;
}

void GifInterpreter::write_tex2(Context& c, std::uint64_t value) {
    // TEX2 rewrites TEX0's format and CLUT fields, nothing else.
    const gs::Tex0 t = gs::Tex0::decode(value);

    c.tex0.psm = t.psm;
    c.tex0.cbp = t.cbp;
    c.tex0.cpsm = t.cpsm;
    c.tex0.csm = t.csm;
    c.tex0.csa = t.csa;
    c.tex0.cld = t.cld;
    clut_load(c.tex0);
}

void GifInterpreter::write_frame(Context& c, std::uint64_t value) {
    c.frame = gs::Frame::decode(value);
    m_targets.push_back(c.frame.fbp * 32);

    // A frame buffer on screen is noted once, by its block.
    if (!is_offscreen(c.frame)
        && std::none_of(m_frame_buffers.begin(), m_frame_buffers.end(), [&](const FrameBuffer& f) {
               return f.block == c.frame.fbp * 32;
           })) {
        m_frame_buffers.push_back({c.frame.fbp * 32, c.frame.fbw});
    }
}

void GifInterpreter::start_transfer(std::uint32_t direction) {
    // The direction picks an upload from the host, or a copy inside the chip.
    if (direction == 0) {
        open_upload();
    } else if (direction == 2) {
        copy_in_chip();
    }
}

void GifInterpreter::open_upload() {
    // Host to chip: the IMAGE data that follows is the rectangle.
    m_upload = ImageUpload{
        m_bitbltbuf.dbp,
        m_bitbltbuf.dbw,
        m_bitbltbuf.dpsm,
        m_trxpos.dsax,
        m_trxpos.dsay,
        m_trxreg.rrw,
        m_trxreg.rrh,
        {},
        m_bitbltbuf.generated
    };
    m_upload_bytes = image_bytes(
        m_bitbltbuf.dpsm, static_cast<int>(m_trxreg.rrw), static_cast<int>(m_trxreg.rrh)
    );
    m_upload.data.reserve(m_upload_bytes);
}

void GifInterpreter::copy_in_chip() {
    // A copy inside the chip's memory. Out of a frame buffer, it is the game taking
    // part of the frame as a texture: kept as where that texture's texels are in the
    // frame, for the draws that read it. Other copies move textures the pool does not
    // follow yet.
    int x = 0;
    int y = 0;
    int lines = 0;

    overwritten(
        m_bitbltbuf.dbp,
        m_bitbltbuf.dbw,
        m_bitbltbuf.dpsm,
        m_trxpos.dsay,
        m_trxreg.rrh
    );  // copied over, as an upload (image_data)

    // A copy out of the frame is kept as where the texture is in the frame.
    if (frame_source(m_bitbltbuf.sbp, x, y, lines)) {
        static log::Capped told(100);

        // Logged at most 100 times, and only with verbose logging.
        if (log::verbose_on() && told()) {
            log::verbose(
                "2D: part of the frame copied to block {:#x} ({}x{})",
                m_bitbltbuf.dbp,
                m_trxreg.rrw,
                m_trxreg.rrh
            );
        }

        m_frame_copies.push_back(
            {m_bitbltbuf.dbp,
             x + static_cast<int>(m_trxpos.ssax) - static_cast<int>(m_trxpos.dsax),
             y + static_cast<int>(m_trxpos.ssay) - static_cast<int>(m_trxpos.dsay),
             lines}
        );
    } else {
        log::debug(
            "GS local-to-local transfer ignored (block {:#x} to {:#x})",
            m_bitbltbuf.sbp,
            m_bitbltbuf.dbp
        );
    }
}

void GifInterpreter::image_data(std::span<const std::uint8_t> data) {
    // Image data with no transfer open has nowhere to go.
    if (m_upload_bytes == 0) {
        log::debug("GIF IMAGE data without a transfer ({} bytes)", data.size());
        return;
    }

    const std::size_t take = std::min(data.size(), m_upload_bytes - m_upload.data.size());

    m_upload.data.insert(
        m_upload.data.end(), data.begin(), data.begin() + static_cast<std::ptrdiff_t>(take)
    );

    // The transfer is complete once all its bytes are here.
    if (m_upload.data.size() >= m_upload_bytes) {
        // With draw dumping on, each upload is logged.
        if (g_dump_draws) {
            log::info(
                "upload to block {:#x} width {} psm {:#x} at {},{} size {}x{}",
                m_upload.dbp,
                m_upload.dbw,
                m_upload.dpsm,
                m_upload.x,
                m_upload.y,
                m_upload.width,
                m_upload.height
            );
        }

        // What the game drew off-screen, or copied out of the frame, where this rectangle now is is
        // gone: a texture read from there now is the one uploaded. Kept as a target, every draw of
        // a texture the game later puts there (its HUD's and menus' pages reuse that memory) would
        // show the old target, blank.
        overwritten(m_upload.dbp, m_upload.dbw, m_upload.dpsm, m_upload.y, m_upload.height);

        // A 32-bit upload into the draw buffer is drawn into the frame too.
        if (m_upload.dpsm == gs::kPsmct32 && m_upload.dbp >= g_draw_buffer_block
            && m_upload.dbp
                   < g_draw_buffer_block + kDrawBufferWidth * (g_draw_buffer_lines / 32) * 32) {
            draw_frame_upload(m_upload);
        }

        m_textures.upload(std::move(m_upload));
        m_upload = ImageUpload{};
        m_upload_bytes = 0;
        m_state_dirty = true;  // the bound texture may be the one just replaced
    }
}

// NOLINTNEXTLINE(readability-function-size): public API with two outputs, kept for its callers
bool frame_pixel(
    std::uint32_t base, std::uint32_t width, int x, int y, int& frame_x, int& frame_y
) {
    // Only a block inside the draw buffer, on a page start, with a width, is in the frame.
    if (base < g_draw_buffer_block || (base - g_draw_buffer_block) % 32 != 0 || width == 0) {
        return false;
    }

    const int page = static_cast<int>((base - g_draw_buffer_block) / 32)
                     + (y / 32) * static_cast<int>(width) + x / 64;
    frame_x = (page % static_cast<int>(kDrawBufferWidth)) * 64 + x % 64;
    frame_y = (page / static_cast<int>(kDrawBufferWidth)) * 32 + y % 32;

    return frame_y < g_draw_buffer_lines;
}

namespace {

// Past the middle third on each side: what is across the middle is no side's. The triangles
// are the frame's only: what the HUD draws off-screen goes with the sprite that shows it.
// Triangles that overlap are one element and move together, or a long panel would come apart
// where it crosses the middle third.
constexpr float kHudMiddle = 56.0f / 256.0f;

// A part of the HUD that moves out to its side (hud_side's triangles, place_items' items): its first
// vertex, its box in clip space, and its parent among the parts whose boxes overlap it.
struct HudPart {
    std::uint32_t first;
    float left, right, top, bottom;
    int parent;
};

// The glyph runs of a HUD side's triangles: each triangle's run, and each run's left and right
// edge (empty with stretching off).
struct GlyphRuns {
    std::vector<int> run;
    std::vector<std::pair<float, float>> extent;
};

// Returns the root of part `n`'s element.
int part_root(std::vector<HudPart>& parts, int n) {
    // Follow the parents to the root, halving the path as it goes.
    while (parts[static_cast<std::size_t>(n)].parent != n) {
        auto& parent = parts[static_cast<std::size_t>(n)].parent;

        parent = parts[static_cast<std::size_t>(parent)].parent;
        n = parent;
    }

    return n;
}

// Puts every two parts whose boxes overlap in one element.
void join_overlapping(std::vector<HudPart>& parts) {
    // Join every two parts whose bounding boxes overlap.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        // Each later triangle against this one.
        for (std::size_t k = i + 1; k < parts.size(); ++k) {
            const HudPart& p = parts[i];
            const HudPart& q = parts[k];

            // Overlapping boxes put the two in one element.
            if (p.left <= q.right && q.left <= p.right && p.top <= q.bottom && q.top <= p.bottom) {
                parts[static_cast<std::size_t>(part_root(parts, static_cast<int>(k)))].parent =
                    part_root(parts, static_cast<int>(i));
            }
        }
    }
}

// Returns each part's element's left and right edge, by the element's root.
std::vector<std::pair<float, float>> part_extents(std::vector<HudPart>& parts) {
    std::vector<std::pair<float, float>> extent(
        parts.size(), {std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest()}
    );

    // Find each element's left and right edge.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        auto& e = extent[static_cast<std::size_t>(part_root(parts, static_cast<int>(i)))];

        e.first = std::min(e.first, parts[i].left);
        e.second = std::max(e.second, parts[i].right);
    }

    return extent;
}

// Returns the frame's triangles drawn since vertex `since` (not those of off-screen targets),
// newest draw first, each its own element.
std::vector<HudPart> hud_triangles(
    std::span<const DirectDraw> draws, std::span<const DirectVertex> vertices, std::uint32_t since
) {
    std::vector<HudPart> triangles;

    // Collect the frame's triangles drawn since the side opened, newest draw first.
    for (auto d = draws.rbegin(); d != draws.rend() && d->first + d->count > since; ++d) {
        // Draws to an off-screen target, or with nothing in them, are skipped.
        if (d->state.target != 0 || d->count == 0) {
            continue;
        }

        // Each triangle of the draw since the side opened.
        for (std::uint32_t i = std::max(d->first, since); i + 3 <= d->first + d->count; i += 3) {
            const auto& a = vertices[i];
            const auto& b = vertices[i + 1];
            const auto& c = vertices[i + 2];

            triangles.push_back(
                {i,
                 std::min({a.x, b.x, c.x}),
                 std::max({a.x, b.x, c.x}),
                 std::min({a.y, b.y, c.y}),
                 std::max({a.y, b.y, c.y}),
                 static_cast<int>(triangles.size())}
            );
        }
    }

    return triangles;
}

// Returns the side each part goes to with a split line at `line` in clip space: -1 left, 1 right.
std::vector<int> hud_split_sides(const std::vector<HudPart>& parts, float line) {
    // A piece near the line (a bar's tip, its neighbour's corner, which overlap) goes with
    // the clear piece drawn nearest before it: the game draws each bar's pieces together.
    constexpr float kBand = 0.03f;
    std::vector<std::size_t> order(parts.size());

    // Number the parts, then sort them by the order they were drawn in.
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }

    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        return parts[a].first < parts[b].first;
    });
    std::vector<int> to(parts.size(), 0);  // -1 left, 1 right

    // A piece clear of the line goes to the side its centre is on.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const float centre = (parts[i].left + parts[i].right) / 2.0f;

        // A piece inside the band is decided below.
        if (std::abs(centre - line) > kBand) {
            to[i] = centre < line ? -1 : 1;
        }
    }

    // A piece in the band takes the side of the nearest clear piece drawn before it, else
    // after it.
    for (std::size_t n = 0; n < order.size(); ++n) {
        const std::size_t i = order[n];

        // A piece already on a side keeps it.
        if (to[i] != 0) {
            continue;
        }

        int side = 0;

        // Look back for the nearest piece drawn before it with a side.
        for (std::size_t back = n; back-- > 0 && side == 0;) {
            side = to[order[back]];
        }

        // Then forward, when none came before.
        for (std::size_t on = n + 1; on < order.size() && side == 0; ++on) {
            side = to[order[on]];
        }

        const float centre = (parts[i].left + parts[i].right) / 2.0f;

        // With no clear piece either way, its own centre decides.
        if (side == 0) {
            side = centre < line ? -1 : 1;
        }

        to[i] = side;
    }

    return to;
}

// Moves the parts left of the split line at `split` (the chip's pixels of a screen `width` wide)
// out as one block to the left edge, and the rest to the right, each `move` past it.
void move_hud_blocks(
    const std::vector<HudPart>& parts,
    std::vector<DirectVertex>& vertices,
    int split,
    int width,
    float move
) {
    // Two blocks, either side of the line, each out to its edge whole.
    constexpr float kBlockMargin = 16.0f / 320.0f;

    const float line = static_cast<float>(split) * 2.0f / static_cast<float>(width) - 1.0f;
    const std::vector<int> to = hud_split_sides(parts, line);

    float left = std::numeric_limits<float>::max();
    float right = std::numeric_limits<float>::lowest();

    // Find each block's outer edge.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        // Left pieces set the left edge; right pieces the right.
        if (to[i] < 0) {
            left = std::min(left, parts[i].left);
        } else {
            right = std::max(right, parts[i].right);
        }
    }

    const float to_left = -(move + std::max(0.0f, left + 1.0f - kBlockMargin));
    const float to_right = move + std::max(0.0f, 1.0f - right - kBlockMargin);

    // Move every triangle by its block's shift.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const float shift = to[i] < 0 ? to_left : to_right;

        // The three vertices of the triangle.
        for (std::uint32_t k = parts[i].first; k < parts[i].first + 3; ++k) {
            vertices[k].x += shift;
        }
    }
}

// Returns the root of triangle `n`'s run.
int run_root(const std::vector<int>& run, int n) {
    // Follow the links to the run's first triangle.
    while (run[static_cast<std::size_t>(n)] != n) {
        n = run[static_cast<std::size_t>(n)];
    }

    return n;
}

// Joins the glyphs of one line that are close together into runs.
void join_glyph_runs(const std::vector<HudPart>& parts, std::vector<int>& run) {
    // A small part is a glyph or an icon when it is low: the glyphs of one line of text (close
    // together, on the same height) are one run, which goes out as a whole, so a line across
    // the middle of a panel is never split into the pieces left, middle and right of it.
    constexpr float kGlyphHeight = 32.0f / 208.0f;
    constexpr float kRunGap = 12.0f / 256.0f;

    const auto glyph = [&](const HudPart& t) {
        return t.right - t.left < kHudMiddle && t.bottom - t.top < kGlyphHeight;
    };

    // Join every two glyphs on one line that are close together.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const HudPart& p = parts[i];

        // Only glyphs join runs.
        if (!glyph(p)) {
            continue;
        }

        // Each later triangle against this one.
        for (std::size_t k = i + 1; k < parts.size(); ++k) {
            const HudPart& q = parts[k];
            const float shared = std::min(p.bottom, q.bottom) - std::max(p.top, q.top);
            const float lower = std::min(p.bottom - p.top, q.bottom - q.top) / 2.0f;

            // Two glyphs sharing over half their height and within kRunGap of each other
            // are one run.
            if (glyph(q) && shared > lower && p.left <= q.right + kRunGap
                && q.left <= p.right + kRunGap) {
                run[static_cast<std::size_t>(run_root(run, static_cast<int>(k)))] =
                    run_root(run, static_cast<int>(i));
            }
        }
    }
}

// Returns the glyph runs of a HUD side's triangles (stretching on).
GlyphRuns glyph_runs(const std::vector<HudPart>& parts) {
    GlyphRuns runs{std::vector<int>(parts.size()), {}};
    std::vector<int>& run = runs.run;
    std::vector<std::pair<float, float>>& run_extent = runs.extent;

    // Each triangle starts as its own run.
    for (std::size_t i = 0; i < run.size(); ++i) {
        run[i] = static_cast<int>(i);
    }

    join_glyph_runs(parts, run);
    run_extent.assign(
        parts.size(), {std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest()}
    );

    // Find each run's left and right edge.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        auto& e = run_extent[static_cast<std::size_t>(run_root(run, static_cast<int>(i)))];

        e.first = std::min(e.first, parts[i].left);
        e.second = std::max(e.second, parts[i].right);
        run[i] = run_root(run, static_cast<int>(i));
    }

    return runs;
}

// Moves a part of a frame round the screen (stretching on) out by `move`: whole by its run's or its
// own centre when it is small, else by each vertex.
void stretch_hud_part(
    const HudPart& t,
    const std::pair<float, float>& r,
    std::vector<DirectVertex>& vertices,
    float move
) {
    // A frame round the screen. A small part (a glyph, a corner) goes out whole by
    // where it is, so it keeps its shape; a line of glyphs by where the line is; a
    // long one (an edge, a bar's fill) by each corner, so it grows to the sides. The
    // line is a little wider than the middle third: a bar ends at a box on the
    // middle, and both its corners there stay.
    constexpr float kStretchMiddle = 64.0f / 256.0f;

    const float centre =
        r.first <= r.second ? (r.first + r.second) / 2.0f : (t.left + t.right) / 2.0f;
    const bool whole = t.right - t.left < kHudMiddle;

    // Each vertex past kStretchMiddle moves out to its side.
    for (std::uint32_t k = t.first; k < t.first + 3; ++k) {
        const float x = whole ? centre : vertices[k].x;

        // Vertices near the middle stay.
        if (std::abs(x) >= kStretchMiddle) {
            vertices[k].x += x < 0.0f ? -move : move;
        }
    }
}

// Moves each element of a HUD side out to its side by `move`, or stretches it (with `runs` from
// glyph_runs) when it is a frame round the screen; an element in the middle third stays.
void move_hud_elements(
    std::vector<HudPart>& parts,
    const GlyphRuns& runs,
    std::vector<DirectVertex>& vertices,
    float move,
    bool stretch
) {
    const std::vector<std::pair<float, float>> extent = part_extents(parts);

    // Move each triangle by its element's place.
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& e = extent[static_cast<std::size_t>(part_root(parts, static_cast<int>(i)))];
        const float mid = (e.first + e.second) / 2.0f;

        // With stretching on, an element across the middle third is a frame round the screen.
        if (stretch && e.first < -kHudMiddle && e.second > kHudMiddle) {
            const auto& r = runs.extent[static_cast<std::size_t>(runs.run[i])];

            stretch_hud_part(parts[i], r, vertices, move);
            continue;
        }

        // An element whose middle is in the middle third stays.
        if (std::abs(mid) < kHudMiddle) {
            continue;
        }

        // The element moves whole to its side.
        for (std::uint32_t k = parts[i].first; k < parts[i].first + 3; ++k) {
            vertices[k].x += mid < 0.0f ? -move : move;
        }
    }
}

// Returns the items of a HUD placement (each two triangles from its first vertex), each its own
// element.
std::vector<HudPart> placed_items(
    const std::vector<std::uint32_t>& place_first, std::span<const DirectVertex> vertices
) {
    std::vector<HudPart> items;

    items.reserve(place_first.size());

    // Find each item's bounding box from its six vertices.
    for (const std::uint32_t first : place_first) {
        HudPart e{
            first,
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::lowest(),
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::lowest(),
            static_cast<int>(items.size())
        };

        // The item's vertices, as far as the list goes.
        for (std::uint32_t k = first; k < first + 6 && k < vertices.size(); ++k) {
            e.left = std::min(e.left, vertices[k].x);
            e.right = std::max(e.right, vertices[k].x);
            e.top = std::min(e.top, vertices[k].y);
            e.bottom = std::max(e.bottom, vertices[k].y);
        }

        items.push_back(e);
    }

    return items;
}

}  // namespace

void GifInterpreter::hud_side(int side, bool stretch, int split) {
    // A HUD side open since an earlier marker is moved out now.
    if (m_hud_side != 0) {
        const float move =
            static_cast<float>(m_hud_side) * 2.0f / static_cast<float>(m_config.screen_width);

        std::vector<HudPart> triangles = hud_triangles(m_draws, m_vertices, m_hud_side_first);

        join_overlapping(triangles);

        // With a split line, each piece goes to the block on its side, and the whole block moves.
        if (m_hud_split >= 0 && !triangles.empty()) {
            move_hud_blocks(triangles, m_vertices, m_hud_split, m_config.screen_width, move);
            triangles.clear();
        }

        const GlyphRuns runs = m_hud_stretch ? glyph_runs(triangles)
                                             : GlyphRuns{std::vector<int>(triangles.size()), {}};

        move_hud_elements(triangles, runs, m_vertices, move, m_hud_stretch);
    }

    m_hud_side = side;
    m_hud_stretch = stretch;
    m_hud_split = split;
    m_hud_side_first = static_cast<std::uint32_t>(m_vertices.size());
}

void GifInterpreter::frame_copy_state(DirectState& s) const {
    s.combine = TextureCombine::Decal;
    s.tcc = false;
    s.clamp_s = true;
    s.clamp_t = true;
    s.depth_write = false;
    s.scissor =
        {0,
         static_cast<std::uint32_t>(m_config.screen_width - 1),
         0,
         static_cast<std::uint32_t>(m_config.screen_height - 1)};
}

void GifInterpreter::draw_frame_snapshot() {
    // With no snapshot of the frame there is nothing to draw.
    if (g_frame_snapshot.texture == 0) {
        return;
    }

    DirectState s;

    s.textured = true;
    s.snapshot = true;
    frame_copy_state(s);
    m_draws.push_back({s, static_cast<std::uint32_t>(m_vertices.size()), 6});
    DirectVertex corners[4]{};

    // The four corners of the screen, with texel coordinates across the snapshot.
    for (int k = 0; k < 4; ++k) {
        DirectVertex& v = corners[k];
        const float x = static_cast<float>(k & 1);
        const float y = static_cast<float>(k >> 1);

        v.x = x * 2.0f - 1.0f;
        v.y = 1.0f - y * 2.0f;
        v.z = -1.0f;
        v.s = x;
        v.t = 1.0f - y;
        v.q = 1.0f;
        v.rgba[0] = v.rgba[1] = v.rgba[2] = v.rgba[3] = 0x80;
        v.fog = 1.0f;
    }

    const DirectVertex order[6] =
        {corners[0], corners[1], corners[2], corners[1], corners[3], corners[2]};
    m_vertices.insert(m_vertices.end(), order, order + 6);
    m_state_dirty = true;  // the next primitive's state is its own again
}

namespace {

// A run of a frame upload (draw_frame_upload): its left and right, top and bottom in the frame's
// pixels and in the upload's, and the size of the upload's texture.
struct FrameRun {
    float xs[2];
    float ys[2];
    float us[2];
    float vs[2];
    float tw;
    float th;
};

// Sets the four corners of a frame upload's run, read from the snapshot at the frame's place or
// from the upload's own texture, on a screen `screen_width` pixels wide.
void frame_run_corners(
    const FrameRun& run, bool snapshot, float screen_width, DirectVertex (&corners)[4]
) {
    // The four corners of the run.
    for (int k = 0; k < 4; ++k) {
        DirectVertex& v = corners[k];
        const int i = k & 1;
        const int j = k >> 1;

        v.x = run.xs[i] / screen_width * 2.0f - 1.0f;
        // The draw buffer fills the picture whatever its height (416 lines in a 60 Hz
        // mode).
        v.y = 1.0f - run.ys[j] / static_cast<float>(g_draw_buffer_lines) * 2.0f;
        v.z = -1.0f;

        // A snapshot is read at the frame's place; the upload's own texture at its own.
        if (snapshot) {
            v.s = run.xs[i] / screen_width;
            v.t = 1.0f - run.ys[j] / static_cast<float>(g_draw_buffer_lines);
        } else {
            v.s = run.us[i] / run.tw;
            v.t = run.vs[j] / run.th;
        }

        v.q = 1.0f;
        v.rgba[0] = v.rgba[1] = v.rgba[2] = v.rgba[3] = 0x80;
        v.fog = 1.0f;
    }
}

}  // namespace

void GifInterpreter::draw_frame_upload(const ImageUpload& upload) {
    int fx = 0;
    int fy = 0;

    // An upload outside the frame is not drawn into it.
    if (!frame_pixel(
            upload.dbp, upload.dbw, static_cast<int>(upload.x), static_cast<int>(upload.y), fx, fy
        )) {
        return;
    }

    // The pixels the port answered a read-back with: drawn from the frame as it was drawn.
    const bool snapshot = g_frame_snapshot.texture != 0
                          && std::find(
                                 g_frame_snapshot.answered.begin(),
                                 g_frame_snapshot.answered.end(),
                                 hash_bytes(upload.data.data(), upload.data.size())
                             ) != g_frame_snapshot.answered.end();

    // With draw dumping on, each frame upload is logged.
    if (g_dump_draws) {
        log::info(
            "frame upload to block {:#x}: frame pixel {},{}, {} (snapshot of {} blocks)",
            upload.dbp,
            fx,
            fy,
            snapshot ? "from the snapshot" : "its own pixels",
            g_frame_snapshot.answered.size()
        );
    }

    m_draws.push_back(
        {frame_upload_state(upload, snapshot), static_cast<std::uint32_t>(m_vertices.size()), 0}
    );
    append_frame_runs(upload, snapshot);

    m_state_dirty = true;  // the next primitive's state is its own again
}

DirectState GifInterpreter::frame_upload_state(const ImageUpload& upload, bool snapshot) {
    DirectState s;

    s.textured = true;
    s.snapshot = snapshot;

    // Without a snapshot, the upload is drawn from a texture of its own.
    if (!snapshot) {
        // The transfer itself, as a texture of its own size at its block.
        gs::Tex0 t{};

        t.tbp0 = upload.dbp;
        t.tbw = std::max<std::uint32_t>(upload.dbw, 1);
        t.psm = gs::kPsmct32;
        t.tw = static_cast<std::uint32_t>(
            std::bit_width(std::max<std::uint32_t>(upload.width, 1) - 1)
        );
        t.th = static_cast<std::uint32_t>(
            std::bit_width(std::max<std::uint32_t>(upload.height, 1) - 1)
        );
        t.tcc = false;
        // Keyed past the chip's 14-bit blocks, so that the rectangle stays one texture.
        ImageUpload copy = upload;

        copy.dbp = 0x10000u + upload.dbp;
        copy.x = 0;
        copy.y = 0;
        m_textures.upload(std::move(copy));
        t.tbp0 = 0x10000u + upload.dbp;
        s.texture = m_textures.resolve(t, m_texa);
    }

    frame_copy_state(s);

    return s;
}

void GifInterpreter::append_frame_runs(const ImageUpload& upload, bool snapshot) {
    int fx = 0;
    int fy = 0;
    const float tw = static_cast<float>(std::bit_ceil(std::max<std::uint32_t>(upload.width, 1)));
    const float th = static_cast<float>(std::bit_ceil(std::max<std::uint32_t>(upload.height, 1)));

    // One quad per run of a page row: 64 pixels across at most, 32 lines down at most.
    for (std::uint32_t y0 = 0; y0 < upload.height; y0 = (y0 / 32 + 1) * 32) {
        const std::uint32_t y1 = std::min(upload.height, (y0 / 32 + 1) * 32);

        // Walk the upload's columns, one page column at a time.
        for (std::uint32_t x0 = 0; x0 < upload.width; x0 = (x0 / 64 + 1) * 64) {
            const std::uint32_t x1 = std::min(upload.width, (x0 / 64 + 1) * 64);

            // A page outside the frame is not drawn.
            if (!frame_pixel(
                    upload.dbp,
                    upload.dbw,
                    static_cast<int>(upload.x + x0),
                    static_cast<int>(upload.y + y0),
                    fx,
                    fy
                )) {
                continue;
            }

            const float px0 = static_cast<float>(fx);
            const float py0 = static_cast<float>(fy);
            const float px1 = px0 + static_cast<float>(x1 - x0);
            const float py1 = py0 + static_cast<float>(y1 - y0);

            const FrameRun run{
                {px0, px1},
                {py0, py1},
                {static_cast<float>(x0), static_cast<float>(x1)},
                {static_cast<float>(y0), static_cast<float>(y1)},
                tw,
                th
            };
            DirectVertex corners[4]{};

            frame_run_corners(run, snapshot, static_cast<float>(m_config.screen_width), corners);

            const DirectVertex order[6] =
                {corners[0], corners[1], corners[2], corners[1], corners[3], corners[2]};
            m_vertices.insert(m_vertices.end(), order, order + 6);
            m_draws.back().count += 6;
        }
    }
}

// A quad of the 2D layer: as a textured, blended triangle strip with texel coordinates through its
// four corners, its texture and colour, drawn from the port's own record.
void GifInterpreter::native_quad(const UiQuad& quad) {
    const bool corners = (quad.flags & kUiCorners) != 0;
    const bool sprite = (quad.flags & kUiSprite) != 0;

    write_native_prim(quad, sprite);
    m_glyph = (quad.flags & kUiGlyph) != 0 && (quad.flags & kUiShadow) == 0;
    m_shadow = (quad.flags & kUiShadow) != 0;
    m_in_native = true;
    // A glyph's top and bottom sit half a texel inside its cell. Its distance field is smooth and
    // reaches across the cell's edge, so at the edge it would read the next row of the font
    // page, and a descender of the glyph above would show as a short line on top of this one.
    auto glyph_top = static_cast<float>(quad.v[0]);
    auto glyph_bottom = static_cast<float>(quad.v[0]);

    // Find the top and bottom of the glyph's texel rows.
    for (const auto v : quad.v) {
        glyph_top = std::min(glyph_top, static_cast<float>(v));
        glyph_bottom = std::max(glyph_bottom, static_cast<float>(v));
    }

    const float glyph_inset = m_glyph && glyph_bottom - glyph_top > 16.0f ? 8.0f : 0.0f;

    // Kick each corner as a vertex.
    for (int i = 0; i < 4; ++i) {
        // A sprite takes only the first and last corners.
        if (sprite && (i == 1 || i == 2)) {
            continue;
        }

        const std::uint32_t rgba = corners ? quad.corners[i] : quad.rgba;

        m_current.rgba[0] = static_cast<std::uint8_t>(rgba);
        m_current.rgba[1] = static_cast<std::uint8_t>(rgba >> 8);
        m_current.rgba[2] = static_cast<std::uint8_t>(rgba >> 16);
        m_current.rgba[3] = static_cast<std::uint8_t>(rgba >> 24);
        m_current.q = 1.0f;
        m_current.u = quad.u[i];
        m_current.v = static_cast<decltype(m_current.v)>(std::clamp(
            static_cast<float>(quad.v[i]), glyph_top + glyph_inset, glyph_bottom - glyph_inset
        ));
        m_current.x = quad.x[i];
        m_current.y = quad.y[i];
        m_current.z = quad.z;
        kick(true);
    }

    m_in_native = false;

    // The glyph flag ends with the quad, and the next primitive's state is its own again.
    if (m_glyph || m_shadow) {
        m_glyph = false;
        m_shadow = false;
        m_state_dirty = true;
    }
}

void GifInterpreter::write_native_prim(const UiQuad& quad, bool sprite) {
    const bool flat = (quad.flags & kUiFlat) != 0;

    // A quad that sets its clamp writes CLAMP_1 first.
    if ((quad.flags & kUiClamp) != 0) {
        write_register(gs::kClamp1, quad.clamp);
    }

    // A textured quad writes its TEX0_1.
    if (!flat) {
        write_register(gs::kTex0_1, quad.tex0);
    }

    // PRIM: a strip (4) or a sprite (6), blended (0x40), texel coordinates (0x100); textured (0x10)
    // unless flat, Gouraud (8) when shaded.
    std::uint64_t prim = sprite ? 0x146 : 0x144;

    // Textured unless flat.
    if (!flat) {
        prim |= 0x110;
    }

    // Gouraud when shaded.
    if ((quad.flags & kUiShaded) != 0) {
        prim |= 0x8;
    }

    write_prim(prim);
}

void GifInterpreter::moby_draw(std::uint64_t value) {
    bool aliased = false;
    const std::uint32_t target = moby_target(aliased);

    // A target off-screen gets its mobys drawn into it.
    if (target != 0) {
        moby_draw_into(target, value, aliased);
    } else if (m_screen_mobys) {
        // A menu's mobys on the screen over a world drawn under it: the first of the frame
        // clear the world's depth, the others share theirs.
        DirectDraw d;

        d.first = static_cast<std::uint32_t>(m_vertices.size());
        d.mobys = value;
        d.clear_depth = std::none_of(m_draws.begin(), m_draws.end(), [](const DirectDraw& o) {
            return o.mobys != 0 && o.state.target == 0;
        });
        m_draws.push_back(d);
    }
}

std::uint32_t GifInterpreter::moby_target(bool& aliased) const {
    std::uint32_t target = m_recorded_target != 0 ? m_recorded_target : offscreen_target();

    // A block a recorded panel was drawn through is that panel, so its mobys go there too, after
    // the panel's clear. Going Commando's cutscene object preview (Fizzwidget on a monitor) marks
    // its moby after the panel is closed.
    aliased = false;

    // Outside a recorded panel, a block a panel was drawn through is that panel.
    if (m_recorded_target == 0 && target != 0) {
        // Look the block up among the panels' blocks.
        for (const auto& [block, id] : m_panel_alias) {
            // The first panel drawn through this block is the one.
            if (block == target) {
                target = id;
                aliased = true;
                break;
            }
        }
    }

    return target;
}

void GifInterpreter::moby_draw_into(std::uint32_t target, std::uint64_t value, bool aliased) {
    DirectDraw d;

    d.state.target = target;
    d.first = static_cast<std::uint32_t>(m_vertices.size());
    d.mobys = value;

    // A recorded panel's centre is its own; else the context's offset gives it.
    if (m_recorded_target != 0) {
        d.centre_x = m_recorded_centre[0];
        d.centre_y = m_recorded_centre[1];
    } else {
        d.centre_x = 2048.0f - static_cast<float>(context().xyoffset.ofx) / 16.0f;
        d.centre_y = 2048.0f - static_cast<float>(context().xyoffset.ofy) / 16.0f;
    }

    d.clear_depth = true;

    // Depth is cleared unless the latest draw to this target was mobys.
    for (auto it = m_draws.rbegin(); it != m_draws.rend(); ++it) {
        // The latest draw to the target with anything in it decides.
        if (it->state.target == d.state.target && (it->count != 0 || it->mobys != 0)) {
            d.clear_depth = it->mobys == 0;
            break;
        }
    }

    // The panel is published and sampled by its block already (panel_aliases).
    if (!aliased && std::find(m_drawn.begin(), m_drawn.end(), target) == m_drawn.end()) {
        m_drawn.push_back(target);
    }

    // The target is noted once among the off-screen ones.
    if (!aliased
        && std::find(m_offscreen.begin(), m_offscreen.end(), target) == m_offscreen.end()) {
        m_offscreen.push_back(target);
    }

    m_draws.push_back(d);
}

// ---- Frame recorder commands ----

// The frame recorder's commands (docs/port/FRAME_RECORDER.md): drawn from their own native state,
// in the same draw list as what the stream draws, so one flush keeps their order.

void GifInterpreter::run_splices(std::size_t at) {
    // Run every recorded command whose place the stream has reached.
    while (m_recording != nullptr && m_next_splice < m_splices.size()
           && m_splices[m_next_splice].offset <= m_splice_base + at) {
        const std::uint32_t index = m_splices[m_next_splice++].command;

        // A command index past the recording is skipped.
        if (index < m_recording->commands.size()) {
            run_command(m_recording->commands[index]);
        }
    }
}

void GifInterpreter::finish_commands() {
    run_splices(SIZE_MAX - m_splice_base);
    place_items();
    m_recording = nullptr;
    m_splices = {};
    m_next_splice = 0;
}

// NOLINTNEXTLINE(readability-function-size): a dispatch over FrameOp, one call a case.
void GifInterpreter::run_command(const FrameCommand& c) {
    const FrameRecording& r = *m_recording;

    // Each recorded command acts its own way.
    switch (c.op) {
        case FrameOp::World:
            // Split screen: that player's picture goes here, over what the game drew in the view
            // before its world and under what it draws after (set_view_pictures).
            if (c.view < r.views.size()) {
                view_world(r.views[c.view]);
            }

            break;
        case FrameOp::WorldMobys:
        case FrameOp::WorldShrubs:
        case FrameOp::EffectParent:
        case FrameOp::EffectQuad:
        case FrameOp::ViewBegin:
        case FrameOp::ViewEnd:
            break;  // the window's split, strips and effect quads' tests: read where recorded
        case FrameOp::HudSide:
            hud_side(
                static_cast<std::int32_t>(c.index),
                (c.value & 1u) != 0,
                (c.value & 2u) != 0 ? static_cast<int>(c.value >> 2) : -1
            );
            break;
        case FrameOp::Wide:
            m_whole = c.index != 0;
            break;
        case FrameOp::PictureBand:
            m_picture = c.index != 0;
            break;
        case FrameOp::LastFrame:
            draw_frame_snapshot();
            break;
        case FrameOp::Mobys:
            moby_draw(c.value);
            break;
        case FrameOp::UiQuad:
            // A quad index past the recording is skipped.
            if (c.index < r.ui_quads.size()) {
                native_quad(r.ui_quads[c.index]);
            }

            break;
        case FrameOp::UiItem:
            // An item index past the recording is skipped.
            if (c.index < r.ui_items.size()) {
                native_item(r.ui_items[c.index], r.images);
            }

            break;
        case FrameOp::Fill:
            run_fill(c);
            break;
        case FrameOp::Clear:
            run_clear(c);
            break;
        case FrameOp::Picture:
            run_picture(c);
            break;
        case FrameOp::Snapshot:
            push_snapshot(c.index);
            break;
        case FrameOp::ScreenEffect:
            push_screen_effect(c);
            break;
        case FrameOp::TargetBegin:
            begin_recorded_target(c);
            break;
        case FrameOp::TargetEnd:
            m_recorded_target = 0;
            m_recorded_scissor_set = false;
            break;
        case FrameOp::Scissor:
            set_recorded_scissor(c);
            break;
        case FrameOp::Strip:
            break;  // the frontend draws a world strip with the world (frame.cpp); nothing here
    }

    m_state_dirty = true;  // what the stream draws next takes its own state again
}

void GifInterpreter::run_fill(const FrameCommand& c) {
    // A plain fill neither tests nor writes depth (depth_bits 0); a depth fill
    // (openrac_frame_fill_depth) tests and writes as its producer asked, at its depth
    // placed as a residual vertex's would be, so the two compare equal at the same value.
    DirectState s;

    s.blend = Blend::of(c.blend);
    s.depth = c.depth;
    s.depth_write = c.depth_write;
    s.colour_writes = c.writes;
    const bool own_depth = c.depth_bits != 0;

    // A plain fill's depth is never compared or stored: the nearest value, as before.
    const float depth =
        own_depth ? depth_clip(static_cast<double>(c.depth_value), depth_max(c.depth_bits)) : 1.0f;

    // OPENRAC_DUMP_DRAWS lists the depth fills beside the residual draws they replace.
    if (g_dump_draws && own_depth) {
        log::info(
            "recorded fill ({},{})-({},{}) whole {} rgba {:08x} depth {:#x}/{} bits "
            "test {} write {} channels {:#x}",
            c.rect[0],
            c.rect[1],
            c.rect[2],
            c.rect[3],
            c.whole,
            c.rgba,
            c.depth_value,
            static_cast<int>(c.depth_bits),
            static_cast<int>(c.depth.compare),
            c.depth_write,
            static_cast<int>(c.writes)
        );
    }

    native_rect(c, s, depth);
}

void GifInterpreter::run_clear(const FrameCommand& c) {
    DirectState s;

    s.colour_writes = (c.clear & kClearColour) != 0 ? kWriteColour : 0;
    s.depth_write = (c.clear & kClearDepth) != 0;
    s.depth = {s.depth_write, DepthCompare::Always};
    FrameCommand whole = c;

    whole.whole = true;
    // Reversed depth is cleared to its far value 0, which the 2D pass's -1..1 clip range
    // places at -1 (clip-space 0 stored 0.5).
    native_rect(whole, s, depth_clip(0.0, 1.0));
}

void GifInterpreter::run_picture(const FrameCommand& c) {
    const FrameRecording& r = *m_recording;
    DirectState s;

    s.textured = true;
    s.combine = TextureCombine::Modulate;
    s.tcc = true;
    s.linear_mag = true;
    s.linear_min = true;
    s.clamp_s = true;
    s.clamp_t = true;
    s.blend = Blend::of(c.blend);
    s.depth_write = false;

    // A value names an image of the recording (1-based); 0 means the snapshot picture.
    if (c.value != 0) {
        const std::size_t i = static_cast<std::size_t>(c.value - 1);

        // An image that is not there draws nothing.
        if (i >= r.images.size() || !r.images[i].image) {
            return;
        }

        s.texture = m_textures.ui_image(
            r.images[i].hash, *r.images[i].image, r.images[i].indexed.get(), !s.blend.enabled
        );
        s.sharp_scale = true;
    } else {
        s.snapshot_picture = c.index;
        s.combine = TextureCombine::Decal;
        s.tcc = false;
        s.sharp_scale = true;

        // Over the whole target at its own size, a snapshot goes back pixel for pixel.
        if (c.wide && c.whole) {
            s.linear_mag = false;
            s.linear_min = false;
        }
    }

    native_rect(c, s, 1.0f);
}

void GifInterpreter::push_snapshot(std::uint32_t id) {
    DirectDraw d;

    d.state.target = m_recorded_target;
    d.first = static_cast<std::uint32_t>(m_vertices.size());
    d.snapshot = id;
    m_draws.push_back(d);
}

void GifInterpreter::push_screen_effect(const FrameCommand& c) {
    const FrameRecording& r = *m_recording;

    // A validated view-owned post pass has already run on that view's framebuffer.
    if (c.view_effect_prepared) {
        return;
    }

    // An effect index past the recording is skipped.
    if (c.index >= r.screen_effects.size()) {
        return;
    }

    DirectDraw d;

    d.state.target = m_recorded_target;
    d.first = static_cast<std::uint32_t>(m_vertices.size());
    d.screen = r.screen_effects[c.index];
    m_draws.push_back(d);
}

void GifInterpreter::begin_recorded_target(const FrameCommand& c) {
    m_recorded_target = c.index;
    m_recorded_centre = {static_cast<float>(c.width) * 0.5f, static_cast<float>(c.height) * 0.5f};
    m_recorded_scissor_set = false;
}

void GifInterpreter::set_recorded_scissor(const FrameCommand& c) {
    m_recorded_scissor_set = !c.whole;

    // A scissor that is not the whole target is scaled to the target.
    if (!c.whole) {
        const bool panel = m_recorded_target != 0;

        const float width = static_cast<float>(panel ? kOffscreenPixels : m_config.screen_width);
        const float height = static_cast<float>(panel ? kOffscreenPixels : m_config.screen_height);
        // Panels keep their own pixels, as native_rect and native_item do.
        const float sx = panel ? 1.0f : width / c.screen_width;
        const float sy = panel ? 1.0f : height / c.screen_height;

        m_recorded_scissor = native_clip(c.rect, sx, sy, width, height);
    }
}

// A rectangle of the recording (a fill, a clear, a picture) as two triangles in the target, with
// the state given; the target, scissor and "whole" placement are the recording's.
void GifInterpreter::native_rect(const FrameCommand& c, const DirectState& given, float depth) {
    DirectState s = given;

    s.target = m_recorded_target;
    const bool panel = s.target != 0;

    const float tw =
        panel ? static_cast<float>(kOffscreenPixels) : static_cast<float>(m_config.screen_width);
    const float th =
        panel ? static_cast<float>(kOffscreenPixels) : static_cast<float>(m_config.screen_height);
    s.scissor =
        m_recorded_scissor_set
            ? m_recorded_scissor
            : PixelRect{
                  0, static_cast<std::uint32_t>(tw) - 1, 0, static_cast<std::uint32_t>(th) - 1
              };
    // The whole target (a fade, a backdrop) on a target wider than the picture.
    s.whole = c.wide;

    // A new draw starts unless the last one has the same state and vertices to add to.
    if (m_draws.empty() || !(m_draws.back().state == s) || m_draws.back().vertexless()) {
        m_draws.push_back({s, static_cast<std::uint32_t>(m_vertices.size()), 0});
    }

    float xs[2] = {0.0f, tw};
    float ys[2] = {0.0f, th};

    // A rectangle that is not the whole target is scaled to it.
    if (!c.whole) {
        const float kx = (panel ? 1.0f : tw / c.screen_width);
        const float ky = (panel ? 1.0f : th / c.screen_height);

        xs[0] = c.rect[0] * kx;
        ys[0] = c.rect[1] * ky;
        xs[1] = c.rect[2] * kx;
        ys[1] = c.rect[3] * ky;
    }

    DirectVertex corners[4]{};

    // The four corners of the rectangle, in clip space.
    for (int i = 0; i < 4; ++i) {
        DirectVertex& v = corners[i];

        v.x = xs[i & 1] / tw * 2.0f - 1.0f;
        v.y = 1.0f - ys[i >> 1] / th * 2.0f;
        v.z = depth;
        v.s = static_cast<float>(i & 1);
        // A snapshot's texture and a view's picture have their first row at the bottom.
        v.t = s.snapshot_picture != 0 || s.view_picture != 0 ? 1.0f - static_cast<float>(i >> 1)
                                                             : static_cast<float>(i >> 1);
        v.q = 1.0f;
        std::memcpy(v.rgba, &c.rgba, 4);
        v.fog = 1.0f;
    }

    const DirectVertex order[6] =
        {corners[0], corners[1], corners[2], corners[1], corners[3], corners[2]};
    append_vertices(order);
}

void GifInterpreter::view_world(const FrameView& view) {
    // At most once a frame: a second World of the view must not cover what was drawn since.
    if (!view.valid() || m_view_pictures[view.view] == 0
        || ((m_views_drawn >> view.view) & 1u) != 0) {
        return;
    }

    m_views_drawn |= 1u << view.view;
    // The view's rectangle of the game's screen, across the target's width as the world is drawn
    // on a target wider than the picture, not cut by the game's last scissor.
    FrameCommand rect;

    rect.rect = view.rect;
    rect.whole = false;
    rect.wide = true;
    rect.screen_width = view.screen_width;
    rect.screen_height = view.screen_height;
    DirectState s;

    s.textured = true;
    s.combine = TextureCombine::Decal;
    s.linear_mag = true;
    s.linear_min = true;
    s.clamp_s = true;
    s.clamp_t = true;
    s.blend = Blend::of(BlendMode::Opaque);
    s.depth_write = false;
    s.view_picture = m_view_pictures[view.view];
    const bool scissor = std::exchange(m_recorded_scissor_set, false);

    native_rect(rect, s, 1.0f);
    m_recorded_scissor_set = scissor;
}

// A quad of the 2D layer from the game's data alone: its image's texture (or the image's distance

namespace {

// A UiItem's pixels on its target: the target's width and height, and the item's screen's scale
// onto them (1 on a panel, which keeps its own pixels).
struct ItemScale {
    float tw, th, kx, ky;
};

// Returns the scale of `item` onto a panel (`panel`) or onto the screen `config` describes.
ItemScale item_scale(const UiItem& item, bool panel, const DirectConfig& config) {
    const float sw = static_cast<float>(config.screen_width);
    const float sh = static_cast<float>(config.screen_height);
    // The item's pixels onto the frame's (or the panel's), as the packets' are.
    const float tw = panel ? static_cast<float>(kOffscreenPixels) : sw;
    const float th = panel ? static_cast<float>(kOffscreenPixels) : sh;
    const float kx = panel ? 1.0f : tw / std::max(item.screen_width, 1.0f);
    const float ky = panel ? 1.0f : th / std::max(item.screen_height, 1.0f);

    return {tw, th, kx, ky};
}

}  // namespace

void GifInterpreter::native_item(const UiItem& item, std::span<const UiImage> images) {
    const bool flat = (item.flags & kUiItemFlat) != 0;
    const UiImage* image = nullptr;

    // A textured item needs its image.
    if (!flat) {
        // An image index past the list, or an image not there, draws nothing.
        if (item.image >= images.size() || !images[item.image].image) {
            return;
        }

        image = &images[item.image];
    }

    const std::uint32_t target = item_target();
    DirectState s = item_state(item, image, target);
    DirectVertex corners[4]{};

    item_corners(item, image, target, corners);

    // An item of a HUD placement may go out to the side (place_items), and what it is cut to goes
    // with it: Up Your Arsenal's texts are cut to their own box, and left behind in the picture's
    // middle the box cut off the text that had moved out of it. So the item is cut here, where the
    // game put it, and its draw is not cut at the sides.
    const bool upright = corners[0].x == corners[2].x && corners[1].x == corners[3].x
                         && corners[0].x != corners[1].x;

    if (item.place != 0 && item.side != 0.0f && target == 0 && upright) {
        const std::uint32_t last = static_cast<std::uint32_t>(m_config.screen_width) - 1;
        const float scale = 2.0f / static_cast<float>(m_config.screen_width);

        // A box the whole screen wide cuts nothing.
        if (s.scissor.x0 > 0 || s.scissor.x1 < last) {
            // Nothing of the item is inside its box.
            if (!cut_sides(
                    corners,
                    static_cast<float>(s.scissor.x0) * scale - 1.0f,
                    static_cast<float>(s.scissor.x1 + 1) * scale - 1.0f
                )) {
                return;
            }

            s.scissor.x0 = 0;
            s.scissor.x1 = last;
        }
    }

    // A new draw starts unless the last one has the same state and vertices to add to.
    if (m_draws.empty() || !(m_draws.back().state == s) || m_draws.back().vertexless()) {
        m_draws.push_back({s, static_cast<std::uint32_t>(m_vertices.size()), 0});
    }

    append_item(item, corners, target);
}

std::uint32_t GifInterpreter::item_target() const {
    // An item has no PRIM of its own: it goes where context 1 draws, not where the last packet's
    // PRIM pointed (Up Your Arsenal's frame copy ends in context 2, on its 256 x 256 copy).
    const gs::Frame& frame = m_context[0].frame;

    // Outside a recorded panel, context 1's FRAME names the target when it is off-screen.
    if (m_recorded_target != 0) {
        return m_recorded_target;
    }

    return is_offscreen(frame) ? frame.fbp * 32 : 0;
}

DirectState GifInterpreter::item_state(
    const UiItem& item, const UiImage* image, std::uint32_t target
) {
    const bool flat = (item.flags & kUiItemFlat) != 0;
    const bool glyph = (item.flags & kUiItemGlyph) != 0;
    DirectState s;

    s.target = target;
    s.whole = m_whole;
    s.picture = m_picture;
    s.unclipped = m_unclipped;
    s.blend = Blend::of(BlendMode::Mix);
    s.depth_write = false;
    s.textured = !flat;

    // A textured item samples its image, coloured by its corners.
    if (image != nullptr) {
        s.texture = m_textures.ui_image(image->hash, *image->image, image->indexed.get());

        // An interface texture run (interface_run.h) files an image drawn as text as the font,
        // named as the run noted it (texture_pack::image_hash), once an image.
        if (glyph && interface_run::recording() && m_marked_fonts.insert(image->hash).second) {
            interface_run::mark_font(texture_pack::image_hash(*image->image));
        }

        s.tcc = true;
        s.combine = TextureCombine::Modulate;
        s.linear_mag = (item.flags & kUiItemNearest) == 0;
        s.linear_min = s.linear_mag;
        // A repeating image the item does not repeat is clamped, as a packet's primitive is
        // (note_texel_span): drawn bigger than the console's picture, the pixels along its
        // edges would blend in the image's other side.
        const float iw = static_cast<float>(std::max(image->image->width, 1));
        const float ih = static_cast<float>(std::max(image->image->height, 1));

        const auto [u_lo, u_hi] = std::minmax({item.u[0], item.u[1], item.u[2], item.u[3]});
        const auto [v_lo, v_hi] = std::minmax({item.v[0], item.v[1], item.v[2], item.v[3]});
        const bool repeat = (item.flags & kUiItemRepeat) != 0;

        s.clamp_s = !repeat || (u_lo >= 0.0f && u_hi <= iw);
        s.clamp_t = !repeat || (v_lo >= 0.0f && v_hi <= ih);

        // A glyph is drawn from its distance field, smoothed.
        if (glyph) {
            s.field = m_textures.distance_field(s.texture);
            s.distance_field = s.field != s.texture;
            s.linear_mag = true;
            s.linear_min = true;
        }
    }

    s.scissor = item_scissor(item, target);

    return s;
}

PixelRect GifInterpreter::item_scissor(const UiItem& item, std::uint32_t target) const {
    const auto [tw, th, kx, ky] = item_scale(item, target != 0, m_config);

    // An item with its own clip has it as its scissor; else the recorder's, else the whole target.
    if ((item.flags & kUiItemClip) == 0) {
        return m_recorded_scissor_set ? m_recorded_scissor
                                      : PixelRect{
                                            0,
                                            static_cast<std::uint32_t>(tw) - 1,
                                            0,
                                            static_cast<std::uint32_t>(th) - 1
                                        };
    }

    const PixelRect clip = native_clip(item.clip, kx, ky, tw, th);

    // An item's local clip narrows the active recorder scissor rather than replacing it.
    if (m_recorded_scissor_set) {
        return {
            std::max(clip.x0, m_recorded_scissor.x0),
            std::min(clip.x1, m_recorded_scissor.x1),
            std::max(clip.y0, m_recorded_scissor.y0),
            std::min(clip.y1, m_recorded_scissor.y1)
        };
    }

    return clip;
}

void GifInterpreter::append_item(
    const UiItem& item, const DirectVertex (&corners)[4], std::uint32_t target
) {
    // A new place ends the last one: its items are moved before the new one starts.
    if (item.place != m_place) {
        place_items();
        m_place = item.place;
        m_place_move = item.side * 2.0f / std::max(item.screen_width, 1.0f);
    }

    // On screen, each item of a place is noted for place_items().
    if (m_place != 0 && target == 0) {
        m_place_first.push_back(static_cast<std::uint32_t>(m_vertices.size()));
    }

    // An unshaded item is two triangles each of one colour; a shaded one blends its corners.
    if ((item.flags & kUiItemShaded) == 0) {
        // Unshaded, each triangle takes the colour of its last corner (2, then 3), as the game's
        // quads are drawn.
        DirectVertex first[3] = {corners[0], corners[1], corners[2]};
        DirectVertex second[3] = {corners[1], corners[3], corners[2]};

        // The first triangle takes corner 2's colour.
        for (DirectVertex& v : first) {
            std::memcpy(v.rgba, corners[2].rgba, 4);
        }

        // The second takes corner 3's.
        for (DirectVertex& v : second) {
            std::memcpy(v.rgba, corners[3].rgba, 4);
        }

        append_vertices(first);
        append_vertices(second);
    } else {
        const DirectVertex order[6] =
            {corners[0], corners[1], corners[2], corners[1], corners[3], corners[2]};
        append_vertices(order);
    }
}

void GifInterpreter::item_corners(
    const UiItem& item, const UiImage* image, std::uint32_t target, DirectVertex (&corners)[4]
) const {
    const bool flat = (item.flags & kUiItemFlat) != 0;
    const bool glyph = (item.flags & kUiItemGlyph) != 0;

    const auto [tw, th, kx, ky] = item_scale(item, target != 0, m_config);
    const float iw = image != nullptr ? static_cast<float>(std::max(image->image->width, 1)) : 1.0f;

    const float ih =
        image != nullptr ? static_cast<float>(std::max(image->image->height, 1)) : 1.0f;
    // A glyph's top and bottom sit half a texel inside its cell (native_quad): its distance field
    // reaches across the cell's edge into the row above and below.
    const float top = *std::min_element(item.v, item.v + 4);
    const float bottom = *std::max_element(item.v, item.v + 4);
    const float inset = glyph && bottom - top > 1.0f ? 0.5f : 0.0f;

    // A flat item over the screen's last column or line goes on to its edge, as a plain fill from
    // the packets does (sprite()): the game's covers run from -0.5 to 511.5 and -0.5 to 447.5 (the
    // pause menu's darkening over the world), and drawn there they left the right and bottom half
    // pixel uncovered, a line of the undarkened world along the window's right and bottom. The
    // chip fills a pixel from ceil(x0) to ceil(x1) - 1, so such an edge covers the last one. Edges
    // inside the screen, and those wholly past it, stay where they are.
    const auto to_edge = [&](float v, float most) {
        return flat && target == 0 && most >= 1.0f && std::ceil(v) == most ? most : v;
    };

    // The four corners of the item, in clip space.
    for (int i = 0; i < 4; ++i) {
        DirectVertex& v = corners[i];

        v.x = to_edge(item.x[i], item.screen_width) * kx / tw * 2.0f - 1.0f;
        v.y = 1.0f - to_edge(item.y[i], item.screen_height) * ky / th * 2.0f;
        v.z = 1.0f;
        v.s = item.u[i] / iw;
        v.t = std::clamp(item.v[i], top + inset, bottom - inset) / ih;
        v.q = 1.0f;
        std::memcpy(v.rgba, &item.rgba[i], 4);
        v.fog = 1.0f;
    }
}

// The HUD's placement (openrac_ui_place_begin): the items of one placement that overlap are one
// element, and an element whose middle is past the picture's middle third goes out to its side by
// the placement's width, as hud_side moves what lies between two kHudSideMarker markers. Each item
// is two triangles (six vertices) from its first.
void GifInterpreter::place_items() {
    // No place, no items or no move leaves the items where they are.
    if (m_place == 0 || m_place_first.empty() || m_place_move == 0.0f) {
        m_place_first.clear();
        m_place = 0;
        return;
    }

    std::vector<HudPart> items = placed_items(m_place_first, m_vertices);

    join_overlapping(items);
    const std::vector<std::pair<float, float>> extent = part_extents(items);

    // Move each item by its element's place.
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& e = extent[static_cast<std::size_t>(part_root(items, static_cast<int>(i)))];
        const float mid = (e.first + e.second) / 2.0f;

        // An element whose middle is in the middle third stays.
        if (std::abs(mid) < kHudMiddle) {
            continue;
        }

        const std::uint32_t first = m_place_first[i];

        // The item's vertices move whole to its side.
        for (std::uint32_t k = first; k < first + 6 && k < m_vertices.size(); ++k) {
            m_vertices[k].x += mid < 0.0f ? -m_place_move : m_place_move;
        }
    }

    m_place_first.clear();
    m_place = 0;
}

namespace {

// OPENRAC_UI_RESIDUAL: each kind of 2D primitive still drawn from the game's packets (not a native
// quad), once: what is left to move off the GS packets.
void log_residual(const gs::Prim& prim, const gs::Tex0& tex0, bool native) {
    // Only with OPENRAC_UI_RESIDUAL set, and only for what the packets draw.
    if (native || !env::flag(env::Var::UiResidual)) {
        return;
    }

    static std::vector<std::uint64_t> seen;

    const std::uint64_t key = static_cast<std::uint64_t>(prim.kind)
                              | (static_cast<std::uint64_t>(prim.tme) << 4)
                              | (static_cast<std::uint64_t>(prim.tme ? tex0.tbp0 : 0) << 8);

    // Each kind is logged once.
    if (std::find(seen.begin(), seen.end(), key) != seen.end()) {
        return;
    }

    seen.push_back(key);
    log::info(
        "ui residual: prim {} textured {} tbp {:#x} psm {:#x}",
        static_cast<int>(prim.kind),
        prim.tme ? 1 : 0,
        prim.tme ? tex0.tbp0 : 0u,
        prim.tme ? tex0.psm : 0u
    );
}

}  // namespace

// OPENRAC_UI_RESIDUAL: where each residual draw lands (its vertex in 12.4, colour and the draws so
// far), once per distinct place, so a residual kind can be tied to the routine of the game that
// sent it.
void GifInterpreter::log_residual_vertex() const {
    const gs::Prim& prim = attributes();
    const gs::Tex0& tex0 = context().tex0;
    const gs::Alpha& alpha = context().alpha;
    const std::uint32_t x = m_current.x;
    const std::uint32_t y = m_current.y;
    const std::uint8_t* rgba = m_current.rgba;
    const bool native = m_in_native;

    // Only with OPENRAC_UI_RESIDUAL set, and only for what the packets draw.
    if (native || !env::flag(env::Var::UiResidual)) {
        return;
    }

    static std::vector<std::uint64_t> seen;
    static unsigned count = 0;

    ++count;
    const std::uint64_t key = static_cast<std::uint64_t>(prim.kind)
                              | (static_cast<std::uint64_t>(prim.tme) << 4)
                              | (static_cast<std::uint64_t>(prim.tme ? tex0.tbp0 : 0) << 8)
                              | (static_cast<std::uint64_t>(x & 0xFFFF) << 24)
                              | (static_cast<std::uint64_t>(y & 0xFFFF) << 40);

    // At most 400 vertices are logged, each once.
    if (seen.size() >= 400 || std::find(seen.begin(), seen.end(), key) != seen.end()) {
        return;
    }

    seen.push_back(key);
    log::info(
        "ui residual at: draw #{} prim {} tbp {:#x} xy ({:.1f},{:.1f}) rgba "
        "{:02x}{:02x}{:02x}{:02x} tex {}x{} psm {:#x} tbw {} abe {} alpha {}{}{}{} fix {:#x}",
        count,
        static_cast<int>(prim.kind),
        prim.tme ? tex0.tbp0 : 0u,
        x / 16.0,
        y / 16.0,
        rgba[0],
        rgba[1],
        rgba[2],
        rgba[3],
        prim.tme ? tex0.width() : 0,
        prim.tme ? tex0.height() : 0,
        prim.tme ? tex0.psm : 0u,
        prim.tme ? tex0.tbw : 0u,
        prim.abe,
        alpha.a,
        alpha.b,
        alpha.c,
        alpha.d,
        alpha.fix
    );
}

void GifInterpreter::kick(bool draw) {
    // A drawing kick logs what the packets still draw, when asked.
    if (draw) {
        log_residual(attributes(), context().tex0, m_in_native);
        log_residual_vertex();
    }

    m_queue[m_queued++] = m_current;
    log_primitive();

    // Each primitive kind draws once it has its vertices, and keeps the ones its next primitive
    // shares.
    switch (m_prim.kind) {
        case gs::PrimKind::Point:
        case gs::PrimKind::Line:
        case gs::PrimKind::LineStrip:
        case gs::PrimKind::Sprite:
            kick_line_kind(draw);
            break;
        case gs::PrimKind::Triangle:
        case gs::PrimKind::TriangleStrip:
        case gs::PrimKind::TriangleFan:
            kick_triangle_kind(draw);
            break;
        case gs::PrimKind::Invalid:
            m_queued = 0;
            break;
    }
}

void GifInterpreter::log_primitive() const {
    // With draw dumping on, every primitive but sprites is logged.
    if (g_dump_draws && m_prim.kind != gs::PrimKind::Sprite) {
        const gs::Alpha& al = context().alpha;

        log::info(
            "prim {} ({},{}) uv ({},{}) stq ({},{},{}) fst {} rgba {:02x}{:02x}{:02x}{:02x} tme {} "
            "psm {:#x} cbp {:#x} tbw {} tbp {:#x} tw {} th {} abe {} alpha {}{}{}{} fix {:#x} fbp "
            "{:#x} fbmsk {:#x} test {}",
            static_cast<int>(m_prim.kind),
            m_current.x / 16.0,
            m_current.y / 16.0,
            m_current.u / 16.0,
            m_current.v / 16.0,
            m_current.s,
            m_current.t,
            m_current.q,
            attributes().fst,
            m_current.rgba[0],
            m_current.rgba[1],
            m_current.rgba[2],
            m_current.rgba[3],
            attributes().tme,
            context().tex0.psm,
            context().tex0.cbp,
            context().tex0.tbw,
            context().tex0.tbp0,
            context().tex0.width(),
            context().tex0.height(),
            attributes().abe,
            al.a,
            al.b,
            al.c,
            al.d,
            al.fix,
            context().frame.fbp,
            context().frame.fbmsk,
            test_text(context().test)
        );
    }
}

void GifInterpreter::kick_line_kind(bool draw) {
    // Points, lines, line strips and sprites, each by its vertices.
    switch (m_prim.kind) {
        case gs::PrimKind::Point:
            // A point needs one vertex.
            if (draw) {
                emit_point(m_queue[0]);
            }

            m_queued = 0;
            break;
        case gs::PrimKind::Line:
            // A line needs two.
            if (m_queued == 2) {
                // A kick that does not draw only queues the vertex.
                if (draw) {
                    emit_line(m_queue[0], m_queue[1]);
                }

                m_queued = 0;
            }

            break;
        case gs::PrimKind::LineStrip:
            // A line strip needs two; the last carries on.
            if (m_queued == 2) {
                // A kick that does not draw only queues the vertex.
                if (draw) {
                    emit_line(m_queue[0], m_queue[1]);
                }

                m_queue[0] = m_queue[1];
                m_queued = 1;
            }

            break;
        case gs::PrimKind::Sprite:
            // A sprite needs two corners.
            if (m_queued == 2) {
                // A kick that does not draw only queues the vertex.
                if (draw) {
                    emit_sprite(m_queue[0], m_queue[1]);
                }

                m_queued = 0;
            }

            break;
        case gs::PrimKind::Triangle:
        case gs::PrimKind::TriangleStrip:
        case gs::PrimKind::TriangleFan:
        case gs::PrimKind::Invalid:
            break;  // the triangles' kinds (kick_triangle_kind) and the invalid one
    }
}

void GifInterpreter::kick_triangle_kind(bool draw) {
    // Triangles, strips and fans, each by its vertices.
    switch (m_prim.kind) {
        case gs::PrimKind::Triangle:
            // A triangle needs three.
            if (m_queued == 3) {
                // A kick that does not draw only queues the vertex.
                if (draw) {
                    emit_triangle(m_queue[0], m_queue[1], m_queue[2], m_queue[2]);
                }

                m_queued = 0;
            }

            break;
        case gs::PrimKind::TriangleStrip:
            // A strip needs three; the last two carry on.
            if (m_queued == 3) {
                // A kick that does not draw only queues the vertex.
                if (draw) {
                    draw_strip_triangle();
                }

                m_queue[0] = m_queue[1];
                m_queue[1] = m_queue[2];
                m_queued = 2;
            }

            break;
        case gs::PrimKind::TriangleFan:
            // A fan needs three; the first and the last carry on.
            if (m_queued == 3) {
                // A kick that does not draw only queues the vertex.
                if (draw) {
                    emit_triangle(m_queue[0], m_queue[1], m_queue[2], m_queue[2]);
                }

                m_queue[1] = m_queue[2];
                m_queued = 2;
            }

            break;
        case gs::PrimKind::Point:
        case gs::PrimKind::Line:
        case gs::PrimKind::LineStrip:
        case gs::PrimKind::Sprite:
        case gs::PrimKind::Invalid:
            break;  // the other kinds (kick_line_kind) and the invalid one
    }
}

void GifInterpreter::draw_strip_triangle() {
    // The strip's first triangle notes where it starts.
    if (m_strip_triangles == 0) {
        m_strip_first = m_queue[0];
        m_strip_begin = m_vertices.size();
    }

    emit_triangle(m_queue[0], m_queue[1], m_queue[2], m_queue[2]);

    // With its second triangle, the strip may be a rectangle.
    if (++m_strip_triangles == 2) {
        note_strip_rect(m_queue[2]);
    }
}

std::uint32_t GifInterpreter::sampled_target(std::uint32_t tbp) const {
    // A block drawn into off-screen is that target.
    if (std::find(m_offscreen.begin(), m_offscreen.end(), tbp) != m_offscreen.end()) {
        return tbp;
    }

    // A texture at the GS block a recorded panel was drawn through is that panel.
    for (const auto& [block, id] : m_panel_alias) {
        // The first alias of the block wins.
        if (block == tbp) {
            return id;
        }
    }

    return 0;
}

bool GifInterpreter::is_offscreen(const gs::Frame& f) const {
    const std::uint32_t block = f.fbp * 32;

    return static_cast<int>(f.fbw) * 64 < m_config.screen_width
           || (block != m_config.display_block && block != g_draw_buffer_block);
}

std::uint32_t GifInterpreter::offscreen_target() const {
    // Everything drawn while a recorded panel is open goes into it, the game's own packets and the
    // 2D-quad and moby-marker streams included (FRAME_RECORDER.md, section 3.3).
    if (m_recorded_target != 0) {
        return m_recorded_target;
    }

    const gs::Frame& f = context().frame;

    return is_offscreen(f) ? f.fbp * 32 : 0;
}

void GifInterpreter::overwritten(
    std::uint32_t dbp, std::uint32_t dbw, std::uint8_t psm, std::uint32_t y, std::uint32_t height
) {
    // The blocks a rectangle's rows lie in: whole pages (8 KiB, 32 blocks) from the page row of its
    // first line to that of its last, the buffer `dbw` 64-pixel units wide. A page holds the same
    // bytes in every format (64 x 32 pixels of 32 bits, 64 x 64 of 16, 128 x 64 of 8, 128 x 128 of
    // 4), so a row of pages is the buffer's width times as many lines of bytes as one line holds.
    const std::uint32_t bits = static_cast<std::uint32_t>(std::max(gs::bits_per_pixel(psm), 4));

    const std::uint64_t line =
        static_cast<std::uint64_t>(std::max<std::uint32_t>(dbw, 1)) * 64 * bits / 8;
    constexpr std::uint64_t kPage = 8192;
    const std::uint64_t first = y * line / kPage * 32;

    const std::uint64_t last =
        ((static_cast<std::uint64_t>(y) + std::max<std::uint32_t>(height, 1)) * line + kPage - 1)
        / kPage * 32;
    const auto covered = [&](std::uint32_t block) {
        return block == dbp || (block >= dbp + first && block < dbp + last);
    };
    std::erase_if(m_frame_copies, [&](const FrameCopy& f) { return covered(f.dbp); });
    const std::size_t targets = m_offscreen.size();

    std::erase_if(m_offscreen, covered);
    std::erase_if(m_panel_alias, [&](const auto& a) { return covered(a.first); });
    // A target the transfer only reuses part of keeps what was drawn there for the world's quads
    // that sampled it before (take_drawn_blocks); one a texture starts at is that texture now.
    std::erase(m_drawn, dbp);
    static log::Capped told(100);

    // Logged at most 100 times, and only with verbose logging.
    if (m_offscreen.size() != targets && log::verbose_on() && told()) {
        log::verbose(
            "2D: a transfer to block {:#x} took {} off-screen target(s) back as texture memory",
            dbp,
            targets - m_offscreen.size()
        );
    }
}

void GifInterpreter::clut_load(const gs::Tex0& t) {
    // CLD: 1 loads; 2 and 3 load and keep CBP in CBP0 or CBP1; 4 and 5 load only when CBP is not
    // the one kept there, then keep it.
    bool load = false;

    // CLD decides whether the CLUT loads and where CBP is kept (documented).
    switch (t.cld) {
        case 1:
            load = true;
            break;
        case 2:
        case 3:
            load = true;
            (t.cld == 2 ? m_cbp0 : m_cbp1) = t.cbp;
            break;
        case 4:
        case 5: {
            std::uint32_t& kept = t.cld == 4 ? m_cbp0 : m_cbp1;
            load = kept != t.cbp;
            kept = t.cbp;
            break;
        }
        default:
            break;
    }

    // The copy a load would keep (TexturePool::load_clut) is not taken: the 2D layer's CLUTs are
    // read from memory at draw time. Kept at the TEX0 write, a CLUT the game sends after it in the
    // same frame would be missed and the copy would hold a stale one (the pause pages' box frames
    // would draw as noise and the Gadgetron vendor's beam as black after its menu).
    (void)load;
}

void GifInterpreter::note_texture_kind(std::uint32_t tbp, std::uint8_t psm, TextureKind kind) {
    // In the detailed log (OPENRAC_LOG=verbose), when a block's texture changes what it is drawn
    // as, a few hundred times a run at most: enough to see which of the 2D layer's textures went,
    // and as what. A texture drawn as itself the first time is what is expected, and not logged.
    const auto [at, added] = m_texture_kind.try_emplace(tbp, kind);

    // A first texture drawn as itself, or a kind that did not change, is not logged.
    if (added ? kind == TextureKind::Texture : at->second == kind) {
        return;
    }

    const auto name = [](TextureKind k) {
        // Each kind's name in the log.
        switch (k) {
            case TextureKind::Texture:
                return "its texture";
            case TextureKind::Missing:
                return "nothing (no texture there)";
            case TextureKind::Offscreen:
                return "an off-screen target";
            case TextureKind::Frame:
                return "the frame";
        }

        return "?";
    };
    static log::Capped told(400);

    // Logged at most 400 times, and only with verbose logging.
    if (log::verbose_on() && told()) {
        log::verbose(
            "2D: the texture at block {:#x} (psm {:#x}) draws as {}{}{}",
            tbp,
            psm,
            name(kind),
            added ? "" : ", was ",
            added ? "" : name(at->second)
        );
    }

    at->second = kind;
}

bool GifInterpreter::frame_source(std::uint32_t tbp, int& x, int& y, int& lines) const {
    // A picture put in a frame buffer outside the list (a movie's frame where the console's
    // decoder leaves it, frontend::upload_picture) is what that memory holds: the list's sprites
    // draw it as a texture.
    if (m_textures.picture_at(tbp)) {
        return false;
    }

    // A copy out of the frame places the texture where it was copied from.
    for (const FrameCopy& f : m_frame_copies) {
        // The copy made to this block.
        if (f.dbp == tbp) {
            x = f.x;
            y = f.y;
            lines = f.lines;
            return true;
        }
    }

    // Then a block inside a frame buffer, on a page row start, is that row of the frame.
    for (const FrameBuffer& f : m_frame_buffers) {
        // Only the buffers the frame is in now (a mode change moves the draw buffer: where it was
        // is texture memory again), and only the lines the frame fills: the game keeps textures in
        // the pages under a 448-line draw buffer, and those would draw as the frame.
        if (f.block != m_config.display_block && f.block != g_draw_buffer_block) {
            continue;
        }

        const std::uint32_t rows = f.block == g_draw_buffer_block
                                       ? static_cast<std::uint32_t>(g_draw_buffer_lines) / 32
                                       : 16;
        // A frame buffer is rows of pages (64 x 32 pixels, 32 blocks each), `width` pages a row:
        // a texture that starts on one of its page rows is the frame from that row down.
        const std::uint32_t row = std::max<std::uint32_t>(f.width, 1) * 32;

        // A block on the start of a page row inside the lines the frame fills.
        if (tbp >= f.block && tbp < f.block + row * rows && (tbp - f.block) % row == 0) {
            x = 0;
            y = static_cast<int>((tbp - f.block) / row * 32);
            // The display buffer holds the frame stretched over its own lines: Up Your Arsenal's
            // view through a boss's eyes reads lines 8 to 500 of PAL's 512.
            lines =
                f.block == m_config.display_block ? display_buffer_lines() : m_config.screen_height;
            return true;
        }
    }

    return false;
}

void GifInterpreter::screen_position(const GsVertex& v, float& x, float& y) const {
    // Each buffer the games draw into is centred on the chip's coordinate 2048 (its XYOFFSET is
    // 2048 minus half its size), and each fills the whole picture: on PAL the 448-line draw buffer
    // is stretched into the 512-line display buffer, where the text and menus are drawn after the
    // copy, and the TV shows all 512 lines at 4:3. So a buffer's own pixels map onto the picture by
    // its own size, taken from its offset.
    const Context& c = context();
    const float ofx = static_cast<float>(c.xyoffset.ofx) / 16.0f;
    const float ofy = static_cast<float>(c.xyoffset.ofy) / 16.0f;

    // Off-screen, the target's pixels are its own.
    if (offscreen_target() != 0) {
        // An off-screen target keeps its own pixels (convert maps them onto its square).
        x = static_cast<float>(v.x) / 16.0f - ofx;
        y = static_cast<float>(v.y) / 16.0f - ofy;
        return;
    }

    const float width = 2.0f * (2048.0f - ofx);
    const float height = 2.0f * (2048.0f - ofy);
    const float sw = static_cast<float>(m_config.screen_width);
    const float sh = static_cast<float>(m_config.screen_height);

    x = static_cast<float>(v.x) / 16.0f - ofx;
    y = static_cast<float>(v.y) / 16.0f - ofy;

    // A buffer 64 to 1024 pixels wide is scaled to the screen; other offsets are left as they are.
    if (width >= 64.0f && width <= 1024.0f) {
        x *= sw / width;
    }

    // The same for a buffer 64 to 1024 lines tall.
    if (height >= 64.0f && height <= 1024.0f) {
        y *= sh / height;
    }
}

DirectVertex GifInterpreter::convert(const GsVertex& v) const {
    const Context& c = context();
    DirectVertex out{};
    float px = 0.0f;
    float py = 0.0f;

    screen_position(v, px, py);
    // The chip samples a pixel at its integer coordinates, GL at the pixel's centre: the shader
    // moves every vertex a quarter of a pixel of the target on (pixel_offset), so that at the
    // console's size a rectangle from 0 to 511.5 covers pixels 0 to 511 as it does on the console,
    // and no pixel's centre lies on an edge. Half a pixel of the game's picture instead put the 2D
    // layer up to 2.5 pixels off the world at 2560 across (a line of the world showed at the top
    // and left of the vendor's monitors); half a pixel of the target put the first row of an
    // off-screen panel on its clear's edge, and it was never cleared.
    const bool offscreen = offscreen_target() != 0;

    const float target_w = offscreen ? static_cast<float>(kOffscreenPixels)
                                     : static_cast<float>(m_config.screen_width);
    const float target_h = offscreen ? static_cast<float>(kOffscreenPixels)
                                     : static_cast<float>(m_config.screen_height);
    out.x = px / target_w * 2.0f - 1.0f;
    out.y = 1.0f - py / target_h * 2.0f;
    // The chip's depth, bigger nearer, straight into GL's [0, 1] window
    // depth: with the buffer cleared to 0 and GEQUAL, as on the console.
    out.z = depth_clip(static_cast<double>(v.z), c.zbuf.max_z());
    texel_coordinates(v, offscreen, out);

    std::memcpy(out.rgba, v.rgba, 4);
    out.fog = static_cast<float>(v.fog) / 255.0f;

    return out;
}

void GifInterpreter::texel_coordinates(const GsVertex& v, bool offscreen, DirectVertex& out) const {
    const Context& c = context();
    int frame_x = 0;
    int frame_y = 0;
    int frame_lines = 0;

    // A texel of an off-screen target maps onto the target's square.
    if (attributes().tme && sampled_target(c.tex0.tbp0) != 0) {
        // A texel of an off-screen target: its pixel, over the target's square (first row on top,
        // as it was drawn).
        const auto [u, w] = texel_position(v);

        out.s = u / static_cast<float>(kOffscreenPixels);
        out.t = 1.0f - w / static_cast<float>(kOffscreenPixels);
        out.q = 1.0f;
    } else if (attributes().tme && is_colour_format(c.tex0.psm)
               && frame_source(c.tex0.tbp0, frame_x, frame_y, frame_lines)) {
        // A texel of the frame: its pixel, over the frame's size; the copy of the render target
        // the draw samples has its first row at the bottom, as GL keeps it.
        const auto [u, w] = texel_position(v);

        out.s = (u + static_cast<float>(frame_x)) / static_cast<float>(m_config.screen_width);

        // Copied into an off-screen target, the frame is the game's picture: on a target wider
        // than it, the middle part the world draws the game's view in. Going Commando's frame copy
        // (the frame shrunk to 256 x 256 at block 0x3340, which the Aranos Prison energy fields
        // refract while they appear, sampling it where their quads lie in the game's picture) took
        // the whole wide target, so the fields showed the scene shifted out from the middle: dark
        // pillars where the floor was, black discs.
        if (offscreen && m_picture_scale_x > 0.0f && m_picture_scale_x < 1.0f) {
            out.s = 0.5f + (out.s - 0.5f) * m_picture_scale_x;
        }

        out.t = 1.0f - (w + static_cast<float>(frame_y)) / static_cast<float>(frame_lines);
        out.q = 1.0f;
    } else if (attributes().fst) {
        // Texel coordinates in 12.4 fixed point, over the texture's size.
        out.s = static_cast<float>(v.u) / 16.0f / static_cast<float>(c.tex0.width());
        out.t = static_cast<float>(v.v) / 16.0f / static_cast<float>(c.tex0.height());
        out.q = 1.0f;
    } else {
        out.s = v.s;
        out.t = v.t;
        out.q = v.q;
    }
}

std::array<float, 2> GifInterpreter::texel_position(const GsVertex& v) const {
    const Context& c = context();

    // Texel coordinates in 12.4 fixed point (FST), else S and T over Q across the texture.
    if (attributes().fst) {
        return {static_cast<float>(v.u) / 16.0f, static_cast<float>(v.v) / 16.0f};
    }

    return {
        v.s / v.q * static_cast<float>(c.tex0.width()),
        v.t / v.q * static_cast<float>(c.tex0.height())
    };
}

void GifInterpreter::ensure_draw() {
    // The state is worked out again only after a register that changes it.
    if (m_state_dirty) {
        m_state = draw_state();
        m_state_dirty = false;
    }

    // An off-screen target is one once something is drawn into it, not when FRAME merely names it:
    // the game sets FRAME to blocks it then uploads textures to (its register sets name a panel's
    // target whether or not that panel is drawn), and a block taken for a target would make every
    // texture the game put there later draw as that target, blank.
    if (m_state.target != 0
        && std::find(m_drawn.begin(), m_drawn.end(), m_state.target) == m_drawn.end()) {
        m_drawn.push_back(m_state.target);
    }

    // A target is noted once among the off-screen ones, and logged.
    if (m_state.target != 0
        && std::find(m_offscreen.begin(), m_offscreen.end(), m_state.target) == m_offscreen.end()) {
        m_offscreen.push_back(m_state.target);
        static log::Capped told(100);

        // Logged at most 100 times, and only with verbose logging.
        if (log::verbose_on() && told()) {
            log::verbose(
                "2D: drawn off-screen into block {:#x} (FRAME width {})",
                m_state.target,
                context().frame.fbw
            );
        }
    }

    // A new draw starts unless the last one has the same state and vertices to add to.
    if (m_draws.empty() || !(m_draws.back().state == m_state) || m_draws.back().vertexless()) {
        m_draws.push_back({m_state, static_cast<std::uint32_t>(m_vertices.size()), 0});
    }
}

DirectState GifInterpreter::draw_state() {
    const gs::Prim& p = attributes();
    const Context& c = context();
    DirectState s;

    s.textured = p.tme;
    s.whole = m_whole;
    s.picture = m_picture;
    s.unclipped = m_unclipped;
    int frame_x = 0;
    int frame_y = 0;
    int frame_lines = 0;

    s.target = offscreen_target();
    s.source = s.textured ? sampled_target(c.tex0.tbp0) : 0;

    alias_recorded_panel();

    s.frame_source = s.source == 0 && s.textured && is_colour_format(c.tex0.psm)
                     && frame_source(c.tex0.tbp0, frame_x, frame_y, frame_lines);

    texture_sampling(s);

    // With ABE set, the context's ALPHA gives the blend.
    if (p.abe) {
        s.blend = blend_from_gs(c.alpha);
    }

    s.alpha_test = alpha_test_from_gs(c.test);
    s.depth = depth_test_from_gs(c.test);
    s.depth_write = !c.zbuf.zmsk;
    // FRAME.FBMSK: a channel whose bits are all masked is not written.
    s.colour_writes = static_cast<std::uint8_t>(
        ((c.frame.fbmsk & 0x000000FFu) != 0x000000FFu ? kWriteRed : 0)
        | ((c.frame.fbmsk & 0x0000FF00u) != 0x0000FF00u ? kWriteGreen : 0)
        | ((c.frame.fbmsk & 0x00FF0000u) != 0x00FF0000u ? kWriteBlue : 0)
        | ((c.frame.fbmsk & 0xFF000000u) != 0xFF000000u ? kWriteAlpha : 0)
    );
    unwritten_missing_texture(s);
    s.scissor = draw_scissor(s.target != 0);
    s.fog = p.fge;

    // Fogged draws take the FOGCOL colour.
    if (s.fog) {
        s.fog_colour = m_fog_colour;
    }

    return s;
}

void GifInterpreter::alias_recorded_panel() {
    const Context& c = context();

    // A recorded panel the game's packets name by a GS block (its FRAME) is sampled by that
    // block's TEXs from here on, in place of any block target drawn there before.
    if (m_recorded_target != 0 && is_offscreen(c.frame)) {
        const std::uint32_t block = c.frame.fbp * 32;

        const auto at =
            std::find_if(m_panel_alias.begin(), m_panel_alias.end(), [&](const auto& a) {
                return a.first == block;
            });

        // A new alias is added; an old one is pointed at this panel.
        if (at == m_panel_alias.end()) {
            m_panel_alias.emplace_back(block, m_recorded_target);
        } else {
            at->second = m_recorded_target;
        }

        std::erase(m_offscreen, block);
        std::erase(m_drawn, block);
    }
}

void GifInterpreter::texture_sampling(DirectState& s) {
    const gs::Prim& p = attributes();
    const Context& c = context();

    // A texture that is a target or part of the frame takes its sampling from TEX0 and TEX1.
    if (s.source != 0 || s.frame_source) {
        s.tcc = c.tex0.tcc;
        s.combine = static_cast<TextureCombine>(c.tex0.tfx);
        s.linear_mag = c.tex1.mmag;
        s.linear_min = c.tex1.mmin == 1 || c.tex1.mmin == 4 || c.tex1.mmin == 5;
        s.clamp_s = true;
        s.clamp_t = true;
    } else if (s.textured) {
        // Unblended draws can use RGB under zero alpha, so only active blending permits
        // filtering.
        const gs::Alpha* dump_blend = p.abe ? &c.alpha : nullptr;

        s.texture = m_textures.resolve(c.tex0, m_texa, dump_blend, c.clamp);

        // An interface texture run (interface_run.h) files a texture drawn as text as the font.
        if (m_glyph && interface_run::recording() && s.texture != m_textures.placeholder()) {
            interface_run::mark_font(m_textures.pack_hash(s.texture));
        }

        // A pack's picture is drawn as its maker made it: a field of a big one would also
        // take seconds of CPU (four times its size). Its soft edges are also its own: a field
        // made from their alpha would promote the picture's dark fringe at the edge to a hard
        // black outline over the letters.
        const bool replaced = s.texture != m_textures.placeholder()
                              && (m_textures.has_cropped_replacement(s.texture)
                                  || m_textures.has_pack_replacement(s.texture)
                                  || m_textures.has_pcsx2_replacement(s.texture));

        if (m_glyph && s.texture != m_textures.placeholder() && !replaced) {
            s.field = m_textures.distance_field(s.texture);
            s.distance_field = s.field != s.texture;
        }

        // A font a pack replaced, drawn larger than it is, gets a crisp edge: the text (2) and the
        // shadow behind it (1).
        s.sharpen_alpha = replaced ? (m_shadow ? 1 : (m_glyph ? 2 : 0)) : 0;
        s.texture_full_alpha = m_textures.alpha_scale(s.texture) == AlphaScale::Full;
        s.tcc = c.tex0.tcc;
        s.combine = static_cast<TextureCombine>(c.tex0.tfx);
        s.linear_mag = c.tex1.mmag;
        s.linear_min = c.tex1.mmin == 1 || c.tex1.mmin == 4 || c.tex1.mmin == 5;

        // A pack's picture is often several times the game's texels and drawn smaller: sampled
        // as the game sampled the original, a texel a screen pixel, its letters and their
        // shadow came out hard and jagged. Filtered, it is the picture its maker made.
        if (replaced) {
            s.linear_mag = true;
            s.linear_min = true;
        }

        // A distance field is always read smoothly.
        if (s.distance_field) {
            s.linear_mag = true;
            s.linear_min = true;
        }

        // Region clamp and repeat have no GL equivalent; clamp is the
        // closer of the two for the 2D path. A repeating texture the primitive does not
        // repeat is clamped too (note_texel_span).
        s.clamp_s = c.clamp.wms != gs::Wrap::Repeat || m_within_s;
        s.clamp_t = c.clamp.wmt != gs::Wrap::Repeat || m_within_t;
    }
}

void GifInterpreter::unwritten_missing_texture(DirectState& s) {
    const Context& c = context();

    // A texture nothing has been put at yet (the game draws before its upload arrives): the
    // chip would show whatever its memory held, so the draw writes nothing, rather than the
    // placeholder's magenta (OPENRAC_SHOW_MISSING shows it, for finding missing textures). A
    // draw of an off-screen target or of the frame has no texture of the pool (its handle is
    // the placeholder's 0) and is drawn.
    const bool show_missing = env::flag(env::Var::ShowMissing);

    // A missing texture writes nothing, unless OPENRAC_SHOW_MISSING asks to see it.
    if (s.textured && s.source == 0 && !s.frame_source && s.texture == m_textures.placeholder()
        && !show_missing) {
        s.colour_writes = 0;
        s.depth_write = false;
    }

    // What each textured draw's texture turned out to be is noted for the log.
    if (s.textured) {
        note_texture_kind(c.tex0.tbp0, c.tex0.psm, texture_kind(s));
    }
}

GifInterpreter::TextureKind GifInterpreter::texture_kind(const DirectState& s) const {
    // A target drawn off-screen.
    if (s.source != 0) {
        return TextureKind::Offscreen;
    }

    // Part of the frame.
    if (s.frame_source) {
        return TextureKind::Frame;
    }

    // The placeholder: nothing there yet; else a texture of the pool.
    return s.texture == m_textures.placeholder() ? TextureKind::Missing : TextureKind::Texture;
}

PixelRect GifInterpreter::draw_scissor(bool offscreen) const {
    const Context& c = context();

    // The scissor is in this buffer's own pixels: scaled onto the picture as its draws are
    // (screen_position), so it clips where they land. Multiplied before it is divided, so that
    // an edge the scale puts on a whole pixel lands there exactly in any rounding mode: the
    // NTSC games' 416-line draw buffer cut at 0-415 is 0-447 of the 448-line picture, where
    // 448 / 416 rounded toward zero (the EE's mode, which the renderer runs in), times 416,
    // came to 447.99997 and cut the picture's last line (Going Commando's cutscene bars
    // stopped a line short of the bottom).
    const float ofx = static_cast<float>(c.xyoffset.ofx) / 16.0f;
    const float ofy = static_cast<float>(c.xyoffset.ofy) / 16.0f;
    const float width = 2.0f * (2048.0f - ofx);
    const float height = 2.0f * (2048.0f - ofy);
    const float sw = static_cast<float>(m_config.screen_width);
    const float sh = static_cast<float>(m_config.screen_height);
    const bool fx = width >= 64.0f && width <= 1024.0f;
    const bool fy = height >= 64.0f && height <= 1024.0f;

    auto scale = [](std::uint32_t v, bool fits, float screen, float size, bool end) {
        const float edge = static_cast<float>(v) + (end ? 1.0f : 0.0f);
        const float r = (fits ? edge * screen / size : edge) - (end ? 1.0f : 0.0f);
        return static_cast<std::uint32_t>(r < 0.0f ? 0.0f : r);
    };

    // An off-screen target keeps its own pixels; the frame's buffers are scaled onto the picture.
    if (offscreen) {
        return PixelRect{c.scissor.x0, c.scissor.x1, c.scissor.y0, c.scissor.y1};
    }

    return PixelRect{
        scale(c.scissor.x0, fx, sw, width, false),
        scale(c.scissor.x1, fx, sw, width, true),
        scale(c.scissor.y0, fy, sh, height, false),
        scale(c.scissor.y1, fy, sh, height, true)
    };
}

bool GifInterpreter::covers_no_pixel(std::initializer_list<const GsVertex*> corners) const {
    // The chip fills a pixel when its sample point, the pixel's integer coordinates, lies in the
    // primitive: x0 <= x < x1 for a sprite, the left and top edges in and the right and bottom
    // out for a triangle (so inside its box the same way), and inside the scissor. The game puts
    // its 2D edges half a pixel before a pixel's sample (the -8 in its 12.4 positions), so a
    // sprite moved just past the screen's last column (the HUD's air meter slid away, from 511.5
    // on) covers no sample and the chip draws nothing; drawn bigger than the chip's picture, the
    // half pixel up to the screen's edge is a line of window pixels of its own, which GL would
    // fill: a line where the meter has gone.
    const Context& c = context();
    const std::int64_t ofx = c.xyoffset.ofx;
    const std::int64_t ofy = c.xyoffset.ofy;
    std::int64_t x_lo = INT64_MAX;
    std::int64_t x_hi = INT64_MIN;
    std::int64_t y_lo = INT64_MAX;
    std::int64_t y_hi = INT64_MIN;

    // The corners' box, relative to the offset.
    for (const GsVertex* v : corners) {
        const std::int64_t x = static_cast<std::int64_t>(v->x) - ofx;
        const std::int64_t y = static_cast<std::int64_t>(v->y) - ofy;

        x_lo = std::min(x_lo, x);
        x_hi = std::max(x_hi, x);
        y_lo = std::min(y_lo, y);
        y_hi = std::max(y_hi, y);
    }

    // The samples in [lo, hi) of 16ths of a pixel: from ceil(lo / 16) to ceil(hi / 16) - 1.
    std::int64_t sx0 = c.scissor.x0;
    std::int64_t sx1 = c.scissor.x1;
    // On a target wider than the picture with the HUD at its sides, a scissor of the screen's whole
    // width is the target's (DirectRenderer::apply): the columns past the picture's sides are seen.
    // Their screen is as much wider on each side as the HUD was moved out (the whole pixels of
    // frontend::hud_side): an element the game slides off its edge goes past that edge as it went
    // past the television's, and the part of a pixel the target has beyond it shows no more of it.
    const std::int64_t width = 2 * (2048 - ofx / 16);

    // On a wide target with the HUD at its sides, a whole-width scissor reaches past the picture.
    if (m_wide_2d && !m_picture && m_picture_scale_x > 0.0f && m_picture_scale_x < 1.0f
        && offscreen_target() == 0 && width >= 64 && width <= 1024 && sx0 <= 0
        && sx1 + 1 >= width) {
        const auto extra = static_cast<std::int64_t>(
            (1.0f / m_picture_scale_x - 1.0f) * 0.5f * static_cast<float>(width)
        );
        sx0 -= extra;
        sx1 += extra;
    }

    const std::int64_t first_x = std::max(ceil16(x_lo), sx0);
    const std::int64_t last_x = std::min(ceil16(x_hi) - 1, sx1);
    const std::int64_t first_y = std::max(ceil16(y_lo), static_cast<std::int64_t>(c.scissor.y0));
    const std::int64_t last_y = std::min(ceil16(y_hi) - 1, static_cast<std::int64_t>(c.scissor.y1));

    return first_x > last_x || first_y > last_y;
}

// A primitive drawn with a repeating texture whose texels all lie within one copy of it (a
// picture cut into quads that each show one whole texture: the multiplayer loading screen's frame
// is four 256 x 256 quarters meeting at the screen's middle) never repeats it on the console: at
// the console's size every pixel samples a texel's centre, from half a texel inside its first
// edge to half a texel inside its last. Drawn bigger, the pixels along an edge sample between the
// last texel and the first of the next copy, the texture's other side, and blend them: a line of
// the far edge's colour down each seam. Such a primitive is sampled clamped, which at the
// console's size is the same picture.
void GifInterpreter::note_texel_span(std::initializer_list<const GsVertex*> corners) {
    bool within_s = false;
    bool within_t = false;

    // Only a textured primitive can stay within one copy of its texture.
    if (attributes().tme) {
        const Context& c = context();
        const float w = static_cast<float>(c.tex0.width());
        const float h = static_cast<float>(c.tex0.height());
        float s_lo = INFINITY;
        float s_hi = -INFINITY;
        float t_lo = INFINITY;
        float t_hi = -INFINITY;

        // Find the range of S and T the corners cover, in texture widths.
        for (const GsVertex* v : corners) {
            float s = 0.0f;
            float t = 0.0f;

            // ST from UV in 16ths of a texel, or from STQ by Q.
            if (attributes().fst) {
                s = static_cast<float>(v->u) / 16.0f / w;
                t = static_cast<float>(v->v) / 16.0f / h;
            } else if (v->q != 0.0f) {
                s = v->s / v->q;
                t = v->t / v->q;
            } else {
                s_lo = t_lo = -1.0f;  // no texel known: left as the game set it
                break;
            }

            s_lo = std::min(s_lo, s);
            s_hi = std::max(s_hi, s);
            t_lo = std::min(t_lo, t);
            t_hi = std::max(t_hi, t);
        }

        within_s = s_lo >= 0.0f && s_hi <= 1.0f;
        within_t = t_lo >= 0.0f && t_hi <= 1.0f;
    }

    // A change matters only to a texture that repeats.
    if (within_s != m_within_s || within_t != m_within_t) {
        m_within_s = within_s;
        m_within_t = within_t;

        // Only a repeating texture changes how it is sampled.
        if (context().clamp.wms == gs::Wrap::Repeat || context().clamp.wmt == gs::Wrap::Repeat) {
            m_state_dirty = true;
        }
    }
}

void GifInterpreter::emit_triangle(
    const GsVertex& a, const GsVertex& b, const GsVertex& c, const GsVertex& colour_from
) {
    // A triangle that covers no pixel of the chip is not drawn.
    if (covers_no_pixel({&a, &b, &c})) {
        return;
    }

    note_texel_span({&a, &b, &c});
    ensure_draw();
    DirectVertex v[3] = {convert(a), convert(b), convert(c)};

    // Without IIP the triangle is flat shaded.
    if (!attributes().iip) {
        // Flat shading: the colour of the vertex that completed the primitive.
        for (DirectVertex& x : v) {
            std::memcpy(x.rgba, colour_from.rgba, 4);
        }
    }

    append_vertices(v);
}

void GifInterpreter::emit_quad(const DirectVertex corners[4]) {
    ensure_draw();
    // Corners 0 1 / 2 3: two triangles.
    const DirectVertex order[6] =
        {corners[0], corners[1], corners[2], corners[1], corners[3], corners[2]};
    append_vertices(order);
}

void GifInterpreter::append_vertices(std::span<const DirectVertex> vertices) {
    const auto texture = m_draws.back().state.texture;
    const auto first = m_vertices.size();

    m_vertices.insert(m_vertices.end(), vertices.begin(), vertices.end());

    // A texture whose picture is smaller than the draw's texture scales its coordinates.
    if (texture) {
        const auto [s, t] = m_textures.uv_scale(texture);

        // A scale of 1 needs no change.
        if (s != 1.0f || t != 1.0f) {
            // Scale the coordinates of the vertices added here.
            for (std::size_t i = first; i < m_vertices.size(); ++i) {
                m_vertices[i].s *= s;
                m_vertices[i].t *= t;
            }
        }
    }

    m_draws.back().count += static_cast<std::uint32_t>(vertices.size());
}

namespace {

// Sets a sprite's four corners from its two converted ones: the second's depth, colour and fog
// on each, texture coordinates as S/Q and T/Q (a sprite has no perspective).
void sprite_corners(const DirectVertex& p, const DirectVertex& q, DirectVertex (&corners)[4]) {
    const float s0 = p.s / p.q;
    const float t0 = p.t / p.q;
    const float s1 = q.s / q.q;
    const float t1 = q.t / q.q;

    // Every corner starts from the second vertex's depth, colour and fog.
    for (int i = 0; i < 4; ++i) {
        corners[i] = q;
        corners[i].q = 1.0f;
    }

    corners[0].x = p.x;
    corners[0].y = p.y;
    corners[0].s = s0;
    corners[0].t = t0;
    corners[1].x = q.x;
    corners[1].y = p.y;
    corners[1].s = s1;
    corners[1].t = t0;
    corners[2].x = p.x;
    corners[2].y = q.y;
    corners[2].s = s0;
    corners[2].t = t1;
    corners[3].x = q.x;
    corners[3].y = q.y;
    corners[3].s = s1;
    corners[3].t = t1;
}

}  // namespace

void GifInterpreter::emit_sprite(const GsVertex& a, const GsVertex& b) {
    // With draw dumping on, each sprite is logged.
    if (g_dump_draws) {
        log_sprite(a, b);
    }

    // A sprite that covers no pixel of the chip is not drawn.
    if (covers_no_pixel({&a, &b})) {
        return;
    }

    // A clear of the frame, or a copy of the draw buffer the picture already is, is not drawn.
    if (is_frame_clear(a, b) || is_frame_copy(a, b)) {
        return;
    }

    // A sprite is a rectangle from two corners; depth, colour and fog come
    // from the second vertex. Texture coordinates go to S/Q, T/Q per corner
    // (a sprite has no perspective).
    note_texel_span({&a, &b});
    DirectVertex p = convert(a);
    DirectVertex q = convert(b);

    // A plain fill on screen goes on to the screen's edge it reaches.
    if (!attributes().tme && offscreen_target() == 0) {
        fill_to_edge(a, b, p, q);
    }

    DirectVertex corners[4];

    sprite_corners(p, q, corners);
    emit_quad(corners);
}

void GifInterpreter::log_sprite(const GsVertex& a, const GsVertex& b) const {
    const gs::Alpha& al = context().alpha;
    const gs::Scissor& sc = context().scissor;

    log::info(
        "sprite ({},{})-({},{}) uv ({},{})-({},{}) rgba {:02x}{:02x}{:02x}{:02x} tme {} psm "
        "{:#x} cbp {:#x} tbw {} tbp {:#x} mag {} min {} abe {} alpha {}{}{}{} fix {:#x} "
        "scissor {}-{}x{}-{} fbp {:#x} fbmsk {:#x} test {}",
        a.x / 16.0,
        a.y / 16.0,
        b.x / 16.0,
        b.y / 16.0,
        a.u / 16.0,
        a.v / 16.0,
        b.u / 16.0,
        b.v / 16.0,
        b.rgba[0],
        b.rgba[1],
        b.rgba[2],
        b.rgba[3],
        attributes().tme,
        context().tex0.psm,
        context().tex0.cbp,
        context().tex0.tbw,
        context().tex0.tbp0,
        context().tex1.mmag,
        context().tex1.mmin,
        attributes().abe,
        al.a,
        al.b,
        al.c,
        al.d,
        al.fix,
        sc.x0,
        sc.x1,
        sc.y0,
        sc.y1,
        context().frame.fbp,
        context().frame.fbmsk,
        test_text(context().test)
    );
}

bool GifInterpreter::is_frame_clear(const GsVertex& a, const GsVertex& b) const {
    // An untextured sprite as tall as a whole-frame scissor fills the frame (a clear, in strips, or
    // a full-screen fade). The game draws those before its world; the port's world renderers draw
    // before the 2D path, which would put the fill on top. The frame is cleared by the renderer,
    // so fills are left out until the direct path is ordered with the world buckets. A sprite
    // clipped to a smaller scissor is an ordinary rectangle and is drawn, and so is one blended
    // at less than full strength: a tint over the finished frame (the title's blue wash, a fade
    // part way). The game also clears with blending on at full alpha, which replaces the frame
    // all the same: that is a clear.
    // After the level's world in a frame split at it (set_over_world) a fill is no clear: it goes
    // over the finished frame. A scene's fade to black ends on one at full alpha (Maktar's arena,
    // the ticks either side of the scene's load): left out, the black frame between the fade out
    // and the fade in showed the world unfaded, HUD and all, for a tick on each side. A tick that
    // drew mobys alone (the weapon upgrade) clears with such fills: there they stay clears, and
    // so does an unblended fill anywhere (a fade blends; a plain clear need not).
    const gs::Alpha& al = context().alpha;
    const bool standard = al.a == 0 && al.b == 1 && al.d == 1;  // (Cs - Cd) * C + Cd

    const bool replaces =
        !attributes().abe
        || (standard && ((al.c == 0 && b.rgba[3] >= 0x80) || (al.c == 2 && al.fix >= 0x80)));
    // (Only in the frame: an off-screen panel's clear is drawn, however tall the panel. The
    // Load Game page's slot list is 512 lines: its clear left old highlight frames in place.)
    const bool fade_over_world = m_over_world && attributes().abe;

    // Over the last picture shown nothing cleared the frame: the game's clear is drawn (the
    // loading slides between planets clear each tick over the level's last frame).
    if (!attributes().tme && replaces && offscreen_target() == 0 && !fade_over_world
        && !m_over_last_picture) {
        const gs::Scissor& sc = context().scissor;

        const std::int64_t scissor_height =
            static_cast<std::int64_t>(sc.y1) - static_cast<std::int64_t>(sc.y0);
        const std::int64_t height =
            std::llabs(static_cast<std::int64_t>(b.y) - static_cast<std::int64_t>(a.y)) / 16;

        // A plain fill of the whole scissor is the game's clear, not drawn.
        return scissor_height >= kFrameFillLines && height + 2 >= scissor_height;
    }

    return false;
}

bool GifInterpreter::is_frame_copy(const GsVertex& a, const GsVertex& b) const {
    // The copy of the finished draw buffer into the display buffer, in strips: stretched in the
    // menus, 1:1 between borders in play. The picture already is that frame (both buffers map onto
    // it by their sizes), so drawing the copy would only shrink it into the middle of itself.
    // The same for a copy of the draw buffer onto itself in strips, which the game makes in its
    // 448-line (60 Hz) mode: the picture already holds it, and the pool has no texture for it,
    // so drawn it would lay stripes of stale texels over the world. A movie's picture put in the
    // draw buffer (frontend::upload_picture) is not the frame: its strips are drawn.
    const std::uint32_t target = context().frame.fbp * 32;

    // A copy of the draw buffer to the display buffer, or onto itself, is the frame already.
    return attributes().tme && context().tex0.tbp0 == g_draw_buffer_block
           && !m_textures.picture_at(context().tex0.tbp0)
           && (target == m_config.display_block || target == g_draw_buffer_block)
           && std::llabs(static_cast<std::int64_t>(b.y) - static_cast<std::int64_t>(a.y)) / 16
                  >= kFrameFillLines;
}

void GifInterpreter::fill_to_edge(
    const GsVertex& a, const GsVertex& b, DirectVertex& p, DirectVertex& q
) const {
    // A plain fill that covers the screen's last column or line (the chip fills a pixel from
    // ceil(x0) to ceil(x1) - 1) goes on to the screen's edge. The game's fills and fades run
    // from -0.5 to 511.5; drawn there, the last half pixel of the right and bottom would never
    // be filled, and a fade would leave the old picture showing in a line along them. Only
    // those edges move, so nothing inside the screen shifts. A fill wholly past the edge stays
    // where it is: with "HUD: Edges" the Suck Cannon's tube is drawn there, and pulled to the
    // edge its fill would have no width.
    const std::int64_t ofx = context().xyoffset.ofx;
    const std::int64_t ofy = context().xyoffset.ofy;
    const std::int64_t width = 2 * (2048 - ofx / 16);
    const std::int64_t height = 2 * (2048 - ofy / 16);

    auto to_edge = [&](GsVertex v) {
        // A corner on the last column moves to the edge.
        if (ceil16(static_cast<std::int64_t>(v.x) - ofx) == width) {
            v.x = static_cast<decltype(v.x)>(ofx + width * 16);
        }

        // A corner on the last line moves to the edge.
        if (ceil16(static_cast<std::int64_t>(v.y) - ofy) == height) {
            v.y = static_cast<decltype(v.y)>(ofy + height * 16);
        }

        return convert(v);
    };
    const DirectVertex ep = to_edge(a);
    const DirectVertex eq = to_edge(b);

    p.x = ep.x;
    p.y = ep.y;
    q.x = eq.x;
    q.y = eq.y;
}

// The bevelled frame the games draw behind their text boxes (rac1's DrawUIFrame) is seven flat
// rectangles of one colour (each a strip of two triangles): the box, then on each side three bars
// that grow 1, 2 and 4 pixels outward and 1, 2 and 4 pixels shorter. At the window's size each step
// is several pixels wide. When the newest seven sprites are exactly that, they are replaced by one
// rectangle, the bars' outer edges and the box's height, whose corners are quarter circles of the
// bevel's 4 pixels. A flat strip of two triangles that is an axis-aligned rectangle (corners 0 and
// 3 opposite) goes on the list of the last rectangles; `last` is the strip's fourth vertex.
void GifInterpreter::note_strip_rect(const GsVertex& last) {
    const GsVertex& first = m_strip_first;

    const bool rectangle = !attributes().tme && m_vertices.size() - m_strip_begin == 6
                           && first.x != last.x && first.y != last.y && m_queue[0].x == last.x
                           && m_queue[0].y == first.y && m_queue[1].x == first.x
                           && m_queue[1].y == last.y;

    // Anything but a flat rectangle ends the run.
    if (!rectangle) {
        m_flat_sprites.clear();
        return;
    }

    // A rectangle that does not follow the last one's vertices starts a new run.
    if (!m_flat_sprites.empty() && m_flat_sprites.back().end != m_strip_begin) {
        m_flat_sprites.clear();
    }

    m_flat_sprites.push_back({first, last, m_strip_begin, m_vertices.size()});

    // Only the last seven rectangles are kept.
    if (m_flat_sprites.size() > 7) {
        m_flat_sprites.erase(m_flat_sprites.begin());
    }

    round_ui_frame(last);
}

namespace {

// The bevelled frame's seven rectangles, one pixel in 12.4, its bevel and each corner's arc steps.
constexpr std::size_t kSprites = 7;
constexpr std::int64_t kPixel = 16;
constexpr std::int64_t kBevel = 4 * kPixel;
constexpr int kArcSteps = 8;

// The box of a bevelled frame, in 12.4 (round_ui_frame): x0, y0, x1, y1.
using FrameBox = std::array<std::int64_t, 4>;

}  // namespace

bool GifInterpreter::is_ui_frame(const FlatSprite* run, const FrameBox& box, const GsVertex& last) {
    const auto [x0, y0, x1, y1] = box;

    // A box too small for two bevels is not a frame.
    if (y1 - y0 < 2 * kBevel || x1 - x0 < 2 * kBevel) {
        return false;
    }

    // Bars: inset along the box's edge, and where they run across it (from the outer to the inner
    // x).
    struct Bar {
        std::int64_t inset, from, to;
    };

    const Bar bars[6] = {
        {1 * kPixel, x0 - 2 * kPixel, x0},
        {2 * kPixel, x0 - 3 * kPixel, x0 - 2 * kPixel},
        {4 * kPixel, x0 - 4 * kPixel, x0 - 3 * kPixel},
        {1 * kPixel, x1, x1 + 2 * kPixel},
        {2 * kPixel, x1 + 2 * kPixel, x1 + 3 * kPixel},
        {4 * kPixel, x1 + 3 * kPixel, x1 + 4 * kPixel},
    };

    // Each of the six bars must sit where a frame's stepped corner puts it.
    for (std::size_t i = 0; i < 6; ++i) {
        const GsVertex& a = run[i + 1].a;
        const GsVertex& b = run[i + 1].b;

        // A bar out of place means this is no frame.
        if (static_cast<std::int64_t>(a.y) != y0 + bars[i].inset
            || static_cast<std::int64_t>(b.y) != y1 - bars[i].inset
            || static_cast<std::int64_t>(a.x) != bars[i].from
            || static_cast<std::int64_t>(b.x) != bars[i].to) {
            return false;
        }
    }

    // All seven share the last vertex's depth and colour.
    for (std::size_t i = 0; i < kSprites; ++i) {
        // A rectangle of another depth or colour means this is no frame.
        if (run[i].b.z != last.z || std::memcmp(run[i].b.rgba, last.rgba, 4) != 0) {
            return false;
        }
    }

    return true;
}

std::vector<GifInterpreter::GsVertex> GifInterpreter::frame_ring(
    const FrameBox& box, const GsVertex& last
) {
    const auto [x0, y0, x1, y1] = box;
    const double left = static_cast<double>(x0 - kBevel);
    const double right = static_cast<double>(x1 + kBevel);
    const double top = static_cast<double>(y0);
    const double bottom = static_cast<double>(y1);
    const double radius = static_cast<double>(kBevel);
    const double pi = 3.14159265358979323846;
    std::vector<GsVertex> ring;

    const double centres[4][2] = {
        {right - radius, top + radius},     // top right
        {left + radius, top + radius},      // top left
        {left + radius, bottom - radius},   // bottom left
        {right - radius, bottom - radius},  // bottom right
    };

    // Each of the four corners is an arc of kArcSteps steps.
    for (int corner = 0; corner < 4; ++corner) {
        // Counter-clockwise on the screen, starting up and turning left from the top right.
        const double start = (pi / 2.0) * corner;

        // The points along the arc.
        for (int step = 0; step <= kArcSteps; ++step) {
            const double angle = start + (pi / 2.0) * step / kArcSteps;
            GsVertex v = last;

            v.x = static_cast<std::uint32_t>(
                std::llround(centres[corner][0] + radius * std::cos(angle))
            );
            v.y = static_cast<std::uint32_t>(
                std::llround(centres[corner][1] - radius * std::sin(angle))
            );
            ring.push_back(v);
        }
    }

    return ring;
}

void GifInterpreter::round_ui_frame(const GsVertex& last) {
    // A frame takes seven rectangles in one draw.
    if (m_flat_sprites.size() < kSprites || m_draws.empty()) {
        return;
    }

    const FlatSprite* run = &m_flat_sprites[m_flat_sprites.size() - kSprites];
    const DirectDraw& draw = m_draws.back();
    const std::size_t first = run[0].begin;

    // The seven rectangles must be the last vertices of the last draw.
    if (first < draw.first || draw.first + draw.count != m_vertices.size()
        || run[kSprites - 1].end != m_vertices.size()) {
        return;
    }

    const FrameBox box{
        static_cast<std::int64_t>(run[0].a.x),
        static_cast<std::int64_t>(run[0].a.y),
        static_cast<std::int64_t>(run[0].b.x),
        static_cast<std::int64_t>(run[0].b.y)
    };

    // Seven rectangles that are no bevelled frame stay as drawn.
    if (!is_ui_frame(run, box, last)) {
        return;
    }

    // One rectangle with round corners, as a fan from its centre: no two triangles overlap, so a
    // blended frame is not darker anywhere.
    const std::vector<GsVertex> ring = frame_ring(box, last);
    const double left = static_cast<double>(box[0] - kBevel);
    const double right = static_cast<double>(box[2] + kBevel);
    GsVertex centre = last;

    centre.x = static_cast<std::uint32_t>((left + right) / 2.0);
    centre.y = static_cast<std::uint32_t>(
        (static_cast<double>(box[1]) + static_cast<double>(box[3])) / 2.0
    );

    m_vertices.resize(first);
    m_draws.back().count = static_cast<std::uint32_t>(first - draw.first);
    m_flat_sprites.clear();
    std::vector<DirectVertex> fan;
    const DirectVertex middle = convert(centre);

    // One triangle from the centre to each pair of neighbouring points on the ring.
    for (std::size_t i = 0; i < ring.size(); ++i) {
        fan.push_back(middle);
        fan.push_back(convert(ring[i]));
        fan.push_back(convert(ring[(i + 1) % ring.size()]));
    }

    append_vertices(fan);
}

void GifInterpreter::emit_line(const GsVertex& a, const GsVertex& b) {
    note_texel_span({&a, &b});
    // A line is a quad one pixel wide (GL core profile draws no wide lines,
    // and one draw call takes triangles only).
    float ax = 0.0f;
    float ay = 0.0f;
    float bx = 0.0f;
    float by = 0.0f;

    screen_position(a, ax, ay);
    screen_position(b, bx, by);
    float nx = -(by - ay);
    float ny = bx - ax;
    const float length = std::sqrt(nx * nx + ny * ny);

    // A line of some length gets a normal half a pixel long; one of no length gets a fixed one.
    if (length > 0.0f) {
        nx = nx / length * 0.5f;
        ny = ny / length * 0.5f;
    } else {
        nx = 0.5f;
        ny = 0.0f;
    }

    const float dx = nx / static_cast<float>(m_config.screen_width) * 2.0f;
    const float dy = -ny / static_cast<float>(m_config.screen_height) * 2.0f;
    DirectVertex p = convert(a);
    DirectVertex q = convert(b);

    // Without IIP the line takes its second vertex's colour.
    if (!attributes().iip) {
        std::memcpy(p.rgba, q.rgba, 4);
    }

    DirectVertex corners[4] = {p, p, q, q};

    corners[0].x += dx;
    corners[0].y += dy;
    corners[1].x -= dx;
    corners[1].y -= dy;
    corners[2].x += dx;
    corners[2].y += dy;
    corners[3].x -= dx;
    corners[3].y -= dy;
    emit_quad(corners);
}

void GifInterpreter::emit_point(const GsVertex& a) {
    note_texel_span({&a});
    const DirectVertex p = convert(a);
    const float w = 2.0f / static_cast<float>(m_config.screen_width);
    const float h = 2.0f / static_cast<float>(m_config.screen_height);
    DirectVertex corners[4] = {p, p, p, p};

    corners[1].x += w;
    corners[2].y -= h;
    corners[3].x += w;
    corners[3].y -= h;
    emit_quad(corners);
}

// ---- DirectRenderer ----

Blend blend_from_gs(const gs::Alpha& alpha) {
    auto coefficient = [&](std::uint8_t which, std::int8_t& k, std::uint8_t& m) {
        k = static_cast<std::int8_t>((alpha.a == which ? 1 : 0) - (alpha.b == which ? 1 : 0));
        m = alpha.d == which ? 1 : 0;
    };
    Blend out;

    out.enabled = true;
    coefficient(0, out.source_k, out.source_m);  // Cs
    coefficient(1, out.dest_k, out.dest_m);      // Cd
    out.weight = BlendWeight::Constant;

    // C picks the weight: the source's alpha (0), the destination's (1), else FIX.
    if (alpha.c == 0) {
        out.weight = BlendWeight::SourceAlpha;
    } else if (alpha.c == 1) {
        out.weight = BlendWeight::DestinationAlpha;
    }

    out.constant =
        out.weight == BlendWeight::Constant ? static_cast<float>(alpha.fix) / 128.0f : 0.0f;

    return out;
}

AlphaTest alpha_test_from_gs(const gs::Test& test) {
    AlphaTest out;

    // The alpha test is read only when ATE is set.
    if (test.ate) {
        out.compare = static_cast<Compare>(test.atst);
        out.reference = test.aref;
        out.fail = static_cast<FailWrites>(test.afail);
    }

    return out;
}

DepthTest depth_test_from_gs(const gs::Test& test) {
    DepthTest out;

    out.enabled = test.zte;

    // Each of the chip's depth tests has its GL compare.
    switch (test.ztst) {
        case gs::DepthTest::Never:
            out.compare = DepthCompare::Never;
            break;
        case gs::DepthTest::Always:
            out.compare = DepthCompare::Always;
            break;
        case gs::DepthTest::Gequal:
            out.compare = DepthCompare::GreaterEqual;
            break;
        case gs::DepthTest::Greater:
            out.compare = DepthCompare::Greater;
            break;
    }

    return out;
}

namespace {

// A blend's coefficients (source_k, source_m, dest_k, dest_m), whether it is weighed by its
// constant, and whether that constant is above 1.
struct BlendCoefficients {
    std::int8_t ks;
    int ms;
    std::int8_t kd;
    int md;
    bool by_constant;
    bool over_one;
};

// Returns the coefficients of `blend`.
BlendCoefficients blend_coefficients(const Blend& blend) {
    const bool by_constant = blend.weight == BlendWeight::Constant;

    return {
        blend.source_k,
        blend.source_m,
        blend.dest_k,
        blend.dest_m,
        by_constant,
        by_constant && blend.constant > 1.0f
    };
}

// One term of a blend in GL: its factor, its sign, and whether GL has it exactly.
struct BlendTerm {
    GLenum factor;
    int sign;
    bool exact;
};

// Returns the GL term for a coefficient (k w + m), with `factor` and `one_minus` GL's factors for
// the weight w and (1 - w).
BlendTerm blend_term(std::int8_t k, int m, GLenum factor, GLenum one_minus) {
    // A coefficient of 0, (w), (1 - w) or (-w) maps onto one GL factor; anything else is
    // approximated.
    if (k == 0) {
        return {m != 0 ? static_cast<GLenum>(GL_ONE) : static_cast<GLenum>(GL_ZERO), 1, true};
    }

    // (w)
    if (k == 1 && m == 0) {
        return {factor, 1, true};
    }

    // (1 - w)
    if (k == -1 && m == 1) {
        return {one_minus, 1, true};
    }

    // (-w)
    if (k == -1 && m == 0) {
        return {factor, -1, true};
    }

    return {GL_ONE, 1, false};  // w + 1: more than GL's factors reach
}

// Lets the shader weigh Cs where GL's factors cannot: by its alpha or by a constant above 1 with Cd
// not weighed, or as (Cs - Cd) As + Cd rounded as the chip does.
void weigh_source(const Blend& blend, GlBlend& out) {
    const auto [ks, ms, kd, md, by_constant, over_one] = blend_coefficients(blend);

    // Cs weighed by its alpha or by a constant above 1, Cd not weighed: the shader weighs Cs
    // (SourceScale).
    if ((ks == 1 || ks == -1) && ms == 0 && kd == 0
        && (blend.weight == BlendWeight::SourceAlpha || over_one)) {
        out.src = GL_ONE;
        out.source_scale = by_constant ? SourceScale::Fix : SourceScale::Alpha;
        out.fix = blend.constant;
    } else if (over_one && (ks != 0 || kd != 0)) {
        out.exact = false;  // a constant above 1 that weighs Cd too: GL's constant stops at 1
    } else if (ks == 1 && ms == 0 && kd == -1 && md == 1
               && blend.weight == BlendWeight::SourceAlpha) {
        // (Cs - Cd) As + Cd: the chip cuts the weighted part down to a whole number, GL rounds the
        // sum. The shader writes Cs As a hair under it (SourceScale::Over), so GL's rounding cuts.
        out.src = GL_ONE;
        out.source_scale = SourceScale::Over;
    }
}

// Sets GL's equation from the signs of the two terms.
void blend_equation(int src_sign, int dst_sign, GlBlend& out) {
    // The signs of the two terms pick GL's equation.
    if (src_sign > 0 && dst_sign > 0) {
        out.equation = GL_FUNC_ADD;
    } else if (src_sign < 0 && dst_sign > 0) {
        out.equation = GL_FUNC_REVERSE_SUBTRACT;  // dst - src
    } else if (src_sign > 0 && dst_sign < 0) {
        out.equation = GL_FUNC_SUBTRACT;  // src - dst
    } else {
        // Both negative: the result is never above 0, and colour clamps.
        out.src = GL_ZERO;
        out.dst = GL_ZERO;
        out.equation = GL_FUNC_ADD;
    }
}

}  // namespace

GlBlend translate_blend(const Blend& blend) {
    const auto [ks, ms, kd, md, by_constant, over_one] = blend_coefficients(blend);

    GlBlend out;
    GLenum factor = GL_SRC_ALPHA;
    GLenum one_minus = GL_ONE_MINUS_SRC_ALPHA;

    // The weight picks GL's factor: the source's alpha, the destination's, or the constant.
    if (blend.weight == BlendWeight::DestinationAlpha) {
        factor = GL_DST_ALPHA;
        one_minus = GL_ONE_MINUS_DST_ALPHA;
    } else if (by_constant) {
        factor = GL_CONSTANT_ALPHA;
        one_minus = GL_ONE_MINUS_CONSTANT_ALPHA;
        out.constant = std::min(1.0f, blend.constant);
    }

    // Cd (w + 1) with w the source alpha or a constant: Cd * w as the source factor DST_COLOR on
    // the weight the shader writes, plus Cd.
    if (ks == 0 && ms == 0 && kd == 1 && md == 1 && blend.weight != BlendWeight::DestinationAlpha) {
        out.src = GL_DST_COLOR;
        out.dst = GL_ONE;
        out.equation = GL_FUNC_ADD;
        out.constant = 0.0f;
        out.source_scale = by_constant ? SourceScale::WeightFix : SourceScale::WeightAlpha;
        out.fix = blend.constant;
        out.exact = !by_constant || !over_one;
        return out;
    }

    const BlendTerm src = blend_term(ks, ms, factor, one_minus);
    const BlendTerm dst = blend_term(kd, md, factor, one_minus);

    out.src = src.factor;
    out.dst = dst.factor;
    out.exact = src.exact && dst.exact;
    weigh_source(blend, out);
    blend_equation(src.sign, dst.sign, out);

    return out;
}

namespace {

GLenum depth_func(DepthCompare test) {
    // Each compare has its GL function.
    switch (test) {
        case DepthCompare::Never:
            return GL_NEVER;
        case DepthCompare::Always:
            return GL_ALWAYS;
        case DepthCompare::GreaterEqual:
            return GL_GEQUAL;
        case DepthCompare::Greater:
            return GL_GREATER;
    }

    return GL_ALWAYS;
}

}  // namespace

DirectRenderer::DirectRenderer(std::string name, Bucket bucket, DirectConfig config, Input input)
    : BucketRenderer(std::move(name), bucket),
      m_config(config),
      m_input(input) {}

DirectRenderer::~DirectRenderer() = default;

namespace {

// Returns a buffer offset as the pointer GL's vertex attributes take it as.
const void* buffer_offset(std::size_t offset) {
    // NOLINTNEXTLINE(performance-no-int-to-ptr): GL takes a buffer offset as a pointer
    return reinterpret_cast<const void*>(offset);
}

}  // namespace

bool DirectRenderer::init(RenderState& state, std::string& error) {
    m_interpreter = std::make_unique<GifInterpreter>(state.textures, m_config);
    std::string masked(shaders::direct_frag);

    masked.insert(masked.find('\n') + 1, "#define OPENRAC_SAMPLE_MASK 1\n");

    // Both programs must build: one plain, one that writes the sample mask.
    if (!m_shader.build("direct", shaders::direct_vert, shaders::direct_frag, error)
        || !m_shader_masked.build("direct masked", shaders::direct_vert, masked, error)) {
        return false;
    }

    look_up_uniforms();
    m_masked = false;
    m_uniforms = m_program_uniforms[0];

    make_vertex_array();
    make_samplers();

    return true;
}

void DirectRenderer::look_up_uniforms() {
    // Look up the uniforms of both programs.
    for (int k = 0; k < 2; ++k) {
        const Shader& p = k == 0 ? m_shader : m_shader_masked;
        Uniforms& u = m_program_uniforms[static_cast<std::size_t>(k)];

        u.textured = p.uniform("textured");
        u.tcc = p.uniform("tcc");
        u.tfx = p.uniform("tfx");
        u.tex_alpha_scale = p.uniform("tex_alpha_scale");
        u.fog_enable = p.uniform("fog_enable");
        u.fog_colour = p.uniform("fog_colour");
        u.alpha_test = p.uniform("alpha_test");
        u.alpha_ref = p.uniform("alpha_ref");
        u.alpha_keep_failing = p.uniform("alpha_keep_failing");
        u.distance_field = p.uniform("distance_field");
        u.area_filter = p.uniform("area_filter");
        u.area_by_alpha = p.uniform("area_by_alpha");
        u.sharpen_alpha = p.uniform("sharpen_alpha");
        u.sharp_scale = p.uniform("sharp_scale");
        u.tex_t1 = p.uniform("tex_T1");
        u.pixel_offset = p.uniform("pixel_offset");
        u.source_scale = p.uniform("source_scale");
        u.source_fix = p.uniform("source_fix");
    }
}

void DirectRenderer::make_vertex_array() {
    glGenVertexArrays(1, &m_vao);
    glGenBuffers(1, &m_vbo);
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    constexpr auto kStride = static_cast<GLsizei>(sizeof(DirectVertex));

    glEnableVertexAttribArray(0);
    glVertexAttribPointer(
        0, 3, GL_FLOAT, GL_FALSE, kStride, buffer_offset(offsetof(DirectVertex, x))
    );
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(
        1, 3, GL_FLOAT, GL_FALSE, kStride, buffer_offset(offsetof(DirectVertex, s))
    );
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(
        2, 4, GL_UNSIGNED_BYTE, GL_TRUE, kStride, buffer_offset(offsetof(DirectVertex, rgba))
    );
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(
        3, 1, GL_FLOAT, GL_FALSE, kStride, buffer_offset(offsetof(DirectVertex, fog))
    );
    glBindVertexArray(0);
}

void DirectRenderer::make_samplers() {
    const auto count = static_cast<int>(m_samplers.size());

    glGenSamplers(count, m_samplers.data());

    // One sampler for each mix of linear magnify, linear minify, clamp S, clamp T and mip levels.
    for (int i = 0; i < count; ++i) {
        const bool linear_mag = (i & 1) != 0;
        const bool linear_min = (i & 2) != 0;
        const bool clamp_s = (i & 4) != 0;
        const bool clamp_t = (i & 8) != 0;
        const bool mip_levels = (i & 16) != 0;

        // Mip levels are read only by a linear minify; a nearest one reads the top level alone.
        const GLenum minify =
            linear_min ? (mip_levels ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR) : GL_NEAREST;

        glSamplerParameteri(
            m_samplers[i],
            GL_TEXTURE_MAG_FILTER,
            static_cast<GLint>(linear_mag ? GL_LINEAR : GL_NEAREST)
        );
        glSamplerParameteri(m_samplers[i], GL_TEXTURE_MIN_FILTER, static_cast<GLint>(minify));
        glSamplerParameteri(
            m_samplers[i],
            GL_TEXTURE_WRAP_S,
            static_cast<GLint>(clamp_s ? GL_CLAMP_TO_EDGE : GL_REPEAT)
        );
        glSamplerParameteri(
            m_samplers[i],
            GL_TEXTURE_WRAP_T,
            static_cast<GLint>(clamp_t ? GL_CLAMP_TO_EDGE : GL_REPEAT)
        );
    }
}

void DirectRenderer::release() {
    m_shader.release();
    m_shader_masked.release();

    // Free each GL object that was made.
    if (m_vbo != 0) {
        glDeleteBuffers(1, &m_vbo);
        m_vbo = 0;
    }

    // Free each GL object that was made.
    if (m_vao != 0) {
        glDeleteVertexArrays(1, &m_vao);
        m_vao = 0;
    }

    // Free each GL object that was made.
    if (m_frame_copy != 0) {
        glDeleteTextures(1, &m_frame_copy);
        m_frame_copy = 0;
    }

    release_offscreen();

    // Free every kept picture's texture.
    for (auto& [id, p] : m_pictures) {
        (void)id;
        glDeleteTextures(1, &p.texture);
    }

    m_pictures.clear();
    m_screen_effects.release();

    // The samplers were made together and are freed together.
    if (m_samplers[0] != 0) {
        glDeleteSamplers(static_cast<GLsizei>(m_samplers.size()), m_samplers.data());
        m_samplers.fill(0);
    }

    m_bound_sampler = 0xFFFFFFFF;
}

bool DirectRenderer::submit(std::span<const std::uint8_t> packets) {
    const bool ok =
        m_input == Input::Vif ? m_interpreter->vif(packets) : m_interpreter->gif(packets);

    // A new error is logged once; the same error again is not.
    if (!ok && m_interpreter->error() != m_last_error) {
        m_last_error = m_interpreter->error();
        log::warn("{}: {}", name(), m_last_error);
    }

    return ok;
}

// Skipping a world frame must not lose one-shot font or menu-picture transfers.
bool DirectRenderer::retain_uploads(std::span<const std::uint8_t> packets) {
    m_interpreter->clear();
    m_interpreter->set_ui_quads({});
    const bool ok = submit(packets);

    m_interpreter->clear();

    return ok;
}

void DirectRenderer::prepare(const FrameInput& input, RenderState& state) {
    const auto packets = input.packets[static_cast<std::size_t>(bucket())];

    m_prepared = true;
    // Draws the part before the world held back (flush) are drawn even when nothing follows.
    const std::span<const FrameSplice> after_world =
        input.splices.subspan(std::min(input.splices_before_world, input.splices.size()));
    m_nothing = packets.empty() && m_interpreter->draws().empty() && after_world.empty();

    // Nothing to draw this frame.
    if (m_nothing) {
        return;
    }

    fit_offscreen(state.target.height);
    m_interpreter->set_ui_quads(input.ui_quads);
    m_interpreter->set_screen_mobys(static_cast<bool>(input.screen_mobys));
    m_interpreter->set_picture(state.target.picture_scale_x, state.target.wide_2d);
    m_interpreter->set_over_world(std::exchange(m_world_split, false) && input.level_drawn);
    m_interpreter->set_over_last_picture(input.over_last_picture);
    m_frame = &input;
    const stats::Scope decode("2d decode");

    m_interpreter->set_view_pictures(input.view_pictures);
    m_interpreter->set_commands(input.recording, after_world, input.hud_packets_offset);
    submit(packets);
    m_interpreter->finish_commands();
}

bool DirectRenderer::draws_nothing() const {
    // Only off-screen panels drawn (or nothing at all), none of them from the frame.
    return m_prepared
           && (m_nothing
               || std::none_of(
                   m_interpreter->draws().begin(),
                   m_interpreter->draws().end(),
                   [](const DirectDraw& d) {
                       return d.draws() && (d.state.target == 0 || d.state.frame_source);
                   }
               ));
}

bool DirectRenderer::nearer_than_world(const DirectDraw& d) const {
    const std::vector<DirectVertex>& vertices = m_interpreter->vertices();

    // Clamped world depth puts a surface in front of the near plane at the nearest depth, and a
    // draw without vertices of its own has no depth to compare.
    if (m_frame == nullptr || m_frame->depth_clamp || d.count == 0
        || std::size_t{d.first} + d.count > vertices.size()) {
        return false;
    }

    const auto first = vertices.begin() + static_cast<std::ptrdiff_t>(d.first);

    return std::all_of(
        first, first + static_cast<std::ptrdiff_t>(d.count), [](const DirectVertex& v) {
            return (static_cast<double>(v.z) + 1.0) * 0.5 >= kNearestWorldDepth;
        }
    );
}

bool DirectRenderer::reads_frame_depth() const {
    // Until a draw changes the frame's depth, it holds only the world's.
    bool world_depth = true;

    // Walk the draws in order, following what the frame's depth holds.
    for (const DirectDraw& d : m_interpreter->draws()) {
        // Draws into a panel neither read nor change the frame's depth.
        if (d.state.target != 0) {
            continue;
        }

        // Mobys drawn on the frame test against it.
        if (d.mobys != 0) {
            return true;
        }

        // A test that passes wherever the world drew needs none of the world's depth.
        if (tests_depth(d.state) && !(world_depth && nearer_than_world(d))) {
            return true;
        }

        // A depth write: later tests read that instead of the world.
        if (d.state.depth.enabled && d.state.depth_write) {
            world_depth = false;
        }
    }

    return false;
}

void DirectRenderer::render(const FrameInput& input, RenderState& state) {
    // A renderer not prepared this frame prepares itself now.
    if (!std::exchange(m_prepared, false)) {
        prepare(input, state);
        m_prepared = false;
    }

    // Nothing to draw this frame.
    if (m_nothing) {
        return;
    }

    const stats::Scope draws("2d draws");

    flush(state);
    publish_offscreen();
}

void DirectRenderer::release_offscreen() {
    // Free every off-screen target's GL objects.
    for (auto& [block, o] : m_offscreen_targets) {
        (void)block;
        glDeleteFramebuffers(1, &o.framebuffer);
        glDeleteRenderbuffers(1, &o.depth);
        glDeleteTextures(1, &o.texture);
    }

    m_offscreen_targets.clear();
    g_offscreen_textures.clear();
}

void DirectRenderer::fit_offscreen(int frame_height) {
    // The chip's frame is 448 rows high (PAL; NTSC's 416 rounds the same way at these sizes).
    constexpr int kChipRows = 448;

    const int scale =
        std::clamp((frame_height + kChipRows - 1) / kChipRows, kOffscreenScale, kOffscreenMaxScale);
    const int side = kOffscreenPixels * scale;

    // A new side makes every target again at the next use.
    if (side != m_offscreen_side) {
        release_offscreen();
        m_offscreen_side = side;
    }
}

const DirectRenderer::Offscreen& DirectRenderer::offscreen(std::uint32_t block) {
    // A target made already is used again.
    for (const auto& [b, o] : m_offscreen_targets) {
        // The target for this block.
        if (b == block) {
            return o;
        }
    }

    const int size = m_offscreen_side;
    Offscreen o;

    glGenTextures(1, &o.texture);
    glBindTexture(GL_TEXTURE_2D, o.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenRenderbuffers(1, &o.depth);
    glBindRenderbuffer(GL_RENDERBUFFER, o.depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, size, size);
    glGenFramebuffers(1, &o.framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, o.framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, o.texture, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, o.depth);
    // A new panel's clear must cover every channel even after a masked draw.
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClearDepth(0.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    m_offscreen_targets.emplace_back(block, o);

    return m_offscreen_targets.back().second;
}

void DirectRenderer::use_program(bool masked) {
    m_masked = masked;
    m_uniforms = m_program_uniforms[masked ? 1 : 0];
    (masked ? m_shader_masked : m_shader).use();
}

std::array<unsigned, 2> DirectRenderer::apply(const DirectState& s, RenderState& render_state) {
    std::array<unsigned, 2> textures{};
    // Off-screen targets have one sample a pixel; the frame has several when it has a resolve
    // target. The program first: every uniform below is set for this draw. Apple's OpenGL on AMD
    // GPUs ignores gl_SampleMask, so there, where Metal shares its pictures, a pixel is discarded.
#if defined(__APPLE__)
    const bool masked = false;
#else
    const bool masked = s.target == 0 && render_state.target.resolve_framebuffer != 0;
#endif
    // Switch programs only when the mask use changes.
    if (masked != m_masked) {
        use_program(masked);
    }

    // Allocate the draw target before binding any sampled textures.
    const unsigned framebuffer =
        s.target != 0 ? offscreen(s.target).framebuffer : render_state.target.framebuffer;

    set_viewport(s, render_state);
    glUniform1i(m_uniforms.textured, s.textured ? 1 : 0);

    // A textured draw binds what it samples on unit 0.
    if (s.textured) {
        textures = bind_sampled(s, render_state);
    }

    bind_placeholders(s, render_state, textures);
    // A sampled panel's first clear or a frame resolve can change framebuffer bindings.
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glUniform1i(m_uniforms.fog_enable, s.fog ? 1 : 0);
    glUniform3f(
        m_uniforms.fog_colour,
        static_cast<float>(s.fog_colour & 0xFF),
        static_cast<float>((s.fog_colour >> 8) & 0xFF),
        static_cast<float>((s.fog_colour >> 16) & 0xFF)
    );

    set_blend(s.blend);

    // The alpha-fail policy decides whether each draw needs to enable depth testing.
    if (s.depth.enabled) {
        glDepthFunc(depth_func(s.depth.compare));
    }

    set_scissor(s, render_state);

    return textures;
}

void DirectRenderer::set_viewport(const DirectState& s, const RenderState& render_state) {
    // Where the draw goes: an off-screen target's square, or the frame.
    if (s.target != 0) {
        glViewport(0, 0, m_offscreen_side, m_offscreen_side);
        const float side = static_cast<float>(m_offscreen_side);

        glUniform2f(m_uniforms.pixel_offset, 0.5f / side, -0.5f / side);
    } else {
        glViewport(0, 0, render_state.target.width, render_state.target.height);
        glUniform2f(
            m_uniforms.pixel_offset,
            0.5f / static_cast<float>(std::max(render_state.target.width, 1)),
            -0.5f / static_cast<float>(std::max(render_state.target.height, 1))
        );
    }
}

namespace {

// Whether `s` samples a texture of the pool, not the frame, a target or a kept picture
// (DirectRenderer::sampled_texture).
bool from_pool(const DirectState& s) {
    return s.texture != 0 && !s.snapshot && s.view_picture == 0 && s.snapshot_picture == 0
           && s.source == 0 && !s.frame_source;
}

}  // namespace

std::array<unsigned, 2> DirectRenderer::bind_sampled(
    const DirectState& s, RenderState& render_state
) {
    std::array<unsigned, 2> textures{};

    glActiveTexture(GL_TEXTURE0);
    textures[0] = sampled_texture(s, render_state);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    const bool filtered = s.linear_min && from_pool(s);
    const bool mip_levels = filtered && render_state.textures.has_mipmaps(s.texture);
    // A pack's picture drawn smaller than it is is averaged over each screen pixel (direct.frag's
    // area_filter), so it stays sharp and its lines whole.
    const int area_levels = filtered ? render_state.textures.replaced_levels(s.texture) : 0;
    const unsigned sampler_idx = (s.linear_mag ? 1u : 0u) | (s.linear_min ? 2u : 0u)
                                 | (s.clamp_s ? 4u : 0u) | (s.clamp_t ? 8u : 0u)
                                 | (mip_levels ? 16u : 0u);
    const unsigned sampler = m_samplers[sampler_idx];

    // Bind the sampler only when it changes.
    if (sampler != m_bound_sampler) {
        glBindSampler(0, sampler);
        m_bound_sampler = sampler;
    }

    glUniform1i(m_uniforms.tcc, s.tcc ? 1 : 0);
    glUniform1i(m_uniforms.tfx, static_cast<GLint>(s.combine));
    glUniform1f(m_uniforms.tex_alpha_scale, s.texture_full_alpha ? 0.5f : 1.0f);
    glUniform1i(m_uniforms.distance_field, s.distance_field ? 1 : 0);
    glUniform1i(m_uniforms.sharp_scale, s.sharp_scale ? 1 : 0);
    glUniform1i(m_uniforms.area_filter, area_levels);
    // Only a blended draw hides the texels its alpha clears; any other shows their colour.
    glUniform1i(m_uniforms.area_by_alpha, s.tcc && s.blend.enabled ? 1 : 0);
    glUniform1i(m_uniforms.sharpen_alpha, s.sharpen_alpha);

    // A glyph's distance field goes on unit 1, read smoothly and clamped.
    if (s.distance_field) {
        glActiveTexture(GL_TEXTURE0 + 1);
        textures[1] = render_state.textures.gl_texture(s.field);
        glBindTexture(GL_TEXTURE_2D, textures[1]);
        glBindSampler(1, m_samplers[15]);  // linear mag/min + clamp s/t
        glUniform1i(m_uniforms.tex_t1, 1);
        glActiveTexture(GL_TEXTURE0);
    }

    return textures;
}

unsigned DirectRenderer::sampled_texture(const DirectState& s, RenderState& render_state) {
    // The texture comes from the snapshot, a view picture, a kept picture, a target, the frame
    // or the pool.
    if (s.snapshot) {
        return g_frame_snapshot.texture;
    }

    // A view's picture.
    if (s.view_picture != 0) {
        return s.view_picture;
    }

    // A kept picture.
    if (s.snapshot_picture != 0) {
        return picture_texture(s.snapshot_picture, render_state);
    }

    // A target.
    if (s.source != 0) {
        // A panel the game rendered off-screen, as the chip would read it from its memory.
        return offscreen(s.source).texture;
    }

    // The frame.
    if (s.frame_source) {
        return copy_frame(render_state);
    }

    return render_state.textures.gl_texture(s.texture);
}

unsigned DirectRenderer::picture_texture(std::uint32_t id, const RenderState& render_state) const {
    const auto found = m_pictures.find(id);

    // A picture kept by its id.
    if (found != m_pictures.end()) {
        return found->second.texture;
    }

    // The world a menu read back as it opened (openrac_frame_snapshot_world) is the frame
    // snapshot, which the window keeps following the world drawn under the menu.
    if (g_frame_snapshot.picture == id && g_frame_snapshot.texture != 0) {
        return g_frame_snapshot.texture;
    }

    return render_state.textures.gl_texture(render_state.textures.placeholder());
}

unsigned DirectRenderer::copy_frame(const RenderState& render_state) {
    // What the frame holds now, as the chip would read it from its memory.
    const int w = render_state.target.width;
    const int h = render_state.target.height;

    // The frame copy's texture is made on its first use.
    if (m_frame_copy == 0) {
        glGenTextures(1, &m_frame_copy);
    }

    glBindTexture(GL_TEXTURE_2D, m_frame_copy);

    // A new size gives the copy new storage.
    if (w != m_frame_copy_width || h != m_frame_copy_height) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        m_frame_copy_width = w;
        m_frame_copy_height = h;
    }

    // (A multisampled frame is resolved first: readable() leaves the bindings changed.)
    glBindFramebuffer(GL_READ_FRAMEBUFFER, readable(render_state.target));
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w, h);

    return m_frame_copy;
}

void DirectRenderer::bind_placeholders(
    const DirectState& s, RenderState& render_state, std::array<unsigned, 2>& textures
) {
    // The units this draw does not read hold the placeholder, never a texture left there by an
    // earlier draw: that is often what this one draws into (an off-screen panel composed before it,
    // the frame), a feedback loop GL leaves undefined, which makes the 2D path flicker on a phone's
    // GPU.
    if (!s.textured || !s.distance_field) {
        const GLuint none = render_state.textures.gl_texture(render_state.textures.placeholder());

        // An untextured draw binds the placeholder on unit 0 too.
        if (!s.textured) {
            textures[0] = none;
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, none);
        }

        glActiveTexture(GL_TEXTURE0 + 1);
        textures[1] = none;
        glBindTexture(GL_TEXTURE_2D, none);
        glUniform1i(m_uniforms.tex_t1, 1);
        glActiveTexture(GL_TEXTURE0);
    }
}

void DirectRenderer::set_blend(const Blend& blend) {
    // Blending follows the draw's blend; an equation GL cannot match exactly is logged.
    if (blend.enabled) {
        const GlBlend b = translate_blend(blend);

        // Logged at debug level, as an approximation.
        if (!b.exact) {
            log::debug(
                "blend ({} w + {}) Cs + ({} w + {}) Cd, weight {} {}, approximated",
                blend.source_k,
                blend.source_m,
                blend.dest_k,
                blend.dest_m,
                static_cast<int>(blend.weight),
                blend.constant
            );
        }

        glEnable(GL_BLEND);
        glBlendEquation(b.equation);
        // The chip writes the source alpha as it is; it never blends alpha.
        glBlendFuncSeparate(b.src, b.dst, GL_ONE, GL_ZERO);
        glBlendColor(0.0f, 0.0f, 0.0f, b.constant);
        glUniform1i(m_uniforms.source_scale, static_cast<GLint>(b.source_scale));
        glUniform1f(m_uniforms.source_fix, b.fix);
    } else {
        glDisable(GL_BLEND);
        glUniform1i(m_uniforms.source_scale, 0);
    }
}

void DirectRenderer::set_scissor(const DirectState& s, const RenderState& render_state) {
    // The scissor, from the chip's pixels to the target's: the picture's 512 x 448 onto the frame,
    // or an off-screen target's square onto its texture.
    const int target_width = s.target != 0 ? m_offscreen_side : render_state.target.width;
    const int target_height = s.target != 0 ? m_offscreen_side : render_state.target.height;

    const float sx = static_cast<float>(target_width)
                     / static_cast<float>(s.target != 0 ? kOffscreenPixels : m_config.screen_width);
    const float sy =
        static_cast<float>(target_height)
        / static_cast<float>(s.target != 0 ? kOffscreenPixels : m_config.screen_height);
    auto x0 = static_cast<GLint>(std::floor(static_cast<float>(s.scissor.x0) * sx));
    auto x1 = static_cast<GLint>(std::ceil(static_cast<float>(s.scissor.x1 + 1) * sx));
    // On a target wider than the picture, the picture's scissor goes with the picture, to the
    // target's middle (flush() says which triangles are the whole target's instead).
    const float k = render_state.target.picture_scale_x;

    // On a wide target, the picture's scissor is moved into the target's middle.
    if (s.target == 0 && k < 1.0f && !m_whole_target) {
        const float middle = 0.5f * static_cast<float>(target_width);

        x0 = static_cast<GLint>(
            std::floor(middle + (static_cast<float>(s.scissor.x0) * sx - middle) * k)
        );
        x1 = static_cast<GLint>(
            std::ceil(middle + (static_cast<float>(s.scissor.x1 + 1) * sx - middle) * k)
        );

        // The draw is cut at the screen's own sides, not at a panel's narrower scissor.
        const bool screen_wide =
            s.scissor.x0 <= 0
            && s.scissor.x1 + 1 >= static_cast<std::uint32_t>(m_config.screen_width);

        // The HUD at the target's sides (RenderTarget::wide_2d): the television's whole width is
        // the target's whole width.
        if (render_state.target.wide_2d && !s.picture && screen_wide) {
            x0 = 0;
            x1 = target_width;
        }

        // Unclipped (kUnclippedMarker): in its place in the middle, but out to the target's sides,
        // where the television's edge would have cut it (a glow larger than the screen).
        if (s.unclipped && screen_wide) {
            x0 = 0;
            x1 = target_width;
        }
    }

    // To the nearest line, so that two scissors that meet do not both draw the line between them.
    const auto y0 = static_cast<GLint>(std::lround(static_cast<float>(s.scissor.y0) * sy));
    const auto y1 = static_cast<GLint>(std::lround(static_cast<float>(s.scissor.y1 + 1) * sy));

    glEnable(GL_SCISSOR_TEST);
    glScissor(x0, target_height - y1, std::max(0, x1 - x0), std::max(0, y1 - y0));
}

void DirectRenderer::keep_snapshot(std::uint32_t id, const RenderTarget& target) {
    Picture& p = m_pictures[id];

    // The picture's texture is made on first use.
    if (p.texture == 0) {
        glGenTextures(1, &p.texture);
    }

    glBindTexture(GL_TEXTURE_2D, p.texture);

    // A new size gives the texture new storage.
    if (p.width != target.width || p.height != target.height) {
        glTexImage2D(
            GL_TEXTURE_2D,
            0,
            GL_RGBA8,
            target.width,
            target.height,
            0,
            GL_RGBA,
            GL_UNSIGNED_BYTE,
            nullptr
        );
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        p.width = target.width;
        p.height = target.height;
    }

    glBindFramebuffer(GL_READ_FRAMEBUFFER, readable(target));
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, target.width, target.height);
}

namespace {

// Runs a draw's alpha test as GL draws through `call` (alpha test, keep failing, colour, alpha
// and depth writes): one draw without a test, the fail mode's writes alone under NEVER, else the
// passing pixels and then, if they write anything, the failing ones (OpenGOAL's double draw).
template <typename Call>
void alpha_passes(const AlphaTest& test, const Call& call) {
    const bool testing = test.compare != Compare::Always;

    // Without an alpha test, one draw writes everything.
    if (!testing) {
        call(0, false, GL_TRUE, GL_TRUE, GL_TRUE);
        return;
    }

    // What a pixel that fails still writes: colour, depth, alpha.
    GLboolean fail_colour = GL_FALSE;
    GLboolean fail_alpha = GL_FALSE;
    GLboolean fail_depth = GL_FALSE;

    // AFAIL picks what a failing pixel still writes.
    switch (test.fail) {
        case FailWrites::Nothing:
            break;
        case FailWrites::Colour:
            fail_colour = GL_TRUE;
            fail_alpha = GL_TRUE;
            break;
        case FailWrites::Depth:
            fail_depth = GL_TRUE;
            break;
        case FailWrites::Rgb:
            fail_colour = GL_TRUE;
            break;
    }

    // NEVER fails every pixel: only the fail mode's writes are drawn.
    if (test.compare == Compare::Never) {
        // Every pixel fails: one draw with the fail mode's writes (the
        // game's quads use NEVER with FB_ONLY for colour without depth).
        if (test.fail != FailWrites::Nothing) {
            call(0, false, fail_colour, fail_alpha, fail_depth);
        }

        return;
    }

    // OpenGOAL's double draw: the passing pixels with every write, then, if
    // failing ones still write something, those with only that.
    call(static_cast<int>(test.compare), false, GL_TRUE, GL_TRUE, GL_TRUE);

    // A fail mode that writes something takes a second pass for the failing pixels.
    if (test.fail != FailWrites::Nothing) {
        call(static_cast<int>(test.compare), true, fail_colour, fail_alpha, fail_depth);
    }
}

}  // namespace

void DirectRenderer::draw(const DirectDraw& d, RenderState& render_state) {
    const DirectState& s = d.state;

    // A screen effect draws over the target as drawn so far.
    if (d.screen.kind != ScreenEffectKind::None) {
        draw_screen_effect(d, render_state);
        return;
    }

    // A snapshot keeps the target as drawn so far.
    if (d.snapshot != 0) {
        // The target as drawn so far, kept as the recorder's picture.
        keep_snapshot(d.snapshot, draw_target(d.state.target, render_state));
        glBindFramebuffer(GL_FRAMEBUFFER, render_state.target.framebuffer);
        return;
    }

    // A moby draw hands its mobys to the frontend.
    if (d.mobys != 0) {
        draw_mobys(d, render_state);
        return;
    }

    // The direct renderer has no stencil work, so a depth test of NEVER has no output.
    if (s.depth.enabled && s.depth.compare == DepthCompare::Never) {
        return;
    }

    draw_triangles(d, render_state);
}

RenderTarget DirectRenderer::draw_target(std::uint32_t target, const RenderState& render_state) {
    // An off-screen target is its own square; else the frame.
    if (target != 0) {
        const Offscreen& o = offscreen(target);

        return {o.framebuffer, m_offscreen_side, m_offscreen_side};
    }

    return render_state.target;
}

void DirectRenderer::draw_screen_effect(const DirectDraw& d, RenderState& render_state) {
    // A screen effect over the target as drawn so far, then this renderer's own state again.
    const RenderTarget target = draw_target(d.state.target, render_state);

    m_screen_effects.apply(d.screen, target, readable(target));
    m_bound_sampler = 0xFFFFFFFF;
    glBindFramebuffer(GL_FRAMEBUFFER, render_state.target.framebuffer);
    use_program(m_masked);
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    glActiveTexture(GL_TEXTURE0);
}

void DirectRenderer::draw_mobys(const DirectDraw& d, const RenderState& render_state) {
    const DirectState& s = d.state;

    // Mobys on the frame write its depth.
    if (s.target == 0) {
        m_world_depth = false;
    }

    // Mobys the game drew into this target: the frontend draws them, with the target bound;
    // then this renderer's own state again. This renderer's samplers are unbound first: they
    // clamp, and the Pyrocitor needs its texture repeated.
    glBindSampler(0, 0);
    glBindSampler(1, 0);
    m_bound_sampler = 0xFFFFFFFF;

    // With a target and a frontend that draws into it, the mobys go there.
    if (m_frame != nullptr && m_frame->target_mobys && s.target != 0) {
        const Offscreen& o = offscreen(s.target);

        glBindFramebuffer(GL_FRAMEBUFFER, o.framebuffer);
        m_frame->target_mobys(
            d.mobys, o.framebuffer, m_offscreen_side, d.centre_x, d.centre_y, d.clear_depth
        );
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        use_program(m_masked);
        glBindVertexArray(m_vao);
        glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
        glActiveTexture(GL_TEXTURE0);
    } else if (m_frame != nullptr && m_frame->screen_mobys && s.target == 0) {
        // A menu's mobys on the screen, over the world drawn under it.
        glBindFramebuffer(GL_FRAMEBUFFER, render_state.target.framebuffer);
        glViewport(0, 0, render_state.target.width, render_state.target.height);
        glDisable(GL_SCISSOR_TEST);
        m_frame->screen_mobys(d.mobys, render_state.target, d.clear_depth);
        glDisable(GL_CULL_FACE);
        glDisable(GL_SCISSOR_TEST);
        use_program(m_masked);
        glBindVertexArray(m_vao);
        glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
        glActiveTexture(GL_TEXTURE0);
    }
}

void DirectRenderer::draw_triangles(const DirectDraw& d, RenderState& render_state) {
    const DirectState& s = d.state;
    const auto bindings = apply(s, render_state);
    const RasterTexture textures[]{{bindings[0]}, {bindings[1] == bindings[0] ? 0 : bindings[1]}};

    const RasterBuffer geometry{
        m_vbo, (static_cast<std::size_t>(d.first) + d.count) * sizeof(DirectVertex)
    };
    const RenderTarget target = draw_target(s.target, render_state);

    // The channels written.
    const GLboolean red = (s.colour_writes & kWriteRed) != 0 ? GL_TRUE : GL_FALSE;
    const GLboolean green = (s.colour_writes & kWriteGreen) != 0 ? GL_TRUE : GL_FALSE;
    const GLboolean blue = (s.colour_writes & kWriteBlue) != 0 ? GL_TRUE : GL_FALSE;
    const GLboolean alpha = (s.colour_writes & kWriteAlpha) != 0 ? GL_TRUE : GL_FALSE;
    const GLboolean depth = s.depth_write && !m_background ? GL_TRUE : GL_FALSE;

    // A test after the world, before any draw changed its depth, by a draw nearer than all of it
    // passes everywhere: drawn without it (Going Commando's Mini-Nuke flash), the world's depth
    // need not be kept for the HUD.
    const bool compare_depth =
        tests_depth(s)
        && !(m_world_depth && !m_background && s.target == 0 && nearer_than_world(d));

    auto call = [&](int test,
                    bool keep_failing,
                    GLboolean colour,
                    GLboolean write_alpha,
                    GLboolean write_depth) {
        glUniform1i(m_uniforms.alpha_test, test);
        glUniform1f(m_uniforms.alpha_ref, static_cast<float>(s.alpha_test.reference));
        glUniform1i(m_uniforms.alpha_keep_failing, keep_failing ? 1 : 0);
        glColorMask(red & colour, green & colour, blue & colour, alpha & write_alpha);
        const bool updates_depth = s.depth.enabled && (depth & write_depth);

        // Later tests read this draw's depth, not the world's.
        if (updates_depth && s.target == 0) {
            m_world_depth = false;
        }

        glDepthMask(updates_depth ? GL_TRUE : GL_FALSE);

        // ALWAYS with writes masked needs no attachment, even if the GS enabled testing.
        if (compare_depth || updates_depth) {
            glEnable(GL_DEPTH_TEST);
        } else {
            glDisable(GL_DEPTH_TEST);
        }

        const auto attachments = colour_with_depth(compare_depth, updates_depth);

        raster_pass("game interface", target, {{&geometry, 1}, textures, attachments}, [&] {
            glDrawArrays(GL_TRIANGLES, static_cast<GLint>(d.first), static_cast<GLsizei>(d.count));
        });
        ++render_state.stats.draw_calls;
        render_state.stats.triangles += d.count / 3;
    };
    alpha_passes(s.alpha_test, call);
}

void DirectRenderer::publish_offscreen() {
    g_offscreen_textures.clear();
    // The targets still standing, and those drawn this frame that later transfers only reused part
    // of: the world's effect quads sampled them where the list drew them, before those transfers.
    // Up Your Arsenal's frame copy (effect texture -1, the frame shrunk to 256 x 256 at FBP 0x198,
    // which the Nitro Launcher's blast and the other refraction rings draw through) is followed in
    // the list by the frame's effect texture uploads, which go into its blocks once the quads have
    // read it: taken back, the quads found nothing at its block and drew a black disc.
    std::vector<std::uint32_t> blocks = m_interpreter->offscreen_blocks();

    // Add the blocks drawn into this frame that are not listed yet.
    for (const std::uint32_t block : m_interpreter->take_drawn_blocks()) {
        // Each block is listed once.
        if (std::find(blocks.begin(), blocks.end(), block) == blocks.end()) {
            blocks.push_back(block);
        }
    }

    // Publish each listed target's texture under its block.
    for (const std::uint32_t block : blocks) {
        // Find the target made for this block.
        for (const auto& [b, o] : m_offscreen_targets) {
            // The target for this block.
            if (b == block) {
                g_offscreen_textures.push_back({block, o.texture});
            }
        }
    }

    // The GS blocks recorded panels were drawn through: the world's quads sample them by block.
    for (const auto& [block, id] : m_interpreter->panel_aliases()) {
        // Find the target of each panel.
        for (const auto& [b, o] : m_offscreen_targets) {
            // The panel's own target.
            if (b == id) {
                g_offscreen_textures.push_back({block, o.texture});
            }
        }
    }
}

namespace {

// Returns the targets drawn into that no draw of `draws` samples: those held back to the part
// after the world (flush).
std::vector<std::uint32_t> held_targets(std::span<const DirectDraw> draws) {
    std::vector<std::uint32_t> hold_targets;

    // Collect every target drawn into.
    for (const DirectDraw& d : draws) {
        // Each target once.
        if (d.state.target != 0
            && std::find(hold_targets.begin(), hold_targets.end(), d.state.target)
                   == hold_targets.end()) {
            hold_targets.push_back(d.state.target);
        }
    }

    std::erase_if(hold_targets, [&](std::uint32_t block) {
        return std::any_of(draws.begin(), draws.end(), [&](const DirectDraw& d) {
            return d.state.source == block;
        });
    });

    return hold_targets;
}

// Returns whether `d` draws into one of the held targets `hold_targets`.
bool is_held(const DirectDraw& d, const std::vector<std::uint32_t>& hold_targets) {
    return d.state.target != 0
           && std::find(hold_targets.begin(), hold_targets.end(), d.state.target)
                  != hold_targets.end();
}

// Moves the corners of the triangle at `v` on the top edge of `target` (and with `sides` on its
// left edge) out by apply()'s pixel offset, if the triangle is of one colour, depth and fog.
void to_edges(DirectVertex* v, bool sides, const RenderTarget& target) {
    // A plain fill out to the picture's top or left edge (a cutscene bar, a fade) reaches the
    // target's edge itself. apply()'s pixel_offset moves every vertex a quarter of a pixel right
    // and down, which leaves the top row and left column a quarter uncovered: no pixel's centre
    // is there, but with multisampling a sample is, and that row would show the world through
    // the bar. Such a vertex is put back on the edge (the offset undone); every other is as it was.
    // Only in a triangle of one colour and depth, so that nothing interpolated across it changes
    // (a gradient's shades stay where they were). `sides`: the target's left edge is the
    // picture's (not a picture narrower than the target).
    const float edge_x = 0.5f / static_cast<float>(std::max(target.width, 1));
    const float edge_y = 0.5f / static_cast<float>(std::max(target.height, 1));
    constexpr float kOn = 1.0f - 1.0f / 65536.0f;

    // Only a triangle of one colour, depth and fog moves.
    for (int j = 1; j < 3; ++j) {
        // Any corner that differs leaves the triangle as it is.
        if (std::memcmp(v[j].rgba, v[0].rgba, 4) != 0 || v[j].z != v[0].z || v[j].fog != v[0].fog) {
            return;
        }
    }

    // Move the corners on the top or left edge out by the offset.
    for (int j = 0; j < 3; ++j) {
        // A corner on the top edge moves out by half a pixel.
        if (v[j].y >= kOn) {
            v[j].y = 1.0f + edge_y;
        }

        // With `sides`, a corner on the left edge moves out too.
        if (sides && v[j].x <= -kOn) {
            v[j].x = -1.0f - edge_x;
        }
    }
}

// Returns the least and greatest of the triangle at `t`'s X (`y` false) or Y (`y` true).
std::pair<float, float> triangle_span(const DirectVertex* t, bool y) {
    // Y across the target's height.
    if (y) {
        return std::minmax({t[0].y, t[1].y, t[2].y});
    }

    return std::minmax({t[0].x, t[1].x, t[2].x});
}

// Returns whether the triangle at `t` of a draw of state `s` is its part of the whole target,
// not of the picture in its middle.
bool whole_triangle(const DirectState& s, const DirectVertex* t) {
    // The frame itself, read back or read now, is sent in strips that together are the
    // whole screen: each is its part of the whole target.
    const bool of_frame = s.snapshot || s.frame_source;

    const auto [lo, hi] = triangle_span(t, false);
    // A plain fill of the screen's whole width, or of its whole height (the game clears
    // its frame in strips 32 pixels wide): its part of the whole target.
    const auto [lo_y, hi_y] = triangle_span(t, true);

    return of_frame || s.whole
           || (!s.textured
               && ((lo <= -0.995f && hi >= 0.995f) || (lo_y <= -0.995f && hi_y >= 0.995f)));
}

// Returns whether the triangle at `t` of a draw of state `s` is a plain fill inside the band along
// a side of the picture, which is left out.
bool on_picture_side(const DirectState& s, const DirectVertex* t) {
    const auto [lo, hi] = triangle_span(t, false);
    // What lies along one side of the picture (the black line the game draws down the
    // screen's first column) was at the television's edge; in the middle of a wider
    // target it would be a line through the world, and it is left out.
    // Only what lies inside that band: with the HUD at the target's sides, plain
    // rectangles the game moved past the edge (the Suck Cannon's gauge) are drawn.
    constexpr float kEdge = 1.0f - 3.0f / 512.0f;
    constexpr float kOut = 1.0f + 1.0f / 512.0f;

    return !s.textured && ((lo >= -kOut && hi <= -kEdge) || (lo >= kEdge && hi <= kOut));
}

}  // namespace

void DirectRenderer::flush(RenderState& state, bool background) {
    m_background = background;
    m_world_depth = true;
    const auto& vertices = m_interpreter->vertices();

    const bool snapshots = std::any_of(
        m_interpreter->draws().begin(), m_interpreter->draws().end(), [](const DirectDraw& d) {
            return d.snapshot != 0 || d.screen.kind != ScreenEffectKind::None;
        }
    );

    // Nothing to draw and no snapshot to keep: the list is cleared and the flush ends.
    if (vertices.empty() && !snapshots) {
        m_interpreter->clear();
        return;
    }

    // Off-screen draws held back from the part before the world to the part after it (Going
    // Commando, g_quads_sample_targets). The cockpit screen's buffer (block 0x3BE0) is cleared in
    // the 2D list before the world's marker and Fizzwidget is drawn into it after: drawn where they
    // come, the clear would wipe the picture before the world's quad of that block samples it, and
    // the screen would be black. Held back, the buffer keeps the last frame's picture, as the quad
    // expects. A buffer something before the world samples is drawn where it comes.
    std::vector<std::uint32_t> hold_targets;

    // Before the world, with quads that sample targets, each target drawn into is held back.
    if (background && g_quads_sample_targets) {
        hold_targets = held_targets(m_interpreter->draws());
    }

    const auto held = [&](const DirectDraw& d) {
        return is_held(d, hold_targets);
    };
    const float k = state.target.picture_scale_x;
    const std::vector<DrawRun> runs = upload_vertices(hold_targets, state.target);

    use_program(m_masked);

    // On a wide target the runs are drawn; else the draws as they are.
    if (k < 1.0f) {
        draw_runs(runs, state);
    } else {
        // Draw each draw that draws anything and is not held.
        for (const DirectDraw& d : m_interpreter->draws()) {
            // A held draw waits for the part after the world.
            if (d.draws() && !held(d)) {
                draw(d, state);
            }
        }
    }

    restore_gl(state);
    carry_held(hold_targets);
}

std::vector<DirectRenderer::DrawRun> DirectRenderer::upload_vertices(
    const std::vector<std::uint32_t>& hold_targets, const RenderTarget& target
) {
    const auto& vertices = m_interpreter->vertices();

    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
    const std::size_t bytes = vertices.size() * sizeof(DirectVertex);

    // A fresh store each frame, so the driver need not wait on the last one.
    glBufferData(
        GL_ARRAY_BUFFER,
        static_cast<GLsizeiptr>(std::max(bytes, m_vbo_bytes)),
        nullptr,
        GL_STREAM_DRAW
    );
    std::vector<DirectVertex> placed(vertices.begin(), vertices.end());

    std::vector<DrawRun> runs =
        place_vertices(m_interpreter->draws(), hold_targets, placed, target);

    glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(bytes), placed.data());
    m_vbo_bytes = std::max(bytes, m_vbo_bytes);

    return runs;
}

std::vector<DirectRenderer::DrawRun> DirectRenderer::place_vertices(
    std::span<const DirectDraw> draws,
    const std::vector<std::uint32_t>& hold_targets,
    std::vector<DirectVertex>& placed,
    const RenderTarget& target
) {
    // On a target wider than the game's picture: each draw as runs of triangles that are the
    // picture's (in the target's middle) or the whole target's, in the order they came.
    std::vector<DrawRun> runs;

    // On a wide target the picture's triangles are placed in its middle; the whole target's stay.
    if (target.picture_scale_x < 1.0f) {
        // The picture goes to the target's middle, at its own shape, and is cut at its own sides
        // as the television's edge cut it (apply()'s scissor). A triangle is moved whole, so
        // nothing is stretched, except what covered the whole screen: a plain fill that spans the
        // picture's whole width (a fade, a clear, a letterbox bar) and the frame itself drawn
        // again. Those are the whole target's. A texture of the pool across the whole width (a
        // loading picture's band) keeps its shape in the middle; what a kWholeMarker pair holds (a
        // still picture's backdrop) is the whole target's.
        // Sort every triangle into runs, each of the picture or of the whole target.
        for (const DirectDraw& d : draws) {
            // A held draw waits for the part after the world.
            if (is_held(d, hold_targets)) {
                continue;
            }

            place_wide_draw(d, placed, target, runs);
        }

        return runs;
    }

    // On a picture as wide as the target, only the plain fills move out to the edges.
    for (const DirectDraw& d : draws) {
        // Off-screen and textured draws stay as they are.
        if (d.state.target != 0 || d.state.textured) {
            continue;
        }

        // Each triangle of the fill.
        for (std::uint32_t i = d.first; i + 3 <= d.first + d.count && i + 3 <= placed.size();
             i += 3) {
            to_edges(&placed[i], true, target);
        }
    }

    return runs;
}

void DirectRenderer::place_wide_draw(
    const DirectDraw& d,
    std::vector<DirectVertex>& placed,
    const RenderTarget& target,
    std::vector<DrawRun>& runs
) {
    const DirectState& s = d.state;

    // An off-screen draw, or one with no vertices, goes as it is.
    if (s.target != 0 || d.count == 0) {
        // Only a draw that draws anything is run.
        if (d.draws()) {
            runs.push_back({&d, d.first, d.count, true});  // an off-screen panel's own square
        }

        return;
    }

    // Look at each triangle of the draw.
    for (std::uint32_t i = d.first; i + 3 <= d.first + d.count && i + 3 <= placed.size(); i += 3) {
        const bool whole = whole_triangle(s, &placed[i]);

        // A plain fill inside the band along a side of the picture is left out.
        if (on_picture_side(s, &placed[i])) {
            continue;
        }

        // A triangle of the same draw and kind joins the last run.
        if (!runs.empty() && runs.back().draw == &d && runs.back().whole == whole) {
            runs.back().count += 3;
        } else {
            runs.push_back({&d, i, 3, whole});
        }

        // A plain fill is moved out to the edges.
        if (!s.textured) {
            to_edges(&placed[i], whole, target);
        }

        // The whole target's triangles are not narrowed.
        if (whole) {
            continue;
        }

        // The picture's triangles are narrowed into its middle.
        for (std::uint32_t j = i; j < i + 3; ++j) {
            placed[j].x *= target.picture_scale_x;
        }
    }
}

void DirectRenderer::draw_runs(const std::vector<DrawRun>& runs, RenderState& state) {
    // Each run draws its part of its draw, with its own scissor.
    for (const DrawRun& r : runs) {
        m_whole_target = r.whole;
        draw(
            DirectDraw{
                r.draw->state,
                r.first,
                r.count,
                r.draw->mobys,
                r.draw->centre_x,
                r.draw->centre_y,
                r.draw->clear_depth,
                r.draw->snapshot,
                r.draw->screen
            },
            state
        );
    }

    m_whole_target = true;
}

void DirectRenderer::restore_gl(const RenderState& state) {
    // Leave GL as the next renderer expects it.
    glBindFramebuffer(GL_FRAMEBUFFER, state.target.framebuffer);
    glViewport(0, 0, state.target.width, state.target.height);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_GEQUAL);
    glBindVertexArray(0);
    glBindSampler(0, 0);
    glBindSampler(1, 0);
    m_bound_sampler = 0xFFFFFFFF;
}

void DirectRenderer::carry_held(const std::vector<std::uint32_t>& hold_targets) {
    const auto& vertices = m_interpreter->vertices();
    std::vector<DirectDraw> carried;
    std::vector<DirectVertex> carried_vertices;

    // Carry the held draws, with their vertices, to the part after the world.
    for (const DirectDraw& d : m_interpreter->draws()) {
        // Only a held draw is carried.
        if (is_held(d, hold_targets)) {
            DirectDraw c = d;

            c.first = static_cast<std::uint32_t>(carried_vertices.size());
            carried_vertices.insert(
                carried_vertices.end(),
                vertices.begin() + d.first,
                vertices.begin() + d.first + d.count
            );
            carried.push_back(c);
        }
    }

    m_interpreter->clear();

    // Hand the carried draws back to the interpreter.
    if (!carried.empty()) {
        m_interpreter->carry(std::move(carried), std::move(carried_vertices));
    }
}

}  // namespace openrac::renderer
