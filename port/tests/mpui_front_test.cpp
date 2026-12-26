// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests the online front end (mpui/front) on a canvas that only records: which screen follows the
// game's stage, that each choice sends the command it names, that nothing is answered twice, and
// that no order of presses breaks a screen or prints outside the picture.

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "mpui/front/front.h"
#include "mpui/front/keys.h"
#include "mpui/front/theme.h"
#include "mpui/words.h"
#include "tests/check.h"

namespace {

using namespace openrac::mpui::front;

// ---- The canvas ----

// Keeps the texts of the last frame. Every character is as wide as a capital, wider than the
// game's fonts print most texts, so a line that fits here fits there.
class Recorder : public Canvas {
public:
    struct Line {
        Point at;
        float wide = 0.0f;
        std::string text;
        std::optional<Area> clip;  // The clip in force when it was drawn.
    };

    explicit Recorder(float width) : m_width(width) {}

    void start() {
        lines.clear();
        focus = {};
        thumb = {};
        unknown = 0;
        hourglasses = 0;
        broken = 0;
    }

    float width() const override { return m_width; }

    float pixel() const override { return 0.5f; }

    void quad(const Point (&corners)[4], const Colour (&colours)[4]) override {
        // Observe the drawn selection and thumb, including how far a drag actually moved them.
        const Colour ink = colours[0];
        const Area box{
            corners[0].x, corners[0].y, corners[3].x - corners[0].x, corners[3].y - corners[0].y
        };
        if (ink.r == theme::kBar.r && ink.g == theme::kBar.g && ink.b == theme::kBar.b) {
            // Rules have the same ink, but are much thinner than a selected control.
            if (box.w > 8 && box.h > 5 && std::abs(ink.a - theme::kBar.a) < 0.001f) {
                focus = box;
            }
            // The list uses a three-unit thumb, bright while held.
            if (box.w == 3 && box.h > 10 && ink.a > 0.74f) {
                thumb = box;
            }
        }
        for (const Point corner : corners) {
            broken += std::isfinite(corner.x) && std::isfinite(corner.y) ? 0 : 1;
        }
        for (const Colour colour : colours) {
            broken += colour.a >= 0.0f && colour.a <= 1.001f ? 0 : 1;
        }
    }

    float text_width(std::string_view text, TextStyle style) const override {
        float characters = 0.0f;

        for (const char c : text) {
            characters += (static_cast<unsigned char>(c) & 0xC0u) == 0x80u ? 0.0f : 1.0f;
        }

        return characters * style.size * 0.5f * style.across;
    }

    void text(Point at, std::string_view text, TextStyle style, Colour) override {
        broken += std::isfinite(at.x) && std::isfinite(at.y) ? 0 : 1;
        lines.push_back({at, text_width(text, style), std::string(text), m_clip});
    }

    void icon(Icon icon, const Area& area, Colour) override {
        unknown += icon == Icon::UNKNOWN_DEVICE;
        hourglasses += icon == Icon::HOURGLASS;
        broken += std::isfinite(area.x) && area.w >= 0.0f ? 0 : 1;
    }

    bool picture(const Picture&, const Area&, Colour) override { return false; }

    bool shape(int, float, Colour, const std::function<Point(Point)>& place) override {
        const Point middle = place({0.0f, 0.0f});
        broken += std::isfinite(middle.x) && std::isfinite(middle.y) ? 0 : 1;
        return true;
    }

    void clip(const Area* area) override {
        m_clip = area != nullptr ? std::optional(*area) : std::nullopt;
    }

    // Whether a clip is still in force.
    bool clipped() const { return m_clip.has_value(); }

    // Returns whether a text of the last frame contains `part`.
    bool shows(std::string_view part) const {
        for (const Line& line : lines) {
            if (line.text.find(part) != std::string::npos) {
                return true;
            }
        }

        return false;
    }

    Area focus, thumb;
    int unknown = 0;
    int hourglasses = 0;
    std::vector<Line> lines;
    int broken = 0;  // Places that are no number, opacities outside 0 to 1.

private:
    float m_width;
    std::optional<Area> m_clip;
};

// ---- The state ----

template <std::size_t N>
void put(char (&field)[N], std::string_view text) {
    std::snprintf(field, N, "%.*s", static_cast<int>(text.size()), text.data());
}

// A session with every list filled, some with the longest names their fields hold.
struct World {
    openrac_front_state state{};
    std::array<openrac_front_person, 12> friends{};
    std::array<openrac_front_person, 8> people{};
    std::array<openrac_front_person, 3> blocked{};
    std::array<openrac_front_server, 9> servers{};
    std::array<openrac_front_game, 40> games{};
    std::array<openrac_front_room, 4> rooms{};
    std::array<openrac_front_line, 60> lines{};
    std::array<openrac_front_option, 24> options{};
    std::array<openrac_front_option, 9> filters{};
    std::array<openrac_front_fact, 30> facts{};
    std::array<openrac_front_rank, 25> ranks{};
    std::array<openrac_front_board, 3> boards{
        {{0, "OVERALL", 0}, {1, "SIEGE", 0}, {4, "CLANS", 1}}
    };
    std::array<openrac_front_result, 8> results{};
    std::array<openrac_front_fact, 9> terms{};
    std::array<const char*, 3> pages{"RULES", "WEAPONS", "ADVANCED"};
    std::array<const char*, 2> reasons{"Cheating", "Spam"};
    std::array<const char*, 3> skins{"Ratchet", "Clank", "A skin with a very long name"};
    std::array<std::int32_t, 3> skin_ids{0, 1, 2};

    static openrac_front_person person(
        std::uint64_t key, std::uint32_t flags, std::string_view name
    ) {
        openrac_front_person out{};
        out.key = key;
        out.session = static_cast<std::int32_t>(key);
        out.slot = -1;
        out.flags = flags;
        out.ping = 40;
        out.volume = 100;
        out.rank = 12;
        put(out.name, name);
        put(out.tag, "7F3A");
        put(out.where, "Bakisi Isles, Siege");
        put(out.platform_name, "Linux, PS5 pad");
        return out;
    }

    World() {
        state.stage = OPENRAC_FRONT_STAGE_MENU;
        state.can_chat = state.can_talk = state.social = 1;
        state.me = person(1, OPENRAC_FRONT_SELF | OPENRAC_FRONT_ONLINE_NOW, "Me");
        put(state.motd, "Welcome. Be kind to each other, and have fun out there.");
        put(state.link.server, "OpenRAC Europe");
        state.link.ping = 31;

        for (std::size_t n = 0; n < friends.size(); ++n) {
            const std::uint32_t online =
                n % 2 == 0 ? OPENRAC_FRONT_ONLINE_NOW | OPENRAC_FRONT_JOINABLE : 0;
            friends[n] = person(
                100 + n,
                OPENRAC_FRONT_IS_FRIEND | online,
                n == 3 ? "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW" : "Friend"
            );
        }

        friends[1].flags = OPENRAC_FRONT_REQUESTED;

        for (std::size_t n = 0; n < people.size(); ++n) {
            people[n] = person(
                n + 1,
                OPENRAC_FRONT_ONLINE_NOW | OPENRAC_FRONT_CAN_TALK,
                "Player" + std::to_string(n + 1)
            );
            people[n].slot = static_cast<int>(n);
            people[n].team = static_cast<int>(n % 2);
        }

        people[0].flags |= OPENRAC_FRONT_SELF;
        people[1].flags |= OPENRAC_FRONT_HOST;
        people[2].powers = OPENRAC_FRONT_POWER_KICK | OPENRAC_FRONT_POWER_MUTE_CHAT
                           | OPENRAC_FRONT_POWER_MUTE_VOICE | OPENRAC_FRONT_POWER_BAN
                           | OPENRAC_FRONT_POWER_RENAME;

        for (std::size_t n = 0; n < blocked.size(); ++n) {
            blocked[n] = person(300 + n, OPENRAC_FRONT_BLOCKED, "Blocked");
        }
        for (std::size_t n = 0; n < servers.size(); ++n) {
            servers[n].key = 10 + n;
            servers[n].flags = n == 0 ? OPENRAC_FRONT_SERVER_HERE : OPENRAC_FRONT_SERVER_FAVOURITE;
            servers[n].capacity = 64;
            put(servers[n].name, "Server " + std::to_string(n));
            put(servers[n].about,
                "A server for everyone, with a rather long description that has to be cut or "
                "wrapped.");
        }
        for (std::size_t n = 0; n < games.size(); ++n) {
            games[n].key = 500 + n;
            games[n].flags = n == 1 ? OPENRAC_FRONT_GAME_LOCKED : 0;
            games[n].mode = static_cast<int>(n % 3);
            games[n].players = static_cast<int>(n % 8) + 1;
            games[n].most = 8;
            games[n].seated = 2;
            put(games[n].name,
                n == 2 ? "A game with the longest name that anyone would ever give to a game"
                       : "Game");
            put(games[n].host, "Host");
            put(games[n].map_name, "Metropolis");
            put(games[n].mode_name, "Capture the Flag");
            put(games[n].people[0], "One");
            put(games[n].people[1], "Two");
        }
        for (std::size_t n = 0; n < rooms.size(); ++n) {
            rooms[n].id = static_cast<std::int32_t>(n + 1);
            rooms[n].here = n == 0;
            put(rooms[n].name, "Room");
        }
        for (std::size_t n = 0; n < lines.size(); ++n) {
            lines[n].id = n + 1;
            lines[n].kind = static_cast<int>(n % 5);
            put(lines[n].name, "Speaker");
            put(lines[n].text,
                "A line of chat that is long enough to need a second row on every width of the "
                "picture, or a third.");
        }
        for (std::size_t n = 0; n < options.size(); ++n) {
            options[n].id = static_cast<int>(n + 1);
            options[n].kind = static_cast<int>(n % 6);
            options[n].page = static_cast<int>(n % 3);
            options[n].enabled = 1;
            options[n].step = 0.1f;
            options[n].most = 20;
            put(options[n].label, "OPTION " + std::to_string(n));
            put(options[n].value, "Value");
            put(options[n].help, "What this option does.");
        }
        for (std::size_t n = 0; n < filters.size(); ++n) {
            filters[n] = options[n];
            filters[n].kind =
                n % 2 == 0 ? OPENRAC_FRONT_OPTION_CHOICE : OPENRAC_FRONT_OPTION_TOGGLE;
        }
        for (std::size_t n = 0; n < facts.size(); ++n) {
            facts[n].page = static_cast<int>(n % 3);
            put(facts[n].label, "Fact");
            put(facts[n].value, n % 7 == 0 ? "" : "123");
        }
        for (std::size_t n = 0; n < ranks.size(); ++n) {
            ranks[n].key = 700 + n;
            ranks[n].place = static_cast<int>(n + 1);
            put(ranks[n].name, "Ranked");
            put(ranks[n].score, "1200");
        }
        for (std::size_t n = 0; n < results.size(); ++n) {
            results[n].person = people[n];
            results[n].team = static_cast<int>(n % 2);
            results[n].won = results[n].team == 0;

            for (auto& cell : results[n].cells) {
                put(cell, "12");
            }
        }

        for (std::size_t n = 0; n < terms.size(); ++n) {
            put(terms[n].label, n < 2 ? "Time limit" : "Vehicles are on");
            put(terms[n].value, n < 2 ? "20 minutes" : "");
        }

        put(state.goal, "Take the nodes on the way to the enemy's base, then destroy its core.");
        state.terms = terms.data();
        state.term_count = static_cast<int>(terms.size());
        state.weapon_count = 8;
        state.weapons_on = 0x5B;

        for (int n = 0; n < state.weapon_count; ++n) {
            state.weapon_pictures[n] = 0x124 + n;
        }

        state.friends = friends.data();
        state.friend_count = static_cast<int>(friends.size());
        state.servers = servers.data();
        state.server_count = static_cast<int>(servers.size());
        state.games = games.data();
        state.game_count = static_cast<int>(games.size());
        state.filters = filters.data();
        state.filter_count = static_cast<int>(filters.size());
        state.rooms = rooms.data();
        state.room_count = static_cast<int>(rooms.size());
        state.people = people.data();
        state.people_count = static_cast<int>(people.size());
        state.recent = people.data();
        state.recent_count = 4;
        state.blocked = blocked.data();
        state.blocked_count = static_cast<int>(blocked.size());
        state.clan = friends.data();
        state.clan_count = 6;
        put(state.clan_name, "The Clan");
        put(state.clan_tag, "CLAN");
        put(state.clan_message, "Matches on Friday.");
        state.clan_leader = 1;
        state.lines = lines.data();
        state.line_count = static_cast<int>(lines.size());
        state.create = state.settings = options.data();
        state.create_count = state.setting_count = static_cast<int>(options.size());
        state.create_pages = state.setting_pages = state.fact_pages = pages.data();
        state.create_page_count = state.setting_page_count = state.fact_page_count = 3;
        state.facts = facts.data();
        state.fact_count = static_cast<int>(facts.size());
        state.ranks = ranks.data();
        state.rank_count = static_cast<int>(ranks.size());
        state.boards = boards.data();
        state.board_count = static_cast<int>(boards.size());
        state.results = results.data();
        state.result_count = static_cast<int>(results.size());
        state.result_heads[0] = "KILLS";
        state.result_heads[1] = "DEATHS";
        state.result_heads[2] = "NODES";
        state.skins = skins.data();
        state.skin_ids = skin_ids.data();
        state.skin_count = static_cast<int>(skins.size());
        state.reasons = reasons.data();
        state.reason_count = static_cast<int>(reasons.size());
        state.result_icons = 1;
        put(state.create_map, "Outpost X12");
        put(state.create_mode, "Deathmatch");
        state.quick[0] = "Ready?";
        state.quick[1] = "Good game";

        openrac_front_match& match = state.match;
        match.host = match.can_start = match.can_ready = match.team_play = 1;
        match.teams = 2;
        match.players = match.most = 8;
        match.countdown = -1;
        put(match.name, "A room");
        put(match.map_name, "Hoven Gorge");
        put(match.mode_name, "Siege");
        put(match.team_names[0], "Blue");
        put(match.team_names[1], "Red");
    }
};

// ---- A server's pages ----

// Returns the description `json`, which has to be a good one.
openrac::mpui::Description described(std::string_view json) {
    auto description = openrac::mpui::parse_description(json);

    if (!description) {
        std::printf("%s\n", description.error().message.c_str());
        CHECK(false);
        return {};
    }

    return *std::move(description);
}

constexpr std::string_view kEventPage = R"({"schema":3,"revision":1,"hide":["stats","quick_match"],
    "show":"event","screens":[
    {"id":"event","title":"Siege night","help":"Tonight.","on":["online","staging"],"items":[
      {"kind":"text","label":"Starts at eight","look":"heading"},
      {"kind":"choice","key":"map","label":"MAP","choices":["A","B","C"],"value":1,
       "action":"server:vote","help":"The next map."},
      {"kind":"toggle","key":"call","label":"CALL ME","action":"server:call"},
      {"kind":"number","key":"bolts","label":"BOLTS","low":0,"high":100,"step":10,"value":50,
       "action":"server:bet"},
      {"kind":"input","key":"team","label":"TEAM","most":12,"action":"server:team"},
      {"kind":"table","columns":[{"label":"WHO","width":60},{"width":40,"align":"right"}],
       "rows":[["Nick","12"],["Clank","9"]],"action":"server:who"},
      {"kind":"button","label":"RULES","action":"open:rules"},
      {"kind":"button","label":"GO","action":"game:find"}]},
    {"id":"rules","title":"Rules","items":[
      {"kind":"text","label":"Be kind","colour":"#7AE68C","align":"centre"},
      {"kind":"button","label":"OK","action":"back"}]}]})";

// The same page where nothing opens by itself.
std::string quiet_page() {
    std::string page(kEventPage);
    const std::string_view show = R"("show":"event",)";
    page.erase(page.find(show), show.size());

    return page;
}

// A page longer than any picture, with the longest texts it may hold.
std::string long_page() {
    const std::string words(40, 'W');
    std::string items = R"({"kind":"text","label":")" + words + words + words + "\"}";

    for (int n = 0; n < 40; ++n) {
        items += R"(,{"kind":"text","label":"Read this first","look":"small"})";
    }

    items += R"(,{"kind":"button","label":"WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW","action":"back",
        "help":"Leaves. WWWWWWWWWWWWWWWWWWWWWWWWWWWWWW WWWWWWWWWWWWWWWWWWWWWWWW WWWWWWWWWWWWWWWWWWWWWWWWW"})";

    return R"({"schema":3,"revision":9,"screens":[{"id":"long","title":")" + words
           + R"(","on":["online","find","create","lobby","staging","results"],"items":[)" + items
           + "]}]}";
}

// ---- Driving it ----

struct Session {
    World world;
    Recorder canvas;
    Front front;

    explicit Session(float width = kWideWidth) : canvas(width) {}

    // Draws a frame with `presses`, then lets them go for one.
    void press(std::uint32_t presses) {
        Input input;
        input.presses = input.held = presses;
        frame(input);
        frame();
    }

    // Opens `screen`; for a page of the server's the `longest`, or a short one.
    void open(int screen, bool longest = true) {
        if (screen == OPENRAC_FRONT_PAGE) {
            front.describe(described(longest ? long_page() : quiet_page()));
            front.open_page(0);
        } else {
            front.open(screen);
        }
    }

    void frame(const Input& input = {}) {
        canvas.start();
        front.frame(canvas, world.state, input);
        CHECK(canvas.broken == 0);
        CHECK(!canvas.clipped());
    }

    // Presses and lets go of the pointer at `place`.
    void click(Point place) {
        Input input;
        input.has_pointer = input.pointer_moved = true;
        input.pointer = place;
        frame(input);
        input.pointer_moved = false;
        input.pointer_down = input.pointer_pressed = true;
        frame(input);
        input.pointer_down = input.pointer_pressed = false;
        input.pointer_released = true;
        frame(input);
        frame();
    }

    // Returns the first waiting command of `kind`, and drops all of them.
    openrac_front_command find(int kind) {
        openrac_front_command found{};
        openrac_front_command next;

        while (front.take(next)) {
            if (next.kind == kind && found.kind == 0) {
                found = next;
            }
        }

        return found;
    }

    void drop() { find(OPENRAC_FRONT_DO_NOTHING); }
};

// The screens follow the game's stage, and the player's own place in the menu survives a match.
void test_the_screen_follows_the_stage() {
    Session session;
    session.world.state.stage = OPENRAC_FRONT_STAGE_NONE;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_CLOSED);
    CHECK(session.canvas.lines.empty());

    session.world.state.stage = OPENRAC_FRONT_STAGE_MENU;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_ONLINE);
    CHECK(session.find(OPENRAC_FRONT_DO_OPENED).id == OPENRAC_FRONT_ONLINE);

    session.front.open(OPENRAC_FRONT_FIND);
    session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_STAGING);
    session.world.state.stage = OPENRAC_FRONT_STAGE_LOADING;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_MAP_LOADS);
    session.world.state.stage = OPENRAC_FRONT_STAGE_RESULTS;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_RESULTS);
    session.world.state.stage = OPENRAC_FRONT_STAGE_MENU;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_FIND);

    // A created game is not waiting to be created again.
    session.front.open(OPENRAC_FRONT_CREATE);
    session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
    session.frame();
    session.world.state.stage = OPENRAC_FRONT_STAGE_MENU;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_FIND);
}

// Back closes one screen at a time and leaves online play only from the online menu.
void test_back() {
    Session session;
    session.frame();
    session.front.open(OPENRAC_FRONT_FRIENDS);
    session.frame();
    session.drop();
    session.press(PRESS_BACK);
    CHECK(session.front.screen() == OPENRAC_FRONT_ONLINE);
    CHECK(session.find(OPENRAC_FRONT_DO_LEAVE_ONLINE).kind == 0);
    session.press(PRESS_BACK);
    CHECK(session.find(OPENRAC_FRONT_DO_LEAVE_ONLINE).kind == OPENRAC_FRONT_DO_LEAVE_ONLINE);
}

// A room is left only after a yes, and the question starts on "NO".
void test_leaving_a_room_is_asked() {
    Session session;
    session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
    session.frame();
    session.press(PRESS_BACK);
    CHECK(session.canvas.shows("Do you want to leave this game?"));
    session.press(PRESS_ACCEPT);
    CHECK(!session.front.popup_open());
    CHECK(session.find(OPENRAC_FRONT_DO_LEAVE_GAME).kind == 0);

    session.press(PRESS_BACK);
    session.press(PRESS_LEFT);
    session.press(PRESS_ACCEPT);
    CHECK(session.find(OPENRAC_FRONT_DO_LEAVE_GAME).kind == OPENRAC_FRONT_DO_LEAVE_GAME);
}

// The game's message covers the screen until it is answered, once.
void test_a_notice_is_answered_once() {
    Session session;
    openrac_front_notice& notice = session.world.state.notice;
    notice.id = 7;
    notice.kind = OPENRAC_FRONT_NOTICE_ERROR;
    put(notice.title, "GAME FULL");
    put(notice.text, "This game has no free seat.");
    put(notice.accept, "OK");
    session.frame();
    session.frame();
    CHECK(session.canvas.shows("This game has no free seat."));
    session.drop();
    session.press(PRESS_ACCEPT);
    const openrac_front_command answer = session.find(OPENRAC_FRONT_DO_ANSWER_NOTICE);
    CHECK(answer.id == 7 && answer.value == 1);
    // The game takes a few frames to drop the message: a second press must not answer it again.
    session.press(PRESS_ACCEPT);
    CHECK(!session.canvas.shows("This game has no free seat."));
    CHECK(session.find(OPENRAC_FRONT_DO_ANSWER_NOTICE).kind == 0);

    // A question answered with Back is a no.
    notice.id = 8;
    put(notice.cancel, "NO");
    session.frame();
    session.press(PRESS_BACK);
    const openrac_front_command no = session.find(OPENRAC_FRONT_DO_ANSWER_NOTICE);
    CHECK(no.id == 8 && no.kind == OPENRAC_FRONT_DO_ANSWER_NOTICE && no.value == 0);
}

// A wait without buttons takes no press, and nothing below it does either.
void test_a_wait_blocks_the_screen() {
    Session session;
    session.world.state.notice.id = 3;
    session.world.state.notice.kind = OPENRAC_FRONT_NOTICE_BUSY;
    put(session.world.state.notice.text, "Joining the game");
    session.frame();
    session.frame();
    session.drop();
    session.press(PRESS_ACCEPT);
    session.press(PRESS_BACK);
    openrac_front_command left;
    CHECK(!session.front.take(left));
    CHECK(session.front.screen() == OPENRAC_FRONT_ONLINE);
}

// The microphone opens while the button is held, closes with it, and only where talking works.
void test_push_to_talk() {
    Session session;
    session.frame();
    session.drop();
    Input held;
    held.held = PRESS_L2;
    session.frame(held);
    session.frame(held);
    openrac_front_command command;
    CHECK(
        session.front.take(command) && command.kind == OPENRAC_FRONT_DO_TALK && command.value == 1
    );
    CHECK(!session.front.take(command));
    session.world.state.can_talk = 0;
    session.frame(held);
    CHECK(
        session.front.take(command) && command.kind == OPENRAC_FRONT_DO_TALK && command.value == 0
    );
}

// With voice chat switched off the talk button offers to switch it on, where people talk.
void test_the_talk_button_turns_voice_on() {
    Session session;
    session.world.state.can_talk = 0;
    session.world.state.voice_off = 1;
    session.frame();
    session.press(PRESS_L2);
    CHECK(!session.front.popup_open());
    session.front.open(OPENRAC_FRONT_LOBBY);
    session.frame();
    CHECK(session.canvas.shows("TURN ON VOICE") && !session.canvas.shows("HOLD TO TALK"));
    session.press(PRESS_L2);
    CHECK(session.canvas.shows("Voice chat is off."));
    session.drop();
    session.press(PRESS_LEFT);
    session.press(PRESS_ACCEPT);
    CHECK(session.find(OPENRAC_FRONT_DO_VOICE_ON).kind == OPENRAC_FRONT_DO_VOICE_ON);
    CHECK(!session.front.popup_open());
}

// A prompt names a key, and that key makes the press the prompt stands for.
void test_the_keyboards_keys() {
    for (std::size_t n = 0; n < kMenuKeys.size(); ++n) {
        CHECK(key_press(kMenuKeys[n].usage) == kMenuKeys[n].press);

        for (std::size_t other = 0; other < n; ++other) {
            CHECK(kMenuKeys[other].usage != kMenuKeys[n].usage);
        }
    }
    for (const std::uint32_t press :
         {PRESS_ACCEPT,
          PRESS_BACK,
          PRESS_SQUARE,
          PRESS_CIRCLE,
          PRESS_L1,
          PRESS_R1,
          PRESS_L2,
          PRESS_R2,
          PRESS_START,
          PRESS_SELECT,
          PRESS_CHAT}) {
        CHECK(*key_name(press) != 0);
    }

    CHECK(key_press(0x3A) == 0);
}

// Holding L2 to talk leaves the chat where it is; R2 then looks back and returns to the newest.
void test_talking_leaves_the_chat() {
    Session session;
    std::vector<openrac_front_line> lines(80);

    for (std::size_t n = 0; n < lines.size(); ++n) {
        lines[n].id = n + 1;
        put(lines[n].name, "Nova");
        put(lines[n].text, "A line of chat");
    }

    session.world.state.lines = lines.data();
    session.world.state.line_count = static_cast<int>(lines.size());
    session.world.state.can_talk = 1;
    session.frame();
    session.front.open(OPENRAC_FRONT_LOBBY);
    session.frame();
    session.frame();
    session.press(PRESS_L2);
    CHECK(session.front.memory().chat_scroll == 0.0f);
    session.press(PRESS_R2);
    CHECK(session.front.memory().chat_scroll > 0.0f);

    for (int n = 0; n < 40 && session.front.memory().chat_scroll > 0.0f; ++n) {
        session.press(PRESS_R2);
    }

    CHECK(session.front.memory().chat_scroll == 0.0f);
}

// At 4:3 the chat is a popup: with a keyboard the chat key opens it ready to type in.
void test_the_chat_key_starts_typing() {
    for (const int stage : {OPENRAC_FRONT_STAGE_ROOM, OPENRAC_FRONT_STAGE_RESULTS}) {
        Session session(kNarrowWidth);
        session.world.state.stage = stage;
        session.world.state.can_chat = 1;
        session.frame();
        Input input;
        input.device = Device::KEYBOARD;
        input.has_keyboard = true;
        input.presses = input.held = PRESS_CHAT;
        session.frame(input);
        input.presses = input.held = 0;
        session.frame(input);
        CHECK(session.front.editing());
        input.typed = "hi";
        session.frame(input);
        CHECK(session.front.memory().draft == "hi");
    }

    // A pad opens it to choose from.
    Session session(kNarrowWidth);
    session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
    session.world.state.can_chat = 1;
    session.frame();
    session.press(PRESS_CHAT);
    CHECK(!session.front.editing());
}

// The map's name and the mode's never lie over each other.
void test_a_maps_two_names() {
    Session session(kNarrowWidth);
    put(session.world.state.create_map, "Bakisi Isles");
    put(session.world.state.create_mode, "Capture the Flag");
    session.frame();
    session.front.open(OPENRAC_FRONT_CREATE);
    session.frame();
    const auto& lines = session.canvas.lines;
    const auto map = std::ranges::find(lines, "Bakisi Isles", &Recorder::Line::text);
    const auto mode = std::ranges::find(lines, "Capture the Flag", &Recorder::Line::text);
    CHECK(map != lines.end() && mode != lines.end());
    CHECK(map->at.x + map->wide <= mode->at.x || std::abs(map->at.y - mode->at.y) > 10.0f);
}

// Opens the card of the person `n` of the room.
void open_card(Session& session, std::size_t n) {
    session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
    session.frame();
    session.front.show_person(session.world.people[n]);
    session.frame();
    session.frame();
    session.drop();
}

// The long version of a player's own build stands beside its label, not over it.
void test_a_long_version_keeps_its_label() {
    Session session;
    put(session.world.people[3].version, "v2.0 (c4606f6, custom)");
    open_card(session, 3);
    float label_end = 0.0f, value_start = 0.0f;

    for (const Recorder::Line& line : session.canvas.lines) {
        if (line.text == "Version") {
            label_end = line.at.x + line.wide;
        } else if (line.text.starts_with("v2.0")) {
            value_start = line.at.x;
        }
    }

    CHECK(label_end > 0.0f && value_start > label_end);
}

// An admin's powers show only on whom they work, and none is used without a second step.
void test_an_admins_powers() {
    Session session;
    open_card(session, 3);
    CHECK(
        session.canvas.shows("REPORT") && !session.canvas.shows("KICK")
        && !session.canvas.shows("BAN")
    );

    Session admin;
    open_card(admin, 2);
    CHECK(admin.canvas.shows("KICK") && admin.canvas.shows("BAN"));

    // Across to the powers, down through all of them: whatever is chosen asks first.
    for (int n = 0; n < 5; ++n) {
        Session one;
        open_card(one, 2);
        one.press(PRESS_RIGHT);

        for (int down = 0; down < n; ++down) {
            one.press(PRESS_DOWN);
        }

        one.press(PRESS_ACCEPT);
        CHECK(one.find(OPENRAC_FRONT_DO_ADMIN).kind == 0);
        CHECK(one.front.popup_open());
    }
}

// Every admin's act tells the player why, and a length only where the act has one.
void test_an_admins_act_has_a_reason() {
    struct Act {
        int power;
        bool timed;
    };

    for (const bool game_mutes : {false, true}) {
        for (const Act act :
             {Act{OPENRAC_FRONT_POWER_KICK, false},
              Act{OPENRAC_FRONT_POWER_RENAME, false},
              Act{OPENRAC_FRONT_POWER_MUTE_CHAT, !game_mutes},
              Act{OPENRAC_FRONT_POWER_MUTE_VOICE, !game_mutes},
              Act{OPENRAC_FRONT_POWER_BAN, true}}) {
            Session session;
            session.world.state.game_mutes = game_mutes ? 1 : 0;
            open_card(session, 2);
            session.front.close_popup();
            session.front.memory().power = act.power;
            session.front.memory().minutes = 1;
            session.front.show(Popup::PENALTY);
            session.frame();
            session.frame();
            CHECK(session.canvas.shows("Cheating"));
            CHECK(session.canvas.shows("1 hour") == act.timed);
            session.drop();
            session.press(PRESS_RIGHT);

            for (int n = 0; n < (act.timed ? 3 : 2); ++n) {
                session.press(PRESS_DOWN);
            }

            session.press(PRESS_ACCEPT);
            const openrac_front_command sent = session.find(OPENRAC_FRONT_DO_ADMIN);
            CHECK(sent.id == act.power && sent.key == session.world.people[2].key);
            CHECK(std::string_view(sent.text) == "Spam");
            CHECK(sent.value == (act.timed ? 60 : 0));
            CHECK(!session.front.popup_open());
        }
    }
}

// A moderator's bans end within a week, and the card says who is one.
void test_a_moderator_bans_for_a_week_at_most() {
    Session session;
    session.world.state.penalty_limit = 10'080;
    session.world.people[2].flags |= OPENRAC_FRONT_MODERATOR;
    open_card(session, 2);
    CHECK(session.canvas.shows("Moderator"));
    session.front.close_popup();
    session.front.memory().power = OPENRAC_FRONT_POWER_BAN;
    session.front.memory().minutes = 5;  // For ever, left over from a time as an admin.
    session.front.show(Popup::PENALTY);
    session.frame();
    session.frame();
    CHECK(session.canvas.shows("1 week"));
    session.press(PRESS_DOWN);
    session.drop();
    session.press(PRESS_RIGHT);
    session.frame();
    CHECK(session.canvas.shows("10 minutes"));
    session.press(PRESS_LEFT);
    session.frame();
    CHECK(session.canvas.shows("1 week"));
}

// A player who cannot talk reads why, where the way to talk would stand.
void test_voice_trouble_is_said() {
    for (const int stage : {OPENRAC_FRONT_STAGE_MENU, OPENRAC_FRONT_STAGE_ROOM}) {
        Session session;
        session.world.state.stage = stage;
        session.frame();

        if (stage == OPENRAC_FRONT_STAGE_MENU) {
            session.front.open(OPENRAC_FRONT_LOBBY);
            session.frame();
            CHECK(session.canvas.shows("HOLD TO TALK"));
        }

        put(session.world.state.voice_trouble, "Voice is blocked on this network");
        session.frame();
        CHECK(session.canvas.shows("Voice is blocked on this network"));
        CHECK(!session.canvas.shows("HOLD TO TALK"));
    }
}

// Two players of one name are told apart by their tag, and a card shows its owner's build.
void test_names_carry_their_tag() {
    Session session;
    session.world.friends[0].platform = OPENRAC_FRONT_OTHER_PLATFORM;
    put(session.world.friends[0].platform_name, "FreeBSD");
    session.frame();
    session.front.open(OPENRAC_FRONT_FRIENDS);
    session.frame();
    session.frame();
    CHECK(session.canvas.shows("#7F3A") && session.canvas.shows("FRE"));
    // Compare with the very same row when the player gave no platform name.
    const int named = session.canvas.unknown;
    if (!named) {
        std::fprintf(stderr, "Named platform shows initials without a question mark.\n");
    }
    put(session.world.friends[0].platform_name, "");
    session.frame();
    CHECK(session.canvas.unknown > 0 && session.canvas.unknown >= named);
    CHECK(!session.canvas.shows("FRE"));

    Session card;
    put(card.world.people[3].version, "1.24.0 (9f3a1c2)");
    open_card(card, 3);
    CHECK(card.canvas.shows("1.24.0 (9f3a1c2)"));
}

// The host maps an away session to the loading flag until the same player returns.
void test_away_mark() {
    Session session;
    session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
    session.frame();
    session.frame();
    const int present = session.canvas.hourglasses;
    auto& flags = session.world.people[2].flags;
    flags |= OPENRAC_FRONT_LOADING;
    session.frame();
    CHECK(session.canvas.hourglasses > present && session.canvas.shows("Player3"));
    flags &= ~static_cast<std::uint32_t>(OPENRAC_FRONT_LOADING);
    session.frame();
    CHECK(session.canvas.hourglasses == present && session.canvas.shows("Player3"));
}

// A report stays on its server until the player says otherwise.
void test_a_report_is_shared_only_when_asked() {
    for (const bool share : {false, true}) {
        Session session;
        put(session.world.state.report_issuer, "OpenRAC");
        open_card(session, 3);
        session.front.close_popup();
        session.front.show(Popup::REPORT);
        session.frame();
        session.frame();
        CHECK(session.canvas.shows("ALSO SEND TO OPENRAC"));
        session.drop();
        session.press(PRESS_DOWN);
        session.press(PRESS_ACCEPT);
        session.press(PRESS_DOWN);

        if (share) {
            session.press(PRESS_ACCEPT);
        }

        session.press(PRESS_DOWN);
        session.press(PRESS_DOWN);
        session.press(PRESS_ACCEPT);
        const openrac_front_command sent = session.find(OPENRAC_FRONT_DO_REPORT);
        CHECK(sent.kind == OPENRAC_FRONT_DO_REPORT && sent.id == 1);
        CHECK(sent.value == (share ? 1 : 0));
    }

    // Nobody else to tell: no such choice.
    Session alone;
    open_card(alone, 3);
    alone.front.close_popup();
    alone.front.show(Popup::REPORT);
    alone.frame();
    alone.frame();
    CHECK(!alone.canvas.shows("ALSO SEND TO"));
}

// The picture of a new game's map carries the map's and the mode's name.
void test_a_new_game_names_its_map() {
    Session session;
    session.frame();
    session.front.open(OPENRAC_FRONT_CREATE);
    session.frame();
    session.frame();
    CHECK(session.canvas.shows("Outpost X12") && session.canvas.shows("Deathmatch"));
}

// A text asked for goes out with the command it was asked for.
void test_a_prompt_sends_its_text() {
    Session session;
    session.frame();
    openrac_front_command then{};
    then.kind = OPENRAC_FRONT_DO_WHISPER;
    then.key = 42;
    session.front.ask("WHISPER", "To Player2.", then, false, 5);
    session.frame();
    session.drop();
    Input input;
    input.has_keyboard = true;
    input.device = Device::KEYBOARD;
    session.frame(input);
    CHECK(session.front.editing());
    input.typed = "h\xC3\xA9llo there";  // Cut to five characters, not five bytes.
    session.frame(input);
    input.typed.clear();
    input.edits = EDIT_ENTER;
    session.frame(input);
    const openrac_front_command sent = session.find(OPENRAC_FRONT_DO_WHISPER);
    CHECK(sent.key == 42);
    CHECK(std::string_view(sent.text) == "h\xC3\xA9llo");
    CHECK(!session.front.popup_open() && !session.front.editing());
}

// An invitation can be answered from any screen of the menu, and only once.
void test_an_invitation_is_answered_anywhere() {
    Session session;
    openrac_front_invitation& invitation = session.world.state.invitation;
    invitation.id = 9;
    put(invitation.from, "Nova");
    put(invitation.text, "Hoven Gorge, Siege, 6/8");
    session.frame();
    session.front.open(OPENRAC_FRONT_STATS);
    session.frame();
    session.frame();
    CHECK(session.canvas.shows("Nova invites you"));

    // Back keeps it for later.
    session.press(PRESS_SELECT);
    CHECK(session.front.popup_open());
    session.drop();
    session.press(PRESS_BACK);
    CHECK(!session.front.popup_open() && session.front.screen() == OPENRAC_FRONT_STATS);
    CHECK(session.find(OPENRAC_FRONT_DO_ANSWER_INVITE).kind == 0);
    CHECK(session.canvas.shows("Nova invites you"));

    session.press(PRESS_SELECT);
    session.press(PRESS_RIGHT);
    session.press(PRESS_ACCEPT);
    const openrac_front_command no = session.find(OPENRAC_FRONT_DO_ANSWER_INVITE);
    CHECK(no.kind == OPENRAC_FRONT_DO_ANSWER_INVITE && no.id == 9 && no.value == 0);
    CHECK(!session.front.popup_open() && !session.canvas.shows("Nova invites you"));
    session.press(PRESS_SELECT);
    CHECK(!session.front.popup_open());

    // The online menu answers a new one with a single press.
    invitation.id = 10;
    session.press(PRESS_BACK);
    session.drop();
    session.press(PRESS_R1);
    const openrac_front_command yes = session.find(OPENRAC_FRONT_DO_ANSWER_INVITE);
    CHECK(yes.id == 10 && yes.value == 1);

    // One taken back closes its box.
    invitation.id = 11;
    session.front.open(OPENRAC_FRONT_STATS);
    session.frame();
    session.press(PRESS_SELECT);
    CHECK(session.front.popup_open());
    invitation.id = 0;
    session.frame();
    session.frame();
    CHECK(!session.front.popup_open());
}

// The clan page answers an invitation to a clan by itself, and a clan's list tells members from
// those who were only asked.
void test_the_clan_page() {
    Session session;
    openrac_front_state& state = session.world.state;
    state.social = 1;
    state.clan_name[0] = 0;
    state.clan_count = 0;
    state.invitation.id = 12;
    state.invitation.clan = 1;
    put(state.invitation.from, "Nova");
    put(state.invitation.text, "to the clan Galaxy Rangers");
    session.frame();
    session.front.open(OPENRAC_FRONT_CLAN);
    session.frame();
    CHECK(session.canvas.shows("JOIN CLAN") && session.canvas.shows("DECLINE"));
    session.drop();
    session.press(PRESS_ACCEPT);
    const openrac_front_command yes = session.find(OPENRAC_FRONT_DO_ANSWER_INVITE);
    CHECK(yes.id == 12 && yes.value == 1);
    CHECK(!session.canvas.shows("JOIN CLAN") && session.canvas.shows("NO CLAN YET"));

    // An invitation to a game is not the clan page's.
    state.invitation.id = 13;
    state.invitation.clan = 0;
    session.frame();
    CHECK(!session.canvas.shows("JOIN CLAN"));

    Session clan;
    clan.world.state.clan_count = 3;
    clan.world.friends[2].flags = OPENRAC_FRONT_INVITED | OPENRAC_FRONT_ONLINE_NOW;
    clan.frame();
    clan.front.open(OPENRAC_FRONT_CLAN);
    clan.frame();
    CHECK(clan.canvas.shows("Invited"));
}

// Only the clan's leader hands the clan over or removes a member, and is asked first.
void test_a_leaders_card() {
    for (const int leader : {0, 1}) {
        Session session;
        openrac_front_state& state = session.world.state;
        state.clan_leader = leader;
        session.world.friends[0].flags = OPENRAC_FRONT_IS_FRIEND | OPENRAC_FRONT_ONLINE_NOW;
        session.frame();
        session.front.open(OPENRAC_FRONT_CLAN);
        session.frame();
        session.front.show_person(session.world.friends[0]);
        session.frame();
        session.frame();
        CHECK(session.canvas.shows("MAKE CLAN LEADER") == (leader != 0));
        CHECK(session.canvas.shows("REMOVE FROM CLAN") == (leader != 0));
    }

    // A player outside the clan can be asked in, unless they are blocked.
    for (const std::uint32_t blocked : {0u, static_cast<std::uint32_t>(OPENRAC_FRONT_BLOCKED)}) {
        Session session;
        openrac_front_person& stranger = session.world.friends[0];
        session.world.state.clan_leader = 1;
        session.world.state.clan_count = 0;
        stranger.clan[0] = 0;
        stranger.flags = OPENRAC_FRONT_ONLINE_NOW | blocked;
        session.frame();
        session.front.open(OPENRAC_FRONT_CLAN);
        session.frame();
        session.front.show_person(stranger);
        session.frame();
        session.frame();
        CHECK(session.canvas.shows("INVITE TO CLAN") == (blocked == 0));
    }
}

// The ranking steps through the server's boards, both ways round.
void test_the_ranking_changes_its_board() {
    Session session;
    session.frame();
    session.front.memory().stat_tab = 3;
    session.front.open(OPENRAC_FRONT_STATS);
    session.frame();
    session.frame();
    CHECK(session.canvas.shows("OVERALL") && session.canvas.shows("PLAYER"));
    session.drop();
    session.press(PRESS_LEFT);
    const openrac_front_command last = session.find(OPENRAC_FRONT_DO_RANKS);
    CHECK(last.kind == OPENRAC_FRONT_DO_RANKS && last.id == 4 && last.value == 1);
    session.press(PRESS_RIGHT);
    CHECK(session.find(OPENRAC_FRONT_DO_RANKS).id == 1);
    session.world.state.board = 2;
    session.frame();
    CHECK(session.canvas.shows("CLANS") && !session.canvas.shows("PLAYER"));
}

// A welcome longer than its line slides, and never leaves its own box.
void test_a_long_welcome_slides() {
    Session session(kNarrowWidth);
    std::string text = "Welcome.";

    while (text.size() < 200) {
        text += " Be kind to each other.";
    }

    put(session.world.state.motd, text);
    session.frame();
    const auto place = [&]() {
        for (const Recorder::Line& line : session.canvas.lines) {
            if (line.text.starts_with("Welcome.")) {
                return line.at.x;
            }
        }

        return -10'000.0f;
    };
    const float start = place();
    float least = start;

    for (int n = 0; n < 60 * 40; ++n) {
        session.frame();
        least = std::min(least, place());
    }

    CHECK(start > 0.0f && least < start - 50.0f && least > -10'000.0f);
}

// Under a server's own words stands a line of the game's that the server cannot change.
void test_a_servers_message_asks_for_no_words() {
    constexpr const char* kNote =
        "No server needs your recovery words. Type them only in the launcher.";
    Session session;
    session.frame();
    Point place{};

    for (const Recorder::Line& line : session.canvas.lines) {
        if (line.text.starts_with("Welcome.")) {
            place = line.at;
        }
    }

    session.click(place);
    CHECK(session.front.popup_open());
    session.frame();
    CHECK(session.canvas.shows(kNote));
    session.press(PRESS_BACK);
    session.front.confirm("LEAVE GAME", "Really?", {});
    session.frame();
    CHECK(!session.canvas.shows(kNote));
}

// A text longer than a command's field is cut between whole characters.
void test_a_long_text_is_cut_whole() {
    Session session;
    std::string text = "x";

    while (text.size() < 300) {
        text += "\xC3\xA9";
    }

    session.front.send(OPENRAC_FRONT_DO_SAY, 0, 0, 0, text);
    const openrac_front_command sent = session.find(OPENRAC_FRONT_DO_SAY);
    CHECK(std::string_view(sent.text) == std::string_view(text).substr(0, 255));

    session.front.send(OPENRAC_FRONT_DO_SAY, 0, 0, 0, "x" + text);
    const openrac_front_command cut = session.find(OPENRAC_FRONT_DO_SAY);
    CHECK(std::string_view(cut.text).size() == 254);
}

// LOADING says what the match is about and leaves no way out of it.
// A page opens by itself once, its controls tell the server what was set when it stands still, and
// its buttons lead on.
void test_a_servers_page() {
    Session session;
    session.world.state.stage = OPENRAC_FRONT_STAGE_MENU;
    session.frame();
    session.front.describe(described(kEventPage));
    session.frame();
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_PAGE);
    CHECK(session.canvas.shows("SIEGE NIGHT") && session.canvas.shows("Starts at eight"));
    CHECK(session.canvas.shows("The next map.") && session.canvas.shows("Clank"));
    session.drop();

    // Two steps in a row are one vote, sent when the choice stands still.
    session.press(PRESS_RIGHT);
    session.press(PRESS_RIGHT);
    CHECK(session.find(OPENRAC_FRONT_DO_SERVER).kind == 0);

    for (int n = 0; n < 60; ++n) {
        session.frame();
    }

    openrac_front_command sent = session.find(OPENRAC_FRONT_DO_SERVER);
    CHECK(std::string_view(sent.name) == "vote" && sent.value == 0);
    CHECK(session.canvas.shows("A"));

    // A switch, then a button: the switch goes first.
    session.press(PRESS_DOWN);
    session.press(PRESS_ACCEPT);
    session.press(PRESS_DOWN);
    session.press(PRESS_LEFT);

    for (int n = 0; n < 4; ++n) {
        session.press(PRESS_DOWN);
    }

    session.press(PRESS_UP);
    session.press(PRESS_ACCEPT);
    session.frame();
    std::vector<std::string> names;
    int bet = 0;
    int who = -1;
    openrac_front_command each;

    while (session.front.take(each)) {
        if (each.kind == OPENRAC_FRONT_DO_SERVER) {
            names.emplace_back(each.name);
            bet = names.back() == "bet" ? each.value : bet;
            who = names.back() == "who" ? each.value : who;
        }
    }

    CHECK((names == std::vector<std::string>{"call", "bet", "who"}));
    CHECK(bet == 40 && who == 1);

    // The rules open over the page, and both ways back lead to it.
    session.press(PRESS_DOWN);
    session.press(PRESS_ACCEPT);
    session.frame();
    CHECK(session.canvas.shows("RULES") && session.canvas.shows("Be kind"));
    session.press(PRESS_ACCEPT);
    session.frame();
    CHECK(session.canvas.shows("SIEGE NIGHT"));
    session.press(PRESS_DOWN);
    session.press(PRESS_ACCEPT);
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_FIND);
    session.press(PRESS_BACK);
    session.press(PRESS_BACK);
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_ONLINE);

    // The menu offers the page and leaves out what the server hides.
    CHECK(session.canvas.shows("SIEGE NIGHT") && session.canvas.shows("FIND GAME"));
    CHECK(!session.canvas.shows("STATS") && !session.canvas.shows("QUICK MATCH"));

    // The same revision again opens nothing; the next one does.
    session.front.describe(described(kEventPage));
    session.frame();
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_ONLINE);
    std::string next(kEventPage);
    next.replace(next.find("\"revision\":1"), 12, "\"revision\":2");
    session.front.describe(described(next));
    session.frame();
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_PAGE);

    // A page that is gone from the next description closes.
    session.front.describe(described(R"({"schema":3,"revision":3})"));
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_ONLINE);
}

// A new description shows its own values, and leaves the player's where it gives none. So a server
// can send everyone in a room the same page.
void test_a_page_keeps_what_the_player_set() {
    const auto page = [](std::string_view vote, std::string_view votes) {
        return described(
            R"({"schema":3,"show":"v","screens":[{"id":"v","title":"V","items":[
              {"kind":"choice","key":"map","label":"MAP","choices":["Red","Blue"],)"
            + std::string(vote) + R"("action":"server:vote"},
              {"kind":"text","label":")"
            + std::string(votes) + R"( votes"}]}]})"
        );
    };
    Session session;
    session.world.state.stage = OPENRAC_FRONT_STAGE_MENU;
    session.frame();
    session.front.describe(page("", "no"));
    session.frame();
    session.frame();
    session.press(PRESS_RIGHT);

    for (int n = 0; n < 60; ++n) {
        session.frame();
    }

    CHECK(session.find(OPENRAC_FRONT_DO_SERVER).value == 1);
    session.front.describe(page("", "two"));
    session.frame();
    CHECK(session.canvas.shows("Blue") && session.canvas.shows("two votes"));
    session.front.describe(page(R"("value":0,)", "three"));
    session.frame();
    CHECK(session.canvas.shows("Red") && session.canvas.shows("three votes"));
}

// What is typed goes with its action, and the page shows it.
void test_a_servers_page_takes_text() {
    Session session;
    session.world.state.stage = OPENRAC_FRONT_STAGE_MENU;
    session.frame();
    session.front.describe(described(R"({"schema":3,"show":"form","screens":[
        {"id":"form","title":"Form","items":[
          {"kind":"input","key":"team","label":"TEAM","most":12,"action":"server:team"}]}]})"));
    session.frame();
    session.frame();
    session.press(PRESS_ACCEPT);
    session.frame();
    CHECK(session.canvas.shows("Never type a password"));
    Input typing;
    typing.typed = "Fireflies";
    typing.has_keyboard = true;
    session.frame(typing);
    typing = {};
    typing.edits = EDIT_ENTER;
    session.frame(typing);
    session.frame();
    const openrac_front_command sent = session.find(OPENRAC_FRONT_DO_SERVER);
    CHECK(std::string_view(sent.name) == "team");
    CHECK(std::string_view(sent.text) == "Fireflies");
    CHECK(session.canvas.shows("Fireflies"));
}

// A room offers its page on Select, and the page goes when the match starts.
void test_a_servers_page_in_a_room() {
    Session session;
    session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
    session.front.describe(described(quiet_page()));
    session.frame();
    session.press(PRESS_SELECT);
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_PAGE);
    session.world.state.stage = OPENRAC_FRONT_STAGE_LOADING;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_MAP_LOADS);

    // The buttons an older description adds to the game's own screens are a page too.
    session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
    session.front.describe(described(R"({"schema":1,"screens":[
        {"id":"staging","columns":[{"field":"name","width":100}],"items":[
          {"kind":"table","key":"players","action":"game:select"},
          {"kind":"button","label":"READY UP","action":"game:ready"}]}]})"));
    session.world.state.match.can_ready = 1;
    session.frame();
    session.press(PRESS_SELECT);
    session.frame();
    CHECK(session.canvas.shows("READY UP"));
    session.drop();
    session.press(PRESS_ACCEPT);
    CHECK(session.find(OPENRAC_FRONT_DO_READY).kind != 0);
}

void test_loading() {
    for (const float width : {kNarrowWidth, kWideWidth}) {
        Session session(width);
        session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
        session.frame();
        session.world.state.stage = OPENRAC_FRONT_STAGE_LOADING;
        session.frame();
        CHECK(session.canvas.shows("Hoven Gorge"));
        CHECK(session.canvas.shows("Time limit"));
        CHECK(session.canvas.shows("20 minutes"));
        CHECK(session.canvas.shows("Vehicles are on"));
        session.drop();

        for (int press = 0; press < 21; ++press) {
            session.press(1u << press);
            CHECK(session.front.screen() == OPENRAC_FRONT_MAP_LOADS);
            CHECK(!session.front.popup_open());
        }

        // The room comes back when the match does not start after all.
        session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
        session.frame();
        CHECK(session.front.screen() == OPENRAC_FRONT_STAGING);
    }
}

// ---- Local play ----

// Makes `world` a local game on this console with `players` of its two seats taken.
void make_local(World& world, int players) {
    static constexpr std::array<const char*, 2> kProfiles{"WWWWWWWWWWWWWWW", "Second"};

    openrac_front_state& state = world.state;
    const int stage = state.stage;
    const openrac_front_state full = state;

    // Only what the disc's local play knows is told.
    state = {};
    state.stage = stage;
    state.local = 1;
    state.create = full.create;
    state.create_count = full.create_count;
    state.create_pages = full.create_pages;
    state.create_page_count = full.create_page_count;
    state.skins = full.skins;
    state.skin_ids = full.skin_ids;
    state.skin_count = full.skin_count;
    state.results = full.results;
    state.result_count = 2;
    state.result_heads[0] = "KILLS";
    state.profiles = kProfiles.data();
    state.profile_count = static_cast<int>(kProfiles.size());
    state.people = full.people;
    state.people_count = players;
    state.match.host = state.match.can_start = 1;
    state.match.players = players;
    state.match.most = 2;
    state.match.team_play = 1;
    state.match.teams = 8;
    put(state.match.name, "Local Play");

    for (int n = 0; n < players; ++n) {
        openrac_front_person& person = world.people[static_cast<std::size_t>(n)];

        person.flags = OPENRAC_FRONT_SELF | OPENRAC_FRONT_READY;
        person.flags |= n == 1 ? OPENRAC_FRONT_SECOND_SEAT : 0;
        person.platform = OPENRAC_FRONT_NO_CARD;
        person.profile = -1;
    }
}

// Local play stands on CREATE GAME, and what needs a server is not offered.
void test_local_play() {
    Session session(kWideWidth);
    openrac_front_state& state = session.world.state;

    make_local(session.world, 1);
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_CREATE);
    session.drop();
    session.press(PRESS_CIRCLE);
    CHECK(session.find(OPENRAC_FRONT_DO_CREATE_GAME).kind == OPENRAC_FRONT_DO_CREATE_GAME);

    state.stage = OPENRAC_FRONT_STAGE_ROOM;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_STAGING);
    session.frame();
    CHECK(session.canvas.shows("START GAME"));
    CHECK(session.canvas.shows("A second player can join"));
    CHECK(!session.canvas.shows("INVITE PLAYER"));
    CHECK(!session.canvas.shows("CHAT"));
    CHECK(!session.canvas.shows("Host:"));

    // The game asks itself whether to leave.
    session.drop();
    session.press(PRESS_BACK);
    CHECK(!session.front.popup_open());
    CHECK(session.find(OPENRAC_FRONT_DO_LEAVE_GAME).kind == OPENRAC_FRONT_DO_LEAVE_GAME);

    state.stage = OPENRAC_FRONT_STAGE_RESULTS;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_RESULTS);
    session.drop();
    session.press(PRESS_CIRCLE);
    CHECK(session.find(OPENRAC_FRONT_DO_LEAVE_GAME).kind == OPENRAC_FRONT_DO_LEAVE_GAME);

    state.stage = OPENRAC_FRONT_STAGE_MENU;
    session.frame();
    CHECK(session.front.screen() == OPENRAC_FRONT_CREATE);
    session.drop();
    session.press(PRESS_BACK);
    CHECK(session.find(OPENRAC_FRONT_DO_LEAVE_ONLINE).kind == OPENRAC_FRONT_DO_LEAVE_ONLINE);
}

// The first player opens their profile from the room's commands and takes one, or none.
void test_a_local_profile() {
    Session session;

    session.world.state.stage = OPENRAC_FRONT_STAGE_ROOM;
    make_local(session.world, 2);
    session.frame();
    session.press(PRESS_DOWN);
    session.press(PRESS_DOWN);
    session.press(PRESS_ACCEPT);
    session.frame();
    CHECK(session.front.popup_open());
    CHECK(session.canvas.shows("No profile"));
    session.drop();
    session.press(PRESS_DOWN);
    session.press(PRESS_ACCEPT);

    const openrac_front_command taken = session.find(OPENRAC_FRONT_DO_PROFILE);

    CHECK(taken.kind == OPENRAC_FRONT_DO_PROFILE);
    CHECK(taken.id == 0);
    CHECK(taken.value == 0);
}

// The console's language numbers go from 1, English, to this one, Italian.
constexpr int kLanguages = 5;

// Returns the lines of the last frame that leave the picture, and names them.
int lines_outside(const Session& session, int screen) {
    const float width = session.canvas.width();
    int outside = 0;

    for (const Recorder::Line& line : session.canvas.lines) {
        // What a clip cuts off is not on the picture.
        const float left = line.clip ? std::max(line.at.x, line.clip->x) : line.at.x;
        const float right = line.clip ? std::min(line.at.x + line.wide, line.clip->x + line.clip->w)
                                      : line.at.x + line.wide;

        if (left >= -1.0f && right <= width + 1.0f && line.at.y >= -1.0f
            && line.at.y <= kPictureHeight) {
            continue;
        }

        ++outside;
        std::fprintf(
            stderr,
            "  screen %d, %.0f wide: \"%s\" at %.0f, %.0f, %.0f wide\n",
            screen,
            width,
            line.text.c_str(),
            line.at.x,
            line.at.y,
            line.wide
        );
    }

    return outside;
}

// Draws `screen` until it stands still: `full` with every list filled, or with nothing in it.
void draw_screen(float width, int screen, bool full) {
    Session session(width);

    // Nothing has come from the server yet.
    if (!full) {
        session.world.state = {};
        session.world.state.stage = OPENRAC_FRONT_STAGE_MENU;
    }

    session.frame();
    session.open(screen, full);

    for (int n = 0; n < 40; ++n) {
        session.frame();
    }

    CHECK(session.front.screen() == screen);
    CHECK(!session.canvas.lines.empty());
    CHECK(lines_outside(session, screen) == 0);
}

// Every screen draws on both widths in each of the game's languages, with everything and with
// nothing to show, inside the picture.
void test_every_screen_draws() {
    for (int language = 1; language <= kLanguages; ++language) {
        openrac_say_in(language);

        for (const float width : {kNarrowWidth, kWideWidth}) {
            for (int screen = OPENRAC_FRONT_ONLINE; screen < OPENRAC_FRONT_SCREENS; ++screen) {
                for (const bool full : {false, true}) {
                    draw_screen(width, screen, full);
                }
            }
        }
    }

    openrac_say_in(1);
}

// Local play's screens and popups stay inside the picture in every language too.
void test_every_local_screen_draws() {
    for (int language = 1; language <= kLanguages; ++language) {
        openrac_say_in(language);

        for (const float width : {kNarrowWidth, kWideWidth}) {
            for (const int stage :
                 {OPENRAC_FRONT_STAGE_MENU,
                  OPENRAC_FRONT_STAGE_ROOM,
                  OPENRAC_FRONT_STAGE_RESULTS}) {
                for (const Popup popup : {Popup::PICKER, Popup::PROFILE}) {
                    Session session(width);

                    session.world.state.stage = stage;
                    make_local(session.world, 1);
                    session.frame();
                    CHECK(lines_outside(session, session.front.screen()) == 0);

                    if (stage == OPENRAC_FRONT_STAGE_ROOM) {
                        session.front.show(popup);
                    }

                    for (int n = 0; n < 40; ++n) {
                        session.frame();
                    }

                    CHECK(session.canvas.broken == 0);
                    CHECK(lines_outside(session, session.front.screen()) == 0);
                }
            }
        }
    }

    openrac_say_in(1);
}

// ---- A server's rules ----

constexpr const char* kPrivacy = "The operator sees your IP address.";

// A list of `points` rules on one line, as a server sends them.
std::string long_rules(int points) {
    std::string out;

    for (int n = 1; n <= points; ++n) {
        out += (n > 1 ? " " : "") + std::to_string(n) + ". Rule number " + std::to_string(n)
               + " of 2. and more, which is long enough to need a second row on most pictures.";
    }

    return out;
}

// Shows rules `id` with `text`, as the game does while a player is on the way in.
void show_rules(openrac_front_state& state, std::uint32_t id, const char* text) {
    openrac_front_rules& rules = state.rules;

    rules = {};
    rules.id = id;
    rules.state = OPENRAC_FRONT_RULES_READY;
    rules.rules = text;
    rules.privacy = kPrivacy;
    put(rules.server, "Metropolis Nights");
    put(rules.address, "play.example.org:7770");
}

// Lets the box stand long enough for its buttons to answer.
void settle(Session& session) {
    Input idle;

    idle.seconds = 0.4f;

    for (int n = 0; n < 3; ++n) {
        session.frame(idle);
    }
}

// Returns the answer given to the rules on show, -1 for none.
int rules_answer(Session& session, std::uint32_t id) {
    const openrac_front_command command = session.find(OPENRAC_FRONT_DO_ANSWER_RULES);

    return command.kind == OPENRAC_FRONT_DO_ANSWER_RULES && command.id == static_cast<int>(id)
               ? command.value
               : -1;
}

// Clicks on the text `label` of the last frame.
void click_on(Session& session, std::string_view label) {
    Input mouse;

    mouse.device = Device::KEYBOARD;
    mouse.has_pointer = true;

    for (const Recorder::Line& line : session.canvas.lines) {
        if (line.text == label) {
            mouse.pointer = {line.at.x + line.wide * 0.5f, line.at.y + 6.0f};
            // The hint at the bottom may have the same word.
            break;
        }
    }

    CHECK(mouse.pointer.x > 0.0f);
    session.frame(mouse);
    mouse.pointer_pressed = mouse.pointer_down = true;
    session.frame(mouse);
    mouse.pointer_pressed = mouse.pointer_down = false;
    mouse.pointer_released = true;
    session.frame(mouse);
}

// One press accepts, but not one made for the screen before; the answer is given once.
void test_rules_are_accepted_once() {
    Session session;

    session.frame();
    show_rules(session.world.state, 5, "Be kind.");
    session.drop();
    session.press(PRESS_ACCEPT);
    session.press(PRESS_ACCEPT);
    CHECK(rules_answer(session, 5) == -1);
    settle(session);
    CHECK(session.canvas.shows("Metropolis Nights") && session.canvas.shows("Be kind."));
    CHECK(session.canvas.shows(kPrivacy) && session.canvas.shows("play.example.org:7770"));
    CHECK(session.canvas.shows("OpenRAC does not run this server."));
    session.press(PRESS_ACCEPT);
    CHECK(rules_answer(session, 5) == 1);
    session.press(PRESS_ACCEPT);
    CHECK(rules_answer(session, 5) == -1 && !session.canvas.shows("Be kind."));

    // The next question is a new one. Back says no.
    show_rules(session.world.state, 6, "Be kind.");
    session.world.state.rules.changed = session.world.state.rules.official = 1;
    settle(session);
    CHECK(session.canvas.shows("The rules changed since you accepted them."));
    CHECK(!session.canvas.shows("OpenRAC does not run this server."));
    CHECK(!session.canvas.shows("play.example.org:7770"));
    session.press(PRESS_BACK);
    CHECK(rules_answer(session, 6) == 0);
    CHECK(session.front.screen() == OPENRAC_FRONT_ONLINE);

    // The pad goes to the other button, the mouse clicks either.
    show_rules(session.world.state, 7, "Be kind.");
    settle(session);
    session.press(PRESS_RIGHT);
    session.press(PRESS_ACCEPT);
    CHECK(rules_answer(session, 7) == 0);
    show_rules(session.world.state, 8, "Be kind.");
    settle(session);
    click_on(session, "ACCEPT");
    CHECK(rules_answer(session, 8) == 1);
    show_rules(session.world.state, 9, "Be kind.");
    settle(session);
    click_on(session, "CANCEL");
    CHECK(rules_answer(session, 9) == 0);
}

// Nothing can be accepted that is not there to read.
void test_rules_that_are_not_there() {
    Session session;

    session.frame();
    show_rules(session.world.state, 5, "");
    session.world.state.rules.state = OPENRAC_FRONT_RULES_LOADING;
    settle(session);
    CHECK(session.canvas.shows("Reading the server's rules..."));
    CHECK(!session.canvas.shows("ACCEPT"));
    session.world.state.rules.state = OPENRAC_FRONT_RULES_FAILED;
    settle(session);
    CHECK(!session.canvas.shows("ACCEPT") && session.canvas.shows("RETRY"));
    session.press(PRESS_ACCEPT);
    CHECK(rules_answer(session, 5) == 1);

    // The way out is open while they load.
    show_rules(session.world.state, 6, "");
    session.world.state.rules.state = OPENRAC_FRONT_RULES_LOADING;
    settle(session);
    session.press(PRESS_ACCEPT);
    CHECK(rules_answer(session, 6) == 0);

    // Rules read again have nothing to accept.
    show_rules(session.world.state, 7, "Be kind.");
    session.world.state.rules.review = 1;
    settle(session);
    CHECK(!session.canvas.shows("ACCEPT") && session.canvas.shows("CLOSE"));
    session.press(PRESS_BACK);
    CHECK(rules_answer(session, 7) == 0);
}

// Long rules are read to their end with the pad, the keyboard's keys, the wheel and a finger.
void test_long_rules_scroll() {
    const std::string text = long_rules(12);

    for (const float width : {kNarrowWidth, kWideWidth}) {
        const auto open = [&](Session& session, std::uint32_t id) {
            show_rules(session.world.state, id, text.c_str());
            settle(session);
            CHECK(session.canvas.shows("1. Rule number 1 of 2. and more"));
            CHECK(!session.canvas.shows(kPrivacy) && session.canvas.shows("READ ON"));
        };
        const auto read_to_end = [&](Session& session, const Input& input, int most) {
            int tries = 0;

            for (; tries < most && !session.canvas.shows(kPrivacy); ++tries) {
                session.frame(input);
                session.frame();
            }

            CHECK(tries > 0 && tries < most);
        };

        Session session(width);

        session.frame();
        std::uint32_t id = 1;

        for (const std::uint32_t press : {PRESS_DOWN, PRESS_R1, PRESS_PAGE_DOWN, PRESS_END}) {
            Input input;

            input.presses = press;
            input.seconds = 0.4f;
            open(session, id);
            read_to_end(session, input, 60);
            // The buttons are there all the time.
            CHECK(session.canvas.shows("ACCEPT"));
            session.press(PRESS_ACCEPT);
            CHECK(rules_answer(session, id) == 1);
            ++id;
        }

        const Point middle{width * 0.5f, kPictureHeight * 0.5f};
        Input wheel;

        wheel.device = Device::KEYBOARD;
        wheel.has_pointer = true;
        wheel.pointer = middle;
        wheel.wheel = -1.0f;
        wheel.seconds = 0.4f;
        open(session, id);
        read_to_end(session, wheel, 60);
        ++id;

        open(session, id);
        Input finger;

        finger.device = Device::TOUCH;
        finger.has_pointer = finger.touch = finger.pointer_down = finger.pointer_pressed = true;
        finger.pointer = {middle.x, middle.y + 60.0f};
        finger.seconds = 0.4f;
        session.frame(finger);
        finger.pointer_pressed = false;
        finger.pointer_moved = true;

        for (int n = 0; n < 60 && !session.canvas.shows(kPrivacy); ++n) {
            finger.pointer.y -= 20.0f;
            session.frame(finger);
        }

        CHECK(session.canvas.shows(kPrivacy));
        CHECK(rules_answer(session, id) == -1);
    }
}

// Before the first login there are no menus: the rules stand alone, and nothing is left of them.
void test_rules_before_the_menus() {
    Session session;

    session.world.state = {};
    show_rules(session.world.state, 5, "Be kind.");
    settle(session);
    CHECK(session.canvas.shows("Be kind.") && session.canvas.shows("ONLINE PLAY"));
    CHECK(session.front.screen() == OPENRAC_FRONT_CLOSED);
    session.press(PRESS_ACCEPT);
    CHECK(rules_answer(session, 5) == 1);
    session.world.state.rules = {};
    session.frame();
    CHECK(session.canvas.lines.empty());
}

// Any text fits its box in every language and on both widths, whatever the server wrote.
void test_every_rules_box_draws() {
    const std::string list = long_rules(14);
    const std::string word(1000, 'W');
    const std::array<const char*, 5> texts{"x", list.c_str(), word.c_str(), "1. 2. 3.", "2. 1. "};

    for (int language = 1; language <= kLanguages; ++language) {
        openrac_say_in(language);

        for (const float width : {kNarrowWidth, kWideWidth}) {
            for (const char* text : texts) {
                for (int look = 0; look < 16; ++look) {
                    Session session(width);

                    session.frame();
                    show_rules(session.world.state, 5, text);
                    openrac_front_rules& rules = session.world.state.rules;

                    rules.state = look % 4 == 3 ? OPENRAC_FRONT_RULES_READY : look % 4;
                    rules.changed = rules.locked = look / 4 % 2;
                    rules.review = look / 8;
                    put(rules.server, look % 2 == 0 ? "" : "A server with quite a long name, 32");
                    put(rules.address, std::string(253, 'a') + ":65535");
                    settle(session);
                    CHECK(lines_outside(session, -1) == 0);
                    CHECK(!session.canvas.clipped() && session.canvas.broken == 0);
                }
            }
        }
    }

    openrac_say_in(1);
}

// The list of servers ends with the row that adds one, and only a server of the player's goes.
void test_a_players_own_servers() {
    Session session;

    session.world.state.server_count = 2;
    session.world.servers[0].flags = OPENRAC_FRONT_SERVER_OFFICIAL;
    session.world.servers[1].flags = OPENRAC_FRONT_SERVER_OWN;
    session.frame();
    session.open(OPENRAC_FRONT_SERVERS);
    settle(session);
    CHECK(session.canvas.shows("RULES") && session.canvas.shows("Add a server..."));
    // The hub's servers and the player's own each stand under their heading, which takes no
    // selection.
    CHECK(session.canvas.shows("OFFICIAL") && session.canvas.shows("YOUR SERVERS"));
    session.press(PRESS_START);
    CHECK(session.find(OPENRAC_FRONT_DO_SHOW_RULES).key == session.world.servers[0].key);
    session.press(PRESS_DOWN);
    session.press(PRESS_START);
    session.frame();
    CHECK(session.find(OPENRAC_FRONT_DO_REMOVE_SERVER).kind == 0);
    CHECK(session.canvas.shows("off your list?"));
    session.press(PRESS_LEFT);
    session.press(PRESS_ACCEPT);
    CHECK(session.find(OPENRAC_FRONT_DO_REMOVE_SERVER).key == session.world.servers[1].key);
    session.frame();
    session.press(PRESS_DOWN);
    session.press(PRESS_ACCEPT);
    session.frame();
    Input typed;

    typed.typed = "play.example.org";
    typed.has_keyboard = true;
    session.frame(typed);
    typed.typed.clear();
    typed.edits = EDIT_ENTER;
    session.frame(typed);
    const openrac_front_command add = session.find(OPENRAC_FRONT_DO_ADD_SERVER);

    CHECK(add.kind == OPENRAC_FRONT_DO_ADD_SERVER);
    CHECK(std::string_view(add.text) == "play.example.org");

    // With no server at all the row is still there.
    session.world.state.server_count = 0;
    session.frame();
    session.press(PRESS_ACCEPT);
    session.frame();
    CHECK(session.canvas.shows("ADD A SERVER"));
}

// Fills every text of `world` a player or a server chooses to its last byte.
void lengthen(World& world) {
    const auto fill = []<std::size_t N>(char (&field)[N]) {
        put(field, std::string(N - 1, 'W'));
    };
    const auto person = [&fill](openrac_front_person& each) {
        fill(each.name);
        fill(each.tag);
        fill(each.clan);
        fill(each.where);
        fill(each.skin_name);
        each.ping = 999;
    };
    std::ranges::for_each(world.friends, person);
    std::ranges::for_each(world.people, person);
    person(world.state.me);

    for (openrac_front_server& server : world.servers) {
        fill(server.name);
        fill(server.region);
        fill(server.offers);
        fill(server.about);
        server.players = server.capacity = 99999;
    }
    for (openrac_front_game& game : world.games) {
        fill(game.name);
        fill(game.host);
        fill(game.map_name);
        fill(game.mode_name);
        fill(game.rules);
        fill(game.reason);
    }
    for (openrac_front_room& room : world.rooms) {
        fill(room.name);
        room.players = 99999;
    }
    for (openrac_front_option& option : world.options) {
        fill(option.label);
        fill(option.value);
        fill(option.help);
    }
    for (openrac_front_fact& fact : world.facts) {
        fill(fact.label);
        fill(fact.value);
    }
    for (openrac_front_result& result : world.results) {
        person(result.person);
    }

    openrac_front_state& state = world.state;
    fill(state.clan_name);
    fill(state.clan_tag);
    fill(state.voice_trouble);
    fill(state.match.name);
    fill(state.match.map_name);
    fill(state.match.mode_name);
    fill(state.match.rules);
    fill(state.match.host_name);

    for (auto& name : state.match.team_names) {
        fill(name);
    }
}

// Returns whether two texts of the last frame print over each other, or one leaves the picture.
bool collides(const Recorder& canvas) {
    std::vector<Area> texts;

    // Every text follows its own shadow.
    for (std::size_t n = 1; n < canvas.lines.size(); n += 2) {
        const Recorder::Line& line = canvas.lines[n];
        Area box{line.at.x, line.at.y, line.wide, 10.0f};

        if (line.clip) {
            box = intersect(box, *line.clip);
        }
        if (box.w > 0.0f && box.h > 0.0f) {
            texts.push_back(box);
        }
    }

    for (std::size_t n = 0; n < texts.size(); ++n) {
        if (texts[n].x < 0.0f || texts[n].right() > canvas.width()) {
            return true;
        }
        for (std::size_t m = n + 1; m < texts.size(); ++m) {
            const Area both = intersect(texts[n], texts[m]);

            if (both.w > 1.0f && both.h > 1.0f) {
                return true;
            }
        }
    }

    return false;
}

// Long names keep out of each other's way on every screen.
void test_long_texts_stay_apart() {
    for (const float width : {kNarrowWidth, kWideWidth}) {
        for (int screen = OPENRAC_FRONT_ONLINE; screen < OPENRAC_FRONT_SCREENS; ++screen) {
            if (screen == OPENRAC_FRONT_PAGE) {
                continue;
            }

            Session session(width);
            lengthen(session.world);
            session.world.state.stage =
                screen == OPENRAC_FRONT_STAGING   ? OPENRAC_FRONT_STAGE_ROOM
                : screen == OPENRAC_FRONT_LOADING ? OPENRAC_FRONT_STAGE_LOADING
                : screen == OPENRAC_FRONT_RESULTS ? OPENRAC_FRONT_STAGE_RESULTS
                                                  : OPENRAC_FRONT_STAGE_MENU;
            session.frame();

            if (session.world.state.stage == OPENRAC_FRONT_STAGE_MENU) {
                session.open(screen);
            }

            settle(session);
            CHECK(!collides(session.canvas));
        }
    }
}

// Rows that scroll end at the foot of their list, none of them cut in half.
void test_scrolled_rows_are_whole() {
    Session session;

    session.frame();
    session.open(OPENRAC_FRONT_SERVERS);
    settle(session);

    for (std::size_t n = 1; n < session.canvas.lines.size(); n += 2) {
        const Recorder::Line& line = session.canvas.lines[n];

        // The row after the last one is drawn too, wholly outside.
        if (line.clip && line.at.y < line.clip->bottom()) {
            CHECK(line.at.y >= line.clip->y);
            CHECK(line.at.y + theme::kSmall <= line.clip->bottom() + 1.0f);
        }
    }
}

// Keep all lists long enough to expose the thumb, even on the widest screen.
struct LongLists {
    std::array<openrac_front_person, 24> people{};
    std::array<openrac_front_result, 24> results{};
    std::array<openrac_front_server, 24> servers{};

    explicit LongLists(World& world) {
        for (std::size_t n = 0; n < people.size(); ++n) {
            people[n] = World::person(n + 1, OPENRAC_FRONT_ONLINE_NOW, "P" + std::to_string(n));
            people[n].team = static_cast<int>(n % 2);
            people[n].slot = static_cast<int>(n);
            results[n].person = people[n];
            results[n].team = people[n].team;
            servers[n] = world.servers.front();
            servers[n].key = n + 1;
        }
        for (auto& option : world.options) {
            option.page = 0;
        }
        for (auto& fact : world.facts) {
            fact.page = 0;
        }
        auto& state = world.state;
        state.friends = state.people = state.clan = people.data();
        state.results = results.data();
        state.servers = servers.data();
        state.friend_count = state.clan_count = state.people_count =
            static_cast<int>(people.size());
        state.match.players = state.match.most = state.people_count;
        state.result_count = state.server_count = state.people_count;
    }
};

// Move the mouse onto the old selection after pad navigation, then leave it still under the pad.
void switch_devices(Session& session) {
    const Area first = session.canvas.focus;
    CHECK(first.w > 0);
    const Point middle{first.middle_x(), first.middle_y()};
    Input pad;
    pad.seconds = 0.4f;
    pad.presses = pad.held = PRESS_DOWN;
    pad.has_pointer = true;
    pad.pointer = middle;
    session.frame(pad);
    Input idle;
    idle.seconds = pad.seconds;
    session.frame(idle);
    const Area second = session.canvas.focus;
    CHECK(second.w > 0 && !second.contains(middle));
    Input mouse = idle;
    mouse.has_pointer = mouse.pointer_moved = true;
    mouse.device = Device::KEYBOARD;
    mouse.pointer = middle;
    session.frame(mouse);
    CHECK(session.canvas.focus.contains(middle));
    session.frame(pad);
    session.frame(idle);
    CHECK(session.canvas.focus.contains({second.middle_x(), second.middle_y()}));
    session.frame(mouse);
    CHECK(session.canvas.focus.contains(middle));
}

// Turn the wheel over the list, drag its thumb down and back, and release outside the list.
void scroll_and_drag(Session& session) {
    const Area start = session.canvas.thumb;
    CHECK(start.h > 0);
    Input mouse;
    mouse.seconds = 0.4f;
    mouse.device = Device::KEYBOARD;
    mouse.has_pointer = true;
    mouse.pointer = {start.middle_x(), start.middle_y()};
    mouse.wheel = -1;
    session.frame(mouse);
    const Area rolled = session.canvas.thumb;
    CHECK(rolled.y > start.y);
    mouse.wheel = 0;
    mouse.pointer.y = rolled.middle_y();
    mouse.pointer_down = mouse.pointer_pressed = true;
    session.frame(mouse);
    mouse.pointer_pressed = false;
    mouse.pointer_moved = true;
    mouse.pointer.y = kPictureHeight;
    session.frame(mouse);
    CHECK(session.canvas.thumb.y > rolled.y);
    mouse.pointer.y = 0;
    session.frame(mouse);
    CHECK(std::abs(session.canvas.thumb.y - start.y) < 1);
    mouse.pointer_released = true;
    mouse.pointer_down = false;
    session.frame(mouse);
    mouse.pointer_released = false;
    mouse.pointer.y = kPictureHeight;
    session.frame(mouse);
    CHECK(std::abs(session.canvas.thumb.y - start.y) < 1);
    CHECK(!session.front.popup_open());
}

// The host translates a right button press to Back without setting the left button bits.
void right_click(Session& session, int screen) {
    CHECK(session.front.screen() == screen);
    session.drop();
    Input right;
    right.device = Device::KEYBOARD;
    right.has_pointer = true;
    right.pointer = {session.canvas.focus.middle_x(), session.canvas.focus.middle_y()};
    right.presses = PRESS_BACK;
    session.frame(right);
    session.frame();
    if (screen == OPENRAC_FRONT_ONLINE) {
        CHECK(session.find(OPENRAC_FRONT_DO_LEAVE_ONLINE).kind == OPENRAC_FRONT_DO_LEAVE_ONLINE);
    } else if (screen == OPENRAC_FRONT_STAGING) {
        CHECK(
            session.front.popup_open() && session.canvas.shows("Do you want to leave this game?")
        );
        CHECK(session.find(OPENRAC_FRONT_DO_LEAVE_GAME).kind == 0);
    } else if (screen == OPENRAC_FRONT_RESULTS) {
        CHECK(session.find(OPENRAC_FRONT_DO_LEAVE_GAME).kind == OPENRAC_FRONT_DO_LEAVE_GAME);
    } else {
        CHECK(session.front.screen() == OPENRAC_FRONT_ONLINE);
        CHECK(!session.front.popup_open());
    }
}

// A left click chooses the row on release, exactly once.
void click_row(Session& session) {
    Input mouse;
    mouse.device = Device::KEYBOARD;
    mouse.has_pointer = true;
    mouse.pointer = {session.canvas.focus.middle_x(), session.canvas.focus.middle_y()};
    mouse.pointer_pressed = mouse.pointer_down = true;
    session.front.take_sounds();
    session.frame(mouse);
    CHECK(!(session.front.take_sounds() & SOUND_SELECT));
    mouse.pointer_pressed = mouse.pointer_down = false;
    mouse.pointer_released = true;
    session.frame(mouse);
    CHECK(session.front.take_sounds() & SOUND_SELECT);
    session.frame();
    CHECK(!(session.front.take_sounds() & SOUND_SELECT));
}

// Let the opening transition settle before reading the selected control.
void open_for_pointer(Session& session, int screen) {
    session.frame();
    session.open(screen);
    Input idle;
    idle.seconds = 0.4f;
    session.frame(idle);
    session.frame(idle);
    session.frame(idle);
    // The lobby starts in its chat field. Square moves to the player list.
    if (screen == OPENRAC_FRONT_LOBBY) {
        session.press(PRESS_SQUARE);
        session.frame(idle);
    }
}

// Every screen handles the same sequence with the actual list and focus geometry it draws.
void test_pointer_on_each_screen() {
    for (const float width : {kNarrowWidth, kWideWidth}) {
        for (int screen = OPENRAC_FRONT_ONLINE; screen < OPENRAC_FRONT_SCREENS; ++screen) {
            if (screen == OPENRAC_FRONT_MAP_LOADS) {
                continue;  // nothing to point at
            }

            Session session(width);
            const LongLists lists(session.world);
            open_for_pointer(session, screen);
            switch_devices(session);
            scroll_and_drag(session);
            right_click(session, screen);
            Session click(width);
            open_for_pointer(click, screen);
            click_row(click);
        }
    }
}

// A page that does not fit is read to its end with the arrows, and its texts stay in the picture.
void test_a_long_page_scrolls() {
    for (const float width : {kNarrowWidth, kWideWidth}) {
        Session session(width);
        session.world.state.stage = OPENRAC_FRONT_STAGE_MENU;
        session.frame();
        session.front.describe(described(long_page()));
        session.front.open_page(0);
        session.frame();
        const std::string_view help = "Leaves.";
        CHECK(!session.canvas.shows(help));
        int presses = 0;

        // The button at the end tells what it does once it is selected.
        while (presses < 100 && !session.canvas.shows(help)) {
            session.press(PRESS_DOWN);
            ++presses;
        }

        CHECK(presses > 40 && presses < 60);
        session.press(PRESS_ACCEPT);
        session.frame();
        CHECK(session.front.screen() == OPENRAC_FRONT_ONLINE);
    }
}

// No order of presses, clicks and typed text breaks it, while lists change under the player.
void test_any_order_of_presses() {
    std::mt19937 random(20'261'222);
    const std::string rules = long_rules(9);

    for (const float width : {kNarrowWidth, kWideWidth}) {
        Session session(width);
        openrac_front_state& state = session.world.state;
        const openrac_front_state whole = state;
        std::array<int, OPENRAC_FRONT_SCREENS> visits{};

        for (int n = 0; n < 30'000; ++n) {
            Input input;
            const auto roll = random() % 100;

            if (roll < 60) {
                input.presses = input.held = 1u << (random() % 21);
            } else if (roll < 70) {
                input.has_pointer = input.pointer_down = true;
                input.touch = roll < 65;
                input.pointer_pressed = roll % 2 == 0;
                input.pointer_released = !input.pointer_pressed;
                input.pointer =
                    {static_cast<float>(random() % 900) - 50.0f,
                     static_cast<float>(random() % 500) - 20.0f};
                input.wheel = static_cast<float>(random() % 7) - 3.0f;
            } else if (roll < 75) {
                input.typed = "ab\xC3\xA9 ";
                input.edits = 1u << (random() % 11);
                input.has_keyboard = true;
            }
            if (roll == 80) {
                session.open(static_cast<int>(random() % OPENRAC_FRONT_SCREENS));
            } else if (roll == 81) {
                state.stage = static_cast<int>(random() % 4) + 1;
                state.local = static_cast<int>(random() % 5 == 0);
            } else if (roll == 82) {
                state.notice.id = random() % 5;
                state.notice.kind = static_cast<int>(random() % 6);
                put(state.notice.accept, "OK");
            } else if (roll == 83) {
                // The lists shrink, down to nothing, and come back.
                state.game_count = static_cast<int>(random() % 41);
                state.people_count = static_cast<int>(random() % 9);
                state.friend_count = static_cast<int>(random() % 13);
                state.server_count = static_cast<int>(random() % 10);
                state.line_count = static_cast<int>(random() % 61);
                state.create_count = static_cast<int>(random() % 25);
                state.result_count = static_cast<int>(random() % 9);
                state.term_count = static_cast<int>(random() % 10);
            } else if (roll == 84) {
                const int stage = state.stage;
                state = whole;
                state.stage = stage;
            } else if (roll == 85) {
                session.front.describe(described(random() % 2 == 0 ? long_page() : quiet_page()));
            } else if (roll == 86) {
                session.front.forget_description();
            } else if (roll == 87) {
                show_rules(
                    state, random() % 3 == 0 ? 0 : static_cast<std::uint32_t>(n), rules.c_str()
                );
                state.rules.state = static_cast<int>(random() % 3);
                state.rules.review = static_cast<int>(random() % 2);
            }

            input.device = static_cast<Device>(random() % 4);
            session.frame(input);
            ++visits[static_cast<std::size_t>(session.front.screen())];
            openrac_front_command command;

            while (session.front.take(command)) {
                CHECK(
                    command.kind > OPENRAC_FRONT_DO_NOTHING
                    && command.kind <= OPENRAC_FRONT_DO_SERVER
                );
            }
        }

        for (int screen = OPENRAC_FRONT_ONLINE; screen < OPENRAC_FRONT_SCREENS; ++screen) {
            CHECK(visits[static_cast<std::size_t>(screen)] > 0);
        }
    }
}

}  // namespace

int main() {
    test_the_screen_follows_the_stage();
    test_back();
    test_leaving_a_room_is_asked();
    test_a_notice_is_answered_once();
    test_a_wait_blocks_the_screen();
    test_push_to_talk();
    test_the_talk_button_turns_voice_on();
    test_the_keyboards_keys();
    test_talking_leaves_the_chat();
    test_the_chat_key_starts_typing();
    test_a_maps_two_names();
    test_a_long_version_keeps_its_label();
    test_an_admins_powers();
    test_an_admins_act_has_a_reason();
    test_a_moderator_bans_for_a_week_at_most();
    test_voice_trouble_is_said();
    test_names_carry_their_tag();
    test_away_mark();
    test_a_report_is_shared_only_when_asked();
    test_a_new_game_names_its_map();
    test_a_prompt_sends_its_text();
    test_an_invitation_is_answered_anywhere();
    test_the_clan_page();
    test_a_leaders_card();
    test_the_ranking_changes_its_board();
    test_a_long_welcome_slides();
    test_a_servers_message_asks_for_no_words();
    test_a_long_text_is_cut_whole();
    test_a_servers_page();
    test_a_page_keeps_what_the_player_set();
    test_a_servers_page_takes_text();
    test_a_servers_page_in_a_room();
    test_a_long_page_scrolls();
    test_loading();
    test_every_screen_draws();
    test_local_play();
    test_a_local_profile();
    test_every_local_screen_draws();
    test_rules_are_accepted_once();
    test_rules_that_are_not_there();
    test_long_rules_scroll();
    test_rules_before_the_menus();
    test_every_rules_box_draws();
    test_a_players_own_servers();
    test_long_texts_stay_apart();
    test_scrolled_rows_are_whole();
    test_pointer_on_each_screen();
    test_any_order_of_presses();

    return openrac::test::result();
}
