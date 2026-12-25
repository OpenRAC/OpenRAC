// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "mpui/front/common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "mpui/front/text_edit.h"

namespace openrac::mpui::front {
namespace {

// A chat line's pitch, and the most characters of one, which is the game's own field.
constexpr float kChatPitch = 16.5f;
constexpr int kChatMost = 62;
// How much higher a popup is than what its caller asks for.
constexpr float kPopupBands = 37.0f;
// Where the panel ends and the commands begin.
constexpr float kPopupBottom = 392.0f;
// What begin_popup() counts beside the area inside, and the heading's part of it.
constexpr float kPopupEdges = 56.0f;
constexpr float kPopupHeading = 28.5f;
// A message box's margins.
constexpr float kMessageSide = 8.0f;
constexpr float kMessageTop = 5.0f;
constexpr float kMessageBottom = 6.0f;

}  // namespace

Colour name_colour(std::uint32_t flags, bool focused) {
    if ((flags & OPENRAC_FRONT_BLOCKED) != 0) {
        return theme::kDisabled;
    }
    if ((flags & (OPENRAC_FRONT_SELF | OPENRAC_FRONT_IS_FRIEND)) != 0) {
        return focused ? mix(theme::kFriend, theme::kBright, 0.35f) : theme::kFriend;
    }

    return focused ? theme::kBright : theme::kGold;
}

Icon platform_icon(int platform) {
    switch (platform) {
        case OPENRAC_FRONT_WINDOWS:
        case OPENRAC_FRONT_LINUX:
        case OPENRAC_FRONT_MACOS:
            return Icon::COMPUTER;
        case OPENRAC_FRONT_ANDROID:
            return Icon::PHONE;
        case OPENRAC_FRONT_HIDDEN_CARD:
            return Icon::HIDDEN;
        default:
            return Icon::UNKNOWN_DEVICE;
    }
}

Icon input_icon(int input) {
    switch (input) {
        case OPENRAC_FRONT_KEYBOARD:
            return Icon::KEYBOARD;
        case OPENRAC_FRONT_TOUCH:
            return Icon::TOUCH;
        case OPENRAC_FRONT_XBOX_PAD:
        case OPENRAC_FRONT_PLAYSTATION_PAD:
        case OPENRAC_FRONT_SWITCH_PAD:
        case OPENRAC_FRONT_OTHER_PAD:
            return Icon::PAD;
        default:
            return Icon::NONE;
    }
}

std::string describe_card(const openrac_front_person& person) {
    static constexpr std::array<const char*, 4> kPlatforms{"Windows", "Linux", "macOS", "Android"};
    static constexpr std::array<const char*, 6> kInputs{
        "Xbox pad", "PlayStation pad", "Switch pad", "controller", "keyboard and mouse", "touch"
    };

    if (person.platform == OPENRAC_FRONT_HIDDEN_CARD) {
        return say("Card hidden");
    }
    if (person.platform == OPENRAC_FRONT_NO_CARD) {
        return say("Device not known");
    }

    const auto platform = static_cast<std::size_t>(person.platform);
    std::string out = platform < kPlatforms.size() ? kPlatforms[platform] : person.platform_name;
    const auto input = static_cast<std::size_t>(person.input);

    if (input < kInputs.size()) {
        out += ", ";
        out += say(kInputs[input]);
    }

    return out;
}

void draw_card_icons(Front& front, const Area& area, const openrac_front_person& person, bool lit) {
    const Colour tone = lit ? theme::kBright : theme::kGold.faded(0.85f);
    Area line = area;

    // Someone away has no device to show.
    if (person.platform == OPENRAC_FRONT_NO_CARD) {
        return;
    }

    // A platform without an icon of its own says its name, as much as fits.
    if (person.platform == OPENRAC_FRONT_OTHER_PLATFORM && person.platform_name[0] != 0) {
        front.paint().text(
            line.cut_left(18.0f),
            capitals(std::string(person.platform_name).substr(0, 3)),
            {Font::PLAIN, 8.5f},
            tone
        );
    } else {
        front.paint()
            .icon(platform_icon(person.platform), line.cut_left(14.0f), theme::kIcon, tone);
        line.cut_left(4.0f);
    }

    const Icon input =
        person.platform == OPENRAC_FRONT_HIDDEN_CARD ? Icon::NONE : input_icon(person.input);

    if (input != Icon::NONE) {
        front.paint().icon(input, line.cut_left(15.0f), theme::kIcon + 1.0f, tone);
    }
}

void draw_name(Front& front, const Area& area, const openrac_front_person& person, Colour colour) {
    Painter& paint = front.paint();
    const float name = paint.width(person.name, kBodyText);
    const std::string tag = person.tag[0] != 0 ? "#" + std::string(person.tag) : std::string();
    Area line = area;

    if (!tag.empty() && name + 5.0f + paint.width(tag, kSmallText) <= area.w) {
        paint.text(line.cut_left(name + 1.0f), person.name, kBodyText, colour);
        line.cut_left(4.0f);
        paint.text(line, tag, kSmallText, theme::kMuted);
    } else {
        paint.text(line, person.name, kBodyText, colour);
    }
}

Icon person_mark(const openrac_front_person& person, Colour& colour) {
    colour = theme::kGold;

    if (has(person, OPENRAC_FRONT_TALKING)) {
        colour = theme::kFriend;
        return Icon::TALKING;
    }
    // The crown leads this room or clan, the shield is staff of the server.
    if (has(person, OPENRAC_FRONT_HOST | OPENRAC_FRONT_LEADER)) {
        return Icon::CROWN;
    }
    if (has(person, OPENRAC_FRONT_ADMIN | OPENRAC_FRONT_HEAD_ADMIN)) {
        return Icon::SHIELD;
    }
    if (has(person, OPENRAC_FRONT_MODERATOR)) {
        colour = theme::kMuted;
        return Icon::SHIELD;
    }
    if (has(person, OPENRAC_FRONT_BLOCKED)) {
        colour = theme::kDisabled;
        return Icon::BLOCK;
    }
    if (has(person, OPENRAC_FRONT_MUTED_CHAT | OPENRAC_FRONT_MUTED_VOICE)) {
        colour = theme::kDisabled;
        return Icon::SPEAKER_OFF;
    }
    if (has(person, OPENRAC_FRONT_NO_VOICE)) {
        colour = theme::kDisabled;
        return Icon::MICROPHONE_OFF;
    }
    if (has(person, OPENRAC_FRONT_REQUESTED)) {
        colour = theme::kFriend;
        return Icon::FRIEND_ADD;
    }

    return Icon::NONE;
}

void draw_team(Front& front, Point centre, int team, float size) {
    if (team < 0 || team > 7) {
        return;
    }

    Painter& paint = front.paint();
    const Colour colour = theme::kTeams[team];
    const float r = size * 0.5f;
    const auto at = [&](float x, float y) {
        return Point{centre.x + x * r, centre.y + y * r};
    };

    // The first four teams each have a shape; the others repeat them with a dark middle.
    switch (team % 4) {
        case 0:
            paint.dot(centre, r, colour);
            break;
        case 1: {
            const std::array<Point, 4> square{
                at(-0.9f, -0.9f), at(0.9f, -0.9f), at(0.9f, 0.9f), at(-0.9f, 0.9f)
            };
            paint.shape(square, colour);
            break;
        }
        case 2: {
            const std::array<Point, 3> triangle{at(0.0f, -1.1f), at(1.1f, 0.85f), at(-1.1f, 0.85f)};
            paint.shape(triangle, colour);
            paint.line(triangle, 0.6f, colour, true);
            break;
        }
        default: {
            const std::array<Point, 4> diamond{
                at(0.0f, -1.2f), at(1.2f, 0.0f), at(0.0f, 1.2f), at(-1.2f, 0.0f)
            };
            paint.shape(diamond, colour);
            paint.line(diamond, 0.6f, colour, true);
            break;
        }
    }

    if (team >= 4) {
        paint.dot(centre, r * 0.4f, theme::kPopup.with_alpha(1.0f));
    }
}

std::string_view team_name(const openrac_front_state& state, int team) {
    static constexpr std::array<const char*, 8> kNames{
        "Blue", "Red", "Green", "Orange", "Yellow", "Purple", "Aqua", "Pink"
    };

    if (team < 0 || team > 7) {
        return "";
    }

    const char* given = state.match.team_names[team];

    return given[0] != 0 ? std::string_view(given)
                         : std::string_view(say(kNames[static_cast<std::size_t>(team)]));
}

void draw_sliding(
    Front& front, const Area& area, std::string_view text, TextStyle style, Colour colour
) {
    constexpr double kRest = 2.5;    // Seconds it stands still at either end.
    constexpr double kSpeed = 32.0;  // Units a second.
    Painter& paint = front.paint();
    const float over = paint.width(text, style) - area.w;

    if (over <= 0.0f) {
        paint.text(area, text, style, colour);
        return;
    }

    const double way = static_cast<double>(over) / kSpeed;
    const double at = std::fmod(front.ui().time(), 2.0 * (kRest + way));
    const double there = std::clamp((at - kRest) / way, 0.0, 1.0);
    const double back = std::clamp((at - 2.0 * kRest - way) / way, 0.0, 1.0);
    Area moved = area;
    moved.x -= over * static_cast<float>(there - back);
    moved.w += over + 1.0f;
    paint.clip(area);
    paint.text(moved, text, style, colour);
    paint.unclip();
}

// Copies `text` into a field of `size` bytes, cut between whole characters.
void copy_text(char* out, std::size_t size, std::string_view text) {
    std::size_t length = std::min(text.size(), size - 1);

    // Never half a character: its later bytes have 10 in their top bits.
    while (length > 0 && length < text.size()
           && (static_cast<unsigned char>(text[length]) & 0xC0u) == 0x80u) {
        --length;
    }

    std::memcpy(out, text.data(), length);
    out[length] = 0;
}

std::string capitals(std::string text) {
    openrac_to_capitals(text.data());

    return text;
}

std::string count_text(int count) {
    return count < 0 ? std::string("-") : std::to_string(count);
}

std::string of_text(int count, int most) {
    return most > 0 ? std::to_string(std::max(count, 0)) + "/" + std::to_string(most)
                    : count_text(count);
}

std::string minutes_text(int minutes) {
    return minutes > 0 ? say("{0} min", std::to_string(minutes))
                       : std::string(say("No time limit"));
}

// ---- Chat ----

void draw_chat_lines(Front& front, const Area& box, std::string_view name) {
    Area area = box.inset(theme::kPad * 0.5f, 0.0f);
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    const openrac_front_state& state = front.state();
    Memory& memory = front.memory();
    const Input& input = ui.input();

    // One printed line: what it says, and the part of it that is the sender's name.
    struct Printed {
        std::string text;
        std::string sender;
        const openrac_front_line* line;
    };

    std::vector<Printed> printed;

    for (int n = 0; n < state.line_count; ++n) {
        const openrac_front_line& line = state.lines[n];
        const bool system = line.kind == OPENRAC_FRONT_LINE_SYSTEM;
        std::string sender = system ? std::string() : std::string(line.name);

        if (line.kind == OPENRAC_FRONT_LINE_WHISPER) {
            sender = say("{0} whispers", sender);
        } else if (line.kind == OPENRAC_FRONT_LINE_WHISPER_SENT) {
            sender = say("To {0}", sender);
        } else if (line.kind == OPENRAC_FRONT_LINE_TEAM) {
            sender = say("[Team] {0}", sender);
        }
        if (!sender.empty()) {
            sender += ':';
        }

        const std::string whole = sender.empty() ? line.text : sender + ' ' + line.text;
        bool first = true;

        for (std::string& part : paint.wrap(whole, kSmallText, area.w - 12.0f)) {
            printed.push_back({std::move(part), first ? sender : std::string(), &line});
            first = false;
        }
    }

    const float high = static_cast<float>(printed.size()) * kChatPitch;

    // Only whole lines show at the top.
    if (high > area.h) {
        area.cut_top(std::fmod(area.h, kChatPitch));
    }

    const float most = std::max(0.0f, high - area.h);
    const bool over = ui.active() && input.has_pointer && area.contains(input.pointer);

    // The wheel, a drag and Page Up look back; at the bottom the lines follow the talk.
    if (over && input.wheel != 0.0f) {
        memory.chat_scroll += input.wheel * kChatPitch * 2.0f;
    }
    // L2 talks where there is voice chat. R2 then looks back on its own, and from the oldest lines
    // returns to the newest.
    const bool talks = front.state().can_talk != 0 || front.state().voice_off != 0;

    if (ui.take(PRESS_PAGE_UP) || (!talks && ui.take(PRESS_L2))) {
        memory.chat_scroll += area.h * 0.7f;
    }
    if (ui.take(PRESS_PAGE_DOWN) || (!talks && ui.take(PRESS_R2))) {
        memory.chat_scroll -= area.h * 0.7f;
    }
    if (talks && ui.take(PRESS_R2)) {
        memory.chat_scroll = memory.chat_scroll >= most ? 0.0f : memory.chat_scroll + area.h * 0.7f;
    }

    memory.chat_scroll = std::clamp(memory.chat_scroll, 0.0f, most);
    const float shift = ui.glide(make_id(name, 1), memory.chat_scroll, theme::kEase);

    if (printed.empty()) {
        paint.text(
            area, say("No messages yet"), kSmallText, theme::kMuted.faded(0.8f), Align::CENTRE
        );
    }

    paint.clip(area);
    // Short talk starts at the top; long talk hangs from the bottom.
    float y = high < area.h ? area.y : area.bottom() - high + shift;

    for (const Printed& each : printed) {
        const Area line{area.x + 2.0f, y, area.w - 10.0f, kChatPitch};
        y += kChatPitch;

        if (line.bottom() < area.y || line.y > area.bottom()) {
            continue;
        }

        const int kind = each.line->kind;
        const bool whisper =
            kind == OPENRAC_FRONT_LINE_WHISPER || kind == OPENRAC_FRONT_LINE_WHISPER_SENT;
        const Colour words = kind == OPENRAC_FRONT_LINE_SYSTEM ? theme::kMuted
                             : whisper                         ? theme::kWhisper
                                                               : theme::kGold;

        // The name goes over its own part of the line in its colour.
        if (each.sender.empty()) {
            paint.text(line, each.text, kSmallText, words);
        } else {
            const bool own =
                (each.line->flags & (OPENRAC_FRONT_SELF | OPENRAC_FRONT_IS_FRIEND)) != 0;
            const int team = each.line->team;
            const Colour sender = team >= 0 && team < 8 ? theme::kTeams[team]
                                  : own                 ? theme::kFriend
                                                        : theme::kBright;
            const float wide = paint.text(line, each.sender, kSmallText, sender);
            const std::string_view rest = std::string_view(each.text).substr(
                std::min(each.sender.size() + 1, each.text.size())
            );
            paint.text(
                {line.x + wide + 4.0f, line.y, line.w - wide - 4.0f, line.h},
                rest,
                kSmallText,
                words
            );
        }
    }

    paint.unclip();

    if (most > 0.0f) {
        const float thumb = std::max(area.h * area.h / high, 16.0f);
        const float top = area.y + (area.h - thumb) * (1.0f - shift / most);
        paint.fill({area.right() - 2.5f, area.y, 2.5f, area.h}, theme::kLine.faded(0.4f));
        paint.fill({area.right() - 2.5f, top, 2.5f, thumb}, theme::kLineHot.faded(0.75f));
    }

    if (state.line_count > 0 && memory.chat_scroll <= 0.0f) {
        memory.seen_line = state.lines[state.line_count - 1].id;
    }
}

void draw_chat_entry(Front& front, const Area& area, std::string_view name) {
    Ui& ui = front.ui();
    Memory& memory = front.memory();
    Area line = area;
    const Area send = line.cut_right(24.0f);
    const Area left = line.cut_right(24.0f);
    line.cut_right(4.0f);

    if (front.state().can_chat == 0) {
        front.paint().text(
            area.inset(theme::kPad * 0.5f, 0.0f),
            say("Chat is off on this server"),
            kSmallText,
            theme::kMuted
        );
        return;
    }

    bool done = ui.text_field(line, name, memory.draft, say("Say something..."), kChatMost);
    const Item button = ui.item(make_id(name, 2), send, !memory.draft.empty());
    front.paint().icon(
        Icon::SEND,
        send,
        13.0f,
        button.focused ? theme::kBright : theme::kGold.faded(button.enabled ? 1.0f : 0.4f)
    );
    front.paint().text(
        left,
        std::to_string(kChatMost - static_cast<int>(count_characters(memory.draft))),
        kSmallText,
        theme::kMuted,
        Align::CENTRE
    );
    done = done || button.chosen;

    // An empty line, or one of spaces, is not sent.
    if (done && memory.draft.find_first_not_of(' ') != std::string::npos) {
        front.send(OPENRAC_FRONT_DO_SAY, memory.team_chat ? 1 : 0, 0, 0, memory.draft);
        memory.draft.clear();
        memory.chat_scroll = 0.0f;

        // The next line is written at once with a keyboard; the on-screen keys go away.
        if (ui.input().has_keyboard) {
            ui.edit(name);
        } else {
            ui.stop_editing();
        }
    } else if (done) {
        ui.stop_editing();
    }
}

// ---- Options ----

OptionsResult draw_options(
    Front& front,
    const Area& area,
    std::string_view name,
    const openrac_front_option* options,
    int count,
    int page,
    std::span<const char* const> commands,
    int step,
    int text
) {
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    OptionsResult out;
    std::vector<const openrac_front_option*> shown;

    for (int n = 0; n < count; ++n) {
        if (options[n].page == page) {
            shown.push_back(&options[n]);
        }
    }

    ListSpec spec;
    spec.name = name;
    spec.count = static_cast<int>(shown.size() + commands.size());
    spec.lines = false;
    spec.key = [&](int n) {
        const auto at = static_cast<std::size_t>(n);
        return at < shown.size() ? static_cast<std::uint64_t>(shown[at]->id) + 1
                                 : 0x10000u + static_cast<std::uint64_t>(at - shown.size());
    };
    spec.heading = [&shown](int n) {
        const auto at = static_cast<std::size_t>(n);
        return at < shown.size() && shown[at]->kind == OPENRAC_FRONT_OPTION_HEADING;
    };
    spec.empty = say("Nothing to set here now");
    // The options shown change with the mode, under the arrow that is being pressed.
    spec.steady = true;
    const auto send = [&front, step](const openrac_front_option& option, int value, float share) {
        openrac_front_command command{};
        command.kind = step;
        command.id = option.id;
        command.value = value;
        command.share = share;
        front.send(command);
    };

    const ListResult result = ui.list(area, spec, [&](const ListRow& row) {
        const auto at = static_cast<std::size_t>(row.index);
        Item item = row.item;

        // The commands stand under the options, in the middle, as the menu's do.
        if (at >= shown.size()) {
            const char* label = commands[at - shown.size()];
            paint.text(
                row.area,
                label,
                kHeadingText,
                item.focused ? theme::kBright : theme::kGold,
                Align::CENTRE
            );
            paint.rule(row.area);
            return;
        }

        const openrac_front_option& option = *shown[at];
        item.enabled = option.enabled != 0;

        switch (option.kind) {
            case OPENRAC_FRONT_OPTION_HEADING:
                paint.text(
                    row.area.inset(theme::kPad * 0.5f, 0.0f),
                    option.label,
                    kSmallText,
                    theme::kMuted
                );
                paint.rule(row.area);
                break;
            case OPENRAC_FRONT_OPTION_TOGGLE: {
                bool on = option.on != 0;

                if (ui.toggle(item, row.area, option.label, on)) {
                    send(option, on ? 1 : 0, 0.0f);
                }
                break;
            }
            case OPENRAC_FRONT_OPTION_SLIDER: {
                float share = option.share;

                if (ui.slider(item, row.area, option.label, share, option.step, option.value)) {
                    send(option, 0, share);
                }
                break;
            }
            case OPENRAC_FRONT_OPTION_TEXT:
            case OPENRAC_FRONT_OPTION_SECRET: {
                const bool secret = option.kind == OPENRAC_FRONT_OPTION_SECRET;
                const char* const value = option.value[0] != 0 ? option.value : say("None");
                const float wants = paint.width(value, kBodyText) + 1.0f;
                const Area line = ui.option_row(row.area, option.label, item, wants);
                const Colour tone = !item.enabled  ? theme::kDisabled
                                    : item.focused ? theme::kBright
                                                   : theme::kGold;
                paint.text(
                    line,
                    value,
                    kBodyText,
                    option.value[0] != 0 ? tone : theme::kMuted,
                    Align::RIGHT
                );

                if (item.chosen && item.enabled) {
                    openrac_front_command then{};
                    then.kind = text;
                    then.id = option.id;
                    front.ask(
                        option.label,
                        option.help,
                        then,
                        secret,
                        option.most,
                        secret ? "" : option.value
                    );
                }
                break;
            }
            default:
                if (const int moved = ui.option(item, row.area, option.label, option.value);
                    moved != 0) {
                    send(option, moved < 0 ? -1 : 1, 0.0f);
                }
                break;
        }
    });

    if (result.cursor >= 0 && static_cast<std::size_t>(result.cursor) < shown.size()) {
        out.selected = shown[static_cast<std::size_t>(result.cursor)];
    }
    if (result.chosen >= 0 && static_cast<std::size_t>(result.chosen) >= shown.size()) {
        out.command = result.chosen - static_cast<int>(shown.size());
    }

    return out;
}

// ---- Popups ----

Area begin_popup(
    Front& front, std::string_view name, float width, float height, std::string_view title
) {
    Ui& ui = front.ui();
    ui.begin_layer(name, true);
    const Area whole = front.paint().picture();
    const float w = std::min(width, whole.w - 60.0f);
    // The callers' heights are those of a popup of one heading; its two bands take a little more.
    // One without a heading did not count for it.
    const float bands = kPopupBands + (title.empty() ? kPopupHeading : 0.0f);
    const float high = std::min(height + bands, kPopupBottom - 8.0f);
    // In the middle, unless a tall one would cover the commands below the panel.
    const float top = std::min(224.0f - high * 0.5f, kPopupBottom - high);

    return draw_popup_frame(ui, {whole.middle_x() - w * 0.5f, top, w, high}, title);
}

Area begin_message(
    Front& front, std::string_view name, float width, float height, std::string_view title
) {
    const float edges = title.empty() ? kPopupEdges - kPopupHeading : kPopupEdges;
    Area area =
        begin_popup(front, name, width, height + edges + kMessageTop + kMessageBottom, title);

    area.cut_top(kMessageTop);
    area.cut_bottom(kMessageBottom);

    return area.inset(kMessageSide, 0.0f);
}

float message_width(float width) {
    return width - 2.0f * (kPopupInset + kMessageSide);
}

Area answer_area(const Area& row, int count, int n) {
    constexpr float kApart = 12.0f;
    const auto answers = static_cast<float>(count);
    const float wide = std::min(150.0f, (row.w - kApart * (answers - 1.0f)) / answers);
    const float all = wide * answers + kApart * (answers - 1.0f);

    return {
        row.middle_x() - all * 0.5f + (wide + kApart) * static_cast<float>(n), row.y, wide, row.h
    };
}

void draw_message_head(
    Front& front, const Area& area, Icon icon, std::string_view text, TextStyle style, Colour colour
) {
    constexpr float kMark = 22.0f;
    Painter& paint = front.paint();
    const float wide = std::min(paint.width(text, style) + 1.0f, area.w - kMark);
    Area line{area.middle_x() - (wide + kMark) * 0.5f, area.y, wide + kMark, area.h};

    paint.icon(icon, line.cut_left(16.0f), 16.0f, colour);
    line.cut_left(kMark - 16.0f);
    paint.text(line, text, style, colour);
}

void draw_wait(Front& front, const Area& area) {
    Painter& paint = front.paint();
    const Area track{area.x, area.y + 2.0f, area.w, 3.0f};
    const auto phase = static_cast<float>(std::fmod(front.ui().time() * 0.7, 1.0));
    const float x = track.x + (track.w + 80.0f) * phase - 80.0f;

    paint.fill(track, theme::kField);
    paint.clip(track);
    paint.fill_across({x, track.y, 80.0f, track.h}, theme::kGold.with_alpha(0.0f), theme::kGold);
    paint.unclip();
}

Area cut_tabs(Ui& ui, Area& body) {
    const Area inside = draw_box(ui, body.cut_top(31.0f));
    body.cut_top(theme::kGap);

    return inside;
}

void draw_count(Front& front, Area& tabs, std::string_view text) {
    tabs.cut_right(theme::kPad * 0.5f);
    const float wide = front.paint().width(text, kSmallText) + 1.0f;
    front.paint().text(tabs.cut_right(wide), text, kSmallText, theme::kMuted, Align::RIGHT);
    tabs.cut_right(theme::kPad);
}

void draw_pair(
    Front& front,
    Area& box,
    const std::string& first,
    const std::string& second,
    TextStyle style,
    Colour colour,
    float pitch
) {
    Painter& paint = front.paint();
    const std::string both = first + (second.empty() ? "" : ", ") + second;

    // As much narrower as a line still reads well, else on two lines.
    if (second.empty() || paint.width(both, style) * 0.85f <= box.w) {
        paint.text(box.cut_top(pitch), both, style, colour);
        return;
    }

    paint.text(box.cut_top(pitch), first, style, colour);
    const Area rest{box.x, box.y, box.w, std::min(3.0f * pitch, box.h)};
    box.cut_top(paint.wrapped(rest, second, style, colour, pitch));
}

std::string place_text(Front& front, std::string_view where, float width) {
    const bool fits = front.paint().width(where, kBodyText) * 0.7f <= width;

    return std::string(fits ? where : where.substr(0, where.find(", ")));
}

void draw_map_photo(Front& front, const Area& area, std::string_view map, std::string_view mode) {
    Painter& paint = front.paint();
    draw_framed_picture(front, area, front.state().map_picture);
    constexpr float kHigh = 23.0f;
    constexpr float kBetween = 10.0f;  // The least space between two names on one line.
    const float room = area.w - 16.0f;
    const bool together =
        paint.width(map, kNameText) + paint.width(mode, kBodyText) + kBetween <= room;
    Area band{area.x + 1.0f, area.bottom() - 1.0f - kHigh, area.w - 2.0f, kHigh};

    // Two long names take a line each.
    if (!together) {
        band.y -= kHigh - 6.0f;
        band.h += kHigh - 6.0f;
    }

    paint.fill_down(band, theme::kScrim.with_alpha(0.0f), theme::kScrim.with_alpha(0.85f));
    Area words = band.inset(7.0f, 0.0f);

    if (!together) {
        paint.text(words.cut_top(kHigh - 3.0f), map, kNameText, theme::kBright);
        paint.text(words, mode, kBodyText, theme::kGold);
        return;
    }

    paint.text(words, map, kNameText, theme::kBright);
    paint.text(words, mode, kBodyText, theme::kGold, Align::RIGHT);
}

void draw_framed_picture(Front& front, const Area& area, int picture) {
    Painter& paint = front.paint();
    paint.picture({picture, 0.0f, 0.0f, 1.0f, 1.0f}, area, {255, 255, 255, 1.0f});
    paint.outline(area, theme::kLine);
}

}  // namespace openrac::mpui::front
