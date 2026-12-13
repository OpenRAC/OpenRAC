// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), the unit tests of
// crates/rc-formats/src/moby_collision.rs, moby_shadow.rs and moby_light.rs: ISC License,
// Copyright (c) 2026 ReRAC contributors.
//
// Moby class collision and shadow blocks, and moby lighting, on synthetic
// data. The expected values are worked out by hand from the layouts in the
// headers, unless a test says otherwise.

#include <array>
#include <cmath>
#include <numbers>

#include "assets/geometry/moby_collision.h"
#include "assets/geometry/moby_lighting.h"
#include "assets/geometry/moby_shadow.h"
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

// Returns a collision blob: the two joint counts, the three section sizes, then the primitives,
// vertices and faces.
std::vector<u8> collision_blob(
    const std::vector<std::array<u32, 8>>& prims,
    const std::vector<std::array<s16, 4>>& verts,
    const std::vector<std::array<u8, 4>>& faces,
    std::array<u16, 2> counts
) {
    ByteWriter w;

    // The header: 0x20 bytes a primitive, 4 a face and 8 a vertex.
    w.put(counts[0]);
    w.put(counts[1]);
    w.put(static_cast<s32>(prims.size() * 0x20));
    w.put(static_cast<s32>(faces.size() * 4));
    w.put(static_cast<s32>(verts.size() * 8));

    // The sections in the order the blob keeps them.
    for (const auto& p : prims) {
        w.put(p);
    }

    // The vertices come before the faces.
    for (const auto& v : verts) {
        w.put(v);
    }

    // The faces come last.
    for (const auto& f : faces) {
        w.put(f);
    }

    return w.bytes();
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

// Checks that a blob's sections are read in place and each primitive's fields decode.
void collision_sections_and_fields() {
    // A sphere that ends the list (mask bit 15) after a vertical cylinder.
    const std::array<u32, 8> sphere = {0x8003'0401, 0, 0, 0, 0, 0, fb(1.5f), fb(2.0f)};
    const std::array<u32, 8> cylinder = {0x0002'0403, fb(3.0f), 0, 0, 0, 0, 0, fb(0.5f)};

    const auto b = collision_blob(
        {cylinder, sphere},
        {{0, 0, 0, 0}, {1024, 0, 0, 0}, {0, 1024, 0, 0}},
        {{0, 1, 2, 0x1f}},
        {0, 6}
    );
    const MobyCollision c = parse_moby_collision(b);

    CHECK(c.size() == b.size());
    CHECK((c.joint_counts == std::array<u16, 2>{0, 6}));
    CHECK(
        c.primitives[0].kind() == 3 && c.primitives[0].mask() == 2 && c.primitives[0].byte1() == 4
    );
    CHECK(c.primitives[0].f(1) == 3.0f);
    CHECK(c.primitives[1].kind() == 1 && c.primitives[1].mask() == -0x7ffd);
    CHECK(c.primitives[1].f(7) == 2.0f);
    CHECK((c.vertices[1] == std::array<s16, 4>{1024, 0, 0, 0}));
    CHECK(c.faces.size() == 1 && c.faces[0][3] == 0x1f);
    const MobyCollisionPrimitive joint{{0x8002'0404, 0x0007'0005, 0, 0, 0, 0, 0, 0}};

    CHECK((joint.joints() == std::array<s16, 2>{5, 7}) && joint.word4() == 0x0007'0005);
}

// Checks that a list with no end, a primitive after the end, and a face past the vertices are
// refused.
void collision_rejects() {
    const std::array<u32, 8> open = {0x0002'0401, 0, 0, 0, 0, 0, 0, 0};
    const std::array<u32, 8> end = {0x8002'0401, 0, 0, 0, 0, 0, 0, 0};

    CHECK(throws([&] { parse_moby_collision(collision_blob({open}, {}, {}, {0, 0})); }));
    CHECK(throws([&] { parse_moby_collision(collision_blob({end, open}, {}, {}, {0, 0})); }));
    CHECK(throws([&] {
        parse_moby_collision(collision_blob({}, {{0, 0, 0, 0}}, {{0, 0, 1, 0}}, {0, 0}));
    }));
    CHECK(!throws([&] { parse_moby_collision(collision_blob({open, end}, {}, {}, {0, 0})); }));
}

// Writes one shadow record: `type` 0 a sphere of 0x20 bytes, 1 a capsule of 0x30, then `words`.
void shadow_record(ByteWriter& w, u8 type, u8 last, const std::vector<u32>& words) {
    w.put(type);
    w.put(last);
    w.put(static_cast<u16>(type == 0 ? 0x20 : 0x30));

    // The record's body after its four-byte head.
    for (const u32 x : words) {
        w.put(x);
    }
}

// Checks where a class keeps its shadow block, and that a class with none has none.
void class_shadow_block() {
    // A block of two quadwords before a skeleton at 0x60.
    std::vector<u8> blob(0x60, 0);

    blob[0xf] = 2;
    blob[0x14] = 0x60;
    ByteWriter one;

    shadow_record(one, 0, 1, {1, 4, 0, 0, 0, 0, fb(2.0f)});
    std::copy(one.bytes().begin(), one.bytes().end(), blob.begin() + 0x40);
    const auto block = moby_class_shadow(blob);

    CHECK(block && block->primitives.size() == 1);
    blob[0xf] = 0;
    CHECK(!moby_class_shadow(blob));
}

// Checks a capsule and a sphere record, the blocks refused, and where a class keeps its block.
void shadow_blocks() {
    ByteWriter w;

    // A capsule, then a sphere that is the last record.
    shadow_record(
        w,
        1,
        0,
        {0x0007'0003,
         6,
         static_cast<u32>(-10),
         fb(1.0f),
         fb(2.0f),
         fb(3.0f),
         fb(0.5f),
         fb(4.0f),
         fb(5.0f),
         fb(6.0f),
         fb(0.25f)}
    );
    shadow_record(w, 0, 1, {9, 5, 0, fb(7.0f), fb(8.0f), fb(9.0f), fb(1.5f)});
    const std::vector<u8> b = w.bytes();
    const ShadowBlock s = parse_shadow_block(b);

    CHECK(s.primitives.size() == 2);
    CHECK(
        (s.primitives[0]
         == ShadowPrimitive{ShadowCapsule{{3, 7}, {6, -10}, {1, 2, 3, 0.5f}, {4, 5, 6, 0.25f}}})
    );
    CHECK((s.primitives[1] == ShadowPrimitive{ShadowSphere{9, 5, {7, 8, 9, 1.5f}}}));

    // Bytes past the last record, an unknown type, no last record, and a size that is not the
    // type's are each refused.
    std::vector<u8> longer = b;

    longer.resize(b.size() + 16);
    CHECK(throws([&] { parse_shadow_block(longer); }));
    std::vector<u8> bad = b;

    bad[0] = 2;
    CHECK(throws([&] { parse_shadow_block(bad); }));
    std::vector<u8> open = b;

    open[0x31] = 0;
    CHECK(throws([&] { parse_shadow_block(open); }));
    std::vector<u8> size = b;

    size[2] = 0x20;
    CHECK(throws([&] { parse_shadow_block(size); }));

    class_shadow_block();
}

// Returns a normal table of 256 angles round the circle, exact at the four quarter turns.
NormalTable test_table() {
    NormalTable t;

    // Entry i is the angle i / 256 of a turn.
    for (std::size_t i = 0; i < 256; ++i) {
        const double a = static_cast<double>(i) * 2 * std::numbers::pi / 256.0;

        t.entries[i] = {fb(static_cast<f32>(std::cos(a))), fb(static_cast<f32>(std::sin(a)))};
    }

    // The quarter turns exact, so the light sums come out whole.
    t.entries[0] = {fb(1.0f), 0};
    t.entries[64] = {0, fb(1.0f)};
    t.entries[128] = {fb(-1.0f), 0};
    t.entries[192] = {0, fb(-1.0f)};

    return t;
}

// Returns a bank of two sets whose second, the one the tests pick, is `set`.
LightBank bank_with(const DirLightSet& set) {
    LightBank b;

    b.sets[1] = set;
    b.count = 2;
    return b;
}

// A 3 x 3 matrix in double precision, by rows.
using Mat3 = std::array<std::array<double, 3>, 3>;

// Returns the product `a` times `b`.
Mat3 product(const Mat3& a, const Mat3& b) {
    Mat3 out{};

    // Each row of the product.
    for (std::size_t i = 0; i < 3; ++i) {
        // Each column of the row.
        for (std::size_t j = 0; j < 3; ++j) {
            // The dot product of row i and column j.
            for (std::size_t k = 0; k < 3; ++k) {
                out[i][j] += a[i][k] * b[k][j];
            }
        }
    }

    return out;
}

// Checks the VU0 sine and cosine against the C library, and rotation rows against a product of
// the three axis matrices in double precision.
void sine_and_rotation() {
    // Angles in both halves of the circle, and one past it.
    for (const f32 a : {-3.1f, -2.0f, -0.5f, 0.25f, 1.0f, 1.5f, 2.5f, 3.1f, -5.183544f}) {
        const auto [s, c] = vu0_sin_cos(fb(a));
        CHECK(std::abs(ps2::to_float(s) - std::sin(a)) < 2e-4f);
        CHECK(std::abs(ps2::to_float(c) - std::cos(a)) < 2e-4f);
    }

    CHECK(rotation_rows({0, 0, 0}) == kIdentityRows);
    // +90 degrees about Z maps model +X to world +Y, model +Y to world -X.
    const Rows r = rotation_rows({0, 0, std::numbers::pi_v<f32> / 2});

    CHECK(std::abs(ps2::to_float(r[0][0])) < 1e-4f && std::abs(ps2::to_float(r[0][1]) - 1) < 1e-4f);
    CHECK(std::abs(ps2::to_float(r[1][0]) + 1) < 1e-4f && std::abs(ps2::to_float(r[1][1])) < 1e-4f);
    // A generic triple against Rz Ry Rx in double precision: row i = column i.
    const double x = 0.3;
    const double y = -1.1;
    const double z = 2.7;

    const Mat3 rx{{{1, 0, 0}, {0, std::cos(x), -std::sin(x)}, {0, std::sin(x), std::cos(x)}}};
    const Mat3 ry{{{std::cos(y), 0, std::sin(y)}, {0, 1, 0}, {-std::sin(y), 0, std::cos(y)}}};
    const Mat3 rz{{{std::cos(z), -std::sin(z), 0}, {std::sin(z), std::cos(z), 0}, {0, 0, 1}}};
    // Rz times (Ry times Rx).
    const Mat3 m = product(rz, product(ry, rx));

    const Rows g = rotation_rows({static_cast<f32>(x), static_cast<f32>(y), static_cast<f32>(z)});

    // The game's rows are the columns of the product: each element, row by row.
    for (std::size_t n = 0; n < 9; ++n) {
        const std::size_t i = n / 3;
        const std::size_t j = n % 3;

        CHECK(std::abs(static_cast<double>(ps2::to_float(g[i][j])) - m[j][i]) < 3e-4);
    }

    // Flag 0x8000 mirrors the instance: its Y row is negated.
    const Rows mirrored = instance_rows({0, 0, 0}, 0x8000);

    CHECK(ps2::to_float(mirrored[1][1]) == -1.0f);
}

// Checks a moby's light rows and the colour of lit vertices: two lights, a dim vertex, an
// overflow, a rolled moby, a cross-fade and the colour packing.
void lighting() {
    const NormalTable t = test_table();
    const std::array<u8, 4> full = {0x80, 0x80, 0x80, 0x80};

    // Light A travels straight down, colour (1, 0.5, 0.25), back factor 0.5;
    // light B along +X, colour 0.25.
    const LightBank bank = bank_with(
        {{1.0f, 0.5f, 0.25f, 0.5f}, {0, 0, -1, 0}, {0.25f, 0.25f, 0.25f, 0}, {1, 0, 0, 0}}
    );
    const MobyLights l = moby_lights(kIdentityRows, bank, 1, {41, 42, 43}, 0x80);

    // The light rows hold each light's direction negated, and the back factors.
    CHECK(ps2::to_float(l.rows[2][0]) == 1.0f && ps2::to_float(l.rows[2][1]) == 0.0f);
    CHECK(ps2::to_float(l.rows[0][1]) == -1.0f);
    CHECK((ps2::to_floats(l.neg_k) == std::array<f32, 4>{-0.5f, 0, 0, 1}));
    CHECK(
        (light_vertex(l, t, kIdentityRows, 0, 64, full) == std::array<u8, 4>{169, 106, 75, 0x80})
    );
    CHECK(
        (light_vertex(l, t, kIdentityRows, 0, 192, full) == std::array<u8, 4>{105, 74, 59, 0x80})
    );
    CHECK((light_vertex(l, t, kIdentityRows, 128, 0, full) == std::array<u8, 4>{73, 74, 75, 0x80}));
    CHECK(
        (light_vertex(l, t, kIdentityRows, 0, 64, {0x40, 0x40, 0x40, 0x40})
         == std::array<u8, 4>{84, 53, 37, 0x40})
    );
    // An ambient of 200 saturates the red channel at 255.
    const MobyLights hot = moby_lights(kIdentityRows, bank, 1, {200, 0, 0}, 0x80);

    CHECK(light_vertex(hot, t, kIdentityRows, 0, 64, full)[0] == 255);

    // Rolled 180 degrees about X: a model up-facing normal faces away.
    const LightBank sun = bank_with({{1, 1, 1, 0.25f}, {0, 0, -1, 0}, {}, {}});

    const MobyLights rolled = moby_lights(
        rotation_rows({std::numbers::pi_v<f32>, 0, 0}), sun, 1, {0x40, 0x40, 0x40}, 0x80
    );
    const u8 back = light_vertex(rolled, t, kIdentityRows, 0, 64, full)[0];

    CHECK(back >= 95 && back <= 96);
    const u8 front = light_vertex(rolled, t, kIdentityRows, 0, 192, full)[0];

    CHECK(front >= 191 && front <= 192);
    // A 50% cross-fade with an empty set halves the colour.
    const MobyLights faded = moby_lights(kIdentityRows, sun, 0x80'02'01, {0x40, 0x40, 0x40}, 0x80);

    CHECK((
        light_vertex(faded, t, kIdentityRows, 0, 64, full) == std::array<u8, 4>{128, 128, 128, 0x80}
    ));

    // Each channel is the low 16 bits of a float near 65536 as a signed number, clamped to 0..255.
    CHECK(
        (pack_colour({0x4780'0000 + 300, 0x4780'0000 + 255, 0x4780'0000, 0x4780'0080}, full)
         == std::array<u8, 4>{255, 255, 0, 0x80})
    );
    CHECK(pack_colour({0x4780'8000, 0, 0, 0}, full)[0] == 0);
}

// The tests below pin today's behaviour of parse_moby_collision and moby_lights before a refactor
// splits them; their expected values come from a run of today's code.

// A collision blob whose section sizes are negative or not whole records is refused.
void test_collision_sizes_that_are_not_whole_records_are_refused() {
    // Returns a blob of 0x100 bytes whose header gives the three section sizes.
    auto sizes = [](s32 prims, s32 faces, s32 vertices) {
        ByteWriter w;
        w.put(u32{0});
        w.put(prims);
        w.put(faces);
        w.put(vertices);
        w.resize(0x100);
        return w.bytes();
    };
    CHECK(throws([&] { parse_moby_collision(sizes(-0x20, 0, 0)); }));
    CHECK(throws([&] { parse_moby_collision(sizes(0, -4, 0)); }));
    CHECK(throws([&] { parse_moby_collision(sizes(0, 0, -8)); }));
    CHECK(throws([&] { parse_moby_collision(sizes(0x10, 0, 0)); }));
    CHECK(throws([&] { parse_moby_collision(sizes(0, 3, 0)); }));
    CHECK(throws([&] { parse_moby_collision(sizes(0, 0, 4)); }));
}

// A light set index past the bank's 16 sets reads as an empty set.
void test_a_set_past_the_bank_is_empty() {
    const NormalTable t = test_table();
    const std::array<u8, 4> full = {0x80, 0x80, 0x80, 0x80};
    const LightBank sun = bank_with({{1, 1, 1, 0.25f}, {0, 0, -1, 0}, {}, {}});
    const MobyLights faded = moby_lights(kIdentityRows, sun, 0x80'14'01, {0x40, 0x40, 0x40}, 0x80);

    CHECK((
        light_vertex(faded, t, kIdentityRows, 0, 64, full) == std::array<u8, 4>{128, 128, 128, 0x80}
    ));
}

}  // namespace

// Runs each check and reports the failures to CTest.
// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main() {
    collision_sections_and_fields();
    collision_rejects();
    shadow_blocks();
    sine_and_rotation();
    lighting();
    test_collision_sizes_that_are_not_whole_records_are_refused();
    test_a_set_past_the_bank_is_empty();

    return openrac::test::result();
}
