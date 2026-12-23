// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests a multiplayer screen's layout, navigation and drawing (mpui/screen_view.h) with a skin of
// fixed measures: every character 8 wide, every line 16 high. The expected rows and positions are
// worked out from those measures and the areas given.

#include <cstdint>
#include <string>
#include <vector>

#include "mpui/screen_view.h"
#include "tests/check.h"

namespace openrac::mpui {
namespace {

// A character's width and a line's height in the test skin.
constexpr float kCharWidth = 8.0f;
constexpr float kLine = 16.0f;

// The test skin's panel colours, told apart by the recording.
constexpr std::uint32_t kFillColour = 0x7C000000u;
constexpr std::uint32_t kEdgeColour = 0x8066CCFFu;

// A skin that records what it is asked to draw and play.
class RecordingSkin final : public Skin {
public:
    // Every line is `line` high.
    [[nodiscard]] float line_height() const override { return line; }

    // Every character is kCharWidth wide, whatever the style.
    [[nodiscard]] float text_width(std::string_view text, TextStyle /*style*/) const override {
        return kCharWidth * static_cast<float>(text.size());
    }

    // Records the text, its style, its left edge and its top.
    void text(float x, float y, std::string_view text, TextStyle style) override {
        texts.push_back(std::string(text));
        styles.push_back(style);
        text_x.push_back(x);
        text_y.push_back(y);
    }

    // Records the highlight bar.
    void highlight(const Rect& rect) override { highlights.push_back(rect); }

    // Records the rectangle and its colour, and counts the panels.
    void rect(const Rect& rect, std::uint32_t rgba) override {
        rects.push_back(rect);
        rect_colours.push_back(rgba);

        // The panel's field is the one rectangle drawn in the fill colour.
        if (rgba == kFillColour) {
            ++panels;
        }
    }

    // Draws no sprite and records none.
    void sprite(const Rect& /*rect*/, int /*sprite*/) override {}

    void badge(const Rect& area, int id, std::uint32_t ink) override {
        CHECK(area.w == area.h && area.w > 0 && ink);
        badges.push_back(id);
    }

    std::vector<int> badges;

    // Returns the test's fill colour for the field and its edge colour for every other part.
    [[nodiscard]] std::uint32_t colour(PanelPart part) const override {
        return part == PanelPart::FILL ? kFillColour : kEdgeColour;
    }

    // Records the sound.
    void sound(Sound sound) override { sounds.push_back(sound); }

    std::vector<std::string> texts;           // Every text drawn, in order.
    std::vector<TextStyle> styles;            // Each text's style.
    std::vector<float> text_x;                // Each text's left edge.
    std::vector<float> text_y;                // Each text's top.
    std::vector<Rect> highlights;             // Every highlight bar drawn.
    std::vector<Sound> sounds;                // Every sound played.
    std::vector<Rect> rects;                  // Every rectangle drawn, in order.
    std::vector<std::uint32_t> rect_colours;  // The colour of every rectangle drawn, in order.
    int panels = 0;                           // Panels drawn.
    float line = kLine;                       // The line height it gives.
};

// A screen of one table of `players`, titled, `rows` rows a page (0: what fits).
ScreenSpec player_screen(int rows) {
    ScreenSpec spec;

    spec.id = "staging";
    spec.title = "STAGING";
    spec.rows = rows;
    spec.columns = {Column{"name", "PLAYER", 70}, Column{"ready", "READY", 30}};
    Item table;

    table.kind = ItemKind::TABLE;
    table.key = "players";
    table.action = Action{ActionKind::GAME, "team"};
    spec.items = {table};

    return spec;
}

// Fills the `players` table with `count` players keyed 100, 101, ...
void fill_players(Model& model, int count) {
    std::vector<Row> rows;

    // One row a player, numbered from 0.
    for (int n = 0; n < count; ++n) {
        Row row;

        row.key = static_cast<std::uint32_t>(100 + n);
        row.cells["name"] = "PLAYER" + std::to_string(n);
        rows.push_back(row);
    }

    model.table("players").set_rows(std::move(rows));
}

// A table fills what its area leaves: a 200-high area less a 24-high title and a 16-high heading
// line fits 10 rows of 16.
void test_a_table_shows_the_rows_that_fit() {
    const RecordingSkin skin;
    Model model;

    fill_players(model, 24);
    const ScreenView view(player_screen(0), Rect{0.0f, 0.0f, 400.0f, 200.0f}, Mode::OVERLAY);
    const std::vector<Placed> placed = view.layout(skin, model);

    CHECK(placed.size() == 1);
    CHECK(placed[0].shown_rows == 10);
    CHECK(placed[0].rect.y == kLine * 1.5f);
}

// An area of exactly eight lines at a pitch floats cannot hold (rac3's staging rows, 0.412 / 9 of
// 448) fits seven rows and a status line, not six and a gap.
void test_whole_lines_fit_at_any_pitch() {
    RecordingSkin skin;

    skin.line = 0.412f / 9.0f * 448.0f;
    Model model;

    fill_players(model, 3);
    ScreenSpec spec = player_screen(0);

    spec.title.clear();
    spec.columns = {Column{"name", "", 70}, Column{"ready", "", 30}};
    Item status;

    status.kind = ItemKind::TEXT;
    status.key = "status";
    status.label = " ";
    spec.items.push_back(status);
    const float top = (0.648f - 3.0f * 0.412f / 9.0f) * 448.0f - skin.line * 0.5f;
    const ScreenView view(spec, Rect{50.0f, top, 406.0f, skin.line * 8.0f}, Mode::OVERLAY);

    CHECK(view.layout(skin, model)[0].shown_rows == 7);
}

// The spec's rows win when fewer than fit.
void test_the_spec_rows_cap_a_table() {
    const RecordingSkin skin;
    Model model;

    fill_players(model, 24);
    const ScreenView view(player_screen(8), Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    CHECK(view.layout(skin, model)[0].shown_rows == 8);
}

// Twenty-four players scroll through an eight-row page: Down past the page scrolls by one.
void test_down_scrolls_past_the_page() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 24);
    ScreenView view(player_screen(8), Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    // Nine presses: the ninth moves past the eighth row on the page.
    for (int n = 0; n < 9; ++n) {
        CHECK(view.handle(Event::DOWN, model, skin).consumed);
    }

    CHECK(view.cursor() == 9);
    CHECK(view.first_row() == 9 + 1 - 8);
    CHECK(skin.sounds.size() == 9 && skin.sounds[0] == Sound::MOVE);
}

// R1 moves a page on and L1 a page back; the last page stops at the last row.
void test_l1_and_r1_page_a_table() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 20);
    ScreenView view(player_screen(8), Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    view.handle(Event::R1, model, skin);
    CHECK(view.cursor() == 8);
    view.handle(Event::R1, model, skin);
    view.handle(Event::R1, model, skin);
    CHECK(view.cursor() == 19);
    CHECK(view.first_row() == 20 - 8);
    view.handle(Event::L1, model, skin);
    CHECK(view.cursor() == 11);
}

// A table alone on its screen wraps from its first row to its last.
void test_up_from_the_first_row_wraps() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 12);
    ScreenView view(player_screen(8), Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    view.handle(Event::UP, model, skin);
    CHECK(view.cursor() == 11);
    CHECK(view.first_row() == 4);
}

// A refresh that moves the chosen row keeps the cursor on it, by key.
void test_the_cursor_follows_its_row_by_key() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 6);
    ScreenView view(player_screen(8), Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    view.handle(Event::DOWN, model, skin);
    view.handle(Event::DOWN, model, skin);
    std::vector<Row> rows = model.table("players").rows();

    rows.erase(rows.begin());
    model.table("players").set_rows(rows);
    const Outcome outcome = view.handle(Event::CROSS, model, skin);

    CHECK(outcome.row_key == 102);
    CHECK(outcome.row == 1);
    CHECK(outcome.action.kind == ActionKind::GAME && outcome.action.target == "team");
}

// A disabled row refuses Cross with the game's refusal and no action.
void test_a_disabled_row_refuses_cross() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 3);
    std::vector<Row> rows = model.table("players").rows();

    rows[0].enabled = false;
    model.table("players").set_rows(rows);
    ScreenView view(player_screen(8), Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);
    const Outcome outcome = view.handle(Event::CROSS, model, skin);

    CHECK(outcome.consumed);
    CHECK(outcome.action.kind == ActionKind::NONE);
    CHECK(skin.sounds.back() == Sound::DENIED);
}

// An overlay hands Triangle and Square to the game; a modal screen keeps them.
void test_an_overlay_passes_unused_events_on() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 3);
    ScreenView overlay(player_screen(8), Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    CHECK(!overlay.handle(Event::TRIANGLE, model, skin).consumed);
    CHECK(!overlay.handle(Event::SQUARE, model, skin).consumed);
    ScreenView modal(player_screen(8), Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::MODAL);
    const Outcome back = modal.handle(Event::TRIANGLE, model, skin);

    CHECK(back.consumed && back.action.kind == ActionKind::BACK);
    CHECK(modal.handle(Event::SQUARE, model, skin).consumed);
}

// A choice steps with Left, Right and Cross, around its ends, and says its new value.
void test_a_choice_steps_around() {
    RecordingSkin skin;
    const Model model;
    ScreenSpec spec;

    spec.id = "rules";
    Item choice;

    choice.kind = ItemKind::CHOICE;
    choice.key = "vote";
    choice.choices = {"A", "B", "C"};
    choice.action = Action{ActionKind::SERVER, "vote"};
    spec.items = {choice};
    ScreenView view(spec, Rect{0.0f, 0.0f, 400.0f, 100.0f}, Mode::MODAL);

    CHECK(view.handle(Event::LEFT, model, skin).value == 2);
    CHECK(view.handle(Event::RIGHT, model, skin).value == 0);
    const Outcome cross = view.handle(Event::CROSS, model, skin);

    CHECK(
        cross.value == 1 && cross.action.kind == ActionKind::SERVER && cross.action.target == "vote"
    );
}

// The binding sets a choice's value (held to its choices) and a keyed text's words.
void test_the_binding_sets_values_and_texts() {
    RecordingSkin skin;
    const Model model;
    ScreenSpec spec;

    spec.id = "player";
    Item status;

    status.kind = ItemKind::TEXT;
    status.key = "status";
    status.label = "-";
    Item choice;

    choice.kind = ItemKind::CHOICE;
    choice.key = "team";
    choice.choices = {"1", "2", "3"};
    spec.items = {status, choice};
    ScreenView view(spec, Rect{0.0f, 0.0f, 400.0f, 100.0f}, Mode::MODAL);

    CHECK(view.set_value("team", 2) && view.value(1) == 2);
    CHECK(view.set_value("team", 9) && view.value(1) == 2);
    CHECK(!view.set_value("skin", 1));
    CHECK(view.handle(Event::RIGHT, model, skin).value == 0);
    CHECK(view.set_text("status", "READY 3/9") && !view.set_text("team", "x"));
    view.draw(skin, model);
    CHECK(!skin.texts.empty() && skin.texts[0] == "READY 3/9");
}

// Drawing a long list shows its page, the cursor's bar, the page count and the marks below.
void test_drawing_a_long_list() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 24);
    ScreenView view(player_screen(8), Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    view.draw(skin, model);

    // An overlay has no panel; the only fill-coloured rectangle is the scroll bar's track, and its
    // frame, arrow and thumb (the edge colour) follow it.
    CHECK(skin.panels == 1);
    CHECK(skin.rect_colours.size() > 2 && skin.rect_colours[0] == kFillColour);
    CHECK(skin.rect_colours.size() > 2 && skin.rect_colours.back() == kEdgeColour);
    CHECK(skin.texts[0] == "STAGING");
    CHECK(skin.highlights.size() == 1);
    bool counted = false;
    int names = 0;

    // The page count and the names are among the texts drawn.
    for (const std::string& text : skin.texts) {
        counted = counted || text == "1-8 / 24";
        names += text.rfind("PLAYER", 0) == 0 && text != "PLAYER" ? 1 : 0;
    }

    CHECK(counted);
    CHECK(names == 8);
}

// The scroll bar of a long list: the rows' height at the table's right edge, its rows' cells and
// cursor bar left of it, an arrow only towards the rows past the page (none up on the first page),
// and a thumb in the track.
void test_a_long_list_keeps_its_rows_clear_of_the_scroll_bar() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 24);
    ScreenSpec spec = player_screen(8);

    spec.title.clear();
    spec.columns = {Column{"name", "", 70}, Column{"ready", "", 30}};
    ScreenView view(spec, Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    view.draw(skin, model);
    CHECK(!skin.rects.empty());
    const Rect track = skin.rects[0];

    // The track: the page's rows high, flush with the table's right edge.
    CHECK(track.y == 0.0f && track.h == 7.0f * kLine);
    CHECK(track.x + track.w == 400.0f);

    // No row's text and no cursor bar reach it (the page count, under the rows, may).
    for (std::size_t n = 0; n < skin.texts.size(); ++n) {
        const bool a_row = skin.texts[n].rfind("PLAYER", 0) == 0;

        CHECK(!a_row || skin.text_x[n] < track.x);
    }

    CHECK(skin.highlights.size() == 1 && skin.highlights[0].x + skin.highlights[0].w < track.x);

    // The first page has rows below it alone: every arrow step is in the track's lower half.
    int above = 0;
    int below = 0;

    // The arrows are the one-pixel-high rectangles inside the track.
    for (const Rect& r : skin.rects) {
        // Counts each arrow on its half of the track.
        if (r.h == 1.0f && r.w <= track.w - 2.0f) {
            (r.y < track.y + track.h * 0.5f ? above : below)++;
        }
    }

    CHECK(above == 0 && below == 3);

    // The thumb, the last rectangle, lies inside the track.
    const Rect thumb = skin.rects.back();

    CHECK(thumb.x > track.x && thumb.x + thumb.w < track.x + track.w);
    CHECK(thumb.y >= track.y && thumb.y + thumb.h <= track.y + track.h);
}

// A cell wider than its column is cut to fit: 70% of 100 less the 4 gap holds 8 characters.
void test_long_cells_are_cut_to_their_column() {
    RecordingSkin skin;
    Model model;
    Row row;

    row.key = 1;
    row.cells["name"] = "AVERYLONGPLAYERNAME";
    model.table("players").set_rows({row});
    ScreenSpec spec = player_screen(8);

    spec.title.clear();
    ScreenView view(spec, Rect{0.0f, 0.0f, 100.0f, 400.0f}, Mode::OVERLAY);

    view.draw(skin, model);
    bool cut = false;

    // The cut name is among the texts drawn.
    for (const std::string& text : skin.texts) {
        cut = cut || text == "AVERYLON";
    }

    CHECK(cut);
}

// A notice wraps its text over lines a row apart and ends in an OK button that goes back: "aaaa bbbb
// cccc" at 8 a character in 96 wide (80 inside the 8-pixel margins) breaks after "aaaa bbbb" (72).
void test_a_notice_wraps_and_goes_back() {
    RecordingSkin skin;
    const Model model;
    ScreenView view(notice_screen("aaaa bbbb cccc"), Rect{0.0f, 0.0f, 96.0f, 200.0f}, Mode::MODAL);

    view.draw(skin, model);
    CHECK(skin.panels == 1);
    CHECK(skin.texts.size() >= 3 && skin.texts[0] == "aaaa bbbb" && skin.texts[1] == "cccc");
    CHECK(skin.text_y.size() >= 2 && skin.text_y[1] - skin.text_y[0] == kLine);
    const Outcome ok = view.handle(Event::CROSS, model, skin);

    CHECK(ok.consumed && ok.action.kind == ActionKind::BACK);
}

// A list longer than its page, with no headings line, gives its last row to the page count: a spec
// of 8 rows shows 7 and "1-7 / 24" under them.
void test_the_page_count_takes_a_row_without_headings() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 24);
    ScreenSpec spec = player_screen(8);

    spec.title.clear();
    spec.columns = {Column{"name", "", 100}};
    ScreenView view(spec, Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    CHECK(view.layout(skin, model)[0].shown_rows == 7);
    view.draw(skin, model);
    CHECK(!skin.texts.empty() && skin.texts[0] == "1-7 / 24");
    CHECK(skin.text_y[0] == 7.0f * kLine);
}

// Over a game screen, a table with other items under it hands Up at its first row to the game; a
// table alone wraps.
void test_up_leaves_a_table_with_neighbours() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 3);
    ScreenSpec spec = player_screen(8);
    Item button;

    button.kind = ItemKind::BUTTON;
    button.label = "RULES";
    spec.items.push_back(button);
    ScreenView view(spec, Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    CHECK(!view.handle(Event::UP, model, skin).consumed);
    view.enter(false, model);
    CHECK(view.focus() == 1);
    view.enter(true, model);
    CHECK(view.focus() == 0 && view.cursor() == 0);
}

// A table with no action over a game screen (a scoreboard) hands Cross to the game, yet scrolls.
void test_a_table_without_action_leaves_cross_to_the_game() {
    RecordingSkin skin;
    Model model;

    fill_players(model, 20);
    ScreenSpec spec = player_screen(8);

    spec.items[0].action = Action{};
    ScreenView view(spec, Rect{0.0f, 0.0f, 400.0f, 400.0f}, Mode::OVERLAY);

    CHECK(!view.handle(Event::CROSS, model, skin).consumed);
    CHECK(view.handle(Event::R1, model, skin).consumed);
    CHECK(view.cursor() == 8);
}

// A wheel belongs to the table under it even when a button held focus.
void test_pointer_and_focus() {
    RecordingSkin skin;
    Model model;
    fill_players(model, 12);
    auto spec = player_screen(4);
    Item button;
    button.kind = ItemKind::BUTTON;
    button.label = "OK";
    button.action.kind = ActionKind::BACK;
    spec.items.push_back(button);
    ScreenView view(spec, {0, 0, 400, 140}, Mode::OVERLAY);
    CHECK(view.fits(skin, model));
    CHECK(!ScreenView(spec, {0, 0, 400, 48}, Mode::OVERLAY).fits(skin, model));
    CHECK(view.point(50, 30, model, skin) == Event::NONE);
    CHECK(view.point(50, 72, model, skin) == Event::CROSS);
    CHECK(view.cursor() == 2);
    CHECK(view.handle(Event::DOWN, model, skin).consumed);
    CHECK(view.handle(Event::CROSS, model, skin).row_key == 103);
    CHECK(view.handle(Event::NEXT, model, skin).consumed);
    CHECK(!view.scroll(50, 110, 3, model, skin));
    CHECK(view.scroll(50, 46, 3, model, skin));
    CHECK(view.first_row() == 3 && view.cursor() == 6);
    CHECK(view.scroll(50, 46, 1000, model, skin));
    CHECK(view.cursor() == 11 && view.first_row() == 8);
    CHECK(view.scroll(50, 46, -1000, model, skin));
    CHECK(view.cursor() == 0 && view.first_row() == 0);
    CHECK(view.drag(398, 50, true, true, model, skin));
    CHECK(view.drag(20, 200, false, true, model, skin));
    CHECK(view.first_row() == 8);
    CHECK(view.handle(Event::HOME, model, skin).consumed);
    CHECK(!view.drag(398, 90, false, true, model, skin));
    CHECK(view.first_row() == 0);
    CHECK(view.handle(Event::END, model, skin).consumed && view.focus() == 1);
    CHECK(view.handle(Event::PREVIOUS, model, skin).consumed);
    CHECK(view.focus() == 0);
}

}  // namespace
}  // namespace openrac::mpui

// Runs the tests in order; returns 1 when a check failed.
int main() {
    using namespace openrac::mpui;
    test_pointer_and_focus();
    test_a_table_shows_the_rows_that_fit();
    test_the_spec_rows_cap_a_table();
    test_down_scrolls_past_the_page();
    test_l1_and_r1_page_a_table();
    test_up_from_the_first_row_wraps();
    test_the_cursor_follows_its_row_by_key();
    test_a_disabled_row_refuses_cross();
    test_an_overlay_passes_unused_events_on();
    test_a_choice_steps_around();
    test_the_binding_sets_values_and_texts();
    test_drawing_a_long_list();
    test_whole_lines_fit_at_any_pitch();
    test_a_long_list_keeps_its_rows_clear_of_the_scroll_bar();
    test_long_cells_are_cut_to_their_column();
    test_a_notice_wraps_and_goes_back();
    test_the_page_count_takes_a_row_without_headings();
    test_up_leaves_a_table_with_neighbours();
    test_a_table_without_action_leaves_cross_to_the_game();

    return openrac::test::result();
}
