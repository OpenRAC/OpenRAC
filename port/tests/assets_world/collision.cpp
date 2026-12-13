// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/collision.rs
// and crates/rc-game/src/collision_query/tests.rs (their unit tests): ISC License,
// Copyright (c) 2026 ReRAC contributors.
//
// The collision block reader on a synthetic block, and the queries on hand-built
// meshes. A face is front-facing for a query from the side N = (v2 - v0) x
// (v1 - v0) points to: a floor seen from above runs v0, then +y, then +x. The test_ functions
// pin today's behaviour for the conventions refactor (characterisation tests).

#include "assets/world/collision.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "assets/bytes.h"
#include "assets/world/collision_query.h"
#include "common/ps2_float.h"
#include "tests/check.h"

using namespace openrac::assets;
namespace ps2 = openrac::ps2;

namespace {

using P3 = std::array<float, 3>;

// Checks the console's float rules against IEEE: truncation, dropped bits, clamps and conversions.
void check_ps2_float() {
    namespace cf = ps2;

    // Returns the bits of `x`; called by the checks below.
    auto f = [](float x) {
        return std::bit_cast<u32>(x);
    };
    CHECK(cf::add(f(65536.0f), f(0.5f / 128.0f * 1.999f)) == f(65536.0f));
    CHECK(cf::add(f(65536.0f), f(1.0f)) == f(65537.0f));
    CHECK(cf::mul(f(1.0f), f(0.3f)) == f(0.3f));
    CHECK(cf::mul(0x3f80'0003, 0x3fc0'0001) == 0x3fc0'0005);  // truncated; IEEE nearest is ..06
    CHECK(cf::add(f(1.0f), f(-1.0f)) == 0);
    CHECK(cf::add(f(1.0f), f(1e-10f)) == f(1.0f));  // an exponent gap of 25 or more
    // The adder drops the smaller operand's bits below half an ulp of the larger.
    CHECK(cf::add(f(1.0f), f(-1.5f * std::ldexp(1.0f, -24))) == 0x3f7f'ffff);
    CHECK(cf::sqrt(f(4.0f)) == f(2.0f));
    CHECK(cf::sqrt(f(2.0f)) == 0x3fb5'04f3);
    CHECK(cf::div(f(1.0f), f(4.0f)) == f(0.25f));
    CHECK(cf::div(f(1.0f), f(3.0f)) == 0x3eaa'aaaa);  // IEEE nearest is ..ab
    CHECK(cf::itof12(0x800) == f(0.5f));
    CHECK(cf::itof12(-4096 * 3) == f(-3.0f));
    CHECK(cf::mul(f(1e30f), f(1e30f)) == cf::kMax);
    CHECK(cf::ftoi(f(0.999f), 0) == 0);
    CHECK(cf::ftoi(f(-1.75f), 0) == -1);
    CHECK(cf::ftoi(f(4095.9f), 0) == 4095);
    CHECK(cf::ftoi(f(1.5e10f), 0) == 2147483647);
    CHECK(cf::ftoi(f(-1.5e10f), 0) == -2147483647 - 1);
    CHECK(cf::itof0(-12) == f(-12.0f));
    CHECK(cf::itof0((1 << 24) + 1) == f(16777216.0f));  // truncated above 2^24
}

// Checks the packed vertex fields, a vertex's place in its cell, the cell lookup and face types.
void check_packed_vertices() {
    const std::array<std::pair<u32, std::array<s32, 3>>, 10> cases{{
        {0x0000'0000, {0, 0, 0}},
        {0x0000'01ff, {511, 0, 0}},
        {0x0000'0200, {-512, 0, 0}},
        {0x0000'03ff, {-1, 0, 0}},
        {0x0007'fc00, {0, 511, 0}},
        {0x0008'0000, {0, -512, 0}},
        {0x7ff0'0000, {0, 0, 2047}},
        {0x8000'0000, {0, 0, -2048}},
        {0xfff0'0000, {0, 0, -1}},
        {0xffff'ffff, {-1, -1, -1}},
    }};

    // Each word unpacks to its fields and packs back to itself.
    for (const auto& [word, fields] : cases) {
        const PackedCollisionVertex p{word};

        CHECK(p.fields() == fields);
        CHECK(PackedCollisionVertex::pack(fields[0], fields[1], fields[2]).word == word);
    }

    // x = -3 (1/16), y = 17 (1/16), z = -129 (1/64) around cell (1, -2, 3).
    const auto p = PackedCollisionVertex::pack(-3, 17, -129);

    CHECK((p.offset() == P3{-0.1875f, 1.0625f, -2.015625f}));
    CollisionCell cell;

    cell.x = 1;
    cell.y = -2;
    cell.z = 3;
    CHECK((cell.centre() == P3{6.0f, -6.0f, 14.0f}));
    CHECK((p.world(cell.centre()) == P3{5.8125f, -4.9375f, 11.984375f}));
    CHECK((cell.low_corner() == P3{4.0f, -8.0f, 12.0f}));
    CHECK((collision_cell_of({5.8125f, 4.9375f, 11.984375f}) == std::array<s32, 3>{1, 1, 2}));
    CHECK((collision_cell_of({0.0f, 3.999f, 1023.99f}) == std::array<s32, 3>{0, 0, 255}));
    CHECK(!collision_cell_of({5.8125f, -4.9375f, 11.984375f}));
    CHECK(!collision_cell_of({1024.0f, 0.0f, 0.0f}));
    const CollisionFace none{{}, 31};
    const CollisionFace mid{{}, 0x4c};
    const CollisionFace high{{}, 0x9f};

    CHECK(none.surface_id() == -1 && none.sound_class() == 0);
    CHECK(mid.surface_id() == 12 && mid.sound_class() == 2 && !mid.high_bit());
    CHECK(high.surface_id() == -1 && high.sound_class() == 0 && high.high_bit());
    CHECK((CollisionFace{{}, 0x7f}.sound_class() == 0));
}

// Writes the mesh's tree at `m`: root base 5 (z 5 empty, z 6), slab base 3 (y 3 empty, y 4) and
// row base 10 (x 10 leaf 0, x 11 empty, x 12 leaf 1).
void put_block_tree(ByteWriter& w, std::size_t m) {
    w.put_at<s16>(m, 5);
    w.put_at<u16>(m + 2, 2);
    w.put_at<u16>(m + 4, 0);
    w.put_at<u16>(m + 6, 0x10 / 4);
    w.put_at<s16>(m + 0x10, 3);
    w.put_at<u16>(m + 0x12, 2);
    w.put_at<u32>(m + 0x14, 0);
    w.put_at<u32>(m + 0x18, 0x20);
    w.put_at<s16>(m + 0x20, 10);
    w.put_at<u16>(m + 0x22, 3);
    w.put_at<u32>(m + 0x24, 0x40u << 8 | 2);
    w.put_at<u32>(m + 0x28, 0);
    w.put_at<u32>(m + 0x2c, 0x80u << 8 | 2);
}

// Writes the mesh's two leaves after its tree at `m`: x 10 a quad and a triangle, x 12 a triangle.
void put_block_leaves(ByteWriter& w, std::size_t m) {
    const std::array<PackedCollisionVertex, 4> v{
        PackedCollisionVertex::pack(-16, -16, 0),
        PackedCollisionVertex::pack(16, -16, 0),
        PackedCollisionVertex::pack(16, 16, 0),
        PackedCollisionVertex::pack(-16, 16, 64),
    };
    // Leaf 0: 2 faces (1 quad), 4 vertices: 4 + 16 + 8 + 1 = 29 bytes, 2 qw.
    const std::size_t l0 = m + 0x40;

    w.put_at<u16>(l0, 2);
    w.put_at<u8>(l0 + 2, 4);
    w.put_at<u8>(l0 + 3, 1);

    // The four vertices of leaf 0.
    for (std::size_t i = 0; i < 4; ++i) {
        w.put_at<u32>(l0 + 4 + 4 * i, v[i].word);
    }

    w.put_at<std::array<u8, 4>>(l0 + 20, {0, 1, 2, 31});
    w.put_at<std::array<u8, 4>>(l0 + 24, {3, 2, 0, 8});
    w.put_at<u8>(l0 + 28, 3);
    // Leaf 1: 1 triangle, 3 vertices: 4 + 12 + 4 = 20 bytes, 2 qw.
    const std::size_t l1 = m + 0x80;

    w.put_at<u16>(l1, 1);
    w.put_at<u8>(l1 + 2, 3);
    w.put_at<u8>(l1 + 3, 0);

    // The first three vertices again for leaf 1.
    for (std::size_t i = 0; i < 3; ++i) {
        w.put_at<u32>(l1 + 4 + 4 * i, v[i].word);
    }

    w.put_at<std::array<u8, 4>>(l1 + 16, {2, 1, 0, 95});
}

// Writes the hero section at 0x180 with one group.
void put_block_hero_section(ByteWriter& w) {
    // The hero section: 1 group, its data at +0x20: 3 vertices then 1 triangle.
    w.put_at<s32>(0x180, 1);
    w.put_at<std::array<u16, 4>>(0x190, {64, 128, 192, 32});
    w.put_at<u16>(0x198, 1);
    w.put_at<u16>(0x19a, 3);
    w.put_at<u32>(0x19c, 0x20);
    w.put_at<std::array<u16, 4>>(0x1a0, {64, 64, 64, 0});
    w.put_at<std::array<u16, 4>>(0x1a8, {128, 64, 64, 0});
    w.put_at<std::array<u16, 4>>(0x1b0, {64, 128, 64, 0});
    w.put_at<std::array<u8, 4>>(0x1b8, {0, 1, 2, 0});
}

// A block with the mesh at 0x40: root base 5 (z 5 empty, z 6), slab base 3 (y 3
// empty, y 4), row base 10 (x 10 a quad and a triangle, x 11 empty, x 12 a
// triangle), and a hero section at 0x180 with one group.
std::vector<u8> synthetic_block() {
    ByteWriter w;

    w.resize(0x200);
    const std::size_t m = 0x40;

    w.put_at<s32>(0, 0x40);
    w.put_at<s32>(4, 0x180);
    put_block_tree(w, m);
    put_block_leaves(w, m);
    put_block_hero_section(w);

    return w.bytes();
}

// Returns whether `bytes` reads as a collision block.
bool parses(const std::vector<u8>& bytes) {
    // A refused block throws AssetError.
    try {
        read_collision(Game::Rac1, bytes);
        return true;
    } catch (const AssetError&) {
        return false;
    }
}

// Checks that the raw tree walk of block `b` agrees with its parsed cells `c`.
void check_block_lookups(const CollisionMesh& c, const std::vector<u8>& b) {
    // The raw tree walk agrees with the parsed cells and misses outside and on
    // empty entries.
    const ByteView mesh = ByteView(b).sub(0x40, 0x140);

    CHECK(lookup_collision_leaf(mesh, 10, 4, 6) == (0x40u << 8 | 2));
    CHECK(lookup_collision_leaf(mesh, 12, 4, 6) == (0x80u << 8 | 2));
    const std::array<std::array<s32, 3>, 9> misses{{
        {11, 4, 6},
        {13, 4, 6},
        {9, 4, 6},
        {10, 3, 6},
        {10, 5, 6},
        {10, 4, 5},
        {10, 4, 7},
        {10, 4, 4},
        {10, -4, 6},
    }};

    // None of the misses finds a leaf or a cell.
    for (const auto& p : misses) {
        CHECK(!lookup_collision_leaf(mesh, p[0], p[1], p[2]));
        CHECK(c.find_cell(p[0], p[1], p[2]) == nullptr);
    }

    CHECK(c.find_cell(12, 4, 6) == &c.cells[1]);
}

// Checks that corrupt copies of block `b` and other games' collision are refused.
void check_block_refusals(const std::vector<u8>& b) {
    // Corrupt leaves are rejected: a wrong size byte, a face index past the
    // vertex count, more quads than faces, a non-zero hero pad.
    // Returns whether the block with byte `at` set to `value` is refused; called below.
    auto corrupt = [&](std::size_t at, u8 value) {
        std::vector<u8> bad = b;
        bad[at] = value;
        return !parses(bad);
    };
    CHECK(corrupt(0x40 + 0x24, 3));
    CHECK(corrupt(0x40 + 0x80 + 16, 3));
    CHECK(corrupt(0x40 + 0x80 + 3, 2));
    CHECK(corrupt(0x1bb, 1));
    // Other games are not known yet.
    bool refused = false;

    // Going Commando's collision is refused.
    try {
        read_collision(Game::Rac2, b);
    } catch (const AssetError&) {
        refused = true;
    }

    CHECK(refused);
}

// Checks the synthetic block's tree, cells, faces, triangles and hero group, and bad blocks.
void check_block() {
    const std::vector<u8> b = synthetic_block();
    const CollisionMesh c = read_collision(Game::Rac1, b);

    CHECK((c.root_entries == std::vector<u16>{0, 4}));
    CHECK(c.slabs.size() == 1 && c.slabs[0].offset == 0x10 && c.slabs[0].z == 6);
    CHECK(c.rows.size() == 1 && c.rows[0].offset == 0x20 && c.rows[0].z == 6 && c.rows[0].y == 4);
    CHECK(c.cells.size() == 2);
    CHECK(c.cells[0].x == 10 && c.cells[0].y == 4 && c.cells[0].z == 6);
    CHECK(c.cells[1].x == 12 && c.cells[1].y == 4 && c.cells[1].z == 6);
    const CollisionCell& c0 = c.cells[0];

    CHECK(c0.leaf_offset() == 0x40 && c0.leaf_qwords() == 2);
    CHECK((c0.face_indices(0) == std::array<u32, 4>{0, 1, 2, 3}));
    CHECK((c0.face_indices(1) == std::array<u32, 4>{3, 2, 0, 3}));
    CHECK((c0.vertices[3] == P3{41.0f, 19.0f, 27.0f}));
    check_block_lookups(c, b);
    // The quad splits along v0-v2.
    const auto t = collision_triangles(c);

    CHECK(t.size() == 4);
    CHECK(t[0].part == 1 && t[1].part == 2 && t[2].part == 0 && t[3].part == 0);
    CHECK(t[0].a == c0.vertices[0] && t[0].b == c0.vertices[1] && t[0].c == c0.vertices[2]);
    CHECK(t[1].a == c0.vertices[0] && t[1].b == c0.vertices[2] && t[1].c == c0.vertices[3]);
    CHECK(t[3].cell == 1 && t[3].face == 0 && t[3].type == 95);
    CHECK((c.type_counts() == std::map<u8, std::size_t>{{8, 1}, {31, 1}, {95, 1}}));
    // The hero group.
    CHECK(c.hero_group_count == 1);
    CHECK((c.hero_groups[0].sphere_world() == std::array<float, 4>{1.0f, 2.0f, 3.0f, 0.5f}));
    CHECK((c.hero_groups[0].vertex_world(1) == P3{2.0f, 1.0f, 1.0f}));
    check_block_refusals(b);
}

// A face for make_cell: its vertex indices (the fourth for a quad only) and its type.
struct Face {
    std::array<u8, 4> v;  // The vertex indices.
    u8 type;              // The face's type byte.
};

// A cell at `c` holding world-space vertices (representable at 1/16 in x, y
// and 1/64 in z from the centre), triangles and quads.
CollisionCell make_cell(
    std::array<s16, 3> c,
    const std::vector<P3>& verts,
    const std::vector<Face>& tris,
    const std::vector<Face>& quads = {}
) {
    CollisionCell cell;

    cell.x = c[0];
    cell.y = c[1];
    cell.z = c[2];
    const P3 centre = cell.centre();

    // Each vertex packed against the cell's centre, which must give it back exactly.
    for (const P3& v : verts) {
        const auto x = static_cast<s32>((v[0] - centre[0]) * 16.0f);
        const auto y = static_cast<s32>((v[1] - centre[1]) * 16.0f);
        const auto z = static_cast<s32>((v[2] - centre[2]) * 64.0f);
        const auto p = PackedCollisionVertex::pack(x, y, z);

        CHECK(p.world(centre) == v);
        cell.packed.push_back(p);
        cell.vertices.push_back(v);
    }

    // The quads first, as the block stores them, their fourth vertex apart.
    for (const Face& q : quads) {
        cell.faces.push_back({{q.v[0], q.v[1], q.v[2]}, q.type});
        cell.quad_v3.push_back(q.v[3]);
    }

    // Then the triangles.
    for (const Face& t : tris) {
        cell.faces.push_back({{t.v[0], t.v[1], t.v[2]}, t.type});
    }

    cell.header.face_count = static_cast<u16>(cell.faces.size());
    cell.header.vertex_count = static_cast<u8>(verts.size());
    cell.header.quad_count = static_cast<u8>(quads.size());

    return cell;
}

// Returns a mesh of `cells`, sorted by z, then y, then x as the block's tree keeps them.
CollisionMesh make_mesh(std::vector<CollisionCell> cells) {
    std::sort(cells.begin(), cells.end(), [](const CollisionCell& a, const CollisionCell& b) {
        return std::tie(a.z, a.y, a.x) < std::tie(b.z, b.y, b.x);
    });
    CollisionMesh mesh;

    mesh.cells = std::move(cells);

    return mesh;
}

// A floor triangle at height z over [8, 12]^2 in cell (2, 2, 2).
CollisionMesh floor_mesh(float z, u8 type) {
    return make_mesh(
        {make_cell({2, 2, 2}, {{8, 8, z}, {8, 12, z}, {12, 8, z}}, {{{0, 1, 2, 0}, type}})}
    );
}

// Returns whether `a` and `b` agree to within `eps` on each axis.
bool close(const P3& a, const P3& b, float eps) {
    // Each axis in turn.
    for (std::size_t k = 0; k < 3; ++k) {
        // One axis off by more than `eps` is enough.
        if (std::fabs(a[k] - b[k]) > eps) {
            return false;
        }
    }

    return true;
}

using namespace collision_flags;

// Checks one-sided and two-sided floors and the exclusion flags under `model`.
void check_line_flags(FloatModel model) {
    // One-sided and two-sided.
    const CollisionMesh plain = floor_mesh(10.0f, 0x1f);

    CHECK(!collide_line(plain, {9, 9, 9}, {9, 9, 11}, kNone, model));
    const auto up = collide_line(plain, {9, 9, 9}, {9, 9, 11}, kTwoSided, model);

    CHECK(up && up->point == (P3{9, 9, 10}) && up->surface_id() == -1);
    CHECK(!collide_sphere(plain, {9, 9, 9.6f}, 0.5f, kNone, model));
    CHECK(collide_sphere(plain, {9, 9, 9.6f}, 0.5f, kTwoSided, model).has_value());

    // Exclusion flags.
    // Returns whether a line straight down at (9, 9) hits `mesh` under `flags`; called below.
    auto down = [&](const CollisionMesh& mesh, u32 flags) {
        return collide_line(mesh, {9, 9, 11}, {9, 9, 9}, flags, model).has_value();
    };
    const CollisionMesh typed = floor_mesh(10.0f, 0x4c);

    CHECK(!down(typed, exclude_surface(0xc)));
    CHECK(down(typed, exclude_surface(0xd)));
    CHECK(down(typed, 0xd24));
    CHECK(down(typed, kExcludeHighBit));
    const CollisionMesh high = floor_mesh(10.0f, 0x80);

    CHECK(!down(high, kExcludeHighBit));
    CHECK(!down(high, 0x24));
    CHECK(down(high, kNone));
    CHECK(!collide_sphere(high, {9, 9, 10.3f}, 0.5f, 0x24, model));
    CHECK(collide_sphere(high, {9, 9, 10.3f}, 0.5f, kNone, model).has_value());
}

// Checks how a quad splits into triangles, and that the edge tests are inclusive, under `model`.
void check_line_quad_and_edges(FloatModel model) {
    // A quad splits (v0, v1, v2) + (v0, v2, v3).
    const CollisionMesh quad = make_mesh({make_cell(
        {2, 2, 2}, {{8, 8, 10}, {8, 12, 10}, {12, 12, 10}, {12, 8, 10}}, {}, {{{0, 1, 2, 3}, 0x05}}
    )});
    const auto upper = collide_line(quad, {9, 11, 11}, {9, 11, 9}, kNone, model);

    CHECK(upper && upper->triangle[2] == (P3{12, 12, 10}) && upper->triangle[1] == (P3{8, 12, 10}));
    const auto lower = collide_line(quad, {11, 9, 11}, {11, 9, 9}, kNone, model);

    CHECK(lower && lower->triangle[1] == (P3{12, 12, 10}) && lower->triangle[2] == (P3{12, 8, 10}));
    CHECK(lower && lower->kind == 0x1005);

    // The edge tests are inclusive: the hypotenuse, the edge x = 8, vertex v0.
    const CollisionMesh one = floor_mesh(10.0f, 1);

    // Each of the three points on an edge hits.
    for (const auto& p : std::array<std::array<float, 2>, 3>{{{10, 10}, {8, 9}, {8, 8}}}) {
        const auto hit = collide_line(one, {p[0], p[1], 11}, {p[0], p[1], 9}, kNone, model);

        CHECK(hit && hit->point == (P3{p[0], p[1], 10}));
    }

    CHECK(!collide_line(one, {10, 10.001f, 11}, {10, 10.001f, 9}, kNone, model));
}

// Checks a line's hit on a floor, its misses, sidedness, exclusion flags, quads and edges.
void check_line(FloatModel model) {
    const CollisionMesh m = floor_mesh(10.0f, 0x21);
    const auto h = collide_line(m, {9, 9, 11}, {9, 9, 9}, kNone, model);

    CHECK(h.has_value());

    // The hit's fields are read only when there is one.
    if (h) {
        CHECK((h->point == P3{9, 9, 10}));
        CHECK(h->kind == 0x1021);
        CHECK(h->surface_id() == 1 && h->sound_class() == 1);
        CHECK(h->best == 0.5f);
        CHECK(!h->pushed_centre);
        // (v2 - v0) x (v1 - v0) in x1024 units: (0, 0, 4096^2).
        CHECK((h->normal == P3{0, 0, 16'777'216.0f}));
        CHECK((h->triangle[0] == P3{8, 8, 10} && h->triangle[1] == P3{8, 12, 10}));
        CHECK((h->triangle[2] == P3{12, 8, 10}));
    }

    // Short of the floor, beside the triangle, leaving the world.
    CHECK(!collide_line(m, {9, 9, 11}, {9, 9, 10.5f}, kNone, model));
    CHECK(!collide_line(m, {11.5f, 11.5f, 11}, {11.5f, 11.5f, 9}, kNone, model));
    CHECK(!collide_line(m, {9, 9, 11}, {9, 9, -1}, kNone, model));
    CHECK(!collide_line(m, {9, 9, 11}, {9, 9, 1024}, kNone, model));
    CHECK(!collide_line(m, {9, 9, 11}, {9, 9, 9}, kSkipWorld, model));
    // Zero length (the same x1024 integer point) never hits.
    CHECK(!collide_line(m, {9, 9, 10}, {9, 9, 10}, kTwoSided, model));
    CHECK(!collision_line_cells({9, 9, 10}, {9, 9, 10.0002f}, model));

    check_line_flags(model);
    check_line_quad_and_edges(model);
}

// Checks which of two equal hits in two cells wins under `model`, and that a nearer one does.
void check_line_walk_ties(FloatModel model) {
    // The slope z = 15.25 - x / 2 over x 8..16 stored in cells (2,2,2) type 1
    // and (3,2,2) type 2. The line finds it in (2,2,2) at x 13 (t 0.75); the
    // copy in (3,2,2), entered at t 0.5, is at the same t and not strictly
    // nearer, so it loses.
    const std::vector<P3> tri{{8, 6, 11.25f}, {8, 14, 11.25f}, {16, 6, 7.25f}};
    const P3 a{10, 9, 11};
    const P3 b{14, 9, 8};
    const auto cells = collision_line_cells(a, b, model);

    CHECK(cells && cells->size() == 2);

    // The two cells are read only when both are there.
    if (cells && cells->size() == 2) {
        CHECK(((*cells)[0].cell == std::array<s32, 3>{2, 2, 2}));
        CHECK(((*cells)[1].cell == std::array<s32, 3>{3, 2, 2}));
    }

    // Returns a mesh of the slope in (2,2,2) and `second` in (3,2,2); called below.
    auto two_cells = [&](const std::vector<P3>& second) {
        return make_mesh(
            {make_cell({2, 2, 2}, tri, {{{0, 1, 2, 0}, 1}}),
             make_cell({3, 2, 2}, second, {{{0, 1, 2, 0}, 2}})}
        );
    };
    auto h = collide_line(two_cells(tri), a, b, kNone, model);

    CHECK(h && h->kind == 0x1001 && h->best == 0.75f);
    CHECK(h && close(h->point, {13, 9, 8.75f}, 1e-4f));
    // Raise the second copy by 1/64: strictly nearer, it wins.
    std::vector<P3> raised = tri;

    // Each vertex of the copy, 1/64 higher.
    for (P3& v : raised) {
        v[2] += 1.0f / 64.0f;
    }

    h = collide_line(two_cells(raised), a, b, kNone, model);
    CHECK(h && h->kind == 0x1002 && h->best < 0.75f);
}

// Checks where the walk stops under `model`, and that faces outside a cell's stretch are culled.
void check_line_walk_stops(FloatModel model) {
    // The walk stops once the next cell starts behind the hit: (2,2,2) has a
    // floor at z 10.75 hit at t 0.25; (3,2,2) a slope the line crosses earlier,
    // at t 1/6, never visited.
    const P3 a2{9, 9, 11.5f};
    const P3 b2{15, 9, 8.5f};
    const std::vector<P3> low{{8, 8, 10.75f}, {8, 12, 10.75f}, {12, 8, 10.75f}};
    const std::vector<P3> slope{{8, 6, 13}, {8, 14, 13}, {16, 6, 5}};

    const CollisionMesh both = make_mesh(
        {make_cell({2, 2, 2}, low, {{{0, 1, 2, 0}, 1}}),
         make_cell({3, 2, 2}, slope, {{{0, 1, 2, 0}, 2}})}
    );
    auto h = collide_line(both, a2, b2, kTwoSided, model);

    CHECK(h && h->kind == 0x1001 && h->best == 0.25f);
    const CollisionMesh only_slope = make_mesh({make_cell({3, 2, 2}, slope, {{{0, 1, 2, 0}, 2}})});

    h = collide_line(only_slope, a2, b2, kTwoSided, model);
    CHECK(h && h->kind == 0x1002 && std::fabs(h->best - 1.0f / 6.0f) < 1e-6f);
    CHECK(h && close(h->point, {10, 9, 11}, 1e-4f));
    // A face whose box misses the cell's stretch of segment is culled by the
    // outcodes, though the infinite segment would hit it.
    const std::vector<P3> flat{{8, 6, 11}, {8, 14, 11}, {16, 6, 11}};

    CHECK(!collide_line(
        make_mesh({make_cell({3, 2, 2}, flat, {{{0, 1, 2, 0}, 2}})}), a2, b2, kTwoSided, model
    ));
    CHECK(collide_line(
              make_mesh({make_cell({2, 2, 2}, flat, {{{0, 1, 2, 0}, 2}})}), a2, b2, kTwoSided, model
    )
              .has_value());
}

// Checks the order the walk enters cells in under `model`, and where it ends.
void check_line_walk_order(FloatModel model) {
    // The walk order: ties go x, y, z.
    // Returns each cell the walk from `p` to `q` enters, with its t; called by the checks below.
    auto walk = [&](const P3& p, const P3& q) {
        std::vector<std::pair<float, std::array<s32, 3>>> out;

        // Each cell in walk order, or none when the line leaves the world.
        for (const auto& c :
             collision_line_cells(p, q, model).value_or(std::vector<CollisionLineCell>{})) {
            out.push_back({c.t_enter, c.cell});
        }

        return out;
    };
    using Walk = std::vector<std::pair<float, std::array<s32, 3>>>;
    CHECK(
        (walk({1, 1, 1}, {9, 9, 1})
         == Walk{
             {0.0f, {0, 0, 0}},
             {0.375f, {1, 0, 0}},
             {0.375f, {1, 1, 0}},
             {0.875f, {2, 1, 0}},
             {0.875f, {2, 2, 0}}
         })
    );
    CHECK(
        (walk({3, 3, 3}, {5, 5, 5})
         == Walk{{0.0f, {0, 0, 0}}, {0.5f, {1, 0, 0}}, {0.5f, {1, 1, 0}}, {0.5f, {1, 1, 1}}})
    );
    CHECK(
        (walk({9, 9, 1}, {1, 7, 1})
         == Walk{{0.0f, {2, 2, 0}}, {0.125f, {1, 2, 0}}, {0.5f, {1, 1, 0}}, {0.625f, {0, 1, 0}}})
    );
    // Ending on a plane: that crossing is t = 1, which ends the walk...
    CHECK((walk({2, 1, 1}, {4, 1, 1}) == Walk{{0.0f, {0, 0, 0}}}));
    // ... unless the truncating reciprocal lands just below 1: 1/3072 rounds
    // toward zero, so (4096 - 1024) * (1/3072) = 0.99999994.
    CHECK((walk({1, 1, 1}, {4, 1, 1}) == Walk{{0.0f, {0, 0, 0}}, {0.99999994f, {1, 0, 0}}}));
    CHECK(!collision_line_cells({1, 1, 1}, {-1, 1, 1}, model));
}

// Checks the cells a line walks, which of two equal hits wins, where the walk stops, and its order.
void check_line_walk() {
    const FloatModel model = FloatModel::Console;

    check_line_walk_ties(model);
    check_line_walk_stops(model);
    check_line_walk_order(model);
}

// Checks that the nearer of two floors in one cell wins under `model`, and the cells a sphere
// gathers.
void check_two_floors(FloatModel model) {
    // Two floors in one cell: the nearer wins.
    const CollisionMesh two = make_mesh({make_cell(
        {2, 2, 2},
        {{8, 8, 10}, {8, 12, 10}, {12, 8, 10}, {8, 8, 10.25f}, {8, 12, 10.25f}, {12, 8, 10.25f}},
        {{{0, 1, 2, 0}, 1}, {{3, 4, 5, 0}, 2}}
    )});
    const auto h = collide_sphere(two, {9, 9, 10.5f}, 1.0f, kNone, model);

    CHECK(h && h->kind == 0x1002 && h->point == (P3{9, 9, 10.25f}));
    CHECK(
        (collision_sphere_cells({9, 9, 10.5f}, 1.0f, model)
         == std::vector<std::array<s32, 3>>{{2, 2, 2}})
    );
    const auto corner = collision_sphere_cells({8, 8, 8}, 0.5f, model);

    CHECK(corner && corner->size() == 8 && (*corner)[1] == (std::array<s32, 3>{2, 1, 1}));
}

// Checks capsules against a floor, a wall and a ceiling under `model`.
void check_capsules(FloatModel model) {
    const float k = std::bit_cast<float>(kCollisionBestShrinkBits);
    const CollisionMesh m = floor_mesh(10.0f, 3);
    // The capsule: a floor 0.3 below the base.
    auto h = collide_capsule(m, {9, 9, 10.3f}, 1.5f, 0.5f, kNone, model);

    CHECK(h && h->point == (P3{9, 9, 10}));
    CHECK(
        h && h->pushed_centre
        && close(*h->pushed_centre, {9, 9, 10.0f + 0.5f / std::sqrt(k)}, 1e-5f)
    );
    // A wall x = 11 facing -x.
    const CollisionMesh wall = make_mesh(
        {make_cell({2, 2, 2}, {{11, 8, 8}, {11, 12, 8}, {11, 8, 12}}, {{{0, 1, 2, 0}, 4}})}
    );
    h = collide_capsule(wall, {10.6f, 9, 8.5f}, 2.0f, 0.5f, kNone, model);
    CHECK(h && close(h->point, {11, 9, 8.5f}, 1e-5f));
    CHECK(
        h && h->pushed_centre
        && close(*h->pushed_centre, {11.0f - 0.5f / std::sqrt(k), 9, 8.5f}, 1e-4f)
    );
    CHECK(!collide_capsule(wall, {11.4f, 9, 8.5f}, 2.0f, 0.5f, kNone, model));
    // A ceiling only in cell (2,2,3): the gathering tests the base sphere only.
    const CollisionMesh ceiling = make_mesh(
        {make_cell({2, 2, 3}, {{8, 8, 12.5f}, {12, 8, 12.5f}, {8, 12, 12.5f}}, {{{0, 1, 2, 0}, 1}})}
    );
    const auto gathered = collision_capsule_cells({9, 9, 9}, 3.3f, 0.5f, model);

    CHECK(
        gathered
        && std::find(gathered->begin(), gathered->end(), std::array<s32, 3>{2, 2, 3})
               == gathered->end()
    );
    CHECK(!collide_capsule(ceiling, {9, 9, 9}, 3.3f, 0.5f, kNone, model));
    h = collide_capsule(ceiling, {9, 9, 11.8f}, 0.5f, 0.5f, kNone, model);
    CHECK(h && close(h->point, {9, 9, 12.5f}, 1e-5f));
}

// Checks spheres and capsules against floors, edges, walls and ceilings, and the cells they gather.
void check_volumes(FloatModel model) {
    const float k = std::bit_cast<float>(kCollisionBestShrinkBits);
    const CollisionMesh m = floor_mesh(10.0f, 3);
    auto h = collide_sphere(m, {9, 9, 10.5f}, 1.0f, kNone, model);

    CHECK(h && h->point == (P3{9, 9, 10}) && h->kind == 0x1003);

    // The distance and push are read only when there is a hit.
    if (h) {
        // best = 0.99951 * (0.5 * 1024)^2; pushed = hit + (c - hit) * r / sqrt(best).
        CHECK(std::fabs(h->best - k * 512.0f * 512.0f) < 0.1f);
        CHECK(
            h->pushed_centre && close(*h->pushed_centre, {9, 9, 10.0f + 1.0f / std::sqrt(k)}, 1e-5f)
        );
        CHECK(h->pushed_centre && (*h->pushed_centre)[2] > 11.0f);
    }

    CHECK(!collide_sphere(m, {9, 9, 10.5f}, 0.49f, kNone, model));
    // Beside the hypotenuse: the nearest point is on the edge.
    h = collide_sphere(m, {10.5f, 10.5f, 10}, 1.0f, kTwoSided, model);
    CHECK(h && h->point == (P3{10, 10, 10}));

    // The push is read only when there is a hit with one.
    if (h && h->pushed_centre) {
        const float s = 1.0f / std::sqrt(2.0f) / std::sqrt(k);

        CHECK(close(*h->pushed_centre, {10 + s, 10 + s, 10}, 1e-4f));
    }

    CHECK(!collide_sphere(m, {9, 9, 10.5f}, 0.0f, kNone, model));
    CHECK(!collide_sphere(m, {0.5f, 9, 10.5f}, 1.0f, kNone, model));

    check_two_floors(model);
    check_capsules(model);
}

// Checks that an expanded leaf walks all of its 300 faces, where a retail one walks the low byte.
void check_extended_face_count(FloatModel model) {
    std::vector<Face> faces(299, Face{{0, 1, 2, 0}, 31});

    faces.push_back(Face{{3, 4, 5, 0}, 31});
    CollisionMesh mesh = make_mesh({make_cell(
        {2, 2, 2},
        {{11, 11, 10}, {11, 12, 10}, {12, 11, 10}, {8, 8, 10}, {8, 12, 10}, {12, 8, 10}},
        faces
    )});
    CHECK(mesh.cells[0].header.face_count == 300);
    // The only face under the ray is record 299. A retail leaf is walked as the console walks it,
    // by the count's low byte (44 faces), so the ray misses; an expanded leaf walks all 300.
    CHECK(!collide_line(mesh, {9, 9, 11}, {9, 9, 9}, kNone, model).has_value());
    mesh.cells[0].header.extended = true;
    CHECK(collide_line(mesh, {9, 9, 11}, {9, 9, 9}, kNone, model).has_value());
}

// Checks the hero's collision groups.
void check_hero_groups(FloatModel model) {
    const float k = std::bit_cast<float>(kCollisionBestShrinkBits);

    // Returns a vertex in the hero group's units of 1/64; called below.
    auto v = [](float x, float y, float z) {
        return std::array<u16, 3>{
            static_cast<u16>(x * 64.0f), static_cast<u16>(y * 64.0f), static_cast<u16>(z * 64.0f)
        };
    };
    HeroCollisionGroup g;

    g.sphere = {640, 640, 640, 192};
    g.triangle_count = 1;
    g.vertex_count = 3;
    g.vertices = {v(8, 8, 10), v(8, 12, 10), v(12, 8, 10)};
    g.triangles = {{0, 1, 2}};
    CollisionMesh m;

    m.hero_group_count = 1;
    m.hero_groups.push_back(g);
    const auto h = collide_sphere_hero_groups(m, {9, 9, 10.3f}, 0.5f, model);

    CHECK(h && h->kind == 0x1000);
    CHECK(h && close(h->point, {9, 9, 10}, 1e-5f));
    CHECK(
        h && h->pushed_centre
        && close(*h->pushed_centre, {9, 9, 10.0f + 0.5f / std::sqrt(k)}, 1e-4f)
    );
    CHECK(!collide_sphere_hero_groups(m, {9, 9, 10.6f}, 0.5f, model));
    CHECK(!collide_sphere_hero_groups(m, {9, 9, 9.7f}, 0.5f, model));
    CHECK(!collide_sphere_hero_groups(m, {30, 30, 10.3f}, 0.5f, model));
}

// Characterisation tests: they pin today's behaviour of the block reader and the queries for the
// conventions refactor.

// Whether the synthetic block, changed by `edit`, fails to parse.
template <typename F>
bool refused_after(F edit) {
    ByteWriter w;

    w.bytes() = synthetic_block();
    edit(w);

    return !parses(w.bytes());
}

// The synthetic block with an RLCI leaf table at 0x200 and an RLCT slab table at 0x210: the cells'
// words index the leaf table, the root's entries the slab table.
std::vector<u8> indexed_block() {
    ByteWriter w;

    w.bytes() = synthetic_block();
    w.put_at<u32>(8, 0x49434C52u);
    w.put_at<u32>(12, 0x200);
    w.put_at<u32>(16, 0x54434C52u);
    w.put_at<u32>(20, 0x210);
    w.put_at<u32>(0x200, 2);
    w.put_at<u32>(0x204, 0x40);
    w.put_at<u32>(0x208, 0x80);
    w.put_at<u32>(0x210, 2);
    w.put_at<u32>(0x214, 0);
    w.put_at<u32>(0x218, 0x10);
    w.put_at<u32>(0x40 + 0x24, 1u << 8 | 2);
    w.put_at<u32>(0x40 + 0x2c, 2u << 8 | 2);

    return std::move(w.bytes());
}

// The tables give the leaf and slab offsets; the cells read as without them.
void test_rlci_and_rlct_tables_resolve_the_offsets() {
    const CollisionMesh c = read_collision(Game::Rac1, indexed_block());

    CHECK(c.has_extended_leaf_index && c.has_extended_slab_index);
    CHECK((c.extended_leaf_offsets == std::vector<u32>{0x40, 0x80}));
    CHECK((c.extended_slab_offsets == std::vector<u32>{0, 0x10}));
    CHECK(c.slabs.size() == 1 && c.slabs[0].offset == 0x10);
    CHECK(c.cells.size() == 2 && c.cells[1].resolved_leaf_offset == 0x80);
    CHECK(c.cells.size() == 2 && c.cells[1].leaf_word == (2u << 8 | 2));
}

// A table inside the mesh, a leaf table too large or misaligned, a slab table of the wrong count or
// misaligned, and a leaf index of 0 or past the table are refused.
void test_bad_offset_tables_are_refused() {
    const auto indexed = [](auto edit) {
        ByteWriter w;

        w.bytes() = indexed_block();
        edit(w);

        return !parses(w.bytes());
    };

    CHECK(indexed([](ByteWriter& w) { w.put_at<u32>(12, 0x100); }));
    CHECK(indexed([](ByteWriter& w) { w.put_at<u32>(20, 0x100); }));
    CHECK(indexed([](ByteWriter& w) { w.put_at<u32>(0x200, 0x1000000); }));
    CHECK(indexed([](ByteWriter& w) { w.put_at<u32>(0x204, 0x44); }));
    CHECK(indexed([](ByteWriter& w) { w.put_at<u32>(0x210, 3); }));
    CHECK(indexed([](ByteWriter& w) { w.put_at<u32>(0x218, 0x12); }));
    CHECK(indexed([](ByteWriter& w) { w.put_at<u32>(0x40 + 0x24, 0u << 8 | 2); }));
    CHECK(indexed([](ByteWriter& w) { w.put_at<u32>(0x40 + 0x24, 3u << 8 | 2); }));
    // With no hero section the leaf table only has to follow the mesh, even inside it.
    CHECK(!indexed([](ByteWriter& w) {
        w.put_at<s32>(4, 0);
        w.put_at<u32>(12, 0x100);
        w.put_at<u32>(0x100, 2);
        w.put_at<u32>(0x104, 0x40);
        w.put_at<u32>(0x108, 0x80);
    }));
}

// An extended leaf (RLCX, size byte 0) with one triangle in place of cell x 12's leaf.
std::vector<u8> extended_leaf_block(u32 marker, u32 size) {
    ByteWriter w;
    const std::size_t leaf = 0x40 + 0xc0;

    w.bytes() = synthetic_block();
    w.put_at<u32>(0x40 + 0x2c, 0xc0u << 8);
    w.put_at<u32>(leaf, marker);
    w.put_at<u32>(leaf + 4, size);
    w.put_at<u32>(leaf + 8, 3);
    w.put_at<u32>(leaf + 12, 1);

    // Vertices 0, 1 and 2 along x, 1 apart.
    for (std::size_t i = 0; i < 3; ++i) {
        w.put_at<u32>(
            leaf + 16 + 4 * i, PackedCollisionVertex::pack(16 * static_cast<s32>(i), 0, 0).word
        );
    }

    w.put_at<std::array<u32, 4>>(leaf + 28, {2, 1, 0, 0x55});

    return std::move(w.bytes());
}

// An extended leaf has 32-bit counts and 16-byte faces with the type at byte 12.
void test_an_extended_leaf_reads_wide_faces() {
    const CollisionMesh c = read_collision(Game::Rac1, extended_leaf_block(0x58434C52u, 48));

    CHECK(c.cells.size() == 2 && c.cells[1].header.extended);
    CHECK(
        c.cells.size() == 2 && c.cells[1].header.face_count == 1 && c.cells[1].vertices.size() == 3
    );
    CHECK(c.cells.size() == 2 && c.cells[1].faces.size() == 1 && c.cells[1].faces[0].type == 0x55);
    CHECK(c.cells.size() == 2 && (c.cells[1].face_indices(0) == std::array<u32, 4>{2, 1, 0, 2}));
}

// An extended leaf with another marker, a size not in quadwords, or too small for its faces, is
// refused.
void test_a_bad_extended_leaf_is_refused() {
    CHECK(!parses(extended_leaf_block(0x58434C53u, 48)));
    CHECK(!parses(extended_leaf_block(0x58434C52u, 40)));
    CHECK(!parses(extended_leaf_block(0x58434C52u, 32)));
    CHECK(!parses(extended_leaf_block(0x58434C52u, 0)));
}

// A block with no mesh offset, or with the hero section before the mesh, is refused; with no hero
// section the mesh runs to the block's end.
void test_the_mesh_and_hero_offsets_are_checked() {
    CHECK(refused_after([](ByteWriter& w) { w.put_at<s32>(0, 0); }));
    CHECK(refused_after([](ByteWriter& w) { w.put_at<s32>(4, 0x20); }));
    ByteWriter w;

    w.bytes() = synthetic_block();
    w.put_at<s32>(4, 0);
    const CollisionMesh c = read_collision(Game::Rac1, w.bytes());

    CHECK(c.cells.size() == 2 && c.hero_group_count == 0 && c.hero_groups.empty());
}

// A negative or huge hero group count, a vertex with a non-zero pad and a triangle index past the
// group's vertices are refused.
void test_bad_hero_groups_are_refused() {
    CHECK(refused_after([](ByteWriter& w) { w.put_at<s32>(0x180, -1); }));
    CHECK(refused_after([](ByteWriter& w) { w.put_at<s32>(0x180, 0x7fffffff); }));
    CHECK(refused_after([](ByteWriter& w) { w.put_at<u16>(0x1a6, 1); }));
    CHECK(refused_after([](ByteWriter& w) { w.put_at<u8>(0x1b9, 3); }));
}

// The skip-world flag makes the sphere, capsule and line queries hit nothing.
void test_skip_world_hits_nothing(FloatModel model) {
    const CollisionMesh m = floor_mesh(10.0f, 3);

    CHECK(!collide_sphere(m, {9, 9, 10.5f}, 1.0f, kSkipWorld, model));
    CHECK(!collide_capsule(m, {9, 9, 10.3f}, 1.5f, 0.5f, kSkipWorld, model));
    CHECK(!collide_line(m, {9, 9, 11}, {9, 9, 9}, kSkipWorld, model));
}

// Beside the x = 8 and y = 8 edges a sphere touches the edge; one out of reach of both misses.
void test_a_sphere_beside_an_edge_touches_it(FloatModel model) {
    const CollisionMesh m = floor_mesh(10.0f, 3);
    const auto x_edge = collide_sphere(m, {7.6f, 9, 10.1f}, 1.0f, kNone, model);
    const auto y_edge = collide_sphere(m, {9, 7.6f, 10.1f}, 1.0f, kNone, model);

    CHECK(x_edge && close(x_edge->point, {8, 9, 10}, 1e-5f));
    CHECK(y_edge && close(y_edge->point, {9, 8, 10}, 1e-5f));
    CHECK(!collide_sphere(m, {8.5f, 7.0f, 10.1f}, 0.9f, kNone, model));
    // Near enough to the plane, but 0.316 from the edge with a radius of 0.31.
    CHECK(!collide_sphere(m, {7.7f, 9, 10.1f}, 0.31f, kNone, model));
}

// A segment rising through a floor hits it only two-sided; one that stays above misses either way.
void test_a_line_from_behind_needs_two_sided(FloatModel model) {
    const CollisionMesh m = floor_mesh(10.0f, 3);
    const auto up = collide_line(m, {9, 9, 9}, {9, 9, 11}, kTwoSided, model);

    CHECK(!collide_line(m, {9, 9, 9}, {9, 9, 11}, kNone, model));
    CHECK(up && close(up->point, {9, 9, 10}, 1e-5f));
    CHECK(!collide_line(m, {9, 9, 11}, {9.5f, 9.5f, 10.5f}, kTwoSided, model));
    // Just above the floor, within the cell's box of it, and ending on it.
    CHECK(!collide_line(m, {9, 9, 10.002f}, {9.5f, 9.5f, 10.001f}, kTwoSided, model));
    CHECK(!collide_line(m, {9, 9, 11}, {9, 9, 10}, kNone, model));
}

// A mesh with an offset table is walked on the wider grid and hits as before; a segment ending on a
// cell boundary with nothing on it misses.
void test_a_line_on_an_expanded_mesh(FloatModel model) {
    CollisionMesh m = floor_mesh(10.0f, 3);

    m.has_extended_slab_index = true;
    const auto h = collide_line(m, {9, 9, 11}, {9, 9, 9}, kNone, model);

    CHECK(h && close(h->point, {9, 9, 10}, 1e-5f));
    CHECK(!collide_line(m, {1, 1, 11}, {1, 1, 8}, kNone, model));
    m.has_extended_slab_index = false;
    m.has_extended_leaf_index = true;
    CHECK(collide_line(m, {9, 9, 11}, {9, 9, 9}, kNone, model));
}

// A capsule wholly below a floor misses one-sided; two-sided its top touches.
void test_a_capsule_below_a_floor(FloatModel model) {
    const CollisionMesh m = floor_mesh(10.0f, 3);
    const auto h = collide_capsule(m, {9, 9, 9.2f}, 0.5f, 0.5f, kTwoSided, model);

    CHECK(!collide_capsule(m, {9, 9, 9.2f}, 0.5f, 0.5f, kNone, model));
    CHECK(h && close(h->point, {9, 9, 10}, 1e-5f));
}

// A slope z = 10 + (x - 8) / 2 over the floor triangle's corners.
CollisionMesh slope_mesh() {
    return make_mesh(
        {make_cell({2, 2, 2}, {{8, 8, 10}, {8, 12, 10}, {12, 8, 12}}, {{{0, 1, 2, 0}, 6}})}
    );
}

// A capsule whose axis meets a slope outside one of its edges touches that edge. Off the
// hypotenuse the point is about 0.02 from the edge's nearest point (10.5, 9.5, 11.25).
void test_a_capsule_beside_a_slope_touches_its_edge(FloatModel model) {
    const CollisionMesh m = slope_mesh();
    const auto hypotenuse = collide_capsule(m, {11.5f, 10.5f, 10}, 4.0f, 2.0f, kNone, model);
    const auto x_edge = collide_capsule(m, {7.5f, 10, 9}, 4.0f, 1.0f, kNone, model);
    const auto y_edge = collide_capsule(m, {10, 7.5f, 9}, 4.0f, 1.0f, kNone, model);

    CHECK(hypotenuse && close(hypotenuse->point, {10.5123f, 9.4877f, 11.2562f}, 1e-3f));
    CHECK(x_edge && close(x_edge->point, {8, 10, 10}, 1e-4f));
    CHECK(y_edge && close(y_edge->point, {10, 8, 11}, 1e-4f));
}

// No hero groups, and triangles with an index past their group's vertices, hit nothing.
void test_hero_groups_without_a_usable_triangle_miss(FloatModel model) {
    CHECK(!collide_sphere_hero_groups(CollisionMesh{}, {9, 9, 10.3f}, 0.5f, model));
    HeroCollisionGroup g;

    g.sphere = {640, 640, 640, 192};
    g.triangle_count = 3;
    g.vertex_count = 3;
    g.vertices = {{512, 512, 640}, {512, 768, 640}, {768, 512, 640}};
    g.triangles = {{3, 1, 2}, {0, 3, 2}, {0, 1, 3}};
    CollisionMesh m;

    m.hero_group_count = 1;
    m.hero_groups.push_back(g);
    CHECK(!collide_sphere_hero_groups(m, {9, 9, 10.3f}, 0.5f, model));
}

// A segment rising mostly in z and y crosses z planes before y ones while y comes before x.
void test_the_line_walk_breaks_ties_toward_z(FloatModel model) {
    const auto cells = collision_line_cells({1, 1, 1}, {2, 6, 17}, model);

    CHECK(cells && !cells->empty());
}

}  // namespace

// Runs each group of checks, those of the queries under both float models.
// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main() {
    check_ps2_float();
    check_packed_vertices();
    check_block();

    // The console's float rules and the native ones.
    for (const FloatModel model : {FloatModel::Console, FloatModel::Native}) {
        check_line(model);
        check_extended_face_count(model);
        check_volumes(model);
        check_hero_groups(model);
        test_skip_world_hits_nothing(model);
        test_a_sphere_beside_an_edge_touches_it(model);
        test_a_line_from_behind_needs_two_sided(model);
        test_a_line_on_an_expanded_mesh(model);
        test_a_capsule_below_a_floor(model);
        test_a_capsule_beside_a_slope_touches_its_edge(model);
        test_hero_groups_without_a_usable_triangle_miss(model);
        test_the_line_walk_breaks_ties_toward_z(model);
    }

    check_line_walk();
    test_rlci_and_rlct_tables_resolve_the_offsets();
    test_bad_offset_tables_are_refused();
    test_an_extended_leaf_reads_wide_faces();
    test_a_bad_extended_leaf_is_refused();
    test_the_mesh_and_hero_offsets_are_checked();
    test_bad_hero_groups_are_refused();

    return openrac::test::result();
}
