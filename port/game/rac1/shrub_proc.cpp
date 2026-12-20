// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// shrub_proc.h: ShrubProc's per-instance tests, fades and billboards, instruction for instruction
// (NTSC-U boot 0x228BE8..0x22A324), on the VU's own arithmetic (common/ps2_float.h).

#include "game/rac1/shrub_proc.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "assets/geometry/shrub.h"
#include "common/ps2_float.h"
#include "openrac/guest.h"

namespace openrac::game::rac1 {
namespace {

using namespace openrac::ps2;

// Reads a `T` at a guest address; 0 when it lies outside `ram`.
template <typename T>
T at(std::span<const std::uint8_t> ram, std::uint32_t address) {
    T value{};

    address = openrac_guest_ram_address_for_size(address, static_cast<std::uint32_t>(ram.size()));

    // An address past the end of memory reads as zero, never out of bounds.
    if (address + sizeof(T) <= ram.size()) {
        std::memcpy(&value, ram.data() + address, sizeof(T));
    }

    return value;
}

// ShrubProc's class pointer table in each program: the boot program's and levels 0..18's, found
// as the lui/addiu pair after the prologue of each program's copy of the function (the copies
// differ only in their addresses). NTSC-U, then PAL.
constexpr std::uint32_t kNtscBootClasses = 0x001D7F30;
constexpr std::array<std::uint32_t, 19> kNtscLevelClasses = {
    0x001BC030, 0x001BC4B0, 0x001BC630, 0x001BC130, 0x001BC1B0, 0x001BC4B0, 0x001BC7B0,
    0x001BC0B0, 0x001BC830, 0x001BC1B0, 0x001BC4B0, 0x001BCA30, 0x001BC4B0, 0x001BC330,
    0x001BC730, 0x001BC630, 0x001BC4B0, 0x001BC930, 0x001BCA30,
};
constexpr std::uint32_t kPalBootClasses = 0x001D82C0;

// The frame counter TieProc's and ShrubProc's wind read (kept at scratchpad 0x3EA0 and 0x3C20), which each
// program's frame loop adds one to every frame: the boot program's (NTSC-U gp - 0x77C8, raised at
// 0x2326B8) and the one all level programs share (NTSC-U level 10 gp - 0x7808; the decomp's
// shared run_level_main_loop.c, D_L00_0015F3F8). NTSC-U, then PAL (the PAL decomp's names_ntsc.tsv
// address translation).
constexpr std::uint32_t kNtscBootFrames = 0x0015F438;
constexpr std::uint32_t kNtscLevelFrames = 0x0015F3F8;
constexpr std::uint32_t kPalBootFrames = 0x0015F538;
constexpr std::uint32_t kPalLevelFrames = 0x0015F4F8;

// TieProc's class pointer table lies a fixed distance past ShrubProc's in every program of a
// version: NTSC-U boot 0x1E1700 and level 10 0x1C5C80; PAL boot 0x1E1A00 and levels 0 and 18
// 0x1C5B00 and 0x1C6480 (the PAL decomp's names.tsv).
constexpr std::uint32_t kNtscTieClasses = 0x97D0;
constexpr std::uint32_t kPalTieClasses = 0x9740;

// The tie globals TieProc starts from, past the moby table's end pointer: the class count (NTSC-U
// boot gp - 0x5CB4, level 10 gp - 0x5C44), then 0xC on the first instance's block and 0x10 on the
// instance count (level 10, by its memory).
constexpr std::uint32_t kBootTieClassCount = 0x102C;
constexpr std::uint32_t kLevelTieClassCount = 0xFDC;
constexpr std::uint32_t kTieBlocks = 0xC;
constexpr std::uint32_t kTieCount = 0x10;
// A tie's block (matrix, then its lighting and LOD state) in the game's array.
constexpr std::uint32_t kTieBlockSize = 0x1C0;
constexpr std::array<std::uint32_t, 19> kPalLevelClasses = {
    0x001BC3C0, 0x001BC7C0, 0x001BC940, 0x001BC440, 0x001BC4C0, 0x001BC840, 0x001BCB40,
    0x001BC3C0, 0x001BCB40, 0x001BC4C0, 0x001BC7C0, 0x001BCD40, 0x001BC7C0, 0x001BC640,
    0x001BCAC0, 0x001BC940, 0x001BC7C0, 0x001BCC40, 0x001BCD40,
};

// ShrubProc's lists in the scratchpad, each a run of 4-byte entries: the billboards (0x2000 to
// 0x2C00), a class's opaque meshes (0x2C00 to 0x3000), the fading meshes (0x3700 to 0x3B00) and
// the meshes clipped at the guard band (0x3D00 to 0x3F00). An instance that finds its list full
// is not drawn.
constexpr int kBillboardSlots = 0xC00 / 4;
constexpr int kOpaqueSlots = 0x400 / 4;
constexpr int kFadingSlots = 0x400 / 4;
constexpr int kClippedSlots = 0x200 / 4;

// The shrub globals, at the same distance from the moby table's end pointer in every program of
// both versions (gp - 0x6834 on in the NTSC-U boot program).
constexpr std::uint32_t kClassCount = 0x4AC;  // the classes in the class table
constexpr std::uint32_t kMatrices = 0x4BC;    // 0x40 bytes an instance: columns, colour, scale
constexpr std::uint32_t kDrawCap = 0x4C4;     // the draw distance cap (500), a float's bits

// The shrub globals ShrubProc starts from.
struct Globals {
    s32 classes = 0;             // the classes in the class table
    s32 count = 0;               // the shrub instances
    std::uint32_t matrices = 0;  // the instances' 0x40-byte matrix blocks
};

// Reads the shrub globals; none when their counts are out of range (not set up yet).
std::optional<Globals> read_globals(std::span<const std::uint8_t> ram, const GameAddresses& a) {
    const Globals g{
        at<s32>(ram, a.moby_end + kClassCount),
        at<s32>(ram, a.moby_end + kClassCount + 4),
        at<std::uint32_t>(ram, a.moby_end + kMatrices),
    };

    // At most 0x100 classes and 0x10000 instances: past that the globals are not a level's.
    if (g.classes <= 0 || g.classes > 0x100 || g.count <= 0 || g.count > 0x10000) {
        return std::nullopt;
    }

    return g;
}

// The wind TieProc and ShrubProc share: the frame counter and the eye, read once a frame.
struct Wind {
    std::span<const std::uint8_t> ram;  // The console's main memory.
    u32 tick = 0;                       // The frame counter.
    std::array<float, 3> eye{};         // The camera's position.

    // Reads the counter at `frame_counter` and the eye of `a`'s camera.
    Wind(std::span<const std::uint8_t> memory, const GameAddresses& a, std::uint32_t frame_counter)
        : ram(memory),
          tick(at<u32>(memory, frame_counter)) {
        // The eye's three lanes.
        for (std::uint32_t i = 0; i < 3; ++i) {
            eye[i] = at<float>(memory, a.camera_position + 4 * i);
        }
    }

    // The lean of an instance whose matrix block is at `block` (origin at +0x30), with sway mode
    // `mode` and the wind phase `phase`; none past the wind's reach.
    [[nodiscard]] std::optional<std::array<float, 2>> lean(
        std::uint16_t mode, std::uint32_t block, std::uint32_t phase
    ) const {
        const std::array<float, 3> rel = {
            at<float>(ram, block + 0x30) - eye[0],
            at<float>(ram, block + 0x34) - eye[1],
            at<float>(ram, block + 0x38) - eye[2],
        };

        return assets::rac1::wind_sway(mode, phase, tick, rel);
    }
};

// What ShrubProc loads before the classes: the eye (camera block +0x140, vf24), the view
// matrix's rows (+0x00..+0x20, vf25..vf27) and the view context's planes (vf19..vf23).
struct View {
    std::array<u32, 3> eye{};                  // vf24: camera block +0x140
    std::array<std::array<u32, 3>, 3> rows{};  // vf25..vf27: camera block +0x00..+0x20
    u32 near_plane = 0;                        // vf19.x: view context +0xA0 / 1024
    std::array<u32, 2> sides{};                // vf20: +0xB0
    std::array<u32, 2> guard{};                // vf21: +0x1D0
    std::array<u32, 3> radius{};               // vf22: +0x1E0
    std::array<u32, 2> depth{};                // vf23: +0x1F0 / 1024
    s32 cap = 0;                               // the draw distance cap: moby_end + kDrawCap
};

// Reads the view ShrubProc loads before the classes, from the camera block and view context.
View read_view(std::span<const std::uint8_t> ram, const GameAddresses& a) {
    View v;
    const std::uint32_t block = a.camera_position - 0x140;
    const std::uint32_t context = a.view_context;
    const u32 inverse = 0x3A800000;  // 1 / 1024

    // Three lanes each: the eye, a row of the view matrix and the radius factors.
    for (int i = 0; i < 3; ++i) {
        v.eye[i] = at<u32>(ram, block + 0x140 + 4 * i);

        // The row's three lanes, 4 bytes apart.
        for (int j = 0; j < 3; ++j) {
            v.rows[i][j] = at<u32>(ram, block + 0x10 * i + 4 * j);
        }

        v.radius[i] = at<u32>(ram, context + 0x1E0 + 4 * i);
    }

    v.near_plane = mul(at<u32>(ram, context + 0xA0), inverse);

    // The two-lane planes: the sides, the guard band and the depth guards.
    for (int i = 0; i < 2; ++i) {
        v.sides[i] = at<u32>(ram, context + 0xB0 + 4 * i);
        v.guard[i] = at<u32>(ram, context + 0x1D0 + 4 * i);
        v.depth[i] = mul(at<u32>(ram, context + 0x1F0 + 4 * i), inverse);
    }

    v.cap = at<s32>(ram, a.moby_end + kDrawCap);

    return v;
}

// What the per-instance part (0x228F0C..0x229124) makes of one instance.
struct Verdict {
    bool skipped = false;     // a draw distance of 0
    bool culled = false;      // past its draw distance or wholly behind the near plane
    bool off_sides = false;   // wholly outside the 4:3 view's sides
    bool clipped = false;     // across the guard band: drawn whole by the clipping program
    bool billboard = false;   // a billboard goes to the list, at billboard_alpha
    bool mesh = true;         // the mesh is drawn (false: the billboard alone)
    u32 billboard_alpha = 0;  // GS units
    s32 mesh_fade = 0x8000;   // min(.., 0x8000); 0x8000 the opaque list, else alpha fade >> 8
};

// Whether a float's bits have the sign set, as the VU's sign flags see it.
bool sign(u32 x) {
    return (x & kSign) != 0;
}

// Returns the centre of `sphere` in view space: vmula / vmadda / vmadd, lane by lane.
std::array<u32, 3> view_space(const u32 sphere[4], const View& v) {
    std::array<u32, 3> rel{};

    // The sphere's centre from the eye, lane by lane.
    for (int i = 0; i < 3; ++i) {
        rel[i] = sub(sphere[i], v.eye[i]);
    }

    // vmula / vmadda / vmadd: the view-space position, lane by lane.
    std::array<u32, 3> view{};

    // One view-space lane per column of the rows.
    for (int j = 0; j < 3; ++j) {
        view[j] =
            add(add(mul(v.rows[0][j], rel[0]), mul(v.rows[1][j], rel[1])),
                mul(v.rows[2][j], rel[2]));
    }

    return view;
}

// Finishes `out` for an instance inside the guard band: the mesh's fade from `far_fade`, and for
// a class with a billboard the cross-fade by `fade_distance` from `v0` (vf5 as a 64-bit word: x
// the float bits of vf20.x z, y ftoi12(max(0, z))).
Verdict fade(Verdict out, s32 far_fade, u64 v0, u32 fade_distance, bool has_billboard) {
    // The mesh's fade with no billboard: far_fade, the high word of vf3 (dsra32).
    s64 mesh = far_fade;

    // Only a class with a billboard record cross-fades between mesh and billboard.
    if (has_billboard) {
        // The cross-fade, on 64-bit words: v0 = vf5 (x the float bits of vf20.x z, y
        // ftoi12(max(0, z))), at = F << 44. Below F the mesh alone; from F + 8 the billboard alone.
        const u64 f = static_cast<u64>(fade_distance & 0xFF) << 44;
        s64 billboard = 0x8000;

        // With a fade distance of 0 the billboard stays whole, so it is drawn alone.
        if ((fade_distance & 0xFF) != 0) {
            const u64 into = v0 - f;

            mesh = static_cast<s64>((u64{0x8000} << 32) + f - v0) >> 32;

            // Nearer than F the mesh alone is drawn, at its cross-fade.
            if (static_cast<s64>(into) < 0) {
                out.mesh_fade = static_cast<s32>(std::min<s64>(static_cast<s32>(mesh), 0x8000));
                return out;
            }

            billboard = std::min<s32>(static_cast<s32>(static_cast<s64>(into) >> 32), 0x8000);
        }

        const u32 alpha = static_cast<u32>(billboard) >> 8;

        out.billboard = true;

        // A whole billboard replaces the mesh.
        if (alpha == 0x80) {
            // The billboard alone, fading at half the mesh's rate towards the draw distance.
            out.mesh = false;
            out.billboard_alpha = static_cast<u32>(std::min<s32>(far_fade >> 1, 0x8000)) >> 8;
            return out;
        }

        out.billboard_alpha = alpha;
    }

    out.mesh_fade = std::min<s32>(static_cast<s32>(mesh), 0x8000);

    return out;
}

// Replays the per-instance part for one instance: its bounding sphere, its draw and fade
// distances, and whether its class has a billboard.
Verdict judge(
    const u32 sphere[4], u32 draw_distance, u32 fade_distance, bool has_billboard, const View& v
) {
    Verdict out;
    // pminw with the cap on the float's bits, dsll32 into vf4.y; 0 skips the instance.
    const s32 d = std::min(static_cast<s32>(draw_distance), v.cap);

    // A draw distance of 0 leaves the instance out.
    if (d == 0) {
        out.skipped = true;
        return out;
    }

    const u32 r = sphere[3];
    const std::array<u32, 3> view = view_space(sphere, v);
    const u32 z = view[2];
    const u32 near_r = add(0, r);  // vf3.x = vf0.x + r
    const u32 far_r = sub(0, r);   // vf3.y = vf0.y - r
    const u32 reach = sub(static_cast<u32>(d), r);
    const std::array<u32, 2> radius_xy = {mul(v.radius[0], r), mul(v.radius[1], r)};
    const std::array<u32, 2> side = {add(near_r, z), add(far_r, z)};             // vf1.xy
    const std::array<u32, 2> scaled = {mul(v.sides[0], z), mul(v.sides[1], z)};  // vf5
    const std::array<u32, 2> across = {view[0] & ~kSign, view[1] & ~kSign};      // vabs

    const std::array<u32, 2> padded =
        {mul(radius_xy[0], v.radius[2]), mul(radius_xy[1], v.radius[2])};
    const u32 near_test = sub(v.near_plane, side[0]);
    const u32 far_test = sub(reach, side[1]);

    const std::array<u32, 2> guard =
        {mul(scaled[0], v.guard[0]), mul(scaled[1], v.guard[1])};  // vf9
    const std::array<u32, 2> inner = {sub(across[0], radius_xy[0]), sub(across[1], radius_xy[1])};
    const std::array<u32, 2> outer = {add(across[0], padded[0]), add(across[1], padded[1])};
    const std::array<u32, 2> depth = {sub(side[0], v.depth[0]), sub(side[1], v.depth[1])};  // vf4
    const u32 nearest = max(0, z);                                                          // vf1.z
    const std::array<u32, 2> inside = {sub(scaled[0], inner[0]), sub(scaled[1], inner[1])};  // vf7
    const std::array<u32, 2> clip = {sub(guard[0], outer[0]), sub(guard[1], outer[1])};      // vf8

    // qmfc2 vf3: bltz on the far lane, bgez on the near one.
    if (sign(far_test) || !sign(near_test)) {
        out.culled = true;
        return out;
    }

    const s32 far_fade = ftoi(far_test, 12);

    out.off_sides = sign(inside[1]) || sign(inside[0]);
    // or of vf8 with vf4, its x lane's sign flipped: across the guard band or the depth guards.
    out.clipped = sign(clip[1] | depth[1]) || sign(clip[0] | (depth[0] ^ kSign));

    // Across the guard band the clipping program draws it whole, with no fade.
    if (out.clipped) {
        return out;
    }

    // vf5 as one 64-bit word, for the cross-fade.
    const u64 v0 = (static_cast<u64>(static_cast<u32>(ftoi(nearest, 12))) << 32) | scaled[0];

    return fade(out, far_fade, v0, fade_distance, has_billboard);
}

// The billboard sprite of instance `matrices` (its 0x40-byte block) from the class's record
// `record` (fade, width, height, bottom offset): turned about Z towards the eye (the direction
// to the instance from it, normalised in 3D, its x and y kept), corners origin
// + y W (d.y, -d.x, 0) + (z H + offset) Z for (y, z) in (+-1/2, 0 or 1), the sizes times the
// class scale and the instance's column lengths (4.12, as the loader packs them), in the sphere's
// 1/1024 units.
renderer::Mat4 billboard_matrix(
    std::span<const std::uint8_t> ram, std::uint32_t block, std::uint32_t record, const View& v
) {
    const u32 lengths = at<u32>(ram, block + 0x2C);
    const u32 across = itof12(static_cast<s32>(lengths & 0xFFFF));
    const u32 up = itof12(static_cast<s32>(lengths >> 16));
    const u32 scale = at<u32>(ram, block + 0x3C);
    const u32 width = mul(mul(at<u32>(ram, record + 4), across), scale);
    const u32 height = mul(mul(at<u32>(ram, record + 8), up), scale);
    const u32 offset = mul(mul(at<u32>(ram, record + 12), up), scale);
    std::array<u32, 3> rel{};

    // The direction from the eye to the instance, lane by lane.
    for (int i = 0; i < 3; ++i) {
        rel[i] = sub(at<u32>(ram, block + 0x30 + 4 * i), v.eye[i]);
    }

    const u32 length2 =
        add(add(mul(rel[0], rel[0]), mul(rel[1], rel[1])), mul(kOne, mul(rel[2], rel[2])));
    const u32 q = rsqrt(kOne, length2);
    const float dx = to_float(mul(rel[0], q));
    const float dy = to_float(mul(rel[1], q));
    const float w = to_float(width) / 1024.0f;
    const float h = to_float(height) / 1024.0f;
    const float o = to_float(offset) / 1024.0f;
    const float x = at<float>(ram, block + 0x30);
    const float y = at<float>(ram, block + 0x34);
    const float zz = at<float>(ram, block + 0x38);

    return {dx, dy, 0, 0, w * dy, -w * dx, 0, 0, 0, 0, h, 0, x, y, zz + o, 1};
}

}  // namespace

std::uint32_t shrub_class_table(bool ntsc, int level) {
    // NTSC-U and PAL keep the tables at different addresses.
    const auto& levels = ntsc ? kNtscLevelClasses : kPalLevelClasses;

    // Levels 0..18 have their own copy of ShrubProc; anything else is the boot program.
    if (level >= 0 && level < static_cast<int>(levels.size())) {
        return levels[static_cast<std::size_t>(level)];
    }

    return ntsc ? kNtscBootClasses : kPalBootClasses;
}

std::uint32_t tie_class_table(bool ntsc, int level) {
    return shrub_class_table(ntsc, level) + (ntsc ? kNtscTieClasses : kPalTieClasses);
}

std::uint32_t sway_frame_counter(bool ntsc, int level) {
    const bool in_level = level >= 0 && level < static_cast<int>(kNtscLevelClasses.size());

    // NTSC-U and PAL keep the counters at different addresses.
    if (ntsc) {
        return in_level ? kNtscLevelFrames : kNtscBootFrames;
    }

    return in_level ? kPalLevelFrames : kPalBootFrames;
}

namespace {

// One ShrubProc replay: what it reads and what it has filled so far. The counts are the places
// the instances the game counts have taken in its lists.
struct Replay {
    std::span<const std::uint8_t> ram;  // The console's main memory.
    const View& v;                      // The view the instances are judged against.
    std::uint32_t matrices = 0;         // The instances' 0x40-byte matrix blocks.
    std::vector<host::ShrubDraw>& out;  // What each instance draws, by its index.
    int billboards = 0;                 // Places taken in the billboard list.
    int fading = 0;                     // Places taken in the fading list.
    int clipped = 0;                    // Places taken in the clipped list.
};

// Puts the instance numbered `index`, judged `verdict`, into the lists that have room, as
// ShrubProc does; `record` is its class's billboard record and `opaque` counts the class's places
// in the opaque list.
void place(
    Replay& r, const Verdict& verdict, std::uint16_t index, std::uint32_t record, int& opaque
) {
    // Wholly outside the 4:3 view's sides the game culls it; the port's wider pictures
    // draw it as the game would there, and it takes no place in the game's lists.
    const bool counted = !verdict.off_sides;
    auto& draw = r.out[index];

    // Across the guard band the mesh is drawn whole while the clipped list has room.
    if (verdict.clipped) {
        // Only an instance the game counts takes a place in its list.
        if (!counted || r.clipped < kClippedSlots) {
            r.clipped += counted ? 1 : 0;
            draw.mesh = 0x80;
        }

        return;
    }

    // A billboard goes to its list while the list has room.
    if (verdict.billboard) {
        // A full billboard list leaves the instance out, mesh and all.
        if (counted && r.billboards == kBillboardSlots) {
            return;
        }

        r.billboards += counted ? 1 : 0;
        draw.billboard = static_cast<std::uint8_t>(verdict.billboard_alpha);
        draw.billboard_matrix = billboard_matrix(r.ram, r.matrices + 0x40u * index, record, r.v);
    }

    // A billboard alone draws no mesh.
    if (!verdict.mesh) {
        return;
    }

    // A whole mesh goes to the opaque list, a fading one to the fading list.
    if (verdict.mesh_fade == 0x8000) {
        // Only a counted instance takes a place; a full list leaves it out.
        if (!counted || opaque < kOpaqueSlots) {
            opaque += counted ? 1 : 0;
            draw.mesh = 0x80;
        }
    } else if (!counted || r.fading < kFadingSlots) {
        r.fading += counted ? 1 : 0;
        draw.mesh = static_cast<std::uint8_t>(static_cast<u32>(verdict.mesh_fade) >> 8);
    }
}

// Replays one instance at `inst` of a class whose billboard record is `record`; `opaque` counts
// the class's places in the opaque list.
void replay_instance(Replay& r, std::uint32_t inst, std::uint32_t record, int& opaque) {
    u32 sphere[4];

    // The bounding sphere, centre and radius, as float bits.
    for (int i = 0; i < 4; ++i) {
        sphere[i] = at<u32>(r.ram, inst + 4 * static_cast<std::uint32_t>(i));
    }

    const auto index = at<std::uint16_t>(r.ram, inst + 0x18);

    // An index past the instance count has no entry to fill.
    if (index >= r.out.size()) {
        return;
    }

    const Verdict verdict = judge(
        sphere, at<u32>(r.ram, inst + 0x10), at<std::uint8_t>(r.ram, inst + 0x17), record != 0, r.v
    );

    // A skipped or culled instance is not drawn.
    if (verdict.skipped || verdict.culled) {
        return;
    }

    place(r, verdict, index, record, opaque);
}

// Replays the class whose record is at `cls`, each of its instances in order.
void replay_class(Replay& r, std::uint32_t cls) {
    // Mode bit 0 leaves the class out.
    if ((at<std::uint16_t>(r.ram, cls + 0x14) & 1) != 0) {
        return;
    }

    const std::uint16_t instances = at<std::uint16_t>(r.ram, cls + 0x16);
    const auto first = at<std::uint32_t>(r.ram, cls + 0x18);
    const auto record = at<std::uint32_t>(r.ram, cls + 0x1C);
    int opaque = 0;

    // Each instance of the class, 0x20 bytes apart.
    for (std::uint32_t n = 0; n < instances; ++n) {
        replay_instance(r, first + 0x20 * n, record, opaque);
    }
}

}  // namespace

std::vector<host::ShrubDraw> shrub_proc(
    std::span<const std::uint8_t> ram, const GameAddresses& a, std::uint32_t class_table
) {
    std::vector<host::ShrubDraw> out;

    // No class table (a program with no ShrubProc known) means nothing to replay.
    if (class_table == 0) {
        return out;
    }

    const View v = read_view(ram, a);
    const std::optional<Globals> g = read_globals(ram, a);

    // Shrub globals not set up mean nothing is drawn.
    if (!g) {
        return out;
    }

    out.resize(static_cast<std::size_t>(g->count));

    Replay r{ram, v, g->matrices, out};

    // Each class in the table, in the order ShrubProc walks them.
    for (s32 c = 0; c < g->classes; ++c) {
        replay_class(r, at<std::uint32_t>(ram, class_table + 4 * static_cast<std::uint32_t>(c)));
    }

    return out;
}

namespace {

// Where a tie or shrub class record keeps what the wind reads: its mode (whose bits 1 and 2 are the
// sway mode), the mode bits that leave the class out, its instance count and its records.
struct SwayClass {
    std::uint32_t mode = 0;     // u16 mode
    std::uint16_t skip = 0;     // mode bits that leave the class out
    std::uint32_t count = 0;    // u16 instance count
    std::uint32_t records = 0;  // pointer to the 0x20-byte instance records
};

// ShrubProc's class records (mode +0x14, bit 0 skips) and TieProc's (mode +0x24, bits 0 and 3).
constexpr SwayClass kShrubClass{0x14, 1, 0x16, 0x18};
constexpr SwayClass kTieClass{0x24, 9, 0x26, 0x28};

// Calls `each(record, mode)` for each instance record of each of the first `classes` classes in
// `table` whose mode sways them, in the order the game walks them.
template <class Each>
void each_swaying(
    std::span<const std::uint8_t> ram,
    std::uint32_t table,
    s32 classes,
    const SwayClass& layout,
    Each each
) {
    // Each class of the table.
    for (s32 c = 0; c < classes; ++c) {
        const auto cls = at<std::uint32_t>(ram, table + 4 * static_cast<std::uint32_t>(c));
        const auto mode = at<std::uint16_t>(ram, cls + layout.mode);
        const auto sway = static_cast<std::uint16_t>((mode & 6) >> 1);

        // A skipped class is not drawn; bits 1 and 2 clear do not sway it.
        if ((mode & layout.skip) != 0 || sway == 0) {
            continue;
        }

        const std::uint16_t instances = at<std::uint16_t>(ram, cls + layout.count);
        const auto first = at<std::uint32_t>(ram, cls + layout.records);

        // Each instance record, 0x20 bytes apart.
        for (std::uint32_t n = 0; n < instances; ++n) {
            each(first + 0x20 * n, sway);
        }
    }
}

}  // namespace

std::vector<std::array<float, 2>> shrub_sway(
    std::span<const std::uint8_t> ram,
    const GameAddresses& a,
    std::uint32_t class_table,
    std::uint32_t frame_counter
) {
    std::vector<std::array<float, 2>> out;
    const std::optional<Globals> g = read_globals(ram, a);

    // No class table or no shrub globals: nothing sways.
    if (class_table == 0 || !g) {
        return out;
    }

    const Wind wind(ram, a, frame_counter);

    // A shrub record names its matrix block by its index at +0x18.
    each_swaying(ram, class_table, g->classes, kShrubClass, [&](std::uint32_t record, auto sway) {
        const auto index = at<std::uint16_t>(ram, record + 0x18);
        const std::uint32_t block = g->matrices + 0x40u * index;

        out.resize(static_cast<std::size_t>(g->count));

        // An index past the instance count has no block.
        if (index >= g->count) {
            return;
        }

        // Past the wind's reach the shrub stands still.
        if (const auto lean = wind.lean(sway, block, block)) {
            out[index] = *lean;
        }
    });

    return out;
}

std::vector<std::array<float, 2>> tie_sway(
    std::span<const std::uint8_t> ram,
    const GameAddresses& a,
    std::uint32_t class_table,
    std::uint32_t frame_counter,
    int level
) {
    std::vector<std::array<float, 2>> out;
    const bool in_level = level >= 0 && level < static_cast<int>(kNtscLevelClasses.size());
    const std::uint32_t globals =
        a.moby_end + (in_level ? kLevelTieClassCount : kBootTieClassCount);
    const s32 classes = at<s32>(ram, globals);
    const auto blocks = at<std::uint32_t>(ram, globals + kTieBlocks);
    const s32 count = at<s32>(ram, globals + kTieCount);

    // At most 0x80 classes and 0x10000 ties: past that the globals are not a level's.
    if (class_table == 0 || classes <= 0 || classes > 0x80 || count <= 0 || count > 0x10000) {
        return out;
    }

    const Wind wind(ram, a, frame_counter);

    // A tie record points at its block at +0x10.
    each_swaying(ram, class_table, classes, kTieClass, [&](std::uint32_t record, auto sway) {
        const auto block = at<std::uint32_t>(ram, record + 0x10);
        const std::uint32_t index = (block - blocks) / kTieBlockSize;

        out.resize(static_cast<std::size_t>(count));

        // A block outside the array is no tie of the level.
        if (block < blocks || index >= static_cast<std::uint32_t>(count)) {
            return;
        }

        // TieProc's phase is bits 9 to 17 of the block's address (0x2366E8); past the wind's
        // reach the tie stands still.
        if (const auto lean = wind.lean(sway, block, (block >> 9) & 0x1FF)) {
            out[index] = *lean;
        }
    });

    return out;
}

}  // namespace openrac::game::rac1
