// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), the unit tests of
// crates/rc-formats/src/tfrag.rs and tfrag_light.rs: ISC License, Copyright (c) 2026
// ReRAC contributors.
//
// Terrain (tfrag): ad-gif fields and GS registers, strips and texture
// switches, texture spheres, level of detail; the PS2 float model and the
// lighting pass. The expected values are worked out by hand from the
// formats in the headers, unless a test says otherwise.

#include "assets/geometry/tfrag.h"

#include <cmath>
#include <cstring>
#include <numbers>
#include <span>

#include "assets/geometry/tfrag_lighting.h"
#include "assets/geometry/vif.h"
#include "common/ps2_float.h"
#include "tests/check.h"

using namespace openrac::assets;
using namespace openrac::assets::rac1;
namespace ps2 = openrac::ps2;

namespace {

// Returns the bits of `x`, the form the game's records hold a float in.
u32 fb(f32 x) {
    return ps2::bits(x);
}

// Returns one ad-gif record: two data words for the GS register at `address`.
AdGif gif(s32 lo, s32 hi, u8 address) {
    AdGif g;

    g.data_lo = lo;
    g.data_hi = hi;
    g.address = address;

    return g;
}

// Returns the five ad-gifs of a tfrag texture: TEX0, TEX1, CLAMP, MIPTBP1 and MIPTBP2 (documented:
// GS registers 0x06, 0x14, 0x08, 0x34, 0x36).
TfragAdGifs adgifs(s32 tex, s32 k, s32 mmin, s32 wms, s32 wmt) {
    return {gif(tex, 0, 6), gif(k, mmin, 0x14), gif(wms, wmt, 8), gif(0, 0, 0x34), gif(0, 0, 0x36)};
}

// Checks the texture index, wraps, filters, LOD K and mip levels read from the ad-gifs.
void ad_gif_fields() {
    const TfragAdGifs a = adgifs(17, 0xff77, 4, 1, 0);

    CHECK(a.texture_index() == 17);
    CHECK(a.wrap_s() == GsWrap::Clamp && a.wrap_t() == GsWrap::Repeat);
    CHECK(a.mag_filter() == GsFilter::Linear && a.min_filter() == GsFilter::LinearMipmapNearest);
    CHECK(a.lod_k_raw() == -137 && a.lod_k() == -8.5625f);
    const TfragAdGifs b = adgifs(0, 0xffa7, 4, 0, 1);

    CHECK(b.wrap_s() == GsWrap::Repeat && b.wrap_t() == GsWrap::Clamp);
    CHECK(b.lod_k() == -5.5625f);
    CHECK(b.mip_levels(CoreTextureEntry{0, 32, 32, 3, 0x40, 0x20, -1}) == 3);
}

// Checks the GS registers built for a texture: its blocks moved by the level's base, and the
// buffer widths of a small texture.
void gs_registers() {
    // 128 x 64, 4 levels, palette block 0x30, mips 2 and 3 at blocks 0x100 and
    // 0xf8, the level's GS base at block 0x1000.
    const CoreTextureEntry tex{0, 128, 64, 4, 0x30, 0x100, 0xf8};
    const TfragAdGifs a = adgifs(5, 0xff80, 4, 1, 1);
    const TfragGsRegisters r = a.gs_registers(tex, 0x10'0000);
    const u64 base = 0x1000;

    CHECK(
        r.tex0
        == (u64{2} << 14 | u64{0x13} << 20 | u64{7} << 26 | u64{6} << 30 | u64{1} << 34
            | (0x30 + base) << 37 | u64{4} << 61)
    );
    CHECK(r.tex1 == (u64{3} << 2 | u64{1} << 5 | u64{4} << 6 | u64{0xff80} << 32));
    CHECK(r.clamp == (u64{1} | u64{1} << 2 | u64{5} << 24));
    CHECK(
        r.miptbp1
        == (u64{1} << 14 | (0x100 + base) << 20 | u64{1} << 34 | (0xf8 + base) << 40 | u64{1} << 54)
    );
    CHECK(r.miptbp2 == 0);
    CHECK(((r.tex1 >> 32) & 0xfff) == 0xf80);
    // 32-pixel textures: TBW and TBW1 clamp to 1.
    CoreTextureEntry small = tex;

    small.width = 32;
    small.height = 32;
    small.levels = 3;
    const TfragGsRegisters s = a.gs_registers(small, 0);

    CHECK(((s.tex0 >> 14) & 0x3f) == 1);
    CHECK(((s.tex0 >> 26) & 0xf) == 5);
    CHECK(((s.miptbp1 >> 14) & 0x3f) == 1);
    CHECK(((s.tex1 >> 2) & 7) == 2);
}

// Returns a strip record of x, y and z, its pad zero.
TfragStrip strip(s8 x, s8 y, s8 z) {
    return {x, y, z, 0};
}

// Returns the ad-gif of each triangle of the tfrag's LOD 0, in order.
std::vector<u16> ad_gifs_of(const Tfrag& t) {
    std::vector<u16> out;

    // One entry a triangle.
    for (const TfragTriangle& tri : tfrag_triangles(t, 0)) {
        out.push_back(tri.ad_gif);
    }

    return out;
}

// Returns whether `f` throws an AssetError.
template <typename F>
bool throws(F&& f) {
    // Only an AssetError counts; anything else fails the test by escaping.
    try {
        f();
    } catch (const AssetError&) {
        return true;
    }

    return false;
}

// Checks which ad-gif each strip's triangles use as the strips load and kick textures.
void strips_switch_textures() {
    Tfrag t;

    t.ad_gifs.resize(3);
    // Load ad-gif 1 + 3 vertices; kick without a texture (z < 0) + 3; kick
    // with ad-gif 2 + 3; a plain run of 3; load ad-gif 0 + 3; end.
    t.lod[0].strips =
        {strip(-125, 0, 5),
         strip(-125, -128, -1),
         strip(-125, -128, 10),
         strip(3, 0, 0),
         strip(-125, 0, 0),
         strip(0, 0, 0)};

    // Five strips of 3 vertices, each vertex its own index.
    for (u8 i = 0; i < 15; ++i) {
        t.lod[0].indices.push_back(i);
    }

    CHECK((ad_gifs_of(t) == std::vector<u16>{1, 1, 2, 2, 0}));
    // The first record always loads its ad-gif, whatever y says.
    t.lod[0].strips = {strip(-125, -128, 5), strip(0, 0, 0)};
    CHECK((ad_gifs_of(t) == std::vector<u16>{1}));
    // A load past the ad-gifs, or off a record boundary, is refused.
    t.lod[0].strips = {strip(-125, 0, 15), strip(0, 0, 0)};
    CHECK(throws([&] { tfrag_triangles(t, 0); }));
    t.lod[0].strips = {strip(-125, 0, 5), strip(-125, -128, 7), strip(0, 0, 0)};
    CHECK(throws([&] { tfrag_triangles(t, 0); }));
}

// Checks that a texture sphere's w word packs its radius, paging distance and texture index.
void texture_spheres() {
    Tfrag t;

    t.mspheres = {{1.0f, 2.0f, 3.0f, ps2::to_float(0x2aff'0c00)}};
    const auto s = t.texture_spheres();

    CHECK(s.size() == 1);
    CHECK((s[0] == TfragTextureSphere{{1, 2, 3}, 0x0c00, 0xff, 0x2a}));
}

// Checks the LOD distances and thresholds of a block, the draw mode at each distance, and the
// morph weights.
void level_of_detail() {
    TfragBlockHeader bh;

    bh.table_offset = 0x10;
    bh.tfrag_count = 1;
    bh.lod_base = 12.0f;
    CHECK((bh.lod_distances() == std::array<f32, 3>{72, 48, 24}));
    const auto th = bh.lod_thresholds_raw();

    CHECK((th == std::array<s32, 3>{73728, 49152, 24576}));
    Tfrag t;

    t.header.bsphere = {0, 0, 0, 4096};
    // Returns the draw mode at `d` units of 1024.
    auto mode = [&](f32 d) {
        return t.draw_mode(d * 1024.0f, th);
    };
    CHECK(mode(10) == TfragDrawMode::Lod0);
    CHECK(mode(22) == TfragDrawMode::Lod0Morph);
    CHECK(mode(40) == TfragDrawMode::Lod0Morph);
    CHECK(mode(46) == TfragDrawMode::Lod0Collapse);
    CHECK(mode(60) == TfragDrawMode::Lod1Morph);
    CHECK(mode(70) == TfragDrawMode::Lod1Collapse);
    CHECK(mode(80) == TfragDrawMode::Lod2);
    CHECK(static_cast<u8>(TfragDrawMode::Lod1Collapse) == 8);
    CHECK(tfrag_draw_lod(TfragDrawMode::Lod0Collapse) == 0);
    t.header.base_only = 1;
    CHECK(t.draw_mode(10240.0f, th) == TfragDrawMode::Lod2);
    const auto d = bh.lod_distances();

    CHECK(tfrag_morph_weight(TfragMorphTier::Lod01, 48, d) == 0.0f);
    CHECK(tfrag_morph_weight(TfragMorphTier::Lod01, 60, d) == 0.5f);
    CHECK(tfrag_morph_weight(TfragMorphTier::Lod01, 90, d) == 1.0f);
    CHECK(tfrag_morph_weight(TfragMorphTier::Lod0, 30, d) == 0.25f);
    CHECK(tfrag_collapse_distance(TfragMorphTier::Lod0, d) == 48.0f);
}

// Checks the morph parents and LOD links of each vertex info.
void lod_links() {
    // Positions 0..3 common, 3..5 LOD-01, 5 LOD-0. Vertex infos 0..3 common,
    // 3..5 LOD-01 morphing + 5 extra, 6 LOD-0 morphing + 7 extra.
    // Returns a vertex info of second parent `p2` and own position `own`, both stored doubled.
    auto vi = [](s16 p2, s16 own) {
        return TfragVertexInfo{0, 0, static_cast<s16>(p2 * 2), static_cast<s16>(own * 2)};
    };
    Tfrag t;

    t.positions.resize(6);
    t.vertex_info =
        {vi(0, 0), vi(0, 1), vi(0, 2), vi(1, 3), vi(2, 4), vi(0, 3), vi(4, 5), vi(3, 5)};
    t.vinfo_common = 3;
    t.vinfo_lod01 = 3;
    t.vinfo_lod0 = 2;
    t.parent_indices_lod01 = {0, 1, 0, 0};
    t.unk_indices_2_lod01 = {2, 0, 0, 0};
    t.parent_indices_lod0 = {3, 0, 0, 0};
    t.unk_indices_2_lod0 = {4, 0, 0, 0};
    t.vu.positions_lod_01_count = 2;
    t.vu.unk_06 = 1;
    t.vu.positions_lod_0_count = 1;
    t.vu.unk_0a = 1;
    using Pair = std::pair<std::size_t, std::size_t>;
    CHECK(!t.morph_parents(2));
    CHECK(t.morph_parents(3) == Pair(0, 1));
    CHECK(t.morph_parents(4) == Pair(1, 2));
    CHECK(!t.morph_parents(5));  // extra: collapses only
    CHECK((t.lod_link(5) == TfragLodLink{TfragMorphTier::Lod01, false, 3, 2, 2, 0}));
    CHECK((t.lod_link(6) == TfragLodLink{TfragMorphTier::Lod0, true, 5, 3, 3, 4}));
    const auto l7 = t.lod_link(7);

    CHECK(l7 && l7->parent1_vinfo == 4 && l7->parent1_position == 4 && l7->parent2_position == 3);
    CHECK(!t.lod_link(8));
}

// Checks the PS2 float model: the adder's dropped bits, truncated products, square root, division,
// fixed point and the clamp at the largest float.
void ps2_arithmetic() {
    CHECK(
        ps2::add(fb(65536.0f), fb(0.5f / 128.0f * 1.999f)) == fb(65536.0f)
    );  // below the 1/128 grid
    CHECK(ps2::add(fb(65536.0f), fb(1.0f)) == fb(65537.0f));
    CHECK(ps2::mul(fb(1.0f), fb(0.3f)) == fb(0.3f));
    CHECK(ps2::mul(0x3f80'0003, 0x3fc0'0001) == 0x3fc0'0005);  // truncated; IEEE nearest gives ..06
    CHECK(ps2::add(fb(1.0f), fb(-1.0f)) == 0);
    CHECK(ps2::add(fb(1.0f), fb(1e-10f)) == fb(1.0f));
    // The adder drops the smaller operand's bits below half an ULP first.
    CHECK(ps2::add(fb(1.0f), fb(-1.5f * std::ldexp(1.0f, -24))) == 0x3f7f'ffff);
    CHECK(ps2::sqrt(fb(4.0f)) == fb(2.0f));
    CHECK(ps2::sqrt(fb(2.0f)) == 0x3fb5'04f3);
    CHECK(ps2::div(fb(1.0f), fb(4.0f)) == fb(0.25f));
    CHECK(ps2::div(fb(1.0f), fb(3.0f)) == 0x3eaa'aaaa);
    CHECK(ps2::itof12(0x800) == fb(0.5f));
    CHECK(ps2::itof12(-4096 * 3) == fb(-3.0f));
    CHECK(ps2::mul(fb(1e30f), fb(1e30f)) == ps2::kMax);
}

// Returns a normal table of 256 angles round the circle, exact at three quarter turns.
NormalTable test_table() {
    NormalTable t;

    // Entry i is the angle i / 256 of a turn.
    for (std::size_t i = 0; i < 256; ++i) {
        const double a = static_cast<double>(i) * 2 * std::numbers::pi / 256.0;

        t.entries[i] = {fb(static_cast<f32>(std::cos(a))), fb(static_cast<f32>(std::sin(a)))};
    }

    // The quarter turns the tests use, exact.
    t.entries[0] = {fb(1.0f), 0};
    t.entries[64] = {0, fb(1.0f)};
    t.entries[192] = {0, fb(-1.0f)};

    return t;
}

// Checks the stored normals of three directions and the unpack of a 5-bit colour.
void normals() {
    const NormalTable t = test_table();
    // Elevation 64 = straight up: the stored normal is its negation.
    const ps2::V4 up = tfrag_stored_normal(t, 0, 64);

    CHECK(up[0] == 0 && up[1] == 0 && up[2] == fb(-1.0f));
    const ps2::V4 x = tfrag_stored_normal(t, 0, 0);

    CHECK(x[0] == fb(-1.0f) && x[1] == 0 && x[2] == 0);
    const ps2::V4 down = tfrag_stored_normal(t, 64, 192);

    CHECK(down[0] == 0 && down[1] == 0 && down[2] == fb(1.0f));
    CHECK((pext5(0x8000 | 31 | 16 << 5 | 1 << 10) == std::array<u8, 4>{248, 128, 8, 128}));
}

// Checks a vertex lit by one light set: facing up, facing sideways, saturated, and cross-faded.
void one_light() {
    const NormalTable t = test_table();
    LightBank bank;

    // A sun straight down, colour (1, 0.5, 0.25); a back light along +X, w = -0.5.
    bank.sets[2] =
        {{1.0f, 0.5f, 0.25f, 0}, {0, 0, -1, 0}, {0.25f, 0.25f, 0.25f, -0.5f}, {1, 0, 0, 0}};
    // Up-facing, base colour (40, 48, 56), the alpha bit set.
    const TfragLight l{0, 0, 64, static_cast<u16>(0x8000 | 5 | 6 << 5 | 7 << 10), 2};

    CHECK((light_tfrag_vertex(bank, t, l) == std::array<u8, 4>{168, 112, 88, 128}));
    TfragLight facing = l;

    facing.elevation = 0;
    CHECK((light_tfrag_vertex(bank, t, facing) == std::array<u8, 4>{56, 64, 72, 128}));
    TfragLight hot = l;

    hot.color = 0x8000 | 31;
    CHECK(light_tfrag_vertex(bank, t, hot)[0] == 255);
    // Half way between set 2 and an empty set 3.
    TfragLight blend = l;

    blend.light_select = 0x80 << 8 | 3 << 4 | 2;
    CHECK((light_tfrag_vertex(bank, t, blend) == std::array<u8, 4>{104, 80, 72, 128}));
}

// Checks a point light within its radius and one out of reach.
void point_light() {
    const PointLight pl{{1, 1, 1, 0}, {0, 0, 8, 16}};
    const ps2::V4 up = {0, 0, fb(-1.0f), 0};

    // 8 below the light, radius 16: d = 0.5, +64.
    CHECK(
        (light_tfrag_point(pl, {0, 0, 0}, {0, 0, 0}, up, {10, 20, 30, 128})
         == std::array<u8, 4>{74, 84, 94, 128})
    );
    const PointLight far{{1, 1, 1, 0}, {0, 0, 30, 16}};

    CHECK(!light_tfrag_point(far, {0, 0, 0}, {0, 0, 0}, up, {10, 20, 30, 128}));
}

// The tests below pin today's behaviour of parse_tfrags, the VIF list walk, lod_link,
// tfrag_triangles and light_tfrag before a refactor splits them; their expected values come from
// a run of today's code.

// The VIF unpack commands the lists use: V4_32, V4_16, V3_16, V4_8, and V2_32, which no list has.
// NOLINTBEGIN(readability-identifier-naming): the VIF formats keep their names (8.1)
constexpr u8 kV4_32 = 0x6c;
constexpr u8 kV4_16 = 0x6d;
constexpr u8 kV3_16 = 0x69;
constexpr u8 kV4_8 = 0x6e;
constexpr u8 kV2_32 = 0x64;
// NOLINTEND(readability-identifier-naming)
// The IMM bit of an unpack that marks its data unsigned.
constexpr u16 kUsn = 0x4000;

// Appends one VIF unpack of `num` elements to VU address `imm`, with `data` padded to a word.
void unpack(ByteWriter& w, u8 cmd, u8 num, u16 imm, std::span<const u8> data) {
    w.put(static_cast<u32>(cmd) << 24 | u32{num} << 16 | imm);
    w.put_bytes(data);
    w.pad_to(4);
}

// Appends a VIF unpack of `num` elements of the bytes of `value`.
template <typename T>
void unpack_of(ByteWriter& w, u8 cmd, u8 num, u16 imm, const T& value) {
    std::vector<u8> b(sizeof(T));

    std::memcpy(b.data(), &value, sizeof(T));
    unpack(w, cmd, num, imm, b);
}

// Appends a STROW code and its row.
void strow(ByteWriter& w, std::array<s32, 4> row) {
    w.put(u32{vif::kStrow} << 24);
    w.put(row);
}

// The VU header the test lists share: 3 common positions, one LOD-01 and one LOD-0 position, one
// extra entry in each refining tier, and an address for each array.
TfragVuHeader test_vu() {
    TfragVuHeader vu;

    vu.positions_common_count = 3;
    vu.positions_lod_01_count = 1;
    vu.unk_06 = 1;
    vu.positions_lod_0_count = 1;
    vu.unk_0a = 1;
    vu.positions_common_addr = 0x10;
    vu.vertex_info_common_addr = 0x20;
    vu.vertex_info_lod_01_addr = 0x30;
    vu.vertex_info_lod_0_addr = 0x40;
    vu.indices_addr = 0x50;
    vu.parent_indices_lod_01_addr = 0x60;
    vu.unk_indices_2_lod_01_addr = 0x68;
    vu.parent_indices_lod_0_addr = 0x70;
    vu.unk_indices_2_lod_0_addr = 0x78;
    vu.strips_addr = 0x80;

    return vu;
}

// Appends a strip list of `strips` and its index bytes.
void strip_list(ByteWriter& w, std::vector<TfragStrip> strips, std::array<u8, 4> indices) {
    std::vector<u8> b(strips.size() * sizeof(TfragStrip));

    std::memcpy(b.data(), strips.data(), b.size());
    unpack(w, kV4_8, static_cast<u8>(strips.size()), 0x80, b);
    unpack(w, kV4_8, 1, 0x50, indices);
}

// The five VIF lists of a tfrag, in the order they sit in its data.
struct TfragLists {
    std::vector<u8> lod2;    // the LOD-2 strips
    std::vector<u8> common;  // the VU header, ad-gifs and common vertices
    std::vector<u8> lod1;    // the LOD-1 strips
    std::vector<u8> lod01;   // the LOD-01 parents, vertex infos and position
    std::vector<u8> lod0;    // the LOD-0 position, strips, parents and vertex infos
};

// The lists of a well-formed tfrag; `origin_row` adds the STROW row that gives the origin.
TfragLists test_lists(bool origin_row) {
    TfragLists l;
    ByteWriter w;

    strip_list(w, {strip(-125, 0, 0), strip(0, 0, 0)}, {0, 1, 2, 0});
    l.lod2 = w.bytes();

    w = {};
    unpack_of(w, kV4_16, 5, kUsn, test_vu());
    // The UV bias and the vertex-info base are never the origin.
    strow(w, {0x4500'0000, 0, 0, 0});
    strow(w, {0x20, 0, 0, 0});

    // The origin row is optional.
    if (origin_row) {
        strow(w, {100, 200, 300, 0});
    }

    unpack(w, kV4_32, 5, 0x90, std::vector<u8>(sizeof(TfragAdGifs)));
    const std::array<TfragPosition, 3> common_pos{{{1, 2, 3}, {4, 5, 6}, {7, 8, 9}}};

    unpack_of(w, kV3_16, 3, 0x10, common_pos);
    unpack_of(w, kV4_16, 3, 0x20, std::array<TfragVertexInfo, 3>{});
    l.common = w.bytes();

    w = {};
    strip_list(w, {strip(-124, 0, 0), strip(0, 0, 0)}, {0, 1, 2, 1});
    l.lod1 = w.bytes();

    w = {};
    unpack(w, kV4_8, 1, 0x60, std::array<u8, 4>{2, 0, 0, 0});
    unpack(w, kV4_8, 1, 0x68, std::array<u8, 4>{1, 0, 0, 0});
    unpack_of(w, kV4_16, 2, 0x30, std::array<TfragVertexInfo, 2>{});
    unpack_of(w, kV3_16, 1, 0x16, TfragPosition{10, 11, 12});
    l.lod01 = w.bytes();

    w = {};
    unpack_of(w, kV3_16, 1, 0x18, TfragPosition{13, 14, 15});
    strip_list(w, {strip(-125, 0, 0), strip(0, 0, 0)}, {2, 3, 4, 0});
    unpack(w, kV4_8, 1, 0x70, std::array<u8, 4>{3, 0, 0, 0});
    unpack(w, kV4_8, 1, 0x78, std::array<u8, 4>{4, 0, 0, 0});
    unpack_of(w, kV4_16, 2, 0x40, std::array<TfragVertexInfo, 2>{});
    l.lod0 = w.bytes();

    return l;
}

// A tfrags block of one tfrag with the given lists, 2 RGBA quadwords, 5 lights, one sphere and the
// light record's origin (7, 8, 9).
std::vector<u8> tfrag_block(TfragLists lists) {
    const std::size_t base = 0x50;
    ByteWriter d;
    TfragHeader h;

    auto list = [&](std::vector<u8>& bytes) {
        const auto at = static_cast<u16>(d.size());
        d.put_bytes(bytes);
        d.pad_to(16);
        return at;
    };
    h.lod_2_ofs = list(lists.lod2);
    h.shared_ofs = list(lists.common);
    h.lod_1_ofs = list(lists.lod1);
    h.lod_0_ofs = list(lists.lod01);
    h.lod_1_size = static_cast<u8>((d.size() - h.shared_ofs) / 16);
    list(lists.lod0);
    h.rgba_ofs = static_cast<u16>(d.size());
    h.rgba_size = 2;

    // Eight colours, each its index.
    for (u8 i = 0; i < 8; ++i) {
        d.put(TfragRgba{i, i, i, 128});
    }

    h.light_ofs = static_cast<u16>(d.size());
    h.vert_count = 5;
    d.put(std::array<s32, 4>{7, 8, 9, 0});

    // One light per position.
    for (u16 i = 0; i < 5; ++i) {
        d.put(TfragLight{i, 0, 64, 0, 0});
    }

    h.msphere_ofs = static_cast<u16>(d.size());
    h.msphere_count = 1;
    d.put(std::array<f32, 4>{1, 2, 3, 4});
    h.cube_ofs = static_cast<u16>(d.size());
    d.put(std::array<std::array<s16, 4>, 8>{});
    h.data = static_cast<s32>(base - 0x10);

    ByteWriter w;

    w.put(TfragBlockHeader{0x10, 1, 0, 0});
    w.put(h);
    w.put_bytes(d.bytes());

    return w.bytes();
}

// Parsing a tfrag replays its five lists: the VU header, the tiers of positions and vertex infos,
// each LOD's strips, the parent lists, and the origin from the STROW row.
void test_a_tfrag_block_replays_its_lists() {
    const auto tfrags = parse_tfrags(tfrag_block(test_lists(true)));

    CHECK(tfrags.size() == 1);

    // Without the tfrag the rest cannot be checked.
    if (tfrags.size() != 1) {
        return;
    }

    const Tfrag& t = tfrags[0];

    CHECK(t.vu.strips_addr == 0x80 && t.vu.positions_lod_0_count == 1);
    CHECK(t.positions.size() == 5 && t.positions[3].x == 10 && t.positions[4].x == 13);
    CHECK(t.positions_common == 3 && t.positions_lod01 == 1 && t.positions_lod0 == 1);
    CHECK(t.vertex_info.size() == 7);
    CHECK(t.vinfo_common == 3 && t.vinfo_lod01 == 2 && t.vinfo_lod0 == 2);
    CHECK(t.ad_gifs.size() == 1);
    CHECK((t.parent_indices_lod01 == std::vector<u8>{2, 0, 0, 0}));
    CHECK((t.unk_indices_2_lod01 == std::vector<u8>{1, 0, 0, 0}));
    CHECK((t.parent_indices_lod0 == std::vector<u8>{3, 0, 0, 0}));
    CHECK((t.unk_indices_2_lod0 == std::vector<u8>{4, 0, 0, 0}));
    CHECK(t.lod[2].strips.size() == 2 && (t.lod[2].indices == std::vector<u8>{0, 1, 2, 0}));
    CHECK((t.lod[1].indices == std::vector<u8>{0, 1, 2, 1}));
    CHECK((t.lod[0].indices == std::vector<u8>{2, 3, 4, 0}));
    CHECK((t.origin == std::array<s32, 4>{100, 200, 300, 0}));
    CHECK(t.rgba.size() == 8 && t.lights.size() == 5 && t.lights[4].position_offset == 4);
    CHECK(t.mspheres.size() == 1 && t.mspheres[0][3] == 4.0f);
}

// Without a STROW origin row the origin comes from the light record, and an empty LOD-2 list
// leaves LOD 2 without strips.
void test_without_an_origin_row_the_light_record_gives_it() {
    TfragLists lists = test_lists(false);

    lists.lod2.clear();
    const auto tfrags = parse_tfrags(tfrag_block(lists));

    CHECK(tfrags.size() == 1);

    // Only a parsed tfrag can be read.
    if (tfrags.size() == 1) {
        CHECK((tfrags[0].origin == std::array<s32, 4>{7, 8, 9, 0}));
        CHECK(tfrags[0].lod[2].strips.empty() && tfrags[0].lod[2].indices.empty());
    }
}

// A V4_8 unpack to an address no array has, or an unpack format a list never uses, is refused.
void test_an_unknown_unpack_is_refused() {
    TfragLists stray = test_lists(true);
    ByteWriter w;

    unpack(w, kV4_8, 1, 0x99, std::array<u8, 4>{});
    stray.lod0.insert(stray.lod0.end(), w.bytes().begin(), w.bytes().end());
    CHECK(throws([&] { parse_tfrags(tfrag_block(stray)); }));

    TfragLists format = test_lists(true);

    w = {};
    unpack(w, kV2_32, 1, 0x10, std::array<u8, 8>{});
    format.lod0.insert(format.lod0.end(), w.bytes().begin(), w.bytes().end());
    CHECK(throws([&] { parse_tfrags(tfrag_block(format)); }));
}

// A parent list whose count in the VU header is zero is not matched, so its unpack is refused.
void test_a_parent_list_the_header_counts_as_empty_is_refused() {
    TfragLists lists = test_lists(true);
    TfragVuHeader vu = test_vu();

    vu.positions_lod_01_count = 0;
    ByteWriter w;

    unpack_of(w, kV4_16, 5, kUsn, vu);
    std::memcpy(lists.common.data(), w.bytes().data(), w.size());
    CHECK(throws([&] { parse_tfrags(tfrag_block(lists)); }));
}

// A block header with a negative or huge count or a table inside the header, a data offset before
// the block, or a list that ends before it starts is refused.
void test_a_bad_tfrag_block_header_is_refused() {
    const auto good = tfrag_block(test_lists(true));

    auto with = [&](std::size_t at, auto value) {
        std::vector<u8> b = good;
        std::memcpy(b.data() + at, &value, sizeof(value));
        return b;
    };
    CHECK(throws([&] { parse_tfrags(with(4, s32{-1})); }));
    CHECK(throws([&] { parse_tfrags(with(4, s32{100'001})); }));
    CHECK(throws([&] { parse_tfrags(with(0, s32{8})); }));
    CHECK(throws([&] { parse_tfrags(with(0x10 + 0x10, s32{-0x20})); }));
    CHECK(throws([&] { parse_tfrags(with(0x10 + 0x18, u16{0})); }));
    CHECK(parse_tfrags(with(4, s32{0})).empty());
}

// The Tfrag of lod_links: vertex infos 0..3 common, 3..5 LOD-01 morphing + 5 extra, 6 LOD-0
// morphing + 7 extra.
Tfrag link_tfrag() {
    auto vi = [](s16 p2, s16 own) {
        return TfragVertexInfo{0, 0, static_cast<s16>(p2 * 2), static_cast<s16>(own * 2)};
    };
    Tfrag t;

    t.positions.resize(6);
    t.vertex_info =
        {vi(0, 0), vi(0, 1), vi(0, 2), vi(1, 3), vi(2, 4), vi(0, 3), vi(4, 5), vi(3, 5)};
    t.vinfo_common = 3;
    t.vinfo_lod01 = 3;
    t.vinfo_lod0 = 2;
    t.parent_indices_lod01 = {0, 1, 0, 0};
    t.unk_indices_2_lod01 = {2, 0, 0, 0};
    t.parent_indices_lod0 = {3, 0, 0, 0};
    t.unk_indices_2_lod0 = {4, 0, 0, 0};
    t.vu.positions_lod_01_count = 2;
    t.vu.unk_06 = 1;
    t.vu.positions_lod_0_count = 1;
    t.vu.unk_0a = 1;

    return t;
}

// A truncated parent list, counts past the vertex infos, a parent past them, or any of the three
// positions out of range gives no link.
void test_a_broken_lod_link_is_empty() {
    Tfrag short_list = link_tfrag();

    short_list.parent_indices_lod01 = {0};
    CHECK(!short_list.lod_link(4));

    Tfrag past_infos = link_tfrag();

    past_infos.vertex_info.resize(6);
    CHECK(!past_infos.lod_link(6));

    Tfrag bad_parent = link_tfrag();

    bad_parent.parent_indices_lod01[0] = 8;
    CHECK(!bad_parent.lod_link(3));

    Tfrag own = link_tfrag();

    own.vertex_info[3].vertex = 12;
    CHECK(!own.lod_link(3));

    Tfrag parent1 = link_tfrag();

    parent1.vertex_info[0].vertex = 12;
    CHECK(!parent1.lod_link(3));

    Tfrag parent2 = link_tfrag();

    parent2.vertex_info[3].parent = 12;
    CHECK(!parent2.lod_link(3));
}

// An LOD outside 0..2 or a strip past the index array is refused, and a strip of four vertices
// flips its second triangle.
void test_strips_flip_odd_triangles_and_stay_in_bounds() {
    Tfrag t;

    t.ad_gifs.resize(1);
    t.lod[1].strips = {strip(-124, 0, 0), strip(0, 0, 0)};
    t.lod[1].indices = {10, 11, 12, 13};
    const auto tris = tfrag_triangles(t, 1);

    CHECK(tris.size() == 2);

    // Only a strip of two triangles can be read.
    if (tris.size() == 2) {
        CHECK(tris[0].a == 10 && tris[0].b == 11 && tris[0].c == 12);
        CHECK(tris[1].a == 12 && tris[1].b == 11 && tris[1].c == 13);
    }

    CHECK(throws([&] { tfrag_triangles(t, -1); }));
    CHECK(throws([&] { tfrag_triangles(t, 3); }));
    t.lod[1].indices.pop_back();
    CHECK(throws([&] { tfrag_triangles(t, 1); }));
}

// A tfrag lit by set 2 under the sun of one_light, with three colours, two lights and one position.
Tfrag lit_tfrag(u8 dir_lights_one) {
    Tfrag t;

    t.header.vert_count = 3;
    t.header.dir_lights_one = dir_lights_one;
    t.rgba = {{1, 2, 3, 4}, {5, 6, 7, 8}, {9, 10, 11, 12}};
    t.lights =
        {{0, 0, 64, static_cast<u16>(0x8000 | 5 | 6 << 5 | 7 << 10), 2},
         {0, 0, 64, static_cast<u16>(0x8000 | 5 | 6 << 5 | 7 << 10), 3}};
    t.positions = {{0, 0, 0}};

    return t;
}

// The sun bank of one_light, in set 2.
LightBank sun_bank() {
    LightBank bank;

    bank.sets[2] =
        {{1.0f, 0.5f, 0.25f, 0}, {0, 0, -1, 0}, {0.25f, 0.25f, 0.25f, -0.5f}, {1, 0, 0, 0}};
    return bank;
}

// Each vertex is lit by its own set, or by the header's one set for the whole tfrag; colours past
// the lights keep their stored values.
void test_light_tfrag_lights_each_vertex_by_its_set() {
    const NormalTable table = test_table();
    const auto own = light_tfrag(lit_tfrag(0xff), sun_bank(), table);

    CHECK(own.size() == 3);

    // Only the three colours can be read.
    if (own.size() == 3) {
        CHECK(own[0].r == 168 && own[0].g == 112 && own[0].b == 88 && own[0].a == 128);
        CHECK(own[1].r == 40 && own[1].g == 48 && own[1].b == 56 && own[1].a == 128);
        CHECK(own[2].r == 9 && own[2].a == 12);
    }

    const auto one = light_tfrag(lit_tfrag(2), sun_bank(), table);

    CHECK(one.size() == 3 && one[1].r == 168 && one[1].g == 112 && one[1].b == 88);
}

// Point lights add to the directional colour, a slot listed twice adding twice and one out of reach
// nothing; a vertex past the positions sits at the origin, and points without a bank change nothing.
void test_point_lights_refine_the_tfrag() {
    const NormalTable table = test_table();
    PointLightBank slots{};

    slots[1] = {{1, 1, 1, 0}, {0, 0, 8, 16}};
    slots[2] = {{1, 1, 1, 0}, {0, 0, 30, 16}};
    const TfragPointLights points{&slots, 0xf211, {0, 0, 0, 0}};
    const auto lit = light_tfrag(lit_tfrag(0xff), sun_bank(), table, points);

    CHECK(lit.size() == 3);

    // Only the three colours can be read.
    if (lit.size() == 3) {
        CHECK(lit[0].r == 255 && lit[0].g == 240 && lit[0].b == 216);
        CHECK(lit[1].r == 168 && lit[1].g == 176 && lit[1].b == 184);
        CHECK(lit[2].r == 9);
    }

    const TfragPointLights none{nullptr, 0xff11, {0, 0, 0, 0}};
    const auto dark = light_tfrag(lit_tfrag(0xff), sun_bank(), table, none);

    CHECK(dark.size() == 3 && dark[0].r == 168 && dark[1].r == 40);
}

}  // namespace

// Runs each check and reports the failures to CTest.
int main() {
    ad_gif_fields();
    gs_registers();
    strips_switch_textures();
    texture_spheres();
    level_of_detail();
    lod_links();
    ps2_arithmetic();
    normals();
    one_light();
    point_light();
    test_a_tfrag_block_replays_its_lists();
    test_without_an_origin_row_the_light_record_gives_it();
    test_an_unknown_unpack_is_refused();
    test_a_parent_list_the_header_counts_as_empty_is_refused();
    test_a_bad_tfrag_block_header_is_refused();
    test_a_broken_lod_link_is_empty();
    test_strips_flip_odd_triangles_and_stay_in_bounds();
    test_light_tfrag_lights_each_vertex_by_its_set();
    test_point_lights_refine_the_tfrag();

    return openrac::test::result();
}
