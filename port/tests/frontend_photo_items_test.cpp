// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What Ratchet wears and holds in photo mode's poses (frontend/photo_items.cpp).
#include <cmath>
#include <vector>

#include "game/common/frontend/photo_items.h"
#include "tests/check.h"

namespace {
using namespace openrac;
using namespace openrac::frontend;

// A quarter turn about the up axis that ends at (`x`, `y`, `z`).
renderer::Mat4 quarter_turn(float x, float y, float z) {
    return {0, 1, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, x, y, z, 1};
}

// Whether `a` and `b` are the same matrix, but for rounding.
bool same(const renderer::Mat4& a, const renderer::Mat4& b) {
    // Each of the sixteen numbers.
    for (std::size_t i = 0; i < a.size(); ++i) {
        // Past a rounding error at this size.
        if (std::abs(a[i] - b[i]) > 1e-4f) {
            return false;
        }
    }

    return true;
}

// A hero away from the origin with a hip, a head one unit up and a foot one unit down.
photo_items::Posed hero() {
    const std::vector<photo_items::Columns> joints{
        renderer::identity(), renderer::translation({0, 0, 1}), renderer::translation({0, 0, -1})
    };

    return {quarter_turn(100, 50, 10), joints, joints};
}

// A moby on joint `joint` of the hero, with a joint of its own on it and one on joint `second`.
photo_items::Posed item_on(std::size_t joint, std::size_t second) {
    const photo_items::Posed on = hero();
    const renderer::Mat4 matrix = renderer::multiply(on.matrix, on.joints[joint]);
    const auto back = renderer::inverse_affine(on.joints[joint]);

    CHECK(back.has_value());
    const std::vector<photo_items::Columns> joints{
        renderer::identity(),
        renderer::multiply(back.value_or(renderer::identity()), on.joints[second])
    };

    return {matrix, joints, joints};
}

// A helmet goes where the head goes in the new pose, turn and all.
void test_item_follows_its_joint() {
    const photo_items::Posed helmet = item_on(1, 1);
    const auto on = photo_items::find_item(hero(), helmet, {}, {});

    CHECK(on.has_value() && on->joint == 1);
    std::vector<photo_items::Columns> pose = hero().palette;

    pose[1] = quarter_turn(2, 0, 3);
    const auto moves = photo_items::joint_moves(hero().palette, pose);

    const auto drawn =
        photo_items::move_item(on.value_or(photo_items::Item{}), helmet.palette, moves);

    // It sat on the head with no turn of its own, so it is the head's new frame.
    CHECK(same(drawn.place, pose[1]));
    CHECK(same(drawn.palette[1], helmet.palette[1]));
}

// A joint of an item that lies on another joint of the hero moves with that one.
void test_own_joints_follow_theirs() {
    const photo_items::Posed boot = item_on(0, 2);
    const auto on = photo_items::find_item(hero(), boot, {}, {});

    CHECK(on.has_value() && on->on[1] == std::optional<std::size_t>(2));
    std::vector<photo_items::Columns> pose = hero().palette;

    pose[2] = renderer::translation({4, 0, -1});
    const auto moves = photo_items::joint_moves(hero().palette, pose);

    const auto drawn =
        photo_items::move_item(on.value_or(photo_items::Item{}), boot.palette, moves);

    CHECK(same(drawn.place, renderer::identity()));
    CHECK(same(drawn.palette[1], pose[2]));
}

// The lamp on Clank's antenna follows the joint Clank is on.
void test_item_on_a_carrier() {
    photo_items::Posed clank = item_on(0, 0);

    clank.joints[1] = renderer::translation({3, 0, 0});
    const auto on = photo_items::find_item(hero(), clank, {}, {});
    const std::vector<photo_items::Item> carriers{on.value_or(photo_items::Item{})};
    const std::vector<photo_items::Posed> poses{clank};
    const photo_items::Posed lamp{renderer::multiply(clank.matrix, clank.joints[1]), {}, {}};

    CHECK(!photo_items::find_item(hero(), lamp, {}, {}).has_value());
    const auto carried = photo_items::find_item(hero(), lamp, carriers, poses);

    CHECK(carried.has_value() && carried->joint == 0);
}

// A thrown wrench is on no joint, so no pose moves it.
void test_loose_item() {
    const photo_items::Posed thrown{quarter_turn(105, 50, 10), {}, {}};

    CHECK(!photo_items::find_item(hero(), thrown, {}, {}).has_value());
}

// A joint the game drew at no size leaves what is on it in place.
void test_joint_of_no_size() {
    const std::vector<photo_items::Columns> flat{photo_items::Columns{}};
    const std::vector<photo_items::Columns> pose{renderer::translation({1, 2, 3})};

    CHECK(same(photo_items::joint_moves(flat, pose)[0], renderer::identity()));
}
}  // namespace

int main() {
    test_item_follows_its_joint();
    test_own_joints_follow_theirs();
    test_item_on_a_carrier();
    test_loose_item();
    test_joint_of_no_size();

    return test::result();
}
