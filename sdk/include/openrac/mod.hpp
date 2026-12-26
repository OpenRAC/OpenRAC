// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the OpenRAC contributors
//
// The C++ layer of the mod interface (docs/port/MODS.md, section 11): header-only, C++17, compiled
// into the mod and never into the port. Everything here goes through openrac_mod.h's table, which
// stays the boundary; no exception crosses it.
//
// The header is laid out as: the includes, the error and log types, game memory, binds and the
// input state, the hook machinery (`detail`), the Mod itself, the stack frame, and last the macro
// that writes a mod's entry points. Each item says which interface version added it; the layer
// itself needs only the table of the interface the mod was built for.
//
//   #include "openrac/mod.hpp"
//   #include "openrac/games/rac1.hpp"
//
//   static void load(openrac::Mod& mod) {
//       if (mod.game() != "rac1") throw openrac::Error("this mod is for Ratchet & Clank");
//       const bool trace = mod.setting<bool>("trace");
//       mod.hook<openrac::rac1::Hero_TurnToHeading>(
//           [](auto original, int32_t m, float accel, float damping, float limit) {
//               original(m, accel, damping, limit);   // the game's own, or a mod's loaded earlier
//           });
//       mod.on_frame([] { /* once a game tick */ });
//   }
//   OPENRAC_MOD_CPP("my-mod", "0.1.0", load)
//
// One library is one mod: the layer keeps one openrac::Mod per library, and each hook point's
// callable in a static of its own (a load takes a hook point once; a later load of the same
// library starts afresh). An exception out of the
// load function becomes the mod's refusal (fail() with its message); one out of a hook or a
// callback is logged with the mod's id, and a hook then calls its original, so the game goes on
// (a hook that threw after calling the original has it called twice: do not throw there).
#ifndef OPENRAC_MOD_HPP
#define OPENRAC_MOD_HPP

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <exception>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "openrac/keys.h"
#include "openrac/openrac_mod.h"

// Keeps the layer's symbols out of the mod's exports: nothing of the layer is seen outside the mod's library, whatever the build's visibility: two mods
// that both use it never share its statics.
#if defined(_WIN32)
#define OPENRAC_MOD_HIDDEN
#else
#define OPENRAC_MOD_HIDDEN __attribute__((visibility("hidden")))
#endif

namespace openrac OPENRAC_MOD_HIDDEN {

// ----------------------------------------------------------------------------------------------
// Errors, log levels and game memory
// ----------------------------------------------------------------------------------------------

// A game address, as openrac_gaddr. Since 1.0.
using gaddr = openrac_gaddr;

// What load and the layer throw: its message is the mod's refusal, or the log's line. Since 1.0.
class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// The levels of Mod::log, from the most to the least talkative: the OPENRAC_LOG_* values. Since 1.0.
enum class LogLevel : int {
    Debug = OPENRAC_LOG_DEBUG,
    Info = OPENRAC_LOG_INFO,
    Warn = OPENRAC_LOG_WARN,
    Error = OPENRAC_LOG_ERROR,
};

// Game memory: typed reads and writes at game addresses. Reads and writes copy (any alignment);
// ref() gives an lvalue where the address is aligned for T. A view: it owns nothing, and the
// memory it views lasts for the life of the program. Since 1.0.
class Memory {
public:
    // Views the memory that begins at `base` (openrac_api.memory).
    explicit Memory(std::uint8_t* base) : m_base(base) {}

    // Returns the `T` at `address`, copied out; `T` is a plain value (trivially copyable).
    template <class T>
    T read(gaddr address) const {
        static_assert(std::is_trivially_copyable_v<T>, "game memory holds plain values");
        T value;
        std::memcpy(&value, m_base + address, sizeof value);
        return value;
    }

    // Copies `value` to `address`; `T` is a plain value (trivially copyable). It does not mark
    // anything the game caches: a value the game keeps elsewhere is the mod's to update.
    template <class T>
    void write(gaddr address, const T& value) const {
        static_assert(std::is_trivially_copyable_v<T>, "game memory holds plain values");
        std::memcpy(m_base + address, &value, sizeof value);
    }

    // Returns the `T` at `address` as an lvalue. The address must be aligned for `T`, and the
    // reference must not be kept across a level load (the level's program moves its globals).
    template <class T>
    T& ref(gaddr address) const {
        return *reinterpret_cast<T*>(m_base + address);
    }

    // Returns the host pointer to `address`.
    void* pointer(gaddr address) const { return m_base + address; }

    // Returns the host pointer to game address 0.
    std::uint8_t* base() const { return m_base; }

private:
    // The base of game memory: game address a is m_base + a. Not owned.
    std::uint8_t* m_base;
};

// ----------------------------------------------------------------------------------------------
// Binds and the input state (since 1.2)
// ----------------------------------------------------------------------------------------------

// Returns the bind (openrac/keys.h) a name is: a key, a mouse button or a wheel direction, by its
// name ("KeyW", "MouseLeft", "WheelUp"); OPENRAC_BIND_NONE (0) for a name of no bind. Since 1.2.
inline int bind_from_name(std::string_view name) {
    return openrac_bind_from_name_n(name.data(), name.size());
}

// Returns a bind's name, or an empty view for a bind of none. Since 1.2.
inline std::string_view bind_name(int bind) {
    return openrac_bind_to_name(bind);
}

// ----------------------------------------------------------------------------------------------
// What an overlay callback is given (interface 1.14, openrac_overlay)
// ----------------------------------------------------------------------------------------------

// Whether `overlay` has `set_blend`: the port that made it knows 1.33's blends, which `size` says,
// and the struct reaches the member. Check it before overlay_set_blend or any read of
// `overlay->set_blend`. Since 1.33.
inline bool overlay_has_set_blend(const openrac_overlay* overlay) {
    return overlay != nullptr
           && overlay->size >= offsetof(openrac_overlay, set_blend) + sizeof(overlay->set_blend)
           && overlay->set_blend != nullptr;
}

// Sets how the rectangles and text this callback draws next go over the frame
// (OPENRAC_OVERLAY_BLEND_*: _SUBTRACT takes the colour times its alpha from the frame, _ADD adds
// it) until the next call; each callback starts with _ALPHA. False for a port without it or a
// blend it does not have (the last one stays). Since 1.33.
inline bool overlay_set_blend(const openrac_overlay* overlay, std::uint32_t blend) {
    return overlay_has_set_blend(overlay) && overlay->set_blend(overlay->context, blend) != 0;
}

// Whether `overlay` has 1.41's members (image, image_quad, layer, aspect): the port that made it
// says so in `size`. Check it before overlay_image, overlay_image_quad or a read of those members.
// Since 1.41.
inline bool overlay_has_images(const openrac_overlay* overlay) {
    return overlay != nullptr
           && overlay->size >= offsetof(openrac_overlay, aspect) + sizeof(overlay->aspect)
           && overlay->image != nullptr && overlay->image_quad != nullptr;
}

// Which call this is: OPENRAC_OVERLAY_LAYER_TOP (over the finished frame), or
// OPENRAC_OVERLAY_LAYER_UNDER_HUD (under the game's 2D, for a mod that asked with
// OPENRAC_OVERLAY_UNDER_HUD). A port before 1.41 only has the top. Since 1.41.
inline std::uint32_t overlay_layer(const openrac_overlay* overlay) {
    return overlay_has_images(overlay) ? overlay->layer : OPENRAC_OVERLAY_LAYER_TOP;
}

// Draws the mod's picture `image` centred on (x, y), `w` by `h` in the picture's units down (it
// keeps its shape: w == h is square as shown), turned `angle` radians counter-clockwise, each texel
// times `rgba` (0xRRGGBBAA). False for a port without it. Since 1.41.
inline bool overlay_image(
    const openrac_overlay* overlay, int image, float x, float y, float w, float h,
    float angle = 0.0f, std::uint32_t rgba = 0xFFFFFFFFu
) {
    if (!overlay_has_images(overlay)) {
        return false;
    }
    overlay->image(overlay->context, image, x, y, w, h, angle, rgba);
    return true;
}

// Draws the mod's picture `image` over four corners (`xy`: top left, top right, bottom left,
// bottom right, in the picture's 512 x 448 units) from the places `uv` (0 to 1 from its top left).
// False for a port without it. Since 1.41.
inline bool overlay_image_quad(
    const openrac_overlay* overlay, int image, const float xy[8], const float uv[8],
    std::uint32_t rgba = 0xFFFFFFFFu
) {
    if (!overlay_has_images(overlay)) {
        return false;
    }
    overlay->image_quad(overlay->context, image, xy, uv, rgba);
    return true;
}

// The keyboard and mouse for the tick about to run (interface 1.2, openrac_input): a view of the
// port's state, renewed each tick. Cheap to copy; do not keep it past the tick it was read in.
class Input {
public:
    // Views the port's `state` (openrac_api.input()'s result).
    explicit Input(const openrac_input* state) : m_state(state) {}

    // Returns the C state, for what the accessors do not cover.
    const openrac_input& raw() const { return *m_state; }

    // Returns whether a bind (a key's HID usage, OPENRAC_BIND_*) is held now.
    bool held(int bind) const { return openrac_bind_held(m_state, bind) != 0; }

    // Returns whether a bind went down since the last tick.
    bool pressed(int bind) const { return openrac_bind_pressed(m_state, bind) != 0; }

    // Return the mouse's motion since the last tick, in the system's pixels (raw while captured).
    float mouse_dx() const { return m_state->mouse_dx; }

    float mouse_dy() const { return m_state->mouse_dy; }

    // Return the wheel's turn since the last tick, in notches (x > 0 right, y > 0 up).
    float wheel_x() const { return m_state->wheel_x; }

    float wheel_y() const { return m_state->wheel_y; }

    // Return whether the game's window has the keyboard, whether the cursor is captured, and
    // whether the port's own overlay has the input now (leave it alone then).
    bool focused() const { return m_state->focused != 0; }

    bool captured() const { return m_state->captured != 0; }

    bool overlay() const { return m_state->overlay != 0; }

    // Returns the tick counter: a new value is a new state.
    std::uint32_t tick() const { return m_state->tick; }

    // Since 1.3: returns whether the port's state reaches the pointer fields. False on a 1.2 port,
    // whose pointer_x(), pointer_y() and pointer_inside() then give 0, 0 and false.
    bool has_pointer() const { return m_state->size >= offsetof(openrac_input, reserved2); }

    // Since 1.3: return where the cursor is over the game's picture, 0..1 across and down
    // (pointer_x() * 512, pointer_y() * 416 is the game's 2D pixel), and whether it is over it.
    float pointer_x() const { return has_pointer() ? m_state->pointer_x : 0.0f; }

    float pointer_y() const { return has_pointer() ? m_state->pointer_y : 0.0f; }

    bool pointer_inside() const { return has_pointer() && m_state->pointer_inside != 0; }

private:
    // The port's state; not owned.
    const openrac_input* m_state;
};

// What a menu page's callback is given each frame (openrac_menu_frame): pad 0's buttons, by the
// OPENRAC_PAD_* bits. A view of the port's state, valid during the call. Since 1.5.
class MenuFrame {
public:
    // Wraps the port's state `frame`.
    explicit MenuFrame(const openrac_menu_frame& frame) : m_frame(&frame) {}

    // Return whether any of `buttons` is down now, or went down since the last frame.
    bool held(std::uint32_t buttons) const { return (m_frame->held & buttons) != 0; }

    bool pressed(std::uint32_t buttons) const { return (m_frame->pressed & buttons) != 0; }

    // Returns whether this is the first frame since the page opened.
    bool opened() const { return m_frame->opened != 0; }

    // Returns the port's state as it is.
    const openrac_menu_frame& raw() const { return *m_frame; }

private:
    // The port's state; not owned.
    const openrac_menu_frame* m_frame;
};

// Draws a mod's menu page during its callback: rectangles and text on a page of
// OPENRAC_MENU_WIDTH by OPENRAC_MENU_HEIGHT pixels, which starts each frame black. Since 1.5.
class MenuPage {
public:
    // The page's size in its own pixels.
    static constexpr int width = OPENRAC_MENU_WIDTH;
    static constexpr int height = OPENRAC_MENU_HEIGHT;

    // Draws through `api` for the mod `handle`.
    MenuPage(const openrac_api* api, openrac_mod* handle) : m_api(api), m_handle(handle) {}

    // Fills `w` by `h` pixels from (x, y), the top left, with `rgba` (OPENRAC_RGBA), blended.
    void rect(int x, int y, int w, int h, std::uint32_t rgba) const {
        m_api->menu_rect(m_handle, x, y, w, h, rgba);
    }

    // Writes `text` (ASCII) from (x, y), its top left, at `size` (1 to 8) in `rgba`.
    void text(int x, int y, int size, std::uint32_t rgba, const std::string& text) const {
        m_api->menu_text(m_handle, x, y, size, rgba, text.c_str());
    }

    // Writes `text` centred across the page, its top at y.
    void text_centred(int y, int size, std::uint32_t rgba, const std::string& text) const {
        this->text((width - text_width(text, size)) / 2, y, size, rgba, text);
    }

    // Returns how wide `text` is at `size`, in pixels: its longest line's characters, without the
    // last one's spacing column.
    static int text_width(std::string_view text, int size) {
        int longest = 0;
        int line = 0;
        for (const char c : text) {
            // A newline starts the next line's count.
            line = c == '\n' ? 0 : line + 1;
            longest = line > longest ? line : longest;
        }
        return longest > 0 ? (longest * OPENRAC_MENU_CHAR_WIDTH - 1) * size : 0;
    }

private:
    // The port's table and the mod's handle; not owned.
    const openrac_api* m_api;
    openrac_mod* m_handle;
};

// ----------------------------------------------------------------------------------------------
// Hooks: what the layer keeps for each hook point, and its thunks
// ----------------------------------------------------------------------------------------------

// A hook's way on: the function the replacement goes on to (the game's own, or the replacement of
// a mod loaded earlier), called like the hook point. Since 1.0.
template <class Signature>
class Original;

template <class R, class... A>
class Original<R(A...)> {
public:
    using fn = R (*)(A...);

    // Wraps the function `f` that the replacement goes on to.
    explicit Original(fn f) : m_fn(f) {}

    // Calls the original with `args`, as the game would have called the hook point.
    R operator()(A... args) const { return m_fn(args...); }

    // Returns the original as a plain function pointer.
    fn get() const { return m_fn; }

private:
    // What the replacement goes on to.
    fn m_fn;
};

// One loaded mod (Mod::mods, since 1.14): its index for the calls that take one, its manifest's id,
// name and version, what it is to a party (OPENRAC_PARTY_MOD_*) and how many settings it has.
struct ModEntry {
    int index = 0;
    std::string id;
    std::string name;
    std::string version;
    int party = OPENRAC_PARTY_MOD_GAMEPLAY;
    int settings = 0;
};

// One setting of a loaded mod (Mod::mod_settings, since 1.14).
struct ModSetting {
    std::string key;
    std::string name;
    std::string value;
    std::string shown;
    int party = OPENRAC_PARTY_SETTING_SHARED;
    bool is_default = false;
};

// What a setting of a loaded mod takes (openrac_mod_setting_info; Mod::mod_setting_info, since
// 1.43).
struct ModSettingInfo {
    std::uint32_t type = OPENRAC_SETTING_BOOL;  // an OPENRAC_SETTING_* type
    bool locked = false;                        // its mod keeps other mods from setting it
    bool live = false;        // a value set counts at once, not from the game's next start
    bool other_game = false;  // it is for another game, and cannot be set here
    std::optional<double> minimum;
    std::optional<double> maximum;
    std::optional<double> step;
    std::uint32_t max_length = 0;  // a string's most characters, 0 for no limit
    std::uint32_t binds = 0;       // a keybind's most inputs
    std::string fallback;          // its default, as ModSetting::value
    std::string description;
    std::string section;
    std::vector<std::pair<std::string, std::string>> choices;  // each one's value and name
};

// What a menu whose rows OpenRAC draws shows now (Mod::menu, since 1.43): openrac_menu_view with
// its rows. Its texts stay valid until the overlay callback it was read in returns.
struct MenuView {
    openrac_menu_view view{};
    std::vector<openrac_menu_row> rows;
};

class Mod;

// ----------------------------------------------------------------------------------------------
// Pages of the game's own menus (since 1.7)
// ----------------------------------------------------------------------------------------------

// One item of a page (openrac_ui_item), as the mod puts it in a UiContent. Since 1.7.
struct UiItem {
    std::uint32_t kind = OPENRAC_UI_BUTTON;  // OPENRAC_UI_BUTTON, _CHOICE or _TEXT
    std::uint32_t flags = 0;                 // OPENRAC_UI_DISABLED
    std::string label;
    std::vector<std::string> choices;  // a choice's values
    std::uint32_t choice = 0;          // the one shown

    // Return a button Cross chooses (dim and refused when not `enabled`), a line of text the
    // cursor passes over, and a choice of `choices` showing `choice`, which Left and Right step.
    static UiItem button(std::string label, bool enabled = true) {
        UiItem item;
        item.label = std::move(label);
        item.flags = enabled ? 0u : OPENRAC_UI_DISABLED;
        return item;
    }

    static UiItem text(std::string label) {
        UiItem item;
        item.kind = OPENRAC_UI_TEXT;
        item.label = std::move(label);
        return item;
    }

    static UiItem choice_of(std::string label, std::vector<std::string> choices, std::uint32_t choice) {
        UiItem item;
        item.kind = OPENRAC_UI_CHOICE;
        item.label = std::move(label);
        item.choices = std::move(choices);
        item.choice = choice;
        return item;
    }
};

// What a page shows (openrac_ui_content): its title, its list, and its footer's lines (none: the
// game's own hints). Since 1.7.
struct UiContent {
    std::string title;
    std::vector<UiItem> items;
    std::vector<std::string> footer;
};

// An event of a page (openrac_ui_event). A view of the port's, valid during the call. Since 1.7.
class UiEvent {
public:
    explicit UiEvent(const openrac_ui_event& event) : m_event(&event) {}

    // Returns what happened: OPENRAC_UI_SHOW ... OPENRAC_UI_HIDE.
    std::uint32_t kind() const { return m_event->kind; }

    // Returns whether it is `kind`.
    bool is(std::uint32_t kind) const { return m_event->kind == kind; }

    // Return the item it is about (-1 for none), the new choice or the answer (1 yes), the
    // question's tag, and the item under the cursor.
    int item() const { return m_event->item; }

    int value() const { return m_event->value; }

    std::uint32_t tag() const { return m_event->tag; }

    int cursor() const { return m_event->cursor; }

    // Returns the port's event as it is.
    const openrac_ui_event& raw() const { return *m_event; }

private:
    // The port's event; not owned.
    const openrac_ui_event* m_event;
};

// One of the mod's pages of the game's own menus (Mod::ui_page): set what it shows, open it, ask a
// question on it. Copyable; the page lives as long as the program. Since 1.7.
class UiPage {
public:
    // No page (id -1): every call is refused.
    UiPage() = default;

    // The page `id` of the mod `handle`, through `api`.
    UiPage(const openrac_api* api, openrac_mod* handle, int id) : m_api(api), m_handle(handle), m_id(id) {}

    // Returns the page's id.
    int id() const { return m_id; }

    // Puts `content` on the page. Throws openrac::Error when refused (no such page).
    void set(const UiContent& content) const {
        std::vector<std::vector<const char*>> choices;
        std::vector<openrac_ui_item> items;
        choices.reserve(content.items.size());
        items.reserve(content.items.size());

        // Each item with its choices' strings, which live as long as `content`.
        for (const UiItem& from : content.items) {
            auto& values = choices.emplace_back();
            for (const std::string& c : from.choices) {
                values.push_back(c.c_str());
            }
            openrac_ui_item item{};
            item.kind = from.kind;
            item.flags = from.flags;
            item.label = from.label.c_str();
            item.choices = values.empty() ? nullptr : values.data();
            item.choice_count = static_cast<std::uint32_t>(values.size());
            item.choice = from.choice;
            items.push_back(item);
        }

        std::vector<const char*> footer;
        for (const std::string& line : content.footer) {
            footer.push_back(line.c_str());
        }

        openrac_ui_content c{};
        c.size = sizeof c;
        c.title = content.title.c_str();
        c.items = items.empty() ? nullptr : items.data();
        c.item_count = static_cast<std::uint32_t>(items.size());
        c.footer = footer.empty() ? nullptr : footer.data();
        c.footer_count = static_cast<std::uint32_t>(footer.size());

        // A page that is not this mod's is refused.
        if (m_api == nullptr || m_api->ui_set(m_handle, m_id, &c) != OPENRAC_HOOK_OK) {
            throw Error("ui_set: refused (no such page)");
        }
    }

    // Return whether the port took it: shows this page (from another of the mod's on the screen,
    // or since 1.9 a main-menu item's page from the title's main menu), goes back a level, asks `question` on this page (answered by an OPENRAC_UI_ANSWER with
    // `tag`), plays a menu sound (OPENRAC_UI_SOUND_*).
    bool open() const { return m_api != nullptr && m_api->ui_open(m_handle, m_id) == OPENRAC_HOOK_OK; }

    bool back() const {
        return m_api != nullptr && m_api->ui_open(m_handle, OPENRAC_UI_GO_BACK) == OPENRAC_HOOK_OK;
    }

    bool confirm(const std::string& question, std::uint32_t tag = 0) const {
        return m_api != nullptr
               && m_api->ui_confirm(m_handle, m_id, question.c_str(), tag) == OPENRAC_HOOK_OK;
    }

    bool sound(int sound) const {
        return m_api != nullptr && m_api->ui_sound(m_handle, sound) == OPENRAC_HOOK_OK;
    }

    // Return the item under the cursor, after moving it to `item` (an item the cursor takes).
    int cursor() const { return m_api != nullptr ? m_api->ui_cursor(m_handle, m_id, -1) : -1; }

    int set_cursor(int item) const {
        return m_api != nullptr ? m_api->ui_cursor(m_handle, m_id, item < 0 ? -1 : item) : -1;
    }

private:
    const openrac_api* m_api = nullptr;
    openrac_mod* m_handle = nullptr;
    int m_id = -1;
};

namespace detail {

// Tells whether a hook point type declares an id (`static constexpr const char* id`).
template <class T, class = void>
struct HasId : std::false_type {};

template <class T>
struct HasId<T, std::void_t<decltype(T::id)>> : std::true_type {};

// Returns a hook point type's permanent id when it declares one, else its name.
template <class T>
constexpr const char* hook_id() {
    // The generated hook point types have an id that outlasts renames of the game's functions; a
    // hand-written one (a test's) has only a name.
    if constexpr (HasId<T>::value) {
        return T::id;
    } else {
        return T::name;
    }
}

// Returns the library's one mod (nullptr before load): made at load and never destroyed, because
// the port may call a hook or a callback while the program ends, after the library's statics
// would have gone. Only the game's thread touches it.
inline Mod*& instance() {
    static Mod* mod = nullptr;
    return mod;
}

// Logs an exception that a hook or a callback let out, under the mod's id; defined after Mod.
inline void report(const char* where, const char* what);

// One hook point a load took: the built-in mod that took it (nullptr for a mod in a library of its
// own) and the function that lets go of it.
struct Taken {
    const char* owner;
    void (*release)();
};

// Returns the list of what a load took, to be let go of before that mod's next load: a load that
// the port called again on a library it opened again before the system had unloaded it, or a
// test's. Never destroyed, for the reason of instance().
inline std::deque<Taken>& taken() {
    static auto* list = new std::deque<Taken>();
    return *list;
}

// Returns the built-in mod whose load runs now (nullptr for a mod in a library of its own).
inline const char*& loading() {
    static const char* owner = nullptr;
    return owner;
}

// Each hook point's replacement and original, one set per library: the statics of the specialisation
// below are the state, and the game's thread is the only one that touches them. Since 1.0.
template <class HookPoint, class Fn = typename HookPoint::fn>
struct Hook;

template <class HookPoint, class R, class... A>
struct Hook<HookPoint, R (*)(A...)> {
    // What a mod's replacement is: called with the way on, then the hook point's arguments.
    using Callable = std::function<R(Original<R(A...)>, A...)>;
    // The hook point's signature as a function pointer.
    using Fp = R (*)(A...);

    // Returns the slot of the mod's replacement; null until Mod::hook takes the point. Owned: the
    // slot is deleted by release().
    static Callable*& callable() {
        static Callable* c = nullptr;
        return c;
    }

    // Returns the slot of what the replacement goes on to; null until the point is taken.
    static Fp& original() {
        static Fp o = nullptr;
        return o;
    }

    // Lets go of the replacement and forgets the original, so the next load starts afresh.
    static void release() {
        delete callable();
        callable() = nullptr;
        original() = nullptr;
    }

    // The function the port calls in the hook point's place: runs the mod's replacement and, when
    // that throws, calls the original, so the game goes on.
    static R thunk(A... args) {
        const auto go_on = original();

        // An exception must not cross into the game's frames: log it, then fall through to the
        // game's own function.
        try {
            return (*callable())(Original<R(A...)>(go_on), args...);
        } catch (const std::exception& e) {
            report(HookPoint::name, e.what());
        } catch (...) {
            report(HookPoint::name, "an exception that is not a std::exception");
        }

        return go_on(args...);
    }
};

// What a mod's on_frame callback is.
using FrameCallable = std::function<void()>;

// What a mod's on_tick_boundary callback is.
using TickBoundaryCallable = std::function<void(std::uint32_t)>;

// What a mod's on_pad callback is.
using PadCallable = std::function<void(int port, std::uint8_t* report, int size)>;

// The openrac_frame_fn the port calls: runs the FrameCallable that `user` points at, and logs what
// it throws instead of letting it into the game's frame loop.
inline void frame_thunk(void* user) {
    // An exception must not cross into the game's frame loop.
    try {
        (*static_cast<FrameCallable*>(user))();
    } catch (const std::exception& e) {
        report("on_frame", e.what());
    } catch (...) {
        report("on_frame", "an exception that is not a std::exception");
    }
}

// The openrac_tick_boundary_fn the port calls: runs the callback and logs what it throws.
inline void tick_boundary_thunk(void* user, std::uint32_t tick) {
    try {
        (*static_cast<TickBoundaryCallable*>(user))(tick);
    } catch (const std::exception& e) {
        report("on_tick_boundary", e.what());
    } catch (...) {
        report("on_tick_boundary", "an exception that is not a std::exception");
    }
}

// The openrac_pad_fn the port calls: runs the PadCallable that `user` points at, and logs what it
// throws instead of letting it into the game's pad reading.
inline void pad_thunk(void* user, int port, std::uint8_t* report_bytes, int size) {
    // An exception must not cross into the game's pad reading.
    try {
        (*static_cast<PadCallable*>(user))(port, report_bytes, size);
    } catch (const std::exception& e) {
        report("on_pad", e.what());
    } catch (...) {
        report("on_pad", "an exception that is not a std::exception");
    }
}

// What a mod gives on_mod_settings: told the mod and its setting that changed. Since 1.43.
using SettingChangeCallable = std::function<void(int index, int setting)>;

// The openrac_mod_setting_fn the port calls: runs the callback and logs what it throws.
inline void setting_change_thunk(void* user, int index, int setting) {
    // An exception must not cross into the game's frame loop.
    try {
        (*static_cast<SettingChangeCallable*>(user))(index, setting);
    } catch (const std::exception& e) {
        report("on_mod_settings", e.what());
    } catch (...) {
        report("on_mod_settings", "an exception that is not a std::exception");
    }
}

// What a mod's menu page is: called each frame the page is open, it draws through the MenuPage
// and returns true to close the page. Since 1.5.
using MenuCallable = std::function<bool(const MenuPage& page, const MenuFrame& frame)>;

// A menu page as the layer keeps it: the callable, and the table and handle its MenuPage draws
// through.
struct MenuEntry {
    MenuCallable callable;
    const openrac_api* api;
    openrac_mod* handle;
};

// The openrac_menu_fn the port calls: runs the MenuEntry that `user` points at. An exception is
// logged and closes the page, so that a broken page never keeps the player in it.
inline int menu_thunk(void* user, const openrac_menu_frame* frame) {
    auto* entry = static_cast<MenuEntry*>(user);

    // An exception must not cross into the game's frame loop.
    try {
        const MenuPage page(entry->api, entry->handle);
        return entry->callable(page, MenuFrame(*frame)) ? OPENRAC_MENU_CLOSE : OPENRAC_MENU_STAY;
    } catch (const std::exception& e) {
        report("menu_entry", e.what());
    } catch (...) {
        report("menu_entry", "an exception that is not a std::exception");
    }

    return OPENRAC_MENU_CLOSE;
}

// What a mod's page of the game's own menus does with its events. Since 1.7.
using UiCallable = std::function<void(const UiPage& page, const UiEvent& event)>;

// A page as the layer keeps it: the callable, and the table and handle its UiPage goes through.
struct UiEntry {
    UiCallable callable;
    const openrac_api* api;
    openrac_mod* handle;
};

// The openrac_ui_fn the port calls: runs the UiEntry that `user` points at. An exception is
// logged; the page stays as it was.
inline void ui_thunk(void* user, int page, const openrac_ui_event* event) {
    auto* entry = static_cast<UiEntry*>(user);

    // An exception must not cross into the game's frame loop.
    try {
        entry->callable(UiPage(entry->api, entry->handle, page), UiEvent(*event));
    } catch (const std::exception& e) {
        report("ui_page", e.what());
    } catch (...) {
        report("ui_page", "an exception that is not a std::exception");
    }
}

}  // namespace detail

// ----------------------------------------------------------------------------------------------
// The mod
// ----------------------------------------------------------------------------------------------

// The mod as the port loaded it: the table, the handle, and what the mod takes of the game. One per
// library, made by OPENRAC_MOD_CPP at load; the game's thread is the only one that uses it.
// Not copyable: the port holds pointers into the callbacks it keeps. Since 1.0.
class Mod {
public:
    // Wraps the port's table and this mod's handle, as openrac_mod_load received them.
    Mod(const openrac_api* api, openrac_mod* handle) : m_api(api), m_handle(handle) {}

    Mod(const Mod&) = delete;
    Mod& operator=(const Mod&) = delete;

    // Returns the C table, for what the layer does not wrap.
    const openrac_api& api() const { return *m_api; }

    // Returns the port's handle for this mod, the first argument of the table's own functions.
    openrac_mod* handle() const { return m_handle; }

    // Return where the mod runs: the game's id ("rac1"), the disc's version ("pal", "ntsc"), the
    // platform ("macos-arm64", ...) and OpenRAC's version. Valid for the life of the program.
    std::string_view game() const { return m_api->game; }

    std::string_view version() const { return m_api->version; }

    std::string_view platform() const { return m_api->platform; }

    std::string_view openrac_version() const { return m_api->openrac_version; }

    // Return the port's interface version: at least what the mod was built for, else it is not
    // loaded. Check api_minor() before using anything newer than the minor the mod was built for.
    unsigned api_major() const { return m_api->api_major; }

    unsigned api_minor() const { return m_api->api_minor; }

    // Writes `text` to the session's log at `level`, after the mod's id.
    void log(LogLevel level, const std::string& text) const {
        m_api->log(m_handle, static_cast<int>(level), text.c_str());
    }

    // Write `text` to the log at the level the name says.
    void debug(const std::string& text) const { log(LogLevel::Debug, text); }

    void info(const std::string& text) const { log(LogLevel::Info, text); }

    void warn(const std::string& text) const { log(LogLevel::Warn, text); }

    void error(const std::string& text) const { log(LogLevel::Error, text); }

    // Says why the mod refuses to load, for status.json and the launcher. Only during load;
    // throwing an openrac::Error from load does the same.
    void fail(const std::string& reason) const { m_api->fail(m_handle, reason.c_str()); }

    // Returns a setting of the manifest's, as T: bool for "bool"; an integer type for "int"; float
    // or double for "float"; std::string for "choice" and "string". A key the manifest does not
    // declare, or of another type, gives 0, 0.0, false or "".
    template <class T>
    T setting(const char* key) const {
        // One branch per kind of setting the manifest has; the others are compiled out, and a
        // type that is none of them does not compile.
        if constexpr (std::is_same_v<T, bool>) {
            return m_api->setting_bool(m_handle, key) != 0;
        } else if constexpr (std::is_integral_v<T>) {
            return static_cast<T>(m_api->setting_int(m_handle, key));
        } else if constexpr (std::is_floating_point_v<T>) {
            return static_cast<T>(m_api->setting_float(m_handle, key));
        } else if constexpr (std::is_same_v<T, std::string>) {
            const char* text = m_api->setting_string(m_handle, key);

            return text != nullptr ? std::string(text) : std::string();
        } else {
            static_assert(
                sizeof(T) == 0, "setting<T>: bool, an integer, a floating type or std::string"
            );
        }
    }

    // Since 1.15: whether the port lets the mod set its own settings
    // (set_setting) and tells it of the launcher's changes (on_settings).
    bool has_settings_set() const {
      return m_api->api_minor >= 15 &&
             m_api->size >= offsetof(openrac_api, on_settings) + sizeof(void *);
    }

    // Since 1.15: sets the manifest's setting `key` to `value` for this run and
    // in the launcher's list of mods: bool for "bool"; an integer type for
    // "int"; float or double for "float"; a string for "choice", "string" and
    // "keybind". Returns false when the port refuses it (a key the manifest
    // does not declare, a setting of another type, a value out of its limits)
    // or has no such call.
    template <class T> bool set_setting(const char *key, const T &value) const {
      if (!has_settings_set()) {
        return false;
      }

      // One branch per kind of setting, as setting<T>.
      if constexpr (std::is_same_v<T, bool>) {
        return m_api->setting_set_bool(m_handle, key, value ? 1 : 0) ==
               OPENRAC_HOOK_OK;
      } else if constexpr (std::is_integral_v<T>) {
        return m_api->setting_set_int(m_handle, key,
                                      static_cast<std::int64_t>(value)) ==
               OPENRAC_HOOK_OK;
      } else if constexpr (std::is_floating_point_v<T>) {
        return m_api->setting_set_float(m_handle, key,
                                        static_cast<double>(value)) ==
               OPENRAC_HOOK_OK;
      } else if constexpr (std::is_convertible_v<const T &, std::string_view>) {
        const std::string text{std::string_view(value)};
        return m_api->setting_set_string(m_handle, key, text.c_str()) ==
               OPENRAC_HOOK_OK;
      } else {
        static_assert(
            sizeof(T) == 0,
            "set_setting<T>: bool, an integer, a floating type or a string");
      }
    }

    // Takes the hook point (a type of openrac/games/<game>.hpp) for `callable`, called as
    // callable(original, args...). Throws openrac::Error when the port has no such hook point, a
    // different signature, or the mod already took it. Only during load.
    template <class HookPoint, class F>
    void hook(F&& callable) {
        using H = detail::Hook<HookPoint>;

        // Ask by the permanent id where the type has one (the generated games/<game>.hpp do),
        // which lasts through renames of the game's functions; else by its name
        // (docs/port/MODS.md, section 4).
        const char* const asked = detail::hook_id<HookPoint>();

        // The statics of Hook hold one replacement per hook point, so a second take would
        // overwrite the first.
        if (H::callable() != nullptr) {
            throw Error(std::string(HookPoint::name) + ": this mod has already taken it");
        }

        H::callable() = new typename H::Callable(std::forward<F>(callable));

        void* original = nullptr;
        const int result = m_api->hook(
            m_handle, asked, HookPoint::signature, reinterpret_cast<void*>(&H::thunk), &original
        );

        // The port refused: drop the replacement so a later take can try again.
        if (result != OPENRAC_HOOK_OK) {
            delete H::callable();
            H::callable() = nullptr;
            throw Error(std::string(HookPoint::name) + ": " + hook_error(result));
        }

        H::original() = reinterpret_cast<typename H::Fp>(original);
        detail::taken().push_back({detail::loading(), &H::release});
    }

    // Returns what a hook point this mod took goes on to (as the callable's `original`), for
    // calling it from elsewhere in the mod (another hook, a callback); nullptr before the hook is
    // taken.
    template <class HookPoint>
    typename HookPoint::fn original() const {
        return detail::Hook<HookPoint>::original();
    }

    // Calls `callable()` after each game tick, in load order. Throws openrac::Error when refused.
    // Only during load.
    template <class F>
    void on_frame(F&& callable) {
        // A deque keeps the stored callable where it is as more are added: the port holds its
        // address.
        auto& stored = m_frames.emplace_back(std::forward<F>(callable));

        // The port refuses a callback once load is over.
        if (m_api->on_frame(m_handle, &detail::frame_thunk, &stored) != 0) {
            throw Error("on_frame: refused (only during load)");
        }
    }

    // Since 1.15: calls `callable()` after the tick in which the launcher
    // changed the mod's settings while the game runs; setting<T>() answers the
    // new values then. Throws openrac::Error when refused or the port has no
    // such call. Only during load.
    template <class F> void on_settings(F &&callable) {
      if (!has_settings_set()) {
        throw Error("on_settings: requires interface 1.15");
      }

      // As in on_frame, the port holds the address of the stored callable.
      auto &stored = m_frames.emplace_back(std::forward<F>(callable));

      // The port refuses a callback once load is over.
      if (m_api->on_settings(m_handle, &detail::frame_thunk, &stored) !=
          OPENRAC_HOOK_OK) {
        throw Error("on_settings: refused (only during load)");
      }
    }

    // Since 1.16: whether the port keeps a mod's data with the game's saves (save_data_set,
    // save_data, on_save_data).
    bool has_save_data() const {
        return m_api->api_minor >= 16
               && m_api->size >= offsetof(openrac_api, on_save_data) + sizeof(void*);
    }

    // Since 1.16: the mod's data for the game in progress, kept with each save the game writes
    // from now on (at most OPENRAC_SAVE_DATA_MAX bytes; none forgets it). Call it whenever the data
    // changes. Returns false when the port refuses it (too many bytes) or has no such call.
    bool save_data_set(const void* bytes, std::size_t size) const {
        return has_save_data() && size <= OPENRAC_SAVE_DATA_MAX
               && m_api->save_data_set(m_handle, bytes, static_cast<std::uint32_t>(size))
                      == OPENRAC_HOOK_OK;
    }

    bool save_data_set(const std::vector<std::uint8_t>& bytes) const {
        return save_data_set(bytes.data(), bytes.size());
    }

    // Since 1.16: the mod's data for the game in progress (what its save held, or what the mod set
    // since); empty for none, or a port without it.
    std::vector<std::uint8_t> save_data() const {
        if (!has_save_data()) {
            return {};
        }
        std::vector<std::uint8_t> bytes(m_api->save_data_get(m_handle, nullptr, 0));
        // It changes only on the game thread, between the two calls never.
        if (!bytes.empty()) {
            m_api->save_data_get(m_handle, bytes.data(), static_cast<std::uint32_t>(bytes.size()));
        }
        return bytes;
    }

    // Since 1.16: calls `callable()` after the tick in which the game in progress changed (a save
    // loaded, a new game started): save_data() answers its data then. Throws openrac::Error when
    // refused or the port has no such call. Only during load.
    template <class F>
    void on_save_data(F&& callable) {
        if (!has_save_data()) {
            throw Error("on_save_data: requires interface 1.16");
        }

        // As in on_frame, the port holds the address of the stored callable.
        auto& stored = m_frames.emplace_back(std::forward<F>(callable));

        // The port refuses a callback once load is over.
        if (m_api->on_save_data(m_handle, &detail::frame_thunk, &stored) != OPENRAC_HOOK_OK) {
            throw Error("on_save_data: refused (only during load)");
        }
    }

    // Since 1.17: whether the port asks the game's own collision query for the
    // mod.
    bool has_collision_line() const {
      return m_api->api_minor >= 17 &&
             m_api->size >=
                 offsetof(openrac_api, collision_line) + sizeof(void *);
    }

    // Since 1.17: the game's own segment query from `from` to `to` (the game's
    // units), as its shots ask it: `flags` OPENRAC_LINE_LEVEL and/or
    // OPENRAC_LINE_MOBYS, the moby in slot `ignore` passed over (-1 none).
    // Fills `out` (out.hit: something on the line, its point, normal, surface
    // and moby's slot). Returns false outside a level or on a port without it.
    bool collision_line(const float from[3], const float to[3],
                        openrac_line_hit &out,
                        std::uint32_t flags = OPENRAC_LINE_LEVEL |
                                              OPENRAC_LINE_MOBYS,
                        int ignore = -1) const {
      out = openrac_line_hit{};
      out.size = sizeof out;
      return has_collision_line() &&
             m_api->collision_line(from, to, flags, ignore, &out) ==
                 OPENRAC_HOOK_OK;
    }

    // Since 1.18: whether the port fixes props to a moby's joint (prop_attach).
    bool has_prop_attach() const {
      return m_api->api_minor >= 18 &&
             m_api->size >= offsetof(openrac_api, prop_attach) + sizeof(void *);
    }

    // Since 1.18: fixes the mod's prop `id` to joint `joint` of the moby in
    // slot `slot` (with OPENRAC_ATTACH_HELD in `flags`, one of the hero's
    // attach points as hero_held names them), drawn each frame at the joint's
    // frame times `offset` (column-major, in the joint's frame; null for none).
    // Returns false when refused or the port has no such call.
    bool prop_attach(int id, int slot, int joint, std::uint32_t flags = 0,
                     const float *offset = nullptr) const {
      return has_prop_attach() &&
             m_api->prop_attach(m_handle, id, slot, joint, flags, offset) ==
                 OPENRAC_HOOK_OK;
    }

    // Since 1.18: where the mod's prop `id` was drawn last, into `out`
    // (column-major, its mesh's coordinates to the world's; for a prop fixed
    // to a joint, the joint's frame then times its offset). Returns false for
    // a prop not posed or not drawn on its joint yet, or a port without it.
    bool prop_frame(int id, float out[16]) const {
      return m_api->api_minor >= 18 &&
             m_api->size >=
                 offsetof(openrac_api, prop_frame) + sizeof(void *) &&
             m_api->prop_frame(m_handle, id, out) == OPENRAC_HOOK_OK;
    }

    // Since 1.19: whether the port has switches and choices in a mod's
    // developer menu (developer_menu_switch, developer_menu_choice).
    bool has_menu_switches() const {
      return m_api->api_minor >= 19 &&
             m_api->size >=
                 offsetof(openrac_api, developer_menu_value) + sizeof(void *);
    }

    // Since 1.19: makes the developer menu item `action` a switch, or sets it,
    // on or off. The menu turns it over at once and queues `action`; read the
    // state with menu_value() at the tick boundary. Only during load (after
    // developer_menu) or from the tick boundary. Returns false when refused or
    // the port has no such call.
    bool menu_switch(std::uint32_t action, bool on) const {
      return has_menu_switches() &&
             m_api->developer_menu_switch(m_handle, action, on ? 1 : 0) ==
                 OPENRAC_HOOK_OK;
    }

    // Since 1.19: makes the developer menu item `action` a choice among
    // `count` values (copied), or sets them, `index` the one shown. The menu
    // moves it with its arrows at once and queues `action`. The same times and
    // results as menu_switch().
    bool menu_choice(std::uint32_t action, const char *const *values,
                     std::uint32_t count, std::uint32_t index) const {
      return has_menu_switches() &&
             m_api->developer_menu_choice(m_handle, action, values, count,
                                          index) == OPENRAC_HOOK_OK;
    }

    // Since 1.19: a switch's 0 or 1, a choice's index; -1 for a plain item,
    // an action the mod has not registered, or a port without switches.
    int menu_value(std::uint32_t action) const {
      return has_menu_switches()
                 ? m_api->developer_menu_value(m_handle, action)
                 : -1;
    }

    // Since 1.21: whether the port has hook_entry().
    bool has_hook_entry() const {
      return m_api->api_minor >= 21 &&
             m_api->size >= offsetof(openrac_api, hook_entry) + sizeof(void *);
    }

    // Since 1.21: the entry of a hook point (a type of openrac/games/<game>.hpp),
    // to call as the game calls it: the mods' replacements, this mod's too when it
    // took the point, then the game's own function. Asked by the type's permanent
    // id, the same on every disc. At any time. nullptr when the port has no such
    // hook point, another signature, or no hook_entry.
    template <class HookPoint>
    typename HookPoint::fn hook_entry() const {
      if (!has_hook_entry()) {
        return nullptr;
      }
      return reinterpret_cast<typename HookPoint::fn>(m_api->hook_entry(
          detail::hook_id<HookPoint>(), HookPoint::signature));
    }

    // Since 1.23: whether the port has moby_material().
    bool has_moby_material() const {
      return m_api->api_minor >= 23 &&
             m_api->size >= offsetof(openrac_api, moby_material) + sizeof(void *);
    }

    // Since 1.24: whether the port draws OPENRAC_MOBY_MATERIAL_OBSIDIAN.
    bool has_obsidian() const {
      return has_moby_material() && m_api->api_minor >= 24;
    }

    // Since 1.25: whether the port draws OPENRAC_MOBY_MATERIAL_ENERGY (and its levels).
    bool has_energy() const {
      return has_moby_material() && m_api->api_minor >= 25;
    }

    // Since 1.23: draws the live moby at `moby` with `material`
    // (OPENRAC_MOBY_MATERIAL_TINT, _PLATINUM, _OBSIDIAN since 1.24,
    // _ENERGY_AT(level) since 1.25, or _NONE to clear it) and `rgb` (0xRRGGBB,
    // 0xFFFFFF no tint; obsidian's glow colour, 0xFFFFFF its default; energy's
    // colour) until the game removes the moby, the level
    // changes or the mod clears it. Render-only: no game memory is written. At
    // any time. Returns false when refused or the port has no such call.
    bool moby_material(openrac_gaddr moby, std::uint32_t material,
                       std::uint32_t rgb = 0xFFFFFF) const {
      return has_moby_material() &&
             m_api->moby_material(m_handle, moby, material, rgb) ==
                 OPENRAC_HOOK_OK;
    }

    // Since 1.25: whether the port has moby_copy_check() and moby_copy().
    bool has_moby_copy() const {
      return m_api->api_minor >= 25 &&
             m_api->size >= offsetof(openrac_api, moby_copy) + sizeof(void *);
    }

    // Since 1.26: whether moby_copy()'s copies wake and fight with their squad (a 1.25
    // port's copies of a squad's enemies never woke).
    bool has_squad_copies() const {
      return has_moby_copy() && m_api->api_minor >= 26;
    }

    // Since 1.25: whether moby_copy() may copy the moby in `slot`: OPENRAC_COPY_OK, or
    // why not (OPENRAC_COPY_*); OPENRAC_HOOK_UNKNOWN for no moby there, outside a
    // level, once the level's own data is gone, or a port or game without copies. Ask
    // at the level's load (Going Commando: rac2.level.load).
    int moby_copy_check(int slot) const {
      return has_moby_copy() ? m_api->moby_copy_check(m_handle, slot)
                             : OPENRAC_HOOK_UNKNOWN;
    }

    // Since 1.25: makes copy `index` (0 the first) of the moby in `slot` at a clear
    // spot beside it, running on its own and dropping what its original drops. Returns
    // the copy's slot, or -1 (not allowed, no spot, no room, or no such call).
    int moby_copy(int slot, int index) const {
      const int copy =
          has_moby_copy() ? m_api->moby_copy(m_handle, slot, index) : OPENRAC_HOOK_UNKNOWN;
      return copy >= 0 ? copy : -1;
    }

    // Since 1.27: whether the port has moby_pool_raise() and moby_pool_status().
    bool has_moby_pool() const {
      return m_api->api_minor >= 27 &&
             m_api->size >= offsetof(openrac_api, moby_pool_status) + sizeof(void *);
    }

    // Since 1.27: asks for `extra` more spare moby slots in every level loaded from now on (at
    // most OPENRAC_MOBY_POOL_EXTRA_MAX). Ask in load(). Returns the slots granted, 0 for none
    // (or a port or game without the call).
    int moby_pool_raise(int extra) const {
      const int granted =
          has_moby_pool() ? m_api->moby_pool_raise(m_handle, extra) : OPENRAC_HOOK_UNKNOWN;
      return granted > 0 ? granted : 0;
    }

    // Since 1.27: fills `out` with the level's pool of spawned mobys as it is now. False outside
    // a level or with no such call.
    bool moby_pool_status(openrac_moby_pool& out) const {
      out = openrac_moby_pool{};
      out.size = sizeof out;
      return has_moby_pool() && m_api->moby_pool_status(m_handle, &out) == OPENRAC_HOOK_OK;
    }

    // Since 1.28: whether the port has menu_look() (developer_menu_look).
    bool has_menu_look() const {
      return m_api->api_minor >= 28 &&
             m_api->size >= offsetof(openrac_api, developer_menu_look) + sizeof(void *);
    }

    // Since 1.28: how the mod's tab row `action` looks besides its label: `flags`
    // (OPENRAC_DEVELOPER_MENU_INFO, _LOCKED), text at its right (`value`, null or "" for none), a
    // progress bar (0 to 1, negative for none) and an icon added with touch_icon (null or "" for
    // none). Strings are copied. Only during load (after developer_menu) or from the tick
    // boundary. Returns false when refused or the port has no such call.
    bool menu_look(std::uint32_t action, std::uint32_t flags, const char* value = nullptr,
                   float progress = -1.0f, const char* icon = nullptr) const {
      openrac_developer_menu_look look{};
      look.size = sizeof look;
      look.flags = flags;
      look.value = value;
      look.progress = progress;
      look.icon = icon;
      return has_menu_look() &&
             m_api->developer_menu_look(m_handle, action, &look) == OPENRAC_HOOK_OK;
    }

    // Since 1.28: the row `action` a plain row again. The same times and results as menu_look().
    bool menu_look_clear(std::uint32_t action) const {
      return has_menu_look() &&
             m_api->developer_menu_look(m_handle, action, nullptr) == OPENRAC_HOOK_OK;
    }

    // Since 1.10: whether the port has a tab of the mod's own in OpenRAC's menu (developer_menu,
    // take_developer_menu_action, developer_menu_set_label).
    bool has_developer_menu() const {
        return m_api->api_minor >= 10
               && m_api->size >= offsetof(openrac_api, developer_menu_set_label) + sizeof(void*);
    }

    // Since 1.10: adds the tab `title` to OpenRAC's menu with `count` rows (copied). Only during
    // load. Returns false when refused (a title or an action taken, a bad row) or the port has
    // none.
    bool developer_menu(
        const char* title, const openrac_developer_menu_item* items, std::uint32_t count
    ) const {
        return has_developer_menu()
               && m_api->developer_menu(m_handle, title, items, count) == OPENRAC_HOOK_OK;
    }

    // Since 1.10: the next row the player chose in the mod's tab, 0 when none is queued. Call it
    // from the tick boundary until it gives 0.
    std::uint32_t take_developer_menu_action() const {
        return has_developer_menu() ? m_api->take_developer_menu_action(m_handle) : 0;
    }

    // Since 1.10: the row `action`'s label, copied. False when refused or the port has none.
    bool developer_menu_set_label(std::uint32_t action, const char* label) const {
        return has_developer_menu()
               && m_api->developer_menu_set_label(m_handle, action, label) == OPENRAC_HOOK_OK;
    }

    // Since 1.22: whether the port has moby_visuals(), guest_text(), sprite_tint() and
    // pickup_animation().
    bool has_presentation() const {
        return m_api->api_minor >= 22
               && m_api->size >= offsetof(openrac_api, pickup_animation) + sizeof(void*);
    }

    // Since 1.22: the mod's render-only moby looks for this level load (`count` 0 clears them).
    // False for bad input or a port without it.
    bool moby_visuals(const openrac_moby_visual* visuals, int count) const {
        return has_presentation()
               && m_api->moby_visuals(m_handle, visuals, count) == OPENRAC_HOOK_OK;
    }

    // Since 1.43: whether a private visual definition can be registered on this port.
    bool has_visual_definitions() const {
        return m_api->api_minor >= 43
            && m_api->size >= offsetof(openrac_api, moby_visual_register) + sizeof(void*)
            && m_api->moby_visual_register != nullptr;
    }

    // Copies a private render definition; returns its moby_visuals identity, or -1 when refused.
    int moby_visual_register(const openrac_visual_definition& definition) const {
        return has_visual_definitions() ? m_api->moby_visual_register(m_handle, &definition) : -1;
    }

    // Since 1.22: a lasting copy of `text` (UTF-8) in game memory, for a text hook to return;
    // 0 at the limit or on a port without it.
    gaddr guest_text(const char* text) const {
        return has_presentation() ? m_api->guest_text(m_handle, text) : 0;
    }

    // Since 1.43: whether the port has guest_block().
    bool has_guest_block() const {
        return m_api->api_minor >= 43
               && m_api->size >= offsetof(openrac_api, guest_block) + sizeof(void*);
    }

    // Since 1.43: the mod's block `name` of `size` bytes in the game's RAM, zeroed when new and
    // kept across level loads; 0 when refused or on a port without it (openrac_mod.h, guest_block).
    gaddr guest_block(const char* name, std::uint32_t size, std::uint32_t align = 16) const {
        return has_guest_block() ? m_api->guest_block(m_handle, name, size, align) : 0;
    }

    // Since 1.43: whether the port has text_table().
    bool has_text_table() const {
        return m_api->api_minor >= 43
               && m_api->size >= offsetof(openrac_api, text_table) + sizeof(void*);
    }

    // Since 1.43: the game's texts as the mod gives them (openrac_text, in the game's own bytes):
    // replaces the mod's table, an empty one clears it. False for bad input or a port without it.
    bool text_table(const openrac_text* texts, int count) const {
        return has_text_table() && m_api->text_table(m_handle, texts, count) == OPENRAC_OK;
    }

    // The key of a line the game has no id for (OPENRAC_TEXT_LINE): the 32-bit FNV-1a of its
    // bytes, as the game has them in the disc's first language.
    static constexpr std::uint32_t text_line_key(std::string_view line) {
        std::uint32_t hash = 2166136261u;
        for (const char c : line) {
            hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
        }
        return hash;
    }

    // Since 1.22: tints the game's UI sprites `rgb` (0 to 128 a channel; UINT32_MAX: off) and
    // returns the tint before, to set back before the draw hook returns. UINT32_MAX on a port
    // without it.
    std::uint32_t sprite_tint(std::uint32_t rgb) const {
        return has_presentation() ? m_api->sprite_tint(m_handle, rgb) : UINT32_MAX;
    }

    // Since 1.22: plays a pickup's presentation (openrac_mod.h says each `kind`); 1 while it plays,
    // 0 for none or done, -1 busy. 0 on a port without it.
    int pickup_animation(int kind, int item) const {
        return has_presentation() ? m_api->pickup_animation(m_handle, kind, item) : 0;
    }

    // Since 1.29: whether the port has the weapon calls (on_weapon_fire(),
    // weapon_refire(), on_shot_end(), moby_spawn_live(), weapon_look(),
    // moby_status(), weapon_record()).
    bool has_weapon_shots() const {
      return m_api->api_minor >= 29 &&
             m_api->size >=
                 offsetof(openrac_api, weapon_record) + sizeof(void *);
    }

    // Since 1.29: `fn(user, shot)` for each shot the hero's weapon fires, after
    // the tick that made it. A plain function (the port keeps no state for a
    // lambda's capture). Only during load; false when refused or the port or
    // game has no such call.
    bool on_weapon_fire(openrac_weapon_fire_fn fn, void *user = nullptr) const {
      return has_weapon_shots() &&
             m_api->on_weapon_fire(m_handle, fn, user) == OPENRAC_HOOK_OK;
    }

    // Since 1.29: from within on_weapon_fire's call for `serial`, fires that
    // shot again through the game's own spawn, turned `yaw` radians about the
    // up axis and `pitch` up, at no ammo. Returns the copy's slot, or -1
    // (refused, the tick's cap, the pool, or no such call).
    int weapon_refire(std::uint32_t serial, float yaw,
                      float pitch = 0.0f) const {
      const int slot = has_weapon_shots()
                           ? m_api->weapon_refire(m_handle, serial, yaw, pitch)
                           : OPENRAC_HOOK_UNKNOWN;
      return slot >= 0 ? slot : -1;
    }

    // Since 1.29: `fn(user, end)` for each shot of the hero's weapons that
    // ended. Only during load; false when refused or there is no such call.
    bool on_shot_end(openrac_shot_end_fn fn, void *user = nullptr) const {
      return has_weapon_shots() &&
             m_api->on_shot_end(m_handle, fn, user) == OPENRAC_HOOK_OK;
    }

    // Since 1.29: a shot of class `oclass` the game runs itself, made by its
    // own spawn for the class at `position` with `velocity` (units a tick),
    // fired by `owner` (a slot, -1 the hero's gun) at `target` (a slot, -1
    // none), counting as weapon `item` (-1 the hero's in hand), with
    // OPENRAC_SPAWN_LIVE_* `flags`. Returns its slot, or -1.
    int moby_spawn_live(int oclass, const float position[3],
                        const float velocity[3], int owner = -1,
                        int target = -1, int item = -1,
                        std::uint32_t flags = 0) const {
      openrac_spawn_live spawn{};
      spawn.size = sizeof spawn;
      spawn.oclass = oclass;
      spawn.item = item;
      spawn.owner = owner;
      spawn.target = target;
      spawn.flags = flags;
      for (int i = 0; i < 3; ++i) {
        spawn.position[i] = position[i];
        spawn.velocity[i] = velocity[i];
      }
      const int slot = has_weapon_shots()
                           ? m_api->moby_spawn_live(m_handle, &spawn)
                           : OPENRAC_HOOK_UNKNOWN;
      return slot >= 0 ? slot : -1;
    }

    // Since 1.29: every shot of weapon `item` (and what it makes) drawn with
    // `material` (OPENRAC_MOBY_MATERIAL_*) in `rgb`; OPENRAC_MOBY_MATERIAL_NONE
    // clears it. False when refused.
    bool weapon_look(int item, std::uint32_t material,
                     std::uint32_t rgb = 0xFFFFFF) const {
      return has_weapon_shots() && m_api->weapon_look(m_handle, item, material,
                                                      rgb) == OPENRAC_HOOK_OK;
    }

    // Since 1.29: the moby in `slot` frozen or slowed (OPENRAC_MOBY_STATUS_*)
    // for `ticks` game ticks; OPENRAC_MOBY_STATUS_NONE ends it. False when
    // refused.
    bool moby_status(int slot, std::uint32_t status, int ticks) const {
      return has_weapon_shots() && m_api->moby_status(m_handle, slot, status,
                                                      ticks) == OPENRAC_HOOK_OK;
    }

    // Since 1.29: the game address of weapon `item`'s record in the level's
    // weapon table, 0 for none. The level's load writes it again.
    openrac_gaddr weapon_record(int item) const {
      return has_weapon_shots() ? m_api->weapon_record(m_handle, item) : 0;
    }

    // Since 1.30: whether the port has weapon_ignore_culling().
    bool has_weapon_culling() const {
      return m_api->api_minor >= 30 &&
             m_api->size >= offsetof(openrac_api, weapon_ignore_culling) +
                                sizeof(void *);
    }

    // Since 1.30: weapon `item`'s target picks take every enemy in range and in
    // sight, on screen or not (true), or the game's drawn ones again (false).
    // False when refused (a weapon the port does not know, or no such call).
    bool weapon_ignore_culling(int item, bool enabled = true) const {
      return has_weapon_culling() &&
             m_api->weapon_ignore_culling(m_handle, item, enabled ? 1 : 0) ==
                 OPENRAC_HOOK_OK;

    }

    // Since 1.31: whether the port draws a mod's overlay over the game's menus and scenes too
    // (on_overlay_phases()).
    bool has_overlay_phases() const {
        return m_api->api_minor >= 31
               && m_api->size >= offsetof(openrac_api, on_overlay_phases) + sizeof(void*);
    }

    // Since 1.31: `fn(user, overlay)` once a frame to draw over the game in the phases of `phases`
    // (OPENRAC_OVERLAY_PLAYING, _MENU, _SCENE, and _TITLE since 1.43; overlay->phase says which). It
    // replaces the mod's on_overlay(). Only during load; false when refused or the port has no such
    // call.
    bool on_overlay_phases(openrac_overlay_fn fn, void* user, std::uint32_t phases) const {
        return has_overlay_phases()
               && m_api->on_overlay_phases(m_handle, fn, user, phases) == OPENRAC_HOOK_OK;
    }

    // Since 1.31: whether the port gives the pad's buttons' labels (button_label()).
    bool has_button_label() const {
        return m_api->api_minor >= 31
               && m_api->size >= offsetof(openrac_api, button_label) + sizeof(void*);
    }

    // Since 1.31: the label of the pad's button `button` (one OPENRAC_PAD_* bit) for the player's
    // device now: the game's token (OPENRAC_UI_SQUARE ...) or name on a PlayStation pad, the
    // letter on a lettered pad, the bound key on the keyboard and mouse; its kind
    // (OPENRAC_BUTTONS_*) into `kind`. Empty, `kind` OPENRAC_HOOK_UNKNOWN, when the port has no
    // such call or `button` is not one button. Any time.
    std::string button_label(std::uint32_t button, int* kind = nullptr) const {
        char out[32] = {};
        const int k = has_button_label() ? m_api->button_label(m_handle, button, out, sizeof out)
                                         : OPENRAC_HOOK_UNKNOWN;
        if (kind != nullptr) {
            *kind = k;
        }
        return k >= 0 ? std::string(out) : std::string();
    }

    // Synchronous gameplay decisions. Since 1.40; register only during load.
    bool has_play_queries() const {
        return m_api->api_minor >= 40
               && m_api->size >= offsetof(openrac_api, on_play_query) + sizeof(void*)
               && m_api->on_play_query != nullptr;
    }

    void on_play_query(uint32_t kinds, openrac_play_query_fn fn, void* user) {
        if (!has_play_queries()
            || m_api->on_play_query(m_handle, kinds, fn, user) != OPENRAC_HOOK_OK) {
            throw Error("on_play_query: unsupported, conflicting kinds, or called outside load");
        }
    }

    // Calls `callable(tick)` after vertical-blank handlers. Snapshot calls are valid only here.
    // Since 1.6; only during load.
    template <class F>
    void on_tick_boundary(F&& callable) {
        if (!has_savestates()) {
            throw Error("on_tick_boundary: requires interface 1.6");
        }
        auto& stored = m_tick_boundaries.emplace_back(std::forward<F>(callable));
        if (m_api->on_tick_boundary(m_handle, &detail::tick_boundary_thunk, &stored) != 0) {
            throw Error("on_tick_boundary: refused (only during load)");
        }
    }

    // Since 1.6: returns whether the port offers tick-boundary and warm-snapshot calls.
    bool has_savestates() const {
        return m_api->api_minor >= 6
               && m_api->size >= offsetof(openrac_api, savestate_load) + sizeof(void*);
    }

    // The exact size of this build's warm, same-process snapshot. Since 1.6.
    std::size_t savestate_size() const {
        if (!has_savestates()) {
            throw Error("savestate_size: requires interface 1.6");
        }
        return m_api->savestate_size();
    }

    // Save/load only inside on_tick_boundary. Loading may be refused if the runtime allocated new
    // guest statics or strings after capture, since translated call sites cache their addresses.
    // Throws when called outside that boundary or when the port refuses the supplied blob. Since 1.6.
    void savestate_save(void* out, std::size_t size) const {
        if (!has_savestates()) {
            throw Error("savestate_save: requires interface 1.6");
        }
        if (m_api->savestate_save(out, size) != 0) {
            throw Error("savestate_save: refused");
        }
    }
    void savestate_load(const void* data, std::size_t size) const {
        if (!has_savestates()) {
            throw Error("savestate_load: requires interface 1.6");
        }
        if (m_api->savestate_load(data, size) != 0) {
            throw Error("savestate_load: refused");
        }
    }

    // Calls `callable(port, report, size)` for each pad report, before the game reads it: the
    // callable may change the report's bytes. Throws openrac::Error when refused. Only during load.
    template <class F>
    void on_pad(F&& callable) {
        // As in on_frame, the port holds the address of the stored callable.
        auto& stored = m_pads.emplace_back(std::forward<F>(callable));

        // The port refuses a callback once load is over.
        if (m_api->on_pad(m_handle, &detail::pad_thunk, &stored) != 0) {
            throw Error("on_pad: refused (only during load)");
        }
    }

    // Returns a game function by its name in this disc's build, as Fn (a function pointer type);
    // nullptr when there is none. required_function throws openrac::Error instead.
    template <class Fn>
    Fn function(const char* name) const {
        static_assert(
            std::is_pointer_v<Fn> && std::is_function_v<std::remove_pointer_t<Fn>>,
            "function<Fn>: Fn is a function pointer type"
        );

        return reinterpret_cast<Fn>(m_api->function(name));
    }

    template <class Fn>
    Fn required_function(const char* name) const {
        Fn f = function<Fn>(name);

        // The disc's build has no such function: the mod cannot run on it, so refuse the load.
        if (f == nullptr) {
            throw Error(std::string("this disc's build has no function ") + name);
        }

        return f;
    }

    // Returns the function at a code address of the level loaded now, as Fn; nullptr when there is
    // none.
    template <class Fn>
    Fn function_at(gaddr address) const {
        return reinterpret_cast<Fn>(m_api->function_at(address));
    }

    // Since 1.2: returns whether the port offers the keyboard and mouse (input(), take_input(),
    // capture_mouse()): a mod built for 1.2 is loaded only by a port that does, so a mod that
    // wants to run on 1.1 checks this first.
    bool has_input() const {
        return m_api->api_minor >= 2
               && m_api->size >= offsetof(openrac_api, capture_mouse) + sizeof(void*);
    }

    // Since 1.2: returns the keyboard and mouse for the tick about to run.
    Input input() const { return Input(m_api->input()); }

    // Since 1.2: takes the keyboard (OPENRAC_INPUT_KEYBOARD) and or the mouse from the port's own
    // use of them in play: the mod presses pad 0's buttons through on_pad. Throws openrac::Error
    // when refused. Only during load.
    void take_input(std::uint32_t devices) {
        // The port hands the devices over during load only.
        if (m_api->take_input(m_handle, devices) != 0) {
            throw Error("take_input: refused (only during load)");
        }
    }

    // Since 1.2: asks for the cursor captured (hidden, motion relative) or let go. The port may let
    // it go anyway (window not focused, overlay open). Any time.
    void capture_mouse(bool capture) const { m_api->capture_mouse(m_handle, capture ? 1 : 0); }

    // Since 1.4: returns whether the port offers the graphics context, views
    // and the Vulkan device (graphics(), on_views(), setup_vulkan()): a mod
    // that wants to run on 1.3 checks this first.
    bool has_views() const {
      return m_api->api_minor >= 4 &&
             m_api->size >=
                 offsetof(openrac_api, setup_vulkan) + sizeof(void *);
    }

    // Since 1.4: returns what the port draws with (openrac_graphics); its
    // backend is OPENRAC_GRAPHICS_NONE before the window opens.
    const openrac_graphics &graphics() const { return *m_api->graphics(); }

    // Since 1.4: has the port draw the views `source` asks for each frame
    // (openrac_view_source, sdk/docs/views.md). Throws openrac::Error when
    // refused. Only during load.
    void on_views(const openrac_view_source &source) {
      openrac_view_source sized = source;
      sized.size = sizeof sized;

      // One mod has the views, and only from its load.
      if (const int result = m_api->on_views(m_handle, &sized);
          result != OPENRAC_HOOK_OK) {
        throw Error(std::string("on_views: ") + views_error(result));
      }
    }

    // Since 1.4: has the port make its Vulkan device through `setup`
    // (openrac_vulkan_setup); the manifest says "vulkan_device": true. Throws
    // openrac::Error when refused. Only during load.
    void setup_vulkan(const openrac_vulkan_setup &setup) {
      openrac_vulkan_setup sized = setup;
      sized.size = sizeof sized;

      // One mod makes the device, and only from its load.
      if (const int result = m_api->setup_vulkan(m_handle, &sized);
          result != OPENRAC_HOOK_OK) {
        throw Error(std::string("setup_vulkan: ") + views_error(result));
      }
    }

    // Since 1.5: returns whether the port offers menu entries and pages (menu_entry()): a mod
    // that wants to run on 1.4 checks this first.
    bool has_menu() const {
        return m_api->api_minor >= 5
               && m_api->size >= offsetof(openrac_api, menu_text) + sizeof(void*);
    }

    // Since 1.5: adds an entry named `label` to the game's front-end menu that opens a page drawn
    // by `callable(page, frame)` each frame, which returns true to close it (MenuCallable).
    // Throws openrac::Error when refused. Only during load.
    template <class F>
    void menu_entry(const char* label, F&& callable) {
        // As in on_frame, the port holds the address of the stored entry.
        auto& stored = m_menus.emplace_back(
            detail::MenuEntry{detail::MenuCallable(std::forward<F>(callable)), m_api, m_handle}
        );

        // The port refuses an entry once load is over, and past its most.
        if (const int result = m_api->menu_entry(m_handle, label, &detail::menu_thunk, &stored);
            result != OPENRAC_HOOK_OK) {
            throw Error(
                result == OPENRAC_HOOK_TOO_LATE ? "menu_entry: refused (only during load)"
                                                : "menu_entry: refused (no label, or too many)"
            );
        }
    }

    // Since 1.7: returns whether the port offers pages of the game's own menus (ui_page(),
    // ui_main_item()): a mod that wants to run on 1.6 checks this first.
    bool has_ui() const {
        return m_api->api_minor >= 7 && m_api->size >= offsetof(openrac_api, ui_sound) + sizeof(void*);
    }

    // Since 1.7: makes a page of the game's own menus whose events go to `callable(page, event)`
    // (UiCallable), with `flags` (OPENRAC_UI_OWN_BACK). Throws openrac::Error when refused. Only
    // during load.
    template <class F>
    UiPage ui_page(F&& callable, std::uint32_t flags = 0) {
        if (!has_ui()) {
            throw Error("ui_page: requires interface 1.7");
        }

        // As in on_frame, the port holds the address of the stored entry.
        auto& stored = m_pages.emplace_back(
            detail::UiEntry{detail::UiCallable(std::forward<F>(callable)), m_api, m_handle}
        );
        const int id = m_api->ui_page(m_handle, flags, &detail::ui_thunk, &stored);

        // The port refuses a page once load is over, and past its most.
        if (id < 0) {
            m_pages.pop_back();
            throw Error(
                id == OPENRAC_HOOK_TOO_LATE ? "ui_page: refused (only during load)"
                                            : "ui_page: refused (too many pages)"
            );
        }

        return UiPage(m_api, m_handle, id);
    }

    // Since 1.7: adds an item named `label` to the title's main menu after its own `after`
    // (OPENRAC_UI_NEW_GAME, _LOAD_GAME, _OPTIONS), opening `page`. Throws openrac::Error when
    // refused. Only during load.
    void ui_main_item(const char* after, const char* label, const UiPage& page) {
        if (!has_ui()) {
            throw Error("ui_main_item: requires interface 1.7");
        }

        // Refused once load is over, for an unknown item or another mod's page, and past the most.
        if (const int result = m_api->ui_main_item(m_handle, after, label, page.id());
            result != OPENRAC_HOOK_OK) {
            throw Error(
                result == OPENRAC_HOOK_TOO_LATE
                    ? "ui_main_item: refused (only during load)"
                    : "ui_main_item: refused (unknown item, no label, not the mod's page, or too many)"
            );
        }
    }

    // Since 1.8: returns whether the port offers play (play_status() ... save_read()), multiplayer's
    // calls, for this game: a mod that wants to run on 1.7, or on a game without them, checks this
    // first. Without it the play calls below answer nothing (a status of OPENRAC_PLAY_NONE, no pose,
    // no figure, no save).
    bool has_play() const {
        if (m_api->api_minor < 8 || m_api->size < offsetof(openrac_api, save_read) + sizeof(void*)) {
            return false;
        }
        openrac_play_status status{};
        status.size = sizeof status;
        return m_api->play_status(&status) == OPENRAC_HOOK_OK;
    }

    // Since 1.8: what the game is doing now (openrac_play_status: its phase, level, loads).
    openrac_play_status play_status() const {
        openrac_play_status status{};
        status.size = sizeof status;
        status.level = -1;
        if (m_api->api_minor >= 8) {
            m_api->play_status(&status);
        }
        return status;
    }

    // Since 1.8: the name of the game's level `level`, empty for none.
    std::string level_name(int level) const {
        const char* name = m_api->api_minor >= 8 ? m_api->level_name(level) : nullptr;
        return name != nullptr ? name : "";
    }

    // Since 1.8: the hero's pose into `out`; false when there is no hero now.
    bool hero_pose(openrac_pose& out) const {
        out = openrac_pose{};
        out.size = sizeof out;
        return m_api->api_minor >= 8 && m_api->hero_pose(&out) == OPENRAC_HOOK_OK;
    }

    // Since 1.8: a figure that looks like the hero, in the level (figure_create): its id, or -1
    // when there is none to have (no level, no room).
    int figure_create() const {
        const int id = m_api->api_minor >= 8 ? m_api->figure_create(m_handle) : OPENRAC_HOOK_UNKNOWN;
        return id >= 0 ? id : -1;
    }

    // Since 1.8: puts figure `id` in `pose` (its size set here); false for a figure gone with its
    // level (make another).
    bool figure_pose(int id, const openrac_pose& pose) const {
        openrac_pose p = pose;
        p.size = sizeof p;
        return m_api->api_minor >= 8 && m_api->figure_pose(m_handle, id, &p) == OPENRAC_HOOK_OK;
    }

    // Since 1.8: takes figure `id` out of the level; false for one gone already.
    bool figure_remove(int id) const {
        return m_api->api_minor >= 8 && m_api->figure_remove(m_handle, id) == OPENRAC_HOOK_OK;
    }

    // Since 1.8: from the front end, a new game in `level` (no save), or `save` continued (in its
    // own level, or `level` when 0 or more), after this frame. Returns OPENRAC_HOOK_OK,
    // OPENRAC_HOOK_TAKEN (one is pending) or OPENRAC_HOOK_UNKNOWN (refused).
    int play_start(int level, const std::vector<std::uint8_t>& save = {}) const {
        if (m_api->api_minor < 8) {
            return OPENRAC_HOOK_UNKNOWN;
        }
        return m_api->play_start(
            m_handle, level, save.empty() ? nullptr : save.data(), save.size()
        );
    }

    // Since 1.8: in a level, leaves it for `level` after this frame; as play_start's results.
    int play_travel(int level) const {
        return m_api->api_minor >= 8 ? m_api->play_travel(m_handle, level) : OPENRAC_HOOK_UNKNOWN;
    }

    // Since 1.8: the game's progress now as a save, empty for none.
    std::vector<std::uint8_t> save_capture() const {
        if (m_api->api_minor < 8) {
            return {};
        }
        std::vector<std::uint8_t> bytes(m_api->save_capture(nullptr, 0));
        // The size asked first; the progress the same a moment later, on the same thread.
        if (!bytes.empty() && m_api->save_capture(bytes.data(), bytes.size()) != bytes.size()) {
            bytes.clear();
        }
        return bytes;
    }

    // Since 1.8: what the memory card's save `slot` holds, into `out`: 1 a save, 0 an empty slot,
    // -1 past the last.
    int save_slot(int slot, openrac_save_info& out) const {
        out = openrac_save_info{};
        out.size = sizeof out;
        return m_api->api_minor >= 8 ? m_api->save_slot(slot, &out) : -1;
    }

    // Since 1.8: the bytes of the memory card's save `slot`, for play_start; empty for none.
    std::vector<std::uint8_t> save_read(int slot) const {
        if (m_api->api_minor < 8) {
            return {};
        }
        std::vector<std::uint8_t> bytes(m_api->save_read(slot, nullptr, 0));
        if (!bytes.empty() && m_api->save_read(slot, bytes.data(), bytes.size()) != bytes.size()) {
            bytes.clear();
        }
        return bytes;
    }

    // Whether the port has interface 1.11's calls (data_dir, save_slot_current).
    bool has_api_11() const {
        return m_api->api_minor >= 11
               && m_api->size >= offsetof(openrac_api, save_slot_current) + sizeof(void*);
    }

    // Since 1.11: the mod's own folder for the files it keeps (beside the memory cards, made by the
    // port), empty for none.
    std::string data_dir() const {
        const char* dir = has_api_11() ? m_api->data_dir(m_handle) : nullptr;
        return dir != nullptr ? dir : "";
    }

    // Since 1.11: the memory card slot the game in progress saves into (the one it was loaded from
    // or last saved to), -1 for none.
    int save_slot_current() const { return has_api_11() ? m_api->save_slot_current() : -1; }

    // Whether the port has interface 1.12's calls: the hero moved by the mod (hero_set_pose), the
    // collision triangles, props, sounds, the camera, heat haze and HUD text. has_hero_drive(),
    // has_collision(), has_props(), has_sounds() and has_camera() say the same for each part.
    bool has_api_12() const {
        return m_api->api_minor >= 12
               && m_api->size >= offsetof(openrac_api, hero_hurt) + sizeof(void*);
    }
    bool has_hero_drive() const { return has_api_12(); }
    bool has_collision() const { return has_api_12(); }
    bool has_props() const { return has_api_12(); }
    bool has_sounds() const { return has_api_12(); }

    // Since 1.12: puts the hero in `pose` (its size set here), from the mod's replacement of the
    // hero's update (rac1.player.update), which then does not call the original: his place,
    // rotation, velocity and animation, and what the update does after his movement to show him.
    // False outside a level, or for a mod that has not taken that hook point.
    bool hero_set_pose(const openrac_pose& pose) const {
        openrac_pose p = pose;
        p.size = sizeof p;
        return has_api_12() && m_api->hero_set_pose(m_handle, &p) == OPENRAC_HOOK_OK;
    }

    // Since 1.12: the collision triangles inside the box [lo, hi] (the level's, then the mobys'
    // with collision, in a stable order), up to `max` of them.
    std::vector<openrac_collision_triangle> collision_triangles(
        const float lo[3], const float hi[3], int max = 4096
    ) const {
        std::vector<openrac_collision_triangle> out;
        if (!has_api_12() || max <= 0) {
            return out;
        }
        out.resize(static_cast<std::size_t>(max));
        const int n = m_api->collision_triangles(lo, hi, out.data(), max);
        out.resize(static_cast<std::size_t>(std::clamp(n, 0, max)));
        return out;
    }

    // Since 1.12: a prop of the mesh `mesh_path` (a .glb in the mod's folder) in the level: its
    // id, or -1 (no level, no such file, no room).
    int prop_create(const std::string& mesh_path) const {
        const int id = has_api_12() ? m_api->prop_create(m_handle, mesh_path.c_str())
                                    : OPENRAC_HOOK_UNKNOWN;
        return id >= 0 ? id : -1;
    }

    // Since 1.12: places prop `id` at `position`, turned by the unit quaternion `rotation` (x, y, z,
    // w) and scaled by `scale`; false for a prop gone with its level (make another).
    bool prop_pose(int id, const float position[3], const float rotation[4], float scale = 1.0f) const {
        openrac_prop_pose p{};
        p.size = sizeof p;
        std::copy(position, position + 3, p.position);
        std::copy(rotation, rotation + 4, p.rotation);
        p.scale = scale;
        return has_api_12() && m_api->prop_pose(m_handle, id, &p) == OPENRAC_HOOK_OK;
    }

    // Since 1.12: places prop `id` by a 4 by 4 matrix, column-major.
    bool prop_pose(int id, const float matrix[16]) const {
        openrac_prop_pose p{};
        p.size = sizeof p;
        p.flags = OPENRAC_PROP_MATRIX;
        std::copy(matrix, matrix + 16, p.matrix);
        return has_api_12() && m_api->prop_pose(m_handle, id, &p) == OPENRAC_HOOK_OK;
    }

    // Since 1.12: places prop `id` by a matrix, its colour times `tint` (RGBA) and drawn as `blend`
    // says (OPENRAC_PROP_OPAQUE, _ALPHA or _ADD): a glow or a spark.
    bool prop_pose(int id, const float matrix[16], const float tint[4], uint32_t blend) const {
        openrac_prop_pose p{};
        p.size = sizeof p;
        p.flags = OPENRAC_PROP_MATRIX | OPENRAC_PROP_TINT;
        std::copy(matrix, matrix + 16, p.matrix);
        std::copy(tint, tint + 4, p.tint);
        p.blend = blend;
        return has_api_12() && m_api->prop_pose(m_handle, id, &p) == OPENRAC_HOOK_OK;
    }

    // Since 1.12: hides prop `id` or shows it again; takes it out of the level.
    bool prop_hide(int id, bool hidden = true) const {
        return has_api_12() && m_api->prop_hide(m_handle, id, hidden ? 1 : 0) == OPENRAC_HOOK_OK;
    }
    bool prop_remove(int id) const {
        return has_api_12() && m_api->prop_remove(m_handle, id) == OPENRAC_HOOK_OK;
    }

    // Since 1.33: whether the port skins props (prop_set_skin).
    bool has_prop_skin() const {
        return m_api->api_minor >= 32
               && m_api->size >= offsetof(openrac_api, prop_set_skin) + sizeof(void*);
    }

    // Since 1.33: skins prop `id` with `joint_count` joint matrices of 16 floats each, column-major
    // (see openrac_api.prop_set_skin for the one convention: joint j's matrix takes the mesh's
    // bind-pose vertex to where the joint puts it, in the mesh's own coordinates, so the identity
    // is the bind pose; prop_pose's matrix is applied after). Held until the next call. False for
    // a prop that is not the mod's or went with its level, a count past OPENRAC_PROP_JOINTS_MAX, a
    // value that is not a number, or a port without it. `joint_matrices` must hold 16 * joint_count
    // floats: the port reads that many, and cannot check it.
    bool prop_set_skin(int id, const float* joint_matrices, std::size_t joint_count) const {
        return has_prop_skin() && joint_count <= OPENRAC_PROP_JOINTS_MAX
               && m_api->prop_set_skin(
                      m_handle, id, joint_matrices, static_cast<uint32_t>(joint_count)
                  ) == OPENRAC_HOOK_OK;
    }

    // Since 1.33: the same, with the matrices in one vector. Its size must be a whole number of
    // joints (16 floats each); any other size is refused here, and nothing is changed.
    bool prop_set_skin(int id, const std::vector<float>& joint_matrices) const {
        return joint_matrices.size() % 16 == 0
               && prop_set_skin(id, joint_matrices.data(), joint_matrices.size() / 16);
    }

    // Since 1.33: takes prop `id`'s skin off: drawn in its bind pose again.
    bool prop_clear_skin(int id) const {
        return has_prop_skin() && m_api->prop_set_skin(m_handle, id, nullptr, 0) == OPENRAC_HOOK_OK;
    }

    // Since 1.33: whether the port draws a moby with a mesh of the mod's (model_create,
    // moby_model_slot).
    bool has_moby_models() const {
        return m_api->api_minor >= 32
               && m_api->size >= offsetof(openrac_api, moby_model_slot) + sizeof(void*);
    }

    // Since 1.33: makes a model of the .glb `mesh_path` (in the mod's folder) for moby_model_slot:
    // its handle, or -1 outside a level, for a path the port refuses, past OPENRAC_MODELS_MAX, or
    // on a port without it. It goes with its level.
    int model_create(const std::string& mesh_path) const {
        const int model = has_moby_models() ? m_api->model_create(m_handle, mesh_path.c_str())
                                            : OPENRAC_HOOK_UNKNOWN;
        return model >= 0 ? model : -1;
    }

    // Since 1.33: draws the moby in array `slot` with `model` instead of its class's model (see
    // openrac_api.moby_model_slot). `matrix` takes the mesh into the moby's model space (null: the
    // identity). Returns OPENRAC_HOOK_OK, _UNKNOWN or _TAKEN (another mod's moby).
    int moby_model_slot(int slot, int model, const float* matrix = nullptr) const {
        if (!has_moby_models()) {
            return OPENRAC_HOOK_UNKNOWN;
        }
        openrac_moby_model m{};
        m.size = sizeof m;
        m.model = model;
        for (int i = 0; i < 16; ++i) {
            m.matrix[i] = matrix != nullptr ? matrix[i] : (i % 5 == 0 ? 1.0f : 0.0f);
        }
        return m_api->moby_model_slot(m_handle, slot, &m);
    }

    // Since 1.33: gives the moby in array `slot` its own model back.
    bool moby_model_clear(int slot) const {
        return moby_model_slot(slot, -1) == OPENRAC_HOOK_OK;
    }

    // Since 1.33: whether the port draws every moby of a class with a mesh of the mod's
    // (moby_model_class).
    bool has_moby_model_class() const {
        return m_api->api_minor >= 32
               && m_api->size >= offsetof(openrac_api, moby_model_class) + sizeof(void*);
    }

    // Since 1.33: draws every moby of class `oclass` in `scope` (OPENRAC_MODEL_WORLD, _MENU or both)
    // with `model`: the game's own pictures of the item too, in the menu scope (see
    // openrac_api.moby_model_class). Returns OPENRAC_HOOK_OK, _UNKNOWN or _TAKEN (another mod's).
    int moby_model_class(int oclass, uint32_t scope, int model, const float* matrix = nullptr) const {
        if (!has_moby_model_class()) {
            return OPENRAC_HOOK_UNKNOWN;
        }
        openrac_moby_model m{};
        m.size = sizeof m;
        m.model = model;
        for (int i = 0; i < 16; ++i) {
            m.matrix[i] = matrix != nullptr ? matrix[i] : (i % 5 == 0 ? 1.0f : 0.0f);
        }
        return m_api->moby_model_class(m_handle, oclass, scope, &m);
    }

    // Since 1.33: gives the class its own model back in `scope`.
    bool moby_model_class_clear(int oclass, uint32_t scope) const {
        return moby_model_class(oclass, scope, -1) == OPENRAC_HOOK_OK;
    }

    // Since 1.34: whether the port draws OPENRAC_MOBY_MATERIAL_PAINT (and its glow levels).
    bool has_paint() const {
        return has_moby_material() && m_api->api_minor >= 34;
    }

    // Since 1.38: whether the port draws OPENRAC_MOBY_MATERIAL_PAINT_ACCENT_AT: paint whose
    // strongly saturated texels (a visor, lamps) take a second colour.
    bool has_paint_accent() const {
        return has_paint() && m_api->api_minor >= 38;
    }

    // Since 1.39: whether the port takes OPENRAC_MOBY_MATERIAL_PAINT_EFFECTS (paint that draws the
    // moby's effects in its colour too) and paint in weapon_look.
    bool has_paint_effects() const {
        return has_paint() && m_api->api_minor >= 39;
    }

    // Since 1.34: whether the port draws every moby of a class with a material
    // (moby_material_class).
    bool has_moby_material_class() const {
        return m_api->api_minor >= 34
               && m_api->size >= offsetof(openrac_api, moby_material_class) + sizeof(void*);
    }

    // Since 1.34: draws every moby of class `oclass` in `scope` (OPENRAC_MODEL_WORLD, _MENU or
    // both) with `material` (OPENRAC_MOBY_MATERIAL_*, _NONE to take the mod's off) and `rgb`, the
    // menus' own pictures of the class too in the menu scope; a moby's own moby_material wins (see
    // openrac_api.moby_material_class). Returns false when refused or the port has no such call.
    bool moby_material_class(int oclass, uint32_t scope, std::uint32_t material,
                             std::uint32_t rgb = 0xFFFFFF) const {
        return has_moby_material_class()
               && m_api->moby_material_class(m_handle, oclass, scope, material, rgb)
                      == OPENRAC_HOOK_OK;
    }

    // Since 1.33: whether the port takes the effect's options (particle_spawn_ex).
    bool has_particle_spawn_ex() const {
      return m_api->api_minor >= 32 &&
             m_api->size >=
                 offsetof(openrac_api, particle_spawn_ex) + sizeof(void *);
    }

    // Since 1.33: starts the game's own particle effect with the options in
    // `spawn` (see openrac_particle_spawn). The size is set here. Returns
    // OPENRAC_HOOK_OK, _FULL or _UNKNOWN.
    int particle_spawn_ex(openrac_particle_spawn spawn) const {
      if (!has_particle_spawn_ex()) {
        return OPENRAC_HOOK_UNKNOWN;
      }
      spawn.size = sizeof spawn;
      return m_api->particle_spawn_ex(m_handle, &spawn);
    }

    // Since 1.33: whether the port registers particle textures (particle_texture_register).
    bool has_particle_texture_register() const {
      return m_api->api_minor >= 32 &&
             m_api->size >=
                 offsetof(openrac_api, particle_texture_register) + sizeof(void *);
    }

    // Since 1.33: registers a particle texture in the game's format: `indices` is the 32 x 32 texture's
    // 1024 8-bit indices, `clut` its 1024-byte palette (openrac_particle_texture). Returns the id the
    // texture byte takes (128 to 255), OPENRAC_HOOK_FULL when all are taken, or OPENRAC_HOOK_UNKNOWN.
    int particle_texture_register(const std::vector<std::uint8_t>& indices,
                                  const std::vector<std::uint8_t>& clut) const {
      if (!has_particle_texture_register() || indices.size() != 1024 || clut.size() != 1024) {
        return OPENRAC_HOOK_UNKNOWN;
      }
      openrac_particle_texture t{};
      t.size = sizeof t;
      std::memcpy(t.indices, indices.data(), sizeof t.indices);
      std::memcpy(t.clut, clut.data(), sizeof t.clut);
      return m_api->particle_texture_register(m_handle, &t);
    }

    // Since 1.33: whether the port draws a moby at an address with a mesh of the mod's (moby_model_at).
    bool has_moby_model_at() const {
        return m_api->api_minor >= 32
               && m_api->size >= offsetof(openrac_api, moby_model_at) + sizeof(void*);
    }

    // Since 1.33: draws the moby at `address` with `model` (see openrac_api.moby_model_at); the matrix as
    // moby_model_slot's. Returns OPENRAC_HOOK_OK, _TAKEN or _UNKNOWN.
    int moby_model_at(std::uint32_t address, int model, const float* matrix = nullptr) const {
        if (!has_moby_model_at()) {
            return OPENRAC_HOOK_UNKNOWN;
        }
        openrac_moby_model m{};
        m.size = sizeof m;
        m.model = model;
        for (int i = 0; i < 16; ++i) {
            m.matrix[i] = matrix != nullptr ? matrix[i] : (i % 5 == 0 ? 1.0f : 0.0f);
        }
        return m_api->moby_model_at(m_handle, address, &m);
    }

    // Since 1.33: gives the moby at `address` its own model back.
    bool moby_model_at_clear(std::uint32_t address) const {
        return moby_model_at(address, -1) == OPENRAC_HOOK_OK;
    }

    // Since 1.33: hides this moby's native mesh for a mod-owned replacement or an empty-handed pose.
    int moby_model_at_hide(std::uint32_t address) const {
        const auto& a = *m_api;
        if (a.api_minor < 32 ||
            a.size < offsetof(openrac_api, moby_model_at) + sizeof a.moby_model_at ||
            a.moby_model_at == nullptr) return OPENRAC_HOOK_UNKNOWN;
        openrac_moby_model m{};
        m.size = sizeof m;
        m.flags = OPENRAC_MODEL_HIDE_NATIVE;
        m.model = -1;
        m.matrix[0] = m.matrix[5] = m.matrix[10] = m.matrix[15] = 1.0f;
        return a.moby_model_at(m_handle, address, &m);
    }

    // Since 1.33, RAC1 only: reserves unused native item IDs during load; refused if another mod holds one.
    int rac1_reserve_item_ids(const std::uint32_t* ids, std::uint32_t count) const {
        const auto& a = *m_api;
        if (a.api_minor < 32 ||
            a.size < offsetof(openrac_api, rac1_reserve_item_ids) + sizeof a.rac1_reserve_item_ids ||
            a.rac1_reserve_item_ids == nullptr) return OPENRAC_HOOK_UNKNOWN;
        return a.rac1_reserve_item_ids(m_handle, ids, count);
    }

    // Since 1.33, RAC1 only: moves a queued native ammo panel by (x, y) HUD reference units.
    int rac1_ammo_panel_offset(std::int32_t handle, std::int32_t x, std::int32_t y) const {
        const auto& a = *m_api;
        if (a.api_minor < 32 ||
            a.size < offsetof(openrac_api, rac1_ammo_panel_offset) + sizeof a.rac1_ammo_panel_offset ||
            a.rac1_ammo_panel_offset == nullptr) return OPENRAC_HOOK_UNKNOWN;
        return a.rac1_ammo_panel_offset(m_handle, handle, x, y);
    }

    // Since 1.33, RAC1 only: registers a native-backed weapon during load.
    int rac1_weapon_register(const openrac_rac1_weapon& weapon) const {
        const auto& a = *m_api;
        if (a.api_minor < 32 ||
            a.size < offsetof(openrac_api, rac1_weapon_register) + sizeof a.rac1_weapon_register ||
            a.rac1_weapon_register == nullptr) return OPENRAC_HOOK_UNKNOWN;
        return a.rac1_weapon_register(m_handle, &weapon);
    }

    // Since 1.33, RAC1 only: gives a registered weapon and its initial ammunition during play.
    int rac1_weapon_grant(std::uint32_t item) const {
        const auto& a = *m_api;
        if (a.api_minor < 32 ||
            a.size < offsetof(openrac_api, rac1_weapon_grant) + sizeof a.rac1_weapon_grant ||
            a.rac1_weapon_grant == nullptr) return OPENRAC_HOOK_UNKNOWN;
        return a.rac1_weapon_grant(m_handle, item);
    }

    // Since 1.33: whether the port has the installed games' data folders (game_data_dir).
    bool has_game_data() const {
        return m_api->api_minor >= 32
               && m_api->size >= offsetof(openrac_api, game_data_dir) + sizeof(void*);
    }

    // Since 1.33: the data folder of the installed game `game` ("rac2") into `path`. Returns the folder's length
    // (> 0, path set) when it is installed, 0 when it is not installed or extracted, OPENRAC_HOOK_UNKNOWN when the
    // port cannot say, or OPENRAC_HOOK_REFUSED when the manifest does not declare the game in "reads_games".
    int game_data_dir(const std::string& game, std::string& path) const {
        path.clear();
        if (!has_game_data()) {
            return OPENRAC_HOOK_UNKNOWN;
        }
        char buffer[4096];
        const int length = m_api->game_data_dir(m_handle, game.c_str(), buffer, sizeof buffer);
        if (length > 0) {
            path.assign(buffer, static_cast<std::size_t>(length));
        }
        return length;
    }

    // Since 1.33: whether the port has the gameplay camera's visibility bypass
    // (camera_visibility_bypass).
    bool has_camera_visibility_bypass() const {
        return m_api->api_minor >= 32
               && m_api->size >= offsetof(openrac_api, camera_visibility_bypass) + sizeof(void*);
    }

    // Since 1.33: draws the level's gameplay view with frustum culling alone, without the level's
    // baked camera visibility, until cleared (`enabled` false) or the level goes (see
    // openrac_api.camera_visibility_bypass). False outside a level in play, and on a port without it.
    bool camera_visibility_bypass(bool enabled) const {
        return has_camera_visibility_bypass()
               && m_api->camera_visibility_bypass(m_handle, enabled ? 1 : 0) == OPENRAC_HOOK_OK;
    }

    // Since 1.12: a sound of the mod's (a .wav or .ogg in its folder): its id, or -1.
    int sound_load(const std::string& path) const {
        const int id = has_api_12() ? m_api->sound_load(m_handle, path.c_str()) : OPENRAC_HOOK_UNKNOWN;
        return id >= 0 ? id : -1;
    }

    // Since 1.12: plays sound `sound` at the game's sound volume: its voice, 0 for none.
    std::uint32_t sound_play(int sound, float volume = 1.0f, float pitch = 1.0f, bool loop = false) const {
        return has_api_12() ? m_api->sound_play(m_handle, sound, volume, pitch, loop ? 1 : 0) : 0;
    }

    // Since 1.12: a voice's volume and pitch (false once it has ended); stops a voice.
    bool sound_set(std::uint32_t voice, float volume, float pitch) const {
        return has_api_12() && m_api->sound_set(m_handle, voice, volume, pitch) == OPENRAC_HOOK_OK;
    }
    void sound_stop(std::uint32_t voice) const {
        if (has_api_12()) {
            m_api->sound_stop(m_handle, voice);
        }
    }

    // Since 1.12: turns and moves the hero's joints on top of his animation (openrac_joint_offset)
    // until the next call, composed with other mods' offsets; an empty list takes them off. False
    // outside a level, on a port without the call, or (ports to SDK 1.14.0) for a mod without
    // the hero's update hook.
    bool hero_set_joints(const std::vector<openrac_joint_offset>& joints) const {
        return has_api_12()
               && m_api->hero_set_joints(m_handle, joints.empty() ? nullptr : joints.data(),
                                         static_cast<int>(joints.size()))
                      == OPENRAC_HOOK_OK;
    }

    // Since 1.12: whether the port offers camera_view(), camera_set() and haze_set().
    bool has_camera() const { return has_api_12(); }

    // Since 1.12: the camera the game made itself for its last view in the level. False outside a
    // level or on a port without the call.
    bool camera_view(openrac_camera& out) const {
        out.size = sizeof(openrac_camera);
        return has_camera() && m_api->camera_view(&out) == OPENRAC_HOOK_OK;
    }

    // Since 1.12: the game's camera put where `camera` says until camera_release() or the level
    // goes. False outside a level, while another mod holds the camera, or on a port without it.
    bool camera_set(const openrac_camera& camera) const {
        openrac_camera c = camera;
        c.size = sizeof(openrac_camera);
        return has_camera() && m_api->camera_set(m_handle, &c) == OPENRAC_HOOK_OK;
    }
    void camera_release() const {
        if (has_camera()) {
            m_api->camera_set(m_handle, nullptr);
        }
    }

    // Since 1.12: heat haze patches over the picture (openrac_haze) until the next call; an empty
    // list takes them off.
    bool haze_set(const std::vector<openrac_haze>& patches) const {
        return has_camera()
               && m_api->haze_set(m_handle, patches.empty() ? nullptr : patches.data(),
                                  static_cast<int>(patches.size()))
                      == OPENRAC_HOOK_OK;
    }

    // Since 1.12: lines of text in the game's HUD (openrac_hud_text) until the next call; an empty
    // list takes them off.
    bool hud_text_set(const std::vector<openrac_hud_text>& lines) const {
        return has_api_12()
               && m_api->hud_text_set(m_handle, lines.empty() ? nullptr : lines.data(),
                                      static_cast<int>(lines.size()))
                      == OPENRAC_HOOK_OK;
    }

    // Since 1.12: one of the hero's own sounds, the game's (openrac_api.hero_sound_play): its
    // voice, or -1.
    int hero_sound_play(int sound, bool loop = false) const {
        return has_api_12() ? m_api->hero_sound_play(m_handle, sound, loop ? 1 : 0) : -1;
    }
    // Since 1.12: stops a voice hero_sound_play gave, while it still plays on the hero.
    void hero_sound_stop(int voice) const {
        if (has_api_12()) {
            m_api->hero_sound_stop(m_handle, voice);
        }
    }
    // Since 1.12: `damage` hit points taken from the hero as a hit of the game's does (his death is
    // his own update's): his health after, or -1.
    int hero_hurt(int damage) const { return has_api_12() ? m_api->hero_hurt(m_handle, damage) : -1; }

    // Whether the port has interface 1.13's calls: the touch pad's action
    // buttons.
    bool has_api_13() const {
        return m_api->api_minor >= 13
               && m_api->size >= offsetof(openrac_api, touch_hint) + sizeof(void*);
    }
    // Since 1.13: adds a set of touch buttons (the JSON of a manifest's "touch"
    // file). False for bad JSON or an older port.
    bool touch_define(const char* json) const {
        return has_api_13() && m_api->touch_define(m_handle, json) == OPENRAC_HOOK_OK;
    }
    // Since 1.13: adds the SVG icon `name`. #ff8000 is drawn in the game's
    // accent.
    bool touch_icon(const char* name, const char* svg) const {
        return has_api_13() && m_api->touch_icon(m_handle, name, svg) == OPENRAC_HOOK_OK;
    }
    // Since 1.13: shows the buttons of `context` instead of the game's. Null or
    // "" ends it.
    void touch_push(const char* context) const {
        if (has_api_13()) {
            m_api->touch_push(m_handle, context);
        }
    }
    // Since 1.13: turns a hint on or off. Buttons with that "when" show while
    // it is on.
    void touch_hint(const char* hint, bool on) const {
        if (has_api_13()) {
            m_api->touch_hint(m_handle, hint, on ? 1 : 0);
        }
    }

    // Since 1.9: whether the port offers the world calls (moby_list() ... bolts()).
    bool has_world() const {
        return m_api->api_minor >= 9
               && m_api->size >= offsetof(openrac_api, play_skip) + sizeof(void*)
               && has_play();
    }

    // Since 1.9: the level's live mobys (each's size set), all of them.
    std::vector<openrac_moby> moby_list() const {
        if (m_api->api_minor < 9) {
            return {};
        }
        std::vector<openrac_moby> out(256);
        int n = m_api->moby_list(out.data(), static_cast<int>(out.size()));
        // More than room for: again with room for all.
        if (n > static_cast<int>(out.size())) {
            out.resize(static_cast<std::size_t>(n));
            n = m_api->moby_list(out.data(), n);
        }
        out.resize(static_cast<std::size_t>(std::max(0, std::min(n, static_cast<int>(out.size())))));
        return out;
    }

    // Since 1.9: the slot of placed moby `key`, -1 for none.
    int moby_slot(int key) const { return m_api->api_minor >= 9 ? m_api->moby_slot(key) : -1; }

    // Since 1.9: drives the moby in `slot` (or lets it go); false when refused.
    bool moby_drive(int slot, bool on = true) const {
        return m_api->api_minor >= 9 && m_api->moby_drive(m_handle, slot, on ? 1 : 0) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: poses, kills or makes (driven; its slot, -1 for none) a moby.
    bool moby_pose(int slot, const openrac_moby& pose) const {
        openrac_moby p = pose;
        p.size = sizeof p;
        return m_api->api_minor >= 9 && m_api->moby_pose(m_handle, slot, &p) == OPENRAC_HOOK_OK;
    }

    bool moby_kill(int slot) const {
        return m_api->api_minor >= 9 && m_api->moby_kill(m_handle, slot) == OPENRAC_HOOK_OK;
    }

    int moby_spawn(int oclass, const openrac_moby& pose) const {
        openrac_moby p = pose;
        p.size = sizeof p;
        const int slot = m_api->api_minor >= 9 ? m_api->moby_spawn(m_handle, oclass, &p) : -1;
        return slot >= 0 ? slot : -1;
    }

    // Since 1.9: the slot of figure `id` (-1: the hero's), -1 for none.
    int figure_slot(int id) const { return m_api->api_minor >= 9 ? m_api->figure_slot(m_handle, id) : -1; }

    // Since 1.9: the gate around each moby's update, `fn(slot, phase)` returning true to skip it
    // (before), and the watcher of the game's hits, `fn(hit)` returning true to take it back. A
    // plain function each (the port keeps no state for a lambda's capture): `user` is passed on.
    // Only during load; throws openrac::Error when refused.
    void on_moby_update(openrac_moby_update_fn fn, void* user = nullptr) {
        if (m_api->api_minor < 9 || m_api->on_moby_update(m_handle, fn, user) != OPENRAC_HOOK_OK) {
            throw Error("on_moby_update: refused (only during load, one mod's, interface 1.9)");
        }
    }

    void on_moby_hit(openrac_hit_fn fn, void* user = nullptr) {
        if (m_api->api_minor < 9 || m_api->on_moby_hit(m_handle, fn, user) != OPENRAC_HOOK_OK) {
            throw Error("on_moby_hit: refused (only during load, one mod's, interface 1.9)");
        }
    }

    // Since 1.9: in the gate's call before an update, the hero stands in at `position` with
    // figure `figure` as his moby (-1: his own); false outside it.
    bool hero_stand_in(const float position[3], int figure) const {
        return m_api->api_minor >= 9 && m_api->hero_stand_in(m_handle, position, figure) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: posts `hit` (its size set here); false for no victim.
    bool moby_hit(const openrac_hit& hit) const {
        openrac_hit h = hit;
        h.size = sizeof h;
        return m_api->api_minor >= 9 && m_api->moby_hit(m_handle, &h) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: the eyes besides the camera (x, y, z each), and the bolts after adding `add`.
    void play_eyes(const std::vector<float>& xyz) const {
        if (m_api->api_minor >= 9) {
            m_api->play_eyes(m_handle, xyz.data(), static_cast<int>(xyz.size() / 3));
        }
    }

    int bolts(int add = 0) const { return m_api->api_minor >= 9 ? m_api->bolts(add) : 0; }

    // Since 1.9: skips the scene playing as the game's own skip does; false for a game without.
    bool play_skip() const {
        return has_world() && m_api->play_skip(m_handle) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: whether the port offers the held pieces and the shots (hero_held() ...
    // figure_shot()).
    bool has_held() const {
        return has_world() && m_api->size >= offsetof(openrac_api, figure_shot) + sizeof(void*);
    }

    // Since 1.9: what the hero wears and holds into `out`; false when there is no hero now.
    bool hero_held(openrac_held& out) const {
        out = openrac_held{};
        out.size = sizeof out;
        return has_held() && m_api->hero_held(&out) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: has figure `id` wear and hold `held` (its size set here), each tick it is posed;
    // false for a figure gone with its level.
    bool figure_held(int id, const openrac_held& held) const {
        openrac_held h = held;
        h.size = sizeof h;
        return has_held() && m_api->figure_held(m_handle, id, &h) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: the shots the hero fired since the last call, oldest first.
    std::vector<openrac_shot> hero_shots() const {
        if (!has_held()) {
            return {};
        }
        std::vector<openrac_shot> shots(OPENRAC_SHOTS_MAX);
        const int n = m_api->hero_shots(shots.data(), static_cast<int>(shots.size()));
        shots.resize(static_cast<std::size_t>(n > 0 ? n : 0));
        return shots;
    }

    // Since 1.9: has figure `id` fire `shot` (its size set here), hitting nothing in this game;
    // false for a figure gone or a weapon the port cannot fire for one.
    bool figure_shot(int id, const openrac_shot& shot) const {
        openrac_shot s = shot;
        s.size = sizeof s;
        return has_held() && m_api->figure_shot(m_handle, id, &s) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: whether the port offers play_notice().
    bool has_notice() const {
        return has_world() && m_api->size >= offsetof(openrac_api, play_notice) + sizeof(void*);
    }

    // Since 1.9: a line at the top of the game's picture until replaced or cleared (""); false for
    // a port without it.
    bool play_notice(const std::string& text) const {
        return has_notice() && m_api->play_notice(m_handle, text.c_str()) == OPENRAC_HOOK_OK;
    }

    // Since 1.43: whether the port offers cards (play_card()).
    bool has_card() const {
        return has_world() && m_api->size >= offsetof(openrac_api, play_card) + sizeof(void*);
    }

    // Since 1.43: shows the card `key` at the top of the screen, as the port's own messages, or
    // updates it in place: `title`, a quieter `text` under it, an OPENRAC_CARD_* icon, `seconds` on
    // screen (0: until changed or taken away) and a bar of `progress` (0 to 1; below 0, the time
    // left). An empty title takes it away. False for a port without cards.
    bool play_card(
        const std::string& key,
        const std::string& title,
        const std::string& text = {},
        std::uint32_t icon = OPENRAC_CARD_INFO,
        float seconds = 0.0f,
        float progress = -1.0f
    ) const {
        if (!has_card()) {
            return false;
        }
        openrac_card card{};
        card.size = sizeof card;
        card.title = title.c_str();
        card.text = text.c_str();
        card.icon = icon;
        card.seconds = seconds;
        card.progress = progress;
        return m_api->play_card(m_handle, key.c_str(), &card) == OPENRAC_OK;
    }

    // Since 1.9: whether the port offers items of the pause menu's Options page (ui_pause_item()).
    bool has_pause_items() const {
        return has_ui() && m_api->api_minor >= 9
               && m_api->size >= offsetof(openrac_api, ui_pause_item) + sizeof(void*);
    }

    // Since 1.9: adds an item named `label` to the Options page of the pause menu in a level,
    // opening `page`. Throws openrac::Error when refused. Only during load.
    void ui_pause_item(const char* label, const UiPage& page) {
        if (!has_pause_items()) {
            throw Error("ui_pause_item: requires interface 1.9");
        }

        // Refused once load is over, with no label or another mod's page, and past the most.
        if (const int result = m_api->ui_pause_item(m_handle, label, page.id());
            result != OPENRAC_HOOK_OK) {
            throw Error(
                result == OPENRAC_HOOK_TOO_LATE
                    ? "ui_pause_item: refused (only during load)"
                    : "ui_pause_item: refused (no label, not the mod's page, or too many)"
            );
        }
    }

    // Since 1.43: whether the port offers items of the pause menu's Specials page
    // (ui_specials_item()).
    bool has_specials_items() const {
        return has_ui() && m_api->api_minor >= 43
               && m_api->size >= offsetof(openrac_api, ui_specials_item) + sizeof(void*);
    }

    // Since 1.43: adds an item named `label` at the bottom of the Specials page of the pause menu in
    // a level, opening `page`. Throws openrac::Error when refused. Only during load.
    void ui_specials_item(const char* label, const UiPage& page) {
        if (!has_specials_items()) {
            throw Error("ui_specials_item: requires interface 1.43");
        }

        // Refused once load is over, with no label or another mod's page, and past the most.
        if (const int result = m_api->ui_specials_item(m_handle, label, page.id());
            result != OPENRAC_HOOK_OK) {
            throw Error(
                result == OPENRAC_HOOK_TOO_LATE
                    ? "ui_specials_item: refused (only during load)"
                    : "ui_specials_item: refused (no label, not the mod's page, or too many)"
            );
        }
    }

    // Since 1.9: whether the port offers the level's scenes (scene_playing(), play_scene()).
    bool has_scenes() const {
        return has_world() && m_api->size >= offsetof(openrac_api, play_scene) + sizeof(void*);
    }

    // Since 1.9: the in-level scene playing (its number in the level), -1 for none; `frame` (when
    // not null) gets how many of its frames have played.
    int scene_playing(int* frame = nullptr) const {
        int played = 0;
        const int scene = has_scenes() ? m_api->scene_playing(&played) : -1;
        if (frame != nullptr) {
            *frame = scene >= 0 ? played : 0;
        }
        return scene;
    }

    // Since 1.9: starts the level's scene `scene` from its start as the game's own trigger does,
    // once the player is in control (-1 drops a request still waiting); false outside a level or
    // for a port without scenes.
    bool play_scene(int scene) const {
        return has_scenes() && m_api->play_scene(m_handle, scene) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: whether the port offers moby_hide(), moby_deletion() and camera_position().
    bool has_moby_detail() const {
        return has_world() && m_api->size >= offsetof(openrac_api, camera_position) + sizeof(void*);
    }

    // Since 1.9: hides the moby in `slot` from drawing (`hidden`) or shows it again; false for no
    // moby there or a port without it.
    bool moby_hide(int slot, bool hidden) const {
        return has_moby_detail()
               && m_api->moby_hide(m_handle, slot, hidden ? 1 : 0) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: the last deletion the game made of the moby in `slot` in this level load into
    // `out`; false for none seen or a port without it.
    bool moby_deletion(int slot, openrac_moby_deletion& out) const {
        out = {};
        out.size = sizeof out;
        return has_moby_detail() && m_api->moby_deletion(slot, &out) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: where the game's camera is into `out` (x, y, z); false outside a level or for a
    // port without it.
    bool camera_position(float (&out)[3]) const {
        return has_moby_detail() && m_api->camera_position(out) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: whether the port offers moby_run().
    bool has_moby_run() const {
        return has_world() && m_api->size >= offsetof(openrac_api, moby_run) + sizeof(void*);
    }

    // Since 1.14: whether this port lists the loaded mods and carries party rules.
    bool has_party_rules() const {
        return m_api != nullptr && m_api->api_minor >= 14
               && m_api->size >= offsetof(openrac_api, party_replaying) + sizeof(void*);
    }

    // Since 1.14: the mods loaded this run, in load order; none for a port without them.
    std::vector<ModEntry> mods() const {
        std::vector<ModEntry> out;

        if (!has_party_rules()) {
            return out;
        }

        const int count = m_api->mod_count();

        for (int i = 0; i < count; ++i) {
            openrac_mod_entry e{};
            e.size = sizeof e;

            if (m_api->mod_entry(i, &e) == OPENRAC_HOOK_OK) {
                out.push_back({i, e.id, e.name, e.version, e.party, e.settings});
            }
        }

        return out;
    }

    // Since 1.14 (in the layer since SDK 1.42): the loaded mod `id` as mods() lists it, none when
    // it is not loaded (not installed, switched off, refused or failed) or the port cannot list
    // mods. During load only the mods loaded before this one are there: ask in on_mods_loaded()
    // (1.42) or later.
    std::optional<ModEntry> find(std::string_view id) const {
        for (ModEntry& e : mods()) {
            if (e.id == id) {
                return std::move(e);
            }
        }

        return std::nullopt;
    }

    // Since 1.14: whether the mod `id` is loaded, as find() says.
    bool loaded(std::string_view id) const { return find(id).has_value(); }

    // Since 1.14: the settings of the mod `index` as it reads them this run.
    std::vector<ModSetting> mod_settings(int index) const {
        std::vector<ModSetting> out;

        if (!has_party_rules()) {
            return out;
        }

        for (int i = 0;; ++i) {
            openrac_mod_setting s{};
            s.size = sizeof s;

            if (m_api->mod_setting(index, i, &s) != OPENRAC_HOOK_OK) {
                return out;
            }

            out.push_back({s.key, s.name, s.value, s.shown, s.party, s.is_default != 0});
        }
    }

    // Since 1.43: whether the port says what other mods' settings take and lets a mod set them
    // (mod_setting_info(), mod_setting_set(), lock_settings(), on_mod_settings()).
    bool has_mod_settings_set() const {
        return m_api->api_minor >= 43
               && m_api->size >= offsetof(openrac_api, on_mod_settings) + sizeof(void*);
    }

    // Since 1.43: what setting `setting` of the loaded mod `index` takes (its place in
    // mod_settings()); none past the last, or for a port without it.
    std::optional<ModSettingInfo> mod_setting_info(int index, int setting) const {
        openrac_mod_setting_info info{};
        info.size = sizeof info;

        if (!has_mod_settings_set()
            || m_api->mod_setting_info(m_handle, index, setting, &info) != OPENRAC_OK) {
            return std::nullopt;
        }

        const auto limit = [&](std::uint32_t flag, double value) {
            return (info.flags & flag) != 0 ? std::optional<double>(value) : std::nullopt;
        };
        ModSettingInfo out;

        out.type = info.type;
        out.locked = (info.flags & OPENRAC_SETTING_LOCKED) != 0;
        out.live = (info.flags & OPENRAC_SETTING_LIVE) != 0;
        out.other_game = (info.flags & OPENRAC_SETTING_OTHER_GAME) != 0;
        out.minimum = limit(OPENRAC_SETTING_HAS_MINIMUM, info.minimum);
        out.maximum = limit(OPENRAC_SETTING_HAS_MAXIMUM, info.maximum);
        out.step = limit(OPENRAC_SETTING_HAS_STEP, info.step);
        out.max_length = info.max_length;
        out.binds = info.binds;
        out.fallback = info.fallback;
        out.description = info.description;
        out.section = info.section;

        for (std::uint32_t i = 0; i < info.choices; ++i) {
            const char* value = "";
            const char* name = "";

            m_api->mod_setting_choice(m_handle, index, setting, static_cast<int>(i), &value, &name);
            out.choices.emplace_back(value, name);
        }

        return out;
    }

    // Since 1.43: sets setting `key` of the loaded mod `index` to `value`, written as
    // ModSetting::value is, checked as the launcher checks it (openrac_api.mod_setting_set):
    // OPENRAC_OK, OPENRAC_HOOK_REFUSED when its mod locked it, or OPENRAC_E_UNKNOWN for a value it
    // does not take, no such setting, or a port without the call.
    int mod_setting_set(int index, const std::string& key, const std::string& value) const {
        return has_mod_settings_set()
                   ? m_api->mod_setting_set(m_handle, index, key.c_str(), value.c_str())
                   : OPENRAC_E_UNKNOWN;
    }

    // Since 1.43: keeps other mods from setting this mod's setting `key`, or all of them without
    // one. Only during load; false when refused (no such setting) or the port has no such call,
    // where no mod can set another's.
    bool lock_settings(const char* key = nullptr) const {
        return has_mod_settings_set() && m_api->mod_settings_lock(m_handle, key) == OPENRAC_OK;
    }

    // Since 1.43: calls `callable(index, setting)` after the tick in which a setting of any loaded
    // mod got another value, from its mod, another mod or the launcher. Throws openrac::Error when
    // refused or the port has no such call. Only during load.
    template <class F>
    void on_mod_settings(F&& callable) {
        if (!has_mod_settings_set()) {
            throw Error("on_mod_settings: requires interface 1.43");
        }

        // The port holds the address of the stored callable, as in on_frame.
        auto& stored = m_setting_changes.emplace_back(std::forward<F>(callable));

        // The port refuses a callback once load is over.
        if (m_api->on_mod_settings(m_handle, &detail::setting_change_thunk, &stored) != OPENRAC_OK) {
            throw Error("on_mod_settings: refused (only during load)");
        }
    }

    // Since 1.43: whether the port gives the rows it draws in the game's menus (menu(),
    // take_menu_rows()).
    bool has_menu_rows() const {
        return m_api->api_minor >= 43
               && m_api->size >= offsetof(openrac_api, menu_rows_take) + sizeof(void*);
    }

    // Since 1.43: what menu `which` (OPENRAC_MENU_PAGES or OPENRAC_MENU_SAVE_MARKS) shows now, with
    // its rows; none while it is not on the screen, or for a port without it. From an overlay
    // callback.
    std::optional<MenuView> menu(int which) const {
        MenuView out;
        out.view.size = sizeof out.view;

        if (!has_menu_rows() || m_api->menu_view(m_handle, which, &out.view) != OPENRAC_OK) {
            return std::nullopt;
        }

        for (int i = 0; i < out.view.rows; ++i) {
            openrac_menu_row row{};
            row.size = sizeof row;

            if (m_api->menu_row(m_handle, which, i, &row) == OPENRAC_OK) {
                out.rows.push_back(row);
            }
        }

        return out;
    }

    // Since 1.43: this mod draws the rows of `menus` (OPENRAC_MENU_* bits) from its overlay callback
    // from now on, and gives back those it had; 0 gives them all back. False when another mod has
    // one, the mod has no overlay callback, or the port has no such call.
    bool take_menu_rows(std::uint32_t menus) const {
        return has_menu_rows() && m_api->menu_rows_take(m_handle, menus) == OPENRAC_OK;
    }

    // Since 1.14: this game's rules, for a party it hosts (openrac_api.party_rules_publish): false
    // for a port without them, or too many bytes.
    bool party_rules_publish(const std::vector<std::uint8_t>& data, const std::string& text) const {
        return has_party_rules()
               && m_api->party_rules_publish(
                      m_handle, data.data(), static_cast<std::uint32_t>(data.size()), text.c_str()
                  ) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: the rules mod `index` published, false when it published none; `version` grows
    // with each publish.
    bool party_rules_read(int index, std::vector<std::uint8_t>& out, std::uint32_t& version) const {
        out.assign(OPENRAC_PARTY_RULES_MAX, 0);
        const int n = has_party_rules()
                          ? m_api->party_rules_read(index, out.data(), OPENRAC_PARTY_RULES_MAX, &version)
                          : -1;
        out.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
        return n >= 0;
    }

    // Since 1.14: the words mod `index` published with its rules.
    std::string party_rules_text(int index) const {
        const char* text = has_party_rules() ? m_api->party_rules_text(index) : nullptr;
        return text != nullptr ? text : "";
    }

    // Since 1.14: `fn(user, data, size)` when the host's rules for this mod reach this game (null
    // and 0: there are none any more). During load; false for a port without it.
    bool on_party_rules(openrac_party_rules_fn fn, void* user = nullptr) const {
        return has_party_rules() && m_api->on_party_rules(m_handle, fn, user) == 0;
    }

    // Since 1.14: hands mod `index` the host's rules; empty: there are none any more.
    bool party_rules_deliver(int index, const std::vector<std::uint8_t>& data) const {
        return has_party_rules()
               && m_api->party_rules_deliver(
                      index, data.empty() ? nullptr : data.data(), static_cast<std::uint32_t>(data.size())
                  ) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: what mods make the game do is another player's doing passed on, while on.
    void party_replay(bool on) const {
        if (has_party_rules()) {
            m_api->party_replay(on ? 1 : 0);
        }
    }

    bool party_replaying() const { return has_party_rules() && m_api->party_replaying() != 0; }

    // ---- Since 1.14. Each call below does nothing, and answers false, empty or -1, in a port that
    // has not got it (the has_*() tests say), and in one that has the slot but not yet the work.

    // Since 1.14: whether the port's table reaches `slot` (a member of openrac_api).
    bool has_slot14(std::size_t slot_offset) const {
        return m_api->api_minor >= 14 && m_api->size >= slot_offset + sizeof(void*);
    }

    // Since 1.14: whether this port filters the card's writes and reads the party's own saves.
    bool has_save_filter() const {
        return has_slot14(offsetof(openrac_api, save_read2));
    }

    // Since 1.14: what the game's card writes do (OPENRAC_CARD_*); `folder` is mode redirect's.
    bool card_filter(int mode, const std::string& folder = "") const {
        return has_save_filter()
               && m_api->card_filter(m_handle, mode, folder.c_str()) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: the slot of the redirect folder the game's next card write goes to; -1: the game's.
    bool card_slot_hint(int slot) const {
        return has_save_filter() && m_api->card_slot_hint(m_handle, slot) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: writes a save (as save_capture gives it) as slot `slot` of the redirect folder.
    bool coop_save_write(int slot, const std::vector<std::uint8_t>& bytes) const {
        return has_save_filter()
               && m_api->coop_save_write(
                      m_handle, slot, bytes.data(), static_cast<std::uint32_t>(bytes.size())
                  ) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: save_slot for the card folder `folder`; -1 for a port without it.
    int save_slot2(const std::string& folder, int slot, openrac_save_info& out) const {
        out = {};
        out.size = sizeof out;
        return has_save_filter() ? m_api->save_slot2(folder.c_str(), slot, &out) : -1;
    }

    // Since 1.14: save_read for the card folder `folder`; empty for none.
    std::vector<std::uint8_t> save_read2(const std::string& folder, int slot) const {
        if (!has_save_filter()) {
            return {};
        }

        std::vector<std::uint8_t> bytes(m_api->save_read2(folder.c_str(), slot, nullptr, 0));

        if (!bytes.empty()
            && m_api->save_read2(folder.c_str(), slot, bytes.data(), bytes.size()) != bytes.size()) {
            bytes.clear();
        }

        return bytes;
    }

    // Since 1.14: whether this port says when the game saved, and keeps a note beside a slot.
    bool has_card_notes() const {
        return has_slot14(offsetof(openrac_api, card_note_read));
    }

    // Since 1.14: how many of the game's own saves reached the redirect folder this run.
    std::uint32_t card_saves() const {
        return has_card_notes() ? m_api->card_saves() : 0;
    }

    // Since 1.14: a short text kept beside slot `slot` of the redirect folder.
    bool card_note_write(int slot, const std::string& text) const {
        return has_card_notes()
               && m_api->card_note_write(m_handle, slot, text.c_str()) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: the text beside slot `slot` of the card folder `folder`; empty for none.
    std::string card_note_read(const std::string& folder, int slot) const {
        if (!has_card_notes()) {
            return {};
        }

        char text[1024];
        const int n = m_api->card_note_read(folder.c_str(), slot, text, sizeof text);
        return n > 0 ? std::string(text, static_cast<std::size_t>(n)) : std::string();
    }

    // Since 1.14: whether this port reads and merges the progress players share.
    bool has_shared_progress() const {
        return has_slot14(offsetof(openrac_api, mission_state_write));
    }

    // Since 1.14: shared progress section `tag` into `out`; false for none or a port without it.
    bool shared_read(int tag, std::vector<std::uint8_t>& out, std::uint32_t max = 4096) const {
        out.assign(max, 0);
        const int n = has_shared_progress() ? m_api->shared_read(tag, out.data(), max) : -1;
        out.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
        return n >= 0;
    }

    // Since 1.14: merges other players' section `tag` into this game's, upward only.
    bool shared_give(int tag, const std::vector<std::uint8_t>& data) const {
        return has_shared_progress()
               && m_api->shared_give(tag, data.data(), static_cast<std::uint32_t>(data.size()))
                      == OPENRAC_HOOK_OK;
    }

    // Since 1.14: the mission state of level `level` into `out`; false for a port without it.
    bool mission_state_read(int level, std::uint8_t (&out)[OPENRAC_MISSION_STATE_SIZE]) const {
        return has_shared_progress() && m_api->mission_state_read(level, out) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: writes the mission state of level `level`.
    bool mission_state_write(int level, const std::uint8_t (&in)[OPENRAC_MISSION_STATE_SIZE]) const {
        return has_shared_progress() && m_api->mission_state_write(level, in) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: clears the flags of the mission state of level `level` that `flags` names.
    bool mission_state_clear(int level, const std::uint8_t (&flags)[OPENRAC_MISSION_STATE_SIZE]) const {
        return has_slot14(offsetof(openrac_api, mission_state_clear))
               && m_api->mission_state_clear != nullptr
               && m_api->mission_state_clear(level, flags) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: whether this port places, holds and revives the hero.
    bool has_hero_place() const {
        return has_slot14(offsetof(openrac_api, hero_revive));
    }

    // Since 1.14: puts the hero at `position` facing `yaw` (OPENRAC_PLACE_* `flags`).
    bool hero_place(const float (&position)[3], float yaw, std::uint32_t flags = 0) const {
        return has_hero_place()
               && m_api->hero_place(m_handle, position, yaw, flags) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: holds the hero as a grab does, playing `animation`; hero_release lets go.
    bool hero_grab(int animation, std::uint32_t flags = 0) const {
        return has_hero_place() && m_api->hero_grab(m_handle, animation, flags) == OPENRAC_HOOK_OK;
    }

    bool hero_release() const {
        return has_hero_place() && m_api->hero_release(m_handle) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: whether this port shows a moby's update another player and holds the hero.
    bool has_hero_hold() const {
        return has_slot14(offsetof(openrac_api, hero_stand_in_read));
    }

    // Since 1.14: while held, the hero goes on towards `position`, facing `yaw`.
    bool hero_hold_at(const float (&position)[3], float yaw) const {
        return has_hero_hold() && m_api->hero_hold_at(m_handle, position, yaw) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: hero_stand_in, and the update also sees the player's state, health and flags.
    bool hero_stand_in_as(const openrac_stand_in& as, int figure) const {
        return has_hero_hold() && m_api->hero_stand_in_as(m_handle, &as, figure) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: in the gate's call after an update, what it did to the hero who stood in.
    bool hero_stand_in_read(openrac_stand_in& out) const {
        return has_hero_hold() && m_api->hero_stand_in_read(m_handle, &out) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: brings a dead hero back where it fell, or at `position`.
    bool hero_revive(const float (*position)[3] = nullptr, std::uint32_t flags = 0) const {
        return has_hero_place()
               && m_api->hero_revive(m_handle, position != nullptr ? *position : nullptr, flags)
                      == OPENRAC_HOOK_OK;
    }

    // Since 1.14: whether this port draws what a mod asks over the game.
    bool has_overlay() const {
        return has_slot14(offsetof(openrac_api, on_overlay));
    }

    // Since 1.14: `fn(user, overlay)` once a frame to draw over the game while a level is in play.
    // During load. on_overlay_phases draws over menus too.
    bool on_overlay(openrac_overlay_fn fn, void* user = nullptr) const {
        return has_overlay() && m_api->on_overlay(m_handle, fn, user) == OPENRAC_HOOK_OK;
    }

    // Since 1.33: whether the port has the game's camera shake (camera_shake).
    bool has_camera_shake() const {
        return m_api->api_minor >= 32
               && m_api->size >= offsetof(openrac_api, camera_shake) + sizeof(void*);
    }

    // Since 1.33: starts the game's own camera shake on the level camera, channel 0 or 1 (see
    // openrac_api.camera_shake). The countdown runs only in play, not in a cutscene or movie.
    // False outside a level, for a bad channel, amplitude or count, or on a port without it.
    // `frames` 0 stops the channel.
    bool camera_shake(int channel, float amplitude, int frames) const {
        return has_camera_shake()
               && m_api->camera_shake(m_handle, channel, amplitude, frames) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: whether this port has the shots with more to say.
    bool has_shots2() const {
        return has_slot14(offsetof(openrac_api, figure_shot2));
    }

    // Since 1.14: the hero's shots since the last call, as openrac_shot2.
    std::vector<openrac_shot2> hero_shots2(int max = OPENRAC_SHOTS_MAX) const {
        std::vector<openrac_shot2> shots;

        if (has_shots2() && max > 0) {
            shots.assign(static_cast<std::size_t>(max), openrac_shot2{});

            for (openrac_shot2& shot : shots) {
                shot.size = sizeof shot;
            }

            const int n = m_api->hero_shots2(shots.data(), max);
            shots.resize(n > 0 ? static_cast<std::size_t>(std::min(n, max)) : 0);
        }

        return shots;
    }

    // Since 1.14: has the mod's figure `id` fire `shot`.
    bool figure_shot2(int id, const openrac_shot2& shot) const {
        return has_shots2() && m_api->figure_shot2(m_handle, id, &shot) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: whether this port lists the level's mobys with their mission.
    bool has_moby_list2() const {
        return has_slot14(offsetof(openrac_api, moby_list2));
    }

    // Since 1.14: the level's mobys with their mission; empty outside a level.
    std::vector<openrac_moby2> moby_list2(int max = 4096) const {
        std::vector<openrac_moby2> out;

        if (has_moby_list2() && max > 0) {
            out.assign(static_cast<std::size_t>(max), openrac_moby2{});

            for (openrac_moby2& moby : out) {
                moby.size = sizeof moby;
            }

            const int n = m_api->moby_list2(out.data(), max);
            out.resize(n > 0 ? static_cast<std::size_t>(std::min(n, max)) : 0);
        }

        return out;
    }

    // Since 1.14: whether the level's walls and ground stand between two points, into `blocked`;
    // false outside a level or for a port without it. Mobys do not count.
    bool level_line(const float from[3], const float to[3], bool& blocked) const {
        int answer = 0;
        if (!has_slot14(offsetof(openrac_api, level_line))
            || m_api->level_line(from, to, &answer) != OPENRAC_HOOK_OK) {
            return false;
        }
        blocked = answer != 0;
        return true;
    }

    // Since 1.14: whether this port sees camera scripts and starts them.
    bool has_camera_scripts() const {
        return has_slot14(offsetof(openrac_api, camera_script_show));
    }

    // Since 1.14: `fn(user, id, started)` when a camera script starts or ends. During load.
    bool on_camera_script(openrac_camera_script_fn fn, void* user = nullptr) const {
        return has_camera_scripts()
               && m_api->on_camera_script(m_handle, fn, user) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: shows another game's camera script here (only the camera moves), or ends it
    // (OPENRAC_CAMERA_SCRIPT_END, OPENRAC_CAMERA_SCRIPT_CUT).
    bool camera_script_play(int id) const {
        return has_camera_scripts() && m_api->camera_script_play(m_handle, id) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: the view of the camera script running in this game, where its moby is, and
    // whether it runs for a player standing in.
    bool camera_script_view(
        float eye[3], float rotation[3], float where[3], bool* stand_in = nullptr
    ) const {
        int standing = 0;
        const bool ok = has_slot14(offsetof(openrac_api, camera_script_view))
                        && m_api->camera_script_view(eye, rotation, where, &standing) == OPENRAC_HOOK_OK;
        if (stand_in != nullptr) {
            *stand_in = standing != 0;
        }
        return ok;
    }

    // Since 1.14: the view of the script shown here; false once it is not up.
    bool camera_script_show(const float eye[3], const float rotation[3]) const {
        return has_slot14(offsetof(openrac_api, camera_script_show))
               && m_api->camera_script_show(m_handle, eye, rotation) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: reserved for play_scene from frame `start_frame` of the scene. No port does this: a
    // scene is read from the disc as it plays and cannot start part way, so it answers false.
    bool play_scene_from(int scene, int start_frame) const {
        return has_slot14(offsetof(openrac_api, play_scene_from))
               && m_api->play_scene_from(m_handle, scene, start_frame) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: the picture behind the pause menus is the world still running, while `on`.
    bool play_live_picture(bool on) const {
        return has_slot14(offsetof(openrac_api, play_live_picture))
               && m_api->play_live_picture(m_handle, on ? 1 : 0) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: whether this port tells a mod of the metal detector's finds.
    bool has_metal_detect() const {
        return has_slot14(offsetof(openrac_api, on_metal_detect));
    }

    // Since 1.14: `fn(user, slot, key)` when the metal detector finds a buried moby. During load.
    bool on_metal_detect(openrac_metal_detect_fn fn, void* user = nullptr) const {
        return has_metal_detect() && m_api->on_metal_detect(m_handle, fn, user) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: the data packs that change the game this run; false for a port without them.
    bool packs_info(openrac_packs_info& out) const {
        out = {};
        out.size = sizeof out;
        return has_slot14(offsetof(openrac_api, packs_entry))
               && m_api->packs_info(&out) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: pack `index` (0 up) as id, version and digest; false past the last.
    bool packs_entry(int index, std::string& id, std::string& version, std::uint32_t& digest) const {
        openrac_pack_entry e{};
        e.size = sizeof e;

        if (!has_slot14(offsetof(openrac_api, packs_entry))
            || m_api->packs_entry(index, &e) != OPENRAC_HOOK_OK) {
            return false;
        }

        id = e.id != nullptr ? e.id : "";
        version = e.version != nullptr ? e.version : "";
        digest = e.digest;
        return true;
    }

    // Since 1.14: as above, with the name a player knows it by (the id, when the port gives none).
    bool packs_entry(int index, std::string& id, std::string& name, std::string& version, std::uint32_t& digest) const {
        openrac_pack_entry e{};
        e.size = sizeof e;

        if (!has_slot14(offsetof(openrac_api, packs_entry))
            || m_api->packs_entry(index, &e) != OPENRAC_HOOK_OK) {
            return false;
        }

        id = e.id != nullptr ? e.id : "";
        name = e.name != nullptr ? e.name : id;
        version = e.version != nullptr ? e.version : "";
        digest = e.digest;
        return true;
    }

    // Since 1.14: puts `text` on the system clipboard.
    bool clipboard_set(const std::string& text) const {
        return has_slot14(offsetof(openrac_api, clipboard_set))
               && m_api->clipboard_set(text.c_str()) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: offers an openrac:// link to the system once the player agrees.
    bool open_link(const std::string& url) const {
        return has_slot14(offsetof(openrac_api, open_link))
               && m_api->open_link(url.c_str()) == OPENRAC_HOOK_OK;
    }

    // Since 1.14: the world this game's disc belongs to; "" when the port does not say (then the
    // mod falls back to version()).
    std::string world_family() const {
        char text[64] = {};
        const bool says = has_slot14(offsetof(openrac_api, world_family))
                          && m_api->world_family(text, sizeof text) > 0;
        text[sizeof text - 1] = 0;
        return says ? text : "";
    }

    // Since 1.14: what must agree for two games to share `level`; 0 when it is not loaded or the
    // port does not say.
    std::uint32_t sim_digest(int level) const {
        std::uint32_t out = 0;
        const bool says = has_slot14(offsetof(openrac_api, sim_digest))
                          && m_api->sim_digest(level, &out) == OPENRAC_HOOK_OK;
        return says ? out : 0;
    }

    // Since 1.14: the folder the mods are in, <data>/plugins; "" when the port does not say.
    std::string plugins_folder() const {
        char text[1024] = {};
        const bool says = has_slot14(offsetof(openrac_api, plugins_folder))
                          && m_api->plugins_folder(text, sizeof text) > 0;
        return says ? text : "";
    }

    // Since 1.14: a key that stays the same for this installation; "" when the port has none.
    std::string identity_key() const {
        char text[128] = {};
        const bool says = has_slot14(offsetof(openrac_api, identity_key))
                          && m_api->identity_key(text, sizeof text) > 0;
        text[sizeof text - 1] = 0;
        return says ? text : "";
    }

    // Since 1.35: what a cutscene needs. The picture's vertical field of view in
    // degrees while the mod holds the camera (0: the game's); false without the camera or the call.
    bool camera_fov(float degrees) const {
        return has_slot14(offsetof(openrac_api, camera_fov))
               && m_api->camera_fov(m_handle, degrees) == OPENRAC_HOOK_OK;
    }

    // Since 1.35: hides the game's own HUD (the mods' lines stay) or shows it again.
    bool hud_hide(bool hidden) const {
        return has_slot14(offsetof(openrac_api, hud_hide))
               && m_api->hud_hide(m_handle, hidden ? 1 : 0) == OPENRAC_HOOK_OK;
    }

    // Since 1.35: the game's music at `gain` (0 to 1), eased; 1 gives it back.
    bool music_volume(float gain) const {
        return has_slot14(offsetof(openrac_api, music_volume))
               && m_api->music_volume(m_handle, gain) == OPENRAC_HOOK_OK;
    }

    // Since 1.35: hero_set_joints for the moby in `slot`; an empty list takes them off.
    bool moby_set_joints(int slot, const std::vector<openrac_joint_offset>& joints) const {
        return has_slot14(offsetof(openrac_api, moby_set_joints))
               && m_api->moby_set_joints(m_handle, slot, joints.empty() ? nullptr : joints.data(),
                                         static_cast<int>(joints.size()))
                      == OPENRAC_HOOK_OK;
    }

    // Since 1.35: where joint `joint` of the moby in `slot` is, as last drawn.
    bool moby_joint_position(int slot, int joint, float out[3]) const {
        return has_slot14(offsetof(openrac_api, moby_joint_position))
               && m_api->moby_joint_position(slot, joint, out) == OPENRAC_HOOK_OK;
    }

    // Since 1.35: one of the moby's class's sounds on it; its voice, or -1.
    int moby_sound_play(int slot, int sound, bool loop) const {
        return has_slot14(offsetof(openrac_api, moby_sound_play))
                   ? m_api->moby_sound_play(m_handle, slot, sound, loop ? 1 : 0)
                   : -1;
    }

    // Since 1.35: stops a voice moby_sound_play gave.
    void moby_sound_stop(int voice) const {
        if (has_slot14(offsetof(openrac_api, moby_sound_stop))) {
            m_api->moby_sound_stop(m_handle, voice);
        }
    }

    // Since 1.35: the fog and background the picture is drawn with (nullptr: the
    // game's again); false outside a level, for a value out of range or a port without it.
    bool scene_air(const openrac_air* air) const {
        return has_slot14(offsetof(openrac_api, scene_air)) && m_api->scene_air(m_handle, air) == OPENRAC_HOOK_OK;
    }

    // Since 1.35: slow motion, each tick `stretch` (1 to 8) times as long; false for
    // a value out of range or a port without it.
    bool time_stretch(float stretch) const {
        return has_slot14(offsetof(openrac_api, time_stretch)) && m_api->time_stretch(m_handle, stretch) == OPENRAC_HOOK_OK;
    }

    // Since 1.35: hides the level's tie `tie` from the picture, or shows it again;
    // false outside a level, for a number below 0 or past 65535 or a port without it.
    bool tie_hide(int tie, bool hidden) const {
        return has_slot14(offsetof(openrac_api, tie_hide)) && m_api->tie_hide(m_handle, tie, hidden ? 1 : 0) == OPENRAC_HOOK_OK;
    }

    // Since 1.35: plays animation `animation` of a skinned prop's .glb at `seconds`
    // (-1: the mesh as stored); false for a prop not the mod's or a port without it.
    bool prop_animate(int prop, int animation, float seconds, bool loop) const {
        return has_slot14(offsetof(openrac_api, prop_animate))
               && m_api->prop_animate(m_handle, prop, animation, seconds, loop ? 1 : 0) == OPENRAC_HOOK_OK;
    }

    // Since 1.35: a moby's joint's axes and place in the level, as last drawn, into
    // `out` (x, y, z axes, then the place); false for no such joint or a port without it.
    bool moby_joint_frame(int slot, int joint, float (&out)[12]) const {
        return has_slot14(offsetof(openrac_api, moby_joint_frame))
               && m_api->moby_joint_frame(slot, joint, out) == OPENRAC_HOOK_OK;
    }

    // Since 1.35: the spawn id of the placed moby in `slot` (its record's uid, which
    // stays when the level is edited; a key is the record's place), -1 for none or a port without it.
    int moby_uid(int slot) const {
        return has_slot14(offsetof(openrac_api, moby_uid)) && m_api->moby_uid != nullptr ? m_api->moby_uid(slot) : -1;
    }

    // Since 1.41: whether the port keeps pictures of the mod's for its overlay
    // (overlay_image_create, overlay_image_destroy; drawn with overlay_image()).
    bool has_overlay_images() const {
        return m_api->api_minor >= 41
               && m_api->size >= offsetof(openrac_api, overlay_image_destroy) + sizeof(void*);
    }

    // Since 1.41: keeps a copy of a `width` x `height` RGBA picture (top row first, straight
    // alpha), smooth or by the nearest pixel, for the mod's overlay. Its id (1 or more), or 0 when
    // refused (see openrac_api.overlay_image_create) or the port has no such call.
    int overlay_image_create(
        int width, int height, const std::uint8_t* rgba, bool smooth = true
    ) const {
        if (!has_overlay_images()) {
            return 0;
        }
        openrac_overlay_image image{};
        image.size = sizeof image;
        image.width = width;
        image.height = height;
        image.rgba = rgba;
        image.flags = smooth ? OPENRAC_OVERLAY_IMAGE_SMOOTH : 0u;
        const int id = m_api->overlay_image_create(m_handle, &image);
        return id > 0 ? id : 0;
    }

    // Since 1.41: lets go of the mod's picture `image`. False for one that is not the mod's or a
    // port without the call.
    bool overlay_image_destroy(int image) const {
        return has_overlay_images()
               && m_api->overlay_image_destroy(m_handle, image) == OPENRAC_HOOK_OK;
    }

    // Since 1.36: whether the port draws sharper pictures of cells the mod paints in a 2D-layer
    // texture (sharp_cells).
    bool has_sharp_cells() const {
        return m_api->api_minor >= 36
               && m_api->size >= offsetof(openrac_api, sharp_cells) + sizeof(void*);
    }

    // Since 1.36: replaces the mod's pages of sharper cells with `count` (0 clears them; the port
    // copies them), set before the mod paints the texels (see openrac_api.sharp_cells); each page's
    // and cell's `size` is the mod's to set. False when refused or the port has no such call.
    bool sharp_cells(const openrac_sharp_page* pages, int count) const {
        return has_sharp_cells() && m_api->sharp_cells(m_handle, pages, count) == OPENRAC_HOOK_OK;
    }

    // Since 1.37: whether the port lets the mod drive the pads' motors (set_motors).
    bool has_set_motors() const {
        return m_api->api_minor >= 37
               && m_api->size >= offsetof(openrac_api, set_motors) + sizeof(void*);
    }

    // Since 1.37: drives pad `port`'s motors (0 or 1, as on_pad numbers it) as the game's own
    // vibration does: `small_motor` 0 or 1, `large_motor` 0 to 255, each motor the stronger of the
    // game's and the mods'. A command lasts a fifth of a second, so send it every tick while it
    // rumbles; 0, 0 stops. Send 0, 0 at load to have the menu show the player's vibration settings
    // in a game without rumble of its own. On the game's thread only (load, on_frame, a hook),
    // never from a thread of the mod's. False when refused or the port has no such call.
    bool set_motors(int port, int small_motor, int large_motor) const {
        return has_set_motors()
               && m_api->set_motors(m_handle, port, small_motor, large_motor) == OPENRAC_HOOK_OK;
    }

    // Since 1.37: turns an option of the port's menu on or off, by its name
    // (sdk/docs/menu-options.md): OPENRAC_MENU_OPTION_ON, _OFF, or _DEFAULT for the port's choice.
    // A name the port does not know is taken and changes nothing. False for a port without the
    // call, an empty name or another state.
    bool menu_option_set(const char* option, int state) const {
        return has_slot14(offsetof(openrac_api, menu_option_set))
               && m_api->menu_option_set(m_handle, option, state) == OPENRAC_HOOK_OK;
    }

    // Since 1.42: whether the port carries services between mods (provide(), service()) and calls
    // on_mods_loaded().
    bool has_services() const {
        return m_api->api_minor >= 42
               && m_api->size >= offsetof(openrac_api, service_find) + sizeof(void*);
    }

    // Since 1.42: calls `callable()` once, after every mod's load and before the game's first tick:
    // where find() and service() see every mod that loaded. Nothing is taken there (hooks,
    // callbacks, services). Throws openrac::Error when refused or the port has no such call: check
    // has_services() first to run on older ports. Only during load.
    template <class F>
    void on_mods_loaded(F&& callable) {
        if (!has_services()) {
            throw Error("on_mods_loaded: requires interface 1.42");
        }

        // As in on_frame, the port holds the address of the stored callable.
        auto& stored = m_frames.emplace_back(std::forward<F>(callable));

        // The port refuses a callback once load is over.
        if (m_api->on_mods_loaded(m_handle, &detail::frame_thunk, &stored) != OPENRAC_OK) {
            throw Error("on_mods_loaded: refused (only during load)");
        }
    }

    // Since 1.42: offers `table` to other mods as the service `name` ("<this mod's id>/<name>"),
    // `version` 1 up. `table` is a plain C struct whose first member is its uint32_t size, kept
    // unchanged where it is until the program ends (a static). Only during load. False when refused
    // (another form of name, a version of 0, a name offered already, after load) or the port has no
    // services.
    template <class T>
    bool provide(const char* name, std::uint32_t version, const T& table) const {
        static_assert(std::is_trivially_copyable_v<T>, "a service's table is a plain C struct");
        return has_services()
               && m_api->service_provide(
                      m_handle, name, version, &table, static_cast<std::uint32_t>(sizeof(T))
                  ) == OPENRAC_OK;
    }

    // Since 1.42: the service `name` of `min_version` or above, as its provider's table `T`; null
    // for none, an older one or a port without services. `version`, when given, gets the version
    // offered (0 for none), an older one's too. A provider's older table is shorter than a newer
    // `T`: check its size before using a member it may not have. Ask in on_mods_loaded() or later,
    // and keep the pointer: it stays valid until the program ends.
    template <class T>
    const T* service(
        const char* name, std::uint32_t min_version = 1, std::uint32_t* version = nullptr
    ) const {
        openrac_service found{};
        found.size = sizeof found;
        const int result = has_services()
                               ? m_api->service_find(m_handle, name, min_version, &found)
                               : OPENRAC_E_UNKNOWN;

        if (version != nullptr) {
            *version = found.version;
        }

        return result == OPENRAC_OK ? static_cast<const T*>(found.table) : nullptr;
    }

    // Since 1.9: how the game ran the level's mobys in the last tick, and the moby in `slot` (-1:
    // none) in it, into `out`; false outside a level or for a port without it.
    bool moby_run(int slot, openrac_moby_run& out) const {
        out = {};
        out.size = sizeof out;
        return has_moby_run() && m_api->moby_run(slot, &out) == OPENRAC_HOOK_OK;
    }

    // Since 1.9: the slot of the moby at game address `moby` (a hook point's argument), -1 none.
    int moby_slot_of(gaddr moby) const { return has_world() ? m_api->moby_slot_of(moby) : -1; }

    // Since 1.9: the world keeps running under the game's menus while `on`; false for a game
    // without it.
    bool play_overlay_pause(bool on) const {
        return has_world()
               && m_api->play_overlay_pause(m_handle, on ? 1 : 0) == OPENRAC_HOOK_OK;
    }

    // Returns a view of game memory.
    Memory memory() const { return Memory(m_api->memory); }

    // Return a global's address for the code loaded now: the executable's (`relocate`) or level
    // `level`'s program's (`relocate_level`). Ask each time, because a level moves its globals.
    gaddr relocate(gaddr address) const { return m_api->relocate_data(address); }

    gaddr relocate_level(int level, gaddr address) const {
        return m_api->relocate_level_data(level, address);
    }

    // Returns the level whose program is loaded, -1 for none (the executable's).
    int loaded_level() const { return m_api->loaded_level(); }

private:
    // Returns the words for a failed openrac_api.hook, for the Error that load throws.
    static const char* hook_error(int result) {
        // Each OPENRAC_HOOK_* failure has its own words; any other code is the port's and unnamed.
        switch (result) {
            case OPENRAC_HOOK_UNKNOWN:
                return "this OpenRAC has no such hook point on this disc";
            case OPENRAC_HOOK_SIGNATURE:
                return "the hook point's signature is another";
            case OPENRAC_HOOK_TOO_LATE:
                return "hooks are taken during load only";
            default:
                return "refused";
            }
    }

    // Returns the words for a failed openrac_api.on_views or setup_vulkan.
    static const char *views_error(int result) {
      // Each failure has its own words; any other code is the port's and
      // unnamed.
      switch (result) {
      case OPENRAC_HOOK_TAKEN:
        return "another mod has it already";
      case OPENRAC_HOOK_TOO_LATE:
        return "refused (only during load)";
      case OPENRAC_HOOK_UNKNOWN:
        return "the structure is incomplete";
      default:
        return "refused";
      }
    }

    // The port's table and this mod's handle; not owned, valid for the life of the program.
    const openrac_api* m_api;
    openrac_mod* m_handle;

    // The callbacks the mod gave on_frame and on_pad, at stable addresses (a deque): the port holds
    // pointers to these.
    std::deque<detail::FrameCallable> m_frames;
    std::deque<detail::TickBoundaryCallable> m_tick_boundaries;
    std::deque<detail::PadCallable> m_pads;
    std::deque<detail::SettingChangeCallable> m_setting_changes;  // since 1.43

    // The menu pages the mod gave menu_entry, likewise at stable addresses (since 1.5).
    std::deque<detail::MenuEntry> m_menus;

    // The pages of the game's own menus the mod made, likewise (since 1.7).
    std::deque<detail::UiEntry> m_pages;
};

// Room on the game's stack for a call that takes the address of a local, given back when it goes.
// Not copyable; frames nest and must end innermost first, which scopes do. Since 1.0.
class StackFrame {
public:
    // Pushes `size` bytes (aligned to 16) on the game's stack through `mod`'s table.
    StackFrame(const Mod& mod, std::uint32_t size) : m_api(&mod.api()) {
        m_address = m_api->stack_push(size, &m_saved);
    }

    // Pops what the constructor pushed.
    ~StackFrame() { m_api->stack_pop(m_saved); }

    StackFrame(const StackFrame&) = delete;
    StackFrame& operator=(const StackFrame&) = delete;

    // Returns the game address of the room.
    gaddr address() const { return m_address; }

private:
    // The port's table; not owned.
    const openrac_api* m_api;

    // The stack as it was before the push, for the pop.
    gaddr m_saved = 0;

    // The room's game address.
    gaddr m_address = 0;
};

// ----------------------------------------------------------------------------------------------
// Entry points
// ----------------------------------------------------------------------------------------------

namespace detail {

// Logs an exception that a hook or a callback let out, as an error under the mod's id.
inline void report(const char* where, const char* what) {
    // Before load made the mod there is nobody to log under.
    if (Mod* mod = instance()) {
        mod->error(std::string("exception in ") + where + ": " + what);
    }
}

// Makes the Mod and runs `load_fn(mod)`, turning an exception out of `load_fn` into the mod's
// refusal. Returns 0 to load, 1 to refuse.
template <class Load>
int run_load(const openrac_api* api, openrac_mod* handle, Load&& load_fn) {
    Mod* mod = nullptr;

    // A throw out of load_fn refuses the load with its message, as the interface has it.
    try {
        mod = new Mod(api, handle);
        instance() = mod;
        load_fn(*mod);

        return 0;
    } catch (const std::exception& e) {
        api->fail(handle, e.what());
    } catch (...) {
        api->fail(handle, "the mod's load threw an exception that is not a std::exception");
    }

    return 1;
}

// Runs `load_fn(mod)` for openrac_mod_load, a mod in a library of its own. Returns 0 to load, 1 to
// refuse.
template <class Load>
int load(const openrac_api* api, openrac_mod* handle, Load&& load_fn) {
    // The port may load a library again before the system has unloaded it: let go of what the
    // earlier load took first.
    for (const Taken& t : taken()) {
        t.release();
    }

    taken().clear();
    loading() = nullptr;

    return run_load(api, handle, std::forward<Load>(load_fn));
}

// Runs `load_fn(mod)` for a mod built into the port's program, `id` its manifest's id. Returns 0 to
// load, 1 to refuse. Built-in mods share one program, so they share taken() and instance(): this
// lets go only of what this mod's own earlier load took, never another built-in mod's hooks.
template <class Load>
int load_built_in(const openrac_api* api, openrac_mod* handle, const char* id, Load&& load_fn) {
    auto& list = taken();
    for (auto it = list.begin(); it != list.end();) {
        if (it->owner != nullptr && std::string_view(it->owner) == id) {
            it->release();
            it = list.erase(it);
        } else {
            ++it;
        }
    }

    loading() = id;
    const int result = run_load(api, handle, std::forward<Load>(load_fn));
    loading() = nullptr;

    return result;
}

}  // namespace detail

}  // namespace openrac OPENRAC_MOD_HIDDEN

// Writes the two entry points of a C++ mod: openrac_mod_query (the id and version, as its
// manifest's) and openrac_mod_load, which calls load_fn(openrac::Mod&). A throw out of load_fn
// refuses the load with its message. `mod_id` and `mod_version` are string literals. Since 1.0.
#define OPENRAC_MOD_CPP(mod_id, mod_version, load_fn)                                              \
    extern "C" OPENRAC_MOD_EXPORT void openrac_mod_query(openrac_mod_info* info) {                 \
        info->api_major = OPENRAC_MOD_API_MAJOR;                                                   \
        info->api_minor = OPENRAC_MOD_TARGET_MINOR;                                                \
        info->id = (mod_id);                                                                       \
        info->version = (mod_version);                                                             \
    }                                                                                              \
    extern "C" OPENRAC_MOD_EXPORT int openrac_mod_load(const openrac_api* api, openrac_mod* mod) { \
        return ::openrac::detail::load(api, mod, load_fn);                                         \
    }

#endif  // OPENRAC_MOD_HPP
