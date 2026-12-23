// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the multiplayer UI description reader (mpui/description.h): a whole description of schema
// 1 is read as written, and each kind of fault refuses it whole. The expected values are the
// descriptions' own text.

#include <cstdio>
#include <string>

#include "mpui/description.h"
#include "tests/check.h"

namespace {

using openrac::mpui::ActionKind;
using openrac::mpui::ItemKind;
using openrac::mpui::parse_action;
using openrac::mpui::parse_description;
using openrac::mpui::ScreenSpec;
using openrac::mpui::TextAlign;
using openrac::mpui::TextLook;

// A description using every block of the schema.
constexpr const char* kFull = R"({
  "schema": 1, "name": "OpenRAC", "revision": 4,
  "limits": { "max_players": 24 },
  "text": { "motd": "Welcome", "announcements": ["Double XP", "New maps"] },
  "screens": [
    { "id": "game_list", "title": "FIND GAME", "rows": 10,
      "columns": [ { "field": "name", "label": "GAME", "width": 60 },
                   { "field": "players", "label": "PLAYERS", "width": 40 } ],
      "items": [ { "kind": "table", "key": "games", "action": "game:join" } ] },
    { "id": "rules", "title": "SERVER RULES",
      "items": [ { "kind": "text", "label": "No spawn camping" },
                 { "kind": "choice", "key": "vote", "label": "VOTE", "choices": ["A", "B"], "action": "server:vote" },
                 { "kind": "button", "label": "ACCEPT", "action": "back" } ] }
  ]
})";

// Returns whether `json` is refused.
bool refused(const std::string& json) {
    return !parse_description(json).has_value();
}

// Every block of a full description is read as written.
void test_a_full_description_is_read() {
    auto description = parse_description(kFull);

    CHECK(description.has_value());

    // The rest of the checks need the value.
    if (!description) {
        return;
    }

    CHECK(description->name == "OpenRAC");
    CHECK(description->revision == 4);
    CHECK(description->max_players == 24);
    CHECK(description->announcements.size() == 2);
    const auto* list = description->screen("game_list");

    CHECK(list != nullptr && list->rows == 10 && list->columns.size() == 2);
    CHECK(list != nullptr && list->items[0].kind == ItemKind::TABLE);
    CHECK(list != nullptr && list->items[0].action.kind == ActionKind::GAME);
    CHECK(list != nullptr && list->items[0].action.target == "join");
    const auto* rules = description->screen("rules");

    CHECK(rules != nullptr && rules->items.size() == 3);
    CHECK(rules != nullptr && rules->items[2].action.kind == ActionKind::BACK);
    CHECK(description->screen("staging") == nullptr);
}

// The actions are the closed set and nothing else.
void test_actions_are_a_closed_set() {
    const auto back = parse_action("back");
    const auto open = parse_action("open:rules");
    const auto server = parse_action("server:vote_map");

    CHECK(back.has_value() && back->kind == ActionKind::BACK);
    CHECK(open.has_value() && open->kind == ActionKind::OPEN);
    CHECK(server.has_value() && server->target == "vote_map");
    CHECK(!parse_action("run:rm"));
    CHECK(!parse_action("open:"));
    CHECK(!parse_action("game:Join Now"));
    CHECK(!parse_action("game:kick"));
    CHECK(!parse_action("game:skin"));
    CHECK(refused(R"({"schema":1,"modes":[]})"));
    CHECK(refused(R"({"schema":1,"maps":[]})"));
    CHECK(refused(R"({"schema":1,"options":[]})"));
    CHECK(refused(R"({"schema":1,"screens":[{"id":"x","on":"lobby"}]})"));
    CHECK(refused(R"({"schema":1,"screens":[{"id":"x","items":[
          {"kind":"button","label":"X","action":"open:missing"}]}]})"));
    const std::string stage = R"({"schema":1,"screens":[{"id":"staging",
        "columns":[{"field":"name","width":70}],
        "items":[{"kind":"table","key":"players","action":"game:select"},
                 {"kind":"button","label":"X","action":"game:)";
    const std::string end = R"("}]}]})";
    for (const auto* key : {"ready", "start", "leave"}) {
        CHECK(!refused(stage + key + end));
    }
    for (const auto* key : {"select", "join", "create", "kick", "unknown"}) {
        CHECK(refused(stage + key + end));
    }
    CHECK(!refused(R"({"schema":1,"screens":[{"id":"game_list",
        "columns":[{"field":"name","width":100}],
        "items":[{"kind":"table","key":"games","action":"game:join"},
                 {"kind":"button","label":"CREATE","action":"game:create"}]}]})"));
}

// A custom results layout replaces every original heading and body cell.
void test_bound_columns_and_item_fields() {
    const std::string scores = R"({"schema":1,"screens":[{"id":"scoreboard",
        "items":[{"kind":"table","key":"scores"}],"columns":[
        {"field":"name","width":30},{"field":"score","width":15},
        {"field":"deaths","width":15},{"field":"objective","width":15})";
    CHECK(!refused(scores + R"(,{"field":"detail","width":25}]}]})"));
    CHECK(refused(scores + R"(,{"field":"kills","width":25}]}]})"));
    CHECK(refused(scores + R"(,{"field":"detail","width":10},{"field":"score","width":10}]}]})"));
    CHECK(refused(R"({"schema":1,"screens":[{"id":"rules","items":[
        {"kind":"button","label":"VOTE","choices":["A","B"],"action":"server:vote"}]}]})"));
}

// Schema 2 requires native references. Unknown versions and malformed JSON fail closed.
void test_other_schemas_and_bad_json_are_refused() {
    CHECK(refused(R"({"schema": 2})"));
    CHECK(refused(R"({"schema": 4})"));
    CHECK(refused(R"({"name": "no schema"})"));
    CHECK(refused("{"));
    CHECK(refused(R"({"schema": 1, "schema": 1})"));
    CHECK(!refused(R"({"schema": 1})"));
}

// A key the schema does not know is refused at any depth.
void test_unknown_keys_are_refused() {
    CHECK(refused(R"({"schema": 1, "script": "x"})"));
    // A host's own file, with the block only the server reads.
    CHECK(!refused(R"({"schema": 3, "server": {"notices": {"vote": "Thanks."}}})"));
    CHECK(refused(R"({"schema": 1, "screens": [{"id": "a", "onload": 1}]})"));
    CHECK(refused(R"({"schema": 1, "limits": {"max_players": 8, "min": 2}})"));
}

// Limits on counts, lengths and values hold.
void test_limits_are_enforced() {
    CHECK(refused(R"({"schema": 1, "limits": {"max_players": 65}})"));
    CHECK(refused(R"({"schema": 1, "limits": {"max_players": 2.5}})"));
    CHECK(refused(std::string(R"({"schema": 1, "name": ")") + std::string(41, 'x') + "\"}"));
    CHECK(refused(R"({"schema": 1, "screens": [{"id": "Bad Id"}]})"));
    CHECK(refused(
        R"({"schema": 1, "screens": [{"id": "a", "columns": [{"field": "a", "width": 70},
                                                                       {"field": "b", "width": 40}]}]})"
    ));
    CHECK(refused(R"({"schema": 1, "screens": [{"id": "a"}, {"id": "a"}]})"));
    CHECK(refused(R"({"schema": 1, "options": [{"key": "a", "label": "A", "choices": []}]})"));
    CHECK(refused(
        R"({"schema": 1, "options": [{"key": "a", "label": "A", "choices": ["x"], "scope": "room"}]})"
    ));
    CHECK(refused(
        R"({"schema": 1, "screens": [{"id": "a", "items": [{"kind": "table", "key": "t"},
                                                                     {"kind": "table", "key": "u"}]}]})"
    ));
    CHECK(refused(std::string(R"({"schema": 1, "name": ")") + std::string(40'000, 'x') + "\"}"));
}

// Version 2 can order the game's controls but cannot program or relabel them.
void test_native_controls() {
    const std::string prefix = R"({"schema":2,"navigation":{"lobby":[)";
    const std::string end = "]}}";
    const std::string edit = R"({"kind":"edit","key":"chat"})";
    const auto valid =
        parse_description(prefix + edit + R"(,{"kind":"button","key":"find"})" + end);
    CHECK(valid && valid->navigation.at("lobby").front() == "chat");
    CHECK(refused(prefix + end));
    CHECK(refused(prefix + edit + "," + edit + end));
    CHECK(refused(prefix + R"({"kind":"button","key":"chat"})" + end));
    CHECK(refused(prefix + R"({"kind":"edit","key":"chat","action":"server:kick"})" + end));
    CHECK(refused(prefix + R"({"kind":"edit","key":"password"})" + end));
    CHECK(refused(R"({"schema":1,"navigation":{}})"));
    CHECK(refused(R"({"schema":1,"screens":null})"));
    CHECK(refused(R"({"schema":1,"text":{"motd":"a\u0000b"}})"));
    CHECK(refused(R"({"schema":2,"navigation":{"lobby":null}})"));
    CHECK(refused(prefix + R"({"kind":"edit","key":"chat","value":"preset"})" + end));
    CHECK(refused(R"({"schema":2,"navigation":{"unknown":[{"kind":"list","key":"players"}]}})"));
    CHECK(!refused(
        R"({"schema":2,"navigation":{"create_game":[{"kind":"choice","key":"map"},{"kind":"edit","key":"name"}]}})"
    ));
}

// The page `items` stand on, in a description with a second page to open.
std::string page_of(const std::string& items, const std::string& more = {}) {
    return R"({"schema":3,"screens":[{"id":"a","title":"A","items":[)" + items
           + R"(]},{"id":"b","title":"B","items":[{"kind":"text","label":""}]}])" + more + "}";
}

// Version 3 describes pages of the server's own.
void test_pages_are_read() {
    const auto read = parse_description(R"({"schema":3,"revision":4,"show":"vote",
        "hide":["clan","create"],"screens":[
        {"id":"vote","title":"MAP VOTE","help":"Choose.","on":["online","staging"],"items":[
          {"kind":"text","label":"Next map","look":"heading","align":"centre","colour":"#7AE68C"},
          {"kind":"choice","key":"map","label":"MAP","choices":["A","B"],"value":1,
           "action":"server:map","help":"One of two."},
          {"kind":"toggle","key":"on","label":"ON","value":1,"action":"server:on"},
          {"kind":"number","key":"n","label":"N","low":-5,"high":5,"step":5,"value":5,
           "action":"server:n"},
          {"kind":"input","key":"t","label":"T","text":"x","most":8,"action":"server:t"},
          {"kind":"table","columns":[{"label":"WHO","width":60},{"width":10,"align":"center"},{"width":30,"align":"right"}],
           "rows":[["Nick","x","1"]],"action":"server:who"},
          {"kind":"button","label":"PLAY","action":"game:quick_match"}]}]})");
    CHECK(read.has_value());

    if (!read) {
        std::printf("%s\n", read.error().message.c_str());
        return;
    }

    CHECK(read->show == "vote" && read->hide.size() == 2);
    const ScreenSpec& page = read->screens.at(0);
    CHECK(page.help == "Choose." && page.on.size() == 2 && page.items.size() == 7);
    CHECK(page.items[0].look == TextLook::HEADING && page.items[0].align == TextAlign::CENTRE);
    CHECK(page.items[0].colour == 0x7AE68Cu);
    CHECK(page.items[1].kind == ItemKind::CHOICE && page.items[1].help == "One of two.");
    CHECK(page.items[2].kind == ItemKind::TOGGLE && page.items[2].value == 1);
    CHECK(page.items[3].low == -5 && page.items[3].high == 5 && page.items[3].step == 5);
    CHECK(page.items[4].kind == ItemKind::INPUT && page.items[4].text == "x");
    CHECK(page.items[5].rows.at(0).at(0) == "Nick");
    CHECK(
        page.items[5].columns.at(1).align == TextAlign::CENTRE
        && page.items[5].columns.at(2).align == TextAlign::RIGHT
    );
    CHECK(page.items[6].action.kind == ActionKind::GAME);
}

// What a page may not hold refuses the whole description.
void test_pages_have_limits() {
    CHECK(!refused(page_of(R"({"kind":"button","label":"B","action":"open:b"})")));

    for (const char* item :
         {R"({"kind":"button","label":"B"})",
          R"({"kind":"button","label":"","action":"back"})",
          R"({"kind":"button","label":"B","action":"open:c"})",
          R"({"kind":"button","label":"B","action":"game:kick"})",
          R"({"kind":"button","label":"B","action":"game:join"})",
          R"({"kind":"button","label":"B","action":"back","key":"b"})",
          R"({"kind":"text","label":"T","colour":"red"})",
          R"({"kind":"text","label":"T","colour":"#12345G"})",
          R"({"kind":"text","label":"T","look":"huge"})",
          R"({"kind":"text","label":"T","action":"back"})",
          R"({"kind":"text"})",
          R"({"kind":"choice","key":"c","label":"C","choices":["A"],"action":"game:find"})",
          R"({"kind":"choice","key":"c","label":"C","choices":[],"action":"server:c"})",
          R"({"kind":"choice","label":"C","choices":["A"],"action":"server:c"})",
          R"({"kind":"toggle","key":"t","label":"T","value":2,"action":"server:t"})",
          R"({"kind":"number","key":"n","label":"N","low":5,"high":5,"action":"server:n"})",
          R"({"kind":"number","key":"n","label":"N","high":10,"step":11,"action":"server:n"})",
          R"({"kind":"number","key":"n","label":"N","high":10,"value":11,"action":"server:n"})",
          R"({"kind":"input","key":"i","label":"I","most":201,"action":"server:i"})",
          R"({"kind":"table","rows":[]})",
          R"({"kind":"table","columns":[{"label":"A"}]})",
          R"({"kind":"table","columns":[{"width":60},{"width":50}]})",
          R"({"kind":"table","columns":[{"width":60}],"rows":[["a","b"]]})",
          R"({"kind":"table","columns":[{"width":60}],"rows":[[1]]})",
          R"({"kind":"table","columns":[{"width":60}],"rows":[["a"]],"action":"open:b"})",
          R"({"kind":"picture","label":"P"})"}) {
        CHECK(refused(page_of(item)));
    }

    const std::string toggle = R"({"kind":"toggle","key":"t","label":"T","action":"server:t"})";
    CHECK(!refused(page_of(toggle)));
    CHECK(refused(page_of(toggle + "," + toggle)));
    CHECK(refused(page_of(toggle, R"(,"show":"c")")));
    CHECK(refused(page_of(toggle, R"(,"hide":["servers"])")));
    CHECK(refused(page_of(toggle, R"(,"hide":["clan","clan"])")));
    CHECK(refused(page_of(toggle, R"(,"navigation":{"lobby":[{"kind":"edit","key":"chat"}]})")));
    CHECK(refused(R"({"schema":3,"screens":[{"id":"a","title":"A","items":[]}]})"));
    CHECK(refused(R"({"schema":3,"screens":[{"id":"a","items":[{"kind":"text","label":""}]}]})"));
    CHECK(refused(R"({"schema":1,"show":"a"})"));

    // One page a screen, three on the online menu.
    const auto offered = [](std::string_view place, int count) {
        std::string pages;

        for (int n = 0; n < count; ++n) {
            pages += std::string(n > 0 ? "," : "") + R"({"id":"p)" + std::to_string(n)
                     + R"(","title":"P","on":[")" + std::string(place)
                     + R"("],"items":[{"kind":"text","label":"T"}]})";
        }

        return R"({"schema":3,"screens":[)" + pages + "]}";
    };
    CHECK(!refused(offered("online", 3)) && refused(offered("online", 4)));
    CHECK(!refused(offered("staging", 1)) && refused(offered("staging", 2)));
    CHECK(refused(offered("friends", 1)));
}

}  // namespace

// Runs each case in turn.
// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it as a failure
int main() {
    test_a_full_description_is_read();
    test_actions_are_a_closed_set();
    test_bound_columns_and_item_fields();
    test_other_schemas_and_bad_json_are_refused();
    test_unknown_keys_are_refused();
    test_native_controls();
    test_limits_are_enforced();
    test_pages_are_read();
    test_pages_have_limits();

    return openrac::test::result();
}
