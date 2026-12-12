// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), the unit tests of
// crates/rc-formats/src/tie_light.rs, sky.rs and moby.rs: ISC License, Copyright (c)
// 2026 ReRAC contributors.
//
// Tie instance lighting, the sky's shells and textures, and moby classes
// (normals, the vertex cache, the VU0 skinning slots, the index stream).

#include <cmath>
#include <cstring>
#include <span>

#include "assets/geometry/mesh.h"
#include "assets/geometry/moby.h"
#include "assets/geometry/sky.h"
#include "assets/geometry/tie_lighting.h"
#include "common/ps2_float.h"
#include "tests/check.h"

using namespace openrac::assets;
using namespace openrac::assets::rac1;
namespace ps2 = openrac::ps2;

namespace {

// A colour as red, green, blue and alpha bytes.
using Rgba = std::array<u8, 4>;

// Returns the bits of `x` as the PS2 holds the float.
u32 fb(f32 x) {
    return ps2::bits(x);
}

// Returns whether `f` throws an AssetError.
template <typename F>
bool throws(F&& f) {
    // Only an AssetError counts; anything else fails the test.
    try {
        f();
    } catch (const AssetError&) {
        return true;
    }

    return false;
}

// ---- tie lighting ----

// Returns a tie class of unit scale whose first normals are `normals`, the rest of its 64 zero.
TieClass class_with_normals(std::initializer_list<std::array<s16, 4>> normals) {
    TieClass c;

    c.header.scale = 1.0f;
    c.normals.assign(64, {0, 0, 0, 0});
    std::size_t i = 0;

    // From slot 0 up.
    for (const auto& n : normals) {
        c.normals[i++] = n;
    }

    return c;
}

// Returns a tie instance with matrix `m`, light set selection `select` and every vertex's ambient
// colour `ambient`.
TieInstance tie_instance(const std::array<std::array<f32, 4>, 4>& m, s32 select, u16 ambient) {
    TieInstance inst{};

    inst.matrix = m;
    inst.directional_lights = select;
    inst.ambient_rgbas.fill(ambient);

    return inst;
}

// An unrotated, unscaled instance at (5, 6, 7).
constexpr std::array<std::array<f32, 4>, 4> kAtFiveSixSeven = {{
    {1, 0, 0, 0},
    {0, 1, 0, 0},
    {0, 0, 1, 0},
    {5, 6, 7, 0.01f},
}};

// Returns a light bank whose set 2 holds two directional lights, A and B.
LightBank sun_bank() {
    LightBank bank;

    // A straight down, colour (1, 0.5, 0.25); B along +X, grey 0.25, back factor -0.5.
    bank.sets[2] =
        {{1.0f, 0.5f, 0.25f, 0}, {0, 0, -1, 0}, {0.25f, 0.25f, 0.25f, -0.5f}, {1, 0, 0, 0}};
    bank.count = 3;

    return bank;
}

// An ambient colour of 5, 6 and 7 in five-bit channels.
constexpr u16 kAmbient = 0x8000 | 5 | 6 << 5 | 7 << 10;  // (40, 48, 56), alpha set

// Checks the lit colours of three normals under set 2 at the identity matrix, with and without
// the ambient's alpha bit.
void tie_identity_instance() {
    // Slot 0 faces up, slot 1 faces -X, slot 2 faces +X.
    const TieClass c = class_with_normals({{0, 0, 32767, 0}, {-32767, 0, 0, 0}, {32767, 0, 0, 0}});
    const auto lit = light_tie_instance(c, tie_instance(kAtFiveSixSeven, 2, kAmbient), sun_bank());

    CHECK((lit[0] == Rgba{40 + 127, 48 + 63, 56 + 31, 0x80}));
    CHECK((lit[1] == Rgba{40 + 31, 48 + 31, 56 + 31, 0x80}));
    CHECK((lit[2] == Rgba{40 + 15, 48 + 15, 56 + 15, 0x80}));
    CHECK((lit[3] == Rgba{40, 48, 56, 0x80}));
    const auto no_alpha =
        light_tie_instance(c, tie_instance(kAtFiveSixSeven, 2, 5 | 6 << 5 | 7 << 10), sun_bank());
    CHECK((no_alpha[3] == Rgba{40, 48, 56, 0}));
}

// Checks that a full ambient plus light clamps at 243.
void tie_clamp_is_243() {
    const TieClass c = class_with_normals({{0, 0, 32767, 0}});

    const auto lit = light_tie_instance(
        c, tie_instance(kAtFiveSixSeven, 2, 0x8000 | 31 | 31 << 5 | 31 << 10), sun_bank()
    );
    CHECK((lit[0] == Rgba{243, 243, 243, 0x80}));
}

// Checks that the instance's rotation turns the normals and its scale does not brighten them.
void tie_rotation_not_scale() {
    // Class +X rotated onto world +Z with scale 3.
    const TieClass c = class_with_normals({{32767, 0, 0, 0}});

    const std::array<std::array<f32, 4>, 4> m = {
        {{0, 0, 3, 0}, {0, 3, 0, 0}, {-3, 0, 0, 0}, {0, 0, 0, 0.01f}}
    };
    const TieInstance inst = tie_instance(m, 2, 0x8000);

    CHECK((light_tie_instance(c, inst, sun_bank())[0] == Rgba{127, 63, 31, 0x80}));
    // Through the PS2's unit column: 3 * trunc(1/3) is one ULP below 1.0.
    const InstanceLightRegs regs = tie_light_regs(c, inst, sun_bank());

    CHECK(regs.rows[0][0] == 0x3f7f'ffff);
    CHECK((regs.back == std::array<u32, 3>{0, fb(-0.5f), 0}));
}

// Checks a blend of two light sets and a selection of a set the bank does not have.
void tie_blended_and_unused_sets() {
    const TieClass c = class_with_normals({{0, 0, 32767, 0}});

    const auto blended = light_tie_instance(
        c, tie_instance(kAtFiveSixSeven, 0x80 << 8 | 3 << 4 | 2, kAmbient), sun_bank()
    );
    CHECK((blended[0] == Rgba{40 + 63, 48 + 31, 56 + 15, 0x80}));
    const auto unused =
        light_tie_instance(c, tie_instance(kAtFiveSixSeven, 15, kAmbient), sun_bank());
    CHECK((unused[0] == Rgba{40, 48, 56, 0x80}));
}

// Checks the point lights in range of the instance, one out of range, and none selected.
void tie_point_lights() {
    TieClass c = class_with_normals({{0, 0, 32767, 0}});

    c.header.bsphere = {0, 0, 0, 1};
    const TieInstance inst = tie_instance(kAtFiveSixSeven, 15, 0x8000);

    CHECK((tie_instance_centre(c, inst) == std::array<f32, 4>{5, 6, 7, 1}));
    PointLightBank points{};

    points[3] = {{1, 1, 1, 0}, {5, 6, 15, 16}};
    points[4] = {{1, 0, 0, 0}, {5, 6, 40, 16}};  // out of range
    const TiePointLights list{&points, 0xff43};
    const InstanceLightRegs regs = tie_light_regs(c, inst, LightBank{}, list);

    CHECK((regs.colors[2] == ps2::V4{fb(0.5f), fb(0.5f), fb(0.5f), 0}));
    CHECK(regs.rows[0][2] == 0 && regs.rows[1][2] == 0 && regs.rows[2][2] == fb(1.0f));
    CHECK((light_tie_instance(c, inst, LightBank{}, list)[0] == Rgba{63, 63, 63, 0x80}));
    const TiePointLights none{&points, 0xffff};

    CHECK((light_tie_instance(c, inst, LightBank{}, none)[0] == Rgba{0, 0, 0, 0x80}));
}

// The test below pins today's behaviour of tie_light_regs before a refactor splits it; its
// expected values come from a run of today's code.

// Point lights without a bank add nothing.
void test_tie_point_lights_need_a_bank() {
    TieClass c = class_with_normals({{0, 0, 32767, 0}});

    c.header.bsphere = {0, 0, 0, 1};
    const TieInstance inst = tie_instance(kAtFiveSixSeven, 15, 0x8000);
    const TiePointLights list{nullptr, 0xff43};

    CHECK((light_tie_instance(c, inst, LightBank{}, list)[0] == Rgba{0, 0, 0, 0x80}));
}

// ---- the sky ----

// Copies `v` into `b` at byte `at`.
template <typename T>
void put(std::vector<u8>& b, std::size_t at, const T& v) {
    std::memcpy(b.data() + at, &v, sizeof(T));
}

// One shell to write.
struct ShellSpec {
    std::size_t at;                          // The shell's header offset.
    s32 flags;                               // Its flags; non-zero is gouraud.
    std::size_t data;                        // Its cluster's data offset.
    std::array<u32, 3> attrs;                // Each vertex's ST or colour word.
    std::array<std::array<u8, 4>, 2> faces;  // Its two triangles.
};

// Writes shell `s` into `b`: one cluster of the three vertices `verts` and two triangles.
void put_sky_shell(std::vector<u8>& b, const ShellSpec& s, const std::array<SkyVertex, 3>& verts) {
    put<s32>(b, s.at, 1);
    put<s32>(b, s.at + 4, s.flags);
    SkyClusterHeader ch;

    ch.bsphere = {0, 0, 0, 100};
    ch.data = static_cast<s32>(s.data);
    ch.vertex_count = 3;
    ch.tri_count = 2;
    ch.st_offset = 0x18;
    ch.tri_offset = 0x24;
    ch.data_size = 0x30;
    put(b, s.at + 0x10, ch);

    // The vertices, then their attribute words.
    for (std::size_t i = 0; i < 3; ++i) {
        put(b, s.data + 8 * i, verts[i]);
        put(b, s.data + 0x18 + 4 * i, s.attrs[i]);
    }

    // The triangles after the attributes.
    for (std::size_t i = 0; i < 2; ++i) {
        put(b, s.data + 0x24 + 4 * i, s.faces[i]);
    }
}

// One 2x2 texture, a textured shell and a gouraud shell of one cluster each.
std::vector<u8> sky_block(s32 textured_flags) {
    std::vector<u8> b(0x900, 0);
    SkyHeader h;

    h.shell_count = 2;
    h.texture_count = 1;
    h.texture_defs = 0x40;
    h.texture_data = 0x400;
    h.shells[0] = 0x100;
    h.shells[1] = 0x200;
    put(b, 0, h);
    put(b, 0x40, SkyTextureDef{0, 0x400, 2, 2});

    // CLUT at 0x400: entry j = (j, 0, 0, 0x80). Pixels at 0x800.
    for (std::size_t j = 0; j < 256; ++j) {
        b[0x400 + 4 * j] = static_cast<u8>(j);
        b[0x400 + 4 * j + 3] = 0x80;
    }

    b[0x800] = 0;
    b[0x801] = 1;
    b[0x802] = 16;
    b[0x803] = 8;
    const std::array<SkyVertex, 3> verts =
        {SkyVertex{100, 0, 0, 0x80}, SkyVertex{0, 100, 0, 0x40}, SkyVertex{0, 0, 100, 0}};

    const std::array<ShellSpec, 2> shells = {
        ShellSpec{
            0x100,
            textured_flags,
            0x300,
            {0x1000u << 16, 0x0800, 0xf000'0000},
            {{{0, 1, 2, 0}, {2, 1, 0, 0}}}
        },
        ShellSpec{
            0x200,
            1,
            0x340,
            {0x8011'2233, 0x8044'5566, 0x4000'0000},
            {{{0, 2, 1, 0xff}, {1, 2, 0, 0xff}}}
        },
    };

    // Each shell: one cluster of three vertices and two triangles.
    for (const ShellSpec& s : shells) {
        put_sky_shell(b, s, verts);
    }

    return b;
}

// Checks the textured and gouraud shells' vertices, colours and triangles.
void sky_shells() {
    const auto b = sky_block(0);
    const Sky sky = parse_sky(b);

    CHECK(sky.shells.size() == 2);
    const SkyShell& textured = sky.shells[0];

    CHECK(textured.textured());
    const auto g = sky_gs_vertices(textured, textured.clusters[0]);

    CHECK(g.size() == 6);
    // ST zero-extended: 0xf000 is 15.0, not -1.0.
    CHECK((g[0] == SkyGsVertex{{100, 0, 0}, 0, {0.0f, 1.0f}, {0x80, 0x80, 0x80, 0x80}}));
    CHECK((g[1].st == std::array<f32, 2>{0.5f, 0.0f}) && g[1].rgba[3] == 0x40);
    CHECK((g[2].st == std::array<f32, 2>{0.0f, 15.0f}));
    CHECK((g[3].position == std::array<s16, 3>{0, 0, 100}));
    // Gouraud: the attribute word is the colour; the face's texture byte is ignored.
    const SkyShell& gouraud = sky.shells[1];

    CHECK(!gouraud.textured());
    const auto h = sky_gs_vertices(gouraud, gouraud.clusters[0]);

    CHECK((h[0].rgba == Rgba{0x33, 0x22, 0x11, 0x80}));
    CHECK((h[1].rgba == Rgba{0, 0, 0, 0x40}));
    CHECK(h[1].texture == 0xff && (h[1].st == std::array<f32, 2>{0, 0}));
    // Any non-zero flags word means gouraud.
    const Sky two = parse_sky(sky_block(2));

    CHECK(!two.shells[0].textured());
    CHECK(sky_gs_vertices(two.shells[0], two.shells[0].clusters[0])[0].texture == 0xff);
}

// Checks that the sky's texture is decoded through its palette.
void sky_textures() {
    const auto b = sky_block(0);
    const auto t = decode_sky_textures(b, parse_sky(b));

    CHECK(t.size() == 1);

    // The pixels are compared only when the one texture is there.
    if (t.size() == 1) {
        CHECK(t[0].key() == "sky/00_2x2");
        CHECK(
            (t[0].image.rgba
             == std::vector<u8>{0, 0, 0, 0xff, 1, 0, 0, 0xff, 8, 0, 0, 0xff, 16, 0, 0, 0xff})
        );
    }
}

// Checks that a face index out of range, a missing texture, a cut face array and a shell count
// past the block are refused.
void sky_rejects() {
    auto b = sky_block(0);

    b[0x300 + 0x24] = 3;  // a face index == vertex_count
    CHECK(throws([&] { parse_sky(b); }));
    b = sky_block(0);
    b[0x300 + 0x27] = 1;  // texture 1 of 1
    CHECK(throws([&] { parse_sky(b); }));
    b = sky_block(0);
    b[0x100 + 0x10 + 0x1e] = 0x28;  // data_size cuts the face array
    CHECK(throws([&] { parse_sky(b); }));
    b = sky_block(0);
    b[6] = 9;  // shell_count
    CHECK(throws([&] { parse_sky(b); }));
}

// The tests below pin today's behaviour of parse_sky before a refactor splits it; their expected
// values come from a run of today's code.

// The FX list is read only with both a count and an offset.
void test_the_sky_fx_list_needs_a_count_and_an_offset() {
    auto b = sky_block(0);

    put<s16>(b, 0x0e, 3);
    CHECK(parse_sky(b).fx_list.empty());
    put<s32>(b, 0x18, 0x40);
    CHECK((parse_sky(b).fx_list == std::vector<u8>(b.begin() + 0x40, b.begin() + 0x43)));
}

// A negative shell count, or a cluster count below 0 or above 10000, is refused.
void test_sky_counts_out_of_range_are_refused() {
    auto b = sky_block(0);

    put<s16>(b, 6, -1);
    CHECK(throws([&] { parse_sky(b); }));
    b = sky_block(0);
    put<s32>(b, 0x100, -1);
    CHECK(throws([&] { parse_sky(b); }));
    b = sky_block(0);
    put<s32>(b, 0x100, 10'001);
    CHECK(throws([&] { parse_sky(b); }));
}

// A cluster whose data offset or counts are negative, or whose vertex array starts before its
// data or past data_size, or whose data_size is negative, is refused.
void test_a_sky_cluster_outside_its_data_is_refused() {
    const std::size_t ch = 0x110;

    // Returns whether a block with `value` at byte `at` of the cluster header is refused; called
    // for each case below.
    auto refused = [&](std::size_t at, auto value) {
        auto b = sky_block(0);
        put(b, ch + at, value);
        return throws([&] { parse_sky(b); });
    };
    CHECK(refused(0x10, s32{-1}));
    CHECK(refused(0x14, s16{-1}));
    CHECK(refused(0x16, s16{-1}));
    CHECK(refused(0x18, s16{-1}));
    CHECK(refused(0x18, s16{0x20}));
    CHECK(refused(0x1e, s16{-1}));
}

// ---- moby classes ----

// Returns whether `a` and `b` agree to within float rounding in each axis.
bool close3(const std::array<f32, 3>& a, const std::array<f32, 3>& b) {
    return std::abs(a[0] - b[0]) < 1e-6f && std::abs(a[1] - b[1]) < 1e-6f
           && std::abs(a[2] - b[2]) < 1e-6f;
}

// Checks normals decoded from their two spherical angles.
void moby_normals() {
    CHECK(close3(spherical_normal(0, 0), {1, 0, 0}));
    CHECK(close3(spherical_normal(64, 0), {0, 1, 0}));
    CHECK(close3(spherical_normal(0, 64), {0, 0, 1}));
    CHECK(close3(spherical_normal(128, 0), {-1, 0, 0}));
    CHECK(close3(spherical_normal(192, 0), {0, -1, 0}));
    const f32 h = static_cast<f32>(std::sqrt(0.5));

    CHECK(close3(spherical_normal(32, 32), {0.5f, 0.5f, h}));
    const auto n = spherical_normal(17, 200);

    CHECK(std::abs(n[0] * n[0] + n[1] * n[1] + n[2] * n[2] - 1.0f) < 1e-6f);
}

// Checks the vertex cache's ids, read from the last records and the epilogue.
void moby_vertex_cache() {
    // Ten vertices in the file and one epilogue record: records 7..10 carry
    // the ids of vertices 0..3, the epilogue's bytes 4.. the other six.
    std::vector<std::array<u8, 16>> recs(11);

    // Records 7 to 10 carry an id in their first two bytes, with flag bits above it.
    for (std::size_t i = 7; i < 11; ++i) {
        const auto id = static_cast<u16>((0x100 + i) | 0xfe00);

        std::memcpy(recs[i].data(), &id, 2);
    }

    // The epilogue carries six more ids from byte 4.
    for (std::size_t k = 0; k < 6; ++k) {
        const auto id = static_cast<u16>((0x1f0 + k) | 0x200);

        std::memcpy(recs[10].data() + 4 + 2 * k, &id, 2);
    }

    CHECK(
        (vertex_cache_ids(recs, 10)
         == std::vector<u16>{0x107, 0x108, 0x109, 0x10a, 0x1f0, 0x1f1, 0x1f2, 0x1f3, 0x1f4, 0x1f5})
    );
    CHECK(throws([&] { vertex_cache_ids(std::span(recs).first(8), 8); }));
    CHECK(duplicate_cache_id(0x1ab << 7) == 0x1ab);
    CHECK(duplicate_cache_id(0xffff) == 0x1ff);
}

// Checks the VU0 skinning slots: stored joints, two- and three-way blends, and a single joint.
void moby_slot_machine() {
    Vu0Slots s;

    s.store(0, MobySkin::joint(5));
    s.store(4, MobySkin::joint(9));
    const MobySkin two = s.vertex(MobyVertexKind::TwoWay, {0, 2 << 1, 0, 4, 100, 156, 8, 0x40});

    CHECK((two == MobySkin{2, {5, 9, 0}, {100, 156, 0}}));
    const MobySkin three =
        s.vertex(MobyVertexKind::ThreeWay, {0x77, 8 | 1, 0, 4, 50, 60, 146, 0x44});
    CHECK((three == MobySkin{3, {5, 9, 2}, {50, 60, 146}}));
    CHECK(
        s.vertex(MobyVertexKind::Single, {0, 7 << 1, 0xc, 0xc, 0, 0, 0, 0}) == MobySkin::joint(7)
    );
    CHECK(s.vertex(MobyVertexKind::Single, {0, 0, 0x40, 0xf4, 0, 0, 0, 0}) == two);
    CHECK(throws([&] { s.vertex(MobyVertexKind::TwoWay, {0, 0, 0x40, 0, 128, 128, 0xf4, 0xf4}); }));
    CHECK(throws([&] { s.vertex(MobyVertexKind::Single, {0, 0, 0x80, 0xf4, 0, 0, 0, 0}); }));
    CHECK(throws([&] { s.vertex(MobyVertexKind::Single, {0, 0, 2, 0xf4, 0, 0, 0, 0}); }));
    CHECK(throws([&] { s.vertex(MobyVertexKind::TwoWay, {0, 0, 0, 4, 100, 100, 0xf4, 0xf4}); }));
    CHECK(throws([&] { s.vertex(MobyVertexKind::Single, {0, 0, 0xf4, 0xf4, 0, 0, 0, 0}); }));
    CHECK(metal_skin({3, 4, 5, 1, 0, 0, 0, 0}) == MobySkin::joint(3));
    CHECK((metal_skin({3, 4, 5, 3, 16, 32, 208, 0}) == MobySkin{3, {3, 4, 5}, {16, 32, 208}}));
    CHECK(throws([&] { metal_skin({3, 4, 5, 2, 16, 32, 208, 0}); }));
}

// Returns a packet of `vertices` vertices with the given index bytes, secret indices and texture
// switches, starting on texture 7.
MobyPacket walk_packet(
    std::vector<u8> indices,
    std::vector<u8> secrets,
    std::vector<s32> textures,
    std::size_t vertices
) {
    MobyPacket p;

    p.vertices.resize(vertices);
    p.index_bytes = std::move(indices);
    p.secret_indices = std::move(secrets);
    p.texture_indices = std::move(textures);
    p.initial_texture = 7;

    return p;
}

// Checks the triangles and textures walked out of an index stream, and a packet with no switch.
void moby_index_stream() {
    // 0: texture 3 and secret vertex 2 (no kick); 0x83 no kick; 4 and 5 kick;
    // 0: texture 1 and secret 6; 0x81 no kick; 2 kicks; the trailer 1, 1, 1; 0 ends.
    const auto t = moby_triangles(
        walk_packet({0, 0x83, 4, 5, 0, 0x81, 2, 1, 1, 1, 0, 0}, {0x82, 0x86, 0}, {3, 1}, 6)
    );
    std::vector<std::array<s64, 4>> abc;

    abc.reserve(t.size());

    // Each triangle as its corners and texture, to compare in one check.
    for (const MobyTriangle& tri : t) {
        abc.push_back({tri.a, tri.b, tri.c, tri.texture});
    }

    CHECK((abc == std::vector<std::array<s64, 4>>{{1, 2, 3, 3}, {2, 3, 4, 3}, {5, 0, 1, 1}}));
    // Without a switch the packet keeps the previous packet's texture.
    const auto kept = moby_triangles(walk_packet({0x81, 0x82, 3, 1, 1, 1, 0}, {0}, {}, 3));

    CHECK(
        kept.size() == 1 && kept[0].a == 0 && kept[0].b == 1 && kept[0].c == 2
        && kept[0].texture == 7
    );
    CHECK(throws([&] { moby_triangles(walk_packet({0x81, 0x82, 3, 1, 1, 1}, {0}, {}, 3)); }));
    CHECK(throws([&] { moby_triangles(walk_packet({0x81, 0x82, 4, 1, 1, 1, 0}, {0}, {}, 3)); }));
}

// The tests below pin today's behaviour of the moby index walk and packet reader before a refactor
// splits them; their expected values come from a run of today's code.

// An escape past the secret indices, a texture switch past the ad-gifs, a secret index of vertex
// 0, or fewer than three pushes before the terminator is refused.
void test_a_broken_index_stream_is_refused() {
    CHECK(throws([&] { moby_triangles(walk_packet({0x81, 0x82, 0x83, 0}, {}, {}, 3)); }));
    CHECK(throws([&] { moby_triangles(walk_packet({0, 1, 1, 1, 0}, {0x82, 0}, {}, 3)); }));
    CHECK(throws([&] { moby_triangles(walk_packet({0, 1, 1, 1, 0}, {0x80, 0}, {4}, 3)); }));
    CHECK(throws([&] { moby_triangles(walk_packet({1, 1, 0}, {0}, {}, 3)); }));
    CHECK(moby_triangles(walk_packet({1, 1, 1, 0}, {0}, {}, 3)).empty());
}

// The VIF unpack commands of a moby list: V2_16 (ST), V4_8 (indices), V4_32 (ad-gifs), and
// formats in their place that the reader refuses.
// NOLINTBEGIN(readability-identifier-naming): the VIF formats keep their names (8.1)
constexpr u8 kV2_16 = 0x65;
constexpr u8 kV2_8 = 0x66;
constexpr u8 kV3_32 = 0x68;
constexpr u8 kV4_32 = 0x6c;
constexpr u8 kV4_16 = 0x6d;
constexpr u8 kV4_8 = 0x6e;

// NOLINTEND(readability-identifier-naming)

// Appends one VIF unpack of `num` elements, `data` padded to a word.
void unpack(ByteWriter& w, u8 cmd, u8 num, std::span<const u8> data) {
    w.put(static_cast<u32>(cmd) << 24 | u32{num} << 16);
    w.put_bytes(data);
    w.pad_to(4);
}

// The bytes of an unpack of `num` elements of format `cmd` (all zero).
std::vector<u8> zeros_for(u8 cmd, u8 num) {
    const u32 vn = (cmd >> 2) & 3;
    const u32 vl = cmd & 3;

    return std::vector<u8>(std::size_t{(32u >> vl) * (vn + 1) / 8} * num);
}

// Appends an index unpack: the four header bytes (byte 2 the first secret index), then `stream`.
void index_unpack(ByteWriter& w, u8 first_secret, std::vector<u8> stream) {
    std::vector<u8> b = {0, 0, first_secret, 0};

    b.insert(b.end(), stream.begin(), stream.end());
    b.resize((b.size() + 3) / 4 * 4);
    unpack(w, kV4_8, static_cast<u8>(b.size() / 4), b);
}

// Appends an ST unpack of `count` pairs (16 i, 32 i).
void st_unpack(ByteWriter& w, u8 count) {
    std::vector<s16> st;

    // Each pair grows with its index, so the vertices' pairs differ.
    for (s16 i = 0; i < count; ++i) {
        st.push_back(static_cast<s16>(i * 16));
        st.push_back(static_cast<s16>(i * 32));
    }

    std::vector<u8> b(st.size() * 2);

    std::memcpy(b.data(), st.data(), b.size());
    unpack(w, kV2_16, count, b);
}

// Appends one ad-gif block for texture `tex`, whose byte 0x0c is the next secret index.
void ad_gif_unpack(ByteWriter& w, s32 tex, u8 secret) {
    std::vector<u8> b(0x40);

    b[0x0c] = secret;
    std::memcpy(b.data() + 0x20, &tex, 4);
    unpack(w, kV4_32, 4, b);
}

// Packet A's VIF list: a NOP, 3 ST pairs, a stream that switches to texture 9 for vertex 1 (no
// kick) and draws (1, 2, 3), and one ad-gif block whose secret index ends the stream.
std::vector<u8> list_a(u8 st_count = 3) {
    ByteWriter w;

    w.put(u32{0});
    st_unpack(w, st_count);
    index_unpack(w, 0x81, {0, 2, 3, 1, 1, 1, 0});
    ad_gif_unpack(w, 9, 0);

    return w.bytes();
}

// The metal packet's VIF list: an index stream drawing (1, 2, 3).
std::vector<u8> list_metal() {
    ByteWriter w;

    index_unpack(w, 0, {1, 2, 3, 1, 1, 1, 0});
    return w.bytes();
}

// What a regular packet's vertex table holds.
struct VertexTableSpec {
    std::vector<MobyMatrixTransfer> transfers;  // the matrix transfers
    std::array<u32, 3> kinds;                   // two-way, three-way and single vertices
    std::vector<std::array<u8, 8>> raws;        // each vertex's skin bytes, in file order
    std::vector<u16> dups;                      // the duplicate entries (cache id << 7)
    u16 first_id;                               // the first vertex's cache id
};

// Appends the vertex records of `spec` (vertex i at x = 10 i + first_id, azimuth i) and one
// epilogue record of their cache ids.
void vertex_records(ByteWriter& w, const VertexTableSpec& spec) {
    std::array<u8, 16> epilogue{};

    // Each vertex record, its id going into the epilogue.
    for (std::size_t i = 0; i < spec.raws.size(); ++i) {
        const auto x = static_cast<s16>(10 * i + spec.first_id);
        const auto id = static_cast<u16>(spec.first_id + i);

        w.put(spec.raws[i]);
        w.put(std::array<u8, 2>{static_cast<u8>(i), 0});
        w.put(std::array<s16, 3>{x, 0, 0});
        std::memcpy(epilogue.data() + 4 + 2 * i, &id, 2);
    }

    w.put(epilogue);
}

// Appends a regular packet's vertex table (header, transfers, duplicates, records, epilogue and
// multipliers) and sets the entry fields that describe it.
void vertex_table(ByteWriter& w, const VertexTableSpec& spec, MobyPacketEntry& e) {
    w.pad_to(16);
    const std::size_t at = w.size();
    const auto in_file = static_cast<u32>(spec.raws.size());
    const auto tvc = static_cast<u32>(in_file + spec.dups.size());

    w.put(
        MobyVertexTableHeader{
            static_cast<u32>(spec.transfers.size()),
            spec.kinds[0],
            spec.kinds[1],
            spec.kinds[2],
            static_cast<u32>(spec.dups.size()),
            tvc,
            0x30,
            0x30 + (in_file + 1) * 0x10
        }
    );

    // The transfers follow the header.
    for (const MobyMatrixTransfer& t : spec.transfers) {
        w.put(t);
    }

    w.pad_to(8);

    // The duplicates follow the transfers, at an 8-byte boundary.
    for (const u16 d : spec.dups) {
        w.put(d);
    }

    w.resize(at + 0x30);
    vertex_records(w, spec);
    w.put_bytes(std::vector<u8>((std::size_t{tvc} * 4 + 15) / 16 * 16, 0x80));
    e.vertex_offset = static_cast<u32>(at);
    e.vertex_data_size = static_cast<u8>((w.size() - at) / 16);
    e.positions_qwc = static_cast<u8>((tvc * 6 + 15) / 16);
    e.colours_qwc = static_cast<u8>((tvc + 3) / 4);
    e.transfer_vertex_count = static_cast<u8>(tvc);
}

// Appends a packet's VIF list at a quadword boundary and sets the entry fields that find it.
void vif_list(ByteWriter& w, const std::vector<u8>& bytes, MobyPacketEntry& e) {
    w.pad_to(16);
    e.vif_list_offset = static_cast<u32>(w.size());
    w.put_bytes(bytes);
    w.pad_to(16);
    e.vif_list_size = static_cast<u16>((w.size() - e.vif_list_offset) / 16);
}

// Appends the metal vertex table: 3 vertices at x = 20.., skinned to joint 3.
void metal_table(ByteWriter& w, MobyPacketEntry& e) {
    w.pad_to(16);
    e.vertex_offset = static_cast<u32>(w.size());
    w.put(MobyMetalVertexTableHeader{3, 0, 0, 0});

    // Each metal vertex: position, normal, then the skin bytes.
    for (s16 i = 0; i < 3; ++i) {
        w.put(std::array<s16, 3>{static_cast<s16>(20 + i), 0, 0});
        w.put(std::array<u8, 10>{0, 0, 3, 4, 5, 1, 0, 0, 0, 0});
    }
}

// A moby class and where its parts are.
struct MobyBlob {
    std::vector<u8> bytes;  // the class
    std::size_t a_table;    // packet A's vertex table
};

// The entry at 0x50 + 0x10 i of the packet table.
constexpr std::size_t kMobyTable = 0x50;

// A class of two high-LOD packets and one metal packet. A: 3 single-joint vertices (ids 0x101..),
// transfer joint 5 to slot 0. B: a two-way, a three-way and a single vertex (ids 0x111..), then a
// duplicate of 0x101 and one of the never-written 0x1ff; its stream draws three triangles. The
// metal packet: 3 vertices of joint 3.
MobyBlob moby_blob(const std::vector<u8>& a_list, const std::vector<u8>& metal_list) {
    ByteWriter w;
    MobyClassHeader h;

    h.packet_table_offset = kMobyTable;
    h.high_lod_count = 2;
    h.metal_count = 1;
    h.metal_begin = 2;
    w.put(h);
    w.resize(kMobyTable + 3 * sizeof(MobyPacketEntry));
    std::array<MobyPacketEntry, 3> e{};
    const std::array<u8, 8> single = {0, 7 << 1, 0xc, 0xc, 0, 0, 0, 0};

    vif_list(w, a_list, e[0]);
    vertex_table(w, {{{5, 0}}, {0, 0, 3}, {single, single, single}, {}, 0x101}, e[0]);
    ByteWriter b;

    st_unpack(b, 5);
    index_unpack(b, 0, {1, 2, 3, 4, 5, 1, 1, 1, 0});
    vif_list(w, b.bytes(), e[1]);
    vertex_table(
        w,
        {{{5, 0}, {9, 4}},
         {1, 1, 1},
         {{0, 2 << 1, 0, 4, 100, 156, 8, 0x40}, {0x77, 8 | 1, 0, 4, 50, 60, 146, 0x44}, single},
         {0x101 << 7, 0x1ff << 7},
         0x111},
        e[1]
    );
    vif_list(w, metal_list, e[2]);
    metal_table(w, e[2]);

    // Write the entries now that their offsets are known.
    for (std::size_t i = 0; i < 3; ++i) {
        w.put_at(kMobyTable + i * sizeof(MobyPacketEntry), e[i]);
    }

    return {w.bytes(), e[0].vertex_offset};
}

// The triangles of a packet as (a, b, c, texture).
std::vector<std::array<s64, 4>> abc_of(const MobyPacket& p) {
    std::vector<std::array<s64, 4>> abc;

    abc.reserve(p.triangles.size());

    // Keep each triangle's corners and texture.
    for (const MobyTriangle& tri : p.triangles) {
        abc.push_back({tri.a, tri.b, tri.c, tri.texture});
    }

    return abc;
}

// A regular packet reads its ST, index stream, ad-gif texture, transfers and single-joint
// vertices with their cache ids.
void test_a_regular_packet_reads_its_lists_and_vertices() {
    const MobyClass mc = parse_moby_class(moby_blob(list_a(), list_metal()).bytes);

    CHECK(mc.high_lod.size() == 2 && mc.metal.size() == 1);

    // Without both packets the rest cannot be checked.
    if (mc.high_lod.size() != 2) {
        return;
    }

    const MobyPacket& a = mc.high_lod[0];

    CHECK(!a.is_metal && a.vertices.size() == 3 && a.unresolved_duplicates == 0);
    CHECK((a.transfers == std::vector<MobyMatrixTransfer>{{5, 0}}));
    CHECK((a.texture_indices == std::vector<s32>{9}));
    CHECK((abc_of(a) == std::vector<std::array<s64, 4>>{{0, 1, 2, 9}}));

    // Only a packet of three vertices can be read.
    if (a.vertices.size() == 3) {
        CHECK(a.vertices[1].id == 0x102 && a.vertices[1].x == 0x101 + 10);
        CHECK(a.vertices[1].normal_azimuth == 1 && a.vertices[1].skin == MobySkin::joint(7));
        CHECK((a.vertices[2].st == std::array<s16, 2>{32, 64}));
    }
}

// A packet's duplicates copy a vertex an earlier packet cached, or stay blank and are counted when
// the slot was never written; its vertices take the blends in file order, and its triangles keep
// the texture the previous packet left.
void test_duplicates_copy_the_cache_across_packets() {
    const MobyClass mc = parse_moby_class(moby_blob(list_a(), list_metal()).bytes);

    // Without both packets the rest cannot be checked.
    if (mc.high_lod.size() != 2) {
        CHECK(false);
        return;
    }

    const MobyPacket& b = mc.high_lod[1];

    CHECK(b.vertices.size() == 5 && b.unresolved_duplicates == 1);
    CHECK((abc_of(b) == std::vector<std::array<s64, 4>>{{0, 1, 2, 9}, {1, 2, 3, 9}, {2, 3, 4, 9}}));

    // Only a packet of five vertices can be read.
    if (b.vertices.size() != 5) {
        return;
    }

    CHECK(b.vertices[0].kind == MobyVertexKind::TwoWay);
    CHECK((b.vertices[0].skin == MobySkin{2, {5, 9, 0}, {100, 156, 0}}));
    CHECK(b.vertices[1].kind == MobyVertexKind::ThreeWay);
    CHECK((b.vertices[1].skin == MobySkin{3, {5, 9, 2}, {50, 60, 146}}));
    CHECK(b.vertices[2].kind == MobyVertexKind::Single);
    CHECK(b.vertices[3].duplicate && b.vertices[3].id == 0x101 && b.vertices[3].x == 0x101);
    CHECK(b.vertices[4].duplicate && b.vertices[4].id == 0x1ff && b.vertices[4].x == 0);
    CHECK((b.vertices[4].st == std::array<s16, 2>{64, 128}));
}

// A metal packet has no ST array: its vertices come from the metal table with their metal skins,
// and its list starts with no texture.
void test_a_metal_packet_reads_the_metal_table() {
    const MobyClass mc = parse_moby_class(moby_blob(list_a(), list_metal()).bytes);

    // Without the metal packet the rest cannot be checked.
    if (mc.metal.size() != 1) {
        CHECK(false);
        return;
    }

    const MobyPacket& m = mc.metal[0];

    CHECK(m.is_metal && m.st.empty() && m.vertices.size() == 3);
    CHECK((abc_of(m) == std::vector<std::array<s64, 4>>{{0, 1, 2, -1}}));

    // Only a packet of three vertices can be read.
    if (m.vertices.size() == 3) {
        CHECK(m.vertices[2].x == 22 && m.vertices[2].id == 2);
        CHECK(m.vertices[2].kind == MobyVertexKind::Metal);
        CHECK(m.vertices[2].skin == MobySkin::joint(3));
    }
}

// A list without its unpacks, or with an ST, index or ad-gif unpack in the wrong format, is
// refused; so is an ST array shorter than the vertices.
void test_a_packet_list_in_the_wrong_shape_is_refused() {
    // Returns whether a blob of the lists `a` and `metal` is refused; called for each case below.
    auto refused = [](const std::vector<u8>& a, const std::vector<u8>& metal) {
        return throws([&] { parse_moby_class(moby_blob(a, metal).bytes); });
    };
    // Returns a list of the unpacks `unpacks` (command, count), all zero; called for each case.
    auto codes = [](std::initializer_list<std::pair<u8, u8>> unpacks) {
        ByteWriter w;

        // Each unpack of zeros in its format.
        for (const auto& [cmd, num] : unpacks) {
            unpack(w, cmd, num, zeros_for(cmd, num));
        }

        return w.bytes();
    };
    CHECK(refused(std::vector<u8>(16), list_metal()));
    CHECK(refused(codes({{kV4_16, 3}}), list_metal()));
    CHECK(refused(codes({{kV2_8, 3}}), list_metal()));
    CHECK(refused(codes({{kV2_16, 3}}), list_metal()));
    CHECK(refused(codes({{kV2_16, 3}, {kV4_16, 3}}), list_metal()));
    CHECK(refused(codes({{kV2_16, 3}, {kV4_32, 3}}), list_metal()));
    CHECK(refused(list_a(), std::vector<u8>(16)));
    CHECK(refused(list_a(2), list_metal()));

    ByteWriter bad_ad;

    st_unpack(bad_ad, 3);
    index_unpack(bad_ad, 0x81, {0, 2, 3, 1, 1, 1, 0});
    unpack(bad_ad, kV4_16, 4, zeros_for(kV4_16, 4));
    CHECK(refused(bad_ad.bytes(), list_metal()));
    ByteWriter bad_ad2;

    st_unpack(bad_ad2, 3);
    index_unpack(bad_ad2, 0x81, {0, 2, 3, 1, 1, 1, 0});
    unpack(bad_ad2, kV3_32, 4, zeros_for(kV3_32, 4));
    CHECK(refused(bad_ad2.bytes(), list_metal()));
}

// A vertex table or packet entry whose counts, multiplier offset or sizes disagree is refused, and
// so is a metal table with a negative or huge vertex count.
void test_a_packet_table_that_disagrees_is_refused() {
    const MobyBlob good = moby_blob(list_a(), list_metal());

    // Returns whether the good blob with `value` written at byte `at` is refused; called for each
    // case below.
    auto refused = [&](std::size_t at, auto value) {
        std::vector<u8> b = good.bytes;
        std::memcpy(b.data() + at, &value, sizeof(value));
        return throws([&] { parse_moby_class(b); });
    };
    const std::size_t entry = kMobyTable;
    const std::size_t table = good.a_table;

    CHECK(refused(table + 0x14, u32{4}));
    CHECK(refused(entry + 0x0f, u8{4}));
    CHECK(refused(entry + 0x0d, u8{9}));
    CHECK(refused(entry + 0x0e, u8{9}));
    CHECK(refused(table + 0x1c, u32{0x20}));
    CHECK(refused(table + 0x1c, u32{0x60}));
    CHECK(refused(table + 0x1c, u32{0xd0}));
    CHECK(refused(entry + 0x0c, u8{6}));
    CHECK(refused(entry + 0x0c, u8{9}));

    const std::size_t metal_entry = kMobyTable + 2 * sizeof(MobyPacketEntry);
    u32 metal_table = 0;

    std::memcpy(&metal_table, good.bytes.data() + metal_entry + 8, 4);
    CHECK(refused(metal_table, s32{-1}));
    CHECK(refused(metal_table, s32{5000}));
}

}  // namespace

// Runs the tie lighting, sky and moby class checks.
int main() {
    tie_identity_instance();
    tie_clamp_is_243();
    tie_rotation_not_scale();
    tie_blended_and_unused_sets();
    tie_point_lights();
    test_tie_point_lights_need_a_bank();
    sky_shells();
    sky_textures();
    sky_rejects();
    moby_normals();
    moby_vertex_cache();
    moby_slot_machine();
    moby_index_stream();
    test_the_sky_fx_list_needs_a_count_and_an_offset();
    test_sky_counts_out_of_range_are_refused();
    test_a_sky_cluster_outside_its_data_is_refused();
    test_a_broken_index_stream_is_refused();
    test_a_regular_packet_reads_its_lists_and_vertices();
    test_duplicates_copy_the_cache_across_packets();
    test_a_metal_packet_reads_the_metal_table();
    test_a_packet_list_in_the_wrong_shape_is_refused();
    test_a_packet_table_that_disagrees_is_refused();

    return openrac::test::result();
}
