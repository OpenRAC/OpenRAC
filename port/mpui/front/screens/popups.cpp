// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The small popups every screen uses: the room's chat, the quick messages, a line of text, a yes or
// no.

#include <algorithm>
#include <string>

#include "mpui/front/common.h"

namespace openrac::mpui::front {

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
    const auto lines = front.paint().wrap(memory.prompt_help, kSmallText, 352.0f);
    const float high = static_cast<float>(lines.size()) * 16.0f;
    Area area = begin_popup(front, "prompt", 380.0f, 122.0f + high, capitals(memory.prompt_title));
    front.paint()
        .wrapped(area.cut_top(high + 6.0f), memory.prompt_help, kSmallText, theme::kMuted, 16.0f);
    bool done = ui.text_field(
        area.cut_top(25.0f),
        "prompt text",
        memory.prompt,
        "",
        memory.prompt_most,
        memory.prompt_secret
    );
    area.cut_top(9.0f);
    Area row = area.cut_top(26.0f);
    const float half = (row.w - 10.0f) * 0.5f;
    const bool filled = memory.prompt.find_first_not_of(' ') != std::string::npos;
    done = ui.button(row.cut_left(half), Icon::CHECK, say("OK"), filled) || done;
    row.cut_left(10.0f);
    bool closed = ui.button(row, Icon::CLOSE, say("Cancel"));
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
    const auto lines = front.paint().wrap(memory.prompt_help, kBodyText, 372.0f);
    const float high = std::min(static_cast<float>(lines.size()) * 18.0f, 216.0f);
    const float note = memory.prompt_note.empty() ? 0.0f : 20.0f;
    Area area =
        begin_popup(front, "confirm", 400.0f, 92.0f + high + note, capitals(memory.prompt_title));
    front.paint()
        .wrapped(area.cut_top(high + 10.0f), memory.prompt_help, kBodyText, theme::kGold, 18.0f);

    if (note > 0.0f) {
        front.paint().text(area.cut_top(note), memory.prompt_note, kSmallText, theme::kMuted);
    }

    Area row = area.cut_top(26.0f);
    const float half = (row.w - 10.0f) * 0.5f;
    bool closed = false;

    // A question starts on "No", so a press too many does no harm.
    if (asks) {
        const Area yes = row.cut_left(half);
        row.cut_left(10.0f);
        ui.focus_first(make_id(say("No")));

        if (ui.button(yes, Icon::CHECK, say("Yes"))) {
            front.send(memory.prompt_then);
            closed = true;
        }

        closed = ui.button(row, Icon::CLOSE, say("No")) || closed;
    } else {
        closed = ui.button(
            Area{row.middle_x() - half * 0.5f, row.y, half, row.h}, Icon::CHECK, say("OK")
        );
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

    Area area = begin_popup(front, "invitation", 400.0f, 122.0f, say("INVITATION"));
    Painter& paint = front.paint();
    Area who = area.cut_top(20.0f);
    paint.icon(Icon::FRIEND_ADD, who.cut_left(20.0f), 15.0f, theme::kFriend);
    who.cut_left(4.0f);
    paint.text(who, say("{0} invites you", invitation.from), kBodyText, theme::kBright);
    paint.text(area.cut_top(20.0f), invitation.text, kBodyText, theme::kGold);
    area.cut_top(8.0f);
    Area row = area.cut_top(26.0f);
    const float half = (row.w - 10.0f) * 0.5f;
    int answer = -1;

    if (ui.button(row.cut_left(half), Icon::CHECK, say("Join"))) {
        answer = 1;
    }

    row.cut_left(10.0f);

    if (ui.button(row, Icon::CLOSE, say("Decline"))) {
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
