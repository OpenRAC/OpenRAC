// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Tests --control (game/common/program/control.h) in the program without a window: the commands
// read from stdin, the tagged answers written to stdout, the runs of ticks and the pad they press.
// The game is a fake play table (tests/control_protocol_stubs/game.c and the functions below).
//
// These tests pin today's behaviour for the refactor of game/common/program (24.2): each expected
// line is what the code writes now, odd parts included (a field read before a JSON error is kept,
// text after the object is ignored, a negative step runs one tick).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "openrac/game_host.h"
#include "program/control.h"
#include "tests/check.h"

namespace {

namespace control = openrac::program::control;

// Pi, as control.cpp writes it.
constexpr double kPi = 3.14159265358979323846;

// What the fake game is doing, and what the commands asked of it.
struct FakeGame {
    int phase = OPENRAC_GAME_PHASE_PLAYING;  // The phase, in level 2; the test changes it.
    int32_t scene = -1;                      // The scene playing, -1 for none.
    float camera_rows[9] = {};               // The rows the last camera command set.
    bool camera_released = false;            // True once a camera command let go.
    float place[3] = {};                     // The place hero_place was last asked for.
    float place_yaw = 0.0f;                  // Its yaw, in radians.
    uint32_t place_flags = 0;                // Its flags.
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the play table's functions carry no pointer (11.4)
FakeGame g_game;

// The fake game's phase, in level 2 for every phase.
int fake_phase(int32_t* level) {
    *level = 2;
    return g_game.phase;
}

// Seven level loads so far.
uint32_t fake_loads() {
    return 7;
}

// The hero at (1, 2, 3), facing 90 degrees, in state 5 with 4 health.
int fake_hero_pose(openrac_game_pose* out) {
    *out = openrac_game_pose{};
    out->position[0] = 1.0f;
    out->position[1] = 2.0f;
    out->position[2] = 3.0f;
    out->rotation[2] = static_cast<float>(kPi / 2.0);
    out->state = 5;
    out->health = 4;

    return 1;
}

// The scene `g_game.scene`, at frame 0.
int32_t fake_scene_playing(int32_t* frame) {
    *frame = 0;
    return g_game.scene;
}

// The camera at the origin, looking along x.
int fake_camera_view(float eye[3], float rows[9]) {
    // The eye is the origin.
    for (int n = 0; n < 3; ++n) {
        eye[n] = 0.0f;
    }

    // The forward row is x; the left and up rows are zero.
    for (int n = 0; n < 9; ++n) {
        rows[n] = n == 0 ? 1.0f : 0.0f;
    }

    return 1;
}

// Three mobys: slot 0 (class 5) at x 10, slot 1 (class 6, hidden) at x 1, slot 2 (class 5,
// dead) at x 3.
int fake_mobys(openrac_game_moby_state* out, int max) {
    const float xs[3] = {10.0f, 1.0f, 3.0f};
    const int32_t classes[3] = {5, 6, 5};
    const uint32_t flags[3] = {0, 0x40, 0x10};
    int count = 0;

    // Each moby takes its row of the three arrays above.
    for (int n = 0; n < 3 && n < max; ++n) {
        out[n] = openrac_game_moby_state{};
        out[n].slot = n;
        out[n].oclass = classes[n];
        out[n].flags = flags[n];
        out[n].position[0] = xs[n];
        ++count;
    }

    return count;
}

// A slot's spawn id is the slot plus 100.
int32_t fake_moby_uid(int32_t slot) {
    return slot + 100;
}

// The triangle record control.cpp reads collision_triangles' output as.
struct Triangle {
    float corners[3][3];  // The three corners, x, y and z each.
    float normal[3];      // The surface's normal.
    uint32_t type;        // The surface bits.
    int32_t moby;         // The moby the triangle belongs to, or -1 for the level's own.
};

// A wall, a floor at z 5 under the origin (normal pointing down, surface bits 0x25) and a floor
// at z 20, above the point asked about.
int fake_collision_triangles(const float* /*lo*/, const float* /*hi*/, void* out, int max) {
    const Triangle all[3] = {
        {{{-1, -1, 0}, {3, -1, 0}, {-1, 3, 0}}, {1, 0, 0}, 0, -1},
        {{{-1, -1, 5}, {3, -1, 5}, {-1, 3, 5}}, {0, 0, -1}, 0x25, -1},
        {{{-1, -1, 20}, {3, -1, 20}, {-1, 3, 20}}, {0, 0, 1}, 0, 7},
    };
    auto* triangles = static_cast<Triangle*>(out);

    // Every triangle fits in the room the test asks for.
    for (int n = 0; n < 3 && n < max; ++n) {
        triangles[n] = all[n];
    }

    return 3;
}

// Keeps the rows asked for, or notes the release.
int fake_camera_set(const float* eye, const float* rows) {
    // A release passes no eye.
    if (eye == nullptr) {
        g_game.camera_released = true;
        return 1;
    }

    // A camera keeps all nine values of its rows.
    for (int n = 0; n < 9; ++n) {
        g_game.camera_rows[n] = rows[n];
    }

    return 1;
}

// Keeps the place asked for and accepts it.
int fake_hero_place(const float position[3], float yaw, uint32_t flags) {
    // The place has three coordinates.
    for (int n = 0; n < 3; ++n) {
        g_game.place[n] = position[n];
    }

    g_game.place_yaw = yaw;
    g_game.place_flags = flags;

    return 1;
}

// Every travel is refused.
int fake_travel(int /*level*/) {
    return 0;
}

// Every scene starts.
int fake_scene_start(int32_t /*scene*/) {
    return 1;
}

// Every line is blocked.
int fake_level_line(const float* /*from*/, const float* /*to*/, int* blocked) {
    *blocked = 1;
    return 1;
}

// The fake play table.
openrac_game_play make_play() {
    openrac_game_play play{};

    play.phase = fake_phase;
    play.loads = fake_loads;
    play.hero_pose = fake_hero_pose;
    play.scene_playing = fake_scene_playing;
    play.camera_view = fake_camera_view;
    play.mobys = fake_mobys;
    play.moby_uid = fake_moby_uid;
    play.collision_triangles = fake_collision_triangles;
    play.camera_set = fake_camera_set;
    play.hero_place = fake_hero_place;
    play.travel = fake_travel;
    play.scene_start = fake_scene_start;
    play.level_line = fake_level_line;

    return play;
}

// The fake play table, which the test installs as the game's.
const openrac_game_play kPlay = make_play();

// The commands, one a line, in the order the tests below read their answers.
const char* const kCommands = R"(not json
[1, 2]
{"id": 22, "cmd": "status",}
{"id": "a\tb", "cmd": "status"} trailing
{"id": 1.5, "cmd": "nope"}

{"id": 3, "cmd": "mobys", "near": [0, 0, 0], "limit": 1}
{"id": 4, "cmd": "mobys", "class": 5}
{"id": 5, "cmd": "ground", "position": [0, 0, 10]}
{"id": 6, "cmd": "camera", "eye": [0, 0, 0], "look_at": [2, 0, 0]}
{"id": 7, "cmd": "camera", "eye": [1, 1, 1], "look_at": [1, 1, 1]}
{"id": 8, "cmd": "camera", "release": true}
{"id": 9, "cmd": "hero_place", "position": [1, 2, 3], "yaw": 90, "ground": true}
{"id": 10, "cmd": "travel", "level": 9}
{"id": 11, "cmd": "travel", "level": 1}
{"id": 12, "cmd": "scene", "number": 3}
{"id": 13, "cmd": "shot", "path": "x.png"}
{"id": 14, "cmd": "review_view"}
{"id": 15, "cmd": "line", "from": [0, 0, 0], "to": [1, 1, 1]}
{"id": 16, "cmd": "step", "ticks": 2, "buttons": 24, "right": [0, 300]}
{"id": 17, "cmd": "wait", "until": "level", "level": 2}
{"id": 18, "cmd": "step", "ticks": -5}
{"id": 19, "cmd": "wait", "until": "scene_end", "skip": true, "max_ticks": 2}
{"id": 20, "cmd": "wait", "until": "scene", "max_ticks": 2}
{"id": 21, "cmd": "quit"}
{"id": 23, "cmd": "status"}
)";

// What the program wrote and saw while the commands ran.
struct Transcript {
    std::vector<std::string> lines;  // The answers, without their tag.

    bool quiet_before_request = false;  // True when a tick before the request wrote nothing.
    bool requested_before = true;       // What requested() said before the request.
    bool requested_after = false;       // What requested() said after it.

    std::uint16_t step_buttons = 0;    // The buttons the two-tick step pressed.
    std::uint8_t step_analog[4] = {};  // The sticks the two-tick step pressed.
    std::uint16_t skip_buttons = 0;    // The buttons the wait for a scene's end pressed.
    std::uint16_t plain_buttons = 0;   // The buttons the wait for a scene pressed.

    bool quitting_before_quit = true;  // What quitting() said before the quit was read.
    bool quitting_after_quit = false;  // What quitting() said after it.
    std::string shot_asked;            // The shot take_shot() gave before any command.
};

// The answers status() gives at tick `tick` with the hero in level 2, no scene playing.
std::string status_at(int tick) {
    return "\"tick\": " + std::to_string(tick)
           + R"(, "phase": "playing", "level": 2, "level_name": "two", "loads": 7, )"
           + R"("hero": {"position": [1, 2, 3], "yaw": 90, "state": 5, "health": 4}, )"
           + R"("scene": null, "camera": {"eye": [0, 0, 0], "forward": [1, 0, 0]})";
}

// Reads a whole file.
std::string read_file(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);

    return {std::istreambuf_iterator<char>(file), {}};
}

// Puts stdin on a file of kCommands and stdout on an empty file, whose path it returns.
std::filesystem::path redirect() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path();
    const std::filesystem::path in = dir / "openrac_control_protocol_in.txt";
    const std::filesystem::path out = dir / "openrac_control_protocol_out.txt";

    std::ofstream(in, std::ios::binary) << kCommands;
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): freopen returns stdin, which the C runtime owns
    CHECK(std::freopen(in.string().c_str(), "r", stdin) != nullptr);
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): freopen returns stdout, which the C runtime owns
    CHECK(std::freopen(out.string().c_str(), "wb", stdout) != nullptr);

    return out;
}

// Checks the control before it is requested, then requests it.
void request(Transcript& t, const std::filesystem::path& out) {
    // Off until requested: a tick does nothing and writes nothing.
    control::tick();
    std::fflush(stdout);
    t.quiet_before_request = read_file(out).empty();
    t.requested_before = control::requested();
    control::request();
    t.requested_after = control::requested();
    t.shot_asked = control::take_shot();
}

// Runs the ticks the commands need, setting the fake game between them, and keeps the pad each
// run pressed.
void run_ticks(Transcript& t) {
    // Tick 1 answers every command up to the two-tick step (id 16), which presses the pad.
    control::tick();
    t.step_buttons = 0xFFFF;
    std::uint8_t analog[4] = {9, 9, 9, 9};

    control::pad(t.step_buttons, analog);
    std::copy(std::begin(analog), std::end(analog), std::begin(t.step_analog));

    // Ticks 2 and 3 end the step; tick 3 also answers the wait already reached (id 17) and starts
    // the one-tick step (id 18).
    control::tick();
    control::tick();

    // Tick 4 ends that step and starts the wait for the scene's end (id 19), which presses Start
    // while a scene plays.
    g_game.phase = OPENRAC_GAME_PHASE_SCENE;
    g_game.scene = 4;
    control::tick();
    t.skip_buttons = 0xFFFF;
    control::pad(t.skip_buttons, analog);

    // Tick 5 goes on waiting; at tick 6 the scene is over, and the wait for a scene (id 20)
    // starts, which presses nothing.
    control::tick();
    g_game.phase = OPENRAC_GAME_PHASE_PLAYING;
    g_game.scene = -1;
    control::tick();
    t.plain_buttons = 0xFFFF;
    control::pad(t.plain_buttons, analog);

    // Tick 7 waits; tick 8 runs out of ticks and reads the quit (id 21), the last one read.
    control::tick();
    t.quitting_before_quit = control::quitting();
    control::tick();
    t.quitting_after_quit = control::quitting();
}

// The answers in what the program wrote to `out`, without their tag.
std::vector<std::string> answers(const std::filesystem::path& out) {
    std::fflush(stdout);
    const std::string text = read_file(out);
    const std::string tag = "@openrac-control ";
    std::vector<std::string> lines;

    // Each answer is a line of its own behind the tag.
    for (std::size_t start = 0; start < text.size();) {
        const std::size_t end = text.find('\n', start);
        const std::string line = text.substr(start, end - start);

        // Only tagged lines are answers.
        if (line.starts_with(tag)) {
            lines.push_back(line.substr(tag.size()));
        }

        start = end == std::string::npos ? text.size() : end + 1;
    }

    return lines;
}

// Runs kCommands through the control's ticks, with stdin and stdout on temporary files, and
// keeps what it wrote and the pad it pressed between ticks.
Transcript run_commands() {
    Transcript t;
    const std::filesystem::path out = redirect();

    openrac_game_play_host = &kPlay;
    request(t, out);
    run_ticks(t);
    t.lines = answers(out);

    return t;
}

// Returns the transcript of one run of the commands, made on the first call.
const Transcript& transcript() {
    static const Transcript t = run_commands();

    return t;
}

// The answer at `index`, or an empty string past the end.
std::string line(std::size_t index) {
    return index < transcript().lines.size() ? transcript().lines[index] : std::string();
}

// A control that was not requested does nothing on a tick, and request() turns it on.
void test_ticks_do_nothing_until_requested() {
    CHECK(transcript().quiet_before_request);
    CHECK(!transcript().requested_before);
    CHECK(transcript().requested_after);
    CHECK(transcript().shot_asked.empty());
}

// The first tick says it is ready and names the game.
void test_the_first_tick_says_ready() {
    CHECK(line(0) == R"({"id": null, "ok": true, "ready": true, "game": "rac1-pal"})");
}

// A line that is not a JSON object is refused, keeping an id read before the error.
void test_a_line_that_is_not_an_object_is_refused() {
    CHECK(line(1) == R"({"id": null, "ok": false, "error": "not a JSON object"})");
    CHECK(line(2) == R"({"id": null, "ok": false, "error": "not a JSON object"})");
    CHECK(line(3) == R"({"id": 22, "ok": false, "error": "not a JSON object"})");
}

// Escapes are read, text after the object is ignored, and a control character in an answer's
// string becomes a space.
void test_escapes_and_trailing_text() {
    CHECK(line(4) == R"({"id": "a b", "ok": true, )" + status_at(1) + "}");
}

// An unknown command is refused with the list of commands; a fractional id is written back.
void test_an_unknown_command_lists_the_commands() {
    CHECK(
        line(5)
        == R"({"id": 1.5, "ok": false, "error": "unknown command nope (status, step, wait, shot, )"
           R"~(mobys, hero_place, travel, scene, camera, review_view, line, ground, quit)"})~"
    );
}

// mobys near a point sorts by distance and counts all before the limit; by class keeps slot order.
void test_mobys_sorts_by_distance_and_filters_by_class() {
    CHECK(
        line(6)
        == R"({"id": 3, "ok": true, "count": 3, "mobys": [{"slot": 1, "spawn_id": 101, )"
           R"("class": 6, "state": 0, "hidden": true, "dead": false, "position": [1, 0, 0], )"
           R"("yaw": 0, "distance": 1}]})"
    );
    CHECK(
        line(7)
        == R"({"id": 4, "ok": true, "count": 2, "mobys": [{"slot": 0, "spawn_id": 100, )"
           R"("class": 5, "state": 0, "hidden": false, "dead": false, "position": [10, 0, 0], )"
           R"("yaw": 0}, {"slot": 2, "spawn_id": 102, "class": 5, "state": 0, "hidden": false, )"
           R"("dead": true, "position": [3, 0, 0], "yaw": 0}]})"
    );
}

// ground finds the highest floor under the point, skipping walls and floors above it, and
// turns a downward normal up.
void test_ground_finds_the_floor_under_the_point() {
    CHECK(
        line(8)
        == R"({"id": 5, "ok": true, "found": true, "position": [0, 0, 5], "normal": [0, 0, 1], )"
           R"("surface": 5, "moby": -1})"
    );
}

// camera turns an eye and a point into forward, left and up rows, refuses one point twice, and
// lets go on release.
void test_camera_sets_rows_and_releases() {
    CHECK(line(9) == R"({"id": 6, "ok": true})");
    const float rows[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};

    // Each row is a unit vector along an axis.
    for (int n = 0; n < 9; ++n) {
        CHECK(g_game.camera_rows[n] == rows[n]);
    }

    CHECK(line(10) == R"({"id": 7, "ok": false, "error": "eye and look_at are the same point"})");
    CHECK(line(11) == R"({"id": 8, "ok": true})");
    CHECK(g_game.camera_released);
}

// hero_place passes the yaw in radians and the ground flag beside the always-set first bit.
void test_hero_place_passes_radians_and_flags() {
    CHECK(
        line(12)
        == R"~({"id": 9, "ok": true, "note": "the hero is there after the next tick (step)"})~"
    );
    CHECK(g_game.place[0] == 1.0f && g_game.place[1] == 2.0f && g_game.place[2] == 3.0f);
    CHECK(g_game.place_yaw == static_cast<float>(90.0 * kPi / 180.0));
    CHECK(g_game.place_flags == (0x1u | 0x2u));
}

// travel refuses a level the game does not have, and reports the game's refusal.
void test_travel_and_scene_answers() {
    CHECK(line(13) == R"({"id": 10, "ok": false, "error": "no such level"})");
    CHECK(line(14) == R"({"id": 11, "ok": false, "error": "refused: not in a level"})");
    CHECK(line(15) == R"({"id": 12, "ok": true, "note": "it starts once the player has control"})");
}

// The program without a window refuses pictures and the review camera.
void test_no_window_refuses_shot_and_review_view() {
    CHECK(
        line(16)
        == R"({"id": 13, "ok": false, "error": "this program has no window (the -states )"
           R"(program): no pictures"})"
    );
    CHECK(
        line(17) == R"({"id": 14, "ok": false, "error": "review_view requires a windowed build"})"
    );
}

// line reports whether the level blocks the segment.
void test_line_reports_blocked() {
    CHECK(line(18) == R"({"id": 15, "ok": true, "blocked": true})");
}

// A step presses its buttons (active low on the pad) and sticks, clamped to a byte; an absent
// stick stays centred.
void test_a_step_presses_buttons_and_sticks() {
    CHECK(transcript().step_buttons == (0xFFFF & ~24));
    CHECK(transcript().step_analog[0] == 0 && transcript().step_analog[1] == 255);
    CHECK(transcript().step_analog[2] == 128 && transcript().step_analog[3] == 128);
}

// A step answers when its ticks have run; a wait already reached answers at once; a negative
// step runs one tick.
void test_steps_and_waits_answer_after_their_ticks() {
    CHECK(line(19) == R"({"id": 16, "ok": true, "ran": 2, )" + status_at(3) + "}");
    CHECK(line(20) == R"({"id": 17, "ok": true, "reached": true, "ran": 0, )" + status_at(3) + "}");
    CHECK(line(21).starts_with(R"({"id": 18, "ok": true, "ran": 1, "tick": 4, "phase": "scene")"));
    CHECK(line(22) == R"({"id": 19, "ok": true, "reached": true, "ran": 2, )" + status_at(6) + "}");
    CHECK(
        line(23) == R"({"id": 20, "ok": true, "reached": false, "ran": 2, )" + status_at(8) + "}"
    );
}

// A wait with skip presses Start while a scene plays; a plain wait presses nothing.
void test_a_skipping_wait_presses_start_in_a_scene() {
    CHECK(transcript().skip_buttons == (0xFFFF & ~0x8));
    CHECK(transcript().plain_buttons == 0xFFFF);
}

// quit answers, and the control is then quitting; nothing after it is read.
void test_quit_ends_the_commands() {
    CHECK(!transcript().quitting_before_quit);
    CHECK(transcript().quitting_after_quit);
    CHECK(line(24) == R"({"id": 21, "ok": true})");
    CHECK(transcript().lines.size() == 25);
}

}  // namespace

int main() {
    test_ticks_do_nothing_until_requested();
    test_the_first_tick_says_ready();
    test_a_line_that_is_not_an_object_is_refused();
    test_escapes_and_trailing_text();
    test_an_unknown_command_lists_the_commands();
    test_mobys_sorts_by_distance_and_filters_by_class();
    test_ground_finds_the_floor_under_the_point();
    test_camera_sets_rows_and_releases();
    test_hero_place_passes_radians_and_flags();
    test_travel_and_scene_answers();
    test_no_window_refuses_shot_and_review_view();
    test_line_reports_blocked();
    test_a_step_presses_buttons_and_sticks();
    test_steps_and_waits_answer_after_their_ticks();
    test_a_skipping_wait_presses_start_in_a_scene();
    test_quit_ends_the_commands();

    return openrac::test::result();
}
