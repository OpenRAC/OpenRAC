// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The rac1 shrub pass's replay (game/rac1/shrub_proc.h) against an oracle: ShrubProc's per-instance
// part as hostgen's asmc translates it, register for register, run on random scenes in synthetic
// memory. The oracle is the expected value; the scenes' numbers are made up around level 0's view.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

#include "assets/geometry/shrub.h"
#include "game/common/profile.h"
#include "game/rac1/game_state.h"
#include "game/rac1/shrub_proc.h"
#include "openrac/ps2float.h"
#include "tests/check.h"

namespace {
using namespace openrac;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s64 = std::int64_t;
using s32 = std::int32_t;

// Returns the bits of `f`.
u32 bits(float f) {
    u32 u = 0;

    std::memcpy(&u, &f, sizeof(u));
    return u;
}

// Returns the float whose bits are `u`.
float fl(u32 u) {
    float f = 0.0f;

    std::memcpy(&f, &u, sizeof(f));
    return f;
}

// Returns the larger of `a` and `b` by the PS2's MAX, which orders floats by their bits as signed
// integers of sign and magnitude.
float key_max(float a, float b) {
    const auto key = [](float f) {
        const u32 u = bits(f);
        return (u >> 31) ? -static_cast<int>(u & 0x7FFFFFFFu) : static_cast<int>(u);
    };

    return key(b) > key(a) ? b : a;
}

// Returns the NTSC-U boot program's blocks, as ShrubProc reads them there.
const game::rac1::GameAddresses& ntsc() {
    return game::rac1::kRac1Ntsc;
}

constexpr u32 kBlock = 0x186F40;  // camera block (camera_position - 0x140)
constexpr u32 kClasses = 0x1D7F30;
constexpr u32 kClassData = 0x1000000;
constexpr u32 kInstances = 0x1100000;
constexpr u32 kMatrices = 0x1200000;

// The emulated memory the scenes are built in: 32 MiB, as the console's.
struct Ram {
    // The bytes, zeroed.
    std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(std::size_t{32} * 1024 * 1024);

    // Writes `v` at `at`, in the host's byte order as the game keeps it.
    template <class T>
    void put(u32 at, T v) {
        std::memcpy(bytes.data() + at, &v, sizeof(v));
    }

    // Returns the value of type `T` at `at`.
    template <class T>
    [[nodiscard]] T get(u32 at) const {
        T v{};

        std::memcpy(&v, bytes.data() + at, sizeof(v));
        return v;
    }
};

// ShrubProc's per-instance part and its lists as hostgen's asmc translates them (0x228F0C on),
// register for register: one entry per instance, the oracle the port's replay is checked against.
struct Oracle {
    // The mesh's fade: 0x80 drawn whole, less while it fades in, 0 not drawn.
    std::uint8_t mesh = 0;
    // The billboard's fade, in the same scale; 0 when it is not drawn.
    std::uint8_t billboard = 0;
    // True when the instance is outside the sides, so the port may draw it where the game does not.
    bool off_sides = false;
};

// The translation's view registers: the view context's pairs and floats, the eye and the view's
// three rows. vf19's second lane is rewritten for each instance.
struct View {
    float vf19[2];  // The view context's pair at 0xA0, scaled by 1/1024.
    float vf20[2];  // The view context's pair at 0xB0.
    float vf21[2];  // The view context's pair at 0x1D0.
    float vf22[3];  // The view context's three floats at 0x1E0.
    float vf23[2];  // The view context's pair at 0x1F0, scaled by 1/1024.
    float vf24[3];  // The eye.
    float vf25[3];  // The view's first row.
    float vf26[3];  // The view's second row.
    float vf27[3];  // The view's third row.
};

// What the translation keeps across classes: the view, the draw distance cap and the lists' counts.
struct Pass {
    View view;           // The view registers.
    s32 r15;             // The cap on an instance's draw distance.
    int billboard_list;  // Sprites in the billboard list.
    int fading_list;     // Meshes in the fading list.
    int clipped_list;    // Instances in the clipped list.
};

// What the translation keeps for one class: its billboard and its opaque list's count.
struct ClassPass {
    u32 r14;          // The class's billboard, 0 for none.
    int opaque_list;  // Instances in the class's opaque list.
};

// The translation's registers for one instance.
struct Lanes {
    float vf1[4];  // The bounding sphere, then the lanes' sums.
    float vf2[3];  // The centre relative to the eye, then in view space.
    float vf3[2];  // The radius both ways, then the lanes' differences.
    float vf4[2];  // The lanes' distances past the view context's pair at 0x1F0.
    float vf5[2];  // The depth times the view context's pair at 0xB0.
    float vf6[2];  // The centre's distance inside the radius's term.
    float vf7[2];  // The sides' differences.
    float vf8[2];  // The radius's terms, then the fade's differences.
    float vf9[2];  // The sides' terms.
};

// Returns the view registers the translation loads from the camera block and the view context.
View read_view(const Ram& ram) {
    View v{};

    // The eye, the view's three rows and the view context's three floats at 0x1E0.
    for (int i = 0; i < 3; ++i) {
        v.vf24[i] = ram.get<float>(kBlock + 0x140 + 4 * i);
        v.vf25[i] = ram.get<float>(kBlock + 0x00 + 4 * i);
        v.vf26[i] = ram.get<float>(kBlock + 0x10 + 4 * i);
        v.vf27[i] = ram.get<float>(kBlock + 0x20 + 4 * i);
        v.vf22[i] = ram.get<float>(ntsc().view_context + 0x1E0 + 4 * i);
    }

    // The view context's pairs at 0xA0 and 0x1F0 (scaled by 1/1024), 0xB0 and 0x1D0.
    for (int i = 0; i < 2; ++i) {
        v.vf19[i] =
            openrac_ps2_mul(ram.get<float>(ntsc().view_context + 0xA0 + 4 * i), fl(0x3A800000));
        v.vf20[i] = ram.get<float>(ntsc().view_context + 0xB0 + 4 * i);
        v.vf21[i] = ram.get<float>(ntsc().view_context + 0x1D0 + 4 * i);
        v.vf23[i] =
            openrac_ps2_mul(ram.get<float>(ntsc().view_context + 0x1F0 + 4 * i), fl(0x3A800000));
    }

    return v;
}

// Turns the centre in `l`, relative to the eye, into view space by the rows of `v`.
void to_view_space(const View& v, Lanes& l) {
    float acc[3];

    // The centre turned into view space, one term of the product per loop.
    for (int i = 0; i < 3; ++i) {
        acc[i] = openrac_ps2_mul(v.vf25[i], l.vf2[0]);
    }

    // The second term.
    for (int i = 0; i < 3; ++i) {
        acc[i] = openrac_ps2_add(acc[i], openrac_ps2_mul(v.vf26[i], l.vf2[1]));
    }

    // The third term.
    for (int i = 0; i < 3; ++i) {
        l.vf2[i] = openrac_ps2_add(acc[i], openrac_ps2_mul(v.vf27[i], l.vf2[2]));
    }
}

// Works out both lanes' terms of `l` against the view `v`, in the translation's order.
void lane_terms(const View& v, Lanes& l) {
    // The radius times the view context's floats at 0x1E0.
    for (int i = 0; i < 2; ++i) {
        l.vf8[i] = openrac_ps2_mul(v.vf22[i], l.vf1[3]);
    }

    // Both lanes' terms in the translation's order.
    for (int i = 0; i < 2; ++i) {
        l.vf1[i] = openrac_ps2_add(l.vf3[i], l.vf2[2]);
        l.vf5[i] = openrac_ps2_mul(v.vf20[i], l.vf2[2]);
        l.vf2[i] = fl(bits(l.vf2[i]) & 0x7FFFFFFFu);
        l.vf7[i] = openrac_ps2_mul(l.vf8[i], v.vf22[2]);
        l.vf3[i] = openrac_ps2_sub(v.vf19[i], l.vf1[i]);
        l.vf9[i] = openrac_ps2_mul(l.vf5[i], v.vf21[i]);
        l.vf6[i] = openrac_ps2_sub(l.vf2[i], l.vf8[i]);
        l.vf8[i] = openrac_ps2_add(l.vf2[i], l.vf7[i]);
        l.vf4[i] = openrac_ps2_sub(l.vf1[i], v.vf23[i]);
    }
}

// Loads the instance at `r20` into `l` and works out its lanes; returns false when the game skips
// the instance before its sides are known.
bool instance_lanes(const Ram& ram, Pass& pass, u32 r20, Lanes& l) {
    // The instance's bounding sphere: centre and radius.
    for (int i = 0; i < 4; ++i) {
        l.vf1[i] = ram.get<float>(r20 + 4 * static_cast<u32>(i));
    }

    u64 r2 = static_cast<u64>(std::min(ram.get<s32>(r20 + 16), pass.r15)) << 32;

    // The centre relative to the eye.
    for (int i = 0; i < 3; ++i) {
        l.vf2[i] = openrac_ps2_sub(l.vf1[i], pass.view.vf24[i]);
    }

    l.vf3[0] = openrac_ps2_add(0.0f, l.vf1[3]);
    const float vf4y = fl(static_cast<u32>(r2 >> 32));

    // An instance with no draw distance is never drawn.
    if (r2 == 0) {
        return false;
    }

    l.vf3[1] = openrac_ps2_sub(0.0f, l.vf1[3]);
    to_view_space(pass.view, l);
    pass.view.vf19[1] = openrac_ps2_sub(vf4y, l.vf1[3]);
    lane_terms(pass.view, l);
    const float vf1z = key_max(0.0f, l.vf2[2]);
    const u64 r1 = bits(l.vf3[0]) | (u64{bits(l.vf3[1])} << 32);

    // The differences whose sign bits decide the sides and the fade.
    for (int i = 0; i < 2; ++i) {
        l.vf7[i] = openrac_ps2_sub(l.vf5[i], l.vf6[i]);
        l.vf8[i] = openrac_ps2_sub(l.vf9[i], l.vf8[i]);
    }

    r2 = r1 << 32;

    // Lane 1 must be non-negative and lane 0 negative, or the game skips the instance.
    if (static_cast<s64>(r1) < 0 || static_cast<s64>(r2) >= 0) {
        return false;
    }

    l.vf1[0] = l.vf1[1];
    l.vf1[1] = vf1z;
    l.vf3[0] = fl(static_cast<u32>(openrac_ps2_ftoi(openrac_ps2_mul(l.vf3[0], 4096.0f))));
    l.vf3[1] = fl(static_cast<u32>(openrac_ps2_ftoi(openrac_ps2_mul(l.vf3[1], 4096.0f))));

    return true;
}

// Decides the billboard's fade of `o` from the instance's billboard fade `r1b` and the lanes `l`;
// returns false when the instance's mesh is not decided after it. `r3` is the translation's r3.
bool billboard_fade(u64 r1b, const Lanes& l, Pass& pass, Oracle& o, u64& r3) {
    r3 = u64{0x8000} << 32;
    u64 r6 = 0x8000;
    bool alone = true;

    // An instance's billboard fade (+0x17) moves where the sprite takes over.
    if (r1b != 0) {
        const u64 v0 = bits(l.vf5[0]) | (u64{bits(l.vf5[1])} << 32);

        r1b <<= 44;
        r3 = r3 + r1b;
        r6 = v0 - r1b;
        r3 = r3 - v0;

        // A negative result leaves the sprite out, and the mesh alone decides.
        if (static_cast<s64>(r6) < 0) {
            alone = false;
        } else {
            r6 = static_cast<u64>(static_cast<s64>(r6) >> 32);
            r6 = static_cast<u32>(std::min<s32>(static_cast<s32>(r6), 0x8000));
        }
    }

    // Without the sprite the mesh alone decides.
    if (!alone) {
        return true;
    }

    r6 = static_cast<u32>(r6) >> 8;

    // A whole sprite (0x80) replaces the mesh; its fade comes from the first lane.
    if (r6 == 0x80) {
        // The billboard list holds 768 sprites; past that the instance is dropped.
        if (pass.billboard_list == 768) {
            return false;
        }

        ++pass.billboard_list;
        u64 r3b = bits(l.vf3[0]) | (u64{bits(l.vf3[1])} << 32);

        r3b = static_cast<u64>(static_cast<s64>(r3b) >> 33);
        r3b = static_cast<u32>(std::min<s32>(static_cast<s32>(r3b), 0x8000));
        o.billboard = static_cast<std::uint8_t>(static_cast<u32>(r3b) >> 8);
        return false;
    }

    // The billboard list holds 768 sprites; past that the sprite is left out.
    if (pass.billboard_list == 768) {
        return false;
    }

    ++pass.billboard_list;
    o.billboard = static_cast<std::uint8_t>(r6);

    return true;
}

// Decides the mesh's fade of `o` from the translation's `r3`, in the class's opaque list or the
// fading list while they have room.
void mesh_fade(u64 r3, Pass& pass, ClassPass& cls, Oracle& o) {
    r3 = static_cast<u64>(static_cast<s64>(r3) >> 32);
    const s32 m = std::min<s32>(static_cast<s32>(r3), 0x8000);

    // A whole mesh goes to the opaque list, a fading one to the fading list.
    if (m == 0x8000) {
        // The class's opaque list holds 256 instances.
        if (cls.opaque_list < 256) {
            ++cls.opaque_list;
            o.mesh = 0x80;
        }
    } else if (pass.fading_list < 256) {
        // A partly faded mesh joins the fading list while it has room (256).
        ++pass.fading_list;
        o.mesh = static_cast<std::uint8_t>(static_cast<u32>(m) >> 8);
    }
}

// Decides the instance at `r20` of a class into `out`, as the translation does.
void shrub_instance(const Ram& ram, Pass& pass, ClassPass& cls, u32 r20, std::vector<Oracle>& out) {
    Lanes l{};

    // An instance the game skips early has nothing decided.
    if (!instance_lanes(ram, pass, r20, l)) {
        return;
    }

    const u32 r10 = ram.get<std::uint16_t>(r20 + 24);
    const u64 r2 = bits(l.vf7[0]) | (u64{bits(l.vf7[1])} << 32);
    const u64 r5 = 0x80000000u;
    u64 r3 = bits(l.vf8[0]) | (u64{bits(l.vf8[1])} << 32);
    const u64 r4 = (bits(l.vf4[0]) | (u64{bits(l.vf4[1])} << 32)) ^ r5;
    auto& o = out[r10];

    o.off_sides = static_cast<s64>(r2) < 0 || static_cast<s64>(r2 << 32) < 0;

    // Outside the sides the game drops the instance.
    if (o.off_sides) {
        return;
    }

    r3 = r3 | r4;

    // Either lane's sign set: drawn whole while the clipped list has room.
    if (static_cast<s64>(r3) < 0 || static_cast<s64>(r3 << 32) < 0) {
        // The clipped list holds 128 instances.
        if (pass.clipped_list < 128) {
            ++pass.clipped_list;
            o.mesh = 0x80;
        }

        return;
    }

    l.vf5[1] = fl(static_cast<u32>(openrac_ps2_ftoi(openrac_ps2_mul(l.vf1[1], 4096.0f))));
    r3 = bits(l.vf3[0]) | (u64{bits(l.vf3[1])} << 32);
    const bool mesh = true;

    // A class with a billboard decides the sprite's fade first.
    if (cls.r14 != 0 && !billboard_fade(ram.get<std::uint8_t>(r20 + 23), l, pass, o, r3)) {
        return;
    }

    // Every instance that reaches here has a mesh to fade.
    if (mesh) {
        mesh_fade(r3, pass, cls, o);
    }
}

// Returns what the translated ShrubProc decides for each instance of the classes in `ram`.
std::vector<Oracle> asmc_shrub_proc(const Ram& ram) {
    Pass pass{read_view(ram), ram.get<s32>(ntsc().moby_end + 0x4C4), 0, 0, 0};
    const s32 classes = ram.get<s32>(ntsc().moby_end + 0x4AC);
    std::vector<Oracle> out(static_cast<std::size_t>(ram.get<s32>(ntsc().moby_end + 0x4B0)));

    // Each class in the table, in the game's order.
    for (s32 c = 0; c < classes; ++c) {
        const u32 cls = ram.get<u32>(kClasses + 4 * static_cast<u32>(c));

        // A class whose flags have bit 0 set is skipped by the game.
        if (ram.get<std::uint16_t>(cls + 0x14) & 1) {
            continue;
        }

        ClassPass class_pass{ram.get<u32>(cls + 0x1C), 0};

        // Each instance of the class, 0x20 bytes each.
        for (u32 n = 0; n < ram.get<std::uint16_t>(cls + 0x16); ++n) {
            shrub_instance(ram, pass, class_pass, ram.get<u32>(cls + 0x18) + 0x20 * n, out);
        }
    }

    return out;
}

// The shape of a random scene.
struct Scene {
    // How many classes it has.
    int classes;
    // The most instances a class has.
    int per_class;
    // True for the 4:3 sides; false for sides wide open.
    bool narrow;
};

// The camera of a random scene: the view's rows and the eye, in world space.
struct Camera {
    float fwd[3];    // The depth row.
    float right[3];  // The row to the right.
    float up[3];     // The row up.
    float eye[3];    // The eye.
};

// Puts a random view and eye into the camera block of `ram`; returns them.
Camera place_camera(Ram& ram, std::mt19937& rng) {
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    std::uniform_real_distribution<float> spot(-300.0f, 300.0f);

    // A rotation about Z then a tilt: rows of the view matrix (x right, y up, z depth lanes).
    const float yaw = unit(rng) * 3.14159f;
    const float pitch = unit(rng) * 0.6f;

    Camera cam{
        {std::cos(yaw) * std::cos(pitch), std::sin(yaw) * std::cos(pitch), std::sin(pitch)},
        {std::sin(yaw), -std::cos(yaw), 0},
        {},
        {},
    };

    cam.up[0] = cam.right[1] * cam.fwd[2] - cam.right[2] * cam.fwd[1];
    cam.up[1] = cam.right[2] * cam.fwd[0] - cam.right[0] * cam.fwd[2];
    cam.up[2] = cam.right[0] * cam.fwd[1] - cam.right[1] * cam.fwd[0];

    // The view's rows go into the camera block, one row a lane.
    for (int i = 0; i < 3; ++i) {
        ram.put<float>(kBlock + 0x00 + 0x10 * static_cast<u32>(i) + 0, cam.right[i]);
        ram.put<float>(kBlock + 0x00 + 0x10 * static_cast<u32>(i) + 4, cam.up[i]);
        ram.put<float>(kBlock + 0x00 + 0x10 * static_cast<u32>(i) + 8, cam.fwd[i]);
    }

    cam.eye[0] = spot(rng);
    cam.eye[1] = spot(rng);
    cam.eye[2] = spot(rng) * 0.1f;

    // The eye goes after the rows, at 0x140.
    for (int i = 0; i < 3; ++i) {
        ram.put<float>(kBlock + 0x140 + 4 * static_cast<u32>(i), cam.eye[i]);
    }

    return cam;
}

// Puts level 0's view context into `ram`, with the sides of `scene`, and the draw distance cap.
void put_view_context(Ram& ram, std::mt19937& rng, const Scene& scene) {
    const u32 vc = ntsc().view_context;

    // Level 0's, as the game leaves them (the sides wide open but in the 4:3 scenes).
    ram.put<float>(vc + 0xA0, 32.0f);
    ram.put<float>(vc + 0xB0, scene.narrow ? 0.63f : 1000.0f);
    ram.put<float>(vc + 0xB4, scene.narrow ? 0.48825f : 1000.0f);
    ram.put<float>(vc + 0x1D0, 4.0f);
    ram.put<float>(vc + 0x1D4, 4.0f);
    ram.put<float>(vc + 0x1E0, 1.1819053f);
    ram.put<float>(vc + 0x1E4, 1.1128291f);
    ram.put<float>(vc + 0x1E8, 2.1327794f);
    ram.put<float>(vc + 0x1F0, 745472.0f);
    ram.put<float>(vc + 0x1F4, 32.0f);
    ram.put<float>(ntsc().moby_end + 0x4C4, (rng() % 5) ? 500.0f : 120.0f);
}

// A class's billboard and fade, as its instances take them.
struct ClassLook {
    bool billboard;  // True when the class has a billboard.
    int fade;        // The billboard's fade distance.
};

// Places instance `index` in front of the eye of `cam`, mostly inside the view, with the
// billboard and fade of `look`.
void place_instance(Ram& ram, std::mt19937& rng, const Camera& cam, u32 index, ClassLook look) {
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    const u32 inst = kInstances + 0x20 * index;
    const float depth = std::uniform_real_distribution<float>(-20.0f, 520.0f)(rng);
    const float across = unit(rng) * depth * 0.9f;
    const float high = unit(rng) * depth * 0.6f;

    // The centre, in world space.
    for (int i = 0; i < 3; ++i) {
        ram.put<float>(
            inst + 4 * static_cast<u32>(i),
            cam.eye[i] + cam.fwd[i] * depth + cam.right[i] * across + cam.up[i] * high
        );
    }

    ram.put<float>(inst + 12, std::fabs(unit(rng)) * 4.0f);
    float d = rng() % 3 == 0 ? 32.0f : std::uniform_real_distribution<float>(16.0f, 512.0f)(rng);

    // A billboard's draw distance reaches past its fade, so both parts can show.
    if (look.billboard) {
        d = std::max(d, static_cast<float>(look.fade) + 24.0f);
    }

    ram.put<float>(inst + 16, d);
    ram.put<std::uint8_t>(inst + 0x17, look.billboard ? static_cast<std::uint8_t>(look.fade) : 0);
    ram.put<std::uint16_t>(inst + 0x18, static_cast<std::uint16_t>(index));
}

// Fills `ram` with a camera, a view block and classes of instances around the eye.
void build(Ram& ram, std::mt19937& rng, const Scene& scene) {
    std::fill(ram.bytes.begin(), ram.bytes.end(), 0);
    const Camera cam = place_camera(ram, rng);

    put_view_context(ram, rng, scene);
    ram.put<s32>(ntsc().moby_end + 0x4AC, scene.classes);
    ram.put<u32>(ntsc().moby_end + 0x4BC, kMatrices);
    u32 index = 0;

    // Each class with its random flags, instance count, billboard and fade.
    for (int c = 0; c < scene.classes; ++c) {
        const u32 cls = kClassData + 0x100 * static_cast<u32>(c);

        ram.put<u32>(kClasses + 4 * static_cast<u32>(c), cls);
        ram.put<std::uint16_t>(cls + 0x14, rng() % 12 == 0 ? 1 : 0);
        const auto count =
            static_cast<std::uint16_t>(1 + rng() % static_cast<u32>(scene.per_class));
        ram.put<std::uint16_t>(cls + 0x16, count);
        ram.put<u32>(cls + 0x18, kInstances + 0x20 * index);
        const bool billboard = rng() % 2 == 0;
        const int fade = rng() % 6 == 0 ? 0 : static_cast<int>(8 + rng() % 120);

        ram.put<u32>(cls + 0x1C, billboard ? cls + 0x80 : 0);
        ram.put<float>(cls + 0x80, static_cast<float>(fade));

        // Each instance placed in front of the eye, mostly inside the view.
        for (u32 n = 0; n < count; ++n, ++index) {
            place_instance(ram, rng, cam, index, {billboard, fade});
        }
    }

    ram.put<s32>(ntsc().moby_end + 0x4B0, static_cast<s32>(index));
}

// The counts of each kind of outcome the replay was compared on.
struct Outcomes {
    int compared;    // Instances compared.
    int fading;      // Meshes partly faded.
    int billboards;  // Instances with a sprite.
    int crossing;    // Instances with both a sprite and a mesh.
    int dropped;     // Instances with neither.
};

// Builds one random scene of round `round` and checks the replay against the translation on it,
// adding to `counts`.
void compare_round(std::mt19937& rng, int round, Outcomes& counts) {
    const Scene scene = round % 4 == 3
                            ? Scene{4, 60, true}
                            : Scene{1 + static_cast<int>(rng() % 6), round % 2 ? 900 : 120, false};
    Ram ram;

    build(ram, rng, scene);
    const auto expect = asmc_shrub_proc(ram);

    const auto got =
        game::rac1::shrub_proc(ram.bytes, ntsc(), game::rac1::shrub_class_table(true, -1));
    CHECK(expect.size() == got.size());

    // Each instance the oracle decides on.
    for (std::size_t i = 0; i < std::min(expect.size(), got.size()); ++i) {
        // An instance outside the sides is the port's to draw; the game's choice is not its.
        if (expect[i].off_sides) {
            continue;
        }

        CHECK(expect[i].mesh == got[i].mesh);
        CHECK(expect[i].billboard == got[i].billboard);
        ++counts.compared;
        counts.fading += expect[i].mesh > 0 && expect[i].mesh < 0x80;
        counts.billboards += expect[i].billboard != 0;
        counts.crossing += expect[i].billboard != 0 && expect[i].mesh != 0;
        counts.dropped += expect[i].mesh == 0 && expect[i].billboard == 0;
    }
}

// The replay agrees with the translation on random scenes: wide sides with lists that overflow,
// The asserted counts show each kind of outcome came up often enough to be compared.
// and the 4:3 sides, where the port also draws what the game leaves out at the sides.
void test_matches_the_asm() {
    std::mt19937 rng(465);
    Outcomes counts{0, 0, 0, 0, 0};

    // 400 random scenes: each fourth with the 4:3 sides, the rest with small or large classes.
    for (int round = 0; round < 400; ++round) {
        compare_round(rng, round, counts);
    }

    CHECK(
        counts.compared > 100000 && counts.fading > 1000 && counts.billboards > 1000
        && counts.crossing > 100 && counts.dropped > 1000
    );
}

// The sprite turns about Z towards the eye: width across the direction to it, height up, from its
// origin plus the bottom offset.
void test_billboard_corners() {
    Ram ram;
    std::mt19937 rng(1);

    build(ram, rng, {1, 1, false});
    const u32 cls = kClassData;
    const u32 inst = kInstances;
    const u32 block = kMatrices;

    // The eye at the origin, looking along +x.
    for (int i = 0; i < 3; ++i) {
        ram.put<float>(kBlock + 0x140 + 4 * static_cast<u32>(i), 0.0f);
        ram.put<float>(kBlock + 0x00 + 0x10 * static_cast<u32>(i) + 8, i == 0 ? 1.0f : 0.0f);
    }

    ram.put<float>(kBlock + 0x00 + 4, 0.0f);
    ram.put<float>(cls + 0x80, 8.0f);
    ram.put<u32>(cls + 0x1C, cls + 0x80);
    ram.put<float>(cls + 0x84, 2048.0f);  // width
    ram.put<float>(cls + 0x88, 4096.0f);  // height
    ram.put<float>(cls + 0x8C, 512.0f);   // bottom offset
    const float sphere[4] = {100.0f, 0.0f, 0.0f, 1.0f};

    std::memcpy(ram.bytes.data() + inst, sphere, sizeof(sphere));
    ram.put<float>(inst + 16, 200.0f);
    ram.put<std::uint8_t>(inst + 0x17, 8);
    ram.put<u32>(block + 0x2C, 0x10001000u);  // column lengths 1.0
    ram.put<float>(block + 0x30, 100.0f);
    ram.put<float>(block + 0x34, 0.0f);
    ram.put<float>(block + 0x38, 0.0f);
    ram.put<float>(block + 0x3C, 1.0f);  // class scale
    const auto got =
        game::rac1::shrub_proc(ram.bytes, ntsc(), game::rac1::shrub_class_table(true, -1));

    CHECK(got.size() == 1);

    // The corners are only read when there is the one instance.
    if (got.size() == 1) {
        CHECK(got[0].billboard == 0x80 && got[0].mesh == 0);
        const auto corner = [&](float y, float z) {
            return renderer::transform_point(got[0].billboard_matrix, {0.0f, y, z});
        };
        const auto left_top = corner(-0.5f, 1.0f);

        CHECK(std::fabs(left_top[0] - 100.0f) < 1e-4f);
        CHECK(std::fabs(left_top[1] - 1.0f) < 1e-4f);  // -0.5 * 2 * (d.y, -d.x) = (0, 1)
        CHECK(std::fabs(left_top[2] - 4.5f) < 1e-4f);  // 4 high, 0.5 up
    }
}

// A class with sway mode 2 leans by the wind of its block, the frame counter and the eye; a class
// whose mode does not sway gives no lean at all.
void test_sway_reads_the_frame_counter() {
    Ram ram;
    std::mt19937 rng(2);
    constexpr u32 kTick = 1234;              // a made-up frame count
    constexpr std::uint16_t kSwayMode2 = 4;  // mode bit 2 alone: sway mode 2
    const std::array<float, 3> origin = {10.0f, 5.0f, 2.0f};

    build(ram, rng, {1, 1, false});
    ram.put<std::uint16_t>(kInstances + 0x18, 0);
    const host::SwayAddresses words = game::rac1::sway_addresses(true, -1, ntsc());

    ram.put<u32>(words.frames, kTick);

    // The eye at the origin, the shrub's block at `origin`.
    for (int i = 0; i < 3; ++i) {
        ram.put<float>(kBlock + 0x140 + 4 * static_cast<u32>(i), 0.0f);
        ram.put<float>(kMatrices + 0x30 + 4 * static_cast<u32>(i), origin[static_cast<u32>(i)]);
    }

    ram.put<std::uint16_t>(kClassData + 0x14, 0);
    CHECK(host::scenery_sway(ram.bytes, words, game::rac1::kTieSway)[1].empty());

    ram.put<std::uint16_t>(kClassData + 0x14, kSwayMode2);
    const auto got = host::scenery_sway(ram.bytes, words, game::rac1::kTieSway)[1];
    const auto want = assets::rac1::wind_sway(2, kMatrices, kTick, origin);

    CHECK(got.size() == 1 && want.has_value());

    // The lean is only read when there is the one instance and the wind reaches it.
    if (got.size() == 1 && want) {
        CHECK(got[0] == *want);
        CHECK(got[0][0] != 0.0f);
    }
}

// A tie class with sway mode 1 leans its tie by the wind, with TieProc's phase from bits 9 to 17
// of the tie's block address; the lean lands at the tie's place in the block array.
void test_tie_sway_finds_the_tie() {
    Ram ram;
    constexpr u32 kTick = 77;                    // a made-up frame count
    constexpr u32 kTieClass = 0x1300000;         // the tie class record
    constexpr u32 kTieRecords = 0x1310000;       // its instance records
    constexpr u32 kTieBlocks = 0x1400000;        // the tie block array
    constexpr u32 kBlockSize = 0x1C0;            // one tie's block
    constexpr u32 kGlobals = 0x15FF20 + 0x102C;  // NTSC-U boot: moby_end + the class count's place
    constexpr std::uint16_t kSwayMode1 = 2;      // mode bit 1 alone: sway mode 1
    const u32 block = kTieBlocks + 2 * kBlockSize;
    const std::array<float, 3> origin = {-3.0f, 4.0f, 1.0f};
    const host::SwayAddresses words = game::rac1::sway_addresses(true, -1, ntsc());

    ram.put<u32>(words.frames, kTick);
    ram.put<s32>(kGlobals, 1);
    ram.put<u32>(kGlobals + 0xC, kTieBlocks);
    ram.put<s32>(kGlobals + 0x10, 3);
    ram.put<u32>(words.tie_classes, kTieClass);
    ram.put<std::uint16_t>(kTieClass + 0x24, kSwayMode1);
    ram.put<std::uint16_t>(kTieClass + 0x26, 1);
    ram.put<u32>(kTieClass + 0x28, kTieRecords);
    ram.put<u32>(kTieRecords + 0x10, block);

    // The eye at the origin, the tie's origin at `origin`.
    for (u32 i = 0; i < 3; ++i) {
        ram.put<float>(kBlock + 0x140 + 4 * i, 0.0f);
        ram.put<float>(block + 0x30 + 4 * i, origin[i]);
    }

    const auto got = host::scenery_sway(ram.bytes, words, game::rac1::kTieSway)[0];
    const auto want = assets::rac1::wind_sway(1, (block >> 9) & 0x1FF, kTick, origin);

    CHECK(got.size() == 3 && want.has_value());

    // The lean is only read when every tie has a place and the wind reaches the tie.
    if (got.size() == 3 && want) {
        CHECK(got[2] == *want);
        constexpr std::array<float, 2> kStill{};

        CHECK(got[0] == kStill && got[1] == kStill);
    }
}

// The later games' ties: a record has its block's number, and every tie leans together. Up Your
// Arsenal's classes have the number of their first record.
void test_later_tie_sway() {
    constexpr u32 kTick = 300;            // a made-up frame count
    constexpr u32 kTable = 0x1300000;     // the class pointers
    constexpr u32 kTieClass = 0x1300100;  // the tie class
    constexpr u32 kRecords = 0x1310000;   // the level's instance records
    constexpr u32 kBlocks = 0x1400000;    // the level's matrix blocks
    constexpr u32 kWords = 0x1500000;     // the globals
    const host::SwayAddresses words{
        .tie_classes = kTable, .tie_globals = kWords, .frames = kWords + 0x20, .eye = kWords + 0x30
    };
    const std::array<float, 3> origin = {6.0f, -8.0f, 3.0f};

    // Each game's class layout.
    for (const auto& layout : {host::kRac2TieSway, host::kRac3TieSway}) {
        Ram ram;

        ram.put<u32>(words.frames, kTick);
        ram.put<s32>(kWords, 1);
        ram.put<u32>(kWords + 4, kRecords);
        ram.put<u32>(kWords + 0xC, kBlocks);
        ram.put<s32>(kWords + 0x10, 4);
        ram.put<u32>(kTable, kTieClass);
        ram.put<std::uint16_t>(kTieClass + 0x3C, 4);
        ram.put<std::uint16_t>(kTieClass + 0x3E, 1);
        // The class's one instance is the level's record 2, whose block is the last.
        ram.put<u32>(kTieClass + 0x20, layout.records_by_number ? 2 : kRecords + 0x40);
        ram.put<std::uint16_t>(kRecords + 0x40 + 0x12, 3);

        // The tie's origin at `origin`, the eye at the origin.
        for (u32 i = 0; i < 3; ++i) {
            ram.put<float>(kBlocks + 3 * 0x40 + 0x30 + 4 * i, origin[i]);
        }

        const auto got = host::scenery_sway(ram.bytes, words, layout);
        const auto want = assets::rac1::wind_sway(2, 0, kTick, origin);

        CHECK(got[1].empty() && got[0].size() == 4 && want.has_value());

        // The lean is only read when every tie has a place and the wind reaches the tie.
        if (got[0].size() == 4 && want) {
            CHECK(got[0][3] == *want && got[0][2] == (std::array<float, 2>{}));
        }
    }
}
}  // namespace

// Checks the replay against the translation, then the billboard's corners, then the wind.
int main() {
    test_matches_the_asm();
    test_billboard_corners();
    test_sway_reads_the_frame_counter();
    test_tie_sway_finds_the_tie();
    test_later_tie_sway();
    return openrac::test::result();
}
