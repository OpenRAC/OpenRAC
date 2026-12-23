// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests what the multiplayer menus share (openrac/mp_ui.h, game/common/lib/mp_ui.cpp): a server's
// texts and limit, who owns the touch and the clipboard, and the pages of a match's live scores.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "mpui/scoreboard.h"
#include "openrac/mp_ui.h"
#include "tests/check.h"

namespace {

// Returns whether `ui` took `json`.
bool describe(openrac_mp_ui* ui, std::string_view json) {
    return openrac_mp_ui_describe(ui, json.data(), json.size()) != 0;
}

// A server's texts and limit count, and a refused description leaves the last ones.
void test_a_description() {
    openrac_mp_ui* ui = openrac_mp_ui_create();
    CHECK(std::string(openrac_mp_ui_text(ui, 0)).empty() && openrac_mp_ui_text(ui, 1) == nullptr);
    CHECK(openrac_mp_ui_max_players(ui, 8) == 8);
    CHECK(describe(ui, R"({"schema":3,"limits":{"max_players":12},
        "text":{"motd":"Hello","announcements":["One","Two"]}})"));
    CHECK(!describe(ui, "{") && !describe(ui, R"({"schema":3,"script":"x"})"));
    CHECK(std::string(openrac_mp_ui_text(ui, 0)) == "Hello");
    CHECK(std::string(openrac_mp_ui_text(ui, 2)) == "Two");
    CHECK(openrac_mp_ui_text(ui, 3) == nullptr && openrac_mp_ui_text(ui, -1) == nullptr);
    CHECK(openrac_mp_ui_max_players(ui, 8) == 12);
    CHECK(describe(ui, R"({"schema":1})") && openrac_mp_ui_max_players(ui, 8) == 8);
    openrac_mp_ui_destroy(ui);
}

void test_live_pages() {
    mpui_score_clock clock{};
    CHECK(mpui_score_turn(&clock, 3990, 3, 0) == 0);
    CHECK(mpui_score_turn(&clock, 3999, 3, -1) == 2);
    CHECK(mpui_score_turn(&clock, 4000, 3, 0) == 2);
    CHECK(mpui_score_turn(&clock, 7999, 3, 0) == 0);
    CHECK(mpui_score_turn(&clock, 8000, 3, 1) == 1);
    CHECK(mpui_score_turn(&clock, 8000, 3, 0) == 1);
    CHECK(mpui_score_turn(&clock, 8001, 1, 1) == 0);
    CHECK(mpui_score_turn(&clock, 8002, 0, 1) == 0);
    CHECK(mpui_score_turn(&clock, 12, 2, 0) == 0);

    for (int count : {2, 8, 9, 12, 24}) {
        for (int teams : {0, 1, 2, 8}) {
            bool seen[24] = {};
            for (int page = 0; page < (count + 7) / 8; ++page) {
                mpui_score rows[24];
                for (int i = 0; i < count; ++i) {
                    rows[i] = {23 - i, teams ? i % teams : 23 - i, 2 * i - 1, i};
                }
                const auto p = mpui_live_page(rows, count, teams, static_cast<unsigned>(page));
                CHECK(p.player_count <= 8 && p.group_count <= 8);
                for (int g = 0; g < p.group_count; ++g) {
                    CHECK(p.length[g] > 0);
                    if (teams == 1) {
                        CHECK(p.groups[g].score == count * (count - 2));
                    }
                    for (int j = 0; j < p.length[g]; ++j) {
                        const auto& r = p.players[p.first[g] + j];
                        CHECK(r.team == p.groups[g].team);
                        CHECK(!seen[r.slot]);
                        seen[r.slot] = true;
                    }
                }
            }
            for (int i = 0; i < count; ++i) {
                CHECK(seen[23 - i]);
            }
        }
    }
    mpui_score rows[] = {{0, 0, 12, 0}, {1, 1, -1, 1}, {2, 1, -1, 0}, {3, 1, -1, 0}};
    mpui_rank(rows, 4, 1, 0);
    CHECK(rows[0].slot == 2 && rows[1].slot == 3 && rows[3].slot == 0);
    mpui_rank(rows, 4, -1, 0);
    CHECK(rows[0].slot == 0);
}

// A shared menu polls the frontend even when a mod has no assigned keyboard.
// Changing seats must take effect without waiting for another presentation.
void test_input_source() {
    static int reads = 0;
    openrac_mp_ui_set_input_source([]() -> const openrac_input* {
        ++reads;
        return nullptr;
    });
    CHECK(openrac_mp_ui_input() == nullptr && reads == 1);
    CHECK(openrac_mp_ui_input() == nullptr && reads == 2);
    openrac_mp_ui_set_input_source(nullptr);
    CHECK(openrac_mp_ui_input() == nullptr && reads == 2);
}

// A swipe can begin and end between polls. Another owner or a lost focus ends
// both kinds of capture, including edits waiting on the previous owner.
void test_touch_and_ownership() {
    auto* ui = openrac_mp_ui_create();
    openrac_mp_ui_contact c{};
    openrac_mp_ui_bind(ui, 39, 12, 0);
    CHECK(!openrac_mp_ui_touch(40, 7, OPENRAC_MP_UI_DOWN_TOUCH, 0.5f, 0.5f));
    CHECK(!openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_DOWN_TOUCH, -0.1f, 0.5f));
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_DOWN_TOUCH, 0.5f, 0.5f));
    CHECK(!openrac_mp_ui_touch(39, 9, OPENRAC_MP_UI_UP_TOUCH, 0.5f, 0.5f));
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_UP_TOUCH, 0.5f, 0.5f));
    CHECK(openrac_mp_ui_contact_read(ui, 12, &c) && c.pressed && c.tap && !c.held);
    CHECK(!openrac_mp_ui_contact_read(ui, 12, &c));
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_DOWN_TOUCH, 0.5f, 0.5f));
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_MOVE_TOUCH, 0.5f, 0.28f));
    CHECK(openrac_mp_ui_contact_read(ui, 12, &c) && c.held && c.rows == 4);
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_UP_TOUCH, 0.5f, 0.28f));
    CHECK(openrac_mp_ui_contact_read(ui, 12, &c) && !c.tap && !c.rows);
    CHECK(openrac_mp_ui_touch(39, 1, OPENRAC_MP_UI_DOWN_TOUCH, 0.5f, 0.5f));
    openrac_mp_ui_bind(ui, 39, 19, 1);
    CHECK(!openrac_mp_ui_touch(39, 1, OPENRAC_MP_UI_UP_TOUCH, 0.5f, 0.5f));
    char text[32]{};
    openrac_mp_ui_paste(39, "draft");
    CHECK(!openrac_mp_ui_take_paste(ui, 12, text, sizeof text));
    CHECK(openrac_mp_ui_take_paste(ui, 19, text, sizeof text) == 5);
    CHECK(std::string(text) == "draft");
    openrac_mp_ui_paste(40, "other overlay");
    CHECK(!openrac_mp_ui_take_paste(ui, 19, text, sizeof text));
    openrac_mp_ui_paste(39, "private");
    openrac_mp_ui_blur();
    CHECK(!openrac_mp_ui_editing(39));
    CHECK(!openrac_mp_ui_take_paste(ui, 19, text, sizeof text));
    openrac_mp_ui_bind(ui, 39, 12, 0);
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_DOWN_TOUCH, 0.4f, 0.5f));
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_UP_TOUCH, 0.8f, 0.5f));
    CHECK(openrac_mp_ui_contact_read(ui, 12, &c) && c.back && !c.tap);
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_DOWN_TOUCH, 0.4f, 0.5f));
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_CANCEL_TOUCH, 0.4f, 0.5f));
    CHECK(openrac_mp_ui_contact_read(ui, 12, &c) && !c.held && !c.tap && !c.back);
    openrac_mp_ui_destroy(ui);
}

}  // namespace

// Runs each case in turn.
int main() {
    test_a_description();
    test_input_source();
    test_touch_and_ownership();
    test_live_pages();
    return openrac::test::result();
}
