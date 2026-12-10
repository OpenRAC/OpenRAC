// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The blend snapshot of Ratchet & Clank's mobys (openrac_game_moby_snapshot, game_host.h): a
// moby's current pose re-encoded as a keyframe in a blend slot, as the hand-written VU0 routine
// the game calls on a sequence change leaves it (assets/geometry/moby_animation.h,
// encode_snapshot). The moby's key A then points at it while it blends to its next sequence; the
// renderer's pose evaluator, like the game's, reads it there.

#include <cstring>
#include <optional>

#include "assets/geometry/moby_animation.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"

namespace rac1 = openrac::assets::rac1;

namespace {

constexpr std::uint32_t kMaxJoints = 0x70;  // the scratchpad's records

// Returns the `T` at game address `address`, read byte by byte so any alignment works.
template <typename T>
T at(gaddr address) {
    T value{};

    std::memcpy(&value, G(openrac_guest_ram_address(address)), sizeof(T));
    return value;
}

// Returns the keyframe at game address `address`, or nothing when it is out of RAM or does not
// parse as one with a joint count the scratchpad can hold.
std::optional<rac1::MobyFrame> key_at(gaddr address) {
    address = openrac_guest_ram_address(address);

    // A null key, or one whose 16-byte header runs past RAM, is no key.
    if (address == 0 || address + 0x10 > openrac_guest_ram_size) {
        return std::nullopt;
    }

    // A record the parser cannot read is no key; the moby keeps the game's own snapshot.
    try {
        const openrac::assets::ByteView ram(
            static_cast<const std::uint8_t*>(G(0)), openrac_guest_ram_size
        );
        rac1::MobyFrame f = rac1::parse_frame(ram, address);

        // Each joint's rotation takes 8 bytes; a key with none, or too many to fit, is not used.
        if (f.header.quat_bytes == 0 || f.header.quat_bytes > 8 * kMaxJoints) {
            return std::nullopt;
        }

        return f;
    } catch (const openrac::assets::AssetError&) {
        return std::nullopt;
    }
}

}  // namespace

extern "C" int openrac_game_moby_snapshot(gaddr moby, gaddr dst) {
    // The moby's class pointer is at +0x24, as moby_animation.h reads it (assumed).
    const auto cls = at<std::uint32_t>(moby + 0x24);

    // A moby with no class has no joints to pose.
    if (cls == 0) {
        return 0;
    }

    // The class's joint count is at +0x08 and its joint table at +0x18 (assumed).
    const std::size_t joints = at<std::uint8_t>(cls + 0x08);
    const auto common_trans = at<std::uint32_t>(cls + 0x18);

    // A class with no joints, more than the scratchpad holds, or no table cannot be snapshot.
    if (joints == 0 || joints > kMaxJoints || common_trans == 0) {
        return 0;
    }

    rac1::MobyAnimClass anim;

    anim.joint_count = joints;
    anim.rest.resize(joints);
    anim.parent_word.resize(joints);

    // Each joint's 16-byte record: its rest position (three floats), then its parent word.
    for (std::size_t j = 0; j < joints; ++j) {
        const gaddr rec = common_trans + static_cast<gaddr>(0x10 * j);

        anim.rest[j] = {at<float>(rec), at<float>(rec + 4), at<float>(rec + 8)};
        anim.parent_word[j] = at<std::uint32_t>(rec + 0xC);
    }

    // The moby's keys, seqs, blend time and key pointers, as moby_animation.h reads them (assumed).
    const auto frame_a = at<std::uint8_t>(moby + 0x50);
    const auto frame_b = at<std::uint8_t>(moby + 0x51);
    const auto seq_a = at<std::uint8_t>(moby + 0x52);
    const auto seq_b = at<std::uint8_t>(moby + 0x53);
    const float t = at<float>(moby + 0x54);
    std::optional<rac1::MobyFrame> a = key_at(at<std::uint32_t>(moby + 0x68));
    std::optional<rac1::MobyFrame> b = key_at(at<std::uint32_t>(moby + 0x6C));
    // Key B follows key A in the same seq: the plain step of a playing seq, not a blend.
    const bool plain = seq_a == seq_b && frame_b == frame_a + 1;

    const std::vector<std::uint8_t> frame =
        // A missing key is passed as none; with no key B, the blend time is 0.
        rac1::encode_snapshot(anim, a ? &*a : nullptr, b ? &*b : nullptr, b ? t : 0.0f, plain);

    // A snapshot that failed, or one past 0x800 bytes, is not written.
    if (frame.empty() || frame.size() > 0x800) {
        return 0;
    }

    std::memcpy(G(openrac_guest_ram_address(dst)), frame.data(), frame.size());

    return 1;
}
