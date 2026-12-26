// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Size Matters' mesh packets on synthetic data: the four forms of list and their scales, lists that are
// refused, and the place and colour of a vertex.

#include "assets/geometry/rac5_mesh.h"

#include <cmath>
#include <initializer_list>
#include <vector>

#include "assets/geometry/rac5_shading.h"
#include "tests/check.h"

using namespace openrac::assets;
using namespace openrac::assets::rac5;

namespace {

// UNPACK's command for each format the packets have.
constexpr u32 kPairs16 = 0x65;
constexpr u32 kTriples16 = 0x69;
constexpr u32 kFours32 = 0x6C;
constexpr u32 kFours16 = 0x6D;
constexpr u32 kFours8 = 0x6E;

// Returns whether `f` throws an AssetError.
template <typename F>
bool throws(F&& f) {
    // Only an AssetError counts; anything else is a failure of the test itself.
    try {
        f();
    } catch (const AssetError&) {
        return true;
    }

    return false;
}

// Returns whether two numbers are the same but for rounding.
bool near(f32 a, f32 b) {
    return std::abs(a - b) < 1e-4f;
}

// A list under construction.
class List {
public:
    // Appends one word.
    void word(u32 value) {
        // Low byte first.
        for (int shift = 0; shift < 32; shift += 8) {
            m_bytes.push_back(static_cast<u8>(value >> shift));
        }
    }

    // Sets the quadwords of a vertex, as the game does before the arrays.
    void step(u32 quadwords) { word(0x01000100 | quadwords); }

    // Appends the tag of a strip of `count` vertices with `flags` of PRIM beside its kind.
    void tag(u32 count, u32 flags, u32 kind = 4) {
        word(kFours32 << 24 | 1 << 16 | 0x8000);
        word(count | 0x8000);
        word(3u << 28 | (flags | kind) << 15 | 0x4000);
        word(0x412);
        word(0);
    }

    // Appends an array of `count` elements at `place`, each number `bytes` long, filled up to a word.
    void array(
        u32 command,
        u32 place,
        u32 count,
        std::size_t bytes,
        std::initializer_list<int> values,
        bool is_unsigned = false
    ) {
        word(command << 24 | count << 16 | 0x8000 | (is_unsigned ? 0x4000 : 0) | place);

        // Low byte first.
        for (const int value : values) {
            m_bytes.push_back(static_cast<u8>(value));

            // The second byte of a 16-bit number.
            if (bytes == 2) {
                m_bytes.push_back(static_cast<u8>(value >> 8));
            }
        }

        // The next code starts at a word.
        while (m_bytes.size() % 4 != 0) {
            m_bytes.push_back(0);
        }
    }

    // Appends every code of `other`.
    void append(const List& other) {
        m_bytes.insert(m_bytes.end(), other.m_bytes.begin(), other.m_bytes.end());
    }

    // Returns the list's bytes.
    [[nodiscard]] ByteView view() const { return {m_bytes.data(), m_bytes.size()}; }

private:
    std::vector<u8> m_bytes;
};

// Returns a tie's list of three vertices.
List tie_list() {
    List list;
    list.step(4);
    list.tag(3, 0x18);
    list.step(4);
    list.array(kPairs16, 1, 3, 2, {1024, -512, 0, 0, 0, 0});
    list.array(kFours8, 2, 3, 1, {127, 0, -127, 0, 0, 0, 0, 0, 0, 0, 0, 0});
    list.array(kFours8, 3, 3, 1, {128, 64, 255, 128, 0, 0, 0, 0, 0, 0, 0, 0}, true);
    list.array(kTriples16, 4, 3, 2, {-300, 20, 5, 0, 0, 0, 0, 0, 0});

    return list;
}

// Tests a level's block: packets one after the other, each drawn by a code that starts the program.
void test_a_block_has_several_packets() {
    constexpr u32 kStart = 0x14000000;
    constexpr u32 kGoOn = 0x17000000;
    List block;

    // A constant alone, then two ties.
    block.word(kFours8 << 24 | 1 << 16 | 0x22);
    block.word(0);
    block.word(kStart);
    block.append(tie_list());
    block.word(kGoOn);
    block.append(tie_list());
    block.word(kGoOn);
    const std::vector<MeshPacket> packets = read_mesh(MeshKind::Tie, block.view());

    CHECK(packets.size() == 2);
    CHECK(
        packets.at(1).vertices.size() == 3 && near(packets.at(1).vertices[0].position[0], -300.0f)
    );
    CHECK(read_mesh(MeshKind::Tie, {}).empty());

    // A third one that nothing draws.
    block.append(tie_list());
    CHECK(throws([&] { read_mesh(MeshKind::Tie, block.view()); }));
}

// Tests a tie's packet: every array and its scale.
void test_a_tie_has_a_normal_and_a_colour() {
    const MeshPacket packet = read_mesh_packet(MeshKind::Tie, tie_list().view());

    CHECK(packet.vertices.size() == 3);
    CHECK(packet.textured && !packet.fogged && !packet.blended);
    const MeshVertex& v = packet.vertices[0];
    CHECK(near(v.uv[0], 1.0f) && near(v.uv[1], -0.5f));
    CHECK(near(v.normal[0], 1.0f) && near(v.normal[2], -1.0f));
    CHECK(near(v.colour[0], 1.0f) && near(v.colour[1], 0.5f) && near(v.colour[2], 255.0f / 128.0f));
    CHECK(near(v.position[0], -300.0f) && near(v.position[1], 20.0f) && near(v.position[2], 5.0f));
}

// Tests a static mesh's packet, whose positions have a fourth number.
void test_a_static_mesh_has_a_colour() {
    List list;
    list.tag(1, 0x70);
    list.step(3);
    list.array(kPairs16, 1, 1, 2, {256, 512});
    list.array(kFours8, 2, 1, 1, {128, 128, 128, 0}, true);
    list.array(kFours16, 3, 1, 2, {1, 2, 3, 128});
    const MeshPacket packet = read_mesh_packet(MeshKind::Static, list.view());

    CHECK(packet.textured && packet.fogged && packet.blended);
    const MeshVertex& v = packet.vertices.at(0);
    CHECK(near(v.uv[0], 1.0f) && near(v.uv[1], 2.0f));
    CHECK(near(v.position[2], 3.0f) && near(v.projected_alpha, 0.5f) && near(v.colour[3], 0.0f));
}

// Tests a shrub's packet.
void test_a_shrub_has_a_normal() {
    List list;
    list.tag(1, 0x10);
    list.step(3);
    list.array(kPairs16, 1, 1, 2, {1024, 0});
    list.array(kFours8, 2, 1, 1, {0, 127, 0, 0});
    list.array(kTriples16, 3, 1, 2, {16'384, -32'768, 0});
    const MeshVertex v = read_mesh_packet(MeshKind::Shrub, list.view()).vertices.at(0);

    CHECK(near(v.position[0], 0.5f) && near(v.position[1], -1.0f) && near(v.normal[1], 1.0f));
}

// Returns a character's list of one vertex whose normal follows the bone at `bone`.
List skinned_list(int bone) {
    List out;
    // A constant of the vertex program, which is passed over.
    out.word(kFours8 << 24 | 1 << 16 | 0x22);
    out.word(0);
    out.tag(1, 0x10);
    out.step(5);
    out.array(kFours8, 1, 1, 1, {127, 0, 0, 0});
    out.array(kFours8, 2, 1, 1, {0, 0, 127, bone});
    out.array(kFours16, 3, 1, 2, {512, 1024, 0, 127});
    out.array(kTriples16, 5, 1, 2, {16'384, 0, 32'767});

    return out;
}

// Tests a character's packet: weights in two arrays, the bone beside the normal.
void test_a_skinned_mesh_has_bones() {
    const MeshVertex v =
        read_mesh_packet(MeshKind::Skinned, skinned_list(10).view()).vertices.at(0);

    CHECK(v.bone == 2);
    CHECK(near(v.weights[0], 1.0f) && near(v.weights[4], 0.0f) && near(v.weights[5], 1.0f));
    CHECK(near(v.position[0], 0.0f) && near(v.position[1], -1.0f) && near(v.uv[1], 1.0f));
    // A seventh bone.
    CHECK(throws([] { read_mesh_packet(MeshKind::Skinned, skinned_list(30).view()); }));
}

// Tests that a list of another form is refused.
void test_other_lists_are_refused() {
    // Another kind's list, no list, and one that is cut.
    CHECK(throws([] { read_mesh_packet(MeshKind::Shrub, tie_list().view()); }));
    CHECK(throws([] { read_mesh_packet(MeshKind::Tie, ByteView{}); }));
    CHECK(throws([] {
        const List list = tie_list();
        read_mesh_packet(MeshKind::Tie, list.view().sub(0, list.view().size() - 24));
    }));

    // Triangles that are not a strip.
    CHECK(throws([] {
        List list;
        list.tag(3, 0x10, 3);
        read_mesh_packet(MeshKind::Tie, list.view());
    }));
}

// Returns a matrix that leaves everything where it is.
Matrix unit() {
    return {Vector4{1, 0, 0, 0}, Vector4{0, 1, 0, 0}, Vector4{0, 0, 1, 0}, Vector4{0, 0, 0, 1}};
}

// Returns a state with matrices that change nothing.
MeshState plain_state() {
    MeshState state;
    state.world = state.view = state.projection = state.screen = unit();

    return state;
}

// Tests a tie's colour: lights, ambient, tint, added colour, the limit, the vertex's own colour.
void test_a_tie_is_lit() {
    MeshState state = plain_state();
    state.world[3] = {10.0f, 0.0f, 0.0f, 1.0f};
    // The first light shines along x, the second against it.
    state.light_directions[0] = {1.0f, -1.0f, 0.0f};
    state.light_colours[0] = {100.0f, 50.0f, 400.0f};
    state.light_colours[1] = {200.0f, 200.0f, 200.0f};
    state.ambient = {20.0f, 20.0f, 20.0f, 128.0f};
    state.tint = {0.5f, 1.0f, 1.0f, 0.5f};
    state.added = {5.0f, 0.0f, 0.0f};
    MeshVertex vertex;
    vertex.position = {1.0f, 2.0f, 3.0f};
    vertex.normal = {1.0f, 0.0f, 0.0f};
    vertex.colour = {1.0f, 0.5f, 1.0f, 1.0f};
    const ShadedVertex out = shade_mesh_vertex(MeshKind::Tie, state, vertex);

    CHECK(near(out.position[0], 11.0f) && near(out.position[2], 3.0f));
    CHECK(near(out.colour[0], 65.0f) && near(out.colour[1], 35.0f));
    CHECK(near(out.colour[2], 254.0f) && near(out.colour[3], 64.0f));

    // Projected: no light, and only what faces up shows.
    state.projected = unit();
    vertex.normal = {0.0f, 0.5f, 0.0f};
    const ShadedVertex over = shade_mesh_vertex(MeshKind::Tie, state, vertex);
    CHECK(near(over.uv[0], 1.0f) && near(over.uv[2], 3.0f));
    CHECK(
        near(over.colour[0], 20.0f) && near(over.colour[3], 64.0f) && near(over.position[2], 3.025f)
    );
}

// Tests a static mesh's colour: its own times the tint, and the point light over the distance squared.
void test_a_static_mesh_takes_a_point_light() {
    MeshState state = plain_state();
    state.tint = {1.0f, 1.0f, 0.5f, 1.0f};
    state.position_scale = 0.5f;
    state.point_light = PointLight{{0.0f, 0.0f, 0.0f}, 2.0f, {80.0f, 0.0f, 4000.0f}};
    MeshVertex vertex;
    vertex.position = {4.0f, 0.0f, 0.0f};
    const ShadedVertex out = shade_mesh_vertex(MeshKind::Static, state, vertex);

    CHECK(
        near(out.colour[0], 138.0f) && near(out.colour[1], 128.0f) && near(out.colour[2], 255.0f)
    );
}

// Tests that a point light with neither colour nor falloff, which most static meshes have, adds
// nothing: over 0 the console's result times 0 is 0.
void test_a_static_mesh_without_a_point_light_keeps_its_colour() {
    MeshState state = plain_state();
    state.point_light = PointLight{};
    MeshVertex vertex;
    vertex.position = {4.0f, 0.0f, 0.0f};
    vertex.colour = {0.5f, 1.0f, 0.25f, 1.0f};
    const ShadedVertex out = shade_mesh_vertex(MeshKind::Static, state, vertex);

    CHECK(near(out.colour[0], 64.0f) && near(out.colour[1], 128.0f) && near(out.colour[2], 32.0f));

    // A light with a colour, at the vertex itself: as bright as a static mesh gets.
    state.point_light = PointLight{{0.0f, 0.0f, 0.0f}, 1.0f, {1.0f, 0.0f, 0.0f}};
    vertex.position = {0.0f, 0.0f, 0.0f};
    const ShadedVertex lit = shade_mesh_vertex(MeshKind::Static, state, vertex);

    CHECK(near(lit.colour[0], 255.0f) && near(lit.colour[1], 128.0f));
}

// Tests a character: one bone, then two that share the vertex.
void test_a_skinned_mesh_follows_its_bones() {
    MeshState state = plain_state();
    state.bones[0].matrix = unit();
    state.bones[1].matrix = unit();
    state.bones[1].matrix[3] = {8.0f, 0.0f, 0.0f, 1.0f};
    MeshVertex vertex;
    vertex.bone = 1;
    vertex.weights = {0.75f, 0.25f};
    CHECK(near(shade_mesh_vertex(MeshKind::Skinned, state, vertex).position[0], 8.0f));
    state.several_bones = true;
    CHECK(near(shade_mesh_vertex(MeshKind::Skinned, state, vertex).position[0], 2.0f));
}

// Tests fog: at every vertex of a tie, at the origin of a shrub, never outside 0 to 255.
void test_fog_is_by_depth() {
    MeshState state = plain_state();
    // The depth is 1 plus z.
    state.projection[2][3] = 1.0f;
    state.fog_base = 100.0f;
    state.fog_slope = 200.0f;
    MeshVertex vertex;
    vertex.position = {0.0f, 0.0f, 3.0f};
    CHECK(near(shade_mesh_vertex(MeshKind::Tie, state, vertex).fog, 150.0f));
    CHECK(near(shade_mesh_vertex(MeshKind::Shrub, state, vertex).fog, 255.0f));
}

}  // namespace

int main() {
    test_a_tie_has_a_normal_and_a_colour();
    test_a_static_mesh_has_a_colour();
    test_a_shrub_has_a_normal();
    test_a_skinned_mesh_has_bones();
    test_other_lists_are_refused();
    test_a_block_has_several_packets();
    test_a_tie_is_lit();
    test_a_static_mesh_takes_a_point_light();
    test_a_static_mesh_without_a_point_light_keeps_its_colour();
    test_a_skinned_mesh_follows_its_bones();
    test_fog_is_by_depth();

    return openrac::test::result();
}
