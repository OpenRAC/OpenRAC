// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Precomputed occlusion on a hand-made grid: the Z -> Y -> X tree and its
// cells, the octant override, the gameplay mappings and how objects resolve
// to visibility bits. The test_ functions pin today's behaviour for the conventions refactor
// (characterisation tests).

#include "assets/world/occlusion.h"

#include "tests/check.h"

using namespace openrac::assets;

namespace {

// Cells (30, 20, 10) -> mask 0 and (32, 20, 10) -> mask 1; (31, 20, 10) is
// empty (0xffff), row y = 21 and layer z = 11 have no node.
std::vector<u8> grid_block() {
    ByteWriter w;

    w.put<s32>(0x40);      // masks offset
    w.put<u16>(10);        // z base
    w.put<u16>(2);         // z slots
    w.put<u16>(0x10 / 4);  // z 10 -> the y node at 0x10
    w.put<u16>(0);         // z 11: none
    w.resize(0x10);
    w.put<u16>(20);  // y base
    w.put<u16>(2);
    w.put<u16>(0x18 / 4);  // y 20 -> the x node at 0x18
    w.put<u16>(0);
    w.put<u16>(30);  // x base
    w.put<u16>(3);
    w.put<u16>(0);
    w.put<u16>(0xffff);
    w.put<u16>(1);
    w.resize(0x40);
    OcclusionMask a{};

    a[0] = 0x01;
    OcclusionMask b{};

    b[1] = 0x04;
    w.put(a);
    w.put(b);

    return w.bytes();
}

// Checks the grid's cells, masks and lookups, the world to cell step, and a bad mask offset.
void grid() {
    const auto block = grid_block();
    const OcclusionGrid g = read_occlusion_grid(Game::Rac1, block);

    CHECK((g.cells == std::vector<OcclusionCell>{{30, 20, 10, 0}, {32, 20, 10, 1}}));
    CHECK(g.masks.size() == 2 && g.masks[1][1] == 0x04);
    CHECK(g.lookup(30, 20, 10) == u16{0});
    CHECK(g.lookup(32, 20, 10) == u16{1});
    CHECK(!g.lookup(31, 20, 10));
    CHECK(!g.lookup(30, 21, 10));
    CHECK(!g.lookup(30, 20, 11));
    CHECK(!g.lookup(29, 20, 10));
    // Cells are 4 units: world (121.5, 83, 40.9) is cell (30, 20, 10).
    const auto cell = g.cell_for({121.5f, 83.0f, 40.9f});

    CHECK(cell && cell->mask == 0);
    CHECK(
        (occlusion_cell_coords({-1.0f, 7.9f, 8.0f}) == std::array<s32, 3>{0, 1, 2})
    );  // truncation
    std::vector<u8> bad = block;

    bad[0] = 4;  // a mask offset inside the header
    bool refused = false;

    // The grid with the bad offset is refused.
    try {
        read_occlusion_grid(Game::Rac1, bad);
    } catch (const AssetError&) {
        refused = true;
    }

    CHECK(refused);
}

// Checks which of the eight octant masks a position picks.
void octants() {
    ByteWriter w;

    // The centre (10, 20, 30) and a pad.
    for (const f32 c : {10.0f, 20.0f, 30.0f, 0.0f}) {
        w.put(c);
    }

    // Eight masks, octant i's first byte i.
    for (u8 i = 0; i < 8; ++i) {
        OcclusionMask m{};

        m[0] = i;
        w.put(m);
    }

    const OcclusionOctants o = read_occlusion_octants(Game::Rac1, w.bytes());

    // (x > cx) * 4 + (y > cy) * 2 + (z > cz), strictly.
    CHECK(o.mask_for({11, 0, 0})[0] == 4);
    CHECK(o.mask_for({0, 21, 31})[0] == 3);
    CHECK(o.mask_for({10, 20, 30})[0] == 0);
}

// Returns the gameplay mappings of two tfrags, two ties and one moby, after checking their counts.
OcclusionMappings mappings() {
    ByteWriter w;

    w.put<s32>(2);  // tfrags
    w.put<s32>(2);  // ties
    w.put<s32>(1);  // mobys
    w.resize(0x10);

    // The rows in order: the tfrags', the ties', then the moby's.
    for (const std::array<s32, 2>& r :
         {std::array<s32, 2>{3, 0}, {9, 1}, {17, 500}, {18, 501}, {40, 77}}) {
        w.put(r[0]);  // bit
        w.put(r[1]);  // key
    }

    const auto m = read_occlusion_mappings(Game::Rac1, w.bytes());

    CHECK(m.tfrag.size() == 2 && m.tie.size() == 2 && m.moby.size() == 1);

    return m;
}

// Checks a bit's byte and place in the mask, and the always-drawn bit.
void bits() {
    const OcclusionBits b = OcclusionBits::from_bit(10);

    CHECK(b.byte() == 1 && b.bit() == 4);
    OcclusionMask frame{};

    CHECK(!b.visible(frame));
    frame[1] = 4;
    CHECK(b.visible(frame));
    CHECK(!OcclusionBits::always().visible(frame));
    CHECK(OcclusionBits::always().visible(with_always_bit(frame)));
}

// Checks how tfrags, ties and mobys find their visibility bits, and the fallbacks when they cannot.
void resolving() {
    const OcclusionMappings m = mappings();
    LevelOcclusion out;
    // Tfrags whose keys still match take their bits; any mismatch makes the
    // whole table stale and every tfrag always drawn.
    const std::vector<u8> keys = {0, 1};

    resolve_tfrag_occlusion(m, keys, out);
    CHECK(!out.tfrag_out_of_date && out.tfrag[1] == OcclusionBits::from_bit(9));
    const std::vector<u8> stale = {0, 2};

    resolve_tfrag_occlusion(m, stale, out);
    CHECK(out.tfrag_out_of_date && out.tfrag[0] == OcclusionBits::always());

    // Ties in the same order match by position; otherwise by key.
    const std::vector<s32> in_order = {500, 501};

    resolve_tie_occlusion(m, in_order, out);
    CHECK(out.ties_positional && out.tie[1] == OcclusionBits::from_bit(18));
    const std::vector<s32> shuffled = {501, 600, 500};

    resolve_tie_occlusion(m, shuffled, out);
    CHECK(!out.ties_positional && out.ties_not_found == 1);
    CHECK(out.tie[0] == OcclusionBits::from_bit(18) && out.tie[1] == OcclusionBits::always());

    // Mobys by their spawn id, unless their instance opts out.
    MobyInstance culled;

    culled.spawn_id = 77;
    MobyInstance opted_out = culled;

    opted_out.occlusion = 1;
    MobyInstance unknown;

    unknown.spawn_id = 5;
    const std::vector<MobyInstance> mobys = {culled, opted_out, unknown};

    resolve_moby_occlusion(m, mobys, out);
    CHECK(out.moby[0] == OcclusionBits::from_bit(40));
    CHECK(out.moby[1] == OcclusionBits::always() && out.moby[2] == OcclusionBits::always());
    CHECK(out.mobys_not_found == 1);

    // Without mappings everything is always drawn.
    const LevelOcclusion none = resolve_level_occlusion(nullptr, keys, in_order, mobys);

    CHECK(none.tfrag.size() == 2 && none.tie.size() == 2 && none.moby.size() == 3);
    CHECK(none.moby[0] == OcclusionBits::always());

    OcclusionMask frame{};

    frame[5] = 1;  // bit 40
    CHECK((visible_objects(out.moby, frame) == std::vector<u32>{0}));
}

// Characterisation tests: they pin today's behaviour of the raw tree lookup, the grid reader and
// the per-frame mask for the conventions refactor.

// Whether `f` throws an AssetError.
template <typename F>
bool throws_asset_error(F f) {
    // Run the reader; only an AssetError counts.
    try {
        f();
    } catch (const AssetError&) {
        return true;
    }

    return false;
}

// The raw lookup misses outside every node's range, on empty slots, on "no mask", and where the
// block ends before a node.
void test_the_raw_lookup_misses_outside_the_tree() {
    const std::vector<u8> block = grid_block();
    const ByteView b(block);

    CHECK(lookup_occlusion_mask(b, 32, 20, 10) == u16{1});
    CHECK(!lookup_occlusion_mask(b.sub(0, 6), 30, 20, 10));
    CHECK(!lookup_occlusion_mask(b, 30, 20, 9) && !lookup_occlusion_mask(b, 30, 20, 12));
    CHECK(!lookup_occlusion_mask(b, 30, 20, 11));
    CHECK(!lookup_occlusion_mask(b, 30, 19, 10) && !lookup_occlusion_mask(b, 30, 22, 10));
    CHECK(!lookup_occlusion_mask(b, 30, 21, 10));
    CHECK(!lookup_occlusion_mask(b, 29, 20, 10) && !lookup_occlusion_mask(b, 33, 20, 10));
    CHECK(!lookup_occlusion_mask(b, 31, 20, 10));
    // Cut short, the block loses in turn the root's base, the z slot, the y node's base and count,
    // the y slot, the x node's base and count, and x 32's mask index.
    CHECK(!lookup_occlusion_mask(b.sub(0, 4), 30, 20, 10));
    CHECK(!lookup_occlusion_mask(b.sub(0, 9), 30, 20, 10));
    CHECK(!lookup_occlusion_mask(b.sub(0, 0x10), 30, 20, 10));
    CHECK(!lookup_occlusion_mask(b.sub(0, 0x12), 30, 20, 10));
    CHECK(!lookup_occlusion_mask(b.sub(0, 0x15), 30, 20, 10));
    CHECK(!lookup_occlusion_mask(b.sub(0, 0x18), 30, 20, 10));
    CHECK(!lookup_occlusion_mask(b.sub(0, 0x1a), 30, 20, 10));
    CHECK(!lookup_occlusion_mask(b.sub(0, 0x21), 32, 20, 10));
}

// A mask table past the block's end is refused.
void test_a_mask_offset_past_the_block_is_refused() {
    std::vector<u8> bad = grid_block();

    bad[0] = 0xff;
    bad[1] = 0x01;
    CHECK(throws_asset_error([&] { read_occlusion_grid(Game::Rac1, bad); }));
}

// The camera positions in cells (30, 20, 10) (mask 0), (31, 20, 10) (no mask, nearer x 30 or x
// 32), and far outside the grid.
constexpr std::array<float, 3> kInMask0 = {121, 81, 41};
constexpr std::array<float, 3> kNearX30 = {125, 81, 41};
constexpr std::array<float, 3> kNearX32 = {127, 81, 41};
constexpr std::array<float, 3> kOutside = {1, 1, 1};

// With occlusion off or no grid everything is visible; frozen, the mask stays as it was.
void test_off_and_freeze_modes() {
    const auto block = grid_block();
    const OcclusionGrid g = read_occlusion_grid(Game::Rac1, block);
    OcclusionState s;

    s.update(&g, OcclusionMode::Active, OcclusionFallback::Neighbours, false, kInMask0);
    CHECK(s.mask()[0] == 0x01 && s.previous() == OcclusionPrevious::Grid && !s.missed());
    CHECK(
        s.update(&g, OcclusionMode::Freeze, OcclusionFallback::Neighbours, false, kOutside)[0]
        == 0x01
    );
    CHECK(
        s.update(&g, OcclusionMode::Off, OcclusionFallback::Neighbours, false, kInMask0)[0] == 0xff
    );
    s.update(&g, OcclusionMode::Active, OcclusionFallback::Neighbours, false, kInMask0);
    CHECK(
        s.update(nullptr, OcclusionMode::Active, OcclusionFallback::Neighbours, false, kInMask0)[0]
        == 0xff
    );
}

// Outside a masked cell the nearer face neighbour is tried first and the found masks are or'd.
void test_neighbours_try_the_nearer_side_first() {
    const auto block = grid_block();
    const OcclusionGrid g = read_occlusion_grid(Game::Rac1, block);
    OcclusionState s;

    const OcclusionMask& low =
        s.update(&g, OcclusionMode::Active, OcclusionFallback::Neighbours, false, kNearX30);

    CHECK(low[0] == 0x01 && low[1] == 0 && s.previous() == OcclusionPrevious::Union && s.missed());
    const OcclusionMask& high =
        s.update(&g, OcclusionMode::Active, OcclusionFallback::Neighbours, false, kNearX32);

    CHECK(high[0] == 0 && high[1] == 0x04);
    // With no neighbour either, the last union stays.
    CHECK(
        s.update(&g, OcclusionMode::Active, OcclusionFallback::Neighbours, false, kOutside)[1]
        == 0x04
    );
}

// Missing every cell, the previous grid mask is kept, a debug camera sees everything, and a fresh
// state shows everything.
void test_a_miss_keeps_the_previous_mask() {
    const auto block = grid_block();
    const OcclusionGrid g = read_occlusion_grid(Game::Rac1, block);
    OcclusionState s;

    CHECK(
        s.update(&g, OcclusionMode::Active, OcclusionFallback::Neighbours, false, kOutside)[0]
        == 0xff
    );
    s.update(&g, OcclusionMode::Active, OcclusionFallback::Neighbours, false, kInMask0);
    CHECK(
        s.update(&g, OcclusionMode::Active, OcclusionFallback::Neighbours, false, kOutside)[0]
        == 0x01
    );
    CHECK(s.previous_grid_mask() == 0);
    CHECK(
        s.update(&g, OcclusionMode::Active, OcclusionFallback::Neighbours, true, kOutside)[0]
        == 0xff
    );
}

// The all-visible fallback shows everything; the octant fallback uses the octants when the level
// has them and the previous mask when it has not.
void test_the_all_visible_and_octant_fallbacks() {
    const auto block = grid_block();
    OcclusionGrid g = read_occlusion_grid(Game::Rac1, block);
    OcclusionState s;

    s.update(&g, OcclusionMode::Active, OcclusionFallback::Neighbours, false, kInMask0);
    CHECK(
        s.update(&g, OcclusionMode::Active, OcclusionFallback::AllVisible, false, kNearX30)[1]
        == 0xff
    );
    CHECK(
        s.update(&g, OcclusionMode::Active, OcclusionFallback::Octants, false, kNearX30)[0] == 0x01
    );
    ByteWriter w;

    // The octants' centre, and a pad.
    for (const f32 c : {10.0f, 20.0f, 30.0f, 0.0f}) {
        w.put(c);
    }

    // Eight masks, octant i's first byte 0x10 + i.
    for (u8 i = 0; i < 8; ++i) {
        OcclusionMask m{};

        m[0] = static_cast<u8>(0x10 + i);
        w.put(m);
    }

    g.octants = read_occlusion_octants(Game::Rac1, w.bytes());
    // (125, 81, 41) is past the centre on every axis: octant 7.
    CHECK(
        s.update(&g, OcclusionMode::Active, OcclusionFallback::Octants, false, kNearX30)[0] == 0x17
    );
}

}  // namespace

// Runs each check of the precomputed occlusion.
int main() {
    grid();
    octants();
    bits();
    resolving();
    test_the_raw_lookup_misses_outside_the_tree();
    test_a_mask_offset_past_the_block_is_refused();
    test_off_and_freeze_modes();
    test_neighbours_try_the_nearer_side_first();
    test_a_miss_keeps_the_previous_mask();
    test_the_all_visible_and_octant_fallbacks();

    return openrac::test::result();
}
