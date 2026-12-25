// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The collision block (extractor/collision.py): a header of offsets, a tree of 4-unit cells, and up
// to two groups of walls that only stop players. The tree goes by height to slabs, by depth to rows,
// and by width to leaves; a leaf holds its own points and the faces that touch its cell.

#include "assets/online_map/map_collision.h"

#include <algorithm>
#include <unordered_set>

namespace openrac::assets::online_map {
namespace {

// The header: where the tree and the two groups of walls start, then zeros.
constexpr std::size_t kHeader = 0x40;
constexpr std::size_t kTree = 0x00;
constexpr std::size_t kWalls = 0x04;
constexpr std::size_t kMoreWalls = 0x08;
constexpr std::size_t kUnused = 0x0C;

// A table of the tree: its first cell (s16) and how many cells it has (u16), then their offsets.
constexpr std::size_t kTableHead = 4;

// How many cells the world has along each axis (1,024 units of 4).
constexpr int kCells = 256;

// What blocks and leaves start and end at a multiple of.
constexpr std::size_t kAlign = 0x10;

// A leaf's head, a point or face in it, and the most bytes the game can point to.
constexpr std::size_t kLeafHead = 4;
constexpr std::size_t kLeafItem = 4;

// The walls: the head before the groups, a group's own record, a point and a triangle.
constexpr std::size_t kWallsHead = 0x10;
constexpr std::size_t kGroupBytes = 0x10;
constexpr std::size_t kWallPoint = 8;
constexpr std::size_t kWallTriangle = 4;

// More groups of walls than any level has.
constexpr u32 kMostGroups = 4096;

// The most points and triangles of one group. The game copies the points to a scratch space with
// room for 512, and a corner's one byte names only 256. The disc's largest group has 402 triangles.
constexpr std::size_t kMostWallPoints = 256;
constexpr std::size_t kMostWallTriangles = 1024;

// The most faces in all leaves together, many times what a level has. It keeps the check short.
constexpr std::size_t kMostFaces = 2'000'000;

// Throws unless `right`; the message says what is `wrong` with the ground.
void need(bool right, const char* wrong) {
    if (!right) {
        fail("the map's solid ground is damaged: {}", wrong);
    }
}

// Returns whether `offset` is a multiple of `step`.
bool aligned(std::size_t offset, std::size_t step) {
    return offset % step == 0;
}

// One table of the tree.
struct Table {
    std::size_t entries = 0;  // Where its entries start.
    std::size_t count = 0;
};

// Checks the tree of a collision block.
class Tree {
public:
    // Checks the tree in `mesh`, which ends where the tree does.
    explicit Tree(ByteView mesh) : m_mesh(mesh) {}

    // Walks the whole tree. Throws at the first offset that leads nowhere.
    void check() {
        const Table slabs = table(0, sizeof(u16));

        for (std::size_t z = 0; z < slabs.count; ++z) {
            // A slab's offset counts words; 0 is a slab with nothing in it.
            const std::size_t slab =
                m_mesh.read<u16>(slabs.entries + z * sizeof(u16), "slab") * sizeof(u32);

            if (slab != 0) {
                check_slab(slab);
            }
        }
    }

private:
    // Reads the table at `offset`, whose entries take `entry_bytes` each.
    [[nodiscard]] Table table(std::size_t offset, std::size_t entry_bytes) const {
        const int first = m_mesh.read<s16>(offset, "table");
        const int count = m_mesh.read<u16>(offset + sizeof(s16), "table");

        need(first >= 0 && first + count <= kCells, "a cell outside the world");
        m_mesh.check(offset + kTableHead, static_cast<std::size_t>(count) * entry_bytes, "table");

        return {offset + kTableHead, static_cast<std::size_t>(count)};
    }

    // Checks the slab at `offset` and its rows.
    void check_slab(std::size_t offset) {
        const Table rows = table(offset, sizeof(u32));

        for (std::size_t y = 0; y < rows.count; ++y) {
            const u32 row = m_mesh.read<u32>(rows.entries + y * sizeof(u32), "row");

            // 0 is a row with nothing in it.
            if (row != 0) {
                need(aligned(row, sizeof(u32)), "a row between two words");
                check_row(row);
            }
        }
    }

    // Checks the row at `offset` and its leaves.
    void check_row(std::size_t offset) {
        const Table cells = table(offset, sizeof(u32));

        for (std::size_t x = 0; x < cells.count; ++x) {
            const u32 word = m_mesh.read<u32>(cells.entries + x * sizeof(u32), "leaf");

            // 0 is an empty cell. Each leaf is checked once: many cells can name the same one.
            if (word != 0 && m_leaves.insert(word).second) {
                check_leaf(word);
            }
        }
    }

    // Checks the leaf that `word` names: its offset, and in the lowest byte its size.
    void check_leaf(u32 word) {
        constexpr u32 kSizeBits = 8;
        constexpr u32 kSizeMask = 0xFF;

        const std::size_t offset = word >> kSizeBits;
        const std::size_t size = (word & kSizeMask) * kAlign;

        // Size 0 marks a leaf of the single-player editor's expanded form.
        need(size != 0 && aligned(offset, kAlign), "a leaf in a form online play does not have");

        const ByteView leaf = m_mesh.sub(offset, size, "leaf");
        const std::size_t faces = leaf.read<u16>(0, "leaf");
        const std::size_t points = leaf.read<u8>(2, "leaf");
        const std::size_t quads = leaf.read<u8>(3, "leaf");
        const std::size_t faces_at = kLeafHead + points * kLeafItem;
        const std::size_t fourths_at = faces_at + faces * kLeafItem;

        m_faces += faces;
        need(m_faces <= kMostFaces, "too many faces");
        need(quads <= faces, "a leaf with more squares than faces");
        leaf.check(fourths_at, quads, "leaf");

        for (std::size_t face = 0; face < faces; ++face) {
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const std::size_t point =
                    leaf.read<u8>(faces_at + face * kLeafItem + corner, "face");

                need(point < points, "a face without its point");
            }
        }

        // The squares come first, and their fourth points after all the faces.
        for (std::size_t quad = 0; quad < quads; ++quad) {
            need(leaf.read<u8>(fourths_at + quad, "face") < points, "a face without its point");
        }
    }

    ByteView m_mesh;
    std::unordered_set<u32> m_leaves;  // The leaves' words checked so far.
    std::size_t m_faces = 0;           // How many faces those have.
};

// Checks the walls that only stop players, which take all of `walls`.
void check_walls(ByteView walls) {
    const u32 groups = walls.read<u32>(0, "walls");

    need(groups <= kMostGroups, "too many walls");
    walls.check(kWallsHead, groups * kGroupBytes, "walls");

    for (u32 group = 0; group < groups; ++group) {
        // After the ball around the group (4 u16): its triangles, points and where they start.
        constexpr std::size_t kTriangles = 8;
        constexpr std::size_t kPoints = 10;
        constexpr std::size_t kStart = 12;

        const std::size_t record = kWallsHead + group * kGroupBytes;
        const std::size_t triangles = walls.read<u16>(record + kTriangles, "wall");
        const std::size_t points = walls.read<u16>(record + kPoints, "wall");
        const std::size_t start = walls.read<u32>(record + kStart, "wall");

        need(points <= kMostWallPoints && triangles <= kMostWallTriangles, "a wall too big");
        need(aligned(start, sizeof(u32)), "a wall between two words");

        const ByteView data =
            walls.sub(start, points * kWallPoint + triangles * kWallTriangle, "wall");

        for (std::size_t triangle = 0; triangle < triangles; ++triangle) {
            for (std::size_t corner = 0; corner < 3; ++corner) {
                const std::size_t at = points * kWallPoint + triangle * kWallTriangle + corner;

                need(data.read<u8>(at, "wall") < points, "a wall without its point");
            }
        }
    }
}

// Checks a whole collision block. Throws at the first thing wrong.
void check_block(ByteView block) {
    const std::size_t tree = block.read<u32>(kTree, "head");
    const std::size_t walls = block.read<u32>(kWalls, "head");
    const std::size_t more = block.read<u32>(kMoreWalls, "head");

    need(tree == kHeader, "its tree does not follow the head");

    // The single-player editor's expanded form marks itself here.
    for (std::size_t at = kUnused; at < kHeader; at += sizeof(u32)) {
        need(block.read<u32>(at, "head") == 0, "a form online play does not have");
    }

    std::size_t tree_end = block.size();

    // Each group of walls is there or 0. The tree ends where the first one starts.
    for (const std::size_t start : {walls, more}) {
        if (start != 0) {
            need(start >= tree && aligned(start, kAlign), "walls inside the tree");
            check_walls(block.tail(start, "walls"));
            tree_end = std::min(tree_end, start);
        }
    }

    Tree(block.sub(tree, tree_end - tree, "tree")).check();
}

// Returns the bytes the steps of `collision` make from `base`, not checked yet.
std::vector<u8> run_steps(const Collision& collision, ByteView base) {
    const ByteView own(collision.own);
    std::vector<u8> out;

    out.reserve(collision.size);

    for (const Step& step : collision.steps) {
        // The reader checked the sum of all the steps; this keeps a wrong caller inside too.
        need(step.length <= collision.size - out.size(), "more bytes than its size");

        // Zeros need no source.
        if (step.kind == StepKind::Zeros) {
            out.resize(out.size() + step.length);
            continue;
        }

        const ByteView& source = step.kind == StepKind::Own ? own : base;
        const ByteView part = source.sub(step.from, step.length, "collision step");

        out.insert(out.end(), part.span().begin(), part.span().end());
    }

    return out;
}

}  // namespace

Result<void> check_collision(ByteView block) {
    // Every offset that leads nowhere throws.
    try {
        check_block(block);
    } catch (const std::exception& error) {
        return unexpected({error.what()});
    }

    return {};
}

Result<std::vector<u8>> rebuild_collision(const Collision& collision, ByteView base) {
    std::vector<u8> block;

    // A step past the base map's block throws.
    try {
        block = run_steps(collision, base);
    } catch (const std::exception& error) {
        return unexpected({error.what()});
    }

    // The base map's block of another disc would give other bytes.
    if (block.size() != collision.size || disc::sha256(block) != collision.digest) {
        return unexpected({"the map's solid ground does not fit this game's own"});
    }

    const Result<void> whole = check_collision(block);

    // The maker's bytes can be wrong too.
    if (!whole.has_value()) {
        return unexpected(whole.error());
    }

    return block;
}

Result<ByteView> find_collision(ByteView level, std::size_t start, std::span<const u32> starts) {
    // A level without solid ground.
    if (start == 0 || start >= level.size()) {
        return unexpected({"the base map has no solid ground"});
    }

    std::size_t end = level.size();

    // The nearest part after the block ends it.
    for (const u32 other : starts) {
        if (other > start) {
            end = std::min<std::size_t>(end, other);
        }
    }

    return level.sub(start, end - start, "collision");
}

}  // namespace openrac::assets::online_map
