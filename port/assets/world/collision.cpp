// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-formats/src/collision.rs:
// ISC License, Copyright (c) 2026 ReRAC contributors.
//
// Implements collision.h: the small accessors of the collision types, the parser that walks the
// Z, Y, X tree of a level's collision block into cells, the hero-only groups, and the raw tree
// lookup the game's queries use. The parser checks every offset, count and index it follows, so a
// damaged block fails with a message naming the part instead of reading outside the block.

#include "assets/world/collision.h"

#include <algorithm>
#include <tuple>

#include "assets/world/known_games.h"

namespace openrac::assets {

// X is bits 0..9, Y bits 10..19 and Z bits 20..31 of the word (see collision.h).
std::array<s32, 3> PackedCollisionVertex::fields() const {
    // Shift pairs on the signed word, as the game and Wrench extract them.
    return {
        static_cast<s32>(word << 22) >> 22,
        static_cast<s32>(word << 12) >> 22,
        static_cast<s32>(word) >> 20,
    };
}

// X and Y are in 1/16 units, Z in 1/64 (the scales Wrench uses, see collision.h).
std::array<float, 3> PackedCollisionVertex::offset() const {
    const auto f = fields();

    return {
        static_cast<float>(f[0]) / 16.0f,
        static_cast<float>(f[1]) / 16.0f,
        static_cast<float>(f[2]) / 64.0f,
    };
}

// Float addition of the cell centre and the offset, in the game's order.
std::array<float, 3> PackedCollisionVertex::world(const std::array<float, 3>& centre) const {
    const auto o = offset();

    return {centre[0] + o[0], centre[1] + o[1], centre[2] + o[2]};
}

// Masks to the field widths: 10 bits for X and Y, 12 for Z.
PackedCollisionVertex PackedCollisionVertex::pack(s32 x, s32 y, s32 z) {
    return {
        (static_cast<u32>(x) & 0x3ff) | (static_cast<u32>(y) & 0x3ff) << 10
        | (static_cast<u32>(z) & 0xfff) << 20
    };
}

// Type bits 0..4; the value 0x1f means the face has no surface.
int CollisionFace::surface_id() const {
    return (type & 0x1f) == 0x1f ? -1 : type & 0x1f;
}

// Type bits 5..6; the value 3 reads as 0 (as the game's getter does).
int CollisionFace::sound_class() const {
    return (type & 0x60) == 0x60 ? 0 : (type & 0x60) >> 5;
}

// Header word, 4 bytes per vertex, 4 per face, 1 per quad's fourth index.
std::size_t CollisionLeafHeader::payload_size() const {
    // An extended (RLCX) leaf has a 16-byte header and 16 bytes per face, with each face's fourth
    // index inside it (docs/engine/formats/COLLISION.md).
    if (extended) {
        return 16 + 4 * std::size_t{vertex_count} + 16 * std::size_t{face_count};
    }

    return 4 + 4 * std::size_t{vertex_count} + 4 * std::size_t{face_count} + quad_count;
}

// Cells are 4 units wide, so the centre of cell c is 4c + 2 (kCollisionCellSize / 2).
std::array<float, 3> CollisionCell::centre() const {
    return {
        static_cast<float>(x) * 4.0f + 2.0f,
        static_cast<float>(y) * 4.0f + 2.0f,
        static_cast<float>(z) * 4.0f + 2.0f,
    };
}

// Cell c starts at 4c.
std::array<float, 3> CollisionCell::low_corner() const {
    return {
        static_cast<float>(x) * kCollisionCellSize,
        static_cast<float>(y) * kCollisionCellSize,
        static_cast<float>(z) * kCollisionCellSize,
    };
}

// Throws (via at()) for a face index past the cell's faces.
std::array<u32, 4> CollisionCell::face_indices(std::size_t face) const {
    const CollisionFace& f = faces.at(face);

    // Only quads have a fourth index stored; a triangle repeats its first.
    return {f.v[0], f.v[1], f.v[2], is_quad(face) ? quad_v3.at(face) : f.v[0]};
}

// The sphere's x, y, z and radius are unsigned at 1/64 (see collision.h).
std::array<float, 4> HeroCollisionGroup::sphere_world() const {
    return {
        static_cast<float>(sphere[0]) / 64.0f,
        static_cast<float>(sphere[1]) / 64.0f,
        static_cast<float>(sphere[2]) / 64.0f,
        static_cast<float>(sphere[3]) / 64.0f,
    };
}

// Hero vertices are absolute, unsigned at 1/64.
std::array<float, 3> HeroCollisionGroup::vertex_world(std::size_t i) const {
    const auto& v = vertices.at(i);

    return {
        static_cast<float>(v[0]) / 64.0f,
        static_cast<float>(v[1]) / 64.0f,
        static_cast<float>(v[2]) / 64.0f,
    };
}

// Binary search over the cells, which are sorted by (z, y, x) in tree order.
const CollisionCell* CollisionMesh::find_cell(s32 x, s32 y, s32 z) const {
    const auto key = std::make_tuple(z, y, x);

    auto it = std::lower_bound(
        cells.begin(),
        cells.end(),
        key,
        [](const CollisionCell& c, const std::tuple<s32, s32, s32>& k) {
            return std::make_tuple(s32{c.z}, s32{c.y}, s32{c.x}) < k;
        }
    );

    // lower_bound gives the first cell not below the key; it is a hit only if it equals the key.
    if (it == cells.end() || std::make_tuple(s32{it->z}, s32{it->y}, s32{it->x}) != key) {
        return nullptr;
    }

    return &*it;
}

std::map<u8, std::size_t> CollisionMesh::type_counts() const {
    std::map<u8, std::size_t> counts;

    // A face stored in several cells counts once per cell, as it is stored.
    for (const CollisionCell& c : cells) {
        // Tally every face of the cell by its type byte.
        for (const CollisionFace& f : c.faces) {
            ++counts[f.type];
        }
    }

    return counts;
}

namespace {

// The most entries a node may claim; the real levels stay well below it (assumed).
constexpr std::size_t kMaxNodeEntries = 32768;

// The most hero groups accepted before the count is called damaged (assumed).
constexpr s32 kMaxHeroGroups = 100'000;

// A leaf's size is counted in 16-byte units.
constexpr std::size_t kLeafUnitBytes = 16;

// A node is {s16 base, u16 count}, followed by its entries.
CollisionNode read_node(ByteView mesh, std::size_t at) {
    return {mesh.s16_at(at), mesh.u16_at(at + 2)};
}

// Reads a node and checks that its `count` entries of `entry_size` bytes lie inside the mesh.
// `what` names the tree level in the error.
CollisionNode checked_node(
    ByteView mesh, std::size_t at, std::size_t entry_size, const char* what
) {
    const CollisionNode node = read_node(mesh, at);

    // A huge count is a misread node; reject it before it sizes a loop.
    if (node.count > kMaxNodeEntries) {
        fail("collision: implausible {} count {}", what, node.count);
    }

    mesh.check(at + 4, node.count * entry_size, what);

    return node;
}

// Where a leaf's packed vertices and its faces start, mesh-relative.
struct LeafLayout {
    std::size_t vertex_at = 0;  // the first packed vertex
    std::size_t face_at = 0;    // the first face
};

// The mesh-relative offset of the leaf that tree entry `word` names. With an RLCI table the word's
// upper bits are a 1-based index into `collision`'s table, not an offset.
u32 resolve_leaf_offset(u32 word, const CollisionMesh& collision) {
    // Without a table the upper bits are the offset itself.
    if (!collision.has_extended_leaf_index) {
        return word >> 8;
    }

    const u32 index = word >> 8;

    // Index 0 is not a table entry, and one past the table's count points at nothing.
    if (index == 0 || index > collision.extended_leaf_offsets.size()) {
        fail("collision: expanded leaf directory index is out of range");
    }

    return collision.extended_leaf_offsets[index - 1];
}

// Reads the header of the extended leaf at `leaf` into `cell`: the marker, its size, its vertex
// and face counts. Checks the size and that the whole leaf lies inside the mesh.
LeafLayout read_extended_leaf_header(ByteView mesh, std::size_t leaf, CollisionCell& cell) {
    // The leaf must start with "RLCX"; any other marker is a format not known here.
    if (mesh.u32_at(leaf) != 0x58434C52u) {
        fail(
            "collision: cell ({}, {}, {}) has an unknown extended-leaf marker",
            cell.x,
            cell.y,
            cell.z
        );
    }

    const std::size_t leaf_bytes = mesh.u32_at(leaf + 4);

    cell.header.face_count = mesh.u32_at(leaf + 12);
    cell.header.vertex_count = mesh.u32_at(leaf + 8);
    cell.header.quad_count = 0;
    cell.header.extended = true;
    const std::size_t vertex_at = leaf + 16;
    const std::size_t face_at = vertex_at + 4 * std::size_t{cell.header.vertex_count};
    const std::size_t needed = face_at - leaf + 16 * std::size_t{cell.header.face_count};

    // The size counts whole quadwords, at least the header, and holds every vertex and face.
    if (leaf_bytes < 16 || (leaf_bytes & 15) != 0 || needed > leaf_bytes) {
        fail(
            "collision: cell ({}, {}, {}) has an invalid extended-leaf size", cell.x, cell.y, cell.z
        );
    }

    mesh.check(leaf, leaf_bytes, "extended collision leaf");

    return {vertex_at, face_at};
}

// Checks the counts of `cell`'s header; for a retail leaf also the size byte of tree entry `word`
// and that the leaf at `leaf` lies inside the mesh (an extended one was checked with its header).
void check_leaf_header(ByteView mesh, std::size_t leaf, u32 word, const CollisionCell& cell) {
    const bool extended = cell.header.extended;

    // The first `quads` faces are quads, so there cannot be more quads than faces.
    if (cell.header.quad_count > cell.header.face_count) {
        fail("collision: cell ({}, {}, {}) has more quads than faces", cell.x, cell.y, cell.z);
    }

    // The tree word carries the leaf's size in its low byte; a mismatch means a wrong leaf.
    if (!extended && cell.header.size_qwords() != (word & 0xff)) {
        fail(
            "collision: cell ({}, {}, {}): the leaf size byte does not match its contents",
            cell.x,
            cell.y,
            cell.z
        );
    }

    // A retail leaf's size comes from its header.
    if (!extended) {
        mesh.check(leaf, cell.header.size_qwords() * kLeafUnitBytes, "collision leaf");
    }
}

// Reads `cell`'s packed vertices from `at`, one word each, and keeps them as world positions too.
void read_leaf_vertices(ByteView mesh, std::size_t at, CollisionCell& cell) {
    const std::array<float, 3> centre = cell.centre();

    // Vertices come first, one packed word each.
    for (std::size_t i = 0; i < cell.header.vertex_count; ++i) {
        const PackedCollisionVertex p{mesh.u32_at(at + 4 * i)};

        cell.packed.push_back(p);
        cell.vertices.push_back(p.world(centre));
    }
}

// Reads `cell`'s faces from `face_at`: three vertex indices and the type byte each, then a retail
// leaf's quad fourth indices.
void read_leaf_faces(ByteView mesh, std::size_t face_at, CollisionCell& cell) {
    const bool extended = cell.header.extended;
    const std::size_t faces = cell.header.face_count;
    const std::size_t quads = cell.header.quad_count;

    // Faces follow the vertices.
    for (std::size_t i = 0; i < faces; ++i) {
        const std::size_t at = face_at + (extended ? 16 : 4) * i;

        // An extended face has 32-bit indices and its type at byte 12; a retail one is 4 bytes.
        if (extended) {
            cell.faces.push_back(
                {{mesh.u32_at(at), mesh.u32_at(at + 4), mesh.u32_at(at + 8)}, mesh.u8_at(at + 12)}
            );
        } else {
            cell.faces.push_back(
                {{mesh.u8_at(at), mesh.u8_at(at + 1), mesh.u8_at(at + 2)}, mesh.u8_at(at + 3)}
            );
        }
    }

    // A retail leaf keeps each quad's fourth index after the faces, one byte each.
    if (!extended) {
        const ByteView fourth = mesh.sub(face_at + 4 * faces, quads, "collision quad indices");

        cell.quad_v3.reserve(quads);

        // Copy the fourth indices, one per quad.
        for (const u8 index : fourth.to_vector()) {
            cell.quad_v3.push_back(index);
        }
    }
}

// Checks every index a face of `cell` uses, so later reads of its vertices cannot go out of range.
void check_face_indices(const CollisionCell& cell) {
    const std::size_t vertices = cell.header.vertex_count;
    const std::size_t quads = cell.header.quad_count;

    // Each face in turn.
    for (std::size_t i = 0; i < cell.header.face_count; ++i) {
        const std::size_t corners = i < quads ? 4 : 3;
        const auto idx = cell.face_indices(i);

        // A quad has four corners, a triangle three.
        for (std::size_t k = 0; k < corners; ++k) {
            // An index past the vertex list would read outside the leaf.
            if (idx[k] >= vertices) {
                fail(
                    "collision: cell ({}, {}, {}): face index out of range", cell.x, cell.y, cell.z
                );
            }
        }
    }
}

// Decodes the leaf of cell `xyz`: header, packed vertices, faces, then the quads' fourth indices.
// `word` is the tree entry (leaf offset << 8 | size in quadwords), and `collision` holds the RLCI
// table when it has one. Every face index is checked against the vertex count.
CollisionCell read_leaf(
    ByteView mesh, const CollisionMesh& collision, std::array<s16, 3> xyz, u32 word
) {
    const u32 leaf_offset = resolve_leaf_offset(word, collision);
    const std::size_t leaf = leaf_offset;
    CollisionCell cell;

    cell.x = xyz[0];
    cell.y = xyz[1];
    cell.z = xyz[2];
    cell.leaf_word = word;
    cell.resolved_leaf_offset = leaf_offset;
    LeafLayout layout;

    // An extended leaf starts with its own header; a retail leaf has a 4-byte header of 8- and
    // 16-bit counts.
    if ((word & 0xff) == 0) {
        layout = read_extended_leaf_header(mesh, leaf, cell);
    } else {
        cell.header = {mesh.u16_at(leaf), mesh.u8_at(leaf + 2), mesh.u8_at(leaf + 3), false};
        layout = {leaf + 4, leaf + 4 + 4 * std::size_t{cell.header.vertex_count}};
    }

    check_leaf_header(mesh, leaf, word, cell);
    read_leaf_vertices(mesh, layout.vertex_at, cell);
    read_leaf_faces(mesh, layout.face_at, cell);
    check_face_indices(cell);

    return cell;
}

// Reads the group record at `at` of the hero section, with its vertices and triangles.
HeroCollisionGroup read_hero_group(ByteView hero, std::size_t at) {
    HeroCollisionGroup group;

    // The bounding sphere is four u16: x, y, z, radius.
    for (std::size_t k = 0; k < 4; ++k) {
        group.sphere[k] = hero.u16_at(at + 2 * k);
    }

    group.triangle_count = hero.u16_at(at + 8);
    group.vertex_count = hero.u16_at(at + 10);
    group.data = hero.u32_at(at + 12);
    const std::size_t data = group.data;
    const std::size_t nv = group.vertex_count;
    const std::size_t nt = group.triangle_count;

    hero.check(data, 8 * nv + 4 * nt, "hero collision group");

    // Vertices are 8 bytes: three u16 and a pad.
    for (std::size_t i = 0; i < nv; ++i) {
        const std::size_t v = data + 8 * i;

        // A non-zero pad would be a variant of the format this reader does not know.
        if (hero.u16_at(v + 6) != 0) {
            fail("collision: unknown hero vertex variant (non-zero pad)");
        }

        group.vertices.push_back({hero.u16_at(v), hero.u16_at(v + 2), hero.u16_at(v + 4)});
    }

    // Triangles follow the vertices, 4 bytes each: three indices and a pad.
    for (std::size_t i = 0; i < nt; ++i) {
        const std::size_t t = data + 8 * nv + 4 * i;
        const std::array<u8, 3> v{hero.u8_at(t), hero.u8_at(t + 1), hero.u8_at(t + 2)};

        // Indices are group-local, so each must be below the group's vertex count.
        if (std::any_of(v.begin(), v.end(), [nv](u8 index) { return index >= nv; })) {
            fail("collision: hero group index out of range");
        }

        // As for vertices, a non-zero pad is an unknown variant.
        if (hero.u8_at(t + 3) != 0) {
            fail("collision: unknown hero triangle variant (non-zero pad)");
        }

        group.triangles.push_back(v);
    }

    return group;
}

// Reads the hero section: a count at +0, then 0x10-byte group records from +0x10, each pointing to
// its own vertices and triangles.
void read_hero_groups(ByteView hero, CollisionMesh& mesh) {
    mesh.hero_group_count = hero.s32_at(0);

    // A negative or huge count is a misread section.
    if (mesh.hero_group_count < 0 || mesh.hero_group_count > kMaxHeroGroups) {
        fail("collision: implausible hero group count {}", mesh.hero_group_count);
    }

    // One record per group: sphere, counts, and the offset of the group's data.
    for (s32 g = 0; g < mesh.hero_group_count; ++g) {
        mesh.hero_groups.push_back(
            read_hero_group(hero, 0x10 + 0x10 * static_cast<std::size_t>(g))
        );
    }
}

// Entry `coord - base` when it lies in [0, count). The game reads the base
// unsigned (lhu) and misses on i < 0 or count - i <= 0; one unsigned compare
// is the same test.
std::optional<std::size_t> entry_index(CollisionNode node, s32 coord) {
    const auto i = static_cast<u32>(coord - static_cast<s32>(static_cast<u16>(node.base)));

    // An unsigned index below the count is inside the node.
    if (i < node.count) {
        return i;
    }

    return std::nullopt;
}

// Fails when an expanded table at `table_at` (`what` names it) starts before the end of the mesh
// and the hero section: the tables are appended after them, never inside them.
void check_table_after_data(const CollisionMesh& mesh, std::size_t table_at, const char* what) {
    // The hero section, when there is one, comes after the mesh.
    if (table_at
        < static_cast<std::size_t>(mesh.hero_offset > 0 ? mesh.hero_offset : mesh.mesh_offset)) {
        fail("collision: expanded {} offset table overlaps the mesh or hero data", what);
    }
}

// Reads the RLCI table at `table_at`: 32-bit leaf offsets, for meshes too large for the retail
// 24-bit offsets (docs/engine/formats/COLLISION.md).
void read_leaf_offset_table(ByteView block, std::size_t table_at, CollisionMesh& mesh) {
    block.check(table_at, 4, "expanded leaf offset table count");
    check_table_after_data(mesh, table_at, "leaf");
    const u32 count = block.u32_at(table_at);

    // A cell word has 24 bits for the index, so a larger table could not be reached.
    if (count > 0xffffff) {
        fail("collision: expanded leaf offset table count is too large");
    }

    block.check(table_at + 4, 4 * std::size_t{count}, "expanded leaf offset table");
    const ByteView offsets =
        block.sub(table_at + 4, 4 * std::size_t{count}, "expanded leaf offsets");

    // Read every offset, each mesh-relative.
    for (u32 i = 0; i < count; ++i) {
        const u32 offset = offsets.u32_at(4 * std::size_t{i});

        // Leaves start on a quadword, as in the retail tree.
        if ((offset & 15) != 0) {
            fail("collision: expanded leaf offset is not 16-byte aligned");
        }

        mesh.extended_leaf_offsets.push_back(offset);
    }
}

// Reads the RLCT table at `table_at`: 32-bit slab offsets that replace the root's 16-bit ones,
// one per root Z entry.
void read_slab_offset_table(ByteView block, std::size_t table_at, CollisionMesh& mesh) {
    block.check(table_at, 4, "expanded slab offset table count");
    check_table_after_data(mesh, table_at, "slab");
    const u32 count = block.u32_at(table_at);

    // There is one offset per root entry; the root's count is the u16 at mesh +2.
    if (count != block.u16_at(static_cast<std::size_t>(mesh.mesh_offset) + 2)) {
        fail("collision: expanded slab offset table does not match the root count");
    }

    block.check(table_at + 4, 4 * std::size_t{count}, "expanded slab offset table");
    const ByteView offsets =
        block.sub(table_at + 4, 4 * std::size_t{count}, "expanded slab offsets");

    // Read every offset, each mesh-relative.
    for (u32 i = 0; i < count; ++i) {
        const u32 offset = offsets.u32_at(4 * std::size_t{i});

        // Zero is an empty Z; any other offset is word-aligned, as the retail offset * 4 is.
        if (offset != 0 && (offset & 3) != 0) {
            fail("collision: expanded slab offset is not quadword aligned");
        }

        mesh.extended_slab_offsets.push_back(offset);
    }
}

// The mesh's bytes: from the mesh offset to the hero section, or to the end of the block. Fails
// when the offsets are out of order.
ByteView mesh_bytes(ByteView block, const CollisionMesh& mesh) {
    // The mesh follows the block's two offsets, so its offset must be positive.
    if (mesh.mesh_offset <= 0) {
        fail("collision: no mesh offset");
    }

    // The mesh is bounded by the hero section after it, so the hero section cannot come first.
    if (mesh.hero_offset != 0 && mesh.hero_offset < mesh.mesh_offset) {
        fail("collision: the hero section comes before the mesh");
    }

    const std::size_t start = static_cast<std::size_t>(mesh.mesh_offset);

    const std::size_t end =
        mesh.hero_offset > 0 ? static_cast<std::size_t>(mesh.hero_offset) : block.size();

    return block.sub(start, end > start ? end - start : 0, "collision mesh");
}

// Reads entry `yi` of `slab`, the row at `offset` of mesh bytes `m`, and appends the cells of its
// leaves to `mesh`.
CollisionRow read_row(
    ByteView m, const CollisionSlab& slab, std::size_t yi, u32 offset, CollisionMesh& mesh
) {
    CollisionRow row;

    row.offset = offset;
    row.z = slab.z;
    row.y = static_cast<s16>(slab.node.base + static_cast<s16>(yi));
    row.node = checked_node(m, row.offset, 4, "collision x");

    // The row's entries are u32 leaf words.
    for (std::size_t xi = 0; xi < row.node.count; ++xi) {
        row.leaves.push_back(m.u32_at(row.offset + 4 + 4 * xi));
    }

    // One cell per X that has a leaf.
    for (std::size_t xi = 0; xi < row.leaves.size(); ++xi) {
        // A zero word is an empty cell.
        if (row.leaves[xi] != 0) {
            const auto x = static_cast<s16>(row.node.base + static_cast<s16>(xi));

            mesh.cells.push_back(read_leaf(m, mesh, {x, row.y, row.z}, row.leaves[xi]));
        }
    }

    return row;
}

// Reads root entry `zi`, the slab at `offset` of mesh bytes `m`, and appends its rows and their
// cells to `mesh`.
CollisionSlab read_slab(ByteView m, std::size_t zi, u32 offset, CollisionMesh& mesh) {
    CollisionSlab slab;

    slab.offset = offset;
    slab.z = static_cast<s16>(mesh.root.base + static_cast<s16>(zi));
    slab.node = checked_node(m, slab.offset, 4, "collision y");

    // The slab's entries are u32 row offsets.
    for (std::size_t yi = 0; yi < slab.node.count; ++yi) {
        slab.rows.push_back(m.u32_at(slab.offset + 4 + 4 * yi));
    }

    // One row per Y that has any geometry.
    for (std::size_t yi = 0; yi < slab.rows.size(); ++yi) {
        // A zero entry is a Y with no geometry.
        if (slab.rows[yi] != 0) {
            mesh.rows.push_back(read_row(m, slab, yi, slab.rows[yi], mesh));
        }
    }

    return slab;
}

}  // namespace

// Walks the tree Z, then Y, then X, so slabs, rows and cells come out in tree order.
CollisionMesh read_collision(Game game, ByteView block) {
    require_world_layout(game, "collision");
    CollisionMesh mesh;

    mesh.mesh_offset = block.s32_at(0);
    mesh.hero_offset = block.s32_at(4);

    // An editor-written block may carry an RLCI table of 32-bit leaf offsets.
    if (block.u32_at(8) == 0x49434C52u) {  // "RLCI": 32-bit leaf offset table.
        mesh.has_extended_leaf_index = true;
        read_leaf_offset_table(block, block.u32_at(12), mesh);
    }

    // An RLCT table replaces the root's 16-bit slab offsets with 32-bit ones.
    if (block.u32_at(16) == 0x54434C52u) {  // "RLCT": root entries index 32-bit slab offsets.
        mesh.has_extended_slab_index = true;
        read_slab_offset_table(block, block.u32_at(20), mesh);
    }

    const ByteView m = mesh_bytes(block, mesh);

    mesh.root = checked_node(m, 0, 2, "collision z");

    // The root entries are u16 slab offsets divided by 4.
    for (std::size_t zi = 0; zi < mesh.root.count; ++zi) {
        mesh.root_entries.push_back(m.u16_at(4 + 2 * zi));
    }

    // One slab per Z that has any geometry.
    for (std::size_t zi = 0; zi < mesh.root_entries.size(); ++zi) {
        const u32 slab_offset = mesh.has_extended_slab_index ? mesh.extended_slab_offsets[zi]
                                                             : u32{mesh.root_entries[zi]} * 4;

        // A zero offset is a Z with no geometry.
        if (slab_offset != 0) {
            mesh.slabs.push_back(read_slab(m, zi, slab_offset, mesh));
        }
    }

    // The hero section is optional; read it when the block has one.
    if (mesh.hero_offset > 0) {
        read_hero_groups(
            block.tail(static_cast<std::size_t>(mesh.hero_offset), "hero collision"), mesh
        );
    }

    return mesh;
}

// Mirrors the game's walk: each level returns nothing for an out-of-range or zero entry.
std::optional<u32> lookup_collision_leaf(
    ByteView mesh, s32 x, s32 y, s32 z, const std::vector<u32>* extended_slab_offsets
) {
    const auto zi = entry_index(read_node(mesh, 0), z);

    // The Z index is outside the root's range, so the cell is empty.
    if (!zi) {
        return std::nullopt;
    }

    const u16 root_entry = mesh.u16_at(4 + 2 * *zi);

    // An RLCT table needs an entry for every Z the root covers.
    if (extended_slab_offsets != nullptr && *zi >= extended_slab_offsets->size()) {
        fail("collision: expanded slab directory index is out of range");
    }

    const std::size_t slab = extended_slab_offsets != nullptr ? (*extended_slab_offsets)[*zi]
                                                              : std::size_t{root_entry} * 4;

    // A zero slab offset is a Z with no geometry.
    if (slab == 0) {
        return std::nullopt;
    }

    const auto yi = entry_index(read_node(mesh, slab), y);

    // The Y index is outside the slab's range.
    if (!yi) {
        return std::nullopt;
    }

    const std::size_t row = mesh.u32_at(slab + 4 + 4 * *yi);

    // A zero row offset is a Y with no geometry.
    if (row == 0) {
        return std::nullopt;
    }

    const auto xi = entry_index(read_node(mesh, row), x);

    // The X index is outside the row's range.
    if (!xi) {
        return std::nullopt;
    }

    const u32 word = mesh.u32_at(row + 4 + 4 * *xi);

    // A zero word is an empty cell.
    if (word == 0) {
        return std::nullopt;
    }

    return word;
}

// The game computes trunc(p * 1024) >> 12 for lines; the multiplication is exact in a float.
std::optional<std::array<s32, 3>> collision_cell_of(const std::array<float, 3>& p) {
    std::array<s32, 3> cell{};

    // Check and convert each axis in turn.
    for (std::size_t k = 0; k < 3; ++k) {
        // The game rejects any position outside [0, 1024) on an axis; NaN fails the test too.
        if (!(p[k] >= 0.0f && p[k] < kCollisionWorldSize)) {
            return std::nullopt;
        }

        // 1024 and 12 are the game's scale and shift for lines: floor(p / 4) in range.
        cell[k] = static_cast<s32>(p[k] * 1024.0f) >> 12;
    }

    return cell;
}

// A quad's second half is (v0, v2, v3), its first (v0, v1, v2); `part` records which.
std::vector<CollisionTriangle> collision_triangles(const CollisionMesh& mesh) {
    std::vector<CollisionTriangle> out;

    // Walk the cells in order, so the triangles come out in cell then face order.
    for (std::size_t ci = 0; ci < mesh.cells.size(); ++ci) {
        const CollisionCell& cell = mesh.cells[ci];

        // Every face of the cell is emitted.
        for (std::size_t fi = 0; fi < cell.faces.size(); ++fi) {
            const auto v = cell.face_indices(fi);
            const bool quad = cell.is_quad(fi);

            // A quad makes two triangles along its v0-v2 diagonal, a triangle makes one.
            for (std::size_t half = 0; half < (quad ? 2u : 1u); ++half) {
                out.push_back({
                    cell.vertices[v[0]],
                    cell.vertices[v[half + 1]],
                    cell.vertices[v[half + 2]],
                    static_cast<u32>(ci),
                    static_cast<u16>(fi),
                    cell.faces[fi].type,
                    static_cast<u8>(quad ? half + 1 : 0),
                });
            }
        }
    }

    return out;
}

}  // namespace openrac::assets
