// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The on-screen pad (platform/touch_pad.h): fingers on its controls, as SDL reports them, become
// the pad's buttons, its stick and the camera; the player resizes and moves the controls.

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "check.h"
#include "platform/touch_actions.h"
#include "platform/touch_pad.h"

namespace {

using namespace openrac::platform;

// Returns the first of `touch`'s controls of `kind`, and of `button` when it is a button; the
// first control, with a message, when there is none.
const TouchControl& control(
    const TouchPad& touch, TouchControl::Kind kind, Button button = Button::Cross
) {
    // Each control in its order; the first that matches is the one.
    for (const TouchControl& c : touch.controls()) {
        // A button must also be the button asked for; other kinds match by kind alone.
        if (c.kind == kind && (kind != TouchControl::Kind::Button || c.button == button)) {
            return c;
        }
    }

    std::fprintf(stderr, "no such control\n");

    return touch.controls()[0];
}

// Returns the pad `touch` makes of the fingers it holds.
Pad read(const TouchPad& touch) {
    Pad pad;

    touch.apply(pad);
    return pad;
}

// Returns the control that plays the action `id`, or null when none does.
const TouchControl* action(const TouchPad& touch, std::string_view id) {
    // Each control in its order; the first that matches is the one.
    for (const TouchControl& c : touch.controls()) {
        // This control plays the action asked for.
        if (c.action == id) {
            return &c;
        }
    }

    return nullptr;
}

// Returns an action `id`, drawn with the icon of the same name, that presses `press` at `size`.
TouchAction act(std::string id, std::uint16_t press, TouchSize size = TouchSize::Medium) {
    TouchAction a;

    a.icon = id;
    a.id = std::move(id);
    a.press = press;
    a.size = size;

    return a;
}

// Returns the pad's bit of button `b`.
constexpr std::uint16_t bit(Button b) {
    return static_cast<std::uint16_t>(b);
}

// Checks that a combination presses its first button at once and the second a moment later,
// also for a tap quicker than the delay.
void check_arc_combination(TouchPad& touch) {
    // A combination: its first button at once, the second a moment later, both while held.
    const TouchControl* dash = action(touch, "dash");

    CHECK(dash != nullptr);
    touch.idle(1000);
    touch.finger_down(2, dash->x, dash->y);
    touch.idle(1016);
    CHECK(read(touch).held(Button::R1) && !read(touch).held(Button::Cross));
    touch.idle(1016 + TouchPad::kThenDelayMs);
    CHECK(read(touch).held(Button::R1) && read(touch).held(Button::Cross));
    touch.finger_up(2);
    touch.idle(1100);
    CHECK(!read(touch).held(Button::R1) && !read(touch).held(Button::Cross));
    // A tap quicker than the delay still plays the whole combination, then lets go.
    touch.idle(2000);
    touch.finger_down(4, dash->x, dash->y);
    touch.finger_up(4);
    touch.idle(2016);
    CHECK(read(touch).held(Button::R1) && !read(touch).held(Button::Cross));
    touch.idle(2000 + TouchPad::kThenDelayMs);
    CHECK(read(touch).held(Button::R1) && read(touch).held(Button::Cross));
    touch.idle(2000 + TouchPad::kThenDelayMs + TouchPad::kThenHoldMs);
    CHECK(!read(touch).held(Button::R1) && !read(touch).held(Button::Cross));
}

// Checks that a hint brings its button up, and that a change of context waits for a held button
// and keeps a thumb on the stick, with `foot` the on-foot actions.
void check_arc_context_changes(TouchPad& touch, const std::vector<TouchAction>& foot) {
    // A hint brings its button up; with no finger on a button the change is at once.
    touch.set_actions(foot, {"swing_target"});
    CHECK(!touch.actions_waiting() && action(touch, "swing") != nullptr);

    // Another context while a finger holds a button: the old set stays until it lifts.
    const TouchControl* jump = action(touch, "jump");

    touch.finger_down(3, jump->x, jump->y);
    touch.set_actions({act("boost", bit(Button::Cross), TouchSize::Large)});
    CHECK(touch.actions_waiting() && action(touch, "jump") != nullptr);
    CHECK(read(touch).held(Button::Cross));
    touch.finger_up(3);
    CHECK(
        !touch.actions_waiting() && action(touch, "jump") == nullptr
        && action(touch, "boost") != nullptr
    );

    // A thumb on the stick keeps it through a change, where it is.
    const TouchControl stick = touch.controls()[0];

    CHECK(stick.kind == TouchControl::Kind::LeftStick);
    touch.finger_down(4, stick.x, stick.y);
    touch.finger_move(4, stick.x + 0.3f, stick.y);
    touch.set_actions(foot);
    CHECK(action(touch, "jump") != nullptr && read(touch).left_x == 0xFF);
    touch.finger_up(4);
}

// Checks that a toggle holds its button between taps, lets go when its set goes, and that the
// places beside the stick are given in order; leaves `look` and `strafe` shown.
void check_arc_toggle_and_places(TouchPad& touch) {
    // A toggle: a tap holds it, another lets go.
    TouchAction look = act("look", bit(Button::L1), TouchSize::Small);

    look.side = TouchSide::Left;
    look.toggle = true;
    touch.set_actions({look});
    const TouchControl* l = action(touch, "look");

    CHECK(l != nullptr && l->x < 0.5f);
    touch.finger_down(5, l->x, l->y);
    touch.finger_up(5);
    CHECK(
        read(touch).held(Button::L1)
        && touch.toggled(static_cast<std::size_t>(l - touch.controls().data()))
    );
    touch.finger_down(5, l->x, l->y);
    touch.finger_up(5);
    CHECK(!read(touch).held(Button::L1));

    // A set without the toggle (a menu, a load) lets it go: it is off when the set comes back.
    touch.finger_down(5, l->x, l->y);
    touch.finger_up(5);
    CHECK(read(touch).held(Button::L1));
    touch.set_actions({act("ok", bit(Button::Cross), TouchSize::Large)});
    CHECK(!read(touch).held(Button::L1));
    touch.set_actions({look});
    CHECK(!read(touch).held(Button::L1));

    // Beside the stick an own place first: strafe takes the lowest, look the next free.
    TouchAction strafe = act("strafe", bit(Button::L2), TouchSize::Small);

    strafe.side = TouchSide::Left;
    strafe.at = 0;
    touch.set_actions({look, strafe});
    CHECK(action(touch, "strafe")->group == TouchGroup::Left0);
    CHECK(action(touch, "look")->group == TouchGroup::Left1);
}

// The Arc style: the game's actions as buttons, in the corner first, changing with its context.
void test_arc_style() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    std::vector<TouchAction> foot = {
        act("jump", bit(Button::Cross), TouchSize::Large),
        act("fire", bit(Button::Circle)),
        act("dash", bit(Button::R1), TouchSize::Small),
    };
    foot[2].then = bit(Button::Cross);
    TouchAction swing = act("swing", bit(Button::Circle));

    swing.when = "swing_target";
    swing.side = TouchSide::Hint;
    foot.push_back(swing);
    touch.set_actions(foot);
    CHECK(action(touch, "jump") == nullptr);  // the Classic style shows the DualShock's buttons
    touch.set_style(TouchStyle::Arc);
    const TouchControl* jump = action(touch, "jump");
    const TouchControl* fire = action(touch, "fire");

    CHECK(jump != nullptr && fire != nullptr && action(touch, "swing") == nullptr);
    // The first and largest in the corner, at the lower right.
    CHECK(jump->x > fire->x && jump->radius > fire->radius && jump->y > 0.6f);
    CHECK(read(touch).buttons == Pad{}.buttons);
    touch.finger_down(1, jump->x, jump->y);
    CHECK(read(touch).held(Button::Cross) && !read(touch).held(Button::Circle));
    touch.finger_up(1);

    check_arc_combination(touch);
    check_arc_context_changes(touch, foot);
    check_arc_toggle_and_places(touch);

    // Back to the Classic style: the DualShock's buttons again.
    touch.set_style(TouchStyle::Classic);
    CHECK(action(touch, "look") == nullptr && touch.controls().size() == 16);
}

// The sets, as the game's files and mods write them.
void test_action_sets() {
    TouchActionSets sets;
    std::string error;

    CHECK(sets.read(
        R"({"contexts": {
        "base": {"actions": [{"id": "map", "icon": "map", "press": ["select"], "side": "top"}]},
        "foot": {"extends": "base", "actions": [
            {"id": "jump", "icon": "jump", "press": ["cross"], "size": "large"},
            {"id": "dash", "icon": "dash", "press": ["r1"], "then": ["cross"], "size": "small"}]}}})",
        "game",
        error
    ));
    std::vector<TouchAction> foot = sets.actions("foot");

    CHECK(foot.size() == 3 && foot[0].id == "map" && foot[0].side == TouchSide::Top);
    CHECK(foot[1].press == bit(Button::Cross) && foot[1].size == TouchSize::Large);
    CHECK(foot[2].press == bit(Button::R1) && foot[2].then == bit(Button::Cross));
    // A mod adds a button and changes another; a bad set changes nothing.
    CHECK(sets.read(
        R"({"contexts": {"foot": {"actions": [
            {"id": "board", "icon": "board", "press": ["up"]},
            {"id": "jump", "icon": "jump", "press": ["cross"], "size": "medium"}]}}})",
        "mod",
        error
    ));
    foot = sets.actions("foot");
    CHECK(foot.size() == 4 && foot[1].size == TouchSize::Medium && foot[3].id == "board");
    CHECK(!sets.read(
        R"({"contexts": {"foot": {"actions": [{"id": "x", "icon": "x", "press": ["z"]}]}}})",
        "bad",
        error
    ));
    CHECK(error.find("no button") != std::string::npos);
    CHECK(sets.actions("foot").size() == 4);
    // A context of its own, replacing.
    CHECK(sets.read(
        R"({"contexts": {"foot": {"replace": true, "actions": [
            {"id": "x", "icon": "x", "press": ["cross"]}]}}})",
        "mod2",
        error
    ));
    CHECK(sets.actions("foot").size() == 1 && sets.actions("nothing").empty());
    // A loop of extends ends.
    CHECK(sets.read(
        R"({"contexts": {"a": {"extends": "b", "actions": []}, "b": {"extends": "a", "actions": []}}})",
        "loop",
        error
    ));
    CHECK(sets.actions("a").empty());
    // A menu's d-pad and a steering action, taken by the contexts that extend them.
    CHECK(sets.read(
        R"({"contexts": {"menu": {"dpad": true, "actions": [
            {"id": "quick", "icon": "quick", "press": ["triangle"], "stick": true}]},
            "vendor": {"extends": "menu", "actions": []}}})",
        "menus",
        error
    ));
    CHECK(sets.dpad("menu") && sets.dpad("vendor") && !sets.dpad("a") && !sets.dpad("nothing"));
    CHECK(sets.actions("vendor").size() == 1 && sets.actions("vendor")[0].stick);
}

// A finger held on a "stick" action pushes the left stick the way it slides, and keeps the action
// held off its button; a menu's context shows the d-pad in the stick's place.
void test_steer_and_dpad() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_style(TouchStyle::Arc);
    TouchAction quick = act("quick", bit(Button::Triangle));

    quick.stick = true;
    touch.set_actions({act("jump", bit(Button::Cross), TouchSize::Large), quick});
    const TouchControl* q = action(touch, "quick");

    CHECK(q != nullptr && q->stick);
    touch.finger_down(1, q->x, q->y);
    Pad pad = read(touch);

    CHECK(pad.held(Button::Triangle) && pad.left_x == Pad{}.left_x && pad.left_y == Pad{}.left_y);
    // Slid left, far off the button: still held, the stick all the way left.
    touch.finger_move(1, q->x - 0.2f, q->y);
    pad = read(touch);
    CHECK(pad.held(Button::Triangle) && pad.left_x < 0x20 && pad.left_y == Pad{}.left_y);
    // The set waits for it to lift, as for any finger on a button.
    touch.set_actions({act("ok", bit(Button::Cross), TouchSize::Large)}, {}, true);
    CHECK(touch.actions_waiting());
    touch.finger_up(1);
    CHECK(!touch.actions_waiting() && !read(touch).held(Button::Triangle));
    // The d-pad: no stick, four arms where it was.
    bool stick = false;

    // Any left stick among the controls means the stick is still there.
    for (const TouchControl& c : touch.controls()) {
        stick = stick || c.kind == TouchControl::Kind::LeftStick;
    }

    CHECK(!stick);
    const TouchControl& up = control(touch, TouchControl::Kind::Button, Button::Up);
    const TouchControl& down = control(touch, TouchControl::Kind::Button, Button::Down);

    CHECK(up.group == TouchGroup::Stick && up.y < down.y && up.x < 0.5f);
    touch.finger_down(2, up.x, up.y);
    CHECK(read(touch).held(Button::Up) && !read(touch).held(Button::Down));
    touch.finger_up(2);
    // Back in play: the stick again.
    touch.set_actions({act("jump", bit(Button::Cross), TouchSize::Large)});
    CHECK(touch.controls()[0].kind == TouchControl::Kind::LeftStick);
}

// A "press triangle" prompt's button stands in for quick select while its hint is up.
void test_stand_in() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_style(TouchStyle::Arc);
    TouchAction quick = act("quick", bit(Button::Triangle));

    quick.stick = true;
    TouchAction enter = act("enter", bit(Button::Triangle), TouchSize::Small);

    enter.when = "board";
    enter.instead = "quick";
    const std::vector<TouchAction> foot{
        act("jump", bit(Button::Cross), TouchSize::Large), quick, enter
    };
    touch.set_actions(foot);
    const TouchControl* q = action(touch, "quick");

    CHECK(q != nullptr && action(touch, "enter") == nullptr);
    const float x = q->x;
    const float y = q->y;
    const float r = q->radius;

    touch.set_actions(foot, {"board"});
    const TouchControl* e = action(touch, "enter");

    CHECK(action(touch, "quick") == nullptr && e != nullptr);
    CHECK(e->x == x && e->y == y && e->radius == r && !e->stick && e->group != TouchGroup::Hint0);
    TouchActionSets sets;
    std::string error;

    CHECK(!sets.read(
        R"({"contexts": {"foot": {"actions": [
        {"id": "a", "icon": "a", "press": ["triangle"], "instead": "quick"}]}}})",
        "t",
        error
    ));
}

// An action with its own arc place keeps it whatever comes before it; the rest fill the free ones.
void test_own_place() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_style(TouchStyle::Arc);
    TouchAction jump = act("jump", bit(Button::Cross), TouchSize::Large);

    jump.at = 0;
    TouchAction wrench = act("wrench", bit(Button::Square));

    wrench.at = 4;
    touch.set_actions({act("fire", bit(Button::Circle)), wrench, jump});
    CHECK(action(touch, "jump")->group == TouchGroup::Arc0);
    CHECK(action(touch, "wrench")->group == TouchGroup::Arc4);
    CHECK(action(touch, "fire")->group == TouchGroup::Arc1);
    TouchActionSets sets;
    std::string error;

    CHECK(sets.read(
        R"({"contexts": {"a": {"actions": [
        {"id": "a", "icon": "a", "press": ["cross"], "at": 7}]}}})",
        "t",
        error
    ));
    CHECK(sets.actions("a").at(0).at == 7);
    CHECK(!sets.read(
        R"({"contexts": {"a": {"actions": [
        {"id": "a", "icon": "a", "press": ["cross"], "at": 8}]}}})",
        "t",
        error
    ));
    CHECK(!sets.read(
        R"({"contexts": {"a": {"actions": [
        {"id": "a", "icon": "a", "press": ["cross"], "at": "x"}]}}})",
        "t",
        error
    ));
}

// The tests below pin today's behaviour of TouchActionSets::read, read_action, and TouchPad's
// arc_controls, set_layout, finger_down and apply before a refactor splits them; their expected
// values come from a run of today's code.

// Reads a set of one context "c" holding the one action `action` (JSON).
bool read_one(TouchActionSets& sets, std::string_view action, std::string& error) {
    return sets.read(
        std::string(R"({"contexts": {"c": {"actions": [)") + std::string(action) + "]}}}",
        "t",
        error
    );
}

// An action is refused without an id or an icon, with a "then" that names no button, or with
// nothing to press, and the error says which.
void test_an_action_needs_an_id_an_icon_and_a_press() {
    TouchActionSets sets;
    std::string error;

    CHECK(!read_one(sets, R"({"icon": "x", "press": ["cross"]})", error));
    CHECK(error == "t: context c: an action without an id or an icon");
    CHECK(!read_one(sets, R"({"id": "x", "press": ["cross"]})", error));
    CHECK(error == "t: context c: an action without an id or an icon");
    CHECK(!read_one(sets, R"({"id": "x", "icon": "x", "press": ["cross"], "then": ["z"]})", error));
    CHECK(error == "t: context c: action x: no button \"z\"");
    CHECK(!read_one(sets, R"({"id": "x", "icon": "x"})", error));
    CHECK(error == "t: context c: action x presses nothing");
    CHECK(sets.actions("c").empty());
}

// "size" takes large, small and medium; "side" takes left, top, hint and arc, and with none an
// action shown "when" a hint is up goes to the hint places; any other word is refused.
void test_an_action_reads_its_size_and_side() {
    TouchActionSets sets;
    std::string error;

    CHECK(
        read_one(sets, R"({"id": "m", "icon": "m", "press": ["cross"], "size": "medium"})", error)
    );
    CHECK(sets.actions("c").at(0).size == TouchSize::Medium);
    CHECK(
        !read_one(sets, R"({"id": "x", "icon": "x", "press": ["cross"], "size": "huge"})", error)
    );
    CHECK(error == "t: context c: action x: no size \"huge\"");
    CHECK(read_one(sets, R"({"id": "l", "icon": "l", "press": ["cross"], "side": "left"})", error));
    CHECK(sets.actions("c").at(1).side == TouchSide::Left);
    CHECK(read_one(sets, R"({"id": "h", "icon": "h", "press": ["cross"], "side": "hint"})", error));
    CHECK(sets.actions("c").at(2).side == TouchSide::Hint);
    CHECK(
        read_one(sets, R"({"id": "w", "icon": "w", "press": ["cross"], "when": "board"})", error)
    );
    CHECK(
        sets.actions("c").at(3).side == TouchSide::Hint && sets.actions("c").at(3).when == "board"
    );
    CHECK(read_one(sets, R"({"id": "a", "icon": "a", "press": ["cross"], "side": "arc"})", error));
    CHECK(sets.actions("c").at(4).side == TouchSide::Arc);
    CHECK(
        !read_one(sets, R"({"id": "x", "icon": "x", "press": ["cross"], "side": "back"})", error)
    );
    CHECK(error == "t: context c: action x: no side \"back\"");
    CHECK(sets.actions("c").size() == 5);
}

// "at" is a whole arc place from 0 to 7, and beside the stick 0 to 2; "instead" with a "when" is
// read.
void test_an_action_reads_its_place_and_stand_in() {
    TouchActionSets sets;
    std::string error;

    CHECK(!read_one(sets, R"({"id": "x", "icon": "x", "press": ["cross"], "at": -1})", error));
    CHECK(error == "t: context c: action x: \"at\" is an arc place, 0 to 7");
    CHECK(!read_one(sets, R"({"id": "x", "icon": "x", "press": ["cross"], "at": 2.5})", error));
    CHECK(error == "t: context c: action x: \"at\" is an arc place, 0 to 7");
    CHECK(!read_one(
        sets, R"({"id": "x", "icon": "x", "press": ["cross"], "side": "left", "at": 3})", error
    ));
    CHECK(error == "t: context c: action x: \"at\" beside the stick is 0 to 2");
    CHECK(read_one(
        sets, R"({"id": "l", "icon": "l", "press": ["cross"], "side": "left", "at": 2})", error
    ));
    CHECK(sets.actions("c").at(0).at == 2);
    CHECK(read_one(
        sets,
        R"({"id": "e", "icon": "e", "press": ["triangle"], "when": "b", "instead": "q"})",
        error
    ));
    CHECK(sets.actions("c").at(1).instead == "q");
}

// A set that is not JSON, or has no "contexts" object, is refused with its source named.
void test_a_set_without_contexts_is_refused() {
    TouchActionSets sets;
    std::string error;

    CHECK(!sets.read("not json", "src", error));
    CHECK(error.starts_with("src: "));
    CHECK(!sets.read(R"({"context": {}})", "src", error));
    CHECK(error == "src: no \"contexts\" object");
}

// A context read over one there was keeps a d-pad either gave, and takes a base only when it names
// one.
void test_a_merged_context_keeps_its_dpad_and_base() {
    TouchActionSets sets;
    std::string error;

    CHECK(sets.read(
        R"({"contexts": {
        "a": {"actions": [{"id": "a", "icon": "a", "press": ["cross"]}]},
        "b": {"actions": [{"id": "b", "icon": "b", "press": ["circle"]}]},
        "m": {"extends": "a", "actions": []}}})",
        "base",
        error
    ));
    CHECK(sets.read(
        R"({"contexts": {"m": {"dpad": true, "extends": "b", "actions": []}}})", "1", error
    ));
    CHECK(sets.dpad("m") && sets.actions("m").size() == 1 && sets.actions("m")[0].id == "b");
    CHECK(sets.read(R"({"contexts": {"m": {"actions": []}}})", "2", error));
    CHECK(sets.dpad("m") && sets.actions("m").size() == 1 && sets.actions("m")[0].id == "b");
}

// The Arc style's eight places: an action whose own place an earlier one has takes the first free
// one, and a ninth action is not shown.
void test_the_arc_places_run_out() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_style(TouchStyle::Arc);
    std::vector<TouchAction> actions;

    actions.reserve(9);

    // Nine arc actions, one more than the arc has places for.
    for (int i = 0; i < 9; ++i) {
        actions.push_back(act("a" + std::to_string(i), bit(Button::Cross)));
    }

    actions[0].at = 2;
    actions[1].at = 2;
    touch.set_actions(actions);
    CHECK(action(touch, "a0")->group == TouchGroup::Arc2);
    CHECK(action(touch, "a1")->group == TouchGroup::Arc0);
    CHECK(action(touch, "a2")->group == TouchGroup::Arc1);
    CHECK(action(touch, "a3")->group == TouchGroup::Arc3);
    CHECK(action(touch, "a7")->group == TouchGroup::Arc7);
    CHECK(action(touch, "a8") == nullptr);
}

// Beside the stick, along the top and in the hint places: three, two and three places, the rest
// not shown; a place beside the stick out of its range is taken as none; top buttons are pills.
void test_the_other_places_run_out() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_style(TouchStyle::Arc);
    std::vector<TouchAction> actions;

    // Four of each beside the stick and in the hint places, one more than each has.
    for (int i = 0; i < 4; ++i) {
        TouchAction left = act("l" + std::to_string(i), bit(Button::Cross));

        left.side = TouchSide::Left;
        left.at = i == 0 ? 5 : -1;
        TouchAction hint = act("h" + std::to_string(i), bit(Button::Cross));

        hint.side = TouchSide::Hint;
        hint.when = "w";
        actions.push_back(left);
        actions.push_back(hint);
    }

    // Three along the top, one more than it has.
    for (int i = 0; i < 3; ++i) {
        TouchAction top = act("t" + std::to_string(i), bit(Button::Cross));

        top.side = TouchSide::Top;
        actions.push_back(top);
    }

    touch.set_actions(actions, {"w"});
    CHECK(action(touch, "l0")->group == TouchGroup::Left0);
    CHECK(action(touch, "l2")->group == TouchGroup::Left2);
    CHECK(action(touch, "l3") == nullptr);
    CHECK(action(touch, "h0")->group == TouchGroup::Hint0);
    CHECK(action(touch, "h2")->group == TouchGroup::Hint2);
    CHECK(action(touch, "h3") == nullptr);
    CHECK(action(touch, "t0")->group == TouchGroup::Top0);
    CHECK(action(touch, "t1")->group == TouchGroup::Top1);
    CHECK(action(touch, "t2") == nullptr);
    CHECK(action(touch, "t0")->stretch == 1.6f);
    CHECK(action(touch, "t0")->radius < action(touch, "l0")->radius);
}

// A wide action is stretched; one with only a second press holds that as its first; one with
// neither holds nothing and keeps Cross as its button; a stand-in whose action is not listed shows
// as itself.
void test_arc_buttons_from_unusual_actions() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_style(TouchStyle::Arc);
    TouchAction wide = act("wide", bit(Button::Circle));

    wide.wide = true;
    TouchAction then = act("then", 0);

    then.then = bit(Button::Square);
    const TouchAction none = act("none", 0);
    TouchAction stand_in = act("in", bit(Button::Triangle));

    stand_in.when = "w";
    stand_in.instead = "ghost";
    touch.set_actions({wide, then, none, stand_in}, {"w"});
    CHECK(action(touch, "wide")->stretch == 1.4f);
    CHECK(action(touch, "then")->buttons == bit(Button::Square));
    CHECK(action(touch, "then")->then == 0 && action(touch, "then")->button == Button::Square);
    CHECK(action(touch, "none")->buttons == 0 && action(touch, "none")->button == Button::Cross);
    CHECK(action(touch, "in") != nullptr);
}

// A layout item whose offsets or size are not finite is left out.
void test_a_layout_item_not_finite_is_left_out() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_layout("stick nan 0, face 0 inf, dpad 0 0 inf, l1 0.01 0");
    CHECK(touch.layout() == "l1 0.0100 0.0000");
}

// A finger id put down again is lifted from where it was first.
void test_a_finger_down_twice_counts_once() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    const TouchControl& cross = control(touch, TouchControl::Kind::Button, Button::Cross);
    const TouchControl& circle = control(touch, TouchControl::Kind::Button, Button::Circle);

    touch.finger_down(1, cross.x, cross.y);
    touch.finger_down(1, circle.x, circle.y);
    const Pad pad = read(touch);

    CHECK(!pad.held(Button::Cross) && pad.held(Button::Circle));
}

// While editing, a finger between the d-pad's arms grabs the d-pad, and the shown options button
// can be grabbed.
void test_editing_grabs_the_dpad_and_the_options_button() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_menu_button(true);
    touch.set_editing(true);
    const TouchControl& up = control(touch, TouchControl::Kind::Button, Button::Up);
    const TouchControl& down = control(touch, TouchControl::Kind::Button, Button::Down);
    const TouchControl& right = control(touch, TouchControl::Kind::Button, Button::Right);

    touch.finger_down(1, (up.x + right.x) / 2.0f + 0.001f, (up.y + down.y) / 2.0f);
    CHECK(touch.selected() == TouchGroup::Dpad);
    touch.finger_up(1);
    const TouchControl& menu = control(touch, TouchControl::Kind::Menu);

    touch.finger_down(2, menu.x, menu.y);
    CHECK(touch.selected() == TouchGroup::Menu);
}

// A shown options button is pressed only by a finger within reach of it.
void test_the_options_button_out_of_reach_is_not_pressed() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_menu_button(true);
    const TouchControl& cross = control(touch, TouchControl::Kind::Button, Button::Cross);

    touch.finger_down(1, cross.x, cross.y);
    CHECK(!touch.take_menu_press());
    CHECK(read(touch).held(Button::Cross));
}

// A second finger on a combination already running leaves its clock where the first started it.
void test_a_second_finger_keeps_a_combinations_clock() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_style(TouchStyle::Arc);
    TouchAction dash = act("dash", bit(Button::R1), TouchSize::Large);

    dash.then = bit(Button::Cross);
    touch.set_actions({dash});
    touch.idle(1000);
    const TouchControl* d = action(touch, "dash");

    touch.finger_down(1, d->x, d->y);
    touch.idle(1030);
    touch.finger_down(2, d->x, d->y);
    touch.idle(1000 + TouchPad::kThenDelayMs);
    CHECK(read(touch).held(Button::R1) && read(touch).held(Button::Cross));
}

// A combination held before the pad's first frame (its clock at 0) plays its second press at once:
// the clock starts at 1, after the pad's time, and the time since it wraps round.
void test_a_combination_before_the_first_frame_presses_both_at_once() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_style(TouchStyle::Arc);
    TouchAction dash = act("dash", bit(Button::R1), TouchSize::Large);

    dash.then = bit(Button::Cross);
    touch.set_actions({dash});
    const TouchControl* d = action(touch, "dash");

    touch.finger_down(1, d->x, d->y);
    const Pad pad = read(touch);

    CHECK(pad.held(Button::R1) && pad.held(Button::Cross));
}

// A finger on nothing: in the lower left with the stick held by another thumb, or with the d-pad
// in the stick's place, or in the upper left, it holds nothing and turns no camera.
void test_a_finger_on_nothing_holds_nothing() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_style(TouchStyle::Arc);
    touch.set_actions({act("jump", bit(Button::Cross), TouchSize::Large)});
    touch.finger_down(1, 0.05f, 0.95f);  // brings the stick
    const Pad held = read(touch);

    touch.finger_down(2, 0.30f, 0.95f);
    touch.finger_move(2, 0.35f, 0.90f);
    Pad pad = read(touch);

    CHECK(pad.left_x == held.left_x && pad.left_y == held.left_y && pad.buttons == held.buttons);
    touch.finger_down(3, 0.05f, 0.05f);
    touch.finger_move(3, 0.10f, 0.10f);
    float look_x = 1.0f;
    float look_y = 1.0f;

    touch.look(look_x, look_y);
    CHECK(look_x == 0.0f && look_y == 0.0f);
    TouchPad dpad;

    dpad.set_aspect(2.0f);
    dpad.set_style(TouchStyle::Arc);
    dpad.set_actions({act("ok", bit(Button::Cross))}, {}, true);
    dpad.finger_down(1, 0.01f, 0.99f);
    pad = read(dpad);
    CHECK(pad.buttons == Pad{}.buttons && pad.left_x == Pad{}.left_x);
}

// A steering finger whose action is gone (the style changed under it) pushes no stick.
void test_a_steering_finger_without_its_action_pushes_nothing() {
    TouchPad touch;

    touch.set_aspect(2.0f);
    touch.set_style(TouchStyle::Arc);
    std::vector<TouchAction> actions;

    actions.reserve(8);

    // Seven arc actions, so the steering one is the eighth.
    for (int i = 0; i < 7; ++i) {
        actions.push_back(act("a" + std::to_string(i), bit(Button::Cross)));
    }

    // Three beside the stick.
    for (int i = 0; i < 3; ++i) {
        TouchAction left = act("l" + std::to_string(i), bit(Button::Cross));

        left.side = TouchSide::Left;
        actions.push_back(left);
    }

    // Two along the top.
    for (int i = 0; i < 2; ++i) {
        TouchAction top = act("t" + std::to_string(i), bit(Button::Cross));

        top.side = TouchSide::Top;
        actions.push_back(top);
    }

    // Three in the hint places.
    for (int i = 0; i < 3; ++i) {
        TouchAction hint = act("h" + std::to_string(i), bit(Button::Cross));

        hint.side = TouchSide::Hint;
        hint.when = "w";
        actions.push_back(hint);
    }

    TouchAction steer = act("steer", bit(Button::Triangle));

    steer.stick = true;
    actions.push_back(steer);
    touch.set_actions(actions, {"w"});
    CHECK(touch.controls().size() > 16 && touch.controls().back().action == "steer");
    const TouchControl* s = action(touch, "steer");
    const float x = s->x;
    const float y = s->y;

    touch.finger_down(1, x, y);
    touch.set_style(TouchStyle::Classic);
    CHECK(touch.controls().size() == 16);
    touch.finger_move(1, x - 0.2f, y);
    const Pad pad = read(touch);

    CHECK(pad.left_x == Pad{}.left_x && pad.left_y == Pad{}.left_y);
}

// Checks that fingers press the buttons and push the stick, and that the pad shows while
// used.
void test_fingers_press_buttons_and_push_the_stick() {
    TouchPad touch;

    touch.set_aspect(16.0f / 9.0f);
    CHECK(!touch.visible());
    CHECK(read(touch).buttons == Pad{}.buttons);

    // Cross, held and let go.
    const TouchControl& cross = control(touch, TouchControl::Kind::Button, Button::Cross);

    touch.finger_down(1, cross.x, cross.y);
    CHECK(touch.visible());
    CHECK(read(touch).held(Button::Cross));
    CHECK(!read(touch).held(Button::Triangle));
    touch.finger_up(1);
    CHECK(!read(touch).held(Button::Cross));

    // The left stick pushed right to its edge and beyond: full right, centre vertically.
    const TouchControl& left = control(touch, TouchControl::Kind::LeftStick);

    touch.finger_down(2, left.x, left.y);
    touch.finger_move(2, left.x + 0.5f, left.y);
    Pad pad = read(touch);

    CHECK(pad.left_x == 0xFF);
    CHECK(pad.left_y >= 0x7F && pad.left_y <= 0x81);
    CHECK(pad.right_x == kStickCentre);
    // Pushed to a diagonal, the round stick reaches the corner, as a DualShock 2's does.
    touch.finger_move(2, left.x + 0.5f, left.y + 0.5f * touch.aspect());
    pad = read(touch);
    CHECK(pad.left_x == 0xFF && pad.left_y == 0xFF);
    touch.finger_move(2, left.x + 0.5f, left.y);
    // A second finger on Square while the stick is held: both count.
    const TouchControl& square = control(touch, TouchControl::Kind::Button, Button::Square);

    touch.finger_down(3, square.x, square.y);
    pad = read(touch);
    CHECK(pad.held(Button::Square));
    CHECK(pad.left_x == 0xFF);
    // The stick's finger dragged up over the d-pad keeps the stick (full up), presses no button.
    touch.finger_move(2, left.x, 0.0f);
    pad = read(touch);
    CHECK(pad.left_y == 0x00);
    CHECK(!pad.held(Button::Up));

    // Everything lifted (the app went to the background).
    touch.release_all();
    pad = read(touch);
    CHECK(pad.left_x == kStickCentre && pad.left_y == kStickCentre);
    CHECK(!pad.held(Button::Square));

    // Away from every control: nothing.
    touch.finger_down(4, 0.5f, 0.5f);
    CHECK(read(touch).buttons == Pad{}.buttons);
    touch.hide();
    CHECK(!touch.visible());
}

// Checks that a thumb in the lower left brings the stick to it, and the controls keep inside
// the safe area.
void test_the_stick_comes_to_the_thumb() {
    // A thumb in the lower left, away from the stick, brings the stick to it; lifted, it goes home.
    TouchPad floating;

    floating.set_aspect(2.0f);
    const TouchControl& stick = control(floating, TouchControl::Kind::LeftStick);
    const float home_x = stick.x;
    const float home_y = stick.y;

    floating.finger_down(7, 0.32f, 0.55f);
    CHECK(stick.x == 0.32f && stick.y == 0.55f);
    floating.finger_move(7, 0.32f, 0.40f);
    CHECK(read(floating).left_y < 0x40);
    floating.finger_up(7);
    CHECK(stick.x == home_x && stick.y == home_y);
    // In the middle of the screen it does not.
    floating.finger_down(8, 0.6f, 0.6f);
    CHECK(stick.x == home_x && read(floating).left_x == kStickCentre);
    floating.finger_up(8);

    // The controls keep their distance from the edges, inside the safe area.
    const TouchControl& circle = control(floating, TouchControl::Kind::Button, Button::Circle);
    const float circle_x = circle.x;

    floating.set_safe_area(0.0f, 0.1f);
    CHECK(std::abs((circle_x - circle.x) * 2.0f - 0.1f) < 1e-5f);
    floating.set_aspect(2.4f);
    CHECK(std::abs((1.0f - circle.x) * 2.4f - (1.0f - circle_x) * 2.0f - 0.1f) < 1e-5f);
}

// Checks that the pad hides when left alone, and that a tap or a held finger keeps it.
void test_the_pad_hides_when_left_alone() {
    // Left alone, the pad goes away; a tap that lifts within the frame still counts as a touch.
    TouchPad idle;

    idle.idle(1000);
    CHECK(!idle.visible());
    idle.finger_down(5, 0.5f, 0.5f);
    idle.finger_up(5);
    idle.idle(50000);
    CHECK(idle.visible());
    idle.idle(50000 + TouchPad::kIdleHideMs - 1);
    CHECK(idle.visible());
    idle.idle(50000 + TouchPad::kIdleHideMs);
    CHECK(!idle.visible());
    // A finger held still keeps it.
    idle.finger_down(6, 0.5f, 0.5f);
    idle.idle(90000);
    idle.idle(200000);
    CHECK(idle.visible());
}

// Checks that the options button presses nothing of the game's and sits clear of Select and
// Start.
void test_the_options_button() {
    // The options button: nothing until the window has a drawer to open, then a press of its own,
    // none of the game's buttons, and no stick brought under it.
    TouchPad menu;

    menu.set_aspect(16.0f / 9.0f);
    const TouchControl& options = control(menu, TouchControl::Kind::Menu);

    menu.finger_down(1, options.x, options.y);
    CHECK(!menu.take_menu_press());
    menu.finger_up(1);
    menu.set_menu_button(true);
    menu.finger_down(2, options.x, options.y);
    CHECK(menu.take_menu_press());
    CHECK(!menu.take_menu_press());
    const Pad pressed = read(menu);

    CHECK(pressed.buttons == Pad{}.buttons);
    CHECK(pressed.left_x == Pad{}.left_x && pressed.left_y == Pad{}.left_y);

    // Every menu control of the editing screen.
    for (std::size_t i = 0; i < menu.controls().size(); ++i) {
        // Only the menu controls are held while editing.
        if (menu.controls()[i].kind != TouchControl::Kind::Menu) {
            continue;
        }

        CHECK(menu.held(i));
    }

    // Clear of Select and Start beside it.
    const TouchControl& select = control(menu, TouchControl::Kind::Button, Button::Select);
    const TouchControl& start = control(menu, TouchControl::Kind::Button, Button::Start);

    const float gap =
        (start.x - options.x) * menu.aspect() - start.radius * start.stretch - options.radius;
    CHECK(gap > 0.05f * menu.scale());
    CHECK(select.x < options.x && options.x < start.x);
}

// Checks that a finger on the right turns `camera` as a held stick does, at the player's speed.
void check_the_camera_finger(TouchPad& camera) {
    // No right stick drawn: a finger on the right of the screen, off the buttons, holds an
    // invisible one centred where it landed. Pushed, the camera turns for as long as it is held
    // there, as a stick held over does; it stops when the finger lifts.
    // No control the pad shows is the R3 button.
    for (const TouchControl& c : camera.controls()) {
        CHECK(c.kind != TouchControl::Kind::Button || c.button != Button::R3);
    }

    camera.idle(1000);
    camera.finger_down(1, 0.6f, 0.4f);
    camera.idle(1016);
    CHECK(read(camera).right_x == kStickCentre);
    camera.finger_move(1, 0.6f + 0.002f, 0.4f);  // a tremble: inside the dead zone
    CHECK(read(camera).right_x == kStickCentre);
    camera.finger_move(1, 0.6f + 0.06f, 0.4f);  // right, 0.12 heights: all the way

    // 60 frames of 16 ms: the finger held for a second.
    for (int frame = 1; frame <= 60; ++frame) {
        camera.idle(1016 + 16 * static_cast<std::uint64_t>(frame));  // held there a second
    }

    Pad pad = read(camera);

    CHECK(pad.right_x == 0xFF);
    CHECK(pad.right_y >= 0x7E && pad.right_y <= 0x82);
    CHECK(pad.buttons == Pad{}.buttons);
    // Half as far: about half way, past the game's dead zone.
    camera.finger_move(1, 0.6f + 0.025f, 0.4f);
    pad = read(camera);
    CHECK(pad.right_x > 0xA8 && pad.right_x < 0xE8);
    // Past the edge the centre follows the finger, so that coming back turns the camera the
    // other way at once.
    camera.finger_move(1, 0.9f, 0.4f);
    camera.finger_move(1, 0.84f, 0.4f);
    CHECK(read(camera).right_x < kStickCentre);
    camera.finger_move(1, 0.84f, 0.35f);
    CHECK(read(camera).right_y < kStickCentre);
    camera.finger_up(1);
    CHECK(read(camera).right_x == kStickCentre && read(camera).right_y == kStickCentre);
    // The player's camera speed: twice the speed, half the push for all the way.
    camera.set_look_speed(2.0f);
    camera.finger_down(4, 0.6f, 0.4f);
    camera.finger_move(4, 0.6f + 0.03f, 0.4f);
    CHECK(read(camera).right_x == 0xFF);
    // A full sideways swipe above 100% also turns the camera faster; at 100% it does not.
    camera.finger_move(4, 0.6f + 0.2f, 0.4f);
    CHECK(read(camera).camera_speed == 2.0f);
    camera.set_look_speed(1.0f);
    camera.finger_move(4, 0.6f + 0.4f, 0.4f);
    CHECK(read(camera).camera_speed == 1.0f);
    camera.finger_up(4);
}

// Checks that a finger on a button of `camera` turns nothing, and the stick and the camera work
// at once.
void check_the_camera_beside_buttons(TouchPad& camera) {
    // A finger that lands on a button presses it and does not turn the camera, even dragged.
    const TouchControl& triangle = control(camera, TouchControl::Kind::Button, Button::Triangle);

    camera.finger_down(2, triangle.x, triangle.y);
    camera.idle(2000);
    camera.finger_move(2, triangle.x - 0.01f, triangle.y);
    camera.idle(2016);
    Pad pad = read(camera);

    CHECK(pad.held(Button::Triangle));
    CHECK(pad.right_x == kStickCentre);
    camera.finger_up(2);
    // The left thumb on the stick and the right one on the camera at once.
    const TouchControl& walk = control(camera, TouchControl::Kind::LeftStick);

    camera.finger_down(3, walk.x, walk.y);
    camera.finger_move(3, walk.x, walk.y - 0.5f);
    camera.finger_down(4, 0.7f, 0.5f);
    camera.idle(3000);
    camera.finger_move(4, 0.7f, 0.55f);
    camera.idle(3016);
    pad = read(camera);
    CHECK(pad.left_y == 0x00);
    CHECK(pad.right_y > kStickCentre);
}

// Checks the invisible right stick a finger on the right of the screen holds.
void test_a_finger_on_the_right_turns_the_camera() {
    TouchPad camera;

    camera.set_aspect(2.0f);
    check_the_camera_finger(camera);
    check_the_camera_beside_buttons(camera);
    camera.release_all();
}

// Returns whether controls `a` and `b` of a pad of `aspect` do not overlap: round ones by their
// centres' distance, stretched ones by their extents on either axis.
bool apart(const TouchControl& a, const TouchControl& b, float aspect) {
    const float dx = std::abs(a.x - b.x) * aspect;
    const float dy = std::abs(a.y - b.y);
    const bool round = a.stretch == 1.0f && b.stretch == 1.0f;

    // Two round controls are apart by their centres' distance.
    if (round) {
        return std::hypot(dx, dy) >= a.radius + b.radius;
    }

    return dx >= a.radius * a.stretch + b.radius * b.stretch || dy >= a.radius + b.radius;
}

// Checks that control `i` of `all`, on a pad of `aspect`, covers none of the controls after it
// outside its own group.
void check_apart_from_later(std::span<const TouchControl> all, std::size_t i, float aspect) {
    // Each control after the first of the pair.
    for (std::size_t j = i + 1; j < all.size(); ++j) {
        // A group's own controls are laid out together and may touch.
        if (all[i].group == all[j].group) {
            continue;
        }

        CHECK(apart(all[i], all[j], aspect));
    }
}

// Checks that no control of a pad of `aspect` and `scale` covers another's, and that the shoulders
// sit below the top edge.
void check_the_shape(float aspect, float scale) {
    TouchPad shape;

    shape.set_aspect(aspect);
    shape.set_scale(scale);
    shape.set_menu_button(true);
    const auto all = shape.controls();

    // Each pair of controls once.
    for (std::size_t i = 0; i < all.size(); ++i) {
        check_apart_from_later(all, i, aspect);
    }

    const TouchControl& l1 = control(shape, TouchControl::Kind::Button, Button::L1);

    CHECK(l1.y - l1.radius > 0.08f * scale);
}

// Checks that no control covers another's, up to the pad's own size and on any screen's shape.
void test_no_control_covers_another() {
    // No control covers another's, up to the pad's own size and on any screen's shape; the
    // shoulders sit below the top edge, where the game draws its health and bolts.
    for (const float aspect : {4.0f / 3.0f, 16.0f / 9.0f, 2.0f, 2.4f}) {
        // Every size the player may pick.
        for (const float scale : {TouchPad::kMinScale, TouchPad::kDefaultScale, 1.0f}) {
            check_the_shape(aspect, scale);
        }
    }
}

// Checks that smaller controls sit nearer the edges and the size stays within its range.
void test_the_controls_size() {
    // Smaller controls sit nearer the edges; the default is smaller than the pad's own.
    TouchPad sized;

    sized.set_aspect(16.0f / 9.0f);
    CHECK(sized.scale() == TouchPad::kDefaultScale && TouchPad::kDefaultScale < 1.0f);
    const TouchControl& face = control(sized, TouchControl::Kind::Button, Button::Cross);
    const float small_radius = face.radius;
    const float small_y = face.y;

    sized.set_scale(1.0f);
    CHECK(face.radius > small_radius);
    CHECK(face.y < small_y);  // further up from the bottom edge
    sized.set_scale(9.0f);
    CHECK(sized.scale() == TouchPad::kMaxScale);
    sized.set_scale(0.0f);
    CHECK(sized.scale() == TouchPad::kMinScale);
}

// Checks that while editing a finger drags and sizes the group it lands on, and the game gets
// nothing; leaves editing with the d-pad moved and sized.
void check_editing_drags_and_sizes(TouchPad& edit) {
    const TouchControl& up = control(edit, TouchControl::Kind::Button, Button::Up);
    const TouchControl& down = control(edit, TouchControl::Kind::Button, Button::Down);
    const float up_x = up.x;
    const float up_y = up.y;
    const float gap_y = down.y - up.y;

    edit.set_editing(true);
    CHECK(edit.visible());
    // It stays shown while the player arranges it (another device used, the screen left alone),
    // and a finger on the empty right half turns no camera.
    edit.hide();
    edit.idle(1000);
    edit.idle(1000 + 2 * TouchPad::kIdleHideMs);
    CHECK(edit.visible());
    edit.finger_down(2, 0.6f, 0.45f);
    edit.finger_move(2, 0.7f, 0.5f);
    edit.idle(1000 + 2 * TouchPad::kIdleHideMs + 16);
    float look_x = 1.0f;
    float look_y = 1.0f;

    edit.look(look_x, look_y);
    CHECK(look_x == 0.0f && look_y == 0.0f);
    CHECK(read(edit).right_x == Pad{}.right_x);
    edit.finger_up(2);
    edit.finger_down(1, up.x, up.y);
    CHECK(read(edit).buttons == Pad{}.buttons);
    edit.finger_move(1, up.x + 0.1f, up.y + 0.05f);
    CHECK(std::abs(up.x - (up_x + 0.1f)) < 1e-5f && std::abs(up.y - (up_y + 0.05f)) < 1e-5f);
    CHECK(std::abs(down.y - up.y - gap_y) < 1e-5f);  // the whole d-pad moved
    CHECK(read(edit).buttons == Pad{}.buttons);
    // The group a finger took hold of has its own size, its arms kept in proportion.
    CHECK(edit.selected() == TouchGroup::Dpad);
    const float up_radius = up.radius;

    edit.step_selected_size(2);
    CHECK(std::abs(edit.selected_size() - 1.2f) < 1e-5f);
    CHECK(std::abs(up.radius - up_radius * 1.2f) < 1e-5f);
    CHECK(std::abs(down.y - up.y - gap_y * 1.2f) < 1e-5f);
    edit.step_selected_size(100);
    CHECK(edit.selected_size() == TouchPad::kMaxSize);
    edit.step_selected_size(-4);
    edit.finger_up(1);
    edit.set_editing(false);
    CHECK(edit.selected() == TouchGroup::Count);
}

// Checks that the layout `text` of the edited pad brings back the group's place and size (`up`
// as edited) on another pad, that bad items are left out, and that a reset goes home to `home_x`.
void check_the_layout_comes_back(const std::string& text, const TouchControl& up, float home_x) {
    TouchPad again;

    again.set_aspect(2.0f);
    again.set_layout(text);
    const TouchControl& up_again = control(again, TouchControl::Kind::Button, Button::Up);

    CHECK(std::abs(up_again.x - up.x) < 1e-4f && std::abs(up_again.y - up.y) < 1e-4f);
    CHECK(std::abs(up_again.radius - up.radius) < 1e-5f);
    CHECK(text.starts_with("dpad 0.2000 0.0500 1.20"));
    again.set_layout("dpad nonsense, face 0.1, nothing 1 2, stick 0.01 -0.02, face 0 0 9");
    CHECK(again.layout() == "stick 0.0100 -0.0200, face 0.0000 0.0000 1.60");
    again.reset_layout();
    CHECK(again.layout().empty());
    CHECK(std::abs(up_again.x - home_x) < 1e-5f);
}

// Checks that editing moves a group, and that the layout is a line of text that brings it back.
void test_editing_and_the_layout() {
    // Editing: a finger drags the group it lands on, the game gets nothing, and the layout is a
    // line of text that brings it back.
    TouchPad edit;

    edit.set_aspect(2.0f);
    const TouchControl& up = control(edit, TouchControl::Kind::Button, Button::Up);
    const float up_x = up.x;

    check_editing_drags_and_sizes(edit);
    const std::string text = edit.layout();

    CHECK(text.starts_with("dpad 0.2000 0.0500"));
    check_the_layout_comes_back(text, up, up_x);
}

// Checks that a dragged group snaps to another's line or its own place, and shows the line.
void test_snapping() {
    // Snapping: a dragged group near another's line, or its own place, lands on it, and the line
    // is there to show; a little further it goes where the finger takes it.
    TouchPad snapping;

    snapping.set_aspect(2.0f);
    snapping.set_editing(true);
    const TouchControl& left_stick = control(snapping, TouchControl::Kind::LeftStick);
    const TouchControl& dpad = control(snapping, TouchControl::Kind::Button, Button::Up);
    const float dpad_x = dpad.x;
    const float dpad_y = dpad.y;

    snapping.finger_down(1, dpad.x, dpad.y);
    snapping.finger_move(1, left_stick.x + 0.005f, dpad_y);
    CHECK(std::abs(dpad.x - left_stick.x) < 1e-5f);  // in line with the stick
    CHECK(std::abs(snapping.guide_x() - left_stick.x) < 1e-5f);
    snapping.finger_move(1, dpad_x + 0.006f, dpad_y + 0.01f);
    CHECK(std::abs(dpad.x - dpad_x) < 1e-5f && std::abs(dpad.y - dpad_y) < 1e-5f);  // back home
    snapping.finger_move(1, dpad_x - 0.04f, dpad_y);
    CHECK(std::abs(dpad.x - (dpad_x - 0.04f)) < 1e-5f && snapping.guide_x() < 0.0f);
    snapping.finger_up(1);
    CHECK(snapping.guide_x() < 0.0f && snapping.guide_y() < 0.0f);
}

// Returns the text of `path` under the built-in touch folder (game/common/touch); empty when it
// cannot be read.
std::string touch_file(const std::string& path) {
    std::ifstream in(std::filesystem::path(OPENRAC_TOUCH_DIR) / path, std::ios::binary);

    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Returns the action `id` of `actions`, or null.
const TouchAction* find_action(const std::vector<TouchAction>& actions, std::string_view id) {
    // Each action in order; the first with the id is the one.
    for (const TouchAction& a : actions) {
        // The id asked for.
        if (a.id == id) {
            return &a;
        }
    }

    return nullptr;
}

// The built-in sets of each game with a wrench throw: Ratchet on foot has it (R1, then Square, in
// arc place 6, above the wrench); the other heroes and situations do not.
void test_the_wrench_throw_shows_only_for_ratchet() {
    CHECK(!touch_file("icons/throw.svg").empty());

    // The games whose sets add the throw.
    for (const char* game : {"rac1", "rac2", "rac3"}) {
        TouchActionSets sets;
        std::string error;

        CHECK(sets.read(touch_file("sets/common.json"), "common", error));
        CHECK(sets.read(touch_file(std::string("sets/") + game + ".json"), game, error));
        const std::vector<TouchAction> foot = sets.actions("foot");
        const TouchAction* thrown = find_action(foot, "throw");

        CHECK(thrown != nullptr);

        // The throw found: its buttons and place.
        if (thrown != nullptr) {
            CHECK(thrown->press == bit(Button::R1) && thrown->then == bit(Button::Square));
            CHECK(thrown->icon == "throw" && thrown->at == 6);
        }

        // Clank, Giant Clank, the dying hero and the rest show no throw.
        for (const char* other : {"default", "clank", "giant_clank", "swim", "grind", "ship"}) {
            CHECK(find_action(sets.actions(other), "throw") == nullptr);
        }
    }
}

// Up Your Arsenal's built-in set (sets/rac3.json over common.json): each context its touch.c
// gives exists, every icon is drawn, and the moves the game makes are on the right buttons.
void test_up_your_arsenals_contexts() {
    TouchActionSets sets;
    std::string error;

    CHECK(sets.read(touch_file("sets/common.json"), "common", error));
    CHECK(sets.read(touch_file("sets/rac3.json"), "rac3", error));

    // Each context the game's touch.c names has buttons, each with its icon.
    for (const char* context :
         {"foot",        "foot_strafe", "default",     "swim",        "grind",     "clank",
          "giant_clank", "disguise",    "vidcomic",    "turboslider", "hovership", "gunner",
          "turret",      "hacker",      "look_around", "menu",        "map",       "dialog",
          "vendor",      "cutscene",    "front_end"}) {
        const std::vector<TouchAction> actions = sets.actions(context);

        CHECK(!actions.empty());

        // Every action's icon is one of the built-in ones.
        for (const TouchAction& a : actions) {
            CHECK(!touch_file("icons/" + a.icon + ".svg").empty());
        }
    }

    // Lock-strafe and first person move crouch (and so the throw and the long jump) to R2.
    const std::vector<TouchAction> strafe_set = sets.actions("foot_strafe");
    const TouchAction* crouch = find_action(strafe_set, "crouch");
    const TouchAction* thrown = find_action(strafe_set, "throw");
    const TouchAction* look = find_action(strafe_set, "look");

    CHECK(crouch != nullptr && crouch->press == bit(Button::R2));
    CHECK(thrown != nullptr && thrown->press == bit(Button::R2));
    CHECK(look != nullptr && look->press == bit(Button::L2));

    // Third person has the strafe toggle on L2, as Going Commando's; lock-strafe strafes itself.
    // actions() returns a copy: keep each set alive while pointers into it are used.
    const std::vector<TouchAction> foot = sets.actions("foot");
    const TouchAction* strafe = find_action(foot, "strafe");

    CHECK(strafe != nullptr && strafe->toggle && strafe->press == bit(Button::L2));
    CHECK(find_action(strafe_set, "strafe") == nullptr);

    // Clank's bot ring is picked with the left stick, and he has no crouch.
    const std::vector<TouchAction> clank = sets.actions("clank");
    const TouchAction* bots = find_action(clank, "bots");

    CHECK(bots != nullptr && bots->stick && find_action(clank, "crouch") == nullptr);

    // Qwark jumps, punches and crouches (aims) with R1; Circle fires only with a gun.
    const std::vector<TouchAction> qwark = sets.actions("vidcomic");
    const TouchAction* qwark_crouch = find_action(qwark, "crouch");
    const TouchAction* qwark_fire = find_action(qwark, "fire");

    CHECK(qwark_crouch != nullptr && qwark_crouch->press == bit(Button::R1));
    CHECK(qwark_fire != nullptr && qwark_fire->when == "blaster");
    CHECK(qwark_fire != nullptr && qwark_fire->press == bit(Button::Circle));

    // The Turboslider slides with L1; the Hacker's puzzle turns with L1 and R1.
    const std::vector<TouchAction> turboslider = sets.actions("turboslider");
    const TouchAction* slide = find_action(turboslider, "slide");

    CHECK(slide != nullptr && slide->press == bit(Button::L1));
    CHECK(find_action(sets.actions("hacker"), "next") != nullptr);

    // The seat swap shows only with its hint (multiplayer).
    const TouchAction* seat = find_action(turboslider, "seat");

    CHECK(seat != nullptr && seat->when == "seats" && seat->press == bit(Button::R2));

    // Qwark, the disguise and the vehicles have no throw.
    for (const char* other : {"vidcomic", "disguise", "turboslider", "hovership", "gunner"}) {
        CHECK(find_action(sets.actions(other), "throw") == nullptr);
    }
}

}  // namespace

int main() {
    test_fingers_press_buttons_and_push_the_stick();
    test_the_stick_comes_to_the_thumb();
    test_the_pad_hides_when_left_alone();
    test_the_options_button();
    test_a_finger_on_the_right_turns_the_camera();
    test_no_control_covers_another();
    test_the_controls_size();
    test_editing_and_the_layout();
    test_snapping();
    test_arc_style();
    test_action_sets();
    test_steer_and_dpad();
    test_stand_in();
    test_own_place();
    test_an_action_needs_an_id_an_icon_and_a_press();
    test_an_action_reads_its_size_and_side();
    test_an_action_reads_its_place_and_stand_in();
    test_a_set_without_contexts_is_refused();
    test_a_merged_context_keeps_its_dpad_and_base();
    test_the_arc_places_run_out();
    test_the_other_places_run_out();
    test_arc_buttons_from_unusual_actions();
    test_a_layout_item_not_finite_is_left_out();
    test_a_finger_down_twice_counts_once();
    test_editing_grabs_the_dpad_and_the_options_button();
    test_the_options_button_out_of_reach_is_not_pressed();
    test_a_second_finger_keeps_a_combinations_clock();
    test_a_combination_before_the_first_frame_presses_both_at_once();
    test_a_finger_on_nothing_holds_nothing();
    test_a_steering_finger_without_its_action_pushes_nothing();
    test_the_wrench_throw_shows_only_for_ratchet();
    test_up_your_arsenals_contexts();

    return openrac::test::result();
}
