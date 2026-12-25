// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Photo mode's last photo and gallery (docs/port/PHOTO_MODE.md). After a photo, a small print of
// it rises in the corner for a moment; a click on it, or G, opens the gallery: the screenshots
// folder's pictures, newest first, one at a time over the blurred game, browsed with the arrows.
// It only reads the pictures; nothing is deleted or changed.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <span>
#include <stb_image.h>
#include <string>
#include <vector>

#include "debug/menu_ui.h"
#include "debug/overlay.h"
#include "frontend.h"
#include "polaris/features/ui/photo_prints.h"
#include "program/file_places.h"

namespace openrac::frontend::debug_overlay {
namespace {

// The prints' drawing (polaris/features/ui/photo_prints.h).
namespace prints = renderer::ui::photo_prints;

constexpr int kLastSlot = 0;           // the last photo's print
constexpr float kLastSeconds = 2.6f;   // how long the last photo's print stays up
constexpr float kRiseSeconds = 0.45f;  // its rise and its fall
constexpr float kOpenRate = 12.0f;     // the gallery coming and going
constexpr float kTurnSeconds = 0.34f;  // a change of picture
constexpr int kLargestPrint = 2048;    // a print's longest side in pixels: past it, it is shrunk

// A print on the screen: its texture and its size in pixels.
struct Print {
    unsigned texture = 0;  // its GPU texture; 0 none
    int width = 0;         // its width in pixels
    int height = 0;        // its height in pixels
};

// The last photo's print and the gallery: what is shown, and how far each has come in or gone.
struct Gallery {
    Print last;                                // the last photo
    std::string last_name;                     // its file's name
    double last_at = -1e9;                     // ImGui's time when it was taken
    bool open = false;                         // the gallery is open
    float appear = 0.0f;                       // 0 shut, 1 open
    std::vector<std::filesystem::path> files;  // the pictures, newest first
    int index = 0;                             // the one in view
    Print now;                                 // its print
    Print before;                              // the one before, going out
    int slot = 1;       // the slot `now` is in (1 or 2; `before` is in the other)
    float turn = 1.0f;  // 0 to 1: the change of picture, done at 1
    int way = 1;        // its way: 1 to the next (older), -1 back
    ImVec2 at{}, to{};  // where the picture in view was drawn, for a click or a tap
};

// The last photo and the gallery; only the window's thread touches it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the gallery's free functions carry no state pointer (11.4)
Gallery g_gallery;

// Returns `t` (0 to 1, clamped) eased out: fast at the start, slow at the end.
float out_cubic(float t) {
    t = 1.0f - std::clamp(t, 0.0f, 1.0f);
    return 1.0f - t * t * t;
}

// Returns how wide `text` is drawn in `font` at its own size, in pixels.
float text_width(ImFont* font, const std::string& text) {
    return font->CalcTextSizeA(font->FontSize, FLT_MAX, 0.0f, text.c_str()).x;
}

// Returns the sums of each channel over the `step` x `step` block of `rgba` (`width` pixels a
// row) that the print's pixel (`x`, `y`) stands for.
std::array<unsigned, 4> block_sum(
    std::span<const std::uint8_t> rgba, int width, int x, int y, int step
) {
    std::array<unsigned, 4> sum{};

    // The block's rows.
    for (int dy = 0; dy < step; ++dy) {
        const std::uint8_t* row =
            rgba.data()
            + (static_cast<std::size_t>(y * step + dy) * width + static_cast<std::size_t>(x * step))
                  * 4;

        // Each byte of the block's row.
        for (int i = 0; i < step * 4; ++i) {
            sum[static_cast<std::size_t>(i % 4)] += row[i];
        }
    }

    return sum;
}

// `rgba` (`width` x `height`) shrunk by a whole factor until its longest side fits
// kLargestPrint, each pixel the mean of the block it stands for.
std::vector<std::uint8_t> shrink(
    std::span<const std::uint8_t> rgba, int width, int height, int& out_width, int& out_height
) {
    const int step = std::max(1, (std::max(width, height) + kLargestPrint - 1) / kLargestPrint);

    out_width = std::max(1, width / step);
    out_height = std::max(1, height / step);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(out_width) * out_height * 4);

    // Each row of the print.
    for (int y = 0; y < out_height; ++y) {
        // Each pixel of the row.
        for (int x = 0; x < out_width; ++x) {
            const std::array<unsigned, 4> sum = block_sum(rgba, width, x, y, step);
            const auto count = static_cast<unsigned>(step * step);

            // Each channel's mean.
            for (std::size_t c = 0; c < 4; ++c) {
                out[(static_cast<std::size_t>(y) * out_width + x) * 4 + c] =
                    static_cast<std::uint8_t>(sum[c] / count);
            }
        }
    }

    return out;
}

// Puts a picture in `slot`, shrunk first when it is large; its print.
Print put_print(int slot, int width, int height, std::span<const std::uint8_t> rgba) {
    // Not a whole picture.
    if (width <= 0 || height <= 0
        || rgba.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4) {
        return {};
    }

    int w = width;
    int h = height;
    std::vector<std::uint8_t> small;

    // Large: shrunk, so it fits any GPU's textures and takes little memory.
    if (std::max(width, height) > kLargestPrint) {
        small = shrink(rgba, width, height, w, h);
        rgba = small;
    }

    unsigned texture = 0;

    run_graphics([&] { texture = prints::put(slot, w, h, rgba); });

    return {texture, w, h};
}

// Whether a photo is being taken: the gallery and the last photo's print stay out of it.
bool shooting() {
    return s.photo.shoot || s.photo.exposing || s.shot_tick.has_value()
           || s.photo.shot_frame[0] > 0;
}

// Whether `path` ends in one of the file types photo mode writes.
bool is_picture(const std::filesystem::path& path) {
    const std::filesystem::path extension = path.extension();

    return std::any_of(
        frontend::photo_output::kFormats.begin(),
        frontend::photo_output::kFormats.end(),
        [&](const frontend::photo_output::Format& format) { return extension == format.extension; }
    );
}

// The screenshots folder's pictures, newest first.
std::vector<std::filesystem::path> list_pictures() {
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> found;
    std::error_code error;

    // Each picture in the folder.
    for (const auto& entry :
         std::filesystem::directory_iterator(program::screenshots_dir(), error)) {
        // Pictures only: the file types photo mode writes.
        if (entry.is_regular_file(error) && is_picture(entry.path())) {
            found.emplace_back(entry.last_write_time(error), entry.path());
        }
    }

    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) {
        return a.first > b.first;
    });
    std::vector<std::filesystem::path> out;

    out.reserve(found.size());

    // Their paths, in that order.
    for (auto& [when, path] : found) {
        out.push_back(std::move(path));
    }

    return out;
}

// Loads picture `index` into the next slot: it becomes `now`, the last `now` goes out.
void show(int index, int way) {
    // Nothing to show.
    if (g_gallery.files.empty()) {
        return;
    }

    g_gallery.index = std::clamp(index, 0, static_cast<int>(g_gallery.files.size()) - 1);
    int w = 0;
    int h = 0;
    int channels = 0;

    const std::u8string name =
        g_gallery.files[static_cast<std::size_t>(g_gallery.index)].u8string();
    stbi_uc* pixels = stbi_load(reinterpret_cast<const char*>(name.c_str()), &w, &h, &channels, 4);

    // An unreadable file shows as an empty frame.
    if (pixels == nullptr) {
        w = h = 0;
    }

    const int slot = 3 - g_gallery.slot;

    const Print print = put_print(
        slot, w, h, std::span<const std::uint8_t>(pixels, static_cast<std::size_t>(w) * h * 4)
    );
    stbi_image_free(pixels);
    g_gallery.before = g_gallery.now;
    g_gallery.now = print;
    g_gallery.slot = slot;
    g_gallery.turn = 0.0f;
    g_gallery.way = way;
}

// The largest box of `p`'s shape that fits `room`, centred on `centre`.
std::pair<ImVec2, ImVec2> fit(const Print& p, ImVec2 centre, ImVec2 room) {
    const float aspect =
        p.height > 0 ? static_cast<float>(p.width) / static_cast<float>(p.height) : 16.0f / 9.0f;
    float w = room.x;
    float h = w / aspect;

    // Too tall: the height decides.
    if (h > room.y) {
        h = room.y;
        w = h * aspect;
    }

    return {
        ImVec2(centre.x - w * 0.5f, centre.y - h * 0.5f),
        ImVec2(centre.x + w * 0.5f, centre.y + h * 0.5f)
    };
}

// A print drawn in `a` to `b`, rounded, at `alpha`, on a soft shadow.
void draw_print(ImDrawList* list, const Print& p, ImVec2 a, ImVec2 b, float alpha) {
    const float round = dp(10.0f);

    // Its shadow, a few soft layers under it.
    for (int i = 1; i <= 4; ++i) {
        const float grow = dp(3.0f) * static_cast<float>(i);

        list->AddRectFilled(
            ImVec2(a.x - grow, a.y - grow + dp(6.0f)),
            ImVec2(b.x + grow, b.y + grow + dp(6.0f)),
            ui_colors::fade(ui().ink_deep, 0.12f * alpha),
            round + grow
        );
    }

    // An empty frame for a picture that did not load.
    if (p.texture == 0) {
        list->AddRectFilled(a, b, ui_colors::fade(ui().panel, alpha), round);
        return;
    }

    list->AddImageRounded(
        static_cast<ImTextureID>(p.texture),
        a,
        b,
        ImVec2(0.0f, 0.0f),
        ImVec2(1.0f, 1.0f),
        IM_COL32(255, 255, 255, static_cast<int>(255.0f * alpha)),
        round
    );
}

// Returns the name of the key that opens the gallery: the pad's Back button, none on a touch
// screen (a tap opens it), or G on a keyboard.
std::string gallery_key() {
    // A pad that was used last names its own button.
    if (s.menu_motion.pad) {
        return pad_name(pad_type(), SDL_GAMEPAD_BUTTON_BACK);
    }

    // A touch screen has no key to name.
    if (drawer_possible()) {
        return "";
    }

    return "G";
}

// Lays an invisible button over the last photo's card, from `a` to `b`, that opens the gallery.
void open_on_click(ImVec2 a, ImVec2 b) {
    // A click on it opens the gallery.
    ImGui::SetNextWindowPos(a);
    ImGui::SetNextWindowSize(ImVec2(b.x - a.x, b.y - a.y));
    ImGui::Begin(
        "##photo_last",
        nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground
            | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing
            | ImGuiWindowFlags_NoNav
    );
    ImGui::SetCursorScreenPos(a);

    // Pressed: the gallery, at the last photo.
    if (ImGui::InvisibleButton("##photo_last_open", ImVec2(b.x - a.x, b.y - a.y))) {
        photo_gallery_toggle();
    }

    ImGui::End();
}

// The last photo's print in the bottom right corner: it rises, stays a moment and sinks.
void draw_last(const ImGuiViewport* viewport) {
    const float since = static_cast<float>(ImGui::GetTime() - g_gallery.last_at);

    // Gone, the gallery is over it, or a photo is being taken (it would be in it).
    if (g_gallery.last.texture == 0 || since > kLastSeconds + kRiseSeconds || g_gallery.open
        || shooting()) {
        return;
    }

    const float rise = since < kRiseSeconds
                           ? out_cubic(since / kRiseSeconds)
                           : 1.0f - out_cubic((since - kLastSeconds) / kRiseSeconds);
    const float alpha = std::clamp(rise, 0.0f, 1.0f);
    const float w = dp(220.0f);

    const float h = g_gallery.last.height > 0 ? w * static_cast<float>(g_gallery.last.height)
                                                    / static_cast<float>(g_gallery.last.width)
                                              : w * 9.0f / 16.0f;
    const float plate = dp(8.0f);
    const float line = menu_fonts.small->FontSize + dp(10.0f);

    // Bottom left, beside photo mode's panel on the right (photo_mode.cpp).
    const ImVec2 b(
        viewport->Pos.x + dp(24.0f) + w + plate * 2.0f,
        viewport->Pos.y + viewport->Size.y - dp(24.0f) + (1.0f - alpha) * dp(24.0f)
    );
    const ImVec2 a(b.x - w - plate * 2.0f, b.y - h - plate * 2.0f - line);
    ImDrawList* list = ImGui::GetForegroundDrawList();

    list->AddRectFilled(a, b, ui_colors::fade(ui().panel, 0.96f * alpha), dp(14.0f));
    draw_print(
        list,
        g_gallery.last,
        ImVec2(a.x + plate, a.y + plate),
        ImVec2(b.x - plate, a.y + plate + h),
        alpha
    );
    const std::string open = gallery_key();
    const char* text = open.empty() ? "Saved. Tap to see your photos" : "Saved. Your photos";
    float x = a.x + plate;
    const float middle = b.y - line * 0.5f - plate * 0.25f;

    // The key that opens it, where the device has keys.
    if (!open.empty()) {
        x += key_cap(list, x, middle, open, alpha) + dp(6.0f);
    }

    list->AddText(
        menu_fonts.small,
        menu_fonts.small->FontSize,
        ImVec2(x, beside_caps(menu_fonts.small, middle)),
        ui_colors::fade(ui().soft, alpha),
        text
    );
    open_on_click(a, b);
}

// Draws the gallery's pictures in `list`: the one going out, and the one in view coming in, in
// `room` around `centre`, at `alpha`. Keeps where the one in view was drawn, for a click or a tap.
void draw_gallery_prints(ImDrawList* list, ImVec2 centre, ImVec2 room, float alpha) {
    const float shift = dp(70.0f);
    const float turn = out_cubic(g_gallery.turn);
    const float grow = 0.97f + 0.03f * alpha;

    // The one going out, toward the side it was left by.
    if (g_gallery.turn < 1.0f && g_gallery.before.width > 0) {
        auto [a, b] = fit(g_gallery.before, centre, ImVec2(room.x * grow, room.y * grow));
        const float dx = -static_cast<float>(g_gallery.way) * shift * turn;

        draw_print(
            list,
            g_gallery.before,
            ImVec2(a.x + dx, a.y),
            ImVec2(b.x + dx, b.y),
            alpha * (1.0f - turn)
        );
    }

    // The one in view, coming in from the other side.
    if (!g_gallery.files.empty()) {
        auto [a, b] = fit(g_gallery.now, centre, ImVec2(room.x * grow, room.y * grow));
        g_gallery.at = a;
        g_gallery.to = b;
        const float dx = static_cast<float>(g_gallery.way) * shift * (1.0f - turn);

        draw_print(list, g_gallery.now, ImVec2(a.x + dx, a.y), ImVec2(b.x + dx, b.y), alpha * turn);
    }
}

// Draws the name and place of the picture in view in `list`, centred on `centre_x` above `foot`.
void draw_gallery_caption(ImDrawList* list, float centre_x, float foot, float alpha) {
    ImFont* body = menu_fonts.body;
    ImFont* small = menu_fonts.small;

    const std::string name =
        g_gallery.files.empty()
            ? std::string("No photos yet")
            : g_gallery.files[static_cast<std::size_t>(g_gallery.index)].filename().string();
    const std::string place =
        g_gallery.files.empty()
            ? std::string()
            : std::format("{} of {}", g_gallery.index + 1, g_gallery.files.size());
    const float name_w = text_width(body, name);
    const float place_w = place.empty() ? 0.0f : dp(14.0f) + text_width(small, place);
    const float x = centre_x - (name_w + place_w) * 0.5f;

    list->AddText(
        body,
        body->FontSize,
        ImVec2(x, foot - dp(44.0f)),
        ui_colors::fade(ui().text, alpha),
        name.c_str()
    );

    // Its place among them.
    if (!place.empty()) {
        list->AddText(
            small,
            small->FontSize,
            ImVec2(
                x + name_w + dp(14.0f), foot - dp(44.0f) + (body->FontSize - small->FontSize) * 0.6f
            ),
            ui_colors::fade(ui().gold, alpha),
            place.c_str()
        );
    }
}

// Draws the keys that browse and close the gallery in `list`, centred on `centre_x` at `foot`, or
// a line on what a tap does on a touch screen.
void draw_gallery_keys(ImDrawList* list, float centre_x, float foot, float alpha) {
    ImFont* small = menu_fonts.small;
    const bool pad = s.menu_motion.pad;

    // A touch screen has no keys: a line on what a tap does.
    if (drawer_possible() && !pad) {
        const char* line = "Tap a side to browse, outside to close";

        list->AddText(
            small,
            small->FontSize,
            ImVec2(centre_x - text_width(small, line) * 0.5f, foot - small->FontSize * 0.5f),
            ui_colors::fade(ui().soft, alpha),
            line
        );
        return;
    }

    const std::string back = pad ? pad_name(pad_type(), SDL_GAMEPAD_BUTTON_DPAD_LEFT) : "Left";
    const std::string on = pad ? pad_name(pad_type(), SDL_GAMEPAD_BUTTON_DPAD_RIGHT) : "Right";
    const std::string shut = pad ? pad_name(pad_type(), SDL_GAMEPAD_BUTTON_EAST) : "G";

    const float caps = key_cap_width(back) + dp(4.0f) + key_cap_width(on) + dp(6.0f)
                       + text_width(small, "Browse") + dp(18.0f) + key_cap_width(shut) + dp(6.0f)
                       + text_width(small, "Close");
    float x = centre_x - caps * 0.5f;
    const float middle = foot;

    x += key_cap(list, x, middle, back, alpha) + dp(4.0f);
    x += key_cap(list, x, middle, on, alpha) + dp(6.0f);
    list->AddText(
        small,
        small->FontSize,
        ImVec2(x, beside_caps(small, middle)),
        ui_colors::fade(ui().soft, alpha),
        "Browse"
    );
    x += text_width(small, "Browse") + dp(18.0f);
    x += key_cap(list, x, middle, shut, alpha) + dp(6.0f);
    list->AddText(
        small,
        small->FontSize,
        ImVec2(x, beside_caps(small, middle)),
        ui_colors::fade(ui().soft, alpha),
        "Close"
    );
}

// The gallery over the blurred game: the picture in view, the one going out, its name, its
// place and the keys.
void draw_gallery(const ImGuiViewport* viewport, const Shown& shown) {
    // Shut and gone.
    if (g_gallery.appear <= 0.0f) {
        return;
    }

    const float alpha = out_cubic(g_gallery.appear);

    game_backdrop(viewport, shown, alpha);
    ImDrawList* list = ImGui::GetForegroundDrawList();

    const ImVec2 centre(
        viewport->Pos.x + viewport->Size.x * 0.5f, viewport->Pos.y + viewport->Size.y * 0.46f
    );
    const ImVec2 room(viewport->Size.x * 0.84f, viewport->Size.y * 0.74f);

    draw_gallery_prints(list, centre, room, alpha);

    // Under it: its name and place, then the keys.
    const float foot = viewport->Pos.y + viewport->Size.y - dp(36.0f);

    draw_gallery_caption(list, centre.x, foot, alpha);
    draw_gallery_keys(list, centre.x, foot, alpha);
}

// Returns the way a key or a pad button browses the gallery: 1 to the next, -1 back, 0 for any
// other. `b` is the pad button pressed, or -1.
int browse_way(SDL_Keycode key, int b) {
    // Right, the pad's right and its right shoulder go to the next.
    if (key == SDLK_RIGHT || b == SDL_GAMEPAD_BUTTON_DPAD_RIGHT
        || b == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) {
        return 1;
    }

    // Left, the pad's left and its left shoulder go back.
    if (key == SDLK_LEFT || b == SDL_GAMEPAD_BUTTON_DPAD_LEFT
        || b == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) {
        return -1;
    }

    return 0;
}

// Shows the picture `way` (1 or -1) from the one in view, held at the ends.
void browse_by(int way) {
    const int next =
        std::clamp(g_gallery.index + way, 0, static_cast<int>(g_gallery.files.size()) - 1);

    // Not past an end.
    if (next != g_gallery.index) {
        show(next, way);
    }
}

// Takes a click or a tap at (`x`, `y`): on the picture's left or right half it browses, outside
// it closes.
void gallery_click(float x, float y) {
    // Outside the picture: closed.
    if (x < g_gallery.at.x || x > g_gallery.to.x || y < g_gallery.at.y || y > g_gallery.to.y) {
        photo_gallery_toggle();
        return;
    }

    // The left half goes back, the right half to the next.
    const int step = x < (g_gallery.at.x + g_gallery.to.x) * 0.5f ? -1 : 1;

    browse_by(step);
}

}  // namespace

void photo_gallery_taken(
    const std::string& path, int width, int height, std::span<const std::uint8_t> rgba
) {
    g_gallery.last = put_print(kLastSlot, width, height, rgba);
    g_gallery.last_name = std::filesystem::path(path).filename().string();
    g_gallery.last_at = ImGui::GetTime();
}

bool photo_gallery_open() {
    return g_gallery.open;
}

void photo_gallery_toggle() {
    g_gallery.open = !g_gallery.open;

    // Opening: the folder as it is now, from the newest.
    if (g_gallery.open) {
        g_gallery.files = list_pictures();
        g_gallery.now = {};
        g_gallery.before = {};
        show(0, 1);
        g_gallery.turn = 1.0f;
    }
}

bool photo_gallery_event(const SDL_Event& e) {
    const bool down = e.type == SDL_EVENT_KEY_DOWN;
    const bool button = e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    const SDL_Keycode key = down ? e.key.key : SDLK_UNKNOWN;
    const int b = button ? e.gbutton.button : -1;

    // Shut: only G (or the pad's Back) opens it, and not while a photo is being taken.
    if (!g_gallery.open) {
        // A photo being taken keeps its keys.
        if (shooting()) {
            return false;
        }

        // G or Back.
        if ((down && !e.key.repeat && key == SDLK_G) || b == SDL_GAMEPAD_BUTTON_BACK) {
            photo_gallery_toggle();
            return true;
        }

        return false;
    }

    // Close: G, Esc, the pad's east button or Back.
    if ((down && !e.key.repeat && (key == SDLK_G || key == SDLK_ESCAPE))
        || b == SDL_GAMEPAD_BUTTON_EAST || b == SDL_GAMEPAD_BUTTON_BACK) {
        photo_gallery_toggle();
        return true;
    }

    const int way = browse_way(key, b);

    // Browse: to the next or the last, held at the ends.
    if (way != 0) {
        browse_by(way);
        return true;
    }

    // A click or a tap: on the picture's left or right half it browses, outside it closes.
    if (e.type == SDL_EVENT_MOUSE_BUTTON_UP && e.button.button == SDL_BUTTON_LEFT) {
        gallery_click(e.button.x, e.button.y);
        return true;
    }

    // The wheel browses too.
    if (e.type == SDL_EVENT_MOUSE_WHEEL && e.wheel.y != 0.0f) {
        browse_by(e.wheel.y < 0.0f ? 1 : -1);
        return true;
    }

    // While it is open nothing else takes the keys, the buttons or the pointer.
    return down || button || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN
           || e.type == SDL_EVENT_MOUSE_MOTION || e.type == SDL_EVENT_KEY_UP
           || e.type == SDL_EVENT_GAMEPAD_BUTTON_UP;
}

void photo_gallery_frame(const Shown& shown) {
    // The menu over it, or photo mode gone: it shuts.
    if (g_gallery.open && (s.menu_open || !s.photo.on)) {
        photo_gallery_toggle();
    }

    const float seconds = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.1f);
    const float target = g_gallery.open ? 1.0f : 0.0f;

    g_gallery.appear += (target - g_gallery.appear) * (1.0f - std::exp(-kOpenRate * seconds));

    // Near enough: it lands.
    if (std::abs(target - g_gallery.appear) < 1e-3f) {
        g_gallery.appear = target;
    }

    g_gallery.turn = std::min(1.0f, g_gallery.turn + seconds / kTurnSeconds);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();

    draw_last(viewport);
    draw_gallery(viewport, shown);
}

bool photo_gallery_busy() {
    return g_gallery.appear > 0.0f
           || (g_gallery.last.texture != 0
               && ImGui::GetTime() - g_gallery.last_at < kLastSeconds + kRiseSeconds);
}

void photo_gallery_release() {
    prints::release();
    g_gallery.last = {};
    g_gallery.now = {};
    g_gallery.before = {};
}

}  // namespace openrac::frontend::debug_overlay
