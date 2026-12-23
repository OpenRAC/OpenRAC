// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the C contract of the native multiplayer screens (openrac/mp_ui.h, game/common/lib/mp_ui.cpp)
// as a game's binding uses it: a description, a screen over the game's, a modal screen opened with
// open:, a notice, and which events the game still sees. The skin is a recording one with fixed
// measures; the expected values follow from the descriptions written here.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "mpui/badge_sheet.h"
#include "mpui/scoreboard.h"
#include "openrac/game_host.h"
#include "openrac/mp_badges.h"
#include "openrac/mp_tab.h"
#include "openrac/mp_ui.h"
#include "tests/check.h"

struct openrac_online_session openrac_online{};
static int drawn[MPUI_BADGES];

int openrac_ui_draw_glyph(const openrac_ui_glyph* glyph) {
    const int mark = static_cast<int>(glyph->cell[0]) / MPUI_CELL
                     + MPUI_ACROSS * (static_cast<int>(glyph->cell[1]) / MPUI_CELL);
    CHECK(mark >= 0 && mark < MPUI_BADGES && glyph->rect[0] >= 0 && glyph->rect[2] <= 512);
    ++drawn[mark];
    return 1;
}

namespace {

// A description with a list whose button opens a rules screen, and the rules screen.
constexpr const char* kDescription = R"({"schema": 1, "screens": [
  {"id": "game_list", "items": [{"kind": "button", "label": "RULES", "action": "open:rules"},
                                {"kind": "table", "key": "games", "action": "game:join"}],
   "columns": [{"field": "name", "width": 100}]},
  {"id": "rules", "title": "RULES", "items": [{"kind": "text", "label": "Play fair"},
                                              {"kind": "button", "label": "OK", "action": "back"}]}]})";

// What the skin was asked to do, for the checks.
struct Record {
    std::vector<std::string> texts;  // Every text drawn.
    std::vector<int> layers;         // Every layer begun, 0 or 1.
    int panels = 0;                  // Panels drawn.
};

// The skin's width: 8 a byte.
float text_width(void* /*user*/, const char* /*text*/, std::size_t length, int /*style*/) {
    return 8.0f * static_cast<float>(length);
}

// The skin's text: recorded.
// NOLINTNEXTLINE(readability-function-size): six parameters, the text callback of mp_ui.h
void text(
    void* user, float /*x*/, float /*y*/, const char* text, std::size_t length, int /*style*/
) {
    static_cast<Record*>(user)->texts.emplace_back(text, length);
}

// The skin's highlight bar: nothing to record.
void highlight(void* /*user*/, float /*x*/, float /*y*/, float /*w*/, float /*h*/) {}

// The panel's field colour, told apart from its edge's.
constexpr std::uint32_t kFillColour = 0x7C000000u;

// The skin's rectangles: the panel's fields counted.
// NOLINTNEXTLINE(readability-function-size): six parameters, the rect callback of mp_ui.h
void rect(void* user, float /*x*/, float /*y*/, float /*w*/, float /*h*/, std::uint32_t rgba) {
    // Only the field is drawn in the fill colour.
    if (rgba == kFillColour) {
        ++static_cast<Record*>(user)->panels;
    }
}

// The skin's images: none used.
void sprite(void* /*user*/, float /*x*/, float /*y*/, float /*w*/, float /*h*/, int /*sprite*/) {}

// The skin's sounds: nothing to record.
void sound(void* /*user*/, int /*sound*/) {}

// The skin's layers: recorded.
void layer(void* user, int modal) {
    static_cast<Record*>(user)->layers.push_back(modal);
}

// Returns a skin recording into `record`.
openrac_mp_ui_skin skin_of(Record& record) {
    return openrac_mp_ui_skin{
        &record,
        16.0f,
        kFillColour,
        0x8066CCFFu,
        text_width,
        text,
        rect,
        sprite,
        highlight,
        sound,
        layer
    };
}

// Returns a context with the description above and the game list open over the game's screen.
openrac_mp_ui* open_list() {
    openrac_mp_ui* ui = openrac_mp_ui_create();

    CHECK(openrac_mp_ui_describe(ui, kDescription, std::string(kDescription).size()) == 1);
    CHECK(
        openrac_mp_ui_open(ui, "game_list", 0.0f, 0.0f, 400.0f, 300.0f, OPENRAC_MP_UI_OVERLAY) == 1
    );
    openrac_mp_ui_set_modal_area(ui, 50.0f, 50.0f, 300.0f, 200.0f);

    return ui;
}

// An open: action opens its screen modally; the modal one takes every event, and Back closes it.
void test_open_shows_a_modal_screen_until_back() {
    Record record;
    const openrac_mp_ui_skin skin = skin_of(record);
    openrac_mp_ui* ui = open_list();
    openrac_mp_ui_outcome out;

    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_CROSS, &out);
    CHECK(out.consumed == 1 && out.action == OPENRAC_MP_UI_ACTION_NONE);
    CHECK(openrac_mp_ui_modal(ui) == 1);
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_SQUARE, &out);
    CHECK(out.consumed == 1);
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_TRIANGLE, &out);
    CHECK(out.consumed == 1 && openrac_mp_ui_modal(ui) == 0);
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_SQUARE, &out);
    CHECK(out.consumed == 0);
    openrac_mp_ui_destroy(ui);
}

// A binding that shows extra screens itself gets the open action and reads the screen's items.
void test_a_binding_can_show_open_screens_itself() {
    Record record;
    const openrac_mp_ui_skin skin = skin_of(record);
    openrac_mp_ui* ui = open_list();
    openrac_mp_ui_outcome out;
    openrac_mp_ui_item item;

    openrac_mp_ui_own_screens(ui, 1);
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_CROSS, &out);
    CHECK(out.consumed == 1 && out.action == OPENRAC_MP_UI_ACTION_OPEN);
    CHECK(std::string(out.target) == "rules" && openrac_mp_ui_modal(ui) == 0);
    CHECK(std::string(openrac_mp_ui_screen_title(ui, "rules")) == "RULES");
    CHECK(openrac_mp_ui_screen_title(ui, "missing") == nullptr);
    CHECK(openrac_mp_ui_screen_item(ui, "rules", 0, &item) == 1);
    CHECK(item.kind == OPENRAC_MP_UI_ITEM_TEXT && std::string(item.label) == "Play fair");
    CHECK(openrac_mp_ui_screen_item(ui, "rules", 1, &item) == 1);
    CHECK(item.kind == OPENRAC_MP_UI_ITEM_BUTTON && item.action == OPENRAC_MP_UI_ACTION_BACK);
    CHECK(openrac_mp_ui_screen_item(ui, "rules", 2, &item) == 0);
    CHECK(openrac_mp_ui_screen_choice(ui, "rules", 1, 0) == nullptr);
    openrac_mp_ui_destroy(ui);
}

// A notice is drawn as a second layer with its own panel, over the screen under it.
void test_a_notice_is_a_modal_layer() {
    Record record;
    const openrac_mp_ui_skin skin = skin_of(record);
    openrac_mp_ui* ui = open_list();

    openrac_mp_ui_notice(ui, "Vote counted");
    openrac_mp_ui_draw(ui, &skin);
    CHECK(record.layers.size() == 2 && record.layers[0] == 0 && record.layers[1] == 1);
    CHECK(record.panels == 1);
    CHECK(!record.texts.empty() && record.texts.back() == "\x10 OK");
    openrac_mp_ui_outcome out;

    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_CROSS, &out);
    CHECK(openrac_mp_ui_modal(ui) == 0);
    openrac_mp_ui_destroy(ui);
}

// A refused description keeps the one before.
void test_a_refused_description_keeps_the_last() {
    openrac_mp_ui* ui = open_list();
    const std::string bad = R"({"schema": 1, "screens": [{"id": "x", "onload": 1}]})";

    CHECK(openrac_mp_ui_describe(ui, bad.c_str(), bad.size()) == 0);
    CHECK(openrac_mp_ui_open(ui, "rules", 0.0f, 0.0f, 10.0f, 10.0f, OPENRAC_MP_UI_MODAL) == 1);
    openrac_mp_ui_destroy(ui);
}

// A description over the one in force keeps the screens it leaves out, and takes the ones it names.
void test_a_description_over_keeps_the_screens_it_leaves_out() {
    Record record;
    const openrac_mp_ui_skin skin = skin_of(record);
    openrac_mp_ui* ui = open_list();
    const std::string over = R"({"schema": 1, "screens": [
      {"id": "game_list", "title": "SERVER GAMES", "columns":[{"field":"name","width":100}],
       "items": [{"kind": "table", "key": "games", "action": "game:join"}]}]})";
    CHECK(openrac_mp_ui_describe_over(ui, over.c_str(), over.size()) == 1);
    CHECK(openrac_mp_ui_open(ui, "rules", 0.0f, 0.0f, 10.0f, 10.0f, OPENRAC_MP_UI_MODAL) == 1);
    CHECK(
        openrac_mp_ui_open(ui, "game_list", 0.0f, 0.0f, 400.0f, 300.0f, OPENRAC_MP_UI_OVERLAY) == 1
    );
    openrac_mp_ui_draw(ui, &skin);
    CHECK(!record.texts.empty() && record.texts.front() == "SERVER GAMES");
    CHECK(openrac_mp_ui_open(ui, "game_list", 0, 0, 400, 10, OPENRAC_MP_UI_OVERLAY));
    CHECK(!openrac_mp_ui_fits(ui, &skin));
    CHECK(openrac_mp_ui_open(ui, "game_list", 0, 0, 400, 300, OPENRAC_MP_UI_BASE_OVERLAY));
    CHECK(openrac_mp_ui_fits(ui, &skin));
    record.texts.clear();
    openrac_mp_ui_draw(ui, &skin);
    CHECK(!record.texts.empty() && record.texts.front() == "RULES");
    openrac_mp_ui_destroy(ui);
}

// Replacing a server never inherits the previous server's screens. A failed replacement
// leaves even a child dialog in place. Changing the game screen closes it.
void test_description_and_dialog_lifetime() {
    openrac_mp_ui* ui = open_list();
    const std::string first = R"({"schema":1,"limits":{"max_players":12},
        "screens":[{"id":"custom","items":[{"kind":"button","label":"OK","action":"back"}]}]})";
    CHECK(openrac_mp_ui_describe_over(ui, first.data(), first.size()));
    CHECK(openrac_mp_ui_overrides(ui, "custom"));
    CHECK(!openrac_mp_ui_overrides(ui, "game_list"));
    CHECK(openrac_mp_ui_open_modal(ui, "custom"));
    CHECK(!openrac_mp_ui_describe_over(ui, "{", 1));
    CHECK(openrac_mp_ui_modal(ui));
    CHECK(openrac_mp_ui_max_players(ui, 8) == 12);
    openrac_mp_ui_close(ui);
    CHECK(!openrac_mp_ui_modal(ui));
    CHECK(openrac_mp_ui_open_modal(ui, "custom"));
    const std::string next = R"({"schema":2,"navigation":{
        "lobby":[{"kind":"edit","key":"chat"}]}})";
    const std::string bad = R"({"schema":2,"navigation":{
        "lobby":[{"kind":"edit","key":"chat","action":"server:kick"}]}})";
    CHECK(openrac_mp_ui_describe_over(ui, next.data(), next.size()));
    CHECK(!openrac_mp_ui_modal(ui));
    CHECK(!openrac_mp_ui_describe_over(ui, bad.data(), bad.size()));
    CHECK(std::string(openrac_mp_ui_navigation(ui, "lobby", 0)) == "chat");
    CHECK(!openrac_mp_ui_navigation(ui, "lobby", -1));
    CHECK(!openrac_mp_ui_navigation(ui, "lobby", 1));
    CHECK(!openrac_mp_ui_navigation(ui, "missing", 0));
    CHECK(!openrac_mp_ui_open_modal(ui, "custom"));
    CHECK(openrac_mp_ui_open_modal(ui, "rules"));
    CHECK(openrac_mp_ui_max_players(ui, 8) == 8);
    CHECK(!openrac_mp_ui_open(ui, "missing", 0, 0, 100, 100, OPENRAC_MP_UI_OVERLAY));
    CHECK(!openrac_mp_ui_modal(ui));
    openrac_mp_ui_destroy(ui);
}

// Verify public, private and missing cards against the same seat and row.
void test_player_marks() {
    for (int team = 0; team < 8; ++team) {
        CHECK(!!mpui_team_pixel(team, 16, 16) == (team < 4));
        CHECK(mpui_team_ink(team));
        for (int other = 0; other < team; ++other) {
            bool different = false;
            for (int y = 0; y < 32; ++y) {
                for (int x = 0; x < 32; ++x) {
                    different |= mpui_team_pixel(team, x, y) != mpui_team_pixel(other, x, y);
                }
            }
            CHECK(different);
        }
    }
    CHECK(mpui_signal(-1) == 0 && mpui_signal(59) == 4 && mpui_signal(60) == 3);
    CHECK(mpui_signal(110) == 2 && mpui_signal(180) == 1);
    CHECK(mpui_marks(2, 4, 4, "Deck").label == std::string("Deck"));
    CHECK(!*mpui_marks(1, 4, 4, "Deck").label);
    CHECK(mpui_marks(2, 0, 8, "Deck").input == MPUI_NONE);

    Record record;
    const auto skin = skin_of(record);
    auto* ui = openrac_mp_ui_create();
    const std::string spec = R"({"schema":1,"screens":[{"id":"staging",
      "columns":[{"field":"name","width":100}],
      "items":[{"kind":"table","key":"players","action":"game:select"}]}]})";
    CHECK(openrac_mp_ui_describe(ui, spec.data(), spec.size()));
    CHECK(openrac_mp_ui_open(ui, "staging", 50, 40, 400, 128, OPENRAC_MP_UI_OVERLAY));
    openrac_online.active = openrac_online.count = 1;
    openrac_online.session = openrac_online.seats[4].session = openrac_online.members[0].session =
        7;
    auto& card = openrac_online.members[0].card;
    card.platform = 3;
    card.input = 5;
    for (int visibility : {2, 1, 0}) {
        card.visibility = visibility;
        openrac_mp_ui_table_begin(ui, "players");
        openrac_mp_ui_table_row(ui, 19, 1);
        openrac_mp_ui_table_cell(ui, "team", "8");
        openrac_mp_ui_table_cell(ui, "name", "");
        openrac_mp_ui_table_end(ui);
        openrac_mp_ui_draw(ui, &skin);
    }
    CHECK(drawn[MPUI_PHONE] == 1 && drawn[MPUI_TOUCH] == 1);
    CHECK(drawn[MPUI_HIDDEN] == 1 && drawn[MPUI_OTHER] == 1);
    CHECK(drawn[MPUI_TEAM + 7] == 3 && drawn[MPUI_SELF] == 3);
    // The game has already assigned the seat to a new player. Never show the old card.
    openrac_mp_tab services{};
    services.staging_player = [](int row) {
        CHECK(row == 0);
        return 8;
    };
    openrac_online.tab = &services;
    card.visibility = 2;
    openrac_mp_ui_table_begin(ui, "players");
    openrac_mp_ui_table_row(ui, 20, 1);
    openrac_mp_ui_table_cell(ui, "name", "");
    openrac_mp_ui_table_end(ui);
    openrac_mp_ui_draw(ui, &skin);
    CHECK(drawn[MPUI_PHONE] == 1 && drawn[MPUI_TOUCH] == 1);
    // The server's results show the players of the match, as long as they are still here.
    const std::string scores = R"({"schema":1,"screens":[{"id":"scoreboard",
      "columns":[{"field":"name","width":32},{"field":"score","width":15},
      {"field":"deaths","width":16},{"field":"objective","width":16},{"field":"detail","width":21}],
      "items":[{"kind":"table","key":"scores"}]}]})";
    CHECK(openrac_mp_ui_describe(ui, scores.data(), scores.size()));
    CHECK(openrac_mp_ui_open(ui, "scoreboard", 50, 40, 400, 128, OPENRAC_MP_UI_OVERLAY));
    openrac_online.results[4].session = 7;
    openrac_online.results[4].account = 43;
    card.visibility = 2;
    for (int account : {43, 44}) {
        openrac_online.members[0].account = account;
        openrac_mp_ui_table_begin(ui, "scores");
        openrac_mp_ui_table_row(ui, 4, 1);
        openrac_mp_ui_table_cell(ui, "team", "1");
        openrac_mp_ui_table_cell(ui, "name", "Clank");
        openrac_mp_ui_table_end(ui);
        openrac_mp_ui_draw(ui, &skin);
        CHECK(drawn[MPUI_PHONE] == 2 && drawn[MPUI_TOUCH] == 2);
    }
    openrac_mp_ui_destroy(ui);
    openrac_online = {};
}

// The staging game widgets are dressed before the native text pass. Their first and last
// lines must already include the selected joiner, including at exactly seven occupants.
void test_staging_window() {
    Record record;
    const openrac_mp_ui_skin skin = skin_of(record);
    openrac_mp_ui* ui = openrac_mp_ui_create();
    const std::string spec = R"({"schema":1,"screens":[{"id":"staging",
      "columns":[{"field":"name","width":100}],
      "items":[{"kind":"table","key":"players","action":"game:select"},
               {"kind":"text","key":"status","label":"READY"}]}]})";
    CHECK(openrac_mp_ui_describe(ui, spec.data(), spec.size()));
    CHECK(openrac_mp_ui_open(ui, "staging", 0, 0, 400, 8 * 16, OPENRAC_MP_UI_OVERLAY));
    openrac_mp_ui_set_wrap(ui, 0);
    openrac_mp_ui_outcome out;

    for (int count : {6, 7, 8, 9, 12, 24}) {
        for (int removed : {-1, 2}) {
            openrac_mp_ui_table_begin(ui, "players");
            for (int i = 0; i < count; ++i) {
                if (i != removed) {
                    openrac_mp_ui_table_row(ui, static_cast<uint32_t>(100 + i), 1);
                    openrac_mp_ui_table_cell(ui, "name", "Player");
                }
            }
            openrac_mp_ui_table_end(ui);
            if (removed == -1) {
                CHECK(openrac_mp_ui_select_row(ui, static_cast<uint32_t>(99 + count)));
            }
            const int last = count - (removed == -1 ? 1 : 2);
            const int shown = openrac_mp_ui_prepare(ui, &skin);
            CHECK(openrac_mp_ui_cursor(ui) == last);
            CHECK(openrac_mp_ui_first_row(ui) + shown > last);
            CHECK(shown == (last < 7 ? 7 : 6));
            openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_DOWN, &out);
            CHECK(!out.consumed);
            openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_CROSS, &out);
            CHECK(out.row_key == static_cast<uint32_t>(99 + count));
        }
    }

    openrac_mp_ui_enter(ui, 1);
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_UP, &out);
    CHECK(!out.consumed);
    openrac_mp_ui_table_begin(ui, "players");
    openrac_mp_ui_table_end(ui);
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_CROSS, &out);
    CHECK(out.action == OPENRAC_MP_UI_ACTION_NONE);
    openrac_mp_ui_destroy(ui);
}

// Local choices can use all 22 disc labels without changing the server schema.
void test_local_dialog() {
    Record record;
    const openrac_mp_ui_skin skin = skin_of(record);
    openrac_mp_ui* ui = openrac_mp_ui_create();
    const char* choices[22];
    for (auto& choice : choices) {
        choice = "Skin";
    }
    openrac_mp_ui_control items[] =
        {{"Skin", "skin", choices, 22, 20}, {"Back", nullptr, nullptr, 0, 0}};
    CHECK(openrac_mp_ui_dialog(ui, "PLAYER", items, 2));
    openrac_mp_ui_outcome out;
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_RIGHT, &out);
    CHECK(out.value == 21 && std::string(out.target) == "skin");
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_RIGHT, &out);
    CHECK(out.value == 0);
    items[0].value = 22;
    CHECK(!openrac_mp_ui_dialog(ui, "PLAYER", items, 2));
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_DOWN, &out);
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_CROSS, &out);
    CHECK(!openrac_mp_ui_modal(ui));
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

// A swipe can begin and end between polls. A modal or a lost focus ends
// both kinds of capture, including edits waiting on the previous owner.
void test_touch_and_ownership() {
    auto* ui = open_list();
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
    Record record;
    const auto skin = skin_of(record);
    const auto set_row = [&](unsigned key) {
        openrac_mp_ui_table_begin(ui, "games");
        openrac_mp_ui_table_row(ui, key, 1);
        openrac_mp_ui_table_end(ui);
    };
    set_row(10);
    for (const unsigned key : {10u, 11u}) {
        CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_DOWN_TOUCH, 0.1f, 0.1f));
        CHECK(openrac_mp_ui_contact_read(ui, 12, &c) && c.pressed && c.held);
        CHECK(openrac_mp_ui_point(ui, &skin, 12, 1.5f * skin.line_height) == OPENRAC_MP_UI_CROSS);
        set_row(key);
        CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_UP_TOUCH, 0.1f, 0.1f));
        CHECK(openrac_mp_ui_contact_read(ui, 12, &c) && c.tap == (key == 10));
    }
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_DOWN_TOUCH, 0.4f, 0.5f));
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_UP_TOUCH, 0.8f, 0.5f));
    CHECK(openrac_mp_ui_contact_read(ui, 12, &c) && c.back && !c.tap);
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_DOWN_TOUCH, 0.4f, 0.5f));
    CHECK(openrac_mp_ui_touch(39, 7, OPENRAC_MP_UI_CANCEL_TOUCH, 0.4f, 0.5f));
    CHECK(openrac_mp_ui_contact_read(ui, 12, &c) && !c.held && !c.tap && !c.back);
    openrac_mp_ui_destroy(ui);
}

void test_pointer() {
    Record record;
    const auto skin = skin_of(record);
    auto* ui = open_list();
    openrac_mp_ui_table_begin(ui, "games");
    for (uint32_t i = 0; i < 30; i++) {
        openrac_mp_ui_table_row(ui, i + 100, 1);
    }
    openrac_mp_ui_table_end(ui);
    const float line = skin.line_height;
    CHECK(openrac_mp_ui_point(ui, &skin, -1, 10) == OPENRAC_MP_UI_NONE);
    CHECK(openrac_mp_ui_point(ui, &skin, 12, 2.5f * line) == OPENRAC_MP_UI_CROSS);
    openrac_mp_ui_outcome out;
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_CROSS, &out);
    CHECK(out.row_key == 101);
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_R1, &out);
    CHECK(openrac_mp_ui_point(ui, &skin, 12, 1.5f * line) == OPENRAC_MP_UI_CROSS);
    openrac_mp_ui_event(ui, &skin, OPENRAC_MP_UI_CROSS, &out);
    CHECK(out.row_key > 100);
    // The table has sixteen rows per page. Grab the thumb at the end, drag
    // outside its track, then ensure a release or a modal cancels capture.
    CHECK(openrac_mp_ui_first_row(ui) == 14);
    CHECK(openrac_mp_ui_point(ui, &skin, 12, 16.5f * line) == OPENRAC_MP_UI_CROSS);
    CHECK(openrac_mp_ui_cursor(ui) == 29);
    CHECK(openrac_mp_ui_drag(ui, &skin, 398, 220, 1, 1));
    CHECK(openrac_mp_ui_drag(ui, &skin, 50, -30, 0, 1));
    CHECK(openrac_mp_ui_first_row(ui) == 0);
    CHECK(openrac_mp_ui_cursor(ui) == 15);
    CHECK(!openrac_mp_ui_drag(ui, &skin, 50, 100, 0, 0));
    CHECK(!openrac_mp_ui_drag(ui, &skin, 50, 300, 0, 1));
    CHECK(openrac_mp_ui_drag(ui, &skin, 398, 60, 1, 1));
    openrac_mp_ui_set_modal_area(ui, 100, 100, 150, 150);
    openrac_mp_ui_notice(ui, "TEST");
    CHECK(!openrac_mp_ui_drag(ui, &skin, 398, 270, 0, 1));
    CHECK(openrac_mp_ui_first_row(ui) == 0);
    CHECK(openrac_mp_ui_point(ui, &skin, 12, 2.5f * line) == OPENRAC_MP_UI_NONE);
    CHECK(openrac_mp_ui_modal(ui));
    openrac_mp_ui_destroy(ui);
}

}  // namespace

// Runs each case in turn.
int main() {
    test_input_source();
    test_touch_and_ownership();
    test_pointer();
    test_live_pages();
    test_local_dialog();
    test_player_marks();
    test_staging_window();
    test_description_and_dialog_lifetime();
    test_open_shows_a_modal_screen_until_back();
    test_a_binding_can_show_open_screens_itself();
    test_a_notice_is_a_modal_layer();
    test_a_refused_description_keeps_the_last();
    test_a_description_over_keeps_the_screens_it_leaves_out();
    return openrac::test::result();
}
