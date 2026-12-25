// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A DualShock 2 on a touch screen (Android phones and tablets; any touch screen SDL reports): the
// left stick, the d-pad, the four face buttons, the shoulders, Select and Start, laid out for a
// picture held sideways; on Android, between Select and Start, the button that opens the port's
// options (game/common/debug_overlay.h, the drawer). Fingers come in as SDL gives them (0..1
// across and down the window) and the pad's state goes out as a Pad's (pad.h), added to what the
// keyboard and a gamepad give port 0.
//
// A stick is held by the finger that touched inside it, and follows it until it lifts, even
// outside the circle; the left stick also comes to the thumb that lands anywhere in the lower
// left of the screen, and goes home when it lifts. A button is held while any finger is on it, so
// a thumb slid from one to the next presses the next. The right stick is not drawn: a finger that
// lands on the right half of the screen away from the buttons holds an invisible one centred where
// it landed, and turns the camera for as long as it is pushed away from there (look()).
//
// The controls keep their distance from the edges in window heights, whatever the screen's shape,
// inside its safe area (a camera's notch). The player makes them smaller or larger (set_scale(),
// which brings them nearer the edges too) and moves them (set_editing(): a finger drags the group
// it lands on); where each group was moved to is a line of text for the settings file (layout()).
// Nothing here touches SDL or the GPU: input.cpp feeds it events and the frontend draws controls()
// (polaris/features/ui/touch_overlay.h).
//
// That is the Classic style. In the Arc style the buttons are actions (touch_actions.h): an icon
// each, sized by how often it is used, the largest in the corner under the right thumb and the
// rest on an arc around it, and they change with what the game is doing (set_actions(), from the
// game's touch context). A button under a finger stays until the finger lifts: the new set comes
// in then, so a press is never lost to a change of context.

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "platform/pad.h"
#include "platform/touch_actions.h"

namespace openrac::platform {

// The parts of the pad that move together when the player rearranges it.
enum class TouchGroup {
    Stick,
    Dpad,
    Face,
    L1,
    L2,
    R1,
    R2,
    Select,
    Start,
    Menu,
    // The Arc style's places: the arc under the right thumb (the first the corner), beside the
    // stick, along the top, and where a button the game shows for a moment (a hint's) comes up.
    Arc0,
    Arc1,
    Arc2,
    Arc3,
    Arc4,
    Arc5,
    Arc6,
    Arc7,
    Left0,
    Left1,
    Left2,
    Top0,
    Top1,
    Hint0,
    Hint1,
    Hint2,
    Count
};

// How the pad looks: the DualShock 2's buttons or the game's actions.
enum class TouchStyle {
    Classic,  // the DualShock 2's buttons
    Arc       // the game's actions, as icons
};

// The number of groups, for arrays indexed by TouchGroup.
inline constexpr std::size_t kTouchGroups = static_cast<std::size_t>(TouchGroup::Count);

// One control on the screen: what it is, where it is drawn and what it holds.
struct TouchControl {
    // The left stick, a button of the game's pad, or the port's options button.
    enum class Kind {
        LeftStick,
        Button,
        Menu
    };
    // What the control is, and the group it moves with.
    Kind kind = Kind::Button;
    Button button = Button::Cross;  // for Kind::Button
    TouchGroup group = TouchGroup::Face;
    // The centre: x across the window (0..1), y down it (0..1); the radius in window heights.
    float x = 0.0f;
    float y = 0.0f;
    float radius = 0.0f;
    // Half the width over the radius: 1 a circle, more a pill (the shoulders, Select and Start, a
    // wide action).
    float stretch = 1.0f;
    // The Arc style's: the buttons it holds (`button` is the first of them), those it adds a moment
    // later, its action and icon (touch_actions.h); empty icon for the Classic style's controls.
    std::uint16_t buttons = 0;
    std::uint16_t then = 0;
    bool toggle = false;
    bool stick = false;  // a finger held on it pushes the left stick the way it slides
    std::string action;
    std::string icon;
};

// The pad on the touch screen: its controls, the fingers on them, and what they add to
// a Pad. The file comment says how it behaves.
class TouchPad {
public:
    // Places the groups at their own places and makes the Classic style's controls.
    TouchPad();

    // The window's width over its height: the controls keep their shape at any size.
    void set_aspect(float aspect);

    // The window's width over its height, as last set.
    [[nodiscard]] float aspect() const { return m_aspect; }

    // Classic (the default) or Arc; Arc shows the actions set_actions() gives, Classic ignores
    // them.
    void set_style(TouchStyle style);

    // The style shown now.
    [[nodiscard]] TouchStyle style() const { return m_style; }

    // The actions of the game's context now, and the hints up (an action with a `when` shows only
    // while its hint is among them). Taken in at once when no finger is on a button, else when the
    // last such finger lifts. The same list again changes nothing. `dpad` puts the d-pad in the
    // stick's place (a menu's).
    void set_actions(
        std::vector<TouchAction> actions, std::vector<std::string> hints = {}, bool dpad = false
    );

    // Whether set_actions() has a set waiting for a finger to lift.
    [[nodiscard]] bool actions_waiting() const { return m_waiting; }

    // A combination's second press (TouchAction::then) comes this long after its first. A tap
    // shorter than that still plays the whole combination: both presses are held until
    // kThenDelayMs + kThenHoldMs after the finger landed.
    static constexpr std::uint64_t kThenDelayMs = 50;
    static constexpr std::uint64_t kThenHoldMs = 50;

    // Where the screen cannot be seen or touched at the left and right edges, in window heights.
    void set_safe_area(float left, float right);

    // The controls' size against the pad's own (1), held to kMinScale..kMaxScale. Smaller ones sit
    // nearer the edges, so more of the picture shows.
    static constexpr float kMinScale = 0.5f;
    static constexpr float kMaxScale = 1.5f;
    static constexpr float kDefaultScale = 0.75f;
    void set_scale(float scale);

    // The controls' size as last set.
    [[nodiscard]] float scale() const { return m_scale; }

    // How short a push turns the camera all the way (1: the pad's own; 2 half as far), held to
    // 0.25..3.
    void set_look_speed(float speed);

    // Where the player moved each group, from its own place, in window heights, and how large
    // they made it (1 its own size, left out when 1): "dpad 0.02 -0.05, face 0 0 1.2, ..."
    // (layout() writes it). Unknown names and numbers are left out.
    void set_layout(std::string_view text);
    // The layout as text, in the form set_layout() reads.
    [[nodiscard]] std::string layout() const;
    // Puts every group back at its own place and size.
    void reset_layout();

    // The group a finger last took hold of while editing, for its size to be changed; Count for
    // none.
    [[nodiscard]] TouchGroup selected() const { return m_selected; }

    // The selected group's size: 1 its own, kMinSize..kMaxSize, in steps of kSizeStep.
    static constexpr float kMinSize = 0.6f;
    static constexpr float kMaxSize = 1.6f;
    static constexpr float kSizeStep = 0.1f;
    // The selected group's size; 1 with none selected.
    [[nodiscard]] float selected_size() const;
    // Grows the selected group by `steps` of kSizeStep (shrinks it for fewer than 0), held to
    // kMinSize..kMaxSize. Nothing with no group selected.
    void step_selected_size(int steps);

    // While editing, a finger drags the group it lands on and the game gets nothing; the pad stays
    // shown. A dragged group snaps into line with what it comes near (snap()).
    void set_editing(bool on);

    // Whether the player is moving the controls.
    [[nodiscard]] bool editing() const { return m_editing; }

    // The lines the group being dragged has snapped to, for the editing screen to show: across
    // (0..1 of the window's width) and down (0..1 of its height); below 0, none.
    [[nodiscard]] float guide_x() const { return m_guide_x; }

    // The line down the window, as guide_x() says.
    [[nodiscard]] float guide_y() const { return m_guide_y; }

    // Takes a finger touching the screen: `finger` is SDL's id, (x, y) 0..1 across and down the
    // window. It takes hold of the stick, a button, the camera or, while editing, a group.
    void finger_down(std::uint64_t finger, float x, float y);
    // Moves finger `finger` to (x, y), and what it holds with it. An unknown finger is ignored.
    void finger_move(std::uint64_t finger, float x, float y);
    // Lifts finger `finger`: what it held is let go, and a waiting set of actions may come in.
    void finger_up(std::uint64_t finger);

    // Every finger lifted (the window lost focus, the app went to the background).
    void release_all();

    // The options button (Kind::Menu): there only where the window has a drawer to open with it.
    void set_menu_button(bool on);

    // Whether the options button is shown.
    [[nodiscard]] bool menu_button() const { return m_menu_button; }

    // True once for each press of the options button.
    bool take_menu_press();

    // Adds what the fingers hold to `pad`: buttons pressed, the left stick's axes and the camera's
    // (the right stick) replacing the pad's while they are held, past the game's `dead_zone`
    // (pad.h).
    void apply(Pad& pad, const StickDeadZone& dead_zone = {}) const;

    // Hidden at first; shown once the screen has been touched, until another device is used
    // (hide()) or no finger has touched it for kIdleHideMs (idle()).
    [[nodiscard]] bool visible() const { return m_visible; }

    // Hides the pad, when another device is used; it stays while editing.
    void hide() { m_visible = m_editing; }

    // Once a frame, with SDL's clock: puts the pad away when the screen has been left alone, and
    // times the combinations' second presses.
    static constexpr std::uint64_t kIdleHideMs = 10000;
    void idle(std::uint64_t now_ms);

    // The controls to draw, in the order held(), toggled() and knob() index them.
    [[nodiscard]] std::span<const TouchControl> controls() const { return m_controls; }

    // Whether control `index` is held now, and where a stick's knob is (offset from its centre in
    // window heights).
    [[nodiscard]] bool held(std::size_t index) const;
    // Whether a toggle (TouchAction::toggle) is on: it holds its buttons with no finger on it.
    [[nodiscard]] bool toggled(std::size_t index) const;
    void knob(std::size_t index, float& dx, float& dy) const;

    // The camera as the fingers turn it: -1..1 across and down, 0 with no finger on it.
    void look(float& x, float& y) const;

private:
    // What a finger does: nothing yet (it presses what it is on), holds a stick, turns
    // the camera, drags a group while editing, or steers a stick action.
    enum class Role {
        None,
        Stick,
        Look,
        Drag,
        Steer  // holds a "stick" action wherever it slides (TouchControl::stick)
    };

    // A finger on the screen and what it holds.
    struct Finger {
        // SDL's id for it.
        std::uint64_t id = 0;
        // Where it is now: 0..1 across and down the window.
        float x = 0.0f;
        float y = 0.0f;
        // What it does.
        Role role = Role::None;
        int stick = -1;  // Role::Stick, Role::Steer: the index of the control it holds
        // Role::Look: the invisible stick's centre. Role::Drag, Role::Steer: where it landed (and
        // the group's offset then).
        float from_x = 0.0f;
        float from_y = 0.0f;
        // Role::Drag: the group it drags, and that group's offset when it landed.
        TouchGroup group = TouchGroup::Stick;
        std::array<float, 2> offset{};
    };

    // Where a group lives: its centre's distance from an edge (or from the middle), in window
    // heights, and its height down the window. Its controls are placed around it.
    struct Place {
        // The edge, or the middle, the offset is measured from.
        enum class From {
            Left,
            Middle,
            Right
        };
        From from = From::Left;
        float offset = 0.0f;
        float y = 0.0f;
    };

    // Distance from a point to control `c`'s outline (0 at its centre for a circle), in window
    // heights.
    [[nodiscard]] float distance(const TouchControl& c, float x, float y) const;
    // The finger with SDL's id `id`, or null.
    Finger* find(std::uint64_t id);
    // Whether a finger holds stick control `index`.
    [[nodiscard]] bool stick_taken(std::size_t index) const;
    // The group's centre for the window's shape, the scale and the player's offset, kept on the
    // screen; in window heights across and down.
    void anchor(TouchGroup group, float& across, float& down) const;
    // Puts control `index` at its place.
    void place(std::size_t index);
    // Puts every control at its place, but a stick a thumb holds.
    void layout_controls();
    // The camera from look finger `f` (m_look_x, m_look_y), its stick's centre dragged after it
    // past the stick's reach.
    void push_look(Finger& f);
    // Moves dragged group `group` onto the nearest line within kSnap of its centre, across and down
    // apart: where it was first placed, the window's middle, another group's centre, or the mirror
    // of another's across the middle (L1 opposite R1).
    void snap(TouchGroup group);
    // Brings the left stick under a thumb at (x, y), kept on the screen.
    void bring_stick(std::size_t index, float x, float y);
    // While editing, makes finger `f`, landed at (x, y), drag the group under it (the nearest if
    // two are close; a hidden options button cannot be grabbed) and selects that group. A finger
    // beside every group drags nothing.
    void grab_group(Finger& f, float x, float y);
    // Finger `f`, landed at (x, y), on button control `i`: starts its combination's clock,
    // flips its toggle, or takes it as a stick action when `f` has no role yet. Returns whether
    // the finger is within the button's reach.
    bool press_button(std::size_t i, Finger& f, float x, float y);
    // Finger `f`, landed at (x, y) on no control: in the lower left it brings the left stick
    // under the thumb (unless another thumb holds it), on the right it turns the camera.
    void land_on_nothing(Finger& f, float x, float y);
    // Pushes `pad`'s left stick all the way toward the slide of each finger steering a held
    // action, once it has slid kSteerDead.
    void apply_steering(Pad& pad, const StickDeadZone& dead_zone) const;
    // Pushes `pad`'s right stick as the finger turning the camera does, faster for a full
    // sideways swipe past 100% camera speed; a camera at rest leaves the right stick alone.
    void apply_look(Pad& pad, const StickDeadZone& dead_zone) const;
    // Makes the controls of the style and actions now (the stick's place kept while a thumb holds
    // it).
    void rebuild();
    // Adds the Classic style's controls: the left stick and the DualShock 2's buttons.
    void classic_controls();
    // Adds the Arc style's controls: the stick or a d-pad, the options button, and the
    // actions shown now, each in its place.
    void arc_controls();
    // Adds the Arc style's stick, or a d-pad in its place when the context asks for one.
    void stick_controls();
    // The actions the Arc style shows now, in the game's order: those whose hint is up, each
    // replaced by the action that stands in for it (in its place, at its size), if any.
    [[nodiscard]] std::vector<TouchAction> shown_actions() const;
    // Adds the button of action `a` in `group`, sized as it asks (a small pill along the top).
    void add_action_control(const TouchAction& a, TouchGroup group);
    // Whether combination `index`, tapped and let go, still plays its presses.
    [[nodiscard]] bool combo_running(std::size_t index) const;
    // Whether a finger holds a button (not the stick, the camera or a drag).
    [[nodiscard]] bool button_held() const;
    // Takes in the waiting set when no finger holds a button.
    void take_waiting();

    // The controls of the style now; the stick, when there is one, is first.
    std::vector<TouchControl> m_controls;

    // Each control's offset from its group's centre and its radius, in window heights at scale 1.
    struct Member {
        float dx = 0.0f;
        float dy = 0.0f;
        float radius = 0.0f;
    };

    // Each control's Member, at the same index.
    std::vector<Member> m_members;
    // Each group's own place, set by the constructor.
    std::array<Place, kTouchGroups> m_places{};
    // How far the player moved each group, across and down, in window heights.
    std::array<std::array<float, 2>, kTouchGroups> m_offsets{};
    // Each group's size as the player set it; 1 its own.
    std::array<float, kTouchGroups> m_sizes = filled_sizes();
    // The group selected while editing; Count for none.
    TouchGroup m_selected = TouchGroup::Count;

    // Returns a size of 1 for every group.
    static constexpr std::array<float, kTouchGroups> filled_sizes() {
        std::array<float, kTouchGroups> sizes{};

        sizes.fill(1.0f);
        return sizes;
    }

    // The safe area at the left and right edges, in window heights.
    float m_safe_left = 0.0f;
    float m_safe_right = 0.0f;
    // The controls' size (set_scale()).
    float m_scale = kDefaultScale;
    // How fast a push turns the camera (set_look_speed()).
    float m_look_speed = 1.0f;
    // The camera's push now (push_look), before look()'s dead zone and floor.
    float m_look_x = 0.0f;
    float m_look_y = 0.0f;
    // The fingers on the screen now.
    std::vector<Finger> m_fingers;
    // The window's width over its height; 16:9 until set_aspect() says.
    float m_aspect = 16.0f / 9.0f;
    // Whether the pad is shown (visible()).
    bool m_visible = false;
    // Whether the player is moving the controls (set_editing()).
    bool m_editing = false;
    // The snapped lines (guide_x(), guide_y()); below 0, none.
    float m_guide_x = -1.0f;
    float m_guide_y = -1.0f;
    // A finger came down since the last idle(): it counts even if it lifted within the frame.
    bool m_touched = false;
    // When the screen was last touched, on SDL's clock (for kIdleHideMs).
    std::uint64_t m_last_touch_ms = 0;
    // Whether the options button is shown.
    bool m_menu_button = false;
    // A press of the options button take_menu_press() has not taken yet.
    bool m_menu_pressed = false;
    // The style shown.
    TouchStyle m_style = TouchStyle::Classic;
    // The context shown now: its actions and the hints up (set_actions()).
    std::vector<TouchAction> m_actions;
    std::vector<std::string> m_hints;
    // The context waiting for the fingers to leave the buttons.
    std::vector<TouchAction> m_next_actions;
    std::vector<std::string> m_next_hints;
    // Whether a d-pad stands in the stick's place, now and in the waiting context.
    bool m_dpad = false;
    bool m_next_dpad = false;
    // Whether a context is waiting (actions_waiting()).
    bool m_waiting = false;
    // The actions a tap has turned on (TouchAction::toggle), by id.
    std::vector<std::string> m_toggled;
    // When each control started being held (SDL's clock; 0 not held), and the clock's last read.
    std::vector<std::uint64_t> m_held_since;
    std::uint64_t m_now_ms = 0;
};

}  // namespace openrac::platform
