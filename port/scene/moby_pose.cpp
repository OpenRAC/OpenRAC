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

// set_extra_joint_modifiers: the moby and its modifiers.
std::mutex g_extra_lock;
// Each moby's own joint modifiers of the port's (set_extra_joint_modifiers), by its address.
std::unordered_map<std::uint32_t, std::vector<rac1::JointModifier>> g_extra_mods;

// Returns `address` as an offset into game RAM of `size` bytes: the uncached and accelerated
// mirrors fold onto the cached one, and anything else is masked to RAM's 32 MB.
std::uint32_t ram_address(std::uint32_t address, std::size_t size) {
    constexpr std::uint32_t uncached = 0x20000000u;
    constexpr std::uint32_t uncached_accel = 0x30000000u;

    // An address already inside RAM is its own offset.
    if (address < size) {
        return address;
    }

    // The uncached mirror at 0x20000000 holds the same bytes.
    if (address >= uncached && address - uncached < size) {
        return address - uncached;
    }

    // The uncached accelerated mirror at 0x30000000 holds the same bytes.
    if (address >= uncached_accel && address - uncached_accel < size) {
        return address - uncached_accel;
    }

    return address & 0x01FFFFFFu;
}

// The port's own game memory (set_port_memory): where it starts and its bytes.
std::uint32_t g_port_base = 0;
std::span<const std::uint8_t> g_port;

// The class region past RAM (set_moby_class_region): imported moby classes, read as RAM.
std::span<const std::uint8_t> g_region;
std::uint32_t g_region_at = 0;

// Where the `bytes` bytes at game address `address` are: the memory that holds them (game RAM or
// the port's own) and their offset in it; none when they are in neither. A moby's joint
// modifiers and pose layers live in its pvars, and a mod's copy of an enemy whose pvars are larger
// than a pool slot's keeps them in the port's memory (port/game/rac2/host/enemy_copies.c): read
// as RAM, its modifiers were the executable's code, and its joints went to infinity.
std::optional<std::pair<std::span<const std::uint8_t>, std::uint32_t>> locate(
    std::span<const std::uint8_t> ram, std::uint32_t address, std::size_t bytes
) {
    // An address in the class region reads from it; a read that runs past its end is refused.
    if (!g_region.empty() && address >= g_region_at && address - g_region_at < g_region.size()) {
        const std::uint32_t offset = address - g_region_at;

        // The read runs past the region's end.
        if (bytes > g_region.size() - offset) {
            return std::nullopt;
        }

        return std::pair{g_region, offset};
    }

    // An address in the port's own memory reads from it; a read that runs past its end is refused.
    if (!g_port.empty() && address >= g_port_base && address - g_port_base < g_port.size()) {
        const std::uint32_t offset = address - g_port_base;

        // The read runs past the port memory's end.
        if (bytes > g_port.size() - offset) {
            return std::nullopt;
        }

        return std::pair{g_port, offset};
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

// The packed frame at `frame` with its track's table at `table` for `joints` joints, unpacked as
// Going Commando's func_002A1130, func_002A1378 and func_002A1490 do: the key's header, the
// quaternions, then the scale and translation records. Each value starts from the table's and
// its low two bits say how it changes: 1 adds a byte times 4, 2 adds ten bits times 4 (records:
// takes two bytes), 3 takes two bytes (records: keeps the table's). A quaternion's w is the rest
// of its unit length, its sign from a bit stream.
std::vector<std::uint8_t> unpack(
    std::span<const std::uint8_t> ram, std::uint32_t table, std::uint32_t frame, std::size_t joints
) {
    const auto rd_u8 = [&](std::uint32_t a) {
        return at<std::uint8_t>(ram, a);
    };
    const auto rd_s8 = [&](std::uint32_t a) {
        return at<std::int8_t>(ram, a);
    };
    const auto rd_s16 = [&](std::uint32_t a) {
        return at<std::int16_t>(ram, a);
    };
    const std::uint32_t counts = table + static_cast<std::uint32_t>(6 * joints);
    const std::size_t scales = rd_u8(counts + 4);
    const std::size_t moves = rd_u8(counts + 5);

    // Its table or its frame cannot be read.
    if (!inside(ram, counts, 6 + 8 * (scales + moves)) || !inside(ram, frame, 4)) {
        return {};
    }

    const std::size_t records = joints + scales + moves;
    std::vector<std::uint8_t> out(0x10 + 16 * ((records + 1) / 2), 0);

    const auto put16 = [&](std::size_t o, std::int32_t v) {
        const auto h = static_cast<std::uint16_t>(v);
        std::memcpy(out.data() + o, &h, 2);
    };
    const std::uint16_t ticks = at<std::uint16_t>(ram, frame);
    const float rate = ticks == 0 ? 0.0f : 1.0f / static_cast<float>(ticks);

    std::memcpy(out.data(), &rate, 4);
    put16(4, at<std::uint16_t>(ram, frame + 2));
    put16(6, static_cast<std::int32_t>((records + 1) >> 1));
    put16(8, static_cast<std::int32_t>(8 * joints));
    put16(0xA, static_cast<std::int32_t>(scales));
    put16(0xC, static_cast<std::int32_t>(8 * (joints + scales)));
    put16(0xE, static_cast<std::int32_t>(moves));

    // The quaternions' x, y and z: three streams from the frame's +4, placed by the table's
    // first word (two-byte values, bytes, ten-bit values three to a word).
    const std::uint32_t stream = frame + 4;
    const std::uint32_t places = at<std::uint32_t>(ram, table);
    std::uint32_t wide = stream + (places & 0x3FF);
    std::uint32_t small = stream + ((places >> 10) & 0x7FF);
    std::uint32_t packed = stream;
    int shift = 22;

    // Each joint's three values.
    for (std::size_t j = 0; j < joints; ++j) {
        // x, y, z.
        for (std::uint32_t k = 0; k < 3; ++k) {
            std::int32_t v = rd_s16(table + 4 + static_cast<std::uint32_t>(6 * j) + 2 * k);
            const int mode = v & 3;

            // How it changes.
            if (mode == 1) {
                v += rd_s8(small++) * 4;
            } else if (mode == 2) {
                const auto word = at<std::uint32_t>(ram, packed) << shift;

                v += (static_cast<std::int32_t>(word) >> 22) * 4;
                shift -= 10;

                // The word's three values are used up.
                if (shift <= 0) {
                    shift = 22;
                    packed += 4;
                }
            } else if (mode == 3) {
                v = rd_s16(wide);
                wide += 2;
            }

            put16(0x10 + 8 * j + 2 * k, v);
        }
    }

    // Each w, the rest of the unit length (1.15, held to 0x7FFF), negative where its bit is set.
    std::uint32_t signs = stream + (places >> 21);
    std::uint8_t bits = 0;
    int left = 0;

    // Each joint's w.
    for (std::size_t j = 0; j < joints; ++j) {
        float rest = 1.0f;

        // Less the squares of x, y and z.
        for (std::size_t k = 0; k < 3; ++k) {
            std::int16_t c = 0;

            std::memcpy(&c, out.data() + 0x10 + 8 * j + 2 * k, 2);
            const float f = static_cast<float>(c) / 32768.0f;

            rest -= f * f;
        }

        auto w =
            std::min(static_cast<std::int32_t>(std::sqrt(std::max(rest, 0.0f)) * 32768.0f), 0x7FFF);

        // A new byte of signs.
        if (left <= 0) {
            bits = rd_u8(signs++);
            left = 8;
        }

        --left;

        // Its sign.
        if ((bits & 1) != 0) {
            w = -w;
        }

        bits = static_cast<std::uint8_t>(bits >> 1);
        put16(0x10 + 8 * j + 6, w);
    }

    // The scale records, then the translation records: their values from the bytes after the
    // signs, a control byte each.
    std::uint32_t from = signs;
    std::uint32_t rec = counts + 6;

    // Each record.
    for (std::size_t r = 0; r < scales + moves; ++r, rec += 8) {
        const std::size_t o = 0x10 + 8 * (joints + r);
        std::uint8_t control = rd_u8(from++);

        put16(o + 6, rd_s16(rec + 6));

        // Its three values.
        for (std::uint32_t k = 0; k < 3; ++k, control = static_cast<std::uint8_t>(control >> 2)) {
            std::int32_t v = rd_s16(rec + 2 * k);

            // How it changes.
            if ((control & 3) == 1) {
                v += rd_s8(from++) * 4;
            } else if ((control & 3) == 2) {
                v = static_cast<std::int16_t>((rd_s8(from + 1) << 8) | rd_u8(from));
                from += 2;
            }

            put16(o + 2 * k, v);
        }
    }

    return out;
}

// Where a moby's animation fields start (set_moby_anim_fields).
std::uint32_t g_anim_fields = 0x50;
// Whether the pose layers keep records (set_moby_layer_records).
bool g_layer_records = false;

}  // namespace

namespace {

// Returns the joint matrices of the moby at `moby`: the palette (each pose times its inverse bind
// matrix) when `bind`, else the pose matrices alone. `keys`, when given, poses it in place of its
// own keys and blend. Empty when the moby cannot be posed.
std::vector<rac1::JointMatrix> evaluate_moby(
    std::span<const std::uint8_t> ram, std::uint32_t moby, bool bind, const AnimKeys* keys
);

}  // namespace

void set_moby_anim_fields(std::uint32_t first) {
    g_anim_fields = first;
}

void set_moby_layer_records(bool records) {
    g_layer_records = records;
}

void set_moby_class_region(std::span<const std::uint8_t> bytes, std::uint32_t address) {
    g_region = bytes;
    g_region_at = address;
}

void set_port_memory(std::uint32_t base, std::span<const std::uint8_t> memory) {
    g_port_base = base;
    g_port = memory;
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

    std::vector<std::uint8_t> out(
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

    KeyGap gap;

    // The largest turn between the two keys' rotations, joint by joint.
    for (std::size_t j = 0; j < joints; ++j) {
        const auto qa = ka->quat_at(j);
        const auto qb = kb->quat_at(j);
        double dot = 0.0, na = 0.0, nb = 0.0;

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
                gap.turn = std::numeric_limits<float>::infinity();
            }

            continue;
        }

        // q and -q are one turn.
        const double cos_half = std::min(1.0, std::abs(dot) / std::sqrt(na * nb));

        gap.turn = std::max(gap.turn, static_cast<float>(2.0 * std::acos(cos_half)));
    }

    // A joint's translation in a frame: its record's, else its rest translation (common_trans),
    // as the evaluator sets it.
    const auto common_trans = at<std::uint32_t>(ram, cls + 0x18);

    // Rest translations that cannot be read give no gap.
    if (!inside(ram, common_trans, 0x10 * joints)) {
        return std::nullopt;
    }

    std::vector<std::array<float, 3>> ta(joints), tb(joints);
    std::vector<bool> moved(joints, false);

    // Start each joint at its rest translation in both frames.
    for (std::size_t j = 0; j < joints; ++j) {
        // Its x, y and z.
        for (std::size_t k = 0; k < 3; ++k) {
            ta[j][k] = tb[j][k] =
                at<float>(ram, common_trans + static_cast<std::uint32_t>(0x10 * j + 4 * k));
        }
    }

    const auto apply = [&](const rac1::MobyFrame& f, std::vector<std::array<float, 3>>& out) {
        // Each translation record of the frame moves its joint.
        for (const rac1::MobyTransRecord& r : f.trans) {
            const auto j = static_cast<std::int8_t>(r.joint);

            // A record for a joint the class does not have is ignored.
            if (j >= 0 && static_cast<std::size_t>(j) < joints) {
                // Its x, y and z.
                for (std::size_t k = 0; k < 3; ++k) {
                    out[j][k] = static_cast<float>(r.trans[k]);
                }

                moved[j] = true;
            }
        }
    };
    apply(*ka, ta);
    apply(*kb, tb);

    // The largest move of any joint a frame translates.
    for (std::size_t j = 0; j < joints; ++j) {
        // Its x, y and z, for a joint either frame moved.
        for (std::size_t k = 0; moved[j] && k < 3; ++k) {
            gap.move = std::max(gap.move, std::fabs(ta[j][k] - tb[j][k]));
        }
    }

    return gap;
}

namespace {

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
    const auto common_trans = at<std::uint32_t>(ram, cls + 0x18);

    // A class with no joints, too many, or an unreadable skeleton or rest table is not posed.
    if (joints == 0 || joints > kMaxJoints || !inside(ram, skeleton, 0x40 * joints)
        || !inside(ram, common_trans, 0x10 * joints)) {
        return {};
    }

    // The keys and the blend (moby +0x50..+0x6c, as Ratchet & Clank keeps them).
    const std::uint32_t fields = moby + g_anim_fields;
    const auto frame_a = at<std::uint8_t>(ram, fields);
    const auto frame_b = at<std::uint8_t>(ram, fields + 1);
    const auto seq_a = at<std::uint8_t>(ram, fields + 2);
    const auto seq_b = at<std::uint8_t>(ram, fields + 3);
    float t = at<float>(ram, fields + 4);

    std::optional<rac1::MobyFrame> a =
        keys && !keys->a_frame.empty()
            ? key_from(keys->a_frame, joints)
            : key_at(ram, keys ? keys->a : at<std::uint32_t>(ram, fields + 0x18), joints);
    std::optional<rac1::MobyFrame> b =
        keys && !keys->b_frame.empty()
            ? key_from(keys->b_frame, joints)
            : key_at(ram, keys ? keys->b : at<std::uint32_t>(ram, fields + 0x1C), joints);
    bool plain = keys ? keys->plain : seq_a == seq_b && frame_b == frame_a + 1;

    // Keys given by the port bring their own blend.
    if (keys) {
        t = keys->t;
    }

    // Which keys could be read decides what is blended.
    if (!a && b) {
        // Key A missing (a snapshot the port has not written): the target key alone.
        a = std::move(b);
        b.reset();
        t = 0.0f;
    } else if (a && !b) {
        // Only key A readable: it is posed alone.
        t = 0.0f;
    }

    // No readable key: the moby is drawn as stored.
    if (!a) {
        return {};
    }

    // A blend outside (0, 1] is taken as key A alone.
    if (!(t > 0.0f && t <= 1.0f)) {
        t = 0.0f;
    }

    // The class as MobyAnimEval reads it: the inverse bind matrices, the rest translations and
    // the parent words (0x70000000 + 0x40 * parent, the scratchpad record of the parent).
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

    // The joint-modifier list (moby +0x64, each node's next at +8): what spins a vendor's
    // hologram and its logo's text, turns an NPC's head. Its order is the game's, head first.
    // The walk is bounded by its steps as well: a list that loops back (a node linked twice) is
    // drawn with what it gave, never walked for ever.
    std::vector<rac1::JointModifier> mods;
    std::size_t steps = 0;

    // Walk the list from the moby's head node, at most 32 modifiers and kMaxListSteps nodes.
    for (std::uint32_t node = at<std::uint32_t>(ram, fields + 0x14);
         inside(ram, node, 0x40) && mods.size() < 32 && steps++ < kMaxListSteps;
         node = at<std::uint32_t>(ram, node + 8)) {
        const std::uint32_t record = at<std::uint32_t>(ram, node + 4);

        // A node whose record is not one of the scratchpad's 0x40-byte joint records names no
        // joint.
        if (record < 0x70000000u || ((record - 0x70000000u) & 0x3F) != 0) {
            continue;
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

        mods.push_back(m);
    }

    // The pose layers (moby +0x60, each node's next at +0x1C, PAL func_L00_00250060 links them in
    // front): Ratchet's weapon arm, its keys at +0x38 / +0x3C ready in his joint layout. Without
    // them
    // his arms kept the unarmed idle and a gun hung from his lowered hand.
    std::vector<rac1::MobyFrame> layer_keys;

    layer_keys.reserve(16);
    std::vector<rac1::PoseLayer> layers;

    steps = 0;

    // Walk the layers from the moby's head node, at most 6 layers and kMaxListSteps nodes.
    for (std::uint32_t node = at<std::uint32_t>(ram, fields + 0x10);
         inside(ram, node, 0x40) && layers.size() < 6 && steps++ < kMaxListSteps;
         node = at<std::uint32_t>(ram, node + 0x1C)) {
        const auto count = at<std::uint16_t>(ram, node + 2);
        const auto list = at<std::uint32_t>(ram, node + 0x0C);

        // A layer with no joints, too many, or an unreadable joint list is skipped.
        if (count == 0 || count > kMaxJoints || !inside(ram, list, count)) {
            continue;
        }

        rac1::PoseLayer l;
        const auto joints_at = locate(ram, list, count);

        l.joints.assign(
            joints_at->first.begin() + joints_at->second,
            joints_at->first.begin() + joints_at->second + count
        );
        l.weight = at<float>(ram, node + 0x08);

        // Going Commando's layers keep a 0x30-byte record per joint instead of keys.
        if (g_layer_records) {
            const auto buffer = at<std::uint32_t>(ram, node + 0x10);

            // A record buffer that cannot be read skips the layer.
            if (!inside(ram, buffer, 0x30u * count)) {
                continue;
            }

            l.records.resize(count);

            // Each joint's record: its quaternion, scale and translation words.
            for (std::uint32_t i = 0; i < count; ++i) {
                rac1::PoseRecord& r = l.records[i];
                const std::uint32_t record = buffer + 0x30 * i;

                // The record's four words of each.
                for (std::uint32_t k = 0; k < 4; ++k) {
                    r.quat[k] = at<std::uint32_t>(ram, record + 4 * k);
                    r.scale[k] = at<std::uint32_t>(ram, record + 0x10 + 4 * k);
                    r.trans[k] = at<std::uint32_t>(ram, record + 0x20 + 4 * k);
                }

                r.joint = l.joints[i];
            }

            layers.push_back(std::move(l));
            continue;
        }

        l.t = at<float>(ram, node + 0x24);

        // A blend outside (0, 1] is taken as key A alone.
        if (!(l.t > 0.0f && l.t <= 1.0f)) {
            l.t = 0.0f;
        }

        l.plain = at<std::uint8_t>(ram, node + 0x22) == at<std::uint8_t>(ram, node + 0x23)
                  && at<std::uint8_t>(ram, node + 0x21) == at<std::uint8_t>(ram, node + 0x20) + 1;
        auto ka = key_at(ram, at<std::uint32_t>(ram, node + 0x38), joints);

        auto kb =
            l.t != 0.0f ? key_at(ram, at<std::uint32_t>(ram, node + 0x3C), joints) : std::nullopt;

        // A layer without its keys is skipped.
        if (!ka || (l.t != 0.0f && !kb)) {
            continue;
        }

        layer_keys.push_back(std::move(*ka));
        l.a = &layer_keys.back();

        // A blended layer keeps its second key too.
        if (kb) {
            layer_keys.push_back(std::move(*kb));
            l.b = &layer_keys.back();
        }

        layers.push_back(std::move(l));
    }

    {
        const std::lock_guard<std::mutex> lock(g_extra_lock);
        const auto extra = g_extra_mods.find(moby);

        // The port's own modifiers for this moby go after the game's.
        if (extra != g_extra_mods.end()) {
            mods.insert(mods.end(), extra->second.begin(), extra->second.end());
        }
    }
    std::vector<rac1::JointMatrix> pose =
        rac1::evaluate_keys(anim, &*a, b ? &*b : nullptr, t, plain, mods, layers);

    // A joint the console would have sent to infinity or NaN (whatever its data held): the moby is
    // drawn as stored rather than as triangles across the screen.
    for (const rac1::JointMatrix& joint : pose) {
        // Its rows.
        for (const auto& row : joint) {
            // Each value of the row.
            for (const float x : row) {
                // One value that is not finite is enough to drop the pose.
                if (!std::isfinite(x)) {
                    return {};
                }
            }
        }
    }

    return pose;
}

}  // namespace

void set_extra_joint_modifiers(std::uint32_t moby, std::vector<rac1::JointModifier> mods) {
    const std::lock_guard<std::mutex> lock(g_extra_lock);

    // Moby 0 clears every moby's modifiers.
    if (moby == 0) {
        g_extra_mods.clear();
    } else if (mods.empty()) {
        // An empty list clears this moby's.
        g_extra_mods.erase(moby);
    } else {
        // A list replaces this moby's last set.
        g_extra_mods[moby] = std::move(mods);
    }
}

std::vector<rac1::JointModifier> extra_joint_modifiers(std::uint32_t moby) {
    const std::lock_guard<std::mutex> lock(g_extra_lock);
    const auto extra = g_extra_mods.find(moby);

    // No moby has address 0, and a moby with no modifiers set gets none.
    if (moby == 0 || extra == g_extra_mods.end()) {
        return {};
    }

    return extra->second;
}

}  // namespace openrac::scene
