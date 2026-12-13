// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The mods' play queries (game/common/mod_play_queries.h). The test_ functions are characterisation
// tests written before the conventions refactor of PlayQueries::query: they pin what it answers
// today, from the header's doc and the code as it is.
#include <cstdint>
#include <stdexcept>

#include "../game/common/mod_play_queries.h"
#include "check.h"

using openrac::mods::PlayQueries;

// What the main function's answer function sees and does.
struct State {
    PlayQueries* rules;   // The table to ask again from inside an answer; owned by main.
    int calls = 0;        // How many times the answer function ran.
    bool nested = false;  // True to ask a nested query from inside the answer.
    bool fail = false;    // True to throw from the answer.
    int value = 1;        // The value the answer gives.
};

// Answers a query from its State: counts it, checks its arguments, and asks again or throws.
void callback(void* user, openrac_play_query* query) {
    auto& state = *static_cast<State*>(user);

    ++state.calls;
    CHECK(query->size == sizeof *query && query->level == 24 && query->index == 3);

    // A nested query asks again from inside the answer.
    if (state.nested) {
        CHECK(state.rules->query(query->kind, 24, 0, 3, 7, 8) == 7);
    }

    // A failing answer throws.
    if (state.fail) {
        throw std::runtime_error("fixture");
    }

    query->value = state.value;
    query->original = 999;  // Input mutations cannot affect fallback or another callback.
}

namespace {

// The level, subject and index the test_ functions ask about (any values; the code passes them on).
constexpr std::int32_t kLevel = 7;
constexpr std::uint32_t kSubject = 42;
constexpr std::int32_t kIndex = 5;
// The game's own value and its alternate in those asks (any values).
constexpr std::int32_t kOriginal = 100;
constexpr std::int32_t kAlternate = 200;

// What one answer function saw, and what it answers.
struct Seen {
    int calls = 0;              // How many times the answer function ran.
    openrac_play_query last{};  // The last query it was handed.
    std::int32_t value = 0;     // The value it answers.
};

// Records the query and answers the value set in its Seen.
void answer(void* user, openrac_play_query* query) {
    auto& seen = *static_cast<Seen*>(user);

    ++seen.calls;
    seen.last = *query;
    query->value = seen.value;
}

// The query handed to the mod carries every argument, with value starting as the original.
void test_the_query_carries_its_arguments() {
    PlayQueries rules;
    auto* a = reinterpret_cast<openrac_mod*>(1);
    Seen seen;

    seen.value = 3;
    CHECK(rules.add(a, OPENRAC_PLAY_QUERY_MENU_DATA, answer, &seen) == OPENRAC_HOOK_OK);
    CHECK(
        rules.query(OPENRAC_PLAY_QUERY_MENU_DATA, kLevel, kSubject, kIndex, kOriginal, kAlternate)
        == 3
    );
    const openrac_play_query& q = seen.last;

    CHECK(q.size == sizeof q && q.kind == OPENRAC_PLAY_QUERY_MENU_DATA && q.level == kLevel);
    CHECK(q.subject == kSubject && q.index == kIndex && q.original == kOriginal);
    CHECK(q.alternate == kAlternate);
}

// A kind of no bit, or of two bits, gets the original without asking any mod.
void test_a_kind_not_one_bit_gets_the_original() {
    PlayQueries rules;
    auto* a = reinterpret_cast<openrac_mod*>(1);
    Seen seen;

    CHECK(rules.add(a, OPENRAC_PLAY_QUERY_ALL, answer, &seen) == OPENRAC_HOOK_OK);
    const std::uint32_t two_bits = OPENRAC_PLAY_QUERY_MENU_TEXT | OPENRAC_PLAY_QUERY_MENU_DATA;

    CHECK(rules.query(0, kLevel, kSubject, kIndex, kOriginal, kAlternate) == kOriginal);
    CHECK(rules.query(two_bits, kLevel, kSubject, kIndex, kOriginal, kAlternate) == kOriginal);
    CHECK(seen.calls == 0);
}

// The menu's text and data kinds take any value, a negative one included.
void test_menu_kinds_take_any_value() {
    PlayQueries rules;
    auto* a = reinterpret_cast<openrac_mod*>(1);
    Seen seen;

    seen.value = -5;
    const std::uint32_t kinds = OPENRAC_PLAY_QUERY_MENU_TEXT | OPENRAC_PLAY_QUERY_MENU_DATA;

    CHECK(rules.add(a, kinds, answer, &seen) == OPENRAC_HOOK_OK);
    CHECK(rules.query(OPENRAC_PLAY_QUERY_MENU_TEXT, kLevel, kSubject, kIndex, kOriginal, 0) == -5);
    CHECK(rules.query(OPENRAC_PLAY_QUERY_MENU_DATA, kLevel, kSubject, kIndex, kOriginal, 0) == -5);
}

// Every yes-or-no kind ignores an answer other than 0 or 1, and takes 0 and 1.
void test_yes_or_no_kinds_take_only_0_and_1() {
    const std::uint32_t booleans[] =
        {OPENRAC_PLAY_QUERY_CHALLENGE_AVAILABLE,
         OPENRAC_PLAY_QUERY_ITEM_RESPAWN,
         OPENRAC_PLAY_QUERY_MENU_ACTION,
         OPENRAC_PLAY_QUERY_HERO_OVERRIDE};

    // Each kind on its own table, answered 2 (ignored), then 0 and 1 (taken).
    for (const std::uint32_t kind : booleans) {
        PlayQueries rules;
        Seen seen;

        seen.value = 2;
        CHECK(rules.add(reinterpret_cast<openrac_mod*>(1), kind, answer, &seen) == OPENRAC_HOOK_OK);
        CHECK(rules.query(kind, kLevel, kSubject, kIndex, kOriginal, 0) == kOriginal);
        seen.value = 0;
        CHECK(rules.query(kind, kLevel, kSubject, kIndex, kOriginal, 0) == 0);
        seen.value = 1;
        CHECK(rules.query(kind, kLevel, kSubject, kIndex, kOriginal, 0) == 1);
    }
}

// A revisit's experience ignores a negative reward and takes 0.
void test_a_revisits_experience_ignores_a_negative_reward() {
    PlayQueries rules;
    Seen seen;

    seen.value = -1;
    CHECK(
        rules.add(reinterpret_cast<openrac_mod*>(1), OPENRAC_PLAY_QUERY_REVISIT_XP, answer, &seen)
        == OPENRAC_HOOK_OK
    );
    CHECK(rules.query(OPENRAC_PLAY_QUERY_REVISIT_XP, kLevel, 0, 0, kOriginal, 0) == kOriginal);
    seen.value = 0;
    CHECK(rules.query(OPENRAC_PLAY_QUERY_REVISIT_XP, kLevel, 0, 0, kOriginal, 0) == 0);
}

// Removing one mod leaves another's kinds answered by it.
void test_removing_one_mod_keeps_anothers() {
    PlayQueries rules;
    auto* a = reinterpret_cast<openrac_mod*>(1);
    auto* b = reinterpret_cast<openrac_mod*>(2);
    Seen first;
    Seen second;

    first.value = 4;
    second.value = 6;
    CHECK(rules.add(a, OPENRAC_PLAY_QUERY_MENU_TEXT, answer, &first) == OPENRAC_HOOK_OK);
    CHECK(rules.add(b, OPENRAC_PLAY_QUERY_MENU_DATA, answer, &second) == OPENRAC_HOOK_OK);
    rules.remove(a);
    CHECK(rules.query(OPENRAC_PLAY_QUERY_MENU_TEXT, kLevel, 0, 0, kOriginal, 0) == kOriginal);
    CHECK(rules.query(OPENRAC_PLAY_QUERY_MENU_DATA, kLevel, 0, 0, kOriginal, 0) == 6);
    CHECK(first.calls == 0 && second.calls == 1);
}

}  // namespace

// Pins the kinds a mod may answer, the yes-or-no and reward rules, a nested ask, a throwing answer
// and removal on level 24, index 3 (any values), then runs the test_ functions.
int main() {
    PlayQueries rules;
    auto* a = reinterpret_cast<openrac_mod*>(1);
    auto* b = reinterpret_cast<openrac_mod*>(2);
    State state{&rules};

    CHECK(rules.query(1, 24, 0, 3, 0, 1) == 0);
    CHECK(rules.add(a, 0, callback, &state) == OPENRAC_HOOK_UNKNOWN);
    CHECK(rules.add(a, 256, callback, &state) == OPENRAC_HOOK_UNKNOWN);
    CHECK(rules.add(a, 1, callback, &state) == OPENRAC_HOOK_OK);
    CHECK(rules.add(b, 3, callback, &state) == OPENRAC_HOOK_TAKEN);
    CHECK(rules.query(2, 24, 0, 3, 0, 1) == 0 && state.calls == 0);
    state.nested = true;
    CHECK(rules.query(1, 24, 0, 3, 0, 1) == 1 && state.calls == 1);
    state.value = 2;
    CHECK(rules.query(1, 24, 0, 3, 0, 1) == 0);  // Invalid booleans preserve the game.
    state.fail = true;
    CHECK(rules.query(1, 24, 0, 3, 0, 1) == 0);
    const int calls = state.calls;

    CHECK(rules.query(1, 24, 0, 3, 1, 0) == 1 && state.calls == calls);
    rules.remove(a);
    state.fail = false;
    state.nested = false;
    state.value = 0;
    CHECK(rules.add(b, 1, callback, &state) == OPENRAC_HOOK_OK);
    CHECK(rules.query(1, 24, 0, 3, 1, 0) == 0);
    rules.remove(b);
    CHECK(rules.query(1, 24, 0, 3, 1, 0) == 1);
    state.value = -1;
    CHECK(rules.add(a, 4, callback, &state) == 0);
    CHECK(
        rules.query(4, 24, 0, 3, 500, 1000) == 500
    );  // Invalid reward values cannot remove bolts.
    rules.remove(a);
    test_the_query_carries_its_arguments();
    test_a_kind_not_one_bit_gets_the_original();
    test_menu_kinds_take_any_value();
    test_yes_or_no_kinds_take_only_0_and_1();
    test_a_revisits_experience_ignores_a_negative_reward();
    test_removing_one_mod_keeps_anothers();

    return openrac::test::result();
}
