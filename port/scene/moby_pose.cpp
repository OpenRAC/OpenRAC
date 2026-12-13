// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// moby_pose.h's pose evaluation: reading a moby's class, keys, joint modifiers and pose layers
// from game RAM (or the port's own memory and the class region), unpacking Going Commando's packed
// frames, and handing them to assets/geometry's evaluator.

#include "scene/moby_pose.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace openrac::scene {

namespace rac1 = assets::rac1;

namespace {

// More joints than the scratchpad holds (0x6f) is not a class.
constexpr std::size_t kMaxJoints = 0x70;
// The most nodes a moby's joint-modifier or pose-layer list is walked for.
constexpr std::size_t kMaxListSteps = 64;

// What the setters below give the poser: the game's layout, the memory past RAM it reads, and the
// port's own joint modifiers. The game's code sets them through the free functions of
// moby_pose.h; the extra modifiers are guarded by `extra_lock`, the rest are set while no moby is
// posed.
struct PoseSetup {
    // Guards `extra_mods`: set_extra_joint_modifiers and the poser can run on different threads.
    std::mutex extra_lock;
    // Each moby's own joint modifiers of the port's (set_extra_joint_modifiers), by its address.
    std::unordered_map<std::uint32_t, std::vector<rac1::JointModifier>> extra_mods;
    // The port's own game memory (set_port_memory): where it starts and its bytes.
    std::uint32_t port_base = 0;
    std::span<const std::uint8_t> port;
    // The class region past RAM (set_moby_class_region): imported moby classes, read as RAM.
    std::span<const std::uint8_t> region;
    std::uint32_t region_at = 0;
    // Where a moby's animation fields start (set_moby_anim_fields).
    std::uint32_t anim_fields = 0x50;
    // Whether the pose layers keep records (set_moby_layer_records).
    bool layer_records = false;
    // Where a moby keeps its live joint poses (set_moby_joint_cache); 0 for none.
    std::uint32_t joint_cache = 0;
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the free-function API
PoseSetup g_pose_setup;

// Returns `address` as an offset into game RAM of `size` bytes: the uncached and accelerated
// mirrors fold onto the cached one, and anything else is masked to RAM's 32 MB.
std::uint32_t ram_address(std::uint32_t address, std::size_t size) {
    constexpr std::uint32_t kUncached = 0x20000000u;
    constexpr std::uint32_t kUncachedAccel = 0x30000000u;

    // An address already inside RAM is its own offset.
    if (address < size) {
        return address;
    }

    // The uncached mirror at 0x20000000 holds the same bytes.
    if (address >= kUncached && address - kUncached < size) {
        return address - kUncached;
    }

    // The uncached accelerated mirror at 0x30000000 holds the same bytes.
    if (address >= kUncachedAccel && address - kUncachedAccel < size) {
        return address - kUncachedAccel;
    }

    return address & 0x01FFFFFFu;
}

// Where the `bytes` bytes at game address `address` are: the memory that holds them (game RAM or
// the port's own) and their offset in it; none when they are in neither. A moby's joint
// modifiers and pose layers live in its pvars, and a mod's copy of an enemy whose pvars are larger
// than a pool slot's keeps them in the port's memory (port/game/rac2/host/enemy_copies.c): read
// as RAM, its modifiers were the executable's code, and its joints went to infinity.
std::optional<std::pair<std::span<const std::uint8_t>, std::uint32_t>> locate(
    std::span<const std::uint8_t> ram, std::uint32_t address, std::size_t bytes
) {
    // An address in the class region reads from it; a read that runs past its end is refused.
    if (!g_pose_setup.region.empty() && address >= g_pose_setup.region_at
        && address - g_pose_setup.region_at < g_pose_setup.region.size()) {
        const std::uint32_t offset = address - g_pose_setup.region_at;

        // The read runs past the region's end.
        if (bytes > g_pose_setup.region.size() - offset) {
            return std::nullopt;
        }

        return std::pair{g_pose_setup.region, offset};
    }

    // An address in the port's own memory reads from it; a read that runs past its end is refused.
    if (!g_pose_setup.port.empty() && address >= g_pose_setup.port_base
        && address - g_pose_setup.port_base < g_pose_setup.port.size()) {
        const std::uint32_t offset = address - g_pose_setup.port_base;

        // The read runs past the port memory's end.
        if (bytes > g_pose_setup.port.size() - offset) {
            return std::nullopt;
        }

        return std::pair{g_pose_setup.port, offset};
    }

    address = ram_address(address, ram.size());

    // Anything else is RAM; a read that runs past its end is refused.
    if (address > ram.size() || bytes > ram.size() - address) {
        return std::nullopt;
    }

    return std::pair{ram, address};
}

// Returns the `T` at game address `address`, from whichever memory holds it; zero when none does.
template <typename T>
T at(std::span<const std::uint8_t> ram, std::uint32_t address) {
    T value{};

    // An address no memory holds reads as zero.
    if (const auto where = locate(ram, address, sizeof(T))) {
        std::memcpy(&value, where->first.data() + where->second, sizeof(T));
    }

    return value;
}

// Whether the bytes at `address` can be read: no null pointer, nor one that is RAM's first byte.
bool inside(std::span<const std::uint8_t> ram, std::uint32_t address, std::size_t bytes) {
    const auto where = locate(ram, address, bytes);

    return address != 0 && where && (where->first.data() != ram.data() || where->second != 0);
}

// A key where the moby points; none when there is no pointer or what is there is not a
// frame (a blend's snapshot slot the port never filled is all zero: no quaternions).
std::optional<rac1::MobyFrame> key_at(
    std::span<const std::uint8_t> ram, std::uint32_t address, std::size_t joints
) {
    // An address that cannot be read holds no key.
    if (!inside(ram, address, 0x10)) {
        return std::nullopt;
    }

    const auto where = locate(ram, address, 0x10);

    // A key no memory holds is none (inside found it, so this does not happen).
    if (!where) {
        return std::nullopt;
    }

    // A frame that fails to parse holds no key.
    try {
        rac1::MobyFrame f = rac1::parse_frame(assets::ByteView(where->first), where->second);

        // No quaternions, more than a class holds, or a class with no joints.
        if (f.header.quat_bytes == 0 || f.header.quat_bytes > 8 * kMaxJoints || joints == 0) {
            return std::nullopt;
        }

        return f;
    } catch (const assets::AssetError&) {
        return std::nullopt;
    }
}

// A key from a frame's own bytes (sequence_frame); none when they are not a frame.
std::optional<rac1::MobyFrame> key_from(
    const std::vector<std::uint8_t>& bytes, std::size_t joints
) {
    // Bytes that do not parse are none.
    try {
        rac1::MobyFrame f = rac1::parse_frame(assets::ByteView(bytes), 0);

        // No quaternions, or more than a class holds.
        if (f.header.quat_bytes == 0 || f.header.quat_bytes > 8 * kMaxJoints || joints == 0) {
            return std::nullopt;
        }

        return f;
    } catch (const assets::AssetError&) {
        return std::nullopt;
    }
}

// The records of a packed frame: one quaternion a joint, then the scale and translation records.
struct PackedShape {
    std::size_t joints = 0;  // The class's joints, one quaternion each.
    std::size_t scales = 0;  // The scale records.
    std::size_t moves = 0;   // The translation records.
};

// Writes the 16-bit `v` at `o` in `out`.
void put16(std::vector<std::uint8_t>& out, std::size_t o, std::int32_t v) {
    const auto h = static_cast<std::uint16_t>(v);

    std::memcpy(out.data() + o, &h, 2);
}

// Writes the key's header for `shape` into `out`: the rate of the frame at `frame` from its ticks,
// its sequence word, and the counts and offsets of the records.
void unpack_header(
    std::span<const std::uint8_t> ram,
    std::uint32_t frame,
    const PackedShape& shape,
    std::vector<std::uint8_t>& out
) {
    const std::size_t records = shape.joints + shape.scales + shape.moves;
    const std::uint16_t ticks = at<std::uint16_t>(ram, frame);
    const float rate = ticks == 0 ? 0.0f : 1.0f / static_cast<float>(ticks);

    std::memcpy(out.data(), &rate, 4);
    put16(out, 4, at<std::uint16_t>(ram, frame + 2));
    put16(out, 6, static_cast<std::int32_t>((records + 1) >> 1));
    put16(out, 8, static_cast<std::int32_t>(8 * shape.joints));
    put16(out, 0xA, static_cast<std::int32_t>(shape.scales));
    put16(out, 0xC, static_cast<std::int32_t>(8 * (shape.joints + shape.scales)));
    put16(out, 0xE, static_cast<std::int32_t>(shape.moves));
}

// A stream of ten-bit values, three to a 32-bit word, the first in the word's top bits.
struct TenBitStream {
    std::uint32_t word = 0;  // The address of the word being read.
    int shift = 22;          // How far the next value is shifted up to the word's top.
};

// Returns the next signed ten-bit value of `stream` and moves past it.
std::int32_t next_ten_bits(std::span<const std::uint8_t> ram, TenBitStream& stream) {
    const auto word = at<std::uint32_t>(ram, stream.word) << stream.shift;
    const std::int32_t value = static_cast<std::int32_t>(word) >> 22;

    stream.shift -= 10;

    // The word's three values are used up.
    if (stream.shift <= 0) {
        stream.shift = 22;
        stream.word += 4;
    }

    return value;
}

// Writes the quaternions' x, y and z of `joints` joints into `out`: three streams from the frame's
// `stream` (+4), placed by the table's first word (two-byte values, bytes, ten-bit values three to
// a word), each value starting from the table's at `table`.
void unpack_xyz(
    std::span<const std::uint8_t> ram,
    std::uint32_t table,
    std::uint32_t stream,
    std::size_t joints,
    std::vector<std::uint8_t>& out
) {
    const std::uint32_t places = at<std::uint32_t>(ram, table);
    std::uint32_t wide = stream + (places & 0x3FF);
    std::uint32_t small = stream + ((places >> 10) & 0x7FF);
    TenBitStream ten_bits{stream};

    // Each joint's three values.
    for (std::size_t j = 0; j < joints; ++j) {
        // x, y, z.
        for (std::uint32_t k = 0; k < 3; ++k) {
            std::int32_t v =
                at<std::int16_t>(ram, table + 4 + static_cast<std::uint32_t>(6 * j) + 2 * k);
            const int mode = v & 3;

            // How it changes.
            if (mode == 1) {
                v += at<std::int8_t>(ram, small++) * 4;
            } else if (mode == 2) {
                v += next_ten_bits(ram, ten_bits) * 4;
            } else if (mode == 3) {
                v = at<std::int16_t>(ram, wide);
                wide += 2;
            }

            put16(out, 0x10 + (8 * j) + (2 * std::size_t{k}), v);
        }
    }
}

// Writes each of `joints` joints' w into `out`: the rest of the unit length (1.15, held to
// 0x7FFF), negative where its bit in the stream at `signs` is set. Returns the address past the
// sign bytes read.
std::uint32_t unpack_w(
    std::span<const std::uint8_t> ram,
    std::uint32_t signs,
    std::size_t joints,
    std::vector<std::uint8_t>& out
) {
    std::uint8_t bits = 0;
    int left = 0;

    // Each joint's w.
    for (std::size_t j = 0; j < joints; ++j) {
        float rest = 1.0f;

        // Less the squares of x, y and z.
        for (std::size_t k = 0; k < 3; ++k) {
            std::int16_t c = 0;

            std::memcpy(&c, out.data() + 0x10 + (8 * j) + (2 * k), 2);
            const float f = static_cast<float>(c) / 32768.0f;

            rest -= f * f;
        }

        auto w =
            std::min(static_cast<std::int32_t>(std::sqrt(std::max(rest, 0.0f)) * 32768.0f), 0x7FFF);

        // A new byte of signs.
        if (left <= 0) {
            bits = at<std::uint8_t>(ram, signs++);
            left = 8;
        }

        --left;

        // Its sign.
        if ((bits & 1) != 0) {
            w = -w;
        }

        bits = static_cast<std::uint8_t>(bits >> 1);
        put16(out, 0x10 + (8 * j) + 6, w);
    }

    return signs;
}

// Writes the scale records, then the translation records, of `shape` into `out`: each starts
// from its table record from `rec` on, its values from the bytes at `from`, a control byte each.
void unpack_records(
    std::span<const std::uint8_t> ram,
    std::uint32_t rec,
    std::uint32_t from,
    const PackedShape& shape,
    std::vector<std::uint8_t>& out
) {
    // Each record.
    for (std::size_t r = 0; r < shape.scales + shape.moves; ++r, rec += 8) {
        const std::size_t o = 0x10 + (8 * (shape.joints + r));
        std::uint8_t control = at<std::uint8_t>(ram, from++);

        put16(out, o + 6, at<std::int16_t>(ram, rec + 6));

        // Its three values.
        for (std::uint32_t k = 0; k < 3; ++k, control = static_cast<std::uint8_t>(control >> 2)) {
            std::int32_t v = at<std::int16_t>(ram, rec + 2 * k);

            // How it changes.
            if ((control & 3) == 1) {
                v += at<std::int8_t>(ram, from++) * 4;
            } else if ((control & 3) == 2) {
                v = static_cast<std::int16_t>(
                    (at<std::int8_t>(ram, from + 1) << 8) | at<std::uint8_t>(ram, from)
                );
                from += 2;
            }

            put16(out, o + (2 * std::size_t{k}), v);
        }
    }
}

// The packed frame at `frame` with its track's table at `table` for `joints` joints, unpacked as
// Going Commando's func_002A1130, func_002A1378 and func_002A1490 do: the key's header, the
// quaternions, then the scale and translation records. Each value starts from the table's and
// its low two bits say how it changes: 1 adds a byte times 4, 2 adds ten bits times 4 (records:
// takes two bytes), 3 takes two bytes (records: keeps the table's). A quaternion's w is the rest
// of its unit length, its sign from a bit stream.
std::vector<std::uint8_t> unpack(
    std::span<const std::uint8_t> ram, std::uint32_t table, std::uint32_t frame, std::size_t joints
) {
    const std::uint32_t counts = table + static_cast<std::uint32_t>(6 * joints);

    const PackedShape shape{
        joints, at<std::uint8_t>(ram, counts + 4), at<std::uint8_t>(ram, counts + 5)
    };

    // Its table or its frame cannot be read.
    if (!inside(ram, counts, 6 + 8 * (shape.scales + shape.moves)) || !inside(ram, frame, 4)) {
        return {};
    }

    const std::size_t records = joints + shape.scales + shape.moves;
    std::vector<std::uint8_t> out(0x10 + 16 * ((records + 1) / 2), 0);

    unpack_header(ram, frame, shape, out);
    const std::uint32_t stream = frame + 4;

    unpack_xyz(ram, table, stream, joints, out);
    // The signs follow the streams; the records' values follow the signs.
    const std::uint32_t from =
        unpack_w(ram, stream + (at<std::uint32_t>(ram, table) >> 21), joints, out);

    unpack_records(ram, counts + 6, from, shape, out);

    return out;
}

// Returns the joint matrices of the moby at `moby`: the palette (each pose times its inverse bind
// matrix) when `bind`, else the pose matrices alone. `keys`, when given, poses it in place of its
// own keys and blend. Empty when the moby cannot be posed.
std::vector<rac1::JointMatrix> evaluate_moby(
    std::span<const std::uint8_t> ram, std::uint32_t moby, bool bind, const AnimKeys* keys
);

// Returns the largest turn between the rotations of keys `ka` and `kb`, joint by joint over
// `joints` joints, in radians: infinite when a joint turns in one key and not in the other.
float largest_turn(const rac1::MobyFrame& ka, const rac1::MobyFrame& kb, std::size_t joints) {
    float turn = 0.0f;

    // The largest turn between the two keys' rotations, joint by joint.
    for (std::size_t j = 0; j < joints; ++j) {
        const auto qa = ka.quat_at(j);
        const auto qb = kb.quat_at(j);
        double dot = 0.0;
        double na = 0.0;
        double nb = 0.0;

        // The dot product and both lengths of the joint's two quaternions.
        for (std::size_t k = 0; k < 4; ++k) {
            dot += double(qa[k]) * qb[k];
            na += double(qa[k]) * qa[k];
            nb += double(qb[k]) * qb[k];
        }

        // A joint with no rotation in one key, or in both, has no turn to measure.
        if (na == 0.0 || nb == 0.0) {
            // A rotation in one key and none in the other is an unbounded gap.
            if (na != nb) {
                turn = std::numeric_limits<float>::infinity();
            }

            continue;
        }

        // q and -q are one turn.
        const double cos_half = std::min(1.0, std::abs(dot) / std::sqrt(na * nb));

        turn = std::max(turn, static_cast<float>(2.0 * std::acos(cos_half)));
    }

    return turn;
}

// Sets the joints of `out` that frame `f` translates to its records' translations, marking them in
// `moved`. A record for a joint past `out` is ignored.
void apply_translations(
    const rac1::MobyFrame& f, std::vector<std::array<float, 3>>& out, std::vector<bool>& moved
) {
    // Each translation record of the frame moves its joint.
    for (const rac1::MobyTransRecord& r : f.trans) {
        const auto j = static_cast<std::int8_t>(r.joint);

        // A record for a joint the class does not have is ignored.
        if (j >= 0 && static_cast<std::size_t>(j) < out.size()) {
            // Its x, y and z.
            for (std::size_t k = 0; k < 3; ++k) {
                out[j][k] = static_cast<float>(r.trans[k]);
            }

            moved[j] = true;
        }
    }
}

// Returns the largest move along an axis of any joint key `ka` or `kb` translates, over `joints`
// joints: a joint's translation in a frame is its record's, else its rest translation at
// `common_trans`, as the evaluator sets it.
float largest_move(
    std::span<const std::uint8_t> ram,
    std::uint32_t common_trans,
    const rac1::MobyFrame& ka,
    const rac1::MobyFrame& kb,
    std::size_t joints
) {
    std::vector<std::array<float, 3>> ta(joints);
    std::vector<std::array<float, 3>> tb(joints);
    std::vector<bool> moved(joints, false);

    // Start each joint at its rest translation in both frames.
    for (std::size_t j = 0; j < joints; ++j) {
        // Its x, y and z.
        for (std::size_t k = 0; k < 3; ++k) {
            ta[j][k] = tb[j][k] =
                at<float>(ram, common_trans + static_cast<std::uint32_t>(0x10 * j + 4 * k));
        }
    }

    apply_translations(ka, ta, moved);
    apply_translations(kb, tb, moved);
    float move = 0.0f;

    // The largest move of any joint a frame translates.
    for (std::size_t j = 0; j < joints; ++j) {
        // Its x, y and z, for a joint either frame moved.
        for (std::size_t k = 0; moved[j] && k < 3; ++k) {
            move = std::max(move, std::fabs(ta[j][k] - tb[j][k]));
        }
    }

    return move;
}

}  // namespace

void set_moby_anim_fields(std::uint32_t first) {
    g_pose_setup.anim_fields = first;
}

void set_moby_layer_records(bool records) {
    g_pose_setup.layer_records = records;
}

void set_moby_joint_cache(std::uint32_t offset) {
    g_pose_setup.joint_cache = offset;
}

void set_moby_class_region(std::span<const std::uint8_t> bytes, std::uint32_t address) {
    g_pose_setup.region = bytes;
    g_pose_setup.region_at = address;
}

void set_port_memory(std::uint32_t base, std::span<const std::uint8_t> memory) {
    g_pose_setup.port_base = base;
    g_pose_setup.port = memory;
}

std::vector<rac1::JointMatrix> moby_palette(std::span<const std::uint8_t> ram, std::uint32_t moby) {
    return evaluate_moby(ram, moby, true, nullptr);
}

std::vector<rac1::JointMatrix> moby_palette(
    std::span<const std::uint8_t> ram, std::uint32_t moby, const AnimKeys& keys
) {
    return evaluate_moby(ram, moby, true, &keys);
}

std::vector<rac1::JointMatrix> moby_pose_matrices(
    std::span<const std::uint8_t> ram, std::uint32_t moby
) {
    return evaluate_moby(ram, moby, false, nullptr);
}

std::vector<rac1::JointMatrix> moby_pose_matrices(
    std::span<const std::uint8_t> ram, std::uint32_t moby, const AnimKeys& keys
) {
    return evaluate_moby(ram, moby, false, &keys);
}

std::vector<std::uint8_t> sequence_frame(
    std::span<const std::uint8_t> ram, std::uint32_t sequence, int index, std::size_t joints
) {
    const int count = at<std::uint8_t>(ram, sequence + 0x10);

    // Not a frame of it.
    if (!inside(ram, sequence, 0x1C) || index < 0 || index >= count || joints == 0
        || joints > kMaxJoints) {
        return {};
    }

    const std::uint32_t frames = sequence + 0x1C;

    const std::uint32_t word =
        at<std::uint32_t>(ram, frames + 4u * static_cast<std::uint32_t>(index));
    const std::uint8_t packing = at<std::uint8_t>(ram, sequence + 0x13);

    // Packed: unpacked from the table after the frame list.
    if (packing != 0xFF && (word >> 28) != 0) {
        const std::uint32_t table = frames + 4u * static_cast<std::uint32_t>(count) + 4u * packing;
        auto out = unpack(ram, table, word & 0x0FFFFFFFu, joints);

        return key_from(out, joints) ? out : std::vector<std::uint8_t>{};
    }

    const std::uint16_t qwc = at<std::uint16_t>(ram, word + 6);
    const std::size_t size = 0x10 + 16u * qwc;
    const auto where = locate(ram, word, size);

    // Plain: the frame's own bytes.
    if (!inside(ram, word, size) || !where) {
        return {};
    }

    const std::vector<std::uint8_t> out(
        where->first.begin() + where->second, where->first.begin() + where->second + size
    );

    return key_from(out, joints) ? out : std::vector<std::uint8_t>{};
}

std::optional<KeyGap> key_gap(
    std::span<const std::uint8_t> ram, std::uint32_t cls, std::uint32_t a, std::uint32_t b
) {
    // A class whose header cannot be read has no frames.
    if (!inside(ram, cls, 0x48)) {
        return std::nullopt;
    }

    const std::size_t joints = at<std::uint8_t>(ram, cls + 0x08);

    // A joint count of 0, or more than a class holds, is not a class.
    if (joints == 0 || joints > kMaxJoints) {
        return std::nullopt;
    }

    const auto ka = key_at(ram, a, joints);
    const auto kb = key_at(ram, b, joints);

    // Either address is not a frame of the class.
    if (!ka || !kb) {
        return std::nullopt;
    }

    // A joint's translation in a frame: its record's, else its rest translation (common_trans),
    // as the evaluator sets it.
    const auto common_trans = at<std::uint32_t>(ram, cls + 0x18);

    // Rest translations that cannot be read give no gap.
    if (!inside(ram, common_trans, 0x10 * joints)) {
        return std::nullopt;
    }

    KeyGap gap;

    gap.turn = largest_turn(*ka, *kb, joints);
    gap.move = largest_move(ram, common_trans, *ka, *kb, joints);

    return gap;
}

namespace {

// The keys a moby is posed from and their blend.
struct MobyKeys {
    std::optional<rac1::MobyFrame> a;  // The key posed, none when it cannot be read.
    std::optional<rac1::MobyFrame> b;  // The key blended toward, none for key A alone.
    float t = 0.0f;                    // How far toward key B, in (0, 1]; 0 for key A alone.
    bool plain = false;                // True when B is the frame after A in the same sequence.
};

// Returns the keys and the blend of the moby whose animation fields start at `fields`, for a
// class of `joints` joints: the moby's own (+0x50..+0x6c, as Ratchet & Clank keeps them), or
// `keys` when given. Key A is none when no key can be read.
MobyKeys read_moby_keys(
    std::span<const std::uint8_t> ram,
    std::uint32_t fields,
    std::size_t joints,
    const AnimKeys* keys
) {
    const auto frame_a = at<std::uint8_t>(ram, fields);
    const auto frame_b = at<std::uint8_t>(ram, fields + 1);
    const auto seq_a = at<std::uint8_t>(ram, fields + 2);
    const auto seq_b = at<std::uint8_t>(ram, fields + 3);
    MobyKeys result;

    result.t = at<float>(ram, fields + 4);

    // Keys given by the port bring their own frames, or addresses, and blend.
    if (keys) {
        result.a =
            keys->a_frame.empty() ? key_at(ram, keys->a, joints) : key_from(keys->a_frame, joints);
        result.b =
            keys->b_frame.empty() ? key_at(ram, keys->b, joints) : key_from(keys->b_frame, joints);
        result.plain = keys->plain;
        result.t = keys->t;
    } else {
        result.a = key_at(ram, at<std::uint32_t>(ram, fields + 0x18), joints);
        result.b = key_at(ram, at<std::uint32_t>(ram, fields + 0x1C), joints);
        result.plain = seq_a == seq_b && frame_b == frame_a + 1;
    }

    // Which keys could be read decides what is blended.
    if (!result.a && result.b) {
        // Key A missing (a snapshot the port has not written): the target key alone.
        result.a = std::move(result.b);
        result.b.reset();
        result.t = 0.0f;
    } else if (result.a && !result.b) {
        // Only key A readable: it is posed alone.
        result.t = 0.0f;
    }

    // A blend outside (0, 1] is taken as key A alone.
    if (!(result.t > 0.0f && result.t <= 1.0f)) {
        result.t = 0.0f;
    }

    return result;
}

// Returns the class as MobyAnimEval reads it, for `joints` joints: the inverse bind matrices at
// `skeleton` (identity for the pose matrices alone, without `bind`), the rest translations and
// the parent words at `common_trans` (0x70000000 + 0x40 * parent, the scratchpad record of the
// parent).
rac1::MobyAnimClass read_anim_class(
    std::span<const std::uint8_t> ram,
    std::size_t joints,
    std::uint32_t skeleton,
    std::uint32_t common_trans,
    bool bind
) {
    rac1::MobyAnimClass anim;

    anim.joint_count = joints;
    anim.skeleton.resize(joints);
    anim.rest.resize(joints);
    anim.parent_word.resize(joints);

    // Each joint's inverse bind matrix (identity for the pose matrices alone), rest and parent
    // word.
    for (std::size_t j = 0; j < joints; ++j) {
        // Its four rows.
        for (std::size_t r = 0; r < 4; ++r) {
            // Its four columns.
            for (std::size_t c = 0; c < 4; ++c) {
                anim.skeleton[j][r][c] =
                    bind ? at<float>(
                               ram,
                               skeleton + static_cast<std::uint32_t>(0x40 * j + 0x10 * r + 4 * c)
                           )
                         : rac1::kIdentityJoint[r][c];
            }
        }

        const auto rec = common_trans + static_cast<std::uint32_t>(0x10 * j);

        anim.rest[j] = {at<float>(ram, rec), at<float>(ram, rec + 4), at<float>(ram, rec + 8)};
        anim.parent_word[j] = at<std::uint32_t>(ram, rec + 0xC);
    }

    return anim;
}

// Returns the joint modifier of the list node at `node`; none when its record is not one of the
// scratchpad's 0x40-byte joint records, so it names no joint.
std::optional<rac1::JointModifier> read_modifier(
    std::span<const std::uint8_t> ram, std::uint32_t node
) {
    const std::uint32_t record = at<std::uint32_t>(ram, node + 4);

    // A node whose record is not one of the scratchpad's 0x40-byte joint records names no
    // joint.
    if (record < 0x70000000u || ((record - 0x70000000u) & 0x3F) != 0) {
        return std::nullopt;
    }

    rac1::JointModifier m;

    m.joint = static_cast<std::uint8_t>((record - 0x70000000u) / 0x40);
    m.mode = at<std::uint8_t>(ram, node + 3);
    m.weight = at<float>(ram, node + 0xC);

    // The modifier's quaternion.
    for (std::size_t k = 0; k < 4; ++k) {
        m.quat[k] = at<float>(ram, node + 0x10 + static_cast<std::uint32_t>(4 * k));
    }

    // Its scale and translation.
    for (std::size_t k = 0; k < 3; ++k) {
        m.scale[k] = at<float>(ram, node + 0x20 + static_cast<std::uint32_t>(4 * k));
        m.trans[k] = at<float>(ram, node + 0x30 + static_cast<std::uint32_t>(4 * k));
    }

    return m;
}

// Returns the joint-modifier list (moby +0x64, each node's next at +8) of the moby whose
// animation fields start at `fields`: what spins a vendor's hologram and its logo's text, turns
// an NPC's head. Its order is the game's, head first. The walk is bounded by its steps as well: a
// list that loops back (a node linked twice) is drawn with what it gave, never walked for ever.
std::vector<rac1::JointModifier> read_modifiers(
    std::span<const std::uint8_t> ram, std::uint32_t fields
) {
    std::vector<rac1::JointModifier> mods;
    std::size_t steps = 0;

    // Walk the list from the moby's head node, at most 32 modifiers and kMaxListSteps nodes.
    for (std::uint32_t node = at<std::uint32_t>(ram, fields + 0x14);
         inside(ram, node, 0x40) && mods.size() < 32 && steps++ < kMaxListSteps;
         node = at<std::uint32_t>(ram, node + 8)) {
        // A node that names a joint adds its modifier.
        if (const auto m = read_modifier(ram, node)) {
            mods.push_back(*m);
        }
    }

    return mods;
}

// Reads Going Commando's record layer at `node` into `layer`: a 0x30-byte record per joint
// instead of keys. False when its record buffer cannot be read.
bool read_layer_records(
    std::span<const std::uint8_t> ram, std::uint32_t node, rac1::PoseLayer& layer
) {
    const auto count = static_cast<std::uint32_t>(layer.joints.size());
    const auto buffer = at<std::uint32_t>(ram, node + 0x10);

    // A record buffer that cannot be read skips the layer.
    if (!inside(ram, buffer, std::size_t{0x30} * count)) {
        return false;
    }

    layer.records.resize(count);

    // Each joint's record: its quaternion, scale and translation words.
    for (std::uint32_t i = 0; i < count; ++i) {
        rac1::PoseRecord& r = layer.records[i];
        const std::uint32_t record = buffer + 0x30 * i;

        // The record's four words of each.
        for (std::uint32_t k = 0; k < 4; ++k) {
            r.quat[k] = at<std::uint32_t>(ram, record + 4 * k);
            r.scale[k] = at<std::uint32_t>(ram, record + 0x10 + 4 * k);
            r.trans[k] = at<std::uint32_t>(ram, record + 0x20 + 4 * k);
        }

        r.joint = layer.joints[i];
    }

    return true;
}

// Reads the keys and blend of the key layer at `node` into `layer`, for a class of `joints`
// joints, keeping the keys in `layer_keys`. False when a key it needs cannot be read.
bool read_layer_keys(
    std::span<const std::uint8_t> ram,
    std::uint32_t node,
    std::size_t joints,
    rac1::PoseLayer& layer,
    std::vector<rac1::MobyFrame>& layer_keys
) {
    layer.t = at<float>(ram, node + 0x24);

    // A blend outside (0, 1] is taken as key A alone.
    if (!(layer.t > 0.0f && layer.t <= 1.0f)) {
        layer.t = 0.0f;
    }

    layer.plain = at<std::uint8_t>(ram, node + 0x22) == at<std::uint8_t>(ram, node + 0x23)
                  && at<std::uint8_t>(ram, node + 0x21) == at<std::uint8_t>(ram, node + 0x20) + 1;
    auto ka = key_at(ram, at<std::uint32_t>(ram, node + 0x38), joints);

    auto kb =
        layer.t != 0.0f ? key_at(ram, at<std::uint32_t>(ram, node + 0x3C), joints) : std::nullopt;

    // A layer without its keys is skipped.
    if (!ka || (layer.t != 0.0f && !kb)) {
        return false;
    }

    layer_keys.push_back(std::move(*ka));
    layer.a = &layer_keys.back();

    // A blended layer keeps its second key too.
    if (kb) {
        layer_keys.push_back(std::move(*kb));
        layer.b = &layer_keys.back();
    }

    return true;
}

// Returns the pose layers (moby +0x60, each node's next at +0x1C, PAL func_L00_00250060 links
// them in front) of the moby whose animation fields start at `fields`, for a class of `joints`
// joints: Ratchet's weapon arm, its keys at +0x38 / +0x3C ready in his joint layout. Without them
// his arms kept the unarmed idle and a gun hung from his lowered hand. The layers' keys go into
// `layer_keys`, which must hold room for 12 so the layers' pointers into it stay valid.
std::vector<rac1::PoseLayer> read_pose_layers(
    std::span<const std::uint8_t> ram,
    std::uint32_t fields,
    std::size_t joints,
    std::vector<rac1::MobyFrame>& layer_keys
) {
    std::vector<rac1::PoseLayer> layers;
    std::size_t steps = 0;

    // Walk the layers from the moby's head node, at most 6 layers and kMaxListSteps nodes.
    for (std::uint32_t node = at<std::uint32_t>(ram, fields + 0x10);
         inside(ram, node, 0x40) && layers.size() < 6 && steps++ < kMaxListSteps;
         node = at<std::uint32_t>(ram, node + 0x1C)) {
        const auto count = at<std::uint16_t>(ram, node + 2);
        const auto list = at<std::uint32_t>(ram, node + 0x0C);
        const auto joints_at = locate(ram, list, count);

        // A layer with no joints, too many, or an unreadable joint list is skipped.
        if (count == 0 || count > kMaxJoints || !inside(ram, list, count) || !joints_at) {
            continue;
        }

        rac1::PoseLayer l;

        l.joints.assign(
            joints_at->first.begin() + joints_at->second,
            joints_at->first.begin() + joints_at->second + count
        );
        l.weight = at<float>(ram, node + 0x08);

        // Going Commando's layers keep a 0x30-byte record per joint instead of keys.
        const bool read = g_pose_setup.layer_records
                              ? read_layer_records(ram, node, l)
                              : read_layer_keys(ram, node, joints, l, layer_keys);

        // A layer whose records or keys cannot be read is skipped.
        if (read) {
            layers.push_back(std::move(l));
        }
    }

    return layers;
}

// Appends the port's own modifiers for the moby at `moby` (set_extra_joint_modifiers) to `mods`.
void add_extra_modifiers(std::uint32_t moby, std::vector<rac1::JointModifier>& mods) {
    const std::lock_guard<std::mutex> lock(g_pose_setup.extra_lock);
    const auto extra = g_pose_setup.extra_mods.find(moby);

    // The port's own modifiers for this moby go after the game's.
    if (extra != g_pose_setup.extra_mods.end()) {
        mods.insert(mods.end(), extra->second.begin(), extra->second.end());
    }
}

// True when every value of every joint of `pose` is finite.
bool pose_finite(const std::vector<rac1::JointMatrix>& pose) {
    // Each joint of the pose.
    for (const rac1::JointMatrix& joint : pose) {
        // Its rows.
        for (const auto& row : joint) {
            // One value that is not finite is enough to drop the pose.
            if (!std::ranges::all_of(row, [](float x) { return std::isfinite(x); })) {
                return false;
            }
        }
    }

    return true;
}

// Returns the joint matrices of the moby at `moby` from the poses its game keeps for it (the
// pointer at +joint_cache, 0x40 bytes a joint, its joint count in the byte before): the palette when
// `bind` (each pose times the class's 3x4 inverse bind matrix at +0x14), else the poses alone. Empty
// when they cannot be read.
std::vector<rac1::JointMatrix> cached_pose(
    std::span<const std::uint8_t> ram,
    std::uint32_t moby,
    std::size_t joints,
    std::uint32_t skeleton,
    bool bind
) {
    const std::uint32_t field = moby + g_pose_setup.joint_cache;
    const std::size_t moby_joints = at<std::uint8_t>(ram, field - 1);
    const auto cache = at<std::uint32_t>(ram, field);

    // A moby with no poses, more than its class has, or unreadable ones is not posed.
    if (moby_joints == 0 || moby_joints > joints || cache == 0
        || !inside(ram, cache, 0x40 * moby_joints)
        || (bind && !inside(ram, skeleton, 0x30 * moby_joints))) {
        return {};
    }

    std::vector<rac1::JointMatrix> out(joints, rac1::kIdentityJoint);

    // Each joint the moby keeps a pose for; the class's joints past them stay at identity.
    for (std::size_t j = 0; j < moby_joints; ++j) {
        rac1::JointMatrix p{};

        // The joint's pose, four rows of four floats.
        for (std::size_t r = 0; r < 4; ++r) {
            // Each of the row's four floats, 4 bytes apart.
            for (std::size_t c = 0; c < 4; ++c) {
                p[r][c] =
                    at<float>(ram, cache + static_cast<std::uint32_t>(0x40 * j + 0x10 * r + 4 * c));

                // One value that is not finite drops the whole pose: a half-written cache would
                // tear the model.
                if (!std::isfinite(p[r][c])) {
                    return {};
                }
            }
        }

        // A root with no turn at all is a pose not yet written.
        if (j == 0) {
            const float n0 = p[0][0] * p[0][0] + p[0][1] * p[0][1] + p[0][2] * p[0][2];

            // A root rotation row of length near zero is a cache the game has not filled yet.
            if (!(n0 > 1.0e-6f)) {
                return {};
            }
        }

        // Without the bind matrices the poses are the answer as they are.
        if (!bind) {
            out[j] = p;
            continue;
        }

        // The inverse bind matrix: 3 rows of 4 floats, the translation in column 3. The game's VU0
        // program multiplies the pose's rows by its columns, so s[i][r] is row r, column i.
        float s[4][3]{};

        // Each of the bind matrix's three rows, 0x10 bytes apart.
        for (std::size_t r = 0; r < 3; ++r) {
            const std::uint32_t row = skeleton + static_cast<std::uint32_t>(0x30 * j + 0x10 * r);

            // Its four columns, stored as s[column][row] for the product below.
            for (std::size_t i = 0; i < 4; ++i) {
                s[i][r] = at<float>(ram, row + static_cast<std::uint32_t>(4 * i));
            }
        }

        rac1::JointMatrix f{};

        // The 3x3 part of the palette entry: each basis row of the bind matrix taken through the
        // pose's rotation.
        for (std::size_t i = 0; i < 3; ++i) {
            // Each of the three components.
            for (std::size_t c = 0; c < 3; ++c) {
                f[i][c] = p[0][c] * s[i][0] + p[1][c] * s[i][1] + p[2][c] * s[i][2];
            }
        }

        // The translation row: the bind translation through the pose's rotation, plus the pose's
        // own translation.
        for (std::size_t c = 0; c < 3; ++c) {
            f[3][c] = p[0][c] * s[3][0] + p[1][c] * s[3][1] + p[2][c] * s[3][2] + p[3][c];
        }

        f[3][3] = 1.0f;

        // A palette entry that is not finite poses nothing.
        for (const auto& row : f) {
            // Each value of each row.
            for (const float x : row) {
                // One value that is not finite drops the palette.
                if (!std::isfinite(x)) {
                    return {};
                }
            }
        }

        out[j] = f;
    }

    return out;
}

std::vector<rac1::JointMatrix> evaluate_moby(
    std::span<const std::uint8_t> ram, std::uint32_t moby, bool bind, const AnimKeys* keys
) {
    const auto cls = at<std::uint32_t>(ram, moby + 0x24);

    // A moby whose class header cannot be read is drawn as stored.
    if (!inside(ram, cls, 0x48)) {
        return {};
    }

    const std::size_t joints = at<std::uint8_t>(ram, cls + 0x08);
    const auto skeleton = at<std::uint32_t>(ram, cls + 0x14);

    // A game that keeps each moby's poses itself (Deadlocked) is posed from them.
    if (g_pose_setup.joint_cache != 0 && keys == nullptr) {
        // A joint count of zero or more than the port poses is not a pose to read.
        if (joints == 0 || joints > kMaxJoints) {
            return {};
        }

        return cached_pose(ram, moby, joints, skeleton, bind);
    }

    const auto common_trans = at<std::uint32_t>(ram, cls + 0x18);

    // A class with no joints, too many, or an unreadable skeleton or rest table is not posed.
    if (joints == 0 || joints > kMaxJoints || !inside(ram, skeleton, 0x40 * joints)
        || !inside(ram, common_trans, 0x10 * joints)) {
        return {};
    }

    const std::uint32_t fields = moby + g_pose_setup.anim_fields;
    const MobyKeys key = read_moby_keys(ram, fields, joints, keys);

    // No readable key: the moby is drawn as stored.
    if (!key.a) {
        return {};
    }

    const rac1::MobyAnimClass anim = read_anim_class(ram, joints, skeleton, common_trans, bind);
    std::vector<rac1::JointModifier> mods = read_modifiers(ram, fields);
    std::vector<rac1::MobyFrame> layer_keys;

    layer_keys.reserve(16);
    const std::vector<rac1::PoseLayer> layers = read_pose_layers(ram, fields, joints, layer_keys);

    add_extra_modifiers(moby, mods);
    std::vector<rac1::JointMatrix> pose = rac1::evaluate_keys(
        anim, &*key.a, key.b ? &*key.b : nullptr, key.t, key.plain, mods, layers
    );

    // A joint the console would have sent to infinity or NaN (whatever its data held): the moby is
    // drawn as stored rather than as triangles across the screen.
    if (!pose_finite(pose)) {
        return {};
    }

    return pose;
}

}  // namespace

void set_extra_joint_modifiers(std::uint32_t moby, std::vector<rac1::JointModifier> mods) {
    const std::lock_guard<std::mutex> lock(g_pose_setup.extra_lock);

    // Moby 0 clears every moby's modifiers.
    if (moby == 0) {
        g_pose_setup.extra_mods.clear();
    } else if (mods.empty()) {
        // An empty list clears this moby's.
        g_pose_setup.extra_mods.erase(moby);
    } else {
        // A list replaces this moby's last set.
        g_pose_setup.extra_mods[moby] = std::move(mods);
    }
}

std::vector<rac1::JointModifier> extra_joint_modifiers(std::uint32_t moby) {
    const std::lock_guard<std::mutex> lock(g_pose_setup.extra_lock);
    const auto extra = g_pose_setup.extra_mods.find(moby);

    // No moby has address 0, and a moby with no modifiers set gets none.
    if (moby == 0 || extra == g_pose_setup.extra_mods.end()) {
        return {};
    }

    return extra->second;
}

}  // namespace openrac::scene
