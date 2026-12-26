// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The moby animation readers and evaluator (moby_animation.h). The first half reads frames and
// sequences out of a class blob and steps an AnimState along a sequence (key frames A and B and
// an interpolation point t between them). The second half evaluates a pose: it fills the joint
// records that the game keeps on the scratchpad, interpolates the keys, applies pose layers and
// joint modifiers, builds each joint's matrix after its parent's, and combines it with the bind
// matrix. The arithmetic goes through the ps2:: helpers on float bit patterns, in the same order
// as the game's, so the results match bit for bit; the modifier path uses native floats. A
// snapshot of a pose can also be encoded back into the frame format.

#include "assets/geometry/moby_animation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

namespace openrac::assets::rac1 {

namespace {

using ps2::V4;

// The float bits of 1 and -1.
constexpr u32 kOne = ps2::kOne;
constexpr u32 kNegOne = ps2::kNegOne;
// The scratchpad the common_trans parent words point into (0x70000000 +
// 0x40 * parent), and its joint records (at most 0x70 joints).
constexpr u32 kScratchpad = 0x7000'0000;
constexpr std::size_t kRecords = 0x70;
// A scale of 1 on each axis, w 0.
constexpr V4 kUnitScale = {kOne, kOne, kOne, 0};
// The identity matrix as four VU0 rows.
constexpr std::array<V4, 4> kIdentity4 = {
    V4{kOne, 0, 0, 0},
    V4{0, kOne, 0, 0},
    V4{0, 0, kOne, 0},
    V4{0, 0, 0, kOne},
};

// The joint record a parent word names, or nothing for 0 or an address that is not a record.
std::optional<std::size_t> scratchpad_record(u32 word) {
    // A record pointer must be on the scratchpad and 0x40-aligned, or it names no joint record.
    if (word < kScratchpad || (word - kScratchpad) % 0x40 != 0) {
        return std::nullopt;
    }

    const std::size_t i = (word - kScratchpad) / 0x40;

    return i < kRecords ? std::optional<std::size_t>(i) : std::nullopt;
}

// Reads and validates the frame at `at`: its header, the quaternion, scale and translation
// arrays and a copy of the payload. The header's sizes must agree with each other.
MobyFrame read_frame(ByteView b, std::size_t at) {
    MobyFrame f;

    f.header = b.read<MobyFrameHeader>(at, "moby frame header");
    const std::size_t qb = f.header.quat_bytes;
    const std::size_t to = f.header.trans_offset;
    const std::size_t tc = f.header.trans_count;

    // The quaternion block is whole 8-byte quaternions, and the translations follow it at an
    // aligned offset.
    if (qb % 8 != 0 || to < qb || (to - qb) % 8 != 0) {
        fail(
            "moby frame at {:#x}: quat bytes {:#x} and translation offset {:#x} disagree",
            at,
            qb,
            to
        );
    }

    // The gap between the two offsets is the scale records, so their count must agree with the
    // header.
    if ((to - qb) / 8 != f.header.scale_count) {
        fail("moby frame at {:#x}: scale count mismatch", at);
    }

    // The quadword count in the header must cover everything up to the end of the translations.
    if (f.header.qwc != (to + 8 * tc + 15) >> 4) {
        fail("moby frame at {:#x}: qwc mismatch", at);
    }

    const ByteView payload = b.sub(at + 0x10, std::size_t{f.header.qwc} * 16, "moby frame payload");

    f.quats = payload.read_array<std::array<s16, 4>>(0, qb / 8, "moby frame quaternions");
    f.scales = payload.read_array<MobyScaleRecord>(qb, (to - qb) / 8, "moby frame scale records");
    f.trans = payload.read_array<MobyTransRecord>(to, tc, "moby frame translation records");
    f.payload = payload.to_vector();

    return f;
}

// a * u + b * t on all four lanes.
V4 lerp4(const V4& a, const V4& b, u32 u, u32 t) {
    V4 r{};

    // Interpolate every lane.
    for (std::size_t k = 0; k < 4; ++k) {
        r[k] = ps2::add(ps2::mul(a[k], u), ps2::mul(b[k], t));
    }

    return r;
}

// a * u + b * t on x, y and z; the w lane is taken from `keep`.
V4 lerp3(const V4& a, const V4& b, u32 u, u32 t, const V4& keep) {
    V4 r = keep;

    // Interpolate the first three lanes; w keeps the value of `keep`.
    for (std::size_t k = 0; k < 3; ++k) {
        r[k] = ps2::add(ps2::mul(a[k], u), ps2::mul(b[k], t));
    }

    return r;
}

// vmulax ACC, m0, v.x; vmadday ACC, m1, v.y; vmaddz r, m2, v.z (all lanes).
V4 mat3(const V4& m0, const V4& m1, const V4& m2, const V4& v) {
    V4 r{};

    // The same multiply-add is done on each of the four lanes.
    for (std::size_t k = 0; k < 4; ++k) {
        r[k] =
            ps2::add(ps2::add(ps2::mul(m0[k], v[0]), ps2::mul(m1[k], v[1])), ps2::mul(m2[k], v[2]));
    }

    return r;
}

// ... then vmaddw r, m3, vf0.w.
V4 mat4_point(const std::array<V4, 4>& m, const V4& v) {
    V4 r{};

    // The same multiply-add is done on each of the four lanes.
    for (std::size_t k = 0; k < 4; ++k) {
        r[k] = ps2::add(
            ps2::add(
                ps2::add(ps2::mul(m[0][k], v[0]), ps2::mul(m[1][k], v[1])), ps2::mul(m[2][k], v[2])
            ),
            ps2::mul(m[3][k], kOne)
        );
    }

    return r;
}

// A stored quaternion as float bit patterns.
V4 quat_bits(const std::array<s16, 4>& q) {
    // s16 / 32768: exact.
    return {
        ps2::bits(static_cast<f32>(q[0]) / 32768.0f),
        ps2::bits(static_cast<f32>(q[1]) / 32768.0f),
        ps2::bits(static_cast<f32>(q[2]) / 32768.0f),
        ps2::bits(static_cast<f32>(q[3]) / 32768.0f),
    };
}

// A float triple as a vector with the given bit pattern in the fourth lane.
V4 with_w(const std::array<f32, 3>& v, u32 w) {
    return {ps2::bits(v[0]), ps2::bits(v[1]), ps2::bits(v[2]), w};
}

// The scale of a record as floats.
std::array<f32, 3> scale_value(const MobyScaleRecord& r) {
    // u16 / 4096: exact.
    return {r.scale[0] / 4096.0f, r.scale[1] / 4096.0f, r.scale[2] / 4096.0f};
}

// The translation of a record as floats.
std::array<f32, 3> trans_value(const MobyTransRecord& r) {
    return {
        static_cast<f32>(r.trans[0]), static_cast<f32>(r.trans[1]), static_cast<f32>(r.trans[2])
    };
}

// The rate of `frame` of `seq` as float bits: the sequence-wide override when there is one, else
// the key frame's own. Nothing for a frame number outside the sequence.
std::optional<u32> key_rate(const MobySequence& seq, s32 frame) {
    const u32 rate_override = ps2::bits(seq.header.rate_override);

    // A sequence-wide rate override beats the rate of each key frame.
    if (rate_override != 0) {
        return rate_override;
    }

    // A frame number outside the sequence has no rate.
    if (frame < 0 || static_cast<std::size_t>(frame) >= seq.frames.size()) {
        return std::nullopt;
    }

    return ps2::bits(seq.frames[static_cast<std::size_t>(frame)].header.rate);
}

// The interpolation point and rate (float bits) a frame step carries, and the flags it raises.
struct FrameStep {
    u32 t = 0;     // the interpolation point
    u32 r = 0;     // the rate of the current key
    u8 flags = 0;  // bit 0 stepped, bit 1 wrapped
};

// Steps `s` forward one frame of `seq` at a time while t > 1.0 (no snap inside the loop). False
// when a new key has no rate; `s` keeps the frames stepped before that.
bool step_forward(AnimState& s, const MobySequence& seq, FrameStep& step) {
    const s32 fc = seq.header.frame_count;

    // Forward, while t > 1.0 (no snap inside the loop).
    // Step forward one frame at a time until the interpolation point is back inside 0..1.
    while (true) {
        step.t = ps2::sub(step.t, kOne);
        const u8 new_a = s.frame_b;
        s32 new_b = s.frame_b + 1;

        // After a transition, key A now belongs to the new sequence.
        if (s.seq_a != s.seq_b) {
            s.trigger_count = seq.header.trigger_count;
            s.seq_a = s.seq_b;
        }

        step.t = ps2::div(step.t, step.r);
        step.flags |= 1;

        // Past the last frame the sequence wraps to its first, and the wrap flag is raised.
        if (fc - new_b <= 0) {
            new_b = 0;
            step.flags |= 2;
        }

        // The new key A's own rate (the old B frame), unless overridden.
        const auto next = key_rate(seq, new_a);

        // Without a rate for the new key the step cannot continue.
        if (!next) {
            return false;
        }

        step.r = *next;
        step.t = ps2::mul(step.t, step.r);
        s.frame_a = new_a;
        s.frame_b = static_cast<u8>(new_b);
        s.rate = ps2::to_float(step.r);
        s.t = ps2::to_float(step.t);

        // Stop once the point is no longer past 1.0.
        if (static_cast<s32>(step.t) <= static_cast<s32>(kOne)) {
            return true;
        }
    }
}

// Steps `s` backward one frame of `seq` at a time while t < 0 (the sign bit: -0.0 counts). False
// when a new key has no rate; `s` keeps the frames stepped before that.
bool step_backward(AnimState& s, const MobySequence& seq, FrameStep& step) {
    const s32 fc = seq.header.frame_count;

    // Backward, while t < 0 (the sign bit: -0.0 counts).
    // Step back one frame at a time until the point is no longer negative.
    while (true) {
        step.t = ps2::div(step.t, step.r);
        const u8 new_b = s.frame_a;
        s32 new_a = s.frame_a - 1;

        step.flags |= 1;

        // Before the first frame the sequence wraps to its last, and the wrap flag is raised.
        if (new_a < 0) {
            new_a = fc - 1;
            step.flags |= 2;
        }

        const auto next = key_rate(seq, new_a);

        // Without a rate for the new key the step cannot continue.
        if (!next) {
            return false;
        }

        step.r = *next;
        step.t = ps2::mul(step.t, step.r);
        s.frame_a = static_cast<u8>(new_a);
        s.frame_b = new_b;
        step.t = ps2::add(step.t, kOne);
        s.rate = ps2::to_float(step.r);
        s.t = ps2::to_float(step.t);

        // Stop once the sign bit is clear, that is, t is no longer negative.
        if ((step.t & ps2::kSign) == 0) {
            return true;
        }
    }
}

// The game's linked list of post-chain scale joints: a head link and one link word per joint.
struct PostScaleChain {
    // Each node's link: none, the raw record bits (never followed), or a joint.
    enum class Kind : u8 {
        Zero,
        Raw,
        To
    };

    // One link word.
    struct Link {
        Kind kind = Kind::Zero;  // what the link holds
        u8 joint = 0;            // the joint linked to, for Kind::To
    };

    Link head;                     // the list's first link
    std::array<Link, 256> link{};  // each joint's link to the next
    std::optional<u8> last;        // the last joint linked, nothing while the list is empty

    // Stores `v` as the link of the last node, or as the head when there is no node yet.
    void set(Link v) {
        // The first link becomes the list's head; later ones follow the last node.
        if (last) {
            link[*last] = v;
        } else {
            // There is no node yet, so this link is the head.
            head = v;
        }
    }

    // Links joint `v.joint` after the last node and makes it the last.
    void append(Link v) {
        set(v);
        last = v.joint;
    }

    // Returns the joints in list order, following the links from the head.
    [[nodiscard]] std::vector<u8> follow() const {
        std::vector<u8> out;
        Link cur = head;

        // Follow the links to the end; the bound stops a cycle from running forever.
        while (cur.kind == Kind::To && out.size() <= 512) {
            out.push_back(cur.joint);
            cur = link[cur.joint];
        }

        return out;
    }
};

}  // namespace

// Reads the frame at `offset` of a blob.
MobyFrame parse_frame(ByteView base, std::size_t offset) {
    return read_frame(base, offset);
}

// The quaternion of joint `j` from the payload; zero lanes where the payload is short.
std::array<s16, 4> MobyFrame::quat_at(std::size_t j) const {
    std::array<s16, 4> q{};

    // Each quaternion is four 16-bit lanes.
    for (std::size_t k = 0; k < 4; ++k) {
        const std::size_t o = 8 * j + 2 * k;

        // A short payload leaves the lane at zero instead of reading past it.
        if (o + 2 <= payload.size()) {
            std::memcpy(&q[k], payload.data() + o, 2);
        }
    }

    return q;
}

// Reads a sequence: its header, frame pointers, triggers and every frame.
MobySequence parse_sequence(ByteView base, std::size_t offset) {
    MobySequence s;

    s.header = base.read<MobySequenceHeader>(offset, "moby sequence header");
    const std::size_t fc = s.header.frame_count;
    const auto pointers = base.read_array<u32>(offset + 0x1c, fc, "moby frame pointers");

    s.triggers = base.read_array<u32>(
        offset + 0x1c + 4 * fc, s.header.trigger_count, "moby sequence triggers"
    );
    s.frames.reserve(fc);

    // Each frame pointer is an offset into the class blob.
    for (const u32 p : pointers) {
        // The pointers are blob offsets, so the top nibble (the console's address segment) must be
        // clear.
        if (p >> 28 != 0) {
            fail("moby sequence: frame pointer {:#x} has a non-zero top nibble", p);
        }

        s.frames.push_back(read_frame(base, p));
    }

    return s;
}

// Reads every sequence of a class, with an empty slot where the pointer is null.
std::vector<std::optional<MobySequence>> parse_sequences(
    ByteView class_blob, const MobyClass& moby
) {
    std::vector<std::optional<MobySequence>> out;

    out.reserve(moby.sequence_pointers.size());

    // One entry per sequence pointer, in order, so that a sequence keeps its number.
    for (const s32 p : moby.sequence_pointers) {
        // A null pointer means the class has no such sequence.
        if (p <= 0) {
            out.emplace_back();
        } else {
            // A real pointer points at a sequence in the blob.
            out.emplace_back(parse_sequence(class_blob, static_cast<std::size_t>(p)));
        }
    }

    return out;
}

// The gait records (20 words) of the sequences that have trigger data, with their sequence
// number.
std::vector<std::pair<u8, std::array<u32, 20>>> gait_records(
    ByteView class_blob, const MobyClass& moby
) {
    std::vector<std::pair<u8, std::array<u32, 20>>> out;

    // Look at each sequence in turn for a gait record.
    for (std::size_t i = 0; i < moby.sequence_pointers.size(); ++i) {
        const s32 p = moby.sequence_pointers[i];

        // Skip the sequences that do not exist.
        if (p <= 0) {
            continue;
        }

        // A bad pointer is skipped, not fatal: see the catch below.
        try {
            const auto h = class_blob.read<MobySequenceHeader>(
                static_cast<std::size_t>(p), "moby sequence header"
            );

            // A sequence without trigger data has no gait record.
            if (h.trigger_data == 0) {
                continue;
            }

            out.emplace_back(
                static_cast<u8>(i),
                class_blob.read<std::array<u32, 20>>(h.trigger_data, "gait record")
            );
        } catch (const AssetError&) {
            // Not every pointer leads to a gait record; skip what does not read.
            continue;
        }
    }

    return out;
}

// Gathers the skeleton, rest translations and parent words the evaluator needs, per joint.
MobyAnimClass::MobyAnimClass(const MobyClass& moby, std::vector<std::optional<MobySequence>> seqs)
    : joint_count(moby.header.joint_count),
      sequences(std::move(seqs)) {
    const MobySkeleton& sk = moby.skeleton;

    // Fill the per-joint arrays up to the header's joint count.
    for (std::size_t j = 0; j < joint_count; ++j) {
        skeleton.push_back(j < sk.matrices.size() ? sk.matrices[j] : kIdentityJoint);

        // A joint with no transform record uses the identity and has no parent.
        if (j < sk.trans.size()) {
            rest.push_back(sk.trans[j].vector);
            parent_word.push_back(sk.trans[j].parent_offset | u32{sk.trans[j].seventy} << 16);
        } else {
            // The class has fewer records than joints, so this joint stays at rest with no parent.
            rest.push_back({});
            parent_word.push_back(0);
        }
    }
}

// The sequence with this number, or null when there is none.
const MobySequence* MobyAnimClass::sequence(u8 seq) const {
    // An unknown sequence has no frames.
    if (seq >= sequences.size()) {
        return nullptr;
    }

    const std::optional<MobySequence>& found = sequences[seq];

    // An empty slot is a sequence the class does not have.
    return found ? &*found : nullptr;
}

// A frame of a sequence, or null when the sequence or the frame does not exist.
const MobyFrame* MobyAnimClass::frame(u8 seq, u8 index) const {
    const MobySequence* s = sequence(seq);

    return s != nullptr && index < s->frames.size() ? &s->frames[index] : nullptr;
}

// The parent joint of `joint`, or nothing for a root.
std::optional<std::size_t> MobyAnimClass::parent(std::size_t joint) const {
    return joint < parent_word.size() ? scratchpad_record(parent_word[joint]) : std::nullopt;
}

// The state of a moby at spawn: running, unless the class is a single still pose.
AnimState AnimState::spawn(const MobyAnimClass& anim) {
    AnimState s;

    // A class of more or fewer sequences than one is not a still pose.
    if (anim.sequences.size() != 1) {
        return s;
    }

    const std::optional<MobySequence>& only = anim.sequences[0];

    // A class with a single, one-frame sequence is a still pose: it does not advance.
    if (only && only->header.frame_count <= 1) {
        s.speed = 0;
        s.skip_advance = (only->header.loop_sound & 0x80) != 0;
    }

    return s;
}

// Moves the interpolation point by speed * rate and, when it passes a key, steps the frames the
// way the game does (forward or backward, with the wrap and step flags in `s.flags`). Returns
// whether the state could be advanced; false leaves a paused or inconsistent state as it was.
bool advance(AnimState& s, const MobyAnimClass& anim) {
    const u32 sp = ps2::bits(s.speed);
    const u32 r = ps2::bits(s.rate);

    s.flags = 0;

    // A zero rate means the animation is paused.
    if (r == 0) {
        return false;
    }

    // Same sequence: adda.s ACC = 0 + t; madd.s t' = ACC + speed * rate.
    // A transition: add.s t' = t + rate.
    const u32 t = s.seq_a == s.seq_b ? ps2::add(ps2::add(0, ps2::bits(s.t)), ps2::mul(sp, r))
                                     : ps2::add(ps2::bits(s.t), r);

    // A zero speed freezes the animation, though the rate was still used above.
    if (sp == 0) {
        return false;
    }

    const auto ti = static_cast<s32>(t);
    // The snap window, a signed compare of the bits: negatives never snap.
    const bool snap = ti >= 0x3f7f'0000 && ti <= 0x3f80'8000;
    const bool stepping = snap || ti > static_cast<s32>(kOne) || ti < 0;

    // Between two keys: only the interpolation point moves.
    if (!stepping) {
        s.t = ps2::to_float(t);
        return true;
    }

    const MobySequence* seq = anim.sequence(s.seq_b);

    // The next sequence must exist to know its length and rates.
    if (seq == nullptr) {
        return false;
    }

    // Inside the snap window the point lands exactly on the key.
    FrameStep step{snap ? kOne : t, r};

    // Past the next key (or on the snap window): step forward through the frames.
    if (snap || ti > static_cast<s32>(kOne)) {
        // A key without a rate stops the step and leaves the flags clear.
        if (!step_forward(s, *seq, step)) {
            return false;
        }
    } else if (!step_backward(s, *seq, step)) {
        // Before the first key (t below zero): step backward through the frames; a key without a
        // rate stops the step and leaves the flags clear.
        return false;
    }

    s.flags = step.flags;

    return true;
}

// Jumps to a frame of a sequence without blending. Returns false when the sequence or the frame
// does not exist.
bool hard_cut(AnimState& s, const MobyAnimClass& anim, u8 seq, s32 frame) {
    const MobySequence* q = anim.sequence(seq);

    // The sequence must exist to be cut to.
    if (q == nullptr) {
        return false;
    }

    const s32 fc = q->header.frame_count;
    const auto a = static_cast<u8>(frame < fc ? frame : fc - 1);
    auto b = static_cast<u8>(a + 1);

    // Key B is the next frame, but never past the last one.
    if (fc - 1 < b) {
        b = static_cast<u8>(fc - 1);
    }

    // A single-frame sequence has B = 0.
    if (fc <= b) {
        b = 0;
    }

    // The frame must exist in the sequence.
    if (a >= q->frames.size()) {
        return false;
    }

    s.seq_a = seq;
    s.frame_a = a;
    s.seq_b = seq;
    s.frame_b = b;
    // Key A's own rate (the override is not consulted here).
    s.rate = q->frames[a].header.rate;
    s.flags = static_cast<u8>(s.flags & ~2);
    s.trigger_count = q->header.trigger_count;

    return true;
}

// Whether keys A and B are neighbouring frames of one sequence, which allows a straight lerp.
bool consecutive(const AnimState& s) {
    return s.seq_a == s.seq_b && s.frame_b == s.frame_a + 1;
}

// The order in which the game applies the post-chain scales, rebuilt from its linked list of
// the first and second key's joints (a joint of the second list that the first already named is
// skipped).
std::vector<u8> post_scale_list(std::span<const u8> a, std::span<const u8> b) {
    PostScaleChain chain;

    // List the first set of joints, in order.
    for (const u8 j : a) {
        chain.append({PostScaleChain::Kind::To, j});
        // The record store overwrites the node's own link word with the
        // record's bits.
        chain.link[j] = {PostScaleChain::Kind::Raw, 0};
    }

    std::array<bool, 256> b_written{};

    // List the second set, skipping the joints the first loop wrote.
    for (const u8 j : b) {
        const bool was = b_written[j];

        b_written[j] = true;

        // A joint that is already in the list is not linked again.
        if (!was) {
            chain.append({PostScaleChain::Kind::To, j});
        }
    }

    chain.set({PostScaleChain::Kind::Zero, 0});

    return chain.follow();
}

// The rows of the rotation matrix of a quaternion, with the unit's operation order.
std::array<V4, 3> quat_rows(const V4& q) {
    using ps2::add;
    using ps2::mul;
    using ps2::sub;
    const u32 x = q[0];
    const u32 y = q[1];
    const u32 z = q[2];
    const u32 w = q[3];
    // Every product is (q_a + q_a) * q_b.
    const u32 x2 = add(x, x);
    const u32 y2 = add(y, y);
    const u32 z2 = add(z, z);
    const u32 xw2 = mul(x2, w);
    const u32 yw2 = mul(y2, w);
    const u32 zw2 = mul(z2, w);
    const u32 xx2 = mul(x2, x);
    const u32 yx2 = mul(y2, x);
    const u32 zx2 = mul(z2, x);
    const u32 yy2 = mul(y2, y);
    const u32 zy2 = mul(z2, y);
    const u32 zz2 = mul(z2, z);

    return {
        V4{sub(sub(kOne, yy2), zz2), sub(yx2, zw2), add(zx2, yw2), 0},
        V4{add(add(0, zw2), yx2), sub(sub(kOne, xx2), zz2), sub(zy2, xw2), 0},
        V4{add(sub(0, yw2), zx2), add(add(0, xw2), zy2), sub(sub(kOne, xx2), yy2), 0},
    };
}

namespace {

// Returns quaternion `q` scaled to unit length: the VU's squares, summed lane by lane, then one
// reciprocal square root multiplied into each lane.
V4 normalise_quat(const V4& q) {
    using ps2::add;
    using ps2::mul;
    V4 sq{};

    // Square each lane for the length.
    for (std::size_t k = 0; k < 4; ++k) {
        sq[k] = mul(q[k], q[k]);
    }

    const u32 n = add(add(add(sq[0], sq[1]), mul(kOne, sq[2])), mul(kOne, sq[3]));
    const u32 qq = ps2::rsqrt(kOne, n);

    return {mul(q[0], qq), mul(q[1], qq), mul(q[2], qq), mul(q[3], qq)};
}

}  // namespace

// Lerps two quaternions, flipping b when the dot product is negative (the shorter way round),
// then normalises.
V4 nlerp_flip(const V4& a, const V4& b, u32 u, u32 t) {
    using ps2::add;
    using ps2::mul;
    V4 p{};
    V4 nb{};

    // Per lane: the product with b for the dot product and the negated b for the flipped blend.
    for (std::size_t k = 0; k < 4; ++k) {
        p[k] = mul(a[k], b[k]);
        nb[k] = mul(b[k], kNegOne);
    }

    const u32 d = add(add(add(p[1], p[0]), mul(kOne, p[2])), mul(kOne, p[3]));

    const V4 q = (d & ps2::kSign) == 0 ? lerp4(a, b, u, t) : lerp4(a, nb, u, t);

    return normalise_quat(q);
}

// The joint palette of the state: key A, key B and t come from `s`. A missing key gives identity.
std::vector<JointMatrix> evaluate(const MobyAnimClass& anim, const AnimState& s) {
    const std::size_t jc = anim.joint_count;

    // A class without joints evaluates to a single identity matrix.
    if (jc == 0) {
        return {kIdentityJoint};
    }

    const MobyFrame* fa = anim.frame(s.seq_a, s.frame_a);

    // Without key A there is no pose to evaluate, so every joint stays at identity.
    if (fa == nullptr) {
        return std::vector<JointMatrix>(jc, kIdentityJoint);
    }

    const MobyFrame* fb = nullptr;

    // A zero interpolation point means key A alone, so key B is not looked up.
    if (ps2::bits(s.t) != 0) {
        fb = anim.frame(s.seq_b, s.frame_b);

        // A missing key B leaves no pose to interpolate towards.
        if (fb == nullptr) {
            return std::vector<JointMatrix>(jc, kIdentityJoint);
        }
    }

    return evaluate_keys(anim, fa, fb, s.t, consecutive(s));
}

namespace {

// The scratchpad joint records evaluate_keys works on, and the post-chain scales.
struct PoseRecords {
    // Per joint: [0] quaternion (or inherited scale A before the quaternions), [1] inherited
    // scale (B slot; w != 0 present), [2] translation A (w = parent word), [3] translation B.
    std::vector<std::array<V4, 4>> rec = std::vector<std::array<V4, 4>>(kRecords);
    std::array<V4, 256> post_a{};  // key A's post-chain scales, by joint
    std::array<V4, 256> post_b{};  // key B's post-chain scales, by joint
    std::vector<u8> post_list;     // the joints in the order their post-chain scales apply
    std::size_t n = 0;             // how many joints have records
    std::array<bool, 256> skip{};  // the joints nobody asked for
};

// Which of the two keys a read fills.
enum class Key : u8 {
    A,
    B
};

// The joints for which either key carries an inherited scale or a translation.
struct KeyMarks {
    std::array<bool, 256> inherited{};   // a key has an inherited scale for the joint
    std::array<bool, 256> translated{};  // a key moves the joint
};

// A joint's local pose as host floats, which the joint modifiers work in.
struct LocalPose {
    std::array<f32, 4> quat{};   // the rotation, x y z w
    std::array<f32, 3> scale{};  // the scale
    std::array<f32, 3> trans{};  // the translation
};

// Returns the records of the first `n` joints of `anim` at their rest pose with unit scale, and
// unit post-chain scales.
PoseRecords rest_pose_records(const MobyAnimClass& anim, std::size_t n) {
    PoseRecords p;

    p.n = n;
    p.post_a.fill(kUnitScale);
    p.post_b.fill(kUnitScale);

    // Start each joint at its rest pose with unit scale.
    for (std::size_t j = 0; j < n; ++j) {
        const V4 rest = with_w(anim.rest[j], anim.parent_word[j]);

        p.rec[j] = {kUnitScale, kUnitScale, rest, V4{rest[0], rest[1], rest[2], 0}};
    }

    return p;
}

// Reads one key `fa` (t = 0) into `p`: no lerp, quaternions as stored.
void read_single_key(PoseRecords& p, const MobyFrame& fa) {
    // Sort the scale records into those inherited from the parent and those applied after the
    // chain.
    for (const MobyScaleRecord& sr : fa.scales) {
        const std::size_t j = sr.joint;

        // An inherited scale goes into the joint's record, a post-chain scale into the list.
        if (sr.inherited()) {
            // A scale for a joint beyond the records is ignored.
            if (j < p.n) {
                p.rec[j][1] = with_w(scale_value(sr), (u32{sr.joint} | u32{sr.flags} << 8) << 3);
            }
        } else {
            // A post-chain scale is applied after the chain, so children do not see it.
            p.post_a[j] = with_w(scale_value(sr), 0);
            p.post_list.push_back(sr.joint);
        }
    }

    // Overwrite the rest translation of each joint that the key moves.
    for (const MobyTransRecord& tr : fa.trans) {
        const std::size_t j = tr.joint;

        // A joint number with the sign bit set is negative, not a joint, and one beyond the
        // records is ignored.
        if ((tr.joint & 0x80) == 0 && j < p.n) {
            V4& slot = p.rec[j][2];

            slot = with_w(trans_value(tr), slot[3]);
        }
    }

    // The quaternions are stored for every joint, in order.
    for (std::size_t j = 0; j < p.n; ++j) {
        p.rec[j][0] = quat_bits(fa.quat_at(j));
    }
}

// Reads the scale records of key `f` into `p`: an inherited scale into slot 0 (key A) or 1
// (key B), marked in `marks`; a post-chain scale into the key's post scales, its joint appended
// to `order`.
void read_key_scales(
    PoseRecords& p, const MobyFrame& f, Key key, KeyMarks& marks, std::vector<u8>& order
) {
    const std::size_t slot = key == Key::A ? 0 : 1;
    std::array<V4, 256>& post = key == Key::A ? p.post_a : p.post_b;

    // Each scale record names its joint.
    for (const MobyScaleRecord& sr : f.scales) {
        const std::size_t j = sr.joint;

        // An inherited scale goes into the key's slot and is remembered, a post-chain scale into
        // the key's list.
        if (sr.inherited()) {
            // A scale for a joint beyond the records is ignored.
            if (j < p.n) {
                p.rec[j][slot] = with_w(scale_value(sr), 0);
                marks.inherited[j] = true;
            }
        } else {
            // A post-chain scale is applied after the chain, so children do not see it.
            post[j] = with_w(scale_value(sr), 0);
            order.push_back(sr.joint);
        }
    }
}

// Reads the translation records of key `f` into slot 2 (key A) or 3 (key B) of `p`, marking
// the joints in `marks`.
void read_key_translations(PoseRecords& p, const MobyFrame& f, Key key, KeyMarks& marks) {
    const std::size_t slot = key == Key::A ? 2 : 3;

    // Each translation record names its joint.
    for (const MobyTransRecord& tr : f.trans) {
        const std::size_t j = tr.joint;

        // A joint number with the sign bit set is negative, not a joint, and one beyond the
        // records is ignored.
        if ((tr.joint & 0x80) == 0 && j < p.n) {
            V4& v = p.rec[j][slot];

            v = with_w(trans_value(tr), v[3]);
            marks.translated[j] = true;
        }
    }
}

// Reads both keys' channels into `p` (A's, then B's), then interpolates them by `t`. `plain`
// selects a straight quaternion lerp instead of the flipped, normalised one.
void read_two_keys(PoseRecords& p, const MobyFrame& fa, const MobyFrame& fb, u32 t, bool plain) {
    const u32 u = ps2::sub(kOne, t);
    KeyMarks marks;
    std::vector<u8> post_a_order;
    std::vector<u8> post_b_order;

    read_key_scales(p, fa, Key::A, marks, post_a_order);
    read_key_translations(p, fa, Key::A, marks);
    read_key_scales(p, fb, Key::B, marks, post_b_order);
    read_key_translations(p, fb, Key::B, marks);
    p.post_list = post_scale_list(post_a_order, post_b_order);

    // Inherited scale into [1] with w = 1; translation into [2], parent kept.
    // Interpolate only what a key set, since the rest value is already in place.
    for (std::size_t j = 0; j < p.n; ++j) {
        // Interpolate the inherited scale only if either key has one.
        if (marks.inherited[j]) {
            p.rec[j][1] = lerp3(p.rec[j][0], p.rec[j][1], u, t, V4{0, 0, 0, kOne});
        }

        // Interpolate the translation only if either key moved the joint.
        if (marks.translated[j]) {
            p.rec[j][2] = lerp3(p.rec[j][2], p.rec[j][3], u, t, p.rec[j][2]);
        }
    }

    // Interpolate the quaternions of every joint.
    for (std::size_t j = 0; j < p.n; ++j) {
        // This is most of the work of a pose.
        if (p.skip[j]) {
            continue;
        }

        const V4 qa = quat_bits(fa.quat_at(j));
        const V4 qb = quat_bits(fb.quat_at(j));

        // Consecutive keys take the straight lerp; others the flipped, normalised one.
        p.rec[j][0] = plain ? lerp4(qa, qb, u, t) : nlerp_flip(qa, qb, u, t);
    }
}

// Blends Going Commando's evaluated pose records of layer `l` into `p`, each over its joint, by
// the layer's weight.
void blend_layer_records(PoseRecords& p, const PoseLayer& l) {
    const u32 w = ps2::bits(l.weight);
    const u32 uw = ps2::sub(kOne, w);

    // Each record names the joint it blends over.
    for (const PoseRecord& r : l.records) {
        const std::size_t j = r.joint;

        // A record for a joint past this skeleton's count has nothing to blend into.
        if (j >= p.n) {
            continue;
        }

        p.rec[j][0] = nlerp_flip(p.rec[j][0], r.quat, uw, w);
        const bool one = r.scale[0] == kOne && r.scale[1] == kOne && r.scale[2] == kOne;

        // Blend the scale only when the joint already carries one (its w lane is set) or
        // the record's scale is not 1; a unit scale over no scale leaves the joint alone.
        if (p.rec[j][1][3] != 0 || !one) {
            // A joint without a scale blends from 1.
            const V4 cur = p.rec[j][1][3] != 0 ? p.rec[j][1] : V4{kOne, kOne, kOne, kOne};

            p.rec[j][1] =
                lerp3(cur, V4{r.scale[0], r.scale[1], r.scale[2], kOne}, uw, w, V4{0, 0, 0, kOne});
        }

        p.rec[j][2] = lerp3(p.rec[j][2], r.trans, uw, w, p.rec[j][2]);
    }
}

// Returns the inherited scale key `f` gives joint `j` (w 0), or nothing when it has none.
std::optional<V4> key_inherited_scale(const MobyFrame& f, std::size_t j) {
    // Search the key's scale records for this joint's inherited scale.
    for (const MobyScaleRecord& sr : f.scales) {
        // Only an inherited scale counts here.
        if (sr.joint == j && sr.inherited()) {
            return with_w(scale_value(sr), 0);
        }
    }

    return std::nullopt;
}

// Returns the translation key `f` gives joint `j` (w 0), or the joint's rest translation.
V4 key_translation(const MobyFrame& f, const MobyAnimClass& anim, std::size_t j) {
    // Search the key's translation records for this joint.
    for (const MobyTransRecord& tr : f.trans) {
        // A negative joint number is not a joint, so it never matches.
        if (static_cast<s8>(tr.joint) >= 0 && tr.joint == j) {
            return with_w(trans_value(tr), 0);
        }
    }

    return with_w(anim.rest[j], 0);
}

// Blends layer `l`'s own pose of joint `j` (key A, interpolated towards key B when the layer's t
// is not 0) into `p` by the layer's weight. The caller has checked the layer has the keys it
// needs.
void blend_layer_joint(
    PoseRecords& p, const PoseLayer& l, const MobyAnimClass& anim, std::size_t j
) {
    const u32 lt = ps2::bits(l.t);
    // A layer at t = 0 uses key A alone.
    const MobyFrame* lb = lt != 0 ? l.b : nullptr;
    const u32 lu = ps2::sub(kOne, lt);
    const u32 w = ps2::bits(l.weight);
    const u32 uw = ps2::sub(kOne, w);
    V4 q = quat_bits(l.a->quat_at(j));
    std::optional<V4> sc = key_inherited_scale(*l.a, j);
    V4 tr = key_translation(*l.a, anim, j);

    // With a second key, the layer's own pose is interpolated between the two keys first.
    if (lb != nullptr) {
        const V4 qb = quat_bits(lb->quat_at(j));

        // Consecutive keys take the straight lerp; others the flipped, normalised one.
        q = l.plain ? lerp4(q, qb, lu, lt) : nlerp_flip(q, qb, lu, lt);
        const std::optional<V4> sb = key_inherited_scale(*lb, j);

        // Interpolate the scale only if both keys have one.
        if (sc && sb) {
            sc = lerp3(*sc, *sb, lu, lt, V4{0, 0, 0, 0});
        } else if (!sc) {
            // Only key B has a scale, so the joint takes that one.
            sc = sb;
        }

        tr = lerp3(tr, key_translation(*lb, anim, j), lu, lt, V4{0, 0, 0, 0});
    }

    p.rec[j][0] = nlerp_flip(p.rec[j][0], q, uw, w);

    // Blend the scale only where the layer has one.
    if (sc) {
        // A joint without a scale blends from 1.
        const V4 cur = p.rec[j][1][3] != 0 ? p.rec[j][1] : V4{kOne, kOne, kOne, kOne};

        p.rec[j][1] = lerp3(cur, V4{(*sc)[0], (*sc)[1], (*sc)[2], kOne}, uw, w, V4{0, 0, 0, kOne});
    }

    p.rec[j][2] = lerp3(p.rec[j][2], tr, uw, w, p.rec[j][2]);
}

// Blends pose layer `l` into the joints of `p` it covers: its evaluated records when it has
// them, else its own keys, by its weight.
void apply_pose_layer(PoseRecords& p, const PoseLayer& l, const MobyAnimClass& anim) {
    // Records ready to blend: each over its joint, by the weight.
    if (!l.records.empty() && l.weight > 0.0f) {
        blend_layer_records(p, l);
        return;
    }

    // A layer without a key or with no positive weight changes nothing (this also drops NaN
    // weights).
    if (l.a == nullptr || !(l.weight > 0.0f)) {
        return;
    }

    const u32 lt = ps2::bits(l.t);

    // A layer that needs a second key but has none is skipped.
    if (lt != 0 && l.b == nullptr) {
        return;
    }

    // Only the joints the layer lists are touched.
    for (const u8 jj : l.joints) {
        const std::size_t j = jj;

        // A joint beyond the records is ignored.
        if (j >= p.n) {
            continue;
        }

        blend_layer_joint(p, l, anim, j);
    }
}

// Mode 0 of a joint modifier: composes `m`'s rotation with the pose `q`, multiplies the scale
// and adds the translation of the joint's records `r`.
LocalPose compose_modifier(
    const std::array<V4, 4>& r, const std::array<f32, 4>& q, const JointModifier& m
) {
    const auto& mq = m.quat;
    LocalPose out;

    out.quat =
        {q[3] * mq[0] + mq[3] * q[0] + (q[1] * mq[2] - q[2] * mq[1]),
         q[3] * mq[1] + mq[3] * q[1] + (q[2] * mq[0] - q[0] * mq[2]),
         q[3] * mq[2] + mq[3] * q[2] + (q[0] * mq[1] - q[1] * mq[0]),
         q[3] * mq[3] - (q[0] * mq[0] + q[1] * mq[1] + q[2] * mq[2])};

    // Scale multiplies and translation adds.
    for (std::size_t k = 0; k < 3; ++k) {
        out.scale[k] = ps2::to_float(r[1][k]) * m.scale[k];
        out.trans[k] = ps2::to_float(r[2][k]) + m.trans[k];
    }

    return out;
}

// The other modes of a joint modifier: blends the pose `q` and the joint's records `r` toward
// `m` by its weight, the quaternion the shorter way round and normalised.
LocalPose blend_modifier(
    const std::array<V4, 4>& r, const std::array<f32, 4>& q, const JointModifier& m
) {
    const f32 w = m.weight;
    const f32 u = 1.0f - w;
    std::array<f32, 4> va{};
    std::array<f32, 4> vb{};
    f32 d = 0.0f;
    LocalPose out;

    // Weight each quaternion by u or w and sum the lane products to get their dot.
    for (std::size_t k = 0; k < 4; ++k) {
        va[k] = q[k] * u;
        vb[k] = m.quat[k] * w;
        d += va[k] * vb[k];
    }

    f32 len = 0.0f;

    // Add or subtract (the shorter way round, by the dot's sign) and sum the squares for
    // the length.
    for (std::size_t k = 0; k < 4; ++k) {
        // A negative dot product means b is the long way round, so it is subtracted.
        out.quat[k] = d < 0.0f ? va[k] - vb[k] : va[k] + vb[k];
        len += out.quat[k] * out.quat[k];
    }

    len = std::sqrt(len);

    // Normalise, unless the length is zero.
    for (std::size_t k = 0; k < 4 && len > 0.0f; ++k) {
        out.quat[k] /= len;
    }

    // Blend the scale and translation by the same weights.
    for (std::size_t k = 0; k < 3; ++k) {
        out.scale[k] = ps2::to_float(r[1][k]) * u + m.scale[k] * w;
        out.trans[k] = ps2::to_float(r[2][k]) * u + m.trans[k] * w;
    }

    return out;
}

// Applies joint modifier `m` to its joint's local records `r` in native float arithmetic, as
// ReRAC's apply_modifiers: mode 0 composes, any other mode blends toward the node by its weight.
// A scale applies only where the joint has one (its presence word is kept).
void apply_joint_modifier(std::array<V4, 4>& r, const JointModifier& m) {
    const std::array<f32, 4> q{
        ps2::to_float(r[0][0]),
        ps2::to_float(r[0][1]),
        ps2::to_float(r[0][2]),
        ps2::to_float(r[0][3]),
    };
    // Mode 0 composes the modifier with the pose; other modes blend toward it by its weight.
    const LocalPose next = m.mode == 0 ? compose_modifier(r, q, m) : blend_modifier(r, q, m);
    const std::array<f32, 3>& ns = next.scale;
    const std::array<f32, 3>& nt = next.trans;

    r[0] = ps2::bits(next.quat);
    // A modifier's own scale gives the joint one: the hoverboard girl's chest has no scale key.
    const bool scaled = r[1][3] != 0 || ns[0] != 1.0f || ns[1] != 1.0f || ns[2] != 1.0f;

    // A scaled joint keeps its presence word with bit 0 set; an unscaled one has none.
    r[1] = V4{ps2::bits(ns[0]), ps2::bits(ns[1]), ps2::bits(ns[2]), scaled ? (r[1][3] | 1u) : 0u};
    r[2] = V4{ps2::bits(nt[0]), ps2::bits(nt[1]), ps2::bits(nt[2]), r[2][3]};
}

// Scales row i of the rotation `rows` by lane i of `sc`.
void scale_rows(std::array<V4, 3>& rows, const V4& sc) {
    // Scale row i of the rotation by the i-th scale.
    for (std::size_t i = 0; i < 3; ++i) {
        // Three columns: the rotation is a 3x3 matrix.
        for (std::size_t c = 0; c < 3; ++c) {
            rows[i][c] = ps2::mul(rows[i][c], sc[i]);
        }
    }
}

// Turns each joint's local records in `p` into its matrix through the parent chain, joints in
// index order.
void build_joint_chain(PoseRecords& p) {
    // Build each joint's matrix after its parent's, so the parent chain is ready when needed.
    for (std::size_t j = 0; j < p.n; ++j) {
        // No joint asked for hangs from it.
        if (p.skip[j]) {
            continue;
        }

        const V4 q = p.rec[j][0];
        const V4 sc = p.rec[j][1];
        const V4 tr = p.rec[j][2];
        std::array<V4, 3> rows = quat_rows(q);

        // A joint with a scale record scales its rotation rows.
        if (sc[3] != 0) {
            scale_rows(rows, sc);
        }

        std::array<V4, 4> pp = kIdentity4;

        // A parent word of 0 means a root joint.
        if (tr[3] != 0) {
            // A parent word naming a scratchpad record gives the parent's matrix.
            if (const auto parent = scratchpad_record(tr[3])) {
                pp = p.rec[*parent];
            }
        }

        const V4 r3 = {ps2::add(0, tr[0]), ps2::add(0, tr[1]), ps2::add(0, tr[2]), kOne};

        p.rec[j] = {
            mat3(pp[0], pp[1], pp[2], rows[0]),
            mat3(pp[0], pp[1], pp[2], rows[1]),
            mat3(pp[0], pp[1], pp[2], rows[2]),
            mat4_point(pp, r3),
        };
    }
}

// Applies the post-chain scales of `p` after the whole chain, so children do not see them; at
// t = 0 key A's alone, else A's and B's lerped by `u` and `t`.
void apply_post_scales(PoseRecords& p, u32 u, u32 t) {
    // Apply the post-chain scales now that the chain is done.
    for (const u8 jj : p.post_list) {
        const std::size_t j = jj;

        // A joint beyond the records is ignored.
        if (j >= p.n) {
            continue;
        }

        // At t = 0 key B plays no part.
        const V4 sv = t == 0 ? p.post_a[j] : lerp3(p.post_a[j], p.post_b[j], u, t, p.post_a[j]);

        // Row i of the three axes is scaled by scale i.
        for (std::size_t i = 0; i < 3; ++i) {
            // Three columns: the rotation is a 3x3 matrix.
            for (std::size_t c = 0; c < 3; ++c) {
                p.rec[j][i][c] = ps2::mul(p.rec[j][i][c], sv[i]);
            }
        }
    }
}

// Returns the palette: each joint's matrix in `p` combined with its bind matrix from `anim`
// (F.r_i = P0 S_i.x + P1 S_i.y + P2 S_i.z; F.r3 adds P3).
std::vector<JointMatrix> joint_palette(const PoseRecords& p, const MobyAnimClass& anim) {
    std::vector<JointMatrix> out;

    out.reserve(p.n);

    // Combine each joint with its bind matrix to get the palette.
    for (std::size_t j = 0; j < p.n; ++j) {
        // Its record is not a matrix.
        if (p.skip[j]) {
            out.push_back(kIdentityJoint);
            continue;
        }

        const std::array<V4, 4>& m4 = p.rec[j];
        std::array<V4, 4> sk{};

        // Read the bind matrix rows as float bit patterns.
        for (std::size_t i = 0; i < 4; ++i) {
            sk[i] = ps2::bits(anim.skeleton[j][i]);
        }

        const std::array<V4, 4> f = {
            mat3(m4[0], m4[1], m4[2], sk[0]),
            mat3(m4[0], m4[1], m4[2], sk[1]),
            mat3(m4[0], m4[1], m4[2], sk[2]),
            mat4_point(m4, sk[3]),
        };
        JointMatrix m{};

        // Convert the four rows back to floats.
        for (std::size_t i = 0; i < 4; ++i) {
            m[i] = ps2::to_floats(f[i]);
        }

        out.push_back(m);
    }

    return out;
}

// Marks the joints of `p` that neither `wanted` names nor a joint it names hangs from. Marks none
// when a joint comes before its parent, as its matrix then takes what the parent's record holds.
void skip_unwanted(PoseRecords& p, std::span<const u8> wanted) {
    std::array<bool, 256> needed{};

    // Children come after their parents, so going back each joint is settled before its parent.
    for (std::size_t j = p.n; j-- > 0;) {
        needed[j] = needed[j] || j >= wanted.size() || wanted[j] != 0;

        const u32 word = p.rec[j][2][3];
        const auto parent = needed[j] && word != 0 ? scratchpad_record(word) : std::nullopt;

        // A root has nothing to add.
        if (!parent) {
            continue;
        }

        if (*parent >= j) {
            return;
        }

        needed[*parent] = true;
    }

    for (std::size_t j = 0; j < p.n; ++j) {
        p.skip[j] = !needed[j];
    }
}

}  // namespace

// The joint palette for two keys with an explicit t, plus optional pose layers and joint
// modifiers. `plain` selects a straight quaternion lerp instead of the flipped, normalised one.
// NOLINTNEXTLINE(readability-function-size): the inputs of MobyAnimEval, a public signature
std::vector<JointMatrix> evaluate_keys(
    const MobyAnimClass& anim,
    const MobyFrame* fa,
    const MobyFrame* fb,
    f32 t_value,
    bool plain,
    std::span<const JointModifier> mods,
    std::span<const PoseLayer> layers,
    std::span<const u8> wanted
) {
    const std::size_t jc = anim.joint_count;

    // A class without joints evaluates to a single identity matrix.
    if (jc == 0) {
        return {kIdentityJoint};
    }

    const u32 t = ps2::bits(t_value);

    // Key A is required, and key B too unless the interpolation point is zero.
    if (fa == nullptr || (t != 0 && fb == nullptr)) {
        return std::vector<JointMatrix>(jc, kIdentityJoint);
    }

    // At t = 0 only key A counts, even if the caller passed a key B.
    if (t == 0) {
        fb = nullptr;
    }

    const u32 u = ps2::sub(kOne, t);
    PoseRecords p = rest_pose_records(anim, std::min(jc, kRecords));

    // Drawing takes every joint; the game's own reads take a hand or a muzzle.
    if (!wanted.empty()) {
        skip_unwanted(p, wanted);
    }

    // One key only: no interpolation; two keys: read both keys' channels, then interpolate.
    if (fb == nullptr) {
        read_single_key(p, *fa);
    } else {
        read_two_keys(p, *fa, *fb, t, plain);
    }

    // The pose layers, in list order, over the joints each covers: its own local values (key A, and
    // key B when its t is not 0: the quaternions lerped or nlerped, the inherited scale where a key
    // carries one, the translation from its records or the rest), blended in by its weight.
    // Each layer blends a second pose into the joints it covers, by its weight.
    for (const PoseLayer& l : layers) {
        apply_pose_layer(p, l, anim);
    }

    // The joint-modifier list, head first, on the local records (MobyProc applies it after the
    // keys, before the matrices).
    // Apply each joint modifier in list order.
    for (const JointModifier& m : mods) {
        // A joint beyond the records is ignored.
        if (m.joint >= p.n) {
            continue;
        }

        apply_joint_modifier(p.rec[m.joint], m);
    }

    build_joint_chain(p);
    apply_post_scales(p, u, t);

    return joint_palette(p, anim);
}

namespace {

// The joints a snapshot has room for.
constexpr std::size_t kSnapshotJoints = 256;
// Marks a slot whose joint a key has listed already (-4 as a float word).
constexpr u32 kListed = static_cast<u32>(-4);

// A snapshot's joint records: [0] quaternion, [1] scale, [2] translation A, [3] translation B.
using SnapshotRecords = std::vector<std::array<V4, 4>>;

// The joints each key of a two-key snapshot names, in the order the game lists them.
struct SnapshotLists {
    std::vector<std::size_t> scaled;      // the joints with a scale record
    std::vector<std::size_t> translated;  // the joints with a translation record
};

// The slots one interpolation pass reads and writes.
struct LerpSlots {
    std::size_t a = 0;    // the slot weighted by u
    std::size_t b = 0;    // the slot weighted by t
    std::size_t dst = 0;  // the slot written, whose w word is kept
};

// The encoded streams of a snapshot frame and their record counts.
struct SnapshotStreams {
    std::vector<u8> quats;        // 1.15 quaternions, every joint
    std::vector<u8> scales;       // scale records
    std::vector<u8> trans;        // translation records
    std::size_t scale_count = 0;  // records in `scales`
    std::size_t trans_count = 0;  // records in `trans`
};

// The presence word a scale record's flags give its slot.
u32 snapshot_flag_word(u8 flags) {
    return static_cast<u32>(flags >> 6) - 1u;
}

// Appends `v` to `out`, little-endian.
void put16(std::vector<u8>& out, u16 v) {
    out.push_back(static_cast<u8>(v));
    out.push_back(static_cast<u8>(v >> 8));
}

// Returns the records of the first `jc` joints of `anim` at their rest pose with unit scale.
SnapshotRecords snapshot_rest(const MobyAnimClass& anim, std::size_t jc) {
    const V4 unit = {kOne, kOne, kOne, 0};
    SnapshotRecords rec(kSnapshotJoints);

    // Start each joint at its rest pose with unit scale.
    for (std::size_t j = 0; j < jc; ++j) {
        const V4 c = with_w(anim.rest[j], anim.parent_word[j]);

        rec[j] = {
            unit, unit, c, V4{ps2::mul(c[0], kOne), ps2::mul(c[1], kOne), ps2::mul(c[2], kOne), 0}
        };
    }

    return rec;
}

// Reads one key `fa` into the first `jc` joints' records: no interpolation.
void snapshot_single_key(SnapshotRecords& rec, const MobyFrame& fa, std::size_t jc) {
    // Walk the key's scale records.
    for (const MobyScaleRecord& r : fa.scales) {
        const auto v = scale_value(r);

        rec[r.joint][1] = with_w(v, snapshot_flag_word(r.flags));
    }

    // Walk the key's translation records.
    for (const MobyTransRecord& r : fa.trans) {
        rec[r.joint][2] = with_w(trans_value(r), rec[r.joint][2][3]);
    }

    // The quaternions are stored for every joint, in order.
    for (std::size_t j = 0; j < jc; ++j) {
        rec[j][0] = quat_bits(fa.quat_at(j));
    }
}

// Reads both keys' scale and translation records into `rec` and returns the joints they name,
// each once.
SnapshotLists snapshot_key_lists(SnapshotRecords& rec, const MobyFrame& fa, const MobyFrame& fb) {
    SnapshotLists lists;

    // Key A's scale records, remembering which joints they name.
    for (const MobyScaleRecord& r : fa.scales) {
        lists.scaled.push_back(r.joint);
        rec[r.joint][1][3] = snapshot_flag_word(r.flags);
        rec[r.joint][0] = with_w(scale_value(r), kListed);
    }

    // Key A's translation records, remembering which joints they name.
    for (const MobyTransRecord& r : fa.trans) {
        lists.translated.push_back(r.joint);
        rec[r.joint][2] = with_w(trans_value(r), rec[r.joint][2][3]);
        rec[r.joint][3][3] = kListed;
    }

    // Key B's scale records.
    for (const MobyScaleRecord& r : fb.scales) {
        // A joint that key A already listed is not listed twice.
        if (rec[r.joint][0][3] != kListed) {
            lists.scaled.push_back(r.joint);
        }

        rec[r.joint][1] = with_w(scale_value(r), snapshot_flag_word(r.flags));
    }

    // Key B's translation records.
    for (const MobyTransRecord& r : fb.trans) {
        // A joint that key A already listed is not listed twice.
        if (rec[r.joint][3][3] != kListed) {
            lists.translated.push_back(r.joint);
        }

        rec[r.joint][3] = with_w(trans_value(r), kOne);
    }

    return lists;
}

// The pipelined interpolation loop over the joints in `list`: slot `a` * u + slot `b` * t into
// slot `dst`, three lanes. Entry i+1's operands are loaded before entry i is stored; the result
// keeps the destination slot's w word.
void interpolate_listed(
    SnapshotRecords& rec, const std::vector<std::size_t>& list, LerpSlots slots, u32 u, u32 t
) {
    // An empty list has nothing to interpolate.
    if (list.empty()) {
        return;
    }

    V4 va = rec[list[0]][slots.a];
    V4 vb = rec[list[0]][slots.b];

    // Interpolate each listed joint, three lanes.
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::size_t j = list[i];
        V4 r{};

        // Only xyz are interpolated; w keeps the destination's word.
        for (std::size_t k = 0; k < 3; ++k) {
            r[k] = ps2::add(ps2::mul(va[k], u), ps2::mul(vb[k], t));
        }

        const u32 w = rec[j][slots.dst][3];

        // Load the next entry's operands before this one is stored, as the pipelined loop
        // does.
        if (i + 1 < list.size()) {
            va = rec[list[i + 1]][slots.a];
            vb = rec[list[i + 1]][slots.b];
        }

        rec[j][slots.dst] = {r[0], r[1], r[2], w};
    }
}

// The snapshot's flipped, normalised lerp of two quaternions: each weighted first, then added or
// subtracted by the sign of their dot product (the shorter way round), then normalised.
V4 snapshot_nlerp(const V4& qa, const V4& qb, u32 u, u32 t) {
    using ps2::add;
    using ps2::mul;
    using ps2::sub;
    V4 a{};
    V4 b{};
    V4 p{};
    V4 q{};

    // Weight each lane by u or t, and take the lane products for the dot.
    for (std::size_t k = 0; k < 4; ++k) {
        a[k] = mul(qa[k], u);
        b[k] = mul(qb[k], t);
        p[k] = mul(a[k], b[k]);
    }

    const u32 d = add(add(add(p[1], p[0]), mul(kOne, p[2])), mul(kOne, p[3]));

    // Add or subtract by the sign of the dot product, which picks the shorter way
    // round.
    for (std::size_t k = 0; k < 4; ++k) {
        // A clear sign bit means the dot product is not negative.
        q[k] = (d & ps2::kSign) == 0 ? add(a[k], b[k]) : sub(a[k], b[k]);
    }

    return normalise_quat(q);
}

// Returns the quaternion between `qa` and `qb` at `t` (`u` = 1 - t): a straight lerp of each
// lane when `plain`, else the flipped, normalised one.
V4 snapshot_quat(const V4& qa, const V4& qb, u32 u, u32 t, bool plain) {
    // Otherwise the lerp is flipped to the shorter way round and normalised.
    if (!plain) {
        return snapshot_nlerp(qa, qb, u, t);
    }

    V4 q{};

    // A plain key pair uses a straight lerp of each lane.
    for (std::size_t k = 0; k < 4; ++k) {
        q[k] = ps2::add(ps2::mul(qa[k], u), ps2::mul(qb[k], t));
    }

    return q;
}

// Encodes joint `j`'s records `r` into `out`: its quaternion in 1.15 (clamped), a scale record
// where the scale is not 1, a translation record where it differs from the rest translation
// `rest_f`.
void encode_joint(
    SnapshotStreams& out,
    const std::array<V4, 4>& r,
    const std::array<f32, 3>& rest_f,
    std::size_t j
) {
    // Four 16-bit lanes per quaternion.
    for (std::size_t k = 0; k < 4; ++k) {
        put16(
            out.quats,
            static_cast<u16>(static_cast<s16>(std::clamp(ps2::ftoi(r[0][k], 15), -0x8000, 0x7fff)))
        );
    }

    std::array<u16, 3> sc{};

    // Scale lanes to the 4096 = 1.0 fixed point of the records.
    for (std::size_t k = 0; k < 3; ++k) {
        const s32 v = static_cast<s32>(static_cast<u32>(ps2::ftoi(r[1][k], 15)) >> 3);

        sc[k] = static_cast<u16>(std::clamp(v, 0, 0xffff));
    }

    // A scale record is written only if the scale is not 1.0.
    if (sc != std::array<u16, 3>{0x1000, 0x1000, 0x1000}) {
        // The three scale lanes.
        for (const u16 v : sc) {
            put16(out.scales, v);
        }

        out.scales.push_back(static_cast<u8>(j));
        out.scales.push_back(static_cast<u8>((r[1][3] & 0x80) ^ 0x80));
        ++out.scale_count;
    }

    std::array<s16, 3> tv{};
    std::array<s16, 3> rest{};

    // Translation lanes and the rest translation, as whole numbers, to compare.
    for (std::size_t k = 0; k < 3; ++k) {
        tv[k] = static_cast<s16>(ps2::ftoi(r[2][k], 0));
        rest[k] = static_cast<s16>(ps2::ftoi(ps2::bits(rest_f[k]), 0));
    }

    // A translation record is written only if it differs from the rest translation.
    if (tv != rest) {
        // The three translation lanes.
        for (const s16 v : tv) {
            put16(out.trans, static_cast<u16>(v));
        }

        out.trans.push_back(static_cast<u8>(j));
        out.trans.push_back(0);
        ++out.trans_count;
    }
}

// Lays out a snapshot frame of `jc` joints: the 16-byte header, the streams, the terminator
// word, padded to whole quadwords.
std::vector<u8> snapshot_bytes(const SnapshotStreams& s, std::size_t jc) {
    const std::size_t quat_bytes = 8 * jc;
    const std::size_t qwc = (quat_bytes + 8 * s.scale_count + 8 * s.trans_count + 8) >> 4;
    std::vector<u8> out(16, 0);

    const auto set16 = [&](std::size_t at, u16 v) {
        out[at] = static_cast<u8>(v);
        out[at + 1] = static_cast<u8>(v >> 8);
    };
    set16(6, static_cast<u16>(qwc));
    set16(8, static_cast<u16>(quat_bytes));
    set16(10, static_cast<u16>(s.scale_count));
    set16(12, static_cast<u16>(quat_bytes + 8 * s.scale_count));
    set16(14, static_cast<u16>(s.trans_count));
    out.insert(out.end(), s.quats.begin(), s.quats.end());
    out.insert(out.end(), s.scales.begin(), s.scales.end());
    out.insert(out.end(), s.trans.begin(), s.trans.end());
    const u8 terminator[8] = {1, 0, 0, 0, 0, 0, 0, 0};

    out.insert(out.end(), terminator, terminator + 8);
    out.resize(16 + qwc * 16, 0);

    return out;
}

}  // namespace

// Encodes the interpolated pose of two keys as a single frame in the stored format, so that it
// can be read back as a key. Returns nothing when a needed key is missing.
std::vector<u8> encode_snapshot(
    const MobyAnimClass& anim, const MobyFrame* fa, const MobyFrame* fb, f32 t_f, bool plain
) {
    // Without key A there is no pose to encode.
    if (fa == nullptr) {
        return {};
    }

    const u32 t = ps2::bits(t_f);

    // A second key is needed unless the interpolation point is zero.
    if (t != 0 && fb == nullptr) {
        return {};
    }

    const std::size_t jc = std::min(anim.joint_count, kSnapshotJoints);
    SnapshotRecords rec = snapshot_rest(anim, jc);

    // One key only: no interpolation; two keys: lists of the joints each key touches, then
    // interpolate and re-encode.
    if (t == 0) {
        snapshot_single_key(rec, *fa, jc);
    } else {
        const u32 u = ps2::sub(kOne, t);
        const SnapshotLists lists = snapshot_key_lists(rec, *fa, *fb);

        interpolate_listed(rec, lists.scaled, {0, 1, 1}, u, t);
        interpolate_listed(rec, lists.translated, {2, 3, 2}, u, t);

        // Interpolate the quaternions of every joint.
        for (std::size_t j = 0; j < jc; ++j) {
            rec[j][0] =
                snapshot_quat(quat_bits(fa->quat_at(j)), quat_bits(fb->quat_at(j)), u, t, plain);
        }
    }

    // Encode: quaternions in 1.15 (clamped), scale records where the scale is not 1, translation
    // records where it differs from the rest translation, then the terminator word.
    SnapshotStreams streams;

    // Encode every joint's quaternion, scale and translation.
    for (std::size_t j = 0; j < jc; ++j) {
        encode_joint(streams, rec[j], anim.rest[j], j);
    }

    return snapshot_bytes(streams, jc);
}

}  // namespace openrac::assets::rac1
