// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The controls files (platform/controls_file.h) and the store that layers them over the defaults
// (game/common/controls_store.h): lines kept, a newer format left alone, the global file under the
// game's, every reset, the move of a settings file's bindings, and a file changed on disk.
// The expected values follow from the file texts each test writes.

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "controls_store.h"
#include "platform/controls_file.h"
#include "platform/players.h"
#include "tests/check.h"

namespace {

namespace fs = std::filesystem;
using openrac::controls::Scope;
using openrac::controls::Store;
using openrac::platform::Button;
using openrac::platform::ControlsFile;
using openrac::platform::Layer;

// Returns the whole text of the file at `path`, or an empty text when it cannot be read.
std::string read_file(const fs::path& path) {
    const std::ifstream in(path);
    std::ostringstream text;

    text << in.rdbuf();
    return text.str();
}

// A change rewrites its own line; comments, unknown keys and the order stay.
void test_lines_are_kept() {
    ControlsFile file = ControlsFile::parse(
        "# mine\nformat = 1\nbind_cross = PadEast\nlauncher_note = keep me\n"
        "bind_cross = PadNorth\n\nbind_l1 = PadMisc1\n"
    );
    CHECK(file.get("bind_cross") == "PadNorth");  // the last line wins, as the settings file's
    file.set("bind_cross", "PadWest");
    CHECK(
        file.text()
        == "# mine\nformat = 1\nlauncher_note = keep me\nbind_cross = PadWest\n\nbind_l1 = "
           "PadMisc1\n"
    );
    CHECK(file.erase("bind_l1"));
    CHECK(!file.erase("bind_l1"));
    CHECK(file.values().size() == 3);
    CHECK(file.erase_prefix("bind_") == 1);
    CHECK(file.get("launcher_note") == "keep me");

    // A new file gets its format line first.
    ControlsFile fresh;

    CHECK(fresh.empty());
    fresh.set("bind_cross", "PadEast");
    CHECK(fresh.format() == openrac::platform::kControlsFormat);
    CHECK(!fresh.empty());
    CHECK(ControlsFile::parse(fresh.text()).get("bind_cross") == "PadEast");
    // Windows' line ends read as any other.
    CHECK(ControlsFile::parse("format = 1\r\nbind_l1 = PadEast\r\n").get("bind_l1") == "PadEast");
}

// A newer build's file is read for what this build knows, and never written.
void test_newer_format_is_read_only() {
    ControlsFile file = ControlsFile::parse("format = 9\nbind_cross = PadEast\nfuture = x\n");

    CHECK(file.read_only());
    CHECK(file.get("bind_cross") == "PadEast");
    const std::string before = file.text();

    file.set("bind_cross", "PadWest");
    CHECK(!file.erase("future"));
    CHECK(file.text() == before);
}

// The game's file over the global one over the defaults, each kind of each control on its own,
// with where each came from; resets put back what was inherited and nothing else.
void test_layers_and_resets(const fs::path& dir) {
    fs::create_directories(dir);
    std::ofstream(dir / "global.ini") << "format = 1\nbind_cross = KeyJ,PadEast\n"
                                         "pad_left_deadzone = 10\nplayer2 = auto\n";
    std::ofstream(dir / "rac1.ini") << "format = 1\nbind_cross = PadNorth\nbind_select = none\n";
    Store store;
    int applied = 0;

    store.open(
        dir, "rac1", [&applied](const Store::PlayerBindings&, const openrac::platform::Players&) {
            ++applied;
        }
    );
    CHECK(applied == 1);

    const auto& cross = store.bindings().of(Button::Cross);

    CHECK(cross.key_count == 1 && cross.keys[0] == SDL_SCANCODE_J);  // the global's key
    CHECK(cross.pad_count == 1 && cross.pad[0].input.value == SDL_GAMEPAD_BUTTON_NORTH);
    const int c = openrac::platform::target_of(Button::Cross);

    CHECK(store.origins().keys[static_cast<std::size_t>(c)] == Layer::Global);
    CHECK(store.origins().pad[static_cast<std::size_t>(c)] == Layer::Game);
    const int sq = openrac::platform::target_of(Button::Square);

    CHECK(store.origins().pad[static_cast<std::size_t>(sq)] == Layer::Default);
    CHECK(store.bindings().of(Button::Select).pad_count == 0);  // unbound in the game
    CHECK(store.bindings().tuning.sticks[0].deadzone == 10);
    CHECK(store.origins().tuning.at("pad_left_deadzone") == Layer::Global);

    // A change is written and applied at once.
    CHECK(store.set(Scope::Game, "bind_r1", "PadMisc1"));
    CHECK(applied == 2);
    CHECK(read_file(dir / "rac1.ini").find("bind_r1 = PadMisc1\n") != std::string::npos);
    CHECK(store.bindings().of(Button::R1).pad[0].input.value == SDL_GAMEPAD_BUTTON_MISC1);

    // One control back to what it inherits.
    CHECK(store.erase(Scope::Game, "bind_cross"));
    CHECK(store.bindings().of(Button::Cross).pad[0].input.value == SDL_GAMEPAD_BUTTON_EAST);

    // The game back to the global controls: its file goes, the global one stays.
    CHECK(store.reset(Scope::Game));
    CHECK(!fs::exists(dir / "rac1.ini"));
    CHECK(store.bindings().of(Button::Select).pad_count == 1);
    CHECK(store.bindings().of(Button::Cross).keys[0] == SDL_SCANCODE_J);

    // The global back to the defaults: its bindings and settings go, the players stay.
    CHECK(store.reset(Scope::Global));
    const std::string global = read_file(dir / "global.ini");

    CHECK(global.find("bind_cross") == std::string::npos);
    CHECK(global.find("pad_left_deadzone") == std::string::npos);
    CHECK(global.find("player2 = auto") != std::string::npos);
    CHECK(store.bindings().of(Button::Cross).keys[0] == SDL_SCANCODE_SPACE);
    CHECK(store.bindings().tuning.sticks[0].deadzone == 0);
}

// A player's own keys (p2.bind_cross) over every player's, kind by kind; the game's keys for every
// player over the global file's for one player; another player's keys not read; each player's
// reset on its own.
void test_players_own_controls(const fs::path& dir) {
    fs::create_directories(dir);
    std::ofstream(dir / "global.ini") << "format = 1\nbind_cross = KeyJ,PadEast\n"
                                         "p2.bind_cross = PadNorth\np2.bind_l1 = PadMisc1\n"
                                         "p2.pad_right_invert_y = 1\n";
    std::ofstream(dir / "rac1.ini") << "format = 1\nbind_l1 = PadLeftPaddle1\n"
                                       "p1.bind_r1 = PadRightPaddle1\n";
    Store store;
    Store::PlayerBindings applied{};

    store.open(
        dir, "rac1", [&applied](const Store::PlayerBindings& b, const openrac::platform::Players&) {
            applied = b;
        }
    );
    const auto pad0 = [&](int player, Button button) {
        return store.bindings(player).of(button).pad[0].input.value;
    };
    // Player 1: every player's Cross, its own R1.
    CHECK(pad0(0, Button::Cross) == SDL_GAMEPAD_BUTTON_EAST);
    CHECK(pad0(0, Button::R1) == SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1);
    CHECK(!store.bindings(0).tuning.sticks[1].invert_y);
    // Player 2: its own Cross, keeping every player's key; its own L1 under the game's for everyone.
    CHECK(pad0(1, Button::Cross) == SDL_GAMEPAD_BUTTON_NORTH);
    CHECK(store.bindings(1).of(Button::Cross).keys[0] == SDL_SCANCODE_J);
    CHECK(pad0(1, Button::L1) == SDL_GAMEPAD_BUTTON_LEFT_PADDLE1);
    CHECK(pad0(1, Button::R1) == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
    CHECK(store.bindings(1).tuning.sticks[1].invert_y);
    const int cross = openrac::platform::target_of(Button::Cross);

    CHECK(store.origins(1).pad[static_cast<std::size_t>(cross)] == Layer::GlobalPlayer);
    CHECK(store.origins(1).keys[static_cast<std::size_t>(cross)] == Layer::Global);
    CHECK(
        store.origins(0).pad[static_cast<std::size_t>(openrac::platform::target_of(Button::R1))]
        == Layer::GamePlayer
    );
    // Every player's view knows no player's keys; what is applied is each player's own.
    CHECK(pad0(-1, Button::Cross) == SDL_GAMEPAD_BUTTON_EAST);
    CHECK(applied[1].of(Button::Cross).pad[0].input.value == SDL_GAMEPAD_BUTTON_NORTH);

    // Player 2 back to every player's: only its own keys go.
    CHECK(store.reset_player(Scope::Global, 1));
    CHECK(pad0(1, Button::Cross) == SDL_GAMEPAD_BUTTON_EAST);
    CHECK(read_file(dir / "global.ini").find("bind_cross = KeyJ,PadEast") != std::string::npos);
    CHECK(!store.reset_player(Scope::Global, 1));  // nothing left of its own
    CHECK(pad0(0, Button::R1) == SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1);
    // The global reset takes the players' own keys too.
    store.set(Scope::Global, "p1.bind_square", "PadMisc1");
    CHECK(store.reset(Scope::Global));
    CHECK(read_file(dir / "global.ini").find("p1.") == std::string::npos);
}

// The bindings the version's settings file held move into the game's file, unless it has them.
void test_adopt(const fs::path& dir) {
    fs::create_directories(dir);
    std::ofstream(dir / "rac2.ini") << "format = 1\nbind_cross = PadEast\n";
    Store store;

    store.open(dir, "rac2", {});
    const int moved = store.adopt({
        {"bind_cross", "PadWest"},  // the game's file has it: it stays as the file says
        {"bind_l1", "KeyQ,PadMisc1"},
        {"game_language", "2"},  // not a binding
    });
    CHECK(moved == 1);
    CHECK(store.file(Scope::Game).get("bind_cross") == "PadEast");
    CHECK(store.file(Scope::Game).get("bind_l1") == "KeyQ,PadMisc1");
    CHECK(!store.file(Scope::Game).get("game_language"));
    CHECK(read_file(dir / "rac2.ini").find("bind_l1 = KeyQ,PadMisc1") != std::string::npos);
    CHECK(store.bindings().of(Button::L1).keys[0] == SDL_SCANCODE_Q);
}

// A file changed beside the game (the launcher) is read again, at most once a second.
void test_poll(const fs::path& dir) {
    fs::create_directories(dir);
    Store store;

    store.open(dir, "rac3", {});
    CHECK(!store.poll(10.0));  // nothing changed
    std::ofstream(dir / "rac3.ini") << "format = 1\nbind_cross = PadEast\n";
    CHECK(!store.poll(10.5));  // too soon
    CHECK(store.poll(11.5));
    CHECK(store.bindings().of(Button::Cross).pad[0].input.value == SDL_GAMEPAD_BUTTON_EAST);
    CHECK(!store.poll(13.0));
    // The file removed: back to the defaults.
    fs::remove(dir / "rac3.ini");
    CHECK(store.poll(14.0));
    CHECK(store.bindings().of(Button::Cross).pad[0].input.value == SDL_GAMEPAD_BUTTON_SOUTH);
}

// A newer build's file in the store: read, not written over.
void test_store_keeps_a_newer_file(const fs::path& dir) {
    fs::create_directories(dir);
    std::ofstream(dir / "rac4.ini") << "format = 7\nbind_cross = PadEast\n";
    Store store;

    store.open(dir, "rac4", {});
    CHECK(store.bindings().of(Button::Cross).pad[0].input.value == SDL_GAMEPAD_BUTTON_EAST);
    CHECK(!store.set(Scope::Game, "bind_cross", "PadWest"));
    CHECK(!store.reset(Scope::Game));
    CHECK(fs::exists(dir / "rac4.ini"));
    CHECK(read_file(dir / "rac4.ini") == "format = 7\nbind_cross = PadEast\n");
}

using openrac::platform::Assignment;
using openrac::platform::Players;

// The defaults: the first controller is player 1, the second player 2, a third nobody's; the
// keyboard is player 1's only while no controller is.
void test_default_players() {
    const Players players = openrac::platform::default_players();

    CHECK(openrac::platform::assign(players, {}) == (Assignment{{-1, -1}, 0}));
    const std::string one[] = {"a"};

    CHECK(openrac::platform::assign(players, one) == (Assignment{{0, -1}, -1}));
    const std::string three[] = {"a", "b", "c"};

    CHECK(openrac::platform::assign(players, three) == (Assignment{{0, 1}, -1}));
    // "keyboard" keeps the keyboard alongside the controller.
    Players always = players;

    always.wants[0] = openrac::platform::read_player("auto, keyboard");
    CHECK(openrac::platform::assign(always, one) == (Assignment{{0, -1}, 0}));
    // A fallback for player 2: theirs while only player 1 has a controller.
    Players second;

    second.wants[0] = openrac::platform::read_player("auto");
    second.wants[1] = openrac::platform::read_player("auto, keyboard-fallback");
    CHECK(openrac::platform::assign(second, one) == (Assignment{{0, -1}, 1}));
    const std::string two[] = {"a", "b"};

    CHECK(openrac::platform::assign(second, two) == (Assignment{{0, 1}, -1}));
}

// A player's own controller is theirs whichever order it connected in, and comes back to them;
// "auto" takes what is left; the keyboard goes where it is named.
void test_named_players() {
    Players players;

    players.wants[0] = openrac::platform::read_player("keyboard, pad-b, auto");
    players.wants[1] = openrac::platform::read_player("pad-a");
    const std::string both[] = {"pad-a", "pad-b"};

    CHECK(openrac::platform::assign(players, both) == (Assignment{{1, 0}, 0}));
    // Player 2's controller gone: player 2 has none (no "auto"), player 1 keeps theirs.
    const std::string b_only[] = {"pad-b"};

    CHECK(openrac::platform::assign(players, b_only) == (Assignment{{0, -1}, 0}));
    // Player 1's gone: their "auto" takes the one left, unless player 2 named it.
    const std::string a_c[] = {"pad-a", "pad-c"};

    CHECK(openrac::platform::assign(players, a_c) == (Assignment{{1, 0}, 0}));

    players.wants[0] = openrac::platform::read_player("none");
    players.wants[1] = openrac::platform::read_player("keyboard,auto");
    CHECK(openrac::platform::assign(players, both) == (Assignment{{-1, 0}, 1}));
    CHECK(openrac::platform::player_value(players.wants[0]) == "none");
    CHECK(openrac::platform::player_value(players.wants[1]) == "keyboard, auto");
}

// Pins today's behaviour of assign before a refactor splits it: two players naming one controller,
// the first has it and the second none.
void test_a_controller_two_players_name_is_the_first_ones() {
    Players players;

    players.wants[0] = openrac::platform::read_player("pad-a");
    players.wants[1] = openrac::platform::read_player("pad-a");
    const std::string one[] = {"pad-a"};

    CHECK(openrac::platform::assign(players, one) == (Assignment{{0, -1}, -1}));
}

// The same model twice without serials is told apart by order; a serial is part of the id.
void test_controller_ids() {
    CHECK(openrac::platform::controller_id("0300abcd", "", {}) == "0300abcd");
    const std::string one[] = {"0300abcd"};

    CHECK(openrac::platform::controller_id("0300abcd", "", one) == "0300abcd#2");
    const std::string two[] = {"0300abcd", "0300abcd#2"};

    CHECK(openrac::platform::controller_id("0300abcd", "", two) == "0300abcd#3");
    CHECK(openrac::platform::controller_id("0300abcd", "SN1", one) == "0300abcd-SN1");
    // The first gone, the next of the model takes its id back.
    const std::string second[] = {"0300abcd#2"};

    CHECK(openrac::platform::controller_id("0300abcd", "", second) == "0300abcd");
}

using openrac::platform::Seats;

// What each player reads under `seats` with the default settings, `connected` being the controllers
// in order and `pressed` how many of the first have been pressed.
Assignment shared(Seats& seats, const std::vector<std::string>& connected, std::size_t pressed) {
    return seats.assign(openrac::platform::default_players(), {connected, pressed});
}

// The places of two players who start with `connected`, all of them pressed.
Seats seats_of(const std::vector<std::string>& connected) {
    const Players players = openrac::platform::default_players();
    Seats seats(openrac::platform::assign(players, connected), {connected, connected.size()});

    shared(seats, connected, connected.size());
    return seats;
}

// A controller that leaves keeps its player's place: the other's does not move up, the keyboard
// stands in for player 1's, and each has their own again when it is back, in whatever order.
void test_two_players_keep_their_controllers() {
    Seats seats = seats_of({"a", "b"});

    CHECK(shared(seats, {"b"}, 1) == (Assignment{{-1, 0}, 0}));
    CHECK(shared(seats, {"b", "a"}, 2) == (Assignment{{1, 0}, -1}));
    // Player 2's gone: the keyboard is theirs meanwhile.
    CHECK(shared(seats, {"a"}, 1) == (Assignment{{0, -1}, 1}));
    CHECK(shared(seats, {"a", "b"}, 2) == (Assignment{{0, 1}, -1}));
    // Both gone, and back the other way round.
    CHECK(shared(seats, {"b"}, 1) == (Assignment{{-1, 0}, 0}));
    CHECK(shared(seats, {}, 0) == (Assignment{{-1, -1}, 0}));
    CHECK(shared(seats, {"b"}, 1) == (Assignment{{-1, 0}, 0}));
    CHECK(shared(seats, {"b", "a"}, 2) == (Assignment{{1, 0}, -1}));
}

// Two of one model, told apart by "#2" alone: the one that leaves takes its own place again.
void test_two_of_one_model_keep_their_places() {
    Seats seats = seats_of({"m", "m#2"});

    CHECK(shared(seats, {"m#2"}, 1) == (Assignment{{-1, 0}, 0}));
    CHECK(shared(seats, {"m#2", "m"}, 2) == (Assignment{{1, 0}, -1}));
    CHECK(shared(seats, {"m"}, 1) == (Assignment{{0, -1}, 1}));
    CHECK(shared(seats, {"m", "m#2"}, 2) == (Assignment{{0, 1}, -1}));
}

// A new controller stands in for one that left. Nobody having pressed it, it goes when the player's
// own is back; pressed, it is the player's.
void test_a_new_controller_stands_in() {
    Seats seats = seats_of({"a", "b"});

    CHECK(shared(seats, {"b", "c"}, 1) == (Assignment{{1, 0}, -1}));
    CHECK(seats.keeps("a") && seats.keeps("b") && !seats.keeps("c"));
    CHECK(shared(seats, {"b", "a", "c"}, 2) == (Assignment{{1, 0}, -1}));
    CHECK(shared(seats, {"b", "c"}, 2) == (Assignment{{1, 0}, -1}));
    CHECK(!seats.keeps("a") && seats.keeps("c"));
    CHECK(shared(seats, {"b", "c", "a"}, 3) == (Assignment{{1, 0}, -1}));
}

// A device nobody has pressed holds a place only until a controller with none is pressed, and does
// not take player 2 off the keyboard.
void test_an_unpressed_device_gives_way() {
    const std::vector<std::string> two = {"a", "dock"};
    Seats seats(Assignment{{0, 1}, -1}, {two, 1});

    CHECK(shared(seats, two, 1) == (Assignment{{0, 1}, 1}));
    CHECK(shared(seats, {"a", "dock", "b"}, 1) == (Assignment{{0, 1}, 1}));
    seats.give_way();
    CHECK(shared(seats, {"a", "b", "dock"}, 2) == (Assignment{{0, 1}, -1}));
    // Both places are pressed controllers' now: nothing gives way.
    seats.give_way();
    CHECK(shared(seats, {"a", "b", "dock"}, 2) == (Assignment{{0, 1}, -1}));
}

// One controller and the keyboard: the keyboard is player 2's and stays theirs while player 1's
// controller is gone. A second controller is player 2's once pressed.
void test_the_keyboard_plays_as_player_two() {
    Seats seats = seats_of({"a"});

    CHECK(shared(seats, {"a"}, 1) == (Assignment{{0, -1}, 1}));
    CHECK(shared(seats, {}, 0) == (Assignment{{-1, -1}, 1}));
    CHECK(shared(seats, {"a"}, 1) == (Assignment{{0, -1}, 1}));
    CHECK(shared(seats, {"a", "b"}, 1) == (Assignment{{0, 1}, 1}));
    CHECK(shared(seats, {"a", "b"}, 2) == (Assignment{{0, 1}, -1}));
}

// Player 1 on the keyboard keeps it: the first controller to come is player 2's, who has nothing,
// and the next one player 1's.
void test_player_one_keeps_the_keyboard() {
    Seats seats = seats_of({});

    CHECK(shared(seats, {}, 0) == (Assignment{{-1, -1}, 0}));
    CHECK(shared(seats, {"a"}, 0) == (Assignment{{-1, 0}, 0}));
    CHECK(shared(seats, {"a"}, 1) == (Assignment{{-1, 0}, 0}));
    CHECK(shared(seats, {"a", "b"}, 2) == (Assignment{{1, 0}, -1}));
}

// Player 1 on the touch screen leaves their controller to a player 2 who has none, and gets no
// other before them; a player 2 whose own controller is away keeps their place.
void test_player_one_on_the_screen() {
    const Players players = openrac::platform::default_players();
    Seats seats = seats_of({"a"});

    CHECK(seats.play_on_screen(players, Assignment{{0, -1}, 1}));
    CHECK(shared(seats, {"a"}, 1) == (Assignment{{-1, 0}, 0}));
    CHECK(shared(seats, {}, 0) == (Assignment{{-1, -1}, 0}));
    CHECK(shared(seats, {"a"}, 1) == (Assignment{{-1, 0}, 0}));

    Seats away = seats_of({"a", "b"});

    CHECK(shared(away, {"a"}, 1) == (Assignment{{0, -1}, 1}));
    CHECK(!away.play_on_screen(players, Assignment{{0, -1}, 1}));

    // A device nobody has pressed is no controller for player 2; it does not swap with another.
    const std::vector<std::string> two = {"a", "dock"};
    Seats docked(Assignment{{0, 1}, -1}, {two, 1});

    CHECK(docked.play_on_screen(players, Assignment{{0, 1}, 1}));
    CHECK(shared(docked, two, 1) == (Assignment{{1, 0}, -1}));
    CHECK(!docked.play_on_screen(players, Assignment{{1, 0}, -1}));

    Seats unpressed(Assignment{{0, 1}, -1}, {two, 0});

    CHECK(!unpressed.play_on_screen(players, Assignment{{0, 1}, 1}));
}

// Player 1 on the keyboard and mouse as player 2 joins keeps them, and the only controller is player
// 2's; with two controllers, or none, nothing moves.
void test_player_one_on_the_keyboard() {
    const Players players = openrac::platform::default_players();
    Seats seats = seats_of({"a"});

    CHECK(seats.play_on_keyboard(players, Assignment{{0, -1}, 1}));
    CHECK(shared(seats, {"a"}, 1) == (Assignment{{-1, 0}, 0}));
    CHECK(shared(seats, {}, 0) == (Assignment{{-1, -1}, 0}));
    CHECK(shared(seats, {"a"}, 1) == (Assignment{{-1, 0}, 0}));

    Seats both = seats_of({"a", "b"});

    CHECK(!both.play_on_keyboard(players, Assignment{{0, 1}, -1}));
    CHECK(shared(both, {"a", "b"}, 2) == (Assignment{{0, 1}, -1}));

    Seats none = seats_of({});

    CHECK(!none.play_on_keyboard(players, Assignment{{-1, -1}, 0}));
}

// What the players' settings name comes before the places, and the keyboard goes to player 2 by
// itself with the default settings only.
void test_the_settings_come_before_the_places() {
    const std::vector<std::string> both = {"a", "b"};
    Seats seats = seats_of(both);
    Players players = openrac::platform::default_players();

    // Player 1 takes player 2's controller: player 2 has the one left.
    players.wants[0] = openrac::platform::read_player("b");
    CHECK(seats.assign(players, {both, 2}) == (Assignment{{1, 0}, -1}));

    const std::vector<std::string> one = {"a"};
    Seats alone = seats_of(one);

    // Each of these is not the defaults, so player 2 has no keyboard unless they ask for it.
    players.wants[0] = openrac::platform::read_player("a");
    CHECK(alone.assign(players, {one, 1}) == (Assignment{{0, -1}, -1}));
    players.wants[1] = openrac::platform::read_player("auto, keyboard-fallback");
    CHECK(alone.assign(players, {one, 1}) == (Assignment{{0, -1}, 1}));
    players.wants[0] = openrac::platform::read_player("keyboard");
    CHECK(alone.assign(players, {one, 1}) == (Assignment{{-1, 0}, 0}));
}

// A controller that comes back to the same place has the id it had there, unless another has it; a
// path that is a number given out again is no place.
void test_returning_ids() {
    using openrac::platform::returning_id;
    const openrac::platform::SeenController seen[] = {
        {"0300abcd-", "usb-1", "0300abcd"},
        {"0300abcd-", "usb-2", "0300abcd#2"},
        {"0300abcd-", "/dev/input/event5", "0300abcd#3"},
        {"0300abcd-", "XInput#1", "0300abcd#4"},
    };
    const std::string first[] = {"0300abcd"};

    CHECK(returning_id("0300abcd-", "usb-2", seen, {}) == "0300abcd#2");
    CHECK(returning_id("0300abcd-", "usb-1", seen, {}) == "0300abcd");
    CHECK(returning_id("0300abcd-", "usb-1", seen, first).empty());
    CHECK(returning_id("0300abcd-", "usb-3", seen, {}).empty());
    CHECK(returning_id("0300abcd-", "", seen, {}).empty());
    CHECK(returning_id("0300abcd-", "/dev/input/event5", seen, {}).empty());
    CHECK(returning_id("0300abcd-", "XInput#1", seen, {}).empty());
    CHECK(returning_id("0300ffff-", "usb-1", seen, {}).empty());
}

// The global file's players are the store's; a game's file does not choose them.
void test_store_players(const fs::path& dir) {
    fs::create_directories(dir);
    std::ofstream(dir / "global.ini") << "format = 1\nplayer2 = keyboard, pad-x\n";
    std::ofstream(dir / "rac1.ini") << "format = 1\nplayer1 = none\n";
    Store store;
    Players applied;

    store.open(dir, "rac1", [&applied](const Store::PlayerBindings&, const Players& players) {
        applied = players;
    });
    CHECK(applied.wants[0] == std::vector<std::string>({"auto", "keyboard-fallback"}));
    CHECK(applied.wants[1] == std::vector<std::string>({"keyboard", "pad-x"}));
    store.remember({{"pad-x", "Pad X", 1}, {"pad-y", "Pad Y", -1}});
    store.remember({{"pad-y", "Pad Y", 0}});
    const std::string devices = read_file(dir / "devices.ini");

    CHECK(devices.find("pad-x = Pad X") != std::string::npos);
    CHECK(devices.find("pad-y = Pad Y") != std::string::npos);
}

// The global file is global.ini and the game's is named for the game, both in the store's folder;
// a folder with no files reads as empty files, each binding from the defaults.
void test_store_paths_and_an_empty_folder(const fs::path& dir) {
    fs::create_directories(dir);
    Store store;

    store.open(dir, "rac2", {});
    CHECK(store.game() == "rac2");
    CHECK(store.path(Scope::Global) == dir / "global.ini");
    CHECK(store.path(Scope::Game) == dir / "rac2.ini");
    CHECK(!store.file(Scope::Global).get("bind_cross"));
    CHECK(!store.file(Scope::Game).get("bind_cross"));
    const int cross = openrac::platform::target_of(Button::Cross);

    CHECK(store.origins().pad[static_cast<std::size_t>(cross)] == Layer::Default);
    CHECK(store.origins(1).keys[static_cast<std::size_t>(cross)] == Layer::Default);
    CHECK(store.players() == openrac::platform::default_players());
}

}  // namespace

int main() {
    const fs::path dir = fs::temp_directory_path() / "openrac_controls_test";
    std::error_code error;

    fs::remove_all(dir, error);
    test_lines_are_kept();
    test_newer_format_is_read_only();
    test_layers_and_resets(dir / "layers");
    test_adopt(dir / "adopt");
    test_poll(dir / "poll");
    test_store_keeps_a_newer_file(dir / "newer");
    test_default_players();
    test_named_players();
    test_a_controller_two_players_name_is_the_first_ones();
    test_controller_ids();
    test_two_players_keep_their_controllers();
    test_two_of_one_model_keep_their_places();
    test_a_new_controller_stands_in();
    test_an_unpressed_device_gives_way();
    test_the_keyboard_plays_as_player_two();
    test_player_one_keeps_the_keyboard();
    test_player_one_on_the_screen();
    test_player_one_on_the_keyboard();
    test_the_settings_come_before_the_places();
    test_returning_ids();
    test_store_players(dir / "players");
    test_players_own_controls(dir / "own");
    test_store_paths_and_an_empty_folder(dir / "empty");
    fs::remove_all(dir, error);

    return openrac::test::result();
}
