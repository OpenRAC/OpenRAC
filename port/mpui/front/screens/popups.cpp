// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The small popups every screen uses: the room's chat, the quick messages, a line of text, a yes or
// no.

#include <algorithm>
#include <string>

#include "mpui/front/common.h"

namespace openrac::mpui::front {

void show_chat(Front& front) {
    front.show(Popup::CHAT);

    // A keyboard writes at once, as in a chat box that is always there.
    if (front.ui().input().has_keyboard) {
        front.ui().edit("popup entry");
    }
}

void draw_chat_popup(Front& front) {
    Ui& ui = front.ui();
    Memory& memory = front.memory();
    Area area = begin_popup(front, "chat", 470.0f, 300.0f, say("CHAT"));
    const Area entry = area.cut_bottom(24.0f);
    area.cut_bottom(5.0f);
    draw_chat_lines(front, area, "popup talk");
    draw_chat_entry(front, entry, "popup entry");
    ui.focus_first(make_id("popup entry"));
    const bool teams = front.state().match.team_play != 0;

    if (teams && ui.take(PRESS_SQUARE)) {
        memory.team_chat = !memory.team_chat;
        ui.sound(SOUND_MOVE);
    }

    ui.hints(
        {{PRESS_ACCEPT, say("TYPE")},
         {PRESS_SQUARE, memory.team_chat ? say("TO EVERYONE") : say("TO MY TEAM"), teams},
         {PRESS_BACK, say("CLOSE")}}
    );

    if (ui.take(PRESS_BACK) || ui.take(PRESS_CHAT)) {
        ui.sound(SOUND_BACK);
        front.close_popup();
    }

    ui.end_layer();
}

void draw_quick_popup(Front& front) {
    const openrac_front_state& state = front.state();
    Ui& ui = front.ui();
    Painter& paint = front.paint();
    int count = 0;

    while (count < 8 && state.quick[count] != nullptr) {
        ++count;
    }

    Area area = begin_popup(
        front,
        "quick",
        330.0f,
        58.0f + static_cast<float>(std::max(count, 2)) * theme::kRow,
        say("QUICK CHAT")
    );

    for (int n = 0; n < count; ++n) {
        const Area line = area.cut_top(theme::kRow);
        const Item it = ui.item(make_id("quick", static_cast<std::uint64_t>(n)), line);
        paint.text(
            line.inset(theme::kPad, 0.0f),
            state.quick[n],
            kBodyText,
            it.focused ? theme::kBright : theme::kGold
        );
        paint.rule(line);

        if (it.chosen) {
            front.send(OPENRAC_FRONT_DO_SAY_QUICK, n);
            front.close_popup();
        }
    }

    ui.hints({{PRESS_ACCEPT, say("SAY")}, {PRESS_BACK, say("CLOSE")}});

    if (ui.take(PRESS_BACK) || ui.take(PRESS_CIRCLE) || ui.take(PRESS_SQUARE)) {
        ui.sound(SOUND_BACK);
        front.close_popup();
    }

    ui.end_layer();
}

void draw_prompt_popup(Front& front) {
    Ui& ui = front.ui();
    Memory& memory = front.memory();
    const auto lines = front.paint().wrap(memory.prompt_help, kSmallText, message_width(380.0f));
    const float high = static_cast<float>(lines.size()) * 16.0f;
    Area area = begin_message(front, "prompt", 380.0f, 72.0f + high, capitals(memory.prompt_title));
    front.paint()
        .wrapped(area.cut_top(high + 7.0f), memory.prompt_help, kSmallText, theme::kMuted, 16.0f);
    bool done = ui.text_field(
        area.cut_top(25.0f),
        "prompt text",
        memory.prompt,
        "",
        memory.prompt_most,
        memory.prompt_secret
    );
    const Area row = area.cut_bottom(theme::kAnswer);
    const bool filled = memory.prompt.find_first_not_of(' ') != std::string::npos;
    done = ui.button(answer_area(row, 2, 0), say("OK"), filled) || done;
    bool closed = ui.button(answer_area(row, 2, 1), say("CANCEL"));
    ui.hints({{PRESS_ACCEPT, say("SELECT")}, {PRESS_BACK, say("CANCEL")}});

    if (ui.take(PRESS_BACK)) {
        ui.sound(SOUND_BACK);
        closed = true;
    }
    if (done && filled) {
        openrac_front_command then = memory.prompt_then;
        copy_text(then.text, sizeof then.text, memory.prompt);
        front.send(then);
        closed = true;
    }
    if (closed) {
        ui.stop_editing();
        memory.prompt.clear();
        front.close_popup();
    }

    ui.end_layer();
}

void draw_confirm_popup(Front& front) {
    Ui& ui = front.ui();
    Memory& memory = front.memory();
    const bool asks = memory.prompt_then.kind != OPENRAC_FRONT_DO_NOTHING;
    const auto lines = front.paint().wrap(memory.prompt_help, kBodyText, message_width(400.0f));
    const float high = std::min(static_cast<float>(lines.size()) * 18.0f, 216.0f);
    const float note = memory.prompt_note.empty() ? 0.0f : 20.0f;
    Area area =
        begin_message(front, "confirm", 400.0f, 40.0f + high + note, capitals(memory.prompt_title));
    front.paint().wrapped(
        area.cut_top(high + 1.0f), memory.prompt_help, kBodyText, theme::kGold, 18.0f, Align::CENTRE
    );

    if (note > 0.0f) {
        front.paint()
            .text(area.cut_top(note), memory.prompt_note, kSmallText, theme::kMuted, Align::CENTRE);
    }

    const Area row = area.cut_bottom(theme::kAnswer);
    bool closed = false;

    // A question starts on "NO", so a press too many does no harm.
    if (asks) {
        ui.focus_first(make_id(say("NO")));

        if (ui.button(answer_area(row, 2, 0), say("YES"))) {
            front.send(memory.prompt_then);
            closed = true;
        }

        closed = ui.button(answer_area(row, 2, 1), say("NO")) || closed;
    } else {
        closed = ui.button(answer_area(row, 1, 0), say("OK"));
    }

    ui.hints({{PRESS_ACCEPT, say("SELECT")}, {PRESS_BACK, asks ? say("CANCEL") : say("CLOSE")}});

    if (ui.take(PRESS_BACK)) {
        ui.sound(SOUND_BACK);
        closed = true;
    }
    if (closed) {
        front.close_popup();
    }

    ui.end_layer();
}

void draw_invitation_popup(Front& front) {
    const openrac_front_invitation& invitation = front.state().invitation;
    Ui& ui = front.ui();

    // Taken back, or answered on another machine, while the box was open.
    if (!front.invited()) {
        front.close_popup();
        return;
    }

    Area area = begin_message(front, "invitation", 400.0f, 80.0f, say("INVITATION"));
    Painter& paint = front.paint();
    draw_message_head(
        front,
        area.cut_top(20.0f),
        Icon::FRIEND_ADD,
        say("{0} invites you", invitation.from),
        kBodyText,
        theme::kFriend
    );
    paint.text(area.cut_top(20.0f), invitation.text, kBodyText, theme::kGold, Align::CENTRE);
    const Area row = area.cut_bottom(theme::kAnswer);
    int answer = -1;

    if (ui.button(answer_area(row, 2, 0), say("JOIN"))) {
        answer = 1;
    }

    if (ui.button(answer_area(row, 2, 1), say("DECLINE"))) {
        answer = 0;
    }

    ui.hints({{PRESS_ACCEPT, say("SELECT")}, {PRESS_BACK, say("LATER")}});

    // Back leaves the invitation open.
    if (ui.take(PRESS_BACK)) {
        ui.sound(SOUND_BACK);
        front.close_popup();
    } else if (answer >= 0) {
        front.answer_invitation(answer == 1);
        front.close_popup();
    }

    ui.end_layer();
}

}  // namespace openrac::mpui::front
