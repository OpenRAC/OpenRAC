// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), the unit tests of
// crates/rc-formats/src/moby_anim.rs: ISC License, Copyright (c) 2026 ReRAC
// contributors. ReRAC's tests use values of real classes; these use values
// of their own, with the expected results worked out by hand.
//
// Moby animation: frame parsing, playback (advance, hard_cut) and the
// evaluator (quaternion rows, lerp and nlerp, post-scale and the chain).

#include "assets/geometry/moby_animation.h"

#include <cmath>

#include "common/ps2_float.h"
#include "tests/check.h"

using namespace openrac::assets;
using namespace openrac::assets::rac1;
namespace ps2 = openrac::ps2;

namespace {

// The identity rotation in 1.15, w a hair under 1.
constexpr std::array<s16, 4> kQuatIdentity = {0, 0, 0, 0x7fff};

// Returns whether `a` and `b` differ by at most `tolerance`.
bool close(f32 a, f32 b, f32 tolerance) {
    return std::abs(a - b) <= tolerance;
}

// A rotation of `degrees` about y, in 1.15.
std::array<s16, 4> quat_about_y(double degrees) {
    const double half = degrees * 3.14159265358979323846 / 360.0;

    return {
        0,
        static_cast<s16>(std::lround(std::sin(half) * 32768.0)),
        0,
        static_cast<s16>(std::lround(std::cos(half) * 32767.0)),
    };
}

// Returns the 1.15 quaternion as the four floats the evaluator takes.
ps2::V4 quat_v4(const std::array<s16, 4>& q) {
    return {
        ps2::bits(q[0] / 32768.0f),
        ps2::bits(q[1] / 32768.0f),
        ps2::bits(q[2] / 32768.0f),
        ps2::bits(q[3] / 32768.0f),
    };
}

// Returns a frame of the quaternions, scale and translation records given, laid out as on disc.
MobyFrame make_frame(
    const std::vector<std::array<s16, 4>>& quats,
    const std::vector<MobyScaleRecord>& scales,
    const std::vector<MobyTransRecord>& trans,
    f32 rate
) {
    ByteWriter w;

    // The payload starts with the quaternions.
    for (const auto& q : quats) {
        w.put(q);
    }

    // Scale records after the quaternions.
    for (const auto& s : scales) {
        w.put(s);
    }

    const std::size_t trans_offset = w.size();

    // Translation records from the offset the header names.
    for (const auto& t : trans) {
        w.put(t);
    }

    w.pad_to(16);
    MobyFrame f;

    f.header.rate = rate;
    f.header.qwc = static_cast<u16>(w.size() / 16);
    f.header.quat_bytes = static_cast<u16>(quats.size() * 8);
    f.header.scale_count = static_cast<u16>(scales.size());
    f.header.trans_offset = static_cast<u16>(trans_offset);
    f.header.trans_count = static_cast<u16>(trans.size());
    f.quats = quats;
    f.scales = scales;
    f.trans = trans;
    f.payload = w.bytes();

    return f;
}

// Returns a sequence of `frames`, with no loop sound.
MobySequence make_sequence(std::vector<MobyFrame> frames, f32 rate_override = 0) {
    MobySequence s;

    s.header.frame_count = static_cast<u8>(frames.size());
    s.header.loop_sound = 0xff;
    s.header.rate_override = rate_override;
    s.frames = std::move(frames);

    return s;
}

// Returns a class of one joint at the origin with the sequences given.
MobyAnimClass one_joint(std::vector<std::optional<MobySequence>> sequences) {
    MobyAnimClass c;

    c.joint_count = 1;
    c.skeleton = {kIdentityJoint};
    c.rest = {{0, 0, 0}};
    c.parent_word = {0};
    c.sequences = std::move(sequences);

    return c;
}

// Two joints, joint 1 the child of joint 0. Frame 1 post-scales joint 0 by
// 0.75 on z and moves joint 1 to z = 21000.
MobyAnimClass two_joints() {
    MobyAnimClass c;

    c.joint_count = 2;
    JointMatrix s0 = kIdentityJoint;

    s0[3] = {0, 0, -1000, 1};
    JointMatrix s1 = kIdentityJoint;

    s1[3] = {0, 0, -20000, 1};
    c.skeleton = {s0, s1};
    c.rest = {{0, 0, 1000}, {0, 0, 20000}};
    c.parent_word = {0, 0x7000'0000};
    c.sequences.push_back(make_sequence({
        make_frame({kQuatIdentity, kQuatIdentity}, {}, {}, 0.25f),
        make_frame(
            {kQuatIdentity, kQuatIdentity},
            {MobyScaleRecord{{0x1000, 0x1000, 0x0c00}, 0, 0}},
            {MobyTransRecord{{0, 0, 21000}, 1, 0}},
            0.25f
        ),
    }));

    return c;
}

// Checks that a sequence and its frame and trigger are parsed, and that a bad frame pointer is
// refused.
void frames_parse() {
    const MobyFrame f =
        make_frame({kQuatIdentity}, {MobyScaleRecord{{1, 2, 3}, 0, 0x80}}, {}, 0.5f);
    ByteWriter w;

    w.put(f.header);
    w.put_bytes(f.payload);
    // A sequence header at 0x40 whose one frame is at 0.
    std::vector<u8> blob = w.bytes();

    blob.resize(0x40);
    MobySequenceHeader h;

    h.frame_count = 1;
    h.trigger_count = 1;
    ByteWriter seq;

    seq.put(h);
    seq.put<u32>(0);            // the frame pointer
    seq.put<u32>(0x0010'0005);  // a trigger: sound 5 at 1/16 frame 16
    blob.insert(blob.end(), seq.bytes().begin(), seq.bytes().end());
    const MobySequence s = parse_sequence(blob, 0x40);

    CHECK(s.frames.size() == 1 && s.triggers.size() == 1 && s.triggers[0] == 0x0010'0005);
    CHECK(s.frames[0].header.rate == 0.5f);
    CHECK(s.frames[0].scales.size() == 1 && s.frames[0].scales[0].inherited());
    CHECK((s.frames[0].quat_at(0) == kQuatIdentity));
    CHECK((s.frames[0].quat_at(9) == std::array<s16, 4>{}));
    blob[0x40 + 0x1c + 3] = 0x10;  // a frame pointer with its top nibble set
    bool threw = false;

    // A frame pointer past the blob is refused.
    try {
        parse_sequence(blob, 0x40);
    } catch (const AssetError&) {
        threw = true;
    }

    CHECK(threw);
}

// Checks the matrix rows of a rotation about y, and that the identity gives the exact identity.
void quaternion_rows() {
    const auto q = quat_about_y(24.0);
    const auto r = quat_rows(quat_v4(q));
    const f32 c = static_cast<f32>(std::cos(24.0 * 3.14159265358979323846 / 180.0));
    const f32 s = static_cast<f32>(std::sin(24.0 * 3.14159265358979323846 / 180.0));

    // The rows are the matrix as the game stores it, R transposed: row 0 is
    // (cos, 0, sin) for a positive rotation about y.
    CHECK(close(ps2::to_float(r[0][0]), c, 1e-4f) && close(ps2::to_float(r[0][2]), s, 1e-4f));
    CHECK(close(ps2::to_float(r[2][0]), -s, 1e-4f) && close(ps2::to_float(r[2][2]), c, 1e-4f));
    // 0x7fff (0.99997) gives the exact identity.
    const auto id = quat_rows(quat_v4(kQuatIdentity));

    CHECK((id[0] == ps2::V4{ps2::kOne, 0, 0, 0}));
    CHECK((id[1] == ps2::V4{0, ps2::kOne, 0, 0}));
    CHECK((id[2] == ps2::V4{0, 0, ps2::kOne, 0}));
}

// Checks that the normalised lerp keeps unit length and flips to the shorter way round.
void lerp_and_flip() {
    const ps2::V4 a = quat_v4(kQuatIdentity);
    const auto q = quat_about_y(-24.0);
    const ps2::V4 b = quat_v4(q);
    const u32 half = ps2::bits(0.5f);
    // nlerp of a and b is normalised.
    const auto n = ps2::to_floats(nlerp_flip(a, b, half, half));

    CHECK(close(n[0] * n[0] + n[1] * n[1] + n[2] * n[2] + n[3] * n[3], 1.0f, 1e-4f));
    // The same rotation with w negated lies in the other hemisphere: flipped.
    const ps2::V4 b_neg = quat_v4({q[0], static_cast<s16>(-q[1]), q[2], static_cast<s16>(-q[3])});
    const auto flipped = ps2::to_floats(nlerp_flip(b_neg, a, half, half));

    CHECK(flipped[3] < 0 && close(std::abs(flipped[1]), std::abs(n[1]), 1e-4f));
}

// Checks a post-scale on a parent that its child does not see, and the chain of the two joints.
void post_scale_and_chain() {
    const MobyAnimClass c = two_joints();
    AnimState s = AnimState::spawn(c);

    s.frame_a = 1;
    s.frame_b = 1;
    const auto f = evaluate(c, s);

    CHECK(f.size() == 2);
    // Joint 0: P0 = identity at z 1000, post-scaled 0.75 on z; F0 = P0 S0.
    CHECK(close(f[0][2][2], 0.75f, 1e-6f));
    CHECK(close(f[0][3][2], 250.0f, 1e-2f));
    // Joint 1: at 1000 + 21000 before the post-scale, which it does not see.
    CHECK(close(f[1][3][2], 2000.0f, 1e-2f));
    CHECK(f[1][0][0] == 1.0f && f[1][0][1] == 0.0f && f[1][0][2] == 0.0f);
    CHECK(f[1][2][0] == 0.0f && f[1][2][1] == 0.0f && f[1][2][2] == 1.0f);
    // No sequence 0 frame: identity for every joint.
    MobyAnimClass empty = c;

    empty.sequences.clear();
    CHECK((evaluate(empty, s) == std::vector<JointMatrix>(2, kIdentityJoint)));
}

// Checks a cycle of advance: the step each key, the one wrap, the step backwards, and a frozen
// class.
void advance_and_wrap() {
    // 15 keys, rate override 0.125 (8 ticks a key): a cycle is 120 ticks.
    std::vector<MobyFrame> frames;

    frames.reserve(15);

    // Fifteen identity keys.
    for (int i = 0; i < 15; ++i) {
        frames.push_back(make_frame({kQuatIdentity}, {}, {}, 0.125f));
    }

    const MobyAnimClass c = one_joint({make_sequence(frames, 0.125f)});
    AnimState s = AnimState::spawn(c);

    CHECK(s.speed == 1.0f);
    advance(s, c);
    CHECK(s.frame_a == 0 && s.frame_b == 1 && s.t == 0.0f && s.rate == 0.125f && s.flags == 1);
    // The ticks that set the wrap flag.
    std::vector<int> wrap_ticks;

    // One cycle of 120 ticks after the first.
    for (int tick = 2; tick <= 121; ++tick) {
        advance(s, c);

        // The wrap flag.
        if (s.flags & 2) {
            wrap_ticks.push_back(tick);
        }
    }

    // Each wrap comes when B steps past the last key.
    for (const int tick : wrap_ticks) {
        CHECK(tick == 1 + 14 * 8);
    }

    CHECK(s.frame_a == 0 && s.frame_b == 1 && s.t == 0.0f);
    CHECK(wrap_ticks.size() == 1);
    // Backwards from (0 -> 1, t = 0) steps to (14 -> 0).
    s.speed = -1;
    advance(s, c);
    CHECK(s.frame_a == 14 && s.frame_b == 0 && s.flags == 3);
    CHECK(close(s.t, 0.875f, 1e-6f));
    // A class with one one-frame sequence and no loop sound is frozen.
    const MobyAnimClass still =
        one_joint({make_sequence({make_frame({kQuatIdentity}, {}, {}, 1.0f)})});
    const AnimState st = AnimState::spawn(still);

    CHECK(st.speed == 0.0f && st.skip_advance);
}

// Checks that a step that lands a little short of the next key snaps to it, and one further off
// does not.
void snap_window() {
    std::vector<MobyFrame> frames;

    frames.reserve(3);

    // Three identity keys at rate 0.3.
    for (int i = 0; i < 3; ++i) {
        frames.push_back(make_frame({kQuatIdentity}, {}, {}, 0.3f));
    }

    const MobyAnimClass c = one_joint({make_sequence(frames)});
    // t' = 0.9975 is in the snap window: one key step, t = 0.
    AnimState s;

    s.frame_b = 1;
    s.t = 0.6975f;
    s.rate = 0.3f;
    advance(s, c);
    CHECK(s.frame_a == 1 && s.frame_b == 2 && s.t == 0.0f);
    AnimState below;

    below.frame_b = 1;
    below.t = 0.6f;
    below.rate = 0.3f;
    advance(below, c);
    CHECK(below.frame_a == 0 && below.flags == 0);
}

// Checks how the post-scale list of key B is joined to key A's.
void post_scale_lists() {
    using V = std::vector<u8>;
    CHECK((post_scale_list(V{0, 1, 2}, V{0, 1, 2}) == V{0, 1, 2}));
    CHECK((post_scale_list(V{0, 1}, V{2, 3}) == V{0, 1, 2, 3}));
    // B lists 0 again: what followed it in A is cut off.
    CHECK((post_scale_list(V{0, 1, 3}, V{0, 2}) == V{0, 2}));
    CHECK((post_scale_list(V{1, 0}, V{0, 1}) == V{1}));
    CHECK((post_scale_list(V{4, 5}, V{}) == V{4, 5}));
    CHECK((post_scale_list(V{}, V{7}) == V{7}));
}

// Checks a hard cut into a sequence, past its end, and into one that does not exist.
void hard_cuts() {
    MobyAnimClass c = two_joints();

    c.sequences.push_back(make_sequence({
        make_frame({kQuatIdentity, kQuatIdentity}, {}, {}, 0.5f),
        make_frame({kQuatIdentity, kQuatIdentity}, {}, {}, 0.5f),
        make_frame(
            {quat_about_y(24.0), kQuatIdentity}, {}, {MobyTransRecord{{0, 0, 21000}, 1, 0}}, 0.75f
        ),
    }));
    AnimState s = AnimState::spawn(c);

    s.t = 0.3f;
    s.flags = 3;
    CHECK(hard_cut(s, c, 1, 0));
    CHECK(s.seq_a == 1 && s.frame_a == 0 && s.seq_b == 1 && s.frame_b == 1);
    CHECK(s.rate == 0.5f && s.t == 0.3f && s.flags == 1);
    // Past the end: A the last key, B clamped to it (no wrap).
    CHECK(hard_cut(s, c, 1, 7));
    CHECK(s.frame_a == 2 && s.frame_b == 2 && s.rate == 0.75f);
    CHECK(!hard_cut(s, c, 5, 0));
}

// Checks that a layer of records over key `a` of class `c` moves only the joint it names, by its
// weight.
void check_record_layers(const MobyAnimClass& c, const MobyFrame& a) {
    // A layer of records (Going Commando's) moves only the joint it names, by its weight.
    PoseLayer layer;

    layer.weight = 1.0f;
    PoseRecord record;

    record.joint = 1;
    record.quat = quat_v4(kQuatIdentity);
    record.scale = {ps2::bits(1.0f), ps2::bits(1.0f), ps2::bits(1.0f), 0};
    record.trans = {ps2::bits(50.0f), ps2::bits(60.0f), ps2::bits(70.0f), 0};
    layer.records.push_back(record);
    const std::vector<PoseLayer> layers{layer};
    const std::vector<JointMatrix> plain = evaluate_keys(c, &a, nullptr, 0.0f, true);
    const std::vector<JointMatrix> moved = evaluate_keys(c, &a, nullptr, 0.0f, true, {}, layers);

    CHECK(plain[0] == moved[0] && plain[1] != moved[1]);
    PoseLayer off = layer;

    off.weight = 0.0f;
    const std::vector<PoseLayer> none{off};

    CHECK((evaluate_keys(c, &a, nullptr, 0.0f, true, {}, none) == plain));
}

// Checks that a joint evaluated without the ones nobody asked for is the same as with them all.
void check_wanted_joints(const MobyAnimClass& c, const MobyFrame& a, const MobyFrame& b) {
    const std::vector<JointMatrix> all = evaluate_keys(c, &a, &b, 0.5f, true);
    const std::vector<u8> root{1, 0};
    const std::vector<u8> child{0, 1};
    const std::vector<JointMatrix> first = evaluate_keys(c, &a, &b, 0.5f, true, {}, {}, root);

    CHECK(first[0] == all[0] && first[1] == kIdentityJoint && all[1] != kIdentityJoint);
    // The parent comes along with its child.
    CHECK((evaluate_keys(c, &a, &b, 0.5f, true, {}, {}, child) == all));
}

// The keys as a live moby points at them (+0x68 / +0x6c): read with parse_frame from where they
// lie, then evaluated as MobyAnimEval takes them; the same palette as from the state.
void keys_from_memory() {
    const MobyAnimClass c = two_joints();
    const auto& sequence = c.sequences[0];

    CHECK(sequence.has_value());

    // The rest reads the sequence's frames, which are there only with the sequence.
    if (!sequence) {
        return;
    }

    ByteWriter w;

    w.put_bytes(std::vector<u8>(0x30, 0xEE));  // whatever lies before

    // The two frames, back to back as in memory.
    for (const MobyFrame& f : sequence->frames) {
        w.put(f.header);
        w.put_bytes(f.payload);
    }

    const std::vector<u8> memory = w.bytes();
    const MobyFrame a = parse_frame(memory, 0x30);

    const MobyFrame b = parse_frame(memory, 0x30 + 0x10 + sequence->frames[0].payload.size());

    CHECK(a.header.rate == 0.25f && b.trans.size() == 1 && b.scales.size() == 1);
    AnimState s = AnimState::spawn(c);

    s.frame_b = 1;
    s.t = 0.5f;
    CHECK((evaluate_keys(c, &a, &b, 0.5f, true) == evaluate(c, s)));
    // t = 0: key A alone, B not read.
    s.t = 0.0f;
    CHECK((evaluate_keys(c, &a, nullptr, 0.0f, true) == evaluate(c, s)));
    // A key it needs missing: identity.
    CHECK(
        (evaluate_keys(c, &a, nullptr, 0.5f, true) == std::vector<JointMatrix>(2, kIdentityJoint))
    );
    check_record_layers(c, a);
    check_wanted_joints(c, a, b);
}

// The tests below pin today's behaviour of post_scale_list, advance, evaluate_keys and
// encode_snapshot before a refactor splits them; their expected values come from a run of today's
// code.

// A joint key B lists twice is linked once.
void test_a_joint_b_lists_twice_is_linked_once() {
    using V = std::vector<u8>;
    CHECK((post_scale_list(V{}, V{3, 3}) == V{3}));
    CHECK((post_scale_list(V{1}, V{3, 4, 3}) == V{1, 3, 4}));
}

// Three keys at rate 0.5; the sequence header says three frames, `frames` of them exist.
MobyAnimClass three_keys(std::size_t frames) {
    std::vector<MobyFrame> f;

    f.reserve(frames);

    // Every key has the same identity pose and rate.
    for (std::size_t i = 0; i < frames; ++i) {
        f.push_back(make_frame({kQuatIdentity}, {}, {}, 0.5f));
    }

    MobySequence s = make_sequence(f);

    s.header.frame_count = 3;
    s.header.trigger_count = 4;

    return one_joint({s});
}

// A zero rate or a zero speed stops the tick with the flags cleared, and a missing next sequence
// stops it when it would step.
void test_advance_stops_on_a_zero_rate_speed_or_missing_sequence() {
    const MobyAnimClass c = three_keys(3);
    AnimState paused;

    paused.rate = 0;
    paused.flags = 3;
    CHECK(!advance(paused, c) && paused.flags == 0);
    AnimState frozen;

    frozen.speed = 0;
    frozen.t = 0.25f;
    CHECK(!advance(frozen, c) && frozen.t == 0.25f);
    AnimState missing;

    missing.seq_b = 5;
    missing.t = 0.75f;
    missing.rate = 0.5f;
    CHECK(!advance(missing, c));
}

// A transition adds the rate whatever the speed, and stepping takes key A into the new sequence
// with its trigger count.
void test_a_transition_steps_into_the_new_sequence() {
    MobyAnimClass c = three_keys(3);

    c.sequences.push_back(c.sequences[0]);
    AnimState s;

    s.seq_b = 1;
    s.frame_b = 1;
    s.speed = -1;
    s.t = 0.75f;
    s.rate = 0.5f;
    CHECK(advance(s, c));
    CHECK(s.seq_a == 1 && s.frame_a == 1 && s.frame_b == 2 && s.trigger_count == 4);
    CHECK(s.t == 0.25f && s.flags == 1);
}

// A key frame the sequence header counts but the class lacks has no rate, so a step onto it
// fails, forward or back.
void test_a_step_onto_a_missing_frame_fails() {
    const MobyAnimClass c = three_keys(2);
    AnimState forward;

    forward.frame_a = 1;
    forward.frame_b = 2;
    forward.t = 0.75f;
    forward.rate = 0.5f;
    CHECK(!advance(forward, c) && forward.frame_a == 1);
    AnimState back;

    back.frame_b = 1;
    back.speed = -1;
    back.t = 0.25f;
    back.rate = 0.5f;
    CHECK(!advance(back, c));
}

// A step that leaves t past a key steps again, forward and back, without wrapping when it stays
// inside the sequence.
void test_a_large_step_crosses_several_keys() {
    const MobyAnimClass c = three_keys(3);
    AnimState forward;

    forward.speed = 5;
    forward.rate = 0.5f;
    CHECK(advance(forward, c));
    CHECK(forward.frame_a == 1 && forward.frame_b == 2 && forward.flags == 1);
    CHECK(forward.t == 0.5f);
    AnimState back;

    back.frame_a = 2;
    back.frame_b = 0;
    back.speed = -5;
    back.t = 0.5f;
    back.rate = 0.5f;
    CHECK(advance(back, c));
    CHECK(back.frame_a == 0 && back.frame_b == 1 && back.flags == 1 && back.t == 0.0f);
}

// A frame of quaternions `quats` with an inherited scale of 0.5 on z for joint 0 and a move of
// joint 1 to z = 30000, plus records for joints -1 and 9, which are not joints.
MobyFrame frame_with_records(const std::vector<std::array<s16, 4>>& quats, u8 scale_flags) {
    return make_frame(
        quats,
        {MobyScaleRecord{{0x1000, 0x1000, 0x0800}, 0, scale_flags},
         MobyScaleRecord{{0x1000, 0x1000, 0x0800}, 9, 0x80}},
        {MobyTransRecord{{0, 0, 30000}, 1, 0},
         MobyTransRecord{{0, 0, 5}, 0xff, 0},
         MobyTransRecord{{0, 0, 5}, 9, 0}},
        0.25f
    );
}

// A class without joints evaluates to one identity; an inherited scale shapes the joint and its
// child, and records for joints that do not exist are ignored.
void test_evaluate_keys_takes_inherited_scales_and_skips_non_joints() {
    MobyAnimClass none = two_joints();

    none.joint_count = 0;
    const MobyFrame a = frame_with_records({kQuatIdentity, kQuatIdentity}, 0x80);

    CHECK((evaluate_keys(none, &a, &a, 0.5f, true) == std::vector<JointMatrix>{kIdentityJoint}));
    CHECK(
        (evaluate_keys(two_joints(), nullptr, &a, 0.0f, true)
         == std::vector<JointMatrix>(2, kIdentityJoint))
    );

    const auto one = evaluate_keys(two_joints(), &a, &a, 0.0f, true);

    CHECK(one.size() == 2);

    // Only a palette of both joints can be read.
    if (one.size() == 2) {
        CHECK(close(one[0][2][2], 0.5f, 1e-6f) && close(one[0][3][2], 500.0f, 1e-2f));
        CHECK(close(one[1][2][2], 0.5f, 1e-6f) && close(one[1][3][2], 6000.0f, 1e-2f));
    }
}

// Two keys interpolate the inherited scale and the translation each key sets; the normalised lerp
// of two identity keys stays the identity.
void test_evaluate_keys_interpolates_two_keys() {
    const MobyFrame a = frame_with_records({kQuatIdentity, kQuatIdentity}, 0x80);
    const MobyFrame b = make_frame({kQuatIdentity, kQuatIdentity}, {}, {}, 0.25f);
    const auto half = evaluate_keys(two_joints(), &a, &b, 0.5f, false);

    CHECK(half.size() == 2);

    // Only a palette of both joints can be read.
    if (half.size() == 2) {
        CHECK(close(half[0][2][2], 0.75f, 1e-6f) && close(half[0][3][2], 250.0f, 1e-2f));
        CHECK(close(half[1][3][2], 4750.0f, 1e-2f));
        CHECK(close(half[1][0][0], 1.0f, 1e-6f));
    }

    const auto mirrored = evaluate_keys(two_joints(), &b, &a, 0.5f, false);

    CHECK(mirrored.size() == 2 && mirrored == half);
}

// A record layer skips a joint past the skeleton and blends a scale that is not 1 into the joint.
void test_a_record_layer_blends_a_scale_and_skips_non_joints() {
    const MobyAnimClass c = two_joints();
    const MobyFrame a = make_frame({kQuatIdentity, kQuatIdentity}, {}, {}, 0.25f);
    PoseRecord far;

    far.joint = 7;
    PoseRecord scaled;

    scaled.joint = 0;
    scaled.quat = quat_v4(kQuatIdentity);
    scaled.scale = {ps2::bits(1.0f), ps2::bits(1.0f), ps2::bits(0.5f), 0};
    scaled.trans = {0, 0, ps2::bits(1000.0f), 0};
    PoseLayer layer;

    layer.weight = 1.0f;
    layer.records = {far, scaled};
    const std::vector<PoseLayer> layers{layer};
    const auto m = evaluate_keys(c, &a, nullptr, 0.0f, true, {}, layers);

    CHECK(m.size() == 2);

    // Only a palette of both joints can be read.
    if (m.size() == 2) {
        CHECK(close(m[0][2][2], 0.5f, 1e-6f) && close(m[0][3][2], 500.0f, 1e-2f));
    }
}

// A keyed layer blends its own pose (keys A and B, their inherited scales and translations) into
// the joints it lists; one without key A, without a needed key B, or with no weight is skipped.
void test_a_keyed_layer_blends_its_own_keys() {
    const MobyAnimClass c = two_joints();
    const MobyFrame base = make_frame({kQuatIdentity, kQuatIdentity}, {}, {}, 0.25f);
    const MobyFrame a = frame_with_records({kQuatIdentity, kQuatIdentity}, 0x80);

    const MobyFrame b = make_frame(
        {kQuatIdentity, kQuatIdentity},
        {MobyScaleRecord{{0x1000, 0x1000, 0x1000}, 0, 0x80}},
        {MobyTransRecord{{0, 0, 10000}, 1, 0}},
        0.25f
    );
    const auto plain = evaluate_keys(c, &base, nullptr, 0.0f, true);
    PoseLayer layer;

    layer.joints = {0, 1, 9};
    layer.a = &a;
    layer.b = &b;
    layer.t = 0.5f;
    layer.weight = 1.0f;
    const auto blended = evaluate_keys(c, &base, nullptr, 0.0f, true, {}, std::vector{layer});

    CHECK(blended.size() == 2);

    // Only a palette of both joints can be read.
    if (blended.size() == 2) {
        CHECK(close(blended[0][2][2], 0.75f, 1e-6f) && close(blended[1][3][2], 1000.0f, 1e-2f));
    }

    PoseLayer only_b = layer;

    only_b.a = &b;
    only_b.b = &a;
    only_b.plain = true;
    const auto swapped = evaluate_keys(c, &base, nullptr, 0.0f, true, {}, std::vector{only_b});

    CHECK(swapped.size() == 2 && close(swapped[0][2][2], 0.75f, 1e-6f));
    PoseLayer no_a = layer;

    no_a.a = nullptr;
    PoseLayer no_b = layer;

    no_b.b = nullptr;
    PoseLayer at_a = layer;

    at_a.t = 0.0f;
    at_a.b = nullptr;
    CHECK((evaluate_keys(c, &base, nullptr, 0.0f, true, {}, std::vector{no_a}) == plain));
    CHECK((evaluate_keys(c, &base, nullptr, 0.0f, true, {}, std::vector{no_b}) == plain));
    const auto one_key = evaluate_keys(c, &base, nullptr, 0.0f, true, {}, std::vector{at_a});

    CHECK(one_key.size() == 2 && close(one_key[0][2][2], 0.5f, 1e-6f));
}

// Mode 0 modifiers compose rotation, scale and translation with the pose; other modes blend toward
// the node by its weight; a modifier for a joint past the skeleton is ignored.
void test_joint_modifiers_compose_or_blend() {
    const MobyAnimClass c = two_joints();
    const MobyFrame a = make_frame({kQuatIdentity, kQuatIdentity}, {}, {}, 0.25f);
    const auto plain = evaluate_keys(c, &a, nullptr, 0.0f, true);
    JointModifier far;

    far.joint = 9;
    CHECK((evaluate_keys(c, &a, nullptr, 0.0f, true, std::vector{far}) == plain));

    JointModifier compose;

    compose.joint = 0;
    compose.scale = {1.0f, 1.0f, 2.0f};
    compose.trans = {0, 0, 100};
    const auto composed = evaluate_keys(c, &a, nullptr, 0.0f, true, std::vector{compose});

    CHECK(composed.size() == 2);

    // Only a palette of both joints can be read.
    if (composed.size() == 2) {
        CHECK(close(composed[0][2][2], 2.0f, 1e-6f) && close(composed[0][3][2], -900.0f, 1e-2f));
    }

    JointModifier blend;

    blend.joint = 1;
    blend.mode = 1;
    blend.weight = 0.5f;
    blend.quat = {0.0f, 0.0f, 0.0f, -1.0f};
    blend.trans = {0, 0, 0};
    const auto blended = evaluate_keys(c, &a, nullptr, 0.0f, true, std::vector{blend});

    CHECK(blended.size() == 2);

    // Only a palette of both joints can be read.
    if (blended.size() == 2) {
        CHECK(close(blended[1][3][2], -9000.0f, 1e-2f) && close(blended[1][0][0], 1.0f, 1e-4f));
    }
}

// Decodes a snapshot as a key.
MobyFrame snapshot_frame(const std::vector<u8>& bytes) {
    return parse_frame(bytes, 0);
}

// Without key A, or without key B when t is not 0, there is no snapshot.
void test_a_snapshot_needs_its_keys() {
    const MobyAnimClass c = two_joints();
    const auto& sequence = c.sequences[0];

    CHECK(sequence.has_value());

    // The rest reads the sequence's frames, which are there only with the sequence.
    if (!sequence) {
        return;
    }

    const MobyFrame& a = sequence->frames[1];

    CHECK(encode_snapshot(c, nullptr, &a, 0.0f, true).empty());
    CHECK(encode_snapshot(c, &a, nullptr, 0.5f, true).empty());
}

// One key re-encodes as itself: the identity quaternions, its scale record with the flag turned
// back, and its translation record; the size is whole quadwords.
void test_a_one_key_snapshot_re_encodes_the_key() {
    const MobyAnimClass c = two_joints();
    const auto& sequence = c.sequences[0];

    CHECK(sequence.has_value());

    // The rest reads the sequence's frames, which are there only with the sequence.
    if (!sequence) {
        return;
    }

    const MobyFrame& a = sequence->frames[1];
    const auto bytes = encode_snapshot(c, &a, nullptr, 0.0f, true);

    CHECK(bytes.size() % 16 == 0 && bytes.size() >= 16);
    const MobyFrame f = snapshot_frame(bytes);

    CHECK((f.quat_at(0) == kQuatIdentity) && (f.quat_at(1) == kQuatIdentity));
    CHECK((f.scales == std::vector<MobyScaleRecord>{{{0x1000, 0x1000, 0x0c00}, 0, 0}}));
    CHECK((f.trans == std::vector<MobyTransRecord>{{{0, 0, 21000}, 1, 0}}));
    const MobyFrame inherited = frame_with_records({kQuatIdentity, kQuatIdentity}, 0x80);
    const MobyFrame g = snapshot_frame(encode_snapshot(c, &inherited, nullptr, 0.0f, true));

    CHECK(!g.scales.empty() && g.scales[0].inherited());
}

// Two keys interpolate the scales and translations either lists, once per joint, and the
// quaternions plainly or by the normalised lerp, which flips to the shorter way round.
void test_a_two_key_snapshot_interpolates() {
    const MobyAnimClass c = two_joints();
    const auto& sequence = c.sequences[0];

    CHECK(sequence.has_value());

    // The rest reads the sequence's frames, which are there only with the sequence.
    if (!sequence) {
        return;
    }

    const MobyFrame& rest = sequence->frames[0];
    const MobyFrame& moved = sequence->frames[1];
    const MobyFrame half = snapshot_frame(encode_snapshot(c, &rest, &moved, 0.5f, true));

    CHECK((half.scales == std::vector<MobyScaleRecord>{{{0x1000, 0x1000, 0x0e00}, 0, 0}}));
    CHECK((half.trans == std::vector<MobyTransRecord>{{{0, 0, 20500}, 1, 0}}));
    const MobyFrame both = snapshot_frame(encode_snapshot(c, &moved, &moved, 0.5f, false));

    CHECK(both.scales.size() == 1 && both.trans.size() == 1);
    CHECK(both.trans.size() == 1 && both.trans[0].trans[2] == 21000);

    const MobyFrame up = make_frame({kQuatIdentity, kQuatIdentity}, {}, {}, 0.25f);
    const MobyFrame down = make_frame({{0, 0, 0, -0x7fff}, kQuatIdentity}, {}, {}, 0.25f);
    const MobyFrame flipped = snapshot_frame(encode_snapshot(c, &up, &down, 0.25f, false));

    CHECK((flipped.quat_at(0) == std::array<s16, 4>{0, 0, 0, 0x7fff}));
    const MobyFrame lerped = snapshot_frame(encode_snapshot(c, &up, &down, 0.25f, true));

    CHECK((lerped.quat_at(0) == std::array<s16, 4>{0, 0, 0, 0x3fff}));
}

}  // namespace

// Runs each check; the exit code is 1 when any of them failed.
int main() {
    frames_parse();
    quaternion_rows();
    lerp_and_flip();
    post_scale_and_chain();
    advance_and_wrap();
    snap_window();
    post_scale_lists();
    hard_cuts();
    keys_from_memory();
    test_a_joint_b_lists_twice_is_linked_once();
    test_advance_stops_on_a_zero_rate_speed_or_missing_sequence();
    test_a_transition_steps_into_the_new_sequence();
    test_a_step_onto_a_missing_frame_fails();
    test_a_large_step_crosses_several_keys();
    test_evaluate_keys_takes_inherited_scales_and_skips_non_joints();
    test_evaluate_keys_interpolates_two_keys();
    test_a_record_layer_blends_a_scale_and_skips_non_joints();
    test_a_keyed_layer_blends_its_own_keys();
    test_joint_modifiers_compose_or_blend();
    test_a_snapshot_needs_its_keys();
    test_a_one_key_snapshot_re_encodes_the_key();
    test_a_two_key_snapshot_interpolates();

    return openrac::test::result();
}
