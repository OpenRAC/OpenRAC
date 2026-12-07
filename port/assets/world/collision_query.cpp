// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-game/src/collision_query.rs
// and crates/rc-game/src/ps2v.rs: ISC License, Copyright (c) 2026 ReRAC contributors.
//
// The collision kernels, written once over an arithmetic: ConsoleMath (the
// console's rounding on float bit patterns) or NativeMath (IEEE floats). Each
// vector helper names the VU0 instruction sequence it stands for, so a kernel
// follows the game's operation order step for step. Addresses are NTSC-U
// level01.
//
// The file implements collision_query.h. It has four parts: the two arithmetics, the kernels
// (segment, sphere, capsule and hero groups, all templates over the arithmetic), the small
// Op structs that let one dispatch function pick the arithmetic from a FloatModel, and the public
// functions at the end. All of it except the public functions is in an unnamed namespace.

#include "assets/world/collision_query.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

#include "common/ps2_float.h"

namespace openrac::assets {

namespace {

namespace cf = ps2;

// ---- Constants ----

// The kernels use these as raw float bit patterns, because ConsoleMath works on the bits.

constexpr u32 kOneBits = 0x3f80'0000;      // 1.0f
constexpr u32 k1024Bits = 0x4480'0000;     // world -> x1024
constexpr u32 k131072Bits = 0x4800'0000;   // expanded mod world bound
constexpr u32 kInv1024Bits = 0x3a80'0000;  // x1024 -> world
constexpr u32 k2048Bits = 0x4500'0000;     // half a cell, x1024
constexpr u32 k4096Bits = 0x4580'0000;     // a cell, x1024
constexpr u32 k64Bits = 0x4280'0000;       // the hero groups' x64
constexpr u32 kInv64Bits = 0x3c80'0000;    // x64 -> world
// The end marker of the cell walk's per-axis lists (a float > 1): never
// selected by the merge, which runs for the counted crossings only.
constexpr u32 kWalkEndBits = 0x5000'0000;

// ---- The two arithmetics ----

// The console's arithmetic: a float is its bit pattern in a u32, and every operation rounds as the
// console's vector unit does (common/ps2_float.h). Used when a query must match the game bit for
// bit.
struct ConsoleMath {
    // A float is its bit pattern.
    using F = u32;

    // Returns the float with these bits.
    static F lit(u32 bits) { return bits; }

    // Returns a host float as its bits.
    static F in(float x) { return std::bit_cast<u32>(x); }

    // Returns the host float the bits stand for, as the console reads them.
    static float out(F x) { return cf::to_host(x); }

    // Returns a + b, rounded as the console rounds.
    static F add(F a, F b) { return cf::add(a, b); }

    // Returns a - b, rounded as the console rounds.
    static F sub(F a, F b) { return cf::sub(a, b); }

    // Returns a * b, rounded as the console rounds.
    static F mul(F a, F b) { return cf::mul(a, b); }

    // Returns a / b, as the console's divide gives it.
    static F div(F a, F b) { return cf::div(a, b); }

    // Returns the square root, as the console's sqrt gives it.
    static F sqrt(F x) { return cf::sqrt(x); }

    // Returns the smaller, as the console's min compares.
    static F min(F a, F b) { return cf::min(a, b); }

    // Returns the larger, as the console's max compares.
    static F max(F a, F b) { return cf::max(a, b); }

    // Converts an integer to a float with no fraction bits (itof0).
    static F itof(s32 i) { return cf::itof0(i); }

    // Converts to an integer, truncating and saturating (ftoi0).
    static s32 ftoi(F x) { return cf::ftoi(x, 0); }

    // The sign bit (-0 counts), what bltz tests.
    static bool neg(F x) { return (x & cf::kSign) != 0; }

    // Above +0, what bgtz on the raw word tests.
    static bool pos(F x) { return static_cast<s32>(x) > 0; }

    // True for +0 only.
    static bool pos_zero(F x) { return x == 0; }

    // Comparisons of non-negative floats done on their bits as integers.
    static bool less(F a, F b) { return static_cast<s32>(a) - static_cast<s32>(b) < 0; }

    // As less, a <= b.
    static bool less_equal(F a, F b) { return static_cast<s32>(a) - static_cast<s32>(b) <= 0; }

    // pminw / pmaxw of the bits as integers: negatives become +0.
    static F clamp01(F t) {
        return static_cast<u32>(std::max(std::min(static_cast<s32>(t), s32{kOneBits}), 0));
    }

    // True when the bits are equal.
    static bool equal(F a, F b) { return a == b; }

    // |x| < 1 on the bits.
    static bool magnitude_below_one(F x) {
        return static_cast<s32>(x & ~cf::kSign) - static_cast<s32>(kOneBits) < 0;
    }
};

// The host's arithmetic: plain IEEE floats, with the console's behaviour at the edges (a zero
// divisor, NaN, saturating conversions) kept. Faster than ConsoleMath and not bit exact.
struct NativeMath {
    // A float is a host float.
    using F = float;

    // Returns the float with these bits.
    static F lit(u32 bits) { return std::bit_cast<float>(bits); }

    // Returns a host float unchanged.
    static F in(float x) { return x; }

    // Returns the float unchanged.
    static float out(F x) { return x; }

    // Returns a + b.
    static F add(F a, F b) { return a + b; }

    // Returns a - b.
    static F sub(F a, F b) { return a - b; }

    // Returns a * b.
    static F mul(F a, F b) { return a * b; }

    // As the console, a zero divisor gives the largest magnitude, which keeps
    // every later step finite.
    static F div(F a, F b) {
        // A zero divisor gives the largest finite magnitude, as the console does, with the sign of
        // a xor b.
        if (b == 0.0f) {
            return std::signbit(a) != std::signbit(b) ? -std::numeric_limits<float>::max()
                                                      : std::numeric_limits<float>::max();
        }

        return a / b;
    }

    // Returns the square root of |x|, as the console's sqrt ignores the sign.
    static F sqrt(F x) { return std::sqrt(std::fabs(x)); }

    // Returns the smaller; a when either is NaN.
    static F min(F a, F b) { return b < a ? b : a; }

    // Returns the larger; a when either is NaN.
    static F max(F a, F b) { return b > a ? b : a; }

    // Converts an integer to a float.
    static F itof(s32 i) { return static_cast<float>(i); }

    // Converts to an integer, truncating, with the console's results for NaN and overflow.
    static s32 ftoi(F x) {
        // A NaN converts to 0, which is what the console's conversion gives.
        if (std::isnan(x)) {
            return 0;
        }

        // A value too large for 32 bits saturates, as the console's float to int conversion does.
        if (x >= 2147483648.0f) {
            return std::numeric_limits<s32>::max();
        }

        // A value too small for 32 bits saturates to the lowest integer.
        if (x <= -2147483648.0f) {
            return std::numeric_limits<s32>::min();
        }

        return static_cast<s32>(x);
    }

    // True when the sign bit is set (-0 counts).
    static bool neg(F x) { return std::signbit(x); }

    // True above +0.
    static bool pos(F x) { return x > 0.0f; }

    // True for +0 only.
    static bool pos_zero(F x) { return x == 0.0f && !std::signbit(x); }

    // True when a < b.
    static bool less(F a, F b) { return a < b; }

    // True when a <= b.
    static bool less_equal(F a, F b) { return a <= b; }

    // Clamps to [0, 1]; a NaN gives 1.
    static F clamp01(F t) {
        // A NaN or anything above 1 clamps to 1.
        if (std::isnan(t) || t > 1.0f) {
            return 1.0f;
        }

        return t > 0.0f ? t : 0.0f;
    }

    // True when a == b.
    static bool equal(F a, F b) { return a == b; }

    // True when |x| < 1.
    static bool magnitude_below_one(F x) { return std::fabs(x) < 1.0f; }
};

// A cell coordinate, or any integer triple.
using Int3 = std::array<s32, 3>;

// ---- The kernels ----

// The kernels over arithmetic M. Everything is static; the struct only holds the shared types.
// Values are in x1024 units relative to a cell centre wherever the game keeps them so.
template <typename M>
struct Kernels {
    // The arithmetic's float.
    using F = typename M::F;
    // A vector of three.
    using V3 = std::array<F, 3>;

    // Returns 1.0f.
    static F one() { return M::lit(kOneBits); }

    // Returns the zero vector.
    static V3 zero3() { return {M::lit(0), M::lit(0), M::lit(0)}; }

    // Returns a host vector in the arithmetic.
    static V3 in3(const std::array<float, 3>& v) { return {M::in(v[0]), M::in(v[1]), M::in(v[2])}; }

    // Returns a vector as host floats.
    static std::array<float, 3> out3(const V3& v) {
        return {M::out(v[0]), M::out(v[1]), M::out(v[2])};
    }

    // vsub.xyz
    static V3 vsub(const V3& a, const V3& b) {
        return {M::sub(a[0], b[0]), M::sub(a[1], b[1]), M::sub(a[2], b[2])};
    }

    // vadd.xyz
    static V3 vadd(const V3& a, const V3& b) {
        return {M::add(a[0], b[0]), M::add(a[1], b[1]), M::add(a[2], b[2])};
    }

    // vmul.xyz
    static V3 vmul(const V3& a, const V3& b) {
        return {M::mul(a[0], b[0]), M::mul(a[1], b[1]), M::mul(a[2], b[2])};
    }

    // vmulx.xyz (or vmulq): every lane times one scalar.
    static V3 vmuls(const V3& a, F s) {
        return {M::mul(a[0], s), M::mul(a[1], s), M::mul(a[2], s)};
    }

    // vadda ACC, vf0, a; vmaddx d, b, s: a + b * s per lane, the product
    // rounded first.
    static V3 vmadds(const V3& a, const V3& b, F s) {
        return {
            M::add(a[0], M::mul(b[0], s)),
            M::add(a[1], M::mul(b[1], s)),
            M::add(a[2], M::mul(b[2], s)),
        };
    }

    // vopmula ACC, a, b; vopmsub d, b, a: a x b, both products rounded before
    // the subtraction.
    static V3 cross(const V3& a, const V3& b) {
        return {
            M::sub(M::mul(a[1], b[2]), M::mul(b[1], a[2])),
            M::sub(M::mul(a[2], b[0]), M::mul(b[2], a[0])),
            M::sub(M::mul(a[0], b[1]), M::mul(b[0], a[1])),
        };
    }

    // vmul t, a, b; vadday.x ACC, t, t; vmaddz.x d, one, t: (x + y) + 1 * z.
    static F dot_x(const V3& a, const V3& b) {
        const V3 p = vmul(a, b);

        return M::add(M::add(p[0], p[1]), M::mul(one(), p[2]));
    }

    // vaddax.y ACC, t, t; vmaddz.y d, one, t: (y + x) + 1 * z, the form the
    // kernels use where the sign is read from bit 63.
    static F dot_y(const V3& a, const V3& b) {
        const V3 p = vmul(a, b);

        return M::add(M::add(p[1], p[0]), M::mul(one(), p[2]));
    }

    // A decoded cell vertex as the kernels leave it in scratchpad.
    struct Vertex {
        V3 p;      // offset from the cell centre, x1024: (x * 64, y * 64, z * 16)
        u32 code;  // per-axis outcode bytes: bit 0 below the query box, bit 1 above
    };

    // 16-bit wrapping compares (psubh) of the halfword coordinates.
    static u32 outcode(
        const std::array<s16, 3>& h, const std::array<s16, 3>& lo, const std::array<s16, 3>& hi
    ) {
        u32 code = 0;

        // Each axis has its own pair of outcode bits, in its own byte of the code.
        for (std::size_t k = 0; k < 3; ++k) {
            const bool below = static_cast<s16>(h[k] - lo[k]) < 0;
            const bool above = static_cast<s16>(hi[k] - h[k]) < 0;

            code |= (u32{below} | u32{above} << 1) << (8 * k);
        }

        return code;
    }

    // The cell's vertices with their outcodes against the box [lo, hi] (x1024
    // relative to the centre, already truncated to 16 bits like ppach).
    static std::vector<Vertex> decode_vertices(
        const CollisionCell& cell, const std::array<s16, 3>& lo, const std::array<s16, 3>& hi
    ) {
        std::vector<Vertex> out;

        out.reserve(cell.packed.size());

        // Decode every packed vertex of the cell once, so each triangle test reuses it.
        for (const PackedCollisionVertex& pv : cell.packed) {
            const auto f = pv.fields();

            const std::array<s16, 3> h{
                static_cast<s16>(f[0] << 6),
                static_cast<s16>(f[1] << 6),
                static_cast<s16>(f[2] << 4),
            };
            out.push_back({{M::itof(h[0]), M::itof(h[1]), M::itof(h[2])}, outcode(h, lo, hi)});
        }

        return out;
    }

    // A triangle to test: three vertex indices and the face's type byte.
    struct Triangle {
        std::array<u32, 3> v;  // indices into the cell's vertices
        u8 type;               // the face's collision type byte
    };

    // The triangles the kernels test, in order: every face record as (v0, v1,
    // v2) (a retail leaf's face count read as a byte, lbu, as the console does; an
    // expanded leaf's whole count), then the first quad_count records again as (v0, v2, v3).
    static std::vector<Triangle> cell_triangles(const CollisionCell& cell) {
        const std::size_t count =
            cell.header.extended ? cell.header.face_count : (cell.header.face_count & 0xff);
        const std::size_t faces = std::min<std::size_t>(count, cell.faces.size());

        const std::size_t quads =
            std::min({std::size_t{cell.header.quad_count}, cell.faces.size(), cell.quad_v3.size()});
        std::vector<Triangle> out;

        out.reserve(faces + quads);

        // First every face as (v0, v1, v2).
        for (std::size_t i = 0; i < faces; ++i) {
            out.push_back({cell.faces[i].v, cell.faces[i].type});
        }

        // Then each quad's second half as (v0, v2, v3), after all the first halves, as the kernels
        // do.
        for (std::size_t i = 0; i < quads; ++i) {
            const auto& f = cell.faces[i];

            out.push_back({{f.v[0], f.v[2], cell.quad_v3[i]}, f.type});
        }

        return out;
    }

    // Flags 0x80 (type bit 7) and 0x20 (surface id == (flags >> 8) & 0x1f).
    static bool excluded(u32 flags, u8 type) {
        return (flags & 0x80 & type) != 0
               || ((flags & 0x20) != 0 && (((flags >> 8) ^ type) & 0x1f) == 0);
    }

    // The cell at integer coordinates `c`, or null when it is empty or missing.
    static const CollisionCell* cell_of(const CollisionMesh& mesh, const Int3& c) {
        const CollisionCell* cell = mesh.find_cell(c[0], c[1], c[2]);

        // A cell without vertices is skipped (none is on the disc).
        return cell && cell->header.vertex_count != 0 ? cell : nullptr;
    }

    // The running best hit.
    struct Best {
        s32 kind;               // as CollisionHit::kind
        V3 point;               // as CollisionHit::point, in the kernel's units
        V3 normal;              // as CollisionHit::normal
        std::array<V3, 3> tri;  // the hit triangle, in the kernel's units
    };

    // A triangle's first vertex, its edges from that vertex and its face normal.
    struct TriangleFrame {
        V3 v0;  // the first vertex
        V3 e1;  // the first edge, v1 - v0
        V3 e2;  // the second edge, v2 - v0
        V3 n;   // the face normal, e2 x e1
    };

    // The frame of the triangle (v0, v1, v2).
    static TriangleFrame triangle_frame(const V3& v0, const V3& v1, const V3& v2) {
        const V3 e1 = vsub(v1, v0);
        const V3 e2 = vsub(v2, v0);

        return {v0, e1, e2, cross(e2, e1)};
    }

    // Calls test(type, frame) for each triangle of `cell`, in the kernels' order, that is not
    // wholly outside the box [lo, hi] on some axis and that `flags` do not exclude.
    template <typename Test>
    static void for_each_candidate(
        const CollisionCell& cell,
        const std::array<s16, 3>& lo,
        const std::array<s16, 3>& hi,
        u32 flags,
        const Test& test
    ) {
        const auto verts = decode_vertices(cell, lo, hi);

        // Every triangle of the cell, in the kernels' order.
        for (const Triangle& tri : cell_triangles(cell)) {
            const Vertex& v0 = verts[tri.v[0]];
            const Vertex& v1 = verts[tri.v[1]];
            const Vertex& v2 = verts[tri.v[2]];

            // Skip triangles wholly outside the box on some axis, and the ones the flags exclude.
            if ((v0.code & v1.code & v2.code) != 0 || excluded(flags, tri.type)) {
                continue;
            }

            test(tri.type, triangle_frame(v0.p, v1.p, v2.p));
        }
    }

    // A triangle hit: `point` is P - v0, the triangle's vertices relative to `centre`.
    static Best record(u8 type, const V3& point, const TriangleFrame& t, const V3& centre) {
        const V3 v0_abs = vadd(t.v0, centre);

        return {
            0x1000 + type,
            vadd(point, v0_abs),
            t.n,
            {v0_abs, vadd(t.e1, v0_abs), vadd(t.e2, v0_abs)},
        };
    }

    // Builds the public hit from the best triangle. `scale` converts the kernel's units back to
    // world units; `pushed` is the push-out centre of the volume queries, if any.
    static CollisionHit output(const Best& b, F best, const std::optional<V3>& pushed, F scale) {
        CollisionHit hit;

        hit.kind = b.kind;
        hit.point = out3(vmuls(b.point, scale));

        // A push-out centre is only produced by the sphere and capsule queries.
        if (pushed) {
            hit.pushed_centre = out3(*pushed);
        }

        hit.normal = out3(b.normal);

        // The three corners of the triangle, scaled back to world units.
        for (std::size_t k = 0; k < 3; ++k) {
            hit.triangle[k] = out3(vmuls(b.tri[k], scale));
        }

        hit.best = M::out(best);

        return hit;
    }

    // ---- The segment ----

    // The segment kernel is CollLine_Fix (0x211870).
    // vmini / vmax of the ends, then the [0, 1024)^3 test the kernel reads
    // from the MAC sign flags.
    static bool in_world(const V3& a, const V3& b, bool expanded) {
        // Each axis of both ends must lie inside the grid, or the game's query returns no hit.
        for (std::size_t k = 0; k < 3; ++k) {
            // The smaller end is below 0, so the segment leaves the grid.
            if (M::neg(M::sub(M::min(a[k], b[k]), M::lit(0)))) {
                return false;
            }

            // An expanded mesh's grid reaches 131072 on each axis instead of 1024.
            const F limit = M::lit(expanded ? k131072Bits : k1024Bits);

            // The larger end is not below 1024, so the segment leaves the grid.
            if (!M::neg(M::sub(M::max(a[k], b[k]), limit))) {
                return false;
            }
        }

        return true;
    }

    // One cell the segment passes through, and the parameter t at which it enters it.
    struct WalkEntry {
        F t;        // where the segment enters the cell
        Int3 cell;  // the cell's coordinates
    };

    // Where the segment a1024 -> b1024 crosses the planes between the cells of its ends, `s` and
    // `e`: per axis, t clamped to [0, 1] in the order the segment meets them. Sets `dir` to the
    // step along each axis.
    static std::array<std::vector<F>, 3> axis_crossings(
        const V3& a1024, const V3& b1024, const Int3& s, const Int3& e, Int3& dir
    ) {
        const V3 d = vsub(b1024, a1024);
        std::array<std::vector<F>, 3> lists;

        // For each axis, list where the segment crosses the planes between its first and last cell.
        for (std::size_t k = 0; k < 3; ++k) {
            const F q = M::div(one(), d[k]);  // vdiv Q, vf0w, vf1x
            s32 at = e[k] - s[k] >= 0 ? s[k] : s[k] + 1;
            const s32 end = e[k] - s[k] >= 0 ? e[k] : e[k] + 1;
            const s32 step = e[k] - s[k] >= 0 ? 1 : -1;

            dir[k] = step;

            // One plane per cell boundary crossed, in the direction the segment moves along this
            // axis.
            while (at != end) {
                at += step;
                // The plane at*4 in x1024 units; t = (plane - a) / d clamped
                // to [0, 1] on its bits.
                const F t = M::mul(M::sub(M::itof(at * 4096), a1024[k]), q);

                lists[k].push_back(M::clamp01(t));
            }
        }

        return lists;
    }

    // Merges the three sorted crossing `lists` into one walk from cell `s`, a step of `dir` per
    // crossing. Merges on the bits; ties go x, then y, then z.
    static std::vector<WalkEntry> merge_crossings(
        const std::array<std::vector<F>, 3>& lists, const Int3& dir, const Int3& s
    ) {
        const std::size_t total = lists[0].size() + lists[1].size() + lists[2].size();
        std::vector<WalkEntry> out;

        out.reserve(total + 1);
        out.push_back({M::lit(0), s});
        Int3 cell = s;
        std::array<std::size_t, 3> next{};

        auto head = [&](std::size_t k) {
            return next[k] < lists[k].size() ? lists[k][next[k]] : M::lit(kWalkEndBits);
        };

        // Merge the three sorted crossing lists into one walk, a step per crossing.
        for (std::size_t n = 0; n < total; ++n) {
            const F x = head(0);
            const F y = head(1);
            const F z = head(2);
            std::size_t k = 0;

            // Pick the axis whose next crossing comes first, with ties to x, then y, then z.
            if (M::less(y, x)) {
                k = M::less(z, y) ? 2 : 1;
            } else if (M::less(z, x)) {
                // y is not first, but z comes before x.
                k = 2;
            }

            cell[k] += dir[k];
            out.push_back({head(k), cell});
            ++next[k];
        }

        return out;
    }

    // The cell list of the segment (0x2119b0..0x211b38) in walk order,
    // without the t = 1 terminator. Nothing for a zero-length segment: both
    // ends in one cell at the same truncated x1024 point return "no hit" at
    // once (0x211b18).
    static std::optional<std::vector<WalkEntry>> walk(const V3& a1024, const V3& b1024) {
        const Int3 ia{M::ftoi(a1024[0]), M::ftoi(a1024[1]), M::ftoi(a1024[2])};
        const Int3 ib{M::ftoi(b1024[0]), M::ftoi(b1024[1]), M::ftoi(b1024[2])};
        Int3 s{};
        Int3 e{};

        // Cell of each end of the segment: x1024 units divided by 4096 (a shift by 12).
        for (std::size_t k = 0; k < 3; ++k) {
            // psrlw 12: floor(p / 4) for p >= 0.
            s[k] = static_cast<s32>(static_cast<u32>(ia[k]) >> 12);
            e[k] = static_cast<s32>(static_cast<u32>(ib[k]) >> 12);
        }

        // Both ends in one cell: no crossings to list.
        if (s == e) {
            // The same truncated point twice is a zero-length segment, which hits nothing.
            if (ia == ib) {
                return std::nullopt;
            }

            return std::vector<WalkEntry>{{M::lit(0), s}};
        }

        Int3 dir{};
        const auto lists = axis_crossings(a1024, b1024, s, e, dir);

        return merge_crossings(lists, dir, s);
    }

    // The public form of walk(): the cells of the segment p0 -> p1 with their entry parameters,
    // or nothing when the segment is outside the grid or has zero length.
    static std::optional<std::vector<CollisionLineCell>> line_cells(
        const std::array<float, 3>& p0, const std::array<float, 3>& p1
    ) {
        const V3 a = in3(p0);
        const V3 b = in3(p1);

        // A segment outside the grid has no cells.
        if (!in_world(a, b, false)) {
            return std::nullopt;
        }

        const auto list = walk(vmuls(a, M::lit(k1024Bits)), vmuls(b, M::lit(k1024Bits)));

        // A zero-length segment has no cells either.
        if (!list) {
            return std::nullopt;
        }

        std::vector<CollisionLineCell> out;

        // Convert each walk entry, up to the terminator.
        for (const WalkEntry& w : *list) {
            // The t = 1 entry is the end of the segment, not a cell entered.
            if (M::equal(w.t, one())) {
                break;
            }

            out.push_back({M::out(w.t), w.cell});
        }

        return out;
    }

    // A segment-triangle hit: the parameter and the point.
    struct LineTriangleHit {
        F t;   // the segment parameter of the hit
        V3 p;  // P - v0
    };

    // The segment query: the segment in x1024 units and the best hit so far.
    struct LineQuery {
        u32 flags;                 // the query's collision_flags
        V3 a1024;                  // the segment's start
        V3 b1024;                  // the segment's end
        V3 d;                      // vf13: b1024 - a1024
        F best_t;                  // vf24.x: the parameter of the best hit
        std::optional<Best> best;  // the best hit so far
    };

    // The segment of `q`, from a_rel to b_rel relative to the cell centre, against one triangle: a
    // hit strictly before best_t.
    static std::optional<LineTriangleHit> line_triangle(
        const LineQuery& q, const V3& a_rel, const V3& b_rel, const TriangleFrame& t
    ) {
        const F dn = dot_x(q.d, t.n);
        const F s0 = dot_x(vsub(t.v0, a_rel), t.n);
        const F s1 = dot_x(vsub(t.v0, b_rel), t.n);
        const F at = M::div(s0, dn);

        // Back-face culling: unless the faces are two-sided, the segment must go from the front to
        // the back.
        if ((q.flags & collision_flags::kTwoSided) == 0 && (!M::neg(s0) || !M::pos(s1))) {
            return std::nullopt;
        }

        // Both ends on the same side of the plane: the segment does not cross it.
        if (M::neg(s0) == M::neg(s1)) {
            return std::nullopt;
        }

        const V3 p = vmadds(vsub(a_rel, t.v0), q.d, at);
        const F c0 = dot_x(cross(p, t.e1), t.n);
        const F c1 = dot_x(cross(t.e2, p), t.n);
        const F c2 = dot_x(cross(vsub(p, t.e1), vsub(t.e2, t.e1)), t.n);
        const F margin = M::sub(q.best_t, at);

        // The point must be inside all three edges, and the hit must be nearer than the best so
        // far.
        if (M::neg(c0) || M::neg(c1) || M::neg(c2) || !M::pos(margin)) {
            return std::nullopt;
        }

        return LineTriangleHit{at, p};
    }

    // The cell centre in x1024 units: the cell origin (c << 12) plus half a cell (2048).
    static Int3 centre_int(const Int3& c) {
        return {(c[0] << 12) + 2048, (c[1] << 12) + 2048, (c[2] << 12) + 2048};
    }

    // The box of the stretch of the segment of `q` from t_enter to t_next, integer x1024 relative
    // to the cell centre `ci`, widened by one: its low and high corners.
    static std::pair<std::array<s16, 3>, std::array<s16, 3>> stretch_box(
        const LineQuery& q, const Int3& ci, F t_enter, F t_next
    ) {
        const V3 pe = vmadds(q.a1024, q.d, t_enter);
        const V3 pn = vmadds(q.a1024, q.d, t_next);
        std::array<s16, 3> lo{};
        std::array<s16, 3> hi{};

        // Box of the segment's stretch in this cell, per axis, relative to the cell centre.
        for (std::size_t k = 0; k < 3; ++k) {
            const s32 enter =
                static_cast<s32>(static_cast<u32>(M::ftoi(pe[k])) - static_cast<u32>(ci[k]));
            const s32 leave =
                static_cast<s32>(static_cast<u32>(M::ftoi(pn[k])) - static_cast<u32>(ci[k]));
            lo[k] = static_cast<s16>(std::min(enter, leave) - 1);
            hi[k] = static_cast<s16>(std::max(enter, leave) + 1);
        }

        return {lo, hi};
    }

    // Tests the triangles of `cell`, at `c`, against the stretch of the segment of `q` from
    // t_enter to t_next, keeping each hit nearer than the best in `q`.
    static void line_cell(
        LineQuery& q, const CollisionCell& cell, const Int3& c, F t_enter, F t_next
    ) {
        const Int3 ci = centre_int(c);

        const auto [lo, hi] = stretch_box(q, ci, t_enter, t_next);
        const V3 centre{M::itof(ci[0]), M::itof(ci[1]), M::itof(ci[2])};  // vf16
        const V3 a_rel = vsub(q.a1024, centre);                           // vf14
        const V3 b_rel = vsub(q.b1024, centre);                           // vf15

        // Keep each hit nearer than the best so far.
        for_each_candidate(cell, lo, hi, q.flags, [&](u8 type, const TriangleFrame& t) {
            const auto hit = line_triangle(q, a_rel, b_rel, t);

            // No hit nearer than the best so far on this triangle.
            if (!hit) {
                return;
            }

            q.best_t = hit->t;
            q.best = record(type, hit->p, t, centre);
        });
    }

    // The segment query: the nearest hit along p0 -> p1, walking the cells in order.
    static std::optional<CollisionHit> line(
        const CollisionMesh& mesh,
        const std::array<float, 3>& p0,
        const std::array<float, 3>& p1,
        u32 flags
    ) {
        const V3 a = in3(p0);
        const V3 b = in3(p1);

        // A mesh with either 32-bit offset table was written by the editor for a wider grid.
        const bool expanded = mesh.has_extended_leaf_index || mesh.has_extended_slab_index;

        // A segment outside the grid hits nothing.
        if (!in_world(a, b, expanded)) {
            return std::nullopt;
        }

        const V3 a1024 = vmuls(a, M::lit(k1024Bits));
        const V3 b1024 = vmuls(b, M::lit(k1024Bits));
        const auto list = walk(a1024, b1024);

        // A zero-length segment, or a query that skips the world mesh, hits nothing.
        if (!list || (flags & collision_flags::kSkipWorld) != 0) {
            return std::nullopt;
        }

        LineQuery q{flags, a1024, b1024, vsub(b1024, a1024), one(), std::nullopt};

        // Visit the cells in the order the segment enters them, nearest first.
        for (std::size_t i = 0; i < list->size(); ++i) {
            const F t_enter = (*list)[i].t;
            const Int3 c = (*list)[i].cell;
            const F t_next = i + 1 < list->size() ? (*list)[i + 1].t : one();

            // The t = 1 entry ends the walk.
            if (M::equal(t_enter, one())) {
                break;
            }

            // A hit found earlier than this cell's entry cannot be beaten by later cells.
            if (q.best && M::less_equal(q.best_t, t_enter)) {
                break;
            }

            const CollisionCell* cell = cell_of(mesh, c);

            // A cell with no geometry is skipped.
            if (cell) {
                line_cell(q, *cell, c, t_enter, t_next);
            }
        }

        // Nothing was hit in any cell.
        if (!q.best) {
            return std::nullopt;
        }

        return output(*q.best, q.best_t, std::nullopt, M::lit(kInv1024Bits));
    }

    // ---- The sphere and the capsule ----

    // The sphere kernel is at 0x212960 and the capsule kernel at 0x2135a0.
    // A sphere or capsule prepared for the cell walk: centre, box and radius in the units the
    // kernels use. The capsule is a sphere swept up by `h1024`.
    struct Volume {
        V3 c1024;   // vf31: the centre, or the capsule's base
        V3 lo;      // the query box in world units (vf19 / vf20 before scaling)
        V3 hi;      // the box's high corner, world units
        V3 lo1024;  // lo in x1024 units
        V3 hi1024;  // hi in x1024 units
        F r1024;    // vf30.x
        F h1024;    // vf30.z, the capsule only
        F rr;       // (r * 1024)^2, vf24.x before the shrink
    };

    // The bounds checks: c - r >= 0 and hi - 1024 < 0 on every axis (MAC
    // sign flags), r > +0 (and h > +0 for the capsule) on the bits.
    static std::optional<Volume> volume(
        const std::array<float, 3>& centre,
        float radius,
        std::optional<float> height,
        bool expanded = false
    ) {
        const V3 c = in3(centre);
        const F r = M::in(radius);
        Volume v{};

        // The box is the centre plus or minus the radius on every axis.
        for (std::size_t k = 0; k < 3; ++k) {
            v.lo[k] = M::sub(c[k], r);
            v.hi[k] = M::add(c[k], r);
        }

        // The capsule's box extends up by its height.
        if (height) {
            v.hi[2] = M::add(v.hi[2], M::in(*height));
        }

        v.r1024 = M::mul(r, M::lit(k1024Bits));

        // The box must not reach below 0 on any axis.
        for (std::size_t k = 0; k < 3; ++k) {
            // The low corner is negative, so the volume leaves the grid.
            if (M::neg(M::sub(v.lo[k], M::lit(0)))) {
                return std::nullopt;
            }
        }

        // A radius that is not above +0 is not a volume.
        if (!M::pos(r)) {
            return std::nullopt;
        }

        // The box must stay below 1024 on every axis.
        for (std::size_t k = 0; k < 3; ++k) {
            // An expanded mesh's grid reaches 131072 on each axis instead of 1024.
            const F limit = M::lit(expanded ? k131072Bits : k1024Bits);

            // The high corner reaches 1024, so the volume leaves the grid.
            if (!M::neg(M::sub(v.hi[k], limit))) {
                return std::nullopt;
            }
        }

        // A capsule needs a height above +0.
        if (height && !M::pos(M::in(*height))) {
            return std::nullopt;
        }

        v.c1024 = vmuls(c, M::lit(k1024Bits));
        v.lo1024 = vmuls(v.lo, M::lit(k1024Bits));
        v.hi1024 = vmuls(v.hi, M::lit(k1024Bits));
        v.h1024 = height ? M::mul(M::in(*height), M::lit(k1024Bits)) : M::lit(0);
        v.rr = M::mul(v.r1024, v.r1024);

        return v;
    }

    // Whether the base sphere of `v` reaches into cell `c`: the squared distance from the centre
    // to the cell's box, ((-r^2 + dx^2) + dy^2) + dz^2 with `negative_rr` = -r^2, is below 0.
    static bool touches_cell(const Volume& v, const Int3& c, F negative_rr) {
        V3 p{};

        // Clamp the centre onto the cell's box per axis, giving the nearest point of the cell.
        for (std::size_t k = 0; k < 3; ++k) {
            const F cmin = M::itof(c[k] * 4096);
            const F cmax = M::add(cmin, M::lit(k4096Bits));

            p[k] = M::min(M::max(cmin, v.c1024[k]), cmax);
        }

        const V3 sq = vmul(vsub(p, v.c1024), vsub(p, v.c1024));

        const F s =
            M::add(M::add(M::add(negative_rr, sq[0]), M::mul(one(), sq[1])), M::mul(one(), sq[2]));

        return M::neg(s);
    }

    // Appends to `out` the cells of the X row from `first` to x = `x_last` that the base sphere of
    // `v` reaches into, in X order.
    static void append_touching_row(
        const Volume& v, const Int3& first, s32 x_last, std::vector<Int3>& out
    ) {
        const F negative_rr = M::sub(M::lit(0), v.rr);  // vf14.y

        // X runs innermost, the order the game visits cells in.
        for (s32 x = first[0]; x <= x_last; ++x) {
            const Int3 c{x, first[1], first[2]};

            // Keep the cell when its nearest point is inside the sphere.
            if (touches_cell(v, c, negative_rr)) {
                out.push_back(c);
            }
        }
    }

    // Every cell of the box (vftoi0(p) >> 2), Z outer, Y, X inner, kept when
    // the squared distance from the centre to the cell's box is below r^2:
    // ((-r^2 + dx^2) + dy^2) + dz^2 < 0, unshrunk. For the capsule this is the
    // base sphere only.
    static std::vector<Int3> volume_cells(const Volume& v) {
        Int3 lo{};
        Int3 hi{};

        // The box's corner cells: the truncated world value divided by 4.
        for (std::size_t k = 0; k < 3; ++k) {
            lo[k] = static_cast<s32>(static_cast<u32>(M::ftoi(v.lo[k])) >> 2);
            hi[k] = static_cast<s32>(static_cast<u32>(M::ftoi(v.hi[k])) >> 2);
        }

        std::vector<Int3> out;

        // Z is the outer loop, then Y, then X, the order the game visits cells in.
        for (s32 z = lo[2]; z <= hi[2]; ++z) {
            // Y runs inside Z.
            for (s32 y = lo[1]; y <= hi[1]; ++y) {
                append_touching_row(v, {lo[0], y, z}, hi[0], out);
            }
        }

        return out;
    }

    // A volume seen from one cell: its centre and its box relative to the cell centre, in x1024
    // units, the box truncated to the s16 the vertex test compares with.
    struct CellFrame {
        V3 centre;              // vf23
        V3 c_rel;               // vf22: the centre relative to the cell centre
        std::array<s16, 3> lo;  // the box's low corner from the cell centre
        std::array<s16, 3> hi;  // the box's high corner from the cell centre
    };

    // The outcode box: vftoi0 of the query box relative to the cell centre,
    // truncated to 16 bits, with no margin.
    static CellFrame cell_frame(const Volume& v, const Int3& c) {
        CellFrame f{};

        // Per axis: the cell centre in x1024 units and the query box relative to it.
        for (std::size_t k = 0; k < 3; ++k) {
            f.centre[k] = M::add(M::itof(c[k] * 4096), M::lit(k2048Bits));
            f.lo[k] = static_cast<s16>(M::ftoi(M::sub(v.lo1024[k], f.centre[k])));
            f.hi[k] = static_cast<s16>(M::ftoi(M::sub(v.hi1024[k], f.centre[k])));
        }

        f.c_rel = vsub(v.c1024, f.centre);

        return f;
    }

    // The push-out on return (0x213510 / 0x2143c8): Q = r / sqrt(best);
    // sphere: ((c - hit) * Q) / 1024 + hit / 1024; the capsule the same from
    // the axis point at height k = clamp(hit.z - c.z, 0, h), k taken off again
    // after the scale.
    static V3 pushed(const Volume& v, const Best& b, F best, bool capsule) {
        const F q = M::div(v.r1024, M::sqrt(best));
        V3 d = vsub(v.c1024, b.point);
        F k = M::lit(0);

        // The capsule pushes out from the nearest point of its axis, not from its base.
        if (capsule) {
            const F up = M::sub(b.point[2], v.c1024[2]);

            k = M::max(M::min(up, v.h1024), M::lit(0));
            d[2] = M::add(d[2], k);
        }

        d = vmuls(d, q);

        // Take the axis offset back off, so the result is a base position again.
        if (capsule) {
            d[2] = M::sub(d[2], k);
        }

        return vadd(vmuls(d, M::lit(kInv1024Bits)), vmuls(b.point, M::lit(kInv1024Bits)));
    }

    // The nearest point of edge a -> b to p (all relative to v0):
    // t = ((p - a).(b - a)) / |b - a|^2 clamped to [0, 1], a + (b - a) * t.
    static V3 edge_point(const V3& p, const V3& a, const V3& b) {
        const V3 ba = vsub(b, a);
        F t = M::div(dot_x(vsub(p, a), ba), dot_x(ba, ba));

        t = M::min(M::max(M::add(M::lit(0), t), M::lit(0)), one());
        return vmadds(a, ba, t);
    }

    // A sphere or capsule hit on a triangle: the nearest point and its squared distance.
    struct VolumeTriangleHit {
        V3 point;  // the nearest point - v0
        F d2;      // its squared distance from the centre
    };

    // The shared tail of the volume tests: p is the plane projection (relative
    // to v0) at squared distance d2; the edge tests pick the first failing edge
    // (v0v1, then v2v0, then v1v2) and its nearest point to p, whose squared
    // distance to `from` must not exceed best.
    static std::optional<VolumeTriangleHit> nearest_on_triangle(
        const V3& p, F d2, const V3& from, const TriangleFrame& t, F best
    ) {
        // The plane's distance already exceeds the best, so no point of the triangle can beat it.
        if (M::neg(M::sub(best, d2))) {
            return std::nullopt;
        }

        const F c0 = dot_y(cross(p, t.e1), t.n);
        const F c1 = dot_y(cross(t.e2, p), t.n);
        const F c2 = dot_y(cross(vsub(p, t.e1), vsub(t.e2, t.e1)), t.n);
        V3 a{};
        V3 b{};

        // The first failing edge test, if any, picks the edge to measure to.
        if (M::neg(c0)) {
            a = zero3();
            b = t.e1;
        } else if (M::neg(c1)) {
            // Outside the v2-v0 edge: measure to that edge.
            a = t.e2;
            b = zero3();
        } else if (!M::neg(c2)) {
            // Inside all three edges: the plane projection is the nearest point.
            return VolumeTriangleHit{p, d2};
        } else {
            // Only the v1-v2 edge failed.
            a = t.e1;
            b = t.e2;
        }

        const V3 q = edge_point(p, a, b);
        const V3 diff = vsub(q, from);
        const F d2_edge = dot_x(diff, diff);

        // The nearest edge point is not within the best distance either.
        if (M::neg(M::sub(best, d2_edge))) {
            return std::nullopt;
        }

        return VolumeTriangleHit{q, d2_edge};
    }

    // The squared length of the offset to the plane, summed in the kernels' order.
    static F plane_distance2(const V3& nq) {
        const V3 sq = vmul(nq, nq);

        return M::add(M::add(sq[0], sq[1]), M::mul(one(), sq[2]));
    }

    // The sphere against one triangle (0x212d88..0x212f34): `c_rel` is the centre relative to the
    // cell centre.
    static std::optional<VolumeTriangleHit> sphere_triangle(
        u32 flags, const V3& c_rel, const TriangleFrame& t, F best
    ) {
        const V3 w = vsub(c_rel, t.v0);  // vf4
        const F s = dot_x(w, t.n);
        const F nn = dot_x(t.n, t.n);
        const F q = M::div(s, nn);

        // Unless faces are two-sided, a centre behind the plane misses.
        if ((flags & collision_flags::kTwoSided) == 0 && M::neg(s)) {
            return std::nullopt;
        }

        const V3 nq = vmuls(t.n, q);
        const V3 p = vmadds(w, vsub(zero3(), t.n), q);  // ACC = w; + (-N) * Q

        return nearest_on_triangle(p, plane_distance2(nq), w, t, best);
    }

    // A capsule seen from one triangle, relative to its v0.
    struct CapsuleFrame {
        V3 bottom;  // vf4: base - v0
        V3 top;     // vf5: top - v0
        F h;        // the height, x1024
        F sb;       // the base's plane offset, bottom . n
        F st;       // the top's plane offset, top . n
        F nn;       // n . n
    };

    // The axis point (vf13) at height pz and its plane offset N * Q (vf8): 0x213bd8,
    // k = clamp(pz - base.z, 0, h), axis = (base.x, base.y, k + base.z).
    static std::pair<V3, V3> axis_at(const CapsuleFrame& c, const V3& n, F pz) {
        const F k = M::max(M::min(M::sub(pz, c.bottom[2]), c.h), M::lit(0));
        const V3 axis{c.bottom[0], c.bottom[1], M::add(k, c.bottom[2])};

        return std::pair{axis, vmuls(n, M::div(dot_x(axis, n), c.nn))};
    }

    // The axis point nearest a sloped face and its plane offset: an end of the axis, or where the
    // axis meets the plane.
    static std::pair<V3, V3> sloped_axis(const CapsuleFrame& c, const TriangleFrame& t) {
        const F q = M::div(c.sb, M::mul(c.h, t.n[2]));
        const F b1z = M::sub(c.bottom[2], t.e1[2]);
        const F b2z = M::sub(c.bottom[2], t.e2[2]);
        const F t1z = M::sub(c.top[2], t.e1[2]);
        const F t2z = M::sub(c.top[2], t.e2[2]);

        // The base is at or above every vertex's height, so the base is the nearest axis point.
        if (!M::neg(c.bottom[2]) && !M::neg(b1z) && !M::neg(b2z)) {
            return {c.bottom, vmuls(t.n, M::div(c.sb, c.nn))};
        }

        // The top is below every vertex's height: the nearest axis point is the top.
        if (M::neg(c.top[2]) && M::neg(t1z) && M::neg(t2z)) {
            return {c.top, vmuls(t.n, M::div(c.st, c.nn))};
        }

        // Where the axis meets the plane: (base.xy, base.z - h * Q).
        const V3 x{c.bottom[0], c.bottom[1], M::sub(c.bottom[2], M::mul(c.h, q))};
        const F c0 = dot_y(cross(x, t.e1), t.n);
        const F c1 = dot_y(cross(t.e2, x), t.n);
        const F c2 = dot_y(cross(vsub(x, t.e1), vsub(t.e2, t.e1)), t.n);
        V3 p = x;

        // The axis meets the plane outside an edge: use that edge's nearest point.
        if (M::neg(c0)) {
            p = edge_point(x, zero3(), t.e1);
        } else if (M::neg(c1)) {
            // Outside the v2-v0 edge.
            p = edge_point(x, t.e2, zero3());
        } else if (M::neg(c2)) {
            // Outside the v1-v2 edge.
            p = edge_point(x, t.e1, t.e2);
        }

        return axis_at(c, t.n, p[2]);
    }

    // The capsule against one triangle (0x2139a8..): `c_rel` is the base
    // relative to the cell centre, h the height (x1024).
    static std::optional<VolumeTriangleHit> capsule_triangle(
        u32 flags, const V3& c_rel, F h, const TriangleFrame& t, F best
    ) {
        const V3 bottom = vsub(c_rel, t.v0);  // vf4: base - v0
        V3 top = bottom;                      // vf5: top - v0

        top[2] = M::add(top[2], h);
        const F sb = dot_x(bottom, t.n);
        const F st = dot_x(top, t.n);

        // Unless faces are two-sided, a capsule with both ends behind the plane misses.
        if ((flags & collision_flags::kTwoSided) == 0 && M::neg(sb) && M::neg(st)) {
            return std::nullopt;
        }

        const CapsuleFrame c{bottom, top, h, sb, st, dot_x(t.n, t.n)};
        std::pair<V3, V3> axis;

        // A nearly vertical face (|n.z| < 1): use the axis point at v0's height.
        if (M::magnitude_below_one(t.n[2])) {
            axis = axis_at(c, t.n, M::lit(0));
        } else {
            // A sloped face: use an end of the axis, or where the axis meets the plane.
            axis = sloped_axis(c, t);
        }

        const V3 p = vsub(axis.first, axis.second);

        return nearest_on_triangle(p, plane_distance2(axis.second), axis.first, t, best);
    }

    // The sphere and capsule query's running state.
    struct VolumeQuery {
        bool capsule;              // the volume is a capsule, not a sphere
        u32 flags;                 // the query's collision_flags
        F shrink;                  // the factor each new best distance is shrunk by
        F best_d;                  // the squared distance a hit must beat
        std::optional<Best> best;  // the best hit so far
    };

    // Tests every triangle of `cell`, at `c`, against the volume `v`, keeping each hit nearer than
    // the best in `q`.
    static void volume_cell(
        VolumeQuery& q, const Volume& v, const CollisionCell& cell, const Int3& c
    ) {
        const CellFrame f = cell_frame(v, c);

        // Keep each hit nearer than the best so far.
        for_each_candidate(cell, f.lo, f.hi, q.flags, [&](u8 type, const TriangleFrame& t) {
            const auto hit = q.capsule ? capsule_triangle(q.flags, f.c_rel, v.h1024, t, q.best_d)
                                       : sphere_triangle(q.flags, f.c_rel, t, q.best_d);

            // No triangle point nearer than the best so far.
            if (!hit) {
                return;
            }

            q.best_d = M::mul(hit->d2, q.shrink);
            q.best = record(type, hit->point, t, f.centre);
        });
    }

    // The sphere and capsule query: tests the cells the volume overlaps and returns the nearest
    // hit with its push-out centre. The best distance starts at the shrunk r^2, so only nearer
    // hits count.
    static std::optional<CollisionHit> volume_query(
        const CollisionMesh& mesh, const Volume& v, bool capsule, u32 flags
    ) {
        const F shrink = M::lit(kCollisionBestShrinkBits);
        VolumeQuery q{capsule, flags, shrink, M::mul(v.rr, shrink), std::nullopt};

        // The flags can skip the world mesh, in which case nothing is tested.
        if ((flags & collision_flags::kSkipWorld) == 0) {
            // Only cells the volume overlaps are tested.
            for (const Int3& c : volume_cells(v)) {
                const CollisionCell* cell = cell_of(mesh, c);

                // A cell with no geometry is skipped.
                if (cell) {
                    volume_cell(q, v, *cell, c);
                }
            }
        }

        // Nothing was hit.
        if (!q.best) {
            return std::nullopt;
        }

        return output(
            *q.best, q.best_d, pushed(v, *q.best, q.best_d, capsule), M::lit(kInv1024Bits)
        );
    }

    // ---- The hero groups ----

    // The hero-group kernel is at 0x214d70. It works at x64, in absolute coordinates.
    // The hero-group query's sphere and running state.
    struct HeroQuery {
        V3 c64;                    // vf31: the centre, x64
        F r64;                     // vf30.x: the radius, x64
        std::array<s16, 3> lo;     // the query box's low corner, truncated to 16 bits
        std::array<s16, 3> hi;     // the query box's high corner, truncated to 16 bits
        F shrink;                  // the factor each new best distance is shrunk by
        F best_d;                  // vf24.x: the squared distance a hit must beat
        std::optional<Best> best;  // the best hit so far
    };

    // The bounding-sphere cull: ((dy^2 - (r + R)^2) + dx^2) + dz^2, kept when negative, or when it
    // and dx^2 are both +0 (the kernel tests the y:x lanes as one 64-bit word).
    static bool group_in_reach(const HeroQuery& q, const HeroCollisionGroup& g) {
        const V3 s{M::itof(g.sphere[0]), M::itof(g.sphere[1]), M::itof(g.sphere[2])};
        const F rr = M::add(q.r64, M::itof(g.sphere[3]));
        const V3 d = vsub(s, q.c64);
        const V3 sq = vmul(d, d);

        const F cull = M::add(
            M::add(M::sub(sq[1], M::mul(rr, rr)), M::mul(one(), sq[0])), M::mul(one(), sq[2])
        );

        return M::neg(cull) || (M::pos_zero(cull) && M::pos_zero(sq[0]));
    }

    // The vertices of group `g`, zero-extended, with outcodes on their low 16 bits against the
    // query box of `q` (no margin, no cell centre).
    static std::vector<Vertex> hero_vertices(const HeroQuery& q, const HeroCollisionGroup& g) {
        std::vector<Vertex> verts;

        // Hero vertices are absolute, so no cell centre is subtracted.
        for (const auto& v : g.vertices) {
            const std::array<s16, 3> h{
                static_cast<s16>(v[0]), static_cast<s16>(v[1]), static_cast<s16>(v[2])
            };
            verts.push_back(
                {{M::itof(v[0]), M::itof(v[1]), M::itof(v[2])}, outcode(h, q.lo, q.hi)}
            );
        }

        return verts;
    }

    // Tests the triangles of group `g` against the sphere of `q`, keeping each hit nearer than the
    // best in `q`.
    static void hero_group(HeroQuery& q, const HeroCollisionGroup& g) {
        const std::vector<Vertex> verts = hero_vertices(q, g);

        const std::size_t count =
            std::min<std::size_t>(g.triangle_count & 0xff, g.triangles.size());

        // The triangle count is read as a byte, as the kernel does.
        for (std::size_t i = 0; i < count; ++i) {
            const auto& idx = g.triangles[i];

            // An index outside the group's vertices would read outside it; skip the triangle.
            if (idx[0] >= verts.size() || idx[1] >= verts.size() || idx[2] >= verts.size()) {
                continue;
            }

            const Vertex& v0 = verts[idx[0]];
            const Vertex& v1 = verts[idx[1]];
            const Vertex& v2 = verts[idx[2]];

            // Skip triangles wholly outside the box on some axis.
            if ((v0.code & v1.code & v2.code) != 0) {
                continue;
            }

            const TriangleFrame t = triangle_frame(v0.p, v1.p, v2.p);
            const auto hit = sphere_triangle(0, q.c64, t, q.best_d);

            // No triangle point nearer than the best so far.
            if (!hit) {
                continue;
            }

            q.best_d = M::mul(hit->d2, q.shrink);
            // The type is the record's pad byte, zero on every level.
            q.best = record(0, hit->point, t, zero3());
        }
    }

    // A sphere against the hero-only groups: a bounding-sphere cull per group, then the sphere
    // test on each triangle that survives.
    static std::optional<CollisionHit> hero_groups(
        const CollisionMesh& mesh, const std::array<float, 3>& centre, float radius
    ) {
        // A level without hero groups has none to hit.
        if (mesh.hero_groups.empty()) {
            return std::nullopt;
        }

        const F r64 = M::mul(M::in(radius), M::lit(k64Bits));
        const V3 c64 = vmuls(in3(centre), M::lit(k64Bits));
        HeroQuery q{c64, r64, {}, {}, M::lit(kCollisionBestShrinkBits), M::mul(r64, r64), {}};

        // The query box in x64 units, truncated to 16 bits like the kernel's pack.
        for (std::size_t k = 0; k < 3; ++k) {
            q.lo[k] = static_cast<s16>(M::ftoi(M::sub(c64[k], r64)));
            q.hi[k] = static_cast<s16>(M::ftoi(M::add(c64[k], r64)));
        }

        // Test each group in file order, skipping those whose bounding sphere is out of reach.
        for (const HeroCollisionGroup& g : mesh.hero_groups) {
            // Only a group in reach is tested.
            if (group_in_reach(q, g)) {
                hero_group(q, g);
            }
        }

        // Nothing was hit.
        if (!q.best) {
            return std::nullopt;
        }

        const F qr = M::div(r64, M::sqrt(q.best_d));  // vrsqrt Q, vf30.x, vf24.x
        const V3 d = vmuls(vmuls(vsub(c64, q.best->point), qr), M::lit(kInv64Bits));
        const V3 push = vadd(d, vmuls(q.best->point, M::lit(kInv64Bits)));

        return output(*q.best, q.best_d, push, M::lit(kInv64Bits));
    }
};

// ---- Choosing the arithmetic ----

// Runs `Op<M>::run(args...)` with the arithmetic `model` names. The Op structs below exist
// because a template argument cannot be a function template.
template <template <typename> class Op, typename... Args>
auto dispatch(FloatModel model, Args&&... args) {
    // The console model rounds as the console does; the native model uses IEEE floats.
    if (model == FloatModel::Console) {
        return Op<ConsoleMath>::run(std::forward<Args>(args)...);
    }

    return Op<NativeMath>::run(std::forward<Args>(args)...);
}

// Each Op adapts one kernel to the dispatch signature.
template <typename M>
struct LineOp {
    // Runs the segment kernel.
    static std::optional<CollisionHit> run(
        const CollisionMesh& mesh,
        const std::array<float, 3>& p0,
        const std::array<float, 3>& p1,
        u32 flags
    ) {
        return Kernels<M>::line(mesh, p0, p1, flags);
    }
};

// Adapts the sphere kernel.
template <typename M>
struct SphereOp {
    // Runs the sphere kernel; nothing when the sphere is not a volume inside the grid.
    static std::optional<CollisionHit> run(
        const CollisionMesh& mesh, const std::array<float, 3>& centre, float radius, u32 flags
    ) {
        const auto v = Kernels<M>::volume(
            centre,
            radius,
            std::nullopt,
            mesh.has_extended_leaf_index || mesh.has_extended_slab_index
        );

        return v ? Kernels<M>::volume_query(mesh, *v, false, flags) : std::nullopt;
    }
};

// Adapts the capsule kernel.
template <typename M>
struct CapsuleOp {
    // Runs the capsule kernel; nothing when the capsule is not a volume inside the grid.
    static std::optional<CollisionHit> run(
        const CollisionMesh& mesh,
        const std::array<float, 3>& base,
        float height,
        float radius,
        u32 flags
    ) {
        const auto v = Kernels<M>::volume(
            base, radius, height, mesh.has_extended_leaf_index || mesh.has_extended_slab_index
        );
        return v ? Kernels<M>::volume_query(mesh, *v, true, flags) : std::nullopt;
    }
};

// Adapts the hero groups' kernel.
template <typename M>
struct HeroOp {
    // Runs the hero groups' kernel.
    static std::optional<CollisionHit> run(
        const CollisionMesh& mesh, const std::array<float, 3>& centre, float radius
    ) {
        return Kernels<M>::hero_groups(mesh, centre, radius);
    }
};

// Adapts the segment's cell walk.
template <typename M>
struct LineCellsOp {
    // Returns the cells the segment passes through.
    static std::optional<std::vector<CollisionLineCell>> run(
        const std::array<float, 3>& p0, const std::array<float, 3>& p1
    ) {
        return Kernels<M>::line_cells(p0, p1);
    }
};

// Adapts the volumes' cell range.
template <typename M>
struct VolumeCellsOp {
    // Returns the cells a sphere or capsule covers.
    static std::optional<std::vector<Int3>> run(
        const std::array<float, 3>& centre, float radius, std::optional<float> height
    ) {
        const auto v = Kernels<M>::volume(centre, radius, height);

        // The volume is outside the grid, so it covers no cells.
        if (!v) {
            return std::nullopt;
        }

        return Kernels<M>::volume_cells(*v);
    }
};

}  // namespace

// ---- The public queries ----

// The getters decode the kind: world faces carry 0x1000 | type, other kinds carry no type.
int CollisionHit::surface_id() const {
    return kind >= 0 && (kind & 0x1f) != 0x1f ? kind & 0x1f : -1;
}

int CollisionHit::sound_class() const {
    return kind >= 0 && (kind & 0x60) != 0x60 ? (kind & 0x60) >> 5 : 0;
}

std::optional<u8> CollisionHit::face_type() const {
    // Only a hit on a world face (kind 0x1000 and up) has a face type; others do not.
    if (kind >= 0x1000) {
        return static_cast<u8>(kind & 0xff);
    }

    return std::nullopt;
}

std::optional<CollisionHit> collide_line(
    const CollisionMesh& mesh,
    const std::array<float, 3>& p0,
    const std::array<float, 3>& p1,
    u32 flags,
    FloatModel model
) {
    return dispatch<LineOp>(model, mesh, p0, p1, flags);
}

std::optional<CollisionHit> collide_sphere(
    const CollisionMesh& mesh,
    const std::array<float, 3>& centre,
    float radius,
    u32 flags,
    FloatModel model
) {
    return dispatch<SphereOp>(model, mesh, centre, radius, flags);
}

// NOLINTNEXTLINE(readability-function-size): six parameters, the public API the tests pin
std::optional<CollisionHit> collide_capsule(
    const CollisionMesh& mesh,
    const std::array<float, 3>& base,
    float height,
    float radius,
    u32 flags,
    FloatModel model
) {
    return dispatch<CapsuleOp>(model, mesh, base, height, radius, flags);
}

std::optional<CollisionHit> collide_sphere_hero_groups(
    const CollisionMesh& mesh, const std::array<float, 3>& centre, float radius, FloatModel model
) {
    return dispatch<HeroOp>(model, mesh, centre, radius);
}

std::optional<std::vector<CollisionLineCell>> collision_line_cells(
    const std::array<float, 3>& p0, const std::array<float, 3>& p1, FloatModel model
) {
    return dispatch<LineCellsOp>(model, p0, p1);
}

std::optional<std::vector<std::array<s32, 3>>> collision_sphere_cells(
    const std::array<float, 3>& centre, float radius, FloatModel model
) {
    return dispatch<VolumeCellsOp>(model, centre, radius, std::optional<float>{});
}

std::optional<std::vector<std::array<s32, 3>>> collision_capsule_cells(
    const std::array<float, 3>& base, float height, float radius, FloatModel model
) {
    return dispatch<VolumeCellsOp>(model, base, radius, std::optional<float>{height});
}

}  // namespace openrac::assets
