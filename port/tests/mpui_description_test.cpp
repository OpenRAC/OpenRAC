// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the multiplayer UI description reader (mpui/description.h): a whole description of schema
// 1 is read as written, and each kind of fault refuses it whole. The expected values are the
// descriptions' own text.

#include <string>

#include "mpui/description.h"
#include "tests/check.h"

namespace {

using openrac::mpui::ActionKind;
using openrac::mpui::ItemKind;
using openrac::mpui::parse_action;
using openrac::mpui::parse_description;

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
    CHECK(refused(R"({"schema": 3})"));
    CHECK(refused(R"({"name": "no schema"})"));
    CHECK(refused("{"));
    CHECK(refused(R"({"schema": 1, "schema": 1})"));
    CHECK(!refused(R"({"schema": 1})"));
}

// A key the schema does not know is refused at any depth.
void test_unknown_keys_are_refused() {
    CHECK(refused(R"({"schema": 1, "script": "x"})"));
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

    return openrac::test::result();
}
