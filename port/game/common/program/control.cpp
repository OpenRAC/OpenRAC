// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The control channel of program/control.h: a small JSON reader for the commands, the thread that
// reads them from stdin, each command's answer, and the hold that keeps the game between ticks.

#include "program/control.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "openrac/game_host.h"

#ifdef OPENRAC_FRONTEND
#include "review_camera.h"
#endif

namespace openrac::program::control {
namespace {

// A JSON value as the commands use them: null, a boolean, a number, a string, an array, an object.
struct Value {
    // Which of the six kinds the value is; a field that is not there reads as Null.
    enum Kind {
        kNull,
        kBool,
        kNumber,
        kString,
        kArray,
        kObject
    } kind = kNull;

    bool boolean = false;                 // The value of a Bool.
    double number = 0.0;                  // The value of a Number.
    std::string text;                     // The value of a String.
    std::vector<Value> items;             // The items of an Array, in order.
    std::map<std::string, Value> fields;  // The fields of an Object, by name.

    // Returns the field named `key`, or a Null value when the object has none.
    [[nodiscard]] const Value& operator[](const std::string& key) const {
        static const Value none;
        const auto it = fields.find(key);

        // A missing field reads as the one shared Null, so a lookup of any name is safe to chain.
        return it == fields.end() ? none : it->second;
    }

    // Whether the object has a field named `key`, even a null one.
    [[nodiscard]] bool has(const std::string& key) const { return fields.count(key) != 0; }

    // The number, or `fallback` when the value is not a number.
    [[nodiscard]] double num(double fallback) const { return kind == kNumber ? number : fallback; }

    // The string, or an empty one when the value is not a string.
    [[nodiscard]] std::string str() const { return kind == kString ? text : std::string(); }

    // Three numbers ([x, y, z]) into `out`: whether it is that.
    bool vec3(float out[3]) const {
        // A position is an array of exactly three items.
        if (kind != kArray || items.size() != 3) {
            return false;
        }

        // Each item is copied as it is checked, so `out` may be part written on a failure.
        for (int i = 0; i < 3; i++) {
            // An item that is not a number makes the whole value no position.
            if (items[i].kind != kNumber) {
                return false;
            }

            out[i] = static_cast<float>(items[i].number);
        }

        return true;
    }
};

// Reads one JSON text (a small reader: the commands are short lines).
struct Reader {
    const std::string& s;  // The text read; the caller's, which outlives the reader.
    std::size_t at = 0;    // The index of the next character to read.
    bool ok = true;        // False once the text is found not to be JSON.

    // Skips the white space JSON allows between tokens.
    void space() {
        // JSON's four white space characters, up to the next token or the end.
        while (at < s.size() && (s[at] == ' ' || s[at] == '\t' || s[at] == '\r' || s[at] == '\n')) {
            at++;
        }
    }

    // Takes `c` after any white space: whether it was there.
    bool eat(char c) {
        space();

        // Only the character asked for is taken; anything else stays for the next read.
        if (at < s.size() && s[at] == c) {
            at++;
            return true;
        }

        return false;
    }

    // Reads the string whose opening quote is at `at`, with the escapes the commands use. Clears
    // `ok` when it has no closing quote.
    std::string string() {
        std::string out;

        at++;  // the opening quote

        // Up to the closing quote, or the end of a text that has none.
        while (at < s.size() && s[at] != '"') {
            char c = s[at++];

            // A backslash takes the next character as it is, except for the escapes below.
            if (c == '\\' && at < s.size()) {
                c = s[at++];

                // \n and \t are the control characters a command's text may hold.
                if (c == 'n') {
                    c = '\n';
                } else if (c == 't') {
                    c = '\t';
                } else if (c == 'u') {
                    // Only ASCII is asked for; anything else becomes '?'.
                    // A \u escape has four hex digits; 63 is '?' and 128 is the first past ASCII.
                    const unsigned code =
                        at + 4 <= s.size() ? static_cast<unsigned>(
                                                 std::strtoul(s.substr(at, 4).c_str(), nullptr, 16)
                                             )
                                           : 63;
                    at += 4;
                    c = code < 128 ? static_cast<char>(code) : '?';
                }
            }

            out.push_back(c);
        }

        // A string with no closing quote is not JSON; the index steps past the quote either way.
        ok = ok && at < s.size();
        at++;

        return out;
    }

    // Reads one value at `at`, with its arrays and objects to a depth of 16. Clears `ok` on text
    // that is not JSON; the value is then what was read so far.
    Value value(int depth = 0) {
        space();

        // The text ended early, or nests deeper than any command needs.
        if (at >= s.size() || depth > 16) {
            ok = false;
            return Value{};
        }

        const char c = s[at];

        // An object: string keys, each with a value, between braces.
        if (c == '{') {
            return object(depth);
        }

        // An array: values between brackets, separated by commas.
        if (c == '[') {
            return array(depth);
        }

        // A string, read with its escapes.
        if (c == '"') {
            Value v;

            v.kind = Value::kString;
            v.text = string();
            return v;
        }

        return scalar();
    }

    // Reads the object whose opening brace is at `at`, its values at `depth` + 1. Clears `ok` on
    // text that is not JSON; the object then has the fields read so far.
    Value object(int depth) {
        Value v;

        v.kind = Value::kObject;
        at++;

        // An empty object has no fields to read.
        if (eat('}')) {
            return v;
        }

        // One field each pass, while a comma says another follows.
        do {
            space();

            // A key is a string; anything else is not JSON.
            if (at >= s.size() || s[at] != '"') {
                ok = false;
                return v;
            }

            const std::string key = string();

            // A key with no colon after it is not JSON.
            if (!eat(':')) {
                ok = false;
                return v;
            }

            v.fields[key] = value(depth + 1);
        } while (ok && eat(','));

        ok = ok && eat('}');

        return v;
    }

    // Reads the array whose opening bracket is at `at`, its items at `depth` + 1. Clears `ok` on
    // text that is not JSON; the array then has the items read so far.
    Value array(int depth) {
        Value v;

        v.kind = Value::kArray;
        at++;

        // An empty array has no items to read.
        if (eat(']')) {
            return v;
        }

        // One item each pass, while a comma says another follows.
        do {
            v.items.push_back(value(depth + 1));
        } while (ok && eat(','));

        ok = ok && eat(']');

        return v;
    }

    // Reads true, false, null or a number at `at`. Clears `ok` when it is none of them.
    Value scalar() {
        Value v;

        // The literals are taken by their length in letters: four for true and null, five for
        // false.
        if (s.compare(at, 4, "true") == 0) {
            v.kind = Value::kBool;
            v.boolean = true;
            at += 4;
        } else if (s.compare(at, 5, "false") == 0) {
            // false keeps the boolean's default.
            v.kind = Value::kBool;
            at += 5;
        } else if (s.compare(at, 4, "null") == 0) {
            // null keeps the value's default kind, Null.
            at += 4;
        } else {
            // Anything else is read as a number, as strtod reads one.
            const char* start = s.c_str() + at;
            // NOLINTNEXTLINE(misc-const-correctness): strtod's end parameter is a char**, so the pointee cannot be const
            char* end = nullptr;

            v.number = std::strtod(start, &end);

            // strtod read nothing here, so the text holds no value.
            if (end == start) {
                ok = false;
            }

            v.kind = Value::kNumber;
            at = static_cast<std::size_t>(end - s.c_str());
        }

        return v;
    }
};

// A number as JSON can hold it.
// Writes `v` with at most four decimals and no trailing zeros; 0 for what JSON cannot hold.
std::string num(double v) {
    // JSON has no infinity and no NaN.
    if (!std::isfinite(v)) {
        return "0";
    }

    // Room for a sign, 25 integer digits, the point and four decimals; a longer number is cut.
    char text[32];

    std::snprintf(text, sizeof(text), "%.4f", v);
    std::string out = text;

    // The decimals' trailing zeros go.
    while (out.back() == '0') {
        out.pop_back();
    }

    // A whole number keeps no point.
    if (out.back() == '.') {
        out.pop_back();
    }

    // A small negative number rounds to -0, which reads as 0.
    return out == "-0" ? "0" : out;
}

// Writes three floats as a JSON array.
std::string vec(const float v[3]) {
    return "[" + num(v[0]) + ", " + num(v[1]) + ", " + num(v[2]) + "]";
}

// Writes `text` as a JSON string: quotes and backslashes escaped, control characters made spaces.
std::string quoted(const std::string& text) {
    std::string out = "\"";

    // Each character is escaped, replaced or kept as it is.
    for (const char c : text) {
        // The two characters a JSON string cannot hold bare.
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 32) {
            // A control character (below 32, the space) would need an escape; a space stands in.
            out += ' ';
        } else {
            out += c;
        }
    }

    return out + "\"";
}

// Converts radians to degrees, the unit the answers give angles in.
double degrees(double radians) {
    return radians * 180.0 / 3.14159265358979323846;
}

// The command running ticks now.
struct Run {
    bool on = false;            // True while the run goes on.
    Value id;                   // The command's id, given back in its answer.
    std::string kind;           // step, wait, shot
    long left = 0;              // step: ticks still to run; wait and shot: the most
    std::string until;          // wait: playing, level, scene, scene_end
    int level = -1;             // wait for level
    std::uint16_t buttons = 0;  // pressed, active high
    bool sticks = false;        // The run holds the sticks as well as the buttons.

    // The sticks held: right x, y, left x, y; 128 is a stick at rest.
    std::uint8_t analog[4] = {128, 128, 128, 128};
    bool skip = false;  // wait: Start pressed now and then while a scene plays, to skip it
    long ran = 0;       // The ticks run so far.
};

// The channel's state: the commands the reader thread queues, what the game's thread runs, and
// the picture the window's thread takes.
struct ControlState {
    // The commands as they come, read on a thread of their own so the game never waits on stdin
    // unless it is held.
    std::mutex lock;                // Guards lines and closed.
    std::condition_variable more;   // Notified when a line is queued or stdin ends.
    std::deque<std::string> lines;  // The lines read and not yet handled.
    bool closed = false;            // True once stdin has ended.

    // The game's thread alone reads and writes these.
    bool on = false;       // True once --control asked for the channel.
    bool started = false;  // True once the first tick started the reader.
    bool quit = false;     // True once the driving program asked to quit or went.
    long tick = 0;         // The ticks run since the channel opened.
    Run run;               // The command running ticks now.

    // The picture asked for, and whether it was taken.
    std::mutex shot_lock;            // Guards shot_path; take_shot reads it as a frame is drawn.
    std::string shot_path;           // The PNG file asked for; empty when none is.
    std::atomic<int> shot_state{0};  // 0 none, 1 asked, 2 written, 3 failed
};

// The one channel of the program.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): control.h's free functions and the detached reader thread carry no state pointer (11.4)
ControlState g_control;

// The game's play table (game_host.h), or null for a game without one.
const openrac_game_play* play() {
    return openrac_game_play_host;
}

// The reader thread's body: queues each line of stdin that is not empty, and marks the end when
// stdin closes. Detached; it runs until stdin ends.
void reader() {
    std::string line;

    // One command a line, until the driving program closes stdin.
    while (std::getline(std::cin, line)) {
        // A blank line carries no command.
        if (line.empty()) {
            continue;
        }

        // The game's thread may be held, waiting for this line.
        const std::lock_guard hold(g_control.lock);

        g_control.lines.push_back(line);
        g_control.more.notify_one();
    }

    // The end of stdin is the driving program gone; the game's thread wakes to see it.
    const std::lock_guard hold(g_control.lock);

    g_control.closed = true;
    g_control.more.notify_one();
}

// The answers are the control protocol on stdout, not log lines: one tagged line each.
void send_line(const std::string& json) {
    const std::string line = "@openrac-control " + json + "\n";

    std::fwrite(line.data(), 1, line.size(), stdout);
    std::fflush(stdout);
}

// Sends the answer to the command `id` with the fields in `body`.
void answer(const Value& id, const std::string& body) {
    std::string idtext = "null";

    // The id is given back as it came; an id of any other kind is answered as null.
    if (id.kind == Value::kNumber) {
        idtext = num(id.number);
    } else if (id.kind == Value::kString) {
        // A string id is given back quoted.
        idtext = quoted(id.text);
    }

    send_line("{\"id\": " + idtext + ", " + body + "}");
}

// Sends the failed answer to the command `id`, with the reason `why`.
void fail(const Value& id, const std::string& why) {
    answer(id, "\"ok\": false, \"error\": " + quoted(why));
}

// The name the answers give a play-table phase (OPENRAC_GAME_PHASE_*).
const char* phase_name(int phase) {
    // Each phase by its name in the protocol (docs/port/GAME_MCP.md).
    switch (phase) {
        case OPENRAC_GAME_PHASE_FRONT_END:  // the title's menus
            return "front_end";
        case OPENRAC_GAME_PHASE_LOADING:  // a level loading
            return "loading";
        case OPENRAC_GAME_PHASE_PLAYING:  // the hero in a level
            return "playing";
        case OPENRAC_GAME_PHASE_SCENE:  // a scene playing
            return "scene";
        case OPENRAC_GAME_PHASE_MENU:  // a menu over a level
            return "menu";
        // OPENRAC_GAME_PHASE_NONE, and any phase this channel does not know.
        default:
            return "none";
    }
}

// The game's phase now, and the level played or loading in `level` (-1 for none). NONE for a
// game without the phase call.
int phase(int32_t* level) {
    *level = -1;

    // A game without the call is in no phase the channel knows.
    return play() != nullptr && play()->phase != nullptr ? play()->phase(level)
                                                         : OPENRAC_GAME_PHASE_NONE;
}

// Fills `pose` with the hero's pose: whether there is a hero now.
bool hero(openrac_game_pose& pose) {
    return play() != nullptr && play()->hero_pose != nullptr && play()->hero_pose(&pose) != 0;
}

// The scene playing now and its frame in `frame`, or -1 when none plays or the game cannot say.
int32_t scene_playing(int32_t* frame) {
    *frame = 0;

    // A game without the call plays no scene the channel can see.
    return play() != nullptr && play()->scene_playing != nullptr ? play()->scene_playing(frame)
                                                                 : -1;
}

// The game now: tick, phase, level, the hero, the scene playing and the camera.
std::string status() {
    int32_t level = -1;
    const int now = phase(&level);

    std::string out =
        "\"tick\": " + std::to_string(g_control.tick) + ", \"phase\": \"" + phase_name(now)
        + "\", \"level\": " + std::to_string(level) + ", \"level_name\": "
        + quoted(level >= 0 ? openrac_game_level_name(level) : "") + ", \"loads\": "
        + std::to_string(play() != nullptr && play()->loads != nullptr ? play()->loads() : 0);
    openrac_game_pose pose{};

    // The hero's fields, or null outside a level.
    if (hero(pose)) {
        out += ", \"hero\": {\"position\": " + vec(pose.position) + ", \"yaw\": "
               + num(degrees(pose.rotation[2])) + ", \"state\": " + std::to_string(pose.state)
               + ", \"health\": " + std::to_string(pose.health) + "}";
    } else {
        out += ", \"hero\": null";
    }

    int32_t frame = 0;
    const int32_t scene = scene_playing(&frame);

    // The scene's number and frame, or null when none plays.
    out += ", \"scene\": "
           + (scene >= 0 ? "{\"number\": " + std::to_string(scene)
                               + ", \"frame\": " + std::to_string(frame) + "}"
                         : std::string("null"));
    float eye[3];
    // The camera's three rows of three: forward first.
    float rows[9];

    // The camera is left out for a game that cannot say where it is.
    if (play() != nullptr && play()->camera_view != nullptr
        && play()->camera_view(eye, rows) != 0) {
        out += ", \"camera\": {\"eye\": " + vec(eye) + ", \"forward\": " + vec(rows) + "}";
    }

    return out;
}

// Whether a wait is over.
bool waited(const Run& r) {
    int32_t level = -1;
    const int now = phase(&level);
    openrac_game_pose pose{};
    int32_t frame = 0;

    // Playing: the hero is in a level, any level.
    if (r.until == "playing") {
        return now == OPENRAC_GAME_PHASE_PLAYING && hero(pose);
    }

    // Level: the hero is in the level the wait named.
    if (r.until == "level") {
        return level == r.level && now == OPENRAC_GAME_PHASE_PLAYING && hero(pose);
    }

    // Scene: a scene has begun.
    if (r.until == "scene") {
        return scene_playing(&frame) >= 0;
    }

    // Scene end: no scene plays and the player is back in a level.
    if (r.until == "scene_end") {
        return scene_playing(&frame) < 0 && now == OPENRAC_GAME_PHASE_PLAYING;
    }

    // A wait with no condition, or one this channel does not know, is over at once.
    return true;
}

// The distance from the moby `m` to the point `near`, in the game's units.
double distance_to(const openrac_game_moby_state& m, const float near[3]) {
    const double dx = m.position[0] - near[0];
    const double dy = m.position[1] - near[1];
    const double dz = m.position[2] - near[2];

    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// The moby `m` as a JSON object of the `mobys` answer, with its `distance` when `by_place`.
std::string moby_json(const openrac_game_moby_state& m, bool by_place, double distance) {
    // A game that cannot say the spawn id gives -1, as for a moby with none.
    const int32_t uid = play()->moby_uid != nullptr ? play()->moby_uid(m.slot) : -1;

    // 0x40 is OPENRAC_MOBY_HIDDEN and 0x10 OPENRAC_MOBY_DEAD (openrac_mod.h).

    return "{\"slot\": " + std::to_string(m.slot) + ", \"spawn_id\": " + std::to_string(uid)
           + ", \"class\": " + std::to_string(m.oclass) + ", \"state\": " + std::to_string(m.state)
           + ", \"hidden\": " + ((m.flags & 0x40u) ? "true" : "false")
           + ", \"dead\": " + ((m.flags & 0x10u) ? "true" : "false")
           + ", \"position\": " + vec(m.position) + ", \"yaw\": " + num(degrees(m.rotation[2]))
           + (by_place ? ", \"distance\": " + num(distance) : "") + "}";
}

// One moby's answer, and its distance from the place asked about (0 when none was).
struct MobyRow {
    double distance;   // The distance from `near`, in the game's units.
    std::string text;  // The moby as a JSON object.
};

// The `mobys` command's answer: the level's mobys, of one class or all, the nearest first when it
// gives a place, up to its limit (100 when it gives none).
std::string mobys(const Value& c) {
    // A game without the call has no mobys to list.
    if (play() == nullptr || play()->mobys == nullptr) {
        return "\"ok\": false, \"error\": \"no mobys in this game\"";
    }

    // Room for 4096 mobys, more than a level has at once (assumed).
    std::vector<openrac_game_moby_state> all(4096);

    all.resize(static_cast<std::size_t>(play()->mobys(all.data(), 4096)));
    float near[3];
    const bool by_place = c["near"].vec3(near);
    const double radius = c["radius"].num(0.0);
    const int only = static_cast<int>(c["class"].num(-1));
    const std::size_t limit = static_cast<std::size_t>(c["limit"].num(100));
    std::vector<MobyRow> rows;

    // Every moby the class and the radius let through.
    for (const openrac_game_moby_state& m : all) {
        // A class asked for leaves out the mobys of every other.
        if (only >= 0 && m.oclass != only) {
            continue;
        }

        // Near a place, the distance decides the order, and a radius leaves out the mobys past it.
        const double distance = by_place ? distance_to(m, near) : 0.0;

        // No radius, or 0, keeps the mobys at any distance.
        if (by_place && radius > 0.0 && distance > radius) {
            continue;
        }

        rows.push_back({distance, moby_json(m, by_place, distance)});
    }

    // Near a place, the nearest first; equal ones keep the game's order.
    if (by_place) {
        std::stable_sort(rows.begin(), rows.end(), [](const MobyRow& a, const MobyRow& b) {
            return a.distance < b.distance;
        });
    }

    std::string out = "\"ok\": true, \"count\": " + std::to_string(rows.size()) + ", \"mobys\": [";

    // The count is of all that matched; the list stops at the limit.
    for (std::size_t i = 0; i < rows.size() && i < limit; i++) {
        // A comma before each object but the first.
        out += (i ? ", " : "") + rows[i].text;
    }

    return out + "]";
}

// A collision triangle as the call fills it (openrac_collision_triangle's layout).
struct Triangle {
    float corners[3][3];  // The three corners, x, y, z each.
    float normal[3];      // The unit normal.
    uint32_t type;        // The collision byte: the low 5 bits are the surface.
    int32_t moby;         // The moby it moves with, or the level's.
};

// The height at which the vertical line through `at` meets the floor `t`, or none when `t` is a
// wall, a steep slope, or not under the line.
std::optional<float> floor_height(const Triangle& t, const float at[3]) {
    // One can stand on it: not a wall or a slope steeper than about 53 degrees. The corners'
    // order makes a floor's normal point down as often as up, so either way counts.
    if (std::fabs(t.normal[2]) < 0.6f) {
        return std::nullopt;
    }

    // Where the vertical line through the point meets the triangle (barycentric in x, y).
    const float* a = t.corners[0];
    const float* b = t.corners[1];
    const float* d = t.corners[2];
    const float det = (b[1] - d[1]) * (a[0] - d[0]) + (d[0] - b[0]) * (a[1] - d[1]);

    // A triangle seen edge on from above has no area in x, y and no point under the line.
    if (std::fabs(det) < 1e-8f) {
        return std::nullopt;
    }

    const float u = ((b[1] - d[1]) * (at[0] - d[0]) + (d[0] - b[0]) * (at[1] - d[1])) / det;
    const float v = ((d[1] - a[1]) * (at[0] - d[0]) + (a[0] - d[0]) * (at[1] - d[1])) / det;
    const float w = 1.0f - u - v;

    // The line misses the triangle; a small margin keeps a point on an edge.
    if (u < -1e-4f || v < -1e-4f || w < -1e-4f) {
        return std::nullopt;
    }

    return u * a[2] + v * b[2] + w * d[2];
}

// The highest floor in `found` that the vertical line through `at` meets at or under `top`, its
// height in `height`; null when there is none, `height` then left as it was.
const Triangle* highest_floor(
    const std::vector<Triangle>& found, const float at[3], float top, float& height
) {
    const Triangle* floor = nullptr;

    // The highest floor under the top of the box.
    for (const Triangle& t : found) {
        const std::optional<float> z = floor_height(t, at);

        // A floor above the top of the box is a ceiling; under it the highest wins.
        if (z && *z <= top && (floor == nullptr || *z > height)) {
            height = *z;
            floor = &t;
        }
    }

    return floor;
}

// The floor under a point: the highest collision triangle one can stand on below it.
// Answers the `ground` command: `above` (2 by default) is how far over the point the search
// starts, `depth` (60 by default) how far down it goes, in the game's units.
std::string ground(const Value& c) {
    float at[3];

    // The command must name the point.
    if (!c["position"].vec3(at)) {
        return "\"ok\": false, \"error\": \"position is [x, y, z]\"";
    }

    // A game without the call has no collision to search.
    if (play() == nullptr || play()->collision_triangles == nullptr) {
        return "\"ok\": false, \"error\": \"no collision in this game\"";
    }

    const float top = at[2] + static_cast<float>(c["above"].num(2.0));

    // A narrow box: the query fills at most its room, so a tall one could leave the floor out.
    // The box is half a unit wide, 0.25 to each side of the point.
    const float lo[3] =
        {at[0] - 0.25f, at[1] - 0.25f, top - static_cast<float>(c["depth"].num(60.0))};
    const float hi[3] = {at[0] + 0.25f, at[1] + 0.25f, top};

    // Room for 4096 triangles; the call says how many there were, which may be more.
    std::vector<Triangle> found(4096);
    const int count = play()->collision_triangles(lo, hi, found.data(), 4096);

    // Past the room, some triangles were left out, and the floor could be one of them.
    if (count > 4096) {
        return "\"ok\": false, \"error\": \"too many triangles there: look from nearer (depth)\"";
    }

    found.resize(static_cast<std::size_t>(std::min(count, 4096)));
    float best = 0.0f;
    const Triangle* floor = highest_floor(found, at, top, best);

    // No floor under the point is an answer, not a failure.
    if (floor == nullptr) {
        return "\"ok\": true, \"found\": false";
    }

    const float point[3] = {at[0], at[1], best};

    // The normal is turned to point up, whichever way the corners' order made it.
    const float sign = floor->normal[2] < 0.0f ? -1.0f : 1.0f;
    const float up[3] = {floor->normal[0] * sign, floor->normal[1] * sign, floor->normal[2] * sign};

    // The surface is the low 5 bits of the collision byte (openrac_mod.h).
    return "\"ok\": true, \"found\": true, \"position\": " + vec(point) + ", \"normal\": " + vec(up)
           + ", \"surface\": " + std::to_string(floor->type & 31u)
           + ", \"moby\": " + std::to_string(floor->moby);
}

// The camera put where it is asked: an eye and a point to look at, or let go.
// Answers the `camera` command: the camera held at `eye` looking at `look_at`, or given back to the
// game with `release`.
std::string camera(const Value& c) {
    // A game without the call has no camera to hold.
    if (play() == nullptr || play()->camera_set == nullptr) {
        return "\"ok\": false, \"error\": \"no camera in this game\"";
    }

    float eye[3];
    float look[3];

    // A release, or a command without the two points.
    if (c["release"].boolean || !c["eye"].vec3(eye) || !c["look_at"].vec3(look)) {
        // Without a release, the points are missing or wrong.
        if (!c["release"].boolean) {
            return "\"ok\": false, \"error\": \"eye and look_at are [x, y, z], or release: true\"";
        }

        play()->camera_set(nullptr, nullptr);
        return "\"ok\": true";
    }

    float f[3] = {look[0] - eye[0], look[1] - eye[1], look[2] - eye[2]};
    const float fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);

    // Two points this close give no direction to look in.
    if (fl < 1e-4f) {
        return "\"ok\": false, \"error\": \"eye and look_at are the same point\"";
    }

    // Forward is made a unit vector.
    for (float& x : f) {
        x /= fl;
    }

    // Left is up x forward; up is forward x left (z up).
    float l[3] = {-f[1], f[0], 0.0f};
    float ll = std::sqrt(l[0] * l[0] + l[1] * l[1]);

    // Looking straight up or down leaves left undefined; the y axis stands in for it.
    if (ll < 1e-4f) {
        l[0] = 0.0f;
        l[1] = 1.0f;
        ll = 1.0f;
    }

    l[0] /= ll;
    l[1] /= ll;
    const float u[3] =
        {f[1] * l[2] - f[2] * l[1], f[2] * l[0] - f[0] * l[2], f[0] * l[1] - f[1] * l[0]};
    const float rows[9] = {f[0], f[1], f[2], l[0], l[1], l[2], u[0], u[1], u[2]};

    // The game refuses outside a level.
    return play()->camera_set(eye, rows) != 0 ? "\"ok\": true"
                                              : "\"ok\": false, \"error\": \"not in a level\"";
}

// The command's `buttons`, active high, cut to the pad's 16 bits.
std::uint16_t buttons_of(const Value& c) {
    return static_cast<std::uint16_t>(static_cast<long>(c["buttons"].num(0)) & 0xFFFF);
}

// Sets `x` and `y` from a stick's [x, y], each clamped to 0 to 255 (128 at rest); leaves them
// alone when `v` is not two items.
void stick(const Value& v, std::uint8_t& x, std::uint8_t& y) {
    // Anything but a pair leaves the stick as it was.
    if (v.kind == Value::kArray && v.items.size() == 2) {
        x = static_cast<std::uint8_t>(std::clamp(v.items[0].num(128), 0.0, 255.0));
        y = static_cast<std::uint8_t>(std::clamp(v.items[1].num(128), 0.0, 255.0));
    }
}

#ifdef OPENRAC_FRONTEND
// A position is finite and inside 1e7 units of the origin, far past any level (assumed).
bool bounded_position(const std::array<float, 3>& position) {
    return std::all_of(position.begin(), position.end(), [](float value) {
        return std::isfinite(value) && std::abs(value) <= 1e7f;
    });
}

// The overlay's lighting mode for the name `lighting` (assumed from the overlay's list); -1 for no
// mode.
int lighting_mode_of(const std::string& lighting) {
    // Each name the command takes, by its number.
    if (lighting == "original") {
        return 0;
    }

    // The combined lighting.
    if (lighting == "combined") {
        return 1;
    }

    // The coverage view.
    if (lighting == "coverage") {
        return 4;
    }

    return -1;
}

// Puts the hero at the command's `hero_anchor`: whether it could.
bool place_anchor(const Value& command) {
    std::array<float, 3> anchor{};
    const auto* tools = openrac_game_tools_host;

    // A bad anchor, or a game that cannot teleport, cannot place him.
    return command["hero_anchor"].vec3(anchor.data()) && bounded_position(anchor) && tools
           && tools->teleport && tools->teleport(anchor.data());
}
#endif

// Answers the `review_view` command: the debug overlay's review freecam queued at `eye` looking at
// `look_at`, with a `lighting` mode, and the hero first put at `hero_anchor` when it gives one.
// Refused in a program without a window.
std::string review_view(const Value& command) {
#ifdef OPENRAC_FRONTEND
    namespace overlay = frontend::debug_overlay;

    const auto rejected = [](const char* reason) {
        return "\"ok\": false, \"error\": " + quoted(reason);
    };
    std::array<float, 3> eye{};
    std::array<float, 3> look{};
    int32_t level = -1;

    // The freecam needs a level being played and the two points.
    if (phase(&level) != OPENRAC_GAME_PHASE_PLAYING || !command["eye"].vec3(eye.data())
        || !command["look_at"].vec3(look.data())) {
        return rejected("review_view requires a playable level, eye and look_at");
    }

    std::array<float, 3> forward{look[0] - eye[0], look[1] - eye[1], look[2] - eye[2]};

    const float length =
        std::sqrt(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);

    // The eye must be a real place, and the look_at point apart from it.
    if (!bounded_position(eye) || !std::isfinite(length) || length < 1e-4f) {
        return rejected("review_view requires finite positions and a nonzero direction");
    }

    const int lighting_mode = lighting_mode_of(command["lighting"].str());

    // A lighting named but not known is refused, not ignored.
    if (command.has("lighting") && lighting_mode < 0) {
        return rejected("review_view lighting must be original, combined or coverage");
    }

    // The hero is moved first, so the level around the review camera is the one near him.
    if (command.has("hero_anchor") && !place_anchor(command)) {
        return rejected("review_view could not place the hero at its explicit anchor");
    }

    // The direction is made a unit vector.
    for (float& value : forward) {
        value /= length;
    }

    // No lighting asked for leaves the overlay's mode as it is.
    overlay::place_review_camera(
        level, eye, forward, lighting_mode >= 0 ? std::optional(lighting_mode) : std::nullopt
    );
    return "\"ok\": true, \"note\": \"review freecam queued for the next frame\"";
#else
    (void)command;
    return "\"ok\": false, \"error\": \"review_view requires a windowed build\"";
#endif
}

// Starts the run of a `step` or a `wait` (`cmd`) with the command's ticks, buttons and sticks.
// True when it runs ticks; false for a wait already over, which is answered now.
bool start_run(const Value& c, const Value& id, const std::string& cmd) {
    Run& run = g_control.run;

    // Ticks to run: 1 for a step, at most 3600 for a wait (a minute at 60 a second).
    run = Run{};
    run.on = true;
    run.id = id;
    run.kind = cmd;
    run.left =
        static_cast<long>(c[cmd == "step" ? "ticks" : "max_ticks"].num(cmd == "step" ? 1 : 3600));
    // A run is at most ten minutes of ticks at 60 a second.
    run.left = std::clamp(run.left, 1L, 60L * 60L * 10L);
    run.until = c["until"].str();
    run.level = static_cast<int>(c["level"].num(-1));
    run.buttons = buttons_of(c);
    run.skip = c["skip"].boolean;

    // Naming either stick holds both; the one not named stays at rest.
    if (c.has("left") || c.has("right")) {
        run.sticks = true;
        stick(c["right"], run.analog[0], run.analog[1]);
        stick(c["left"], run.analog[2], run.analog[3]);
    }

    // A wait already over is answered now, with no tick run.
    if (cmd == "wait" && waited(run)) {
        run.on = false;
        answer(id, "\"ok\": true, \"reached\": true, \"ran\": 0, " + status());
        return false;
    }

    return true;
}

// Starts the run of a `shot`: a picture of the next frame, written by the window's thread as it
// draws. True when it runs ticks; refused in a program without a window.
bool start_shot(const Value& c, const Value& id) {
#ifdef OPENRAC_FRONTEND
    const std::string path = c["path"].str();

    // The command must name the file.
    if (path.empty()) {
        fail(id, "path is the PNG file to write");
        return false;
    }

    {
        const std::lock_guard hold(g_control.shot_lock);
        g_control.shot_path = path;
    }
    g_control.shot_state = 1;
    g_control.run = Run{};
    g_control.run.on = true;
    g_control.run.id = id;
    g_control.run.kind = "shot";
    g_control.run.left = 30;  // a frame is drawn within a tick or two
    return true;
#else
    (void)c;
    fail(id, "this program has no window (the -states program): no pictures");
    return false;
#endif
}

// Answers the `hero_place` command: the hero put at a place, facing a yaw given in degrees.
void place_hero(const Value& c, const Value& id, const openrac_game_play* p) {
    float at[3];

    // The command must name the place, and the game must be able to place him.
    if (!c["position"].vec3(at)) {
        fail(id, "position is [x, y, z]");
        return;
    }

    // A game without the call cannot place the hero.
    if (p == nullptr || p->hero_place == nullptr) {
        fail(id, "this game cannot place the hero");
        return;
    }

    // The place is asked for; the game moves the hero at its next tick.
    const float yaw = static_cast<float>(c["yaw"].num(0.0) * 3.14159265358979323846 / 180.0);

    // Always OPENRAC_PLACE_INVULNERABLE (0x1); OPENRAC_PLACE_GROUND (0x2) when asked.
    const uint32_t flags = (c["ground"].boolean ? 0x2u : 0u) | 0x1u;
    const int asked = p->hero_place(at, yaw, flags);

    // The game refuses with no level or no hero.
    answer(
        id,
        asked ? "\"ok\": true, \"note\": \"the hero is there after the next tick (step)\""
              : "\"ok\": false, \"error\": \"refused: no level or no hero now\""
    );
}

// Answers the `travel` command: a level loaded in place of the one played.
void travel(const Value& c, const Value& id, const openrac_game_play* p) {
    const int level = static_cast<int>(c["level"].num(-1));

    // A game that cannot travel answers as for a level it does not have.
    if (p == nullptr || p->travel == nullptr || !openrac_game_has_level(level)) {
        fail(id, "no such level");
        return;
    }

    // The game refuses outside a level.
    answer(
        id,
        p->travel(level) ? "\"ok\": true, \"note\": \"on the way: wait until level\""
                         : "\"ok\": false, \"error\": \"refused: not in a level\""
    );
}

// Answers the `scene` command: one of the level's scenes started by its number.
void start_scene(const Value& c, const Value& id, const openrac_game_play* p) {
    const int scene = static_cast<int>(c["number"].num(-1));

    // A game without the call cannot start a scene.
    if (p == nullptr || p->scene_start == nullptr) {
        fail(id, "this game cannot start its scenes");
        return;
    }

    // The game refuses outside a level.
    answer(
        id,
        p->scene_start(scene) ? "\"ok\": true, \"note\": \"it starts once the player has control\""
                              : "\"ok\": false, \"error\": \"refused: no level\""
    );
}

// Answers the `review_view` command: the debug overlay's review freecam, or with `release` the
// game's camera back. True for a release, which lets one tick run though it starts no run.
bool review(const Value& c, const Value& id) {
#ifdef OPENRAC_FRONTEND
    // A release is answered and lets one tick run, though it starts no run.
    if (c["release"].boolean) {
        frontend::debug_overlay::release_review_camera();
        answer(id, "\"ok\": true");
        return true;
    }
#endif
    answer(id, review_view(c));

    return false;
}

// Answers the `line` command: whether the level's collision blocks the line between two points.
void test_line(const Value& c, const Value& id, const openrac_game_play* p) {
    float from[3];
    float to[3];
    int blocked = 0;

    // The command must name both ends.
    if (!c["from"].vec3(from) || !c["to"].vec3(to)) {
        fail(id, "from and to are [x, y, z]");
        return;
    }

    // A game without the call answers as outside a level.
    if (p == nullptr || p->level_line == nullptr || p->level_line(from, to, &blocked) == 0) {
        fail(id, "not in a level");
        return;
    }

    // The line was tested.
    answer(id, std::string("\"ok\": true, \"blocked\": ") + (blocked ? "true" : "false"));
}

// Runs the command named `cmd`: answered now (false), or started as a run of ticks (true).
bool run_command(const std::string& cmd, const Value& c, const Value& id) {
    const openrac_game_play* p = play();

    // Each command by its name; the ones that run ticks return true.
    if (cmd == "status") {
        answer(id, "\"ok\": true, " + status());
    } else if (cmd == "step" || cmd == "wait") {
        // A run of ticks, with buttons and sticks held, or until a condition holds.
        return start_run(c, id, cmd);
    } else if (cmd == "shot") {
        // A picture of the next frame.
        return start_shot(c, id);
    } else if (cmd == "mobys") {
        // The level's mobys.
        answer(id, mobys(c));
    } else if (cmd == "hero_place") {
        // The hero put at a place.
        place_hero(c, id, p);
    } else if (cmd == "travel") {
        // A level loaded in place of the one played.
        travel(c, id, p);
    } else if (cmd == "scene") {
        // One of the level's scenes started by its number.
        start_scene(c, id, p);
    } else if (cmd == "review_view") {
        // The debug overlay's review freecam, or with `release` the game's camera back.
        return review(c, id);
    } else if (cmd == "camera") {
        // The game's camera held at a place, or let go.
        answer(id, camera(c));
    } else if (cmd == "line") {
        // Whether the level's collision blocks the line between two points.
        test_line(c, id, p);
    } else if (cmd == "ground") {
        // The floor under a point.
        answer(id, ground(c));
    } else if (cmd == "quit") {
        // The program ends after this tick, as a run with --frames does.
        answer(id, "\"ok\": true");
        g_control.quit = true;
    } else {
        // A name the channel does not know: the answer lists the ones it does.
        fail(
            id,
            "unknown command " + cmd
                + " (status, step, wait, shot, mobys, hero_place, travel, scene, camera, "
                  "review_view, line, "
                  "ground, quit)"
        );
    }

    return false;
}

// One command: answered now (false), or started as a run of ticks (true).
bool handle(const std::string& line) {
    Reader read{line};
    const Value c = read.value();
    const Value id = c["id"];

    // A command is a JSON object; the answer to anything else carries what id could be read.
    if (!read.ok || c.kind != Value::kObject) {
        fail(id, "not a JSON object");
        return false;
    }

    return run_command(c["cmd"].str(), c, id);
}

// Ends the run of a shot when its picture was written or failed, or `done` says its ticks ran
// out, and answers it: whether it ended.
bool end_shot(bool done) {
    Run& run = g_control.run;
    // 2 and 3 are written and failed (shot_state).
    const int state = g_control.shot_state;
    const bool over = done || state >= 2;

    // A shot is answered here, with the path, and the request cleared for the next.
    if (over) {
        run.on = false;
        std::string path;

        {
            const std::lock_guard hold(g_control.shot_lock);
            path = g_control.shot_path;
            g_control.shot_path.clear();
        }
        g_control.shot_state = 0;

        // Only a written picture is a success; a failed write reads as no frame drawn.
        if (state == 2) {
            answer(
                run.id,
                "\"ok\": true, \"path\": " + quoted(path) + ", \"ran\": " + std::to_string(run.ran)
            );
        } else {
            fail(run.id, "no frame was drawn");
        }
    }

    return over;
}

// Counts this tick for the run going, and answers it when it ends: whether it still goes.
bool count_run_tick() {
    Run& run = g_control.run;

    run.ran++;
    run.left--;
    bool done = run.left <= 0;
    bool reached = false;

    // A wait ends early when its condition holds, a shot when the picture was written or not.
    if (run.kind == "wait") {
        reached = waited(run);
        done = done || reached;
    } else if (run.kind == "shot") {
        // A shot answers for itself as it ends.
        done = end_shot(done);
    }

    // A step or a wait that ended is answered with the game's status.
    if (done && run.on) {
        run.on = false;

        // Only a wait says whether it reached its condition.
        answer(
            run.id,
            std::string("\"ok\": true, ")
                + (run.kind == "wait"
                       ? std::string("\"reached\": ") + (reached ? "true" : "false") + ", "
                       : "")
                + "\"ran\": " + std::to_string(run.ran) + ", " + status()
        );
    }

    return run.on;
}

// Holds the game: handles the commands as they come, until one runs ticks.
void hold_for_commands() {
    // Ends when a command starts a run, one asks to quit, or stdin closes.
    for (;;) {
        std::unique_lock hold(g_control.lock);

        // The reader thread queues lines and wakes this wait.
        g_control.more.wait(hold, [] { return !g_control.lines.empty() || g_control.closed; });

        // Woken with no line: stdin closed.
        if (g_control.lines.empty()) {
            g_control.quit = true;  // the program that drove the game is gone
            return;
        }

        const std::string line = g_control.lines.front();

        g_control.lines.pop_front();
        hold.unlock();

        // A command that runs ticks, or a quit, lets the game go on.
        if (handle(line) || g_control.quit) {
            return;
        }
    }
}

}  // namespace

void request() {
    g_control.on = true;
}

bool requested() {
    return g_control.on;
}

void tick() {
    // Without --control the game runs as it always does.
    if (!g_control.on) {
        return;
    }

    // The first tick starts the reader and tells the driving program the game is ready.
    if (!g_control.started) {
        g_control.started = true;
        std::thread(reader).detach();
        send_line(
            "{\"id\": null, \"ok\": true, \"ready\": true, \"game\": " + quoted(openrac_game.id)
            + "}"
        );
    }

    g_control.tick++;

    // A run counts this tick, is answered when it ends, and while it goes lets the game run the
    // next tick.
    if (g_control.run.on && count_run_tick()) {
        return;
    }

    // Held: the commands, until one runs ticks.
    hold_for_commands();
}

bool quitting() {
    return g_control.quit;
}

void pad(std::uint16_t& buttons, std::uint8_t analog[4]) {
    const Run& run = g_control.run;

    // With no run going, the pad is the player's.
    if (!g_control.on || !run.on) {
        return;
    }

    // A wait holds no buttons or sticks of its own; with skip it only presses Start in scenes.
    if (run.kind == "wait" && run.skip) {
        int32_t level = -1;

        // Start for 5 ticks of every 30 while a scene plays (the port's Start skips it, as the
        // game's own skip does); never while the hero plays, where it would pause.
        // Start is bit 3 (0x8), pressed when low (assumed: the pad's usual layout).
        if (phase(&level) == OPENRAC_GAME_PHASE_SCENE && run.ran % 30 < 5) {
            buttons = static_cast<std::uint16_t>(buttons & ~0x8u);
        }

        return;
    }

    // Only a step holds buttons and sticks.
    if (run.kind != "step") {
        return;
    }

    // The run's buttons are active high and the pad's active low: a held one clears its bit.
    buttons = static_cast<std::uint16_t>(buttons & ~run.buttons);

    // Sticks the run does not name stay the player's.
    if (run.sticks) {
        // All four axes: a run that names one stick holds the other at rest.
        for (int i = 0; i < 4; i++) {
            analog[i] = run.analog[i];
        }
    }
}

std::string take_shot() {
    // Only an asked picture that is not yet taken has a file.
    if (g_control.shot_state != 1) {
        return std::string();
    }

    const std::lock_guard hold(g_control.shot_lock);

    return g_control.shot_path;
}

void shot_taken(bool ok) {
    // 2 written, 3 failed (shot_state); the game's thread answers at its next tick.
    g_control.shot_state = ok ? 2 : 3;
}

}  // namespace openrac::program::control
