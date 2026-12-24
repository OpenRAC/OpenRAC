// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the OpenRAC contributors
//
// Pins what the built-in editor runtime's cutscene player and behaviour presets
// (game/rac1/editor_runtime/cutscenes.cpp, behaviours.cpp) do today, for the refactor that splits
// their long functions. The runtime is loaded as the port loads it, against a host table made
// here that records every call with its arguments, over a pack folder written here: cutscenes
// started by each kind of trigger, their actors (level mobys, spawned mobys, figures, props, with
// tracks, paths, rides, looks, held items, layers, feet, faces and a scene pose), the camera and
// its way back, subtitles as text and as a picture, sounds, every kind of event, a menu over a
// scene, a skip, a variant, a chain of scenes, a scene the party's host turns off, a level change
// in the middle of one; then behaviours on a level's mobys.
//
// The facts checked one by one are read from the runtime's documented behaviour (the comments of
// cutscenes.cpp and behaviours.cpp). The whole record of calls is pinned by its hash, as measured
// on the code before the refactor: it says nothing is right, only that nothing changed. Numbers in
// the record are rounded to three places so that the last bit of a sine does not move it.
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "editor_runtime.h"
#include "openrac/openrac_mod.h"

namespace {

namespace fs = std::filesystem;

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const char* what, int line) {
    ++g_checks;

    if (!ok) {
        ++g_failures;
        std::fprintf(stderr, "FAILED line %d: %s\n", line, what);
    }
}

#define CHECK(x) check((x), #x, __LINE__)

// ---- The record ----

std::string g_trace;

// A number as the record has it: three places, and no "-0.000".
std::string num(float v) {
    if (!std::isfinite(v)) {
        return "nan";
    }

    if (std::fabs(v) < 0.0005f) {
        return "0.000";
    }

    return std::format("{:.3f}", v);
}

std::string vec3(const float v[3]) {
    return std::format("({} {} {})", num(v[0]), num(v[1]), num(v[2]));
}

void note(const std::string& line) {
    g_trace += line;
    g_trace += '\n';
}

// Counts of calls by name, for the facts checked one by one.
std::map<std::string, int> g_calls;

void tally(const char* name) {
    ++g_calls[name];
}

// Whether the record has `line`.
bool has(const std::string& line) {
    return g_trace.find(line + '\n') != std::string::npos;
}

// How many lines of the record are `line`.
int times(const std::string& line) {
    int n = 0;

    for (std::size_t at = g_trace.find(line + '\n'); at != std::string::npos;
         at = g_trace.find(line + '\n', at + 1)) {
        // Only a whole line counts.
        if (at == 0 || g_trace[at - 1] == '\n') {
            ++n;
        }
    }

    return n;
}

std::uint64_t fnv1a(const std::string& text) {
    std::uint64_t h = 1469598103934665603ull;

    for (const unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ull;
    }

    return h;
}

// ---- The host's world ----

// The mobys of the level played, by slot.
std::map<int, openrac_moby> g_world;
// Each moby's spawn id, by slot.
std::map<int, int> g_uids;
int g_next_spawn = 300;
int g_next_figure = 0;
int g_next_prop = 0;
int g_next_sound = 0;
std::uint32_t g_next_voice = 1;
openrac_play_status g_status{};
openrac_pose g_hero{};
std::map<int, std::array<std::uint8_t, OPENRAC_MISSION_STATE_SIZE>> g_mission;
fs::path g_pack;
std::string g_data;
std::set<std::string> g_warnings;
int g_travel = -1;
int g_last_hero_grab = -1;
int g_camera_sets = 0;
int g_camera_clears = 0;

struct Hook {
    void* fn = nullptr;
    void* user = nullptr;
};

std::vector<Hook> g_frames;
std::vector<Hook> g_pads;
Hook g_overlay;
Hook g_gate;
Hook g_rules;

openrac_moby moby(int slot, int key, int oclass, float x, float y, float z, std::uint32_t flags) {
    openrac_moby m{};

    m.size = sizeof m;
    m.slot = slot;
    m.key = key;
    m.oclass = oclass;
    m.flags = flags;
    m.position[0] = x;
    m.position[1] = y;
    m.position[2] = z;
    m.scale = 1.5f;
    m.anim_speed = 1;

    return m;
}

void place(int slot, int uid, int oclass, float x, float y, float z, std::uint32_t flags = 0) {
    g_world[slot] = moby(slot, uid >= 0 ? uid + 90 : -1, oclass, x, y, z, flags);

    if (uid >= 0) {
        g_uids[slot] = uid;
    }
}

// ---- The host table ----

void host_log(openrac_mod*, int level, const char* text) {
    note(std::format("log {} {}", level, text));

    if (level == OPENRAC_LOG_WARN) {
        g_warnings.insert(text);
    }
}

void host_fail(openrac_mod*, const char* reason) {
    note(std::format("fail {}", reason));
}

int setting_bool(openrac_mod*, const char* key) {
    note(std::format("setting_bool {}", key));
    return 1;
}

int host_on_frame(openrac_mod*, openrac_frame_fn fn, void* user) {
    g_frames.push_back({reinterpret_cast<void*>(fn), user});
    return 0;
}

int host_on_pad(openrac_mod*, openrac_pad_fn fn, void* user) {
    g_pads.push_back({reinterpret_cast<void*>(fn), user});
    return 0;
}

int host_on_overlay(openrac_mod*, openrac_overlay_fn fn, void* user) {
    g_overlay = {reinterpret_cast<void*>(fn), user};
    return OPENRAC_HOOK_OK;
}

int host_on_moby_update(openrac_mod*, openrac_moby_update_fn fn, void* user) {
    g_gate = {reinterpret_cast<void*>(fn), user};
    return OPENRAC_HOOK_OK;
}

int host_party_rules_publish(openrac_mod*, const void* data, std::uint32_t size, const char* text) {
    note(
        std::format(
            "party_rules_publish {} {} {}", size, *static_cast<const std::uint8_t*>(data), text
        )
    );

    return OPENRAC_HOOK_OK;
}

int host_on_party_rules(openrac_mod*, openrac_party_rules_fn fn, void* user) {
    g_rules = {reinterpret_cast<void*>(fn), user};
    return OPENRAC_HOOK_OK;
}

int host_play_status(openrac_play_status* out) {
    *out = g_status;
    return OPENRAC_HOOK_OK;
}

int host_hero_pose(openrac_pose* out) {
    *out = g_hero;
    return OPENRAC_HOOK_OK;
}

int host_moby_list(openrac_moby* out, int max) {
    int n = 0;

    for (const auto& [slot, m] : g_world) {
        if (n < max) {
            out[n] = m;
        }

        ++n;
    }

    return n;
}

int host_moby_slot(int key) {
    for (const auto& [slot, m] : g_world) {
        if (m.key == key) {
            return slot;
        }
    }

    return -1;
}

int host_moby_uid(int slot) {
    const auto it = g_uids.find(slot);

    return it != g_uids.end() && g_world.count(slot) != 0 ? it->second : -1;
}

int host_moby_drive(openrac_mod*, int slot, int on) {
    tally("moby_drive");
    note(std::format("moby_drive {} {}", slot, on));

    if (slot == 31) {
        return OPENRAC_HOOK_TAKEN;
    }

    return g_world.count(slot) != 0 ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

int host_moby_pose(openrac_mod*, int slot, const openrac_moby* pose) {
    tally("moby_pose");
    note(
        std::format(
            "moby_pose {} at {} turn {} scale {} seq {} frame {} next {} time {} speed {}",
            slot,
            vec3(pose->position),
            vec3(pose->rotation),
            num(pose->scale),
            pose->seq,
            pose->frame,
            pose->next_frame,
            num(pose->anim_time),
            num(pose->anim_speed)
        )
    );
    const auto it = g_world.find(slot);

    // The pose is what the next list shows of the moby, but its slot, key, class and flags.
    if (it != g_world.end()) {
        openrac_moby kept = *pose;

        kept.size = sizeof kept;
        kept.slot = it->second.slot;
        kept.key = it->second.key;
        kept.oclass = it->second.oclass;
        kept.flags = it->second.flags;
        kept.scale = pose->scale > 0 ? pose->scale : it->second.scale;
        it->second = kept;
    }

    return it != g_world.end() ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

int host_moby_kill(openrac_mod*, int slot) {
    tally("moby_kill");
    note(std::format("moby_kill {}", slot));
    return g_world.erase(slot) != 0 ? OPENRAC_HOOK_OK : OPENRAC_HOOK_UNKNOWN;
}

int host_moby_spawn(openrac_mod*, int oclass, const openrac_moby* pose) {
    tally("moby_spawn");

    // Class 801 is one the level has not loaded.
    if (oclass == 801) {
        note(std::format("moby_spawn {} refused", oclass));
        return -1;
    }

    const int slot = g_next_spawn++;

    note(
        std::format(
            "moby_spawn {} at {} scale {} -> {}",
            oclass,
            vec3(pose->position),
            num(pose->scale),
            slot
        )
    );
    g_world[slot] =
        moby(slot, -1, oclass, pose->position[0], pose->position[1], pose->position[2], 0);

    return slot;
}

int host_moby_hide(openrac_mod*, int slot, int hidden) {
    tally("moby_hide");
    note(std::format("moby_hide {} {}", slot, hidden));
    const auto it = g_world.find(slot);

    if (it == g_world.end()) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    it->second.flags = hidden != 0 ? (it->second.flags | OPENRAC_MOBY_HIDDEN)
                                   : (it->second.flags & ~OPENRAC_MOBY_HIDDEN);

    return OPENRAC_HOOK_OK;
}

int host_figure_create(openrac_mod*) {
    const int id = g_next_figure++;

    note(std::format("figure_create -> {}", id));
    g_world[200 + id] = moby(200 + id, -1, 0, 0, 0, 0, 0);

    return id;
}

int host_figure_slot(openrac_mod*, int id) {
    return id < 0 ? 0 : (g_world.count(200 + id) != 0 ? 200 + id : -1);
}

int host_figure_pose(openrac_mod*, int id, const openrac_pose* pose) {
    tally("figure_pose");
    note(
        std::format(
            "figure_pose {} level {} at {} turn {} scale {} seq {} frame {} next {} speed {} flags "
            "{}",
            id,
            pose->level,
            vec3(pose->position),
            vec3(pose->rotation),
            num(pose->scale),
            pose->seq,
            pose->frame,
            pose->next_frame,
            num(pose->anim_speed),
            pose->flags
        )
    );

    return OPENRAC_HOOK_OK;
}

int host_figure_held(openrac_mod*, int id, const openrac_held* held) {
    std::string line = std::format("figure_held {} count {}", id, held->count);

    for (int i = 0; i < held->count && i < OPENRAC_HELD_MAX; ++i) {
        const openrac_held_piece& p = held->pieces[i];

        line += std::format(" [{} {} {} {}]", p.slot, p.item, p.oclass, p.joint);
    }

    note(line);

    return OPENRAC_HOOK_OK;
}

int host_figure_remove(openrac_mod*, int id) {
    note(std::format("figure_remove {}", id));
    g_world.erase(200 + id);
    return OPENRAC_HOOK_OK;
}

int host_hero_held(openrac_held* out) {
    out->count = 1;
    out->pieces[0] = {};
    out->pieces[0].oclass = 77;
    out->pieces[0].joint = 9;

    return OPENRAC_HOOK_OK;
}

int host_prop_create(openrac_mod*, const char* path) {
    const int id = g_next_prop++;

    note(std::format("prop_create {} -> {}", path, id));
    return id;
}

int host_prop_pose(openrac_mod*, int id, const openrac_prop_pose* pose) {
    note(
        std::format(
            "prop_pose {} at {} q ({} {} {} {}) scale {}",
            id,
            vec3(pose->position),
            num(pose->rotation[0]),
            num(pose->rotation[1]),
            num(pose->rotation[2]),
            num(pose->rotation[3]),
            num(pose->scale)
        )
    );

    return OPENRAC_HOOK_OK;
}

int host_prop_animate(openrac_mod*, int id, int animation, float seconds, int loop) {
    note(std::format("prop_animate {} {} {} {}", id, animation, num(seconds), loop));
    return OPENRAC_HOOK_OK;
}

int host_prop_hide(openrac_mod*, int id, int hidden) {
    note(std::format("prop_hide {} {}", id, hidden));
    return OPENRAC_HOOK_OK;
}

int host_prop_remove(openrac_mod*, int id) {
    note(std::format("prop_remove {}", id));
    return OPENRAC_HOOK_OK;
}

int host_hud_text_set(openrac_mod*, const openrac_hud_text* lines, int count) {
    std::string line = std::format("hud_text_set {}", count);

    for (int i = 0; i < count; ++i) {
        line += std::format(
            " [{} @{},{} {}]", lines[i].text, num(lines[i].x), num(lines[i].y), lines[i].flags
        );
    }

    note(line);

    return OPENRAC_HOOK_OK;
}

int host_hud_hide(openrac_mod*, int hidden) {
    note(std::format("hud_hide {}", hidden));
    return OPENRAC_HOOK_OK;
}

int host_camera_set(openrac_mod*, const openrac_camera* camera) {
    if (camera == nullptr) {
        ++g_camera_clears;
        note("camera_set none");
        return OPENRAC_HOOK_OK;
    }

    ++g_camera_sets;
    note(
        std::format(
            "camera_set eye {} forward {} left {} up {}",
            vec3(camera->eye),
            vec3(camera->forward),
            vec3(camera->left),
            vec3(camera->up)
        )
    );

    return OPENRAC_HOOK_OK;
}

int host_camera_view(openrac_camera* out) {
    *out = {};
    out->size = sizeof *out;
    out->eye[1] = -20;
    out->eye[2] = 10;
    out->forward[1] = 1;

    return OPENRAC_HOOK_OK;
}

int host_camera_fov(openrac_mod*, float degrees) {
    note(std::format("camera_fov {}", num(degrees)));
    return OPENRAC_HOOK_OK;
}

int host_music_volume(openrac_mod*, float gain) {
    note(std::format("music_volume {}", num(gain)));
    return OPENRAC_HOOK_OK;
}

int host_sound_load(openrac_mod*, const char* path) {
    // A file the pack does not have.
    if (std::strstr(path, "missing") != nullptr) {
        note(std::format("sound_load {} -> -1", path));
        return -1;
    }

    const int id = g_next_sound++;

    note(std::format("sound_load {} -> {}", path, id));

    return id;
}

std::uint32_t host_sound_play(openrac_mod*, int sound, float volume, float pitch, int loop) {
    const std::uint32_t voice = g_next_voice++;

    note(std::format("sound_play {} {} {} {} -> {}", sound, num(volume), num(pitch), loop, voice));
    return voice;
}

int host_sound_set(openrac_mod*, std::uint32_t voice, float volume, float pitch) {
    tally("sound_set");
    note(std::format("sound_set {} {} {}", voice, num(volume), num(pitch)));
    return OPENRAC_HOOK_OK;
}

void host_sound_stop(openrac_mod*, std::uint32_t voice) {
    tally("sound_stop");
    note(std::format("sound_stop {}", voice));
}

int host_hero_sound_play(openrac_mod*, int sound, int loop) {
    note(std::format("hero_sound_play {} {}", sound, loop));
    return OPENRAC_HOOK_OK;
}

int host_moby_sound_play(openrac_mod*, int slot, int sound, int loop) {
    note(std::format("moby_sound_play {} {} {}", slot, sound, loop));
    return OPENRAC_HOOK_OK;
}

int host_haze_set(openrac_mod*, const openrac_haze* patches, int count) {
    std::string line = std::format("haze_set {}", count);

    for (int i = 0; i < count; ++i) {
        line += std::format(
            " [{} {} {}]",
            vec3(patches[i].position),
            num(patches[i].radius),
            num(patches[i].strength)
        );
    }

    note(line);

    return OPENRAC_HOOK_OK;
}

int host_scene_air(openrac_mod*, const openrac_air* air) {
    if (air == nullptr) {
        note("scene_air none");
        return OPENRAC_HOOK_OK;
    }

    note(
        std::format(
            "scene_air flags {} fog {} {} {} {} back {} weight {}",
            air->flags,
            vec3(air->fog_colour),
            num(air->fog_near),
            num(air->fog_far),
            num(air->fog_thickness),
            vec3(air->background),
            num(air->weight)
        )
    );

    return OPENRAC_HOOK_OK;
}

int host_time_stretch(openrac_mod*, float stretch) {
    note(std::format("time_stretch {}", num(stretch)));
    return OPENRAC_HOOK_OK;
}

int host_tie_hide(openrac_mod*, int tie, int hidden) {
    note(std::format("tie_hide {} {}", tie, hidden));
    return OPENRAC_HOOK_OK;
}

int host_hero_grab(openrac_mod*, int animation, std::uint32_t flags) {
    g_last_hero_grab = animation;
    note(std::format("hero_grab {} {}", animation, flags));
    return OPENRAC_HOOK_OK;
}

int host_hero_release(openrac_mod*) {
    tally("hero_release");
    note("hero_release");
    return OPENRAC_HOOK_OK;
}

int host_hero_place(openrac_mod*, const float position[3], float yaw, std::uint32_t flags) {
    note(std::format("hero_place {} {} {}", vec3(position), num(yaw), flags));
    return OPENRAC_HOOK_OK;
}

int host_play_travel(openrac_mod*, int level) {
    g_travel = level;
    note(std::format("play_travel {}", level));
    return OPENRAC_HOOK_OK;
}

int host_mission_state_read(int level, std::uint8_t* out) {
    const auto& state = g_mission[level];

    std::memcpy(out, state.data(), state.size());
    return OPENRAC_HOOK_OK;
}

int host_mission_state_write(int level, const std::uint8_t* in) {
    std::memcpy(g_mission[level].data(), in, OPENRAC_MISSION_STATE_SIZE);
    note(std::format("mission_state_write {}", level));
    return OPENRAC_HOOK_OK;
}

int host_mission_state_clear(int level, const std::uint8_t* flags) {
    std::string line = std::format("mission_state_clear {}", level);

    for (int i = 0; i < OPENRAC_MISSION_STATE_SIZE; ++i) {
        // A byte the flags name is cleared.
        if (flags[i] != 0) {
            g_mission[level][static_cast<std::size_t>(i)] = 0;
            line += std::format(" {}", i);
        }
    }

    note(line);

    return OPENRAC_HOOK_OK;
}

int host_save_slot_current() {
    return 0;
}

const char* host_data_dir(openrac_mod*) {
    return g_data.c_str();
}

int host_scene_playing(int*) {
    return -1;
}

int host_pack_folder(char* out, std::uint32_t size) {
    const std::string text = g_pack.string();

    std::snprintf(out, size, "%s", text.c_str());
    return static_cast<int>(text.size());
}

int host_game_language(char* out, std::uint32_t size) {
    std::snprintf(out, size, "%s", "en");
    return 2;
}

int host_moby_set_joints(openrac_mod*, int slot, const openrac_joint_offset* joints, int count) {
    tally("moby_set_joints");
    std::string line = std::format("moby_set_joints {} {}", slot, count);

    for (int i = 0; i < count && joints != nullptr; ++i) {
        line += std::format(
            " [{} {} {} {} {} t {}]",
            joints[i].joint,
            num(joints[i].rotation[0]),
            num(joints[i].rotation[1]),
            num(joints[i].rotation[2]),
            num(joints[i].rotation[3]),
            vec3(joints[i].translation)
        );
    }

    note(line);

    return OPENRAC_HOOK_OK;
}

int host_moby_set_joint_poses(
    openrac_mod*, int slot, const openrac_joint_offset* joints, int count
) {
    tally("moby_set_joint_poses");
    std::string line = std::format("moby_set_joint_poses {} {}", slot, count);

    for (int i = 0; i < count; ++i) {
        line += std::format(
            " [{} {} {} {} {} t {}]",
            joints[i].joint,
            num(joints[i].rotation[0]),
            num(joints[i].rotation[1]),
            num(joints[i].rotation[2]),
            num(joints[i].rotation[3]),
            vec3(joints[i].translation)
        );
    }

    note(line);

    return OPENRAC_HOOK_OK;
}

// A joint sits above its moby, a tenth of a unit higher for each joint number.
int host_moby_joint_position(int slot, int joint, float out[3]) {
    const auto it = g_world.find(slot);

    if (it == g_world.end()) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    out[0] = it->second.position[0];
    out[1] = it->second.position[1];
    out[2] = it->second.position[2] + 0.1f * static_cast<float>(joint);

    return OPENRAC_HOOK_OK;
}

// A joint's frame: the level's axes, its place beside its moby by joint number.
int host_moby_joint_frame(int slot, int joint, float out[12]) {
    const auto it = g_world.find(slot);

    if (it == g_world.end()) {
        return OPENRAC_HOOK_UNKNOWN;
    }

    const float* p = it->second.position;

    const float frame[12] =
        {1,
         0,
         0,
         0,
         1,
         0,
         0,
         0,
         1,
         p[0] + 0.05f * static_cast<float>(joint),
         p[1],
         p[2] + 1.0f - 0.1f * static_cast<float>(joint)};

    std::memcpy(out, frame, sizeof frame);

    return OPENRAC_HOOK_OK;
}

// The ground is flat at height 0, and a step 0.2 high past x 3.
int host_level_line(const float from[3], const float to[3], int* blocked) {
    const float ground = to[0] > 3.0f ? 0.2f : 0.0f;

    *blocked = from[2] >= ground && to[2] <= ground ? 1 : 0;
    return OPENRAC_HOOK_OK;
}

void host_rect(void*, float x, float y, float w, float h, std::uint32_t rgba) {
    tally("rect");
    note(std::format("rect {} {} {} {} {:08X}", num(x), num(y), num(w), num(h), rgba));
}

openrac_api make_api() {
    openrac_api api{};

    api.size = sizeof api;
    api.api_major = OPENRAC_MOD_API_MAJOR;
    api.api_minor = OPENRAC_MOD_API_MINOR;
    api.game = "rac1";
    api.version = "pal";
    api.openrac_version = "0.0.0";
    api.platform = "test";
    api.log = host_log;
    api.fail = host_fail;
    api.setting_bool = setting_bool;
    api.on_frame = host_on_frame;
    api.on_pad = host_on_pad;
    api.on_overlay = host_on_overlay;
    api.on_moby_update = host_on_moby_update;
    api.party_rules_publish = host_party_rules_publish;
    api.on_party_rules = host_on_party_rules;
    api.play_status = host_play_status;
    api.hero_pose = host_hero_pose;
    api.moby_list = host_moby_list;
    api.moby_slot = host_moby_slot;
    api.moby_uid = host_moby_uid;
    api.moby_drive = host_moby_drive;
    api.moby_pose = host_moby_pose;
    api.moby_kill = host_moby_kill;
    api.moby_spawn = host_moby_spawn;
    api.moby_hide = host_moby_hide;
    api.figure_create = host_figure_create;
    api.figure_slot = host_figure_slot;
    api.figure_pose = host_figure_pose;
    api.figure_held = host_figure_held;
    api.figure_remove = host_figure_remove;
    api.hero_held = host_hero_held;
    api.prop_create = host_prop_create;
    api.prop_pose = host_prop_pose;
    api.prop_animate = host_prop_animate;
    api.prop_hide = host_prop_hide;
    api.prop_remove = host_prop_remove;
    api.hud_text_set = host_hud_text_set;
    api.hud_hide = host_hud_hide;
    api.camera_set = host_camera_set;
    api.camera_view = host_camera_view;
    api.camera_fov = host_camera_fov;
    api.music_volume = host_music_volume;
    api.sound_load = host_sound_load;
    api.sound_play = host_sound_play;
    api.sound_set = host_sound_set;
    api.sound_stop = host_sound_stop;
    api.hero_sound_play = host_hero_sound_play;
    api.moby_sound_play = host_moby_sound_play;
    api.haze_set = host_haze_set;
    api.scene_air = host_scene_air;
    api.time_stretch = host_time_stretch;
    api.tie_hide = host_tie_hide;
    api.hero_grab = host_hero_grab;
    api.hero_release = host_hero_release;
    api.hero_place = host_hero_place;
    api.play_travel = host_play_travel;
    api.mission_state_read = host_mission_state_read;
    api.mission_state_write = host_mission_state_write;
    api.mission_state_clear = host_mission_state_clear;
    api.save_slot_current = host_save_slot_current;
    api.data_dir = host_data_dir;
    api.scene_playing = host_scene_playing;
    api.pack_folder = host_pack_folder;
    api.game_language = host_game_language;
    api.moby_set_joints = host_moby_set_joints;
    api.moby_set_joint_poses = host_moby_set_joint_poses;
    api.moby_joint_position = host_moby_joint_position;
    api.moby_joint_frame = host_moby_joint_frame;
    api.level_line = host_level_line;

    return api;
}

// ---- The pack ----

void write_text(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);

    out << text;
}

void put_u16(std::string& out, int v) {
    const auto u = static_cast<std::uint16_t>(static_cast<std::int16_t>(v));

    out += static_cast<char>(u & 0xFF);
    out += static_cast<char>(u >> 8);
}

void put_f32(std::string& out, float f) {
    std::uint32_t u = 0;

    std::memcpy(&u, &f, sizeof u);

    for (int i = 0; i < 4; ++i) {
        out += static_cast<char>((u >> (8 * i)) & 0xFF);
    }
}

// A layer of two joints over three ticks, each a small turn about x that grows.
std::string layer_bytes() {
    std::string out;

    for (int t = 0; t < 3; ++t) {
        for (int j = 0; j < 2; ++j) {
            const float a = 0.1f * static_cast<float>(t + j);

            put_f32(out, std::sin(a / 2));
            put_f32(out, 0);
            put_f32(out, 0);
            put_f32(out, std::cos(a / 2));
        }
    }

    return out;
}

// A pose of two joints over three frames: a turn about z and a place that moves up.
std::string pose_bytes() {
    std::string out;

    for (int f = 0; f < 3; ++f) {
        for (int j = 0; j < 2; ++j) {
            // The turn (x, y, z, w over 32767), the place (over 1024), the scale (over 4096), and
            // four bytes the player does not read, to make the 20-byte record.
            put_u16(out, 0);
            put_u16(out, 0);
            put_u16(out, 3000 * (f + 1));
            put_u16(out, 32'000);
            put_u16(out, 0);
            put_u16(out, 0);
            put_u16(out, 512 * (f + j));
            put_u16(out, 4096);
            put_u16(out, 0);
            put_u16(out, 0);
        }
    }

    return out;
}

// The first scene: every part an actor can have, the camera, subtitles, sounds and events.
const char* const kIntro = R"({
  "format": "openrac-cutscene", "version": 1, "length": 60,
  "trigger": {"kind": "level_start"},
  "languages": ["en", "fr"],
  "hero": {"seq": 5, "mode": "hidden", "end": {"position": [9, 9, 0], "yaw": 1.5}},
  "options": {"music": "duck", "hide_hud": true, "letterbox": true, "world": "hold",
              "skippable": false},
  "actors": [
    {"id": "guard", "source": {"spawn_id": 10}, "end": "restore",
     "track": [{"t": 0, "position": [1, 2, 0], "rotation": [0, 0, 0]},
               {"t": 60, "position": [5, 2, 0], "rotation": [0, 0, 1], "scale": 2}],
     "anims": [{"t": 0, "seq": 2}, {"t": 30, "seq": 4, "frame": 6, "speed": 2, "blend": 6}],
     "visible": [{"t": 0, "on": true}, {"t": 40, "on": false}, {"t": 44, "on": true}],
     "held": [{"t": 0, "class": 500, "joint": 3}, {"t": 20}, {"t": 25, "class": 801},
              {"t": 28, "class": 501, "joint": 2}],
     "look_at": [{"t": 10, "target": {"actor": "hero"}, "blend": 5}, {"t": 50}],
     "layers": [{"name": "wave", "joints": [1, 2], "frames": "wave.bin",
                 "weight": [{"t": 0, "w": 1}]},
                {"name": "broken", "joints": [3], "frames": "nothing.bin"}],
     "feet": {"legs": [[4, 5, 6], [7, 8, 9, 1], [1, 2]]},
     "face": {"rig": {"moods": {"angry": [{"joint": 11, "rotation": [0.1, 0, 0, -0.99]}]},
                      "jaw": {"joint": 12, "open": 20},
                      "lids": {"joints": [13], "close": 30},
                      "head": {"joint": 14, "limit": 60}},
              "moods": [{"t": 0, "mood": "angry", "blend": 0}],
              "talk": [{"t": 5, "envelope": "AID/QA=="}, {"t": 9}],
              "blink": false}},
    {"id": "copy", "source": {"spawn_id": 10}},
    {"id": "ship", "source": {"class": 600}, "end": "remove",
     "track": [{"t": 0, "position": [0, 0, 0]}],
     "path": {"t": 0, "speed": 6, "points": [[0, 0, 0], [6, 0, 0], [6, 6, 0]],
              "gaits": [{"seq": 1, "speed": 0}, {"seq": 3, "speed": 4}]}},
    {"id": "rider", "source": {"class": 601}, "end": "keep",
     "track": [{"t": 0, "position": [0, 0, 1]}],
     "ride": [{"t": 0, "actor": "ship", "offset": [0, 0, 1]}, {"t": 5, "actor": "nobody"},
              {"t": 8, "actor": "ship", "offset": [0, 0, 1], "turn": true}, {"t": 50}]},
    {"id": "buddy", "source": {"figure": true}, "end": "remove",
     "track": [{"t": 0, "position": [2, 0, 0]}],
     "held": [{"t": 0, "from": "hero"}, {"t": 10, "class": 502, "slot": 1, "item": 5,
              "joint": 2}, {"t": 30}],
     "pose": {"joints": 2, "frames": "pose.bin"},
     "layers": [{"joints": [1], "frames": "wave.bin"}],
     "face": {"rig": {"jaw": {"joint": 1, "open": 10}},
              "talk": [{"t": 0, "envelope": "/w=="}], "blink": false}},
    {"id": "crate", "source": {"prop": "crate.mesh"}, "end": "remove",
     "track": [{"t": 0, "position": [3, 3, 0]}],
     "anims": [{"t": 12, "seq": 1, "loop": false, "frame": 3}],
     "visible": [{"t": 0, "on": true}, {"t": 20, "on": false}]},
    {"id": "extra", "source": {"spawn_id": 999, "class": 700}, "end": "keep",
     "track": [{"t": 0, "position": [4, 4, 0]}]},
    {"id": "absent", "source": {"spawn_id": 998}, "missing": "skip",
     "track": [{"t": 0, "position": [4, 4, 0]}]},
    {"id": "walker", "source": {"class": 602}, "end": "keep",
     "track": [{"t": 0, "position": [1, 1, 0]}],
     "anims": [{"t": 40, "seq": 9}],
     "path": {"t": 20, "speed": 3, "points": [[1, 1, 0], [1, 9, 0]],
              "gaits": [{"seq": 1, "speed": 0}, {"seq": 3, "speed": 2}]}}
  ],
  "camera": {"keys": [{"t": 0, "eye": [0, -10, 5], "look_at": {"actor": "guard"}, "fov": 50},
                      {"t": 30, "eye": {"actor": "ship", "offset": [0, -5, 2], "turn": true},
                       "rotation": [0, 0, 1]},
                      {"t": 60, "eye": [0, -12, 6], "look_at": {"actor": "hero", "joint": 3},
                       "fov": 70}],
             "shake": [{"t": 10, "length": 20, "strength": 1}], "end": "ease"},
  "subtitles": [
    {"t": 0, "end": 30,
     "text": "Hello there, this is a long line of subtitle text that is made to wrap onto rows"},
    {"t": 10, "text": {"en": "English", "fr": "Francais"}},
    {"t": 20, "end": 40, "text": {"en": "pic"},
     "bitmap": {"en": {"width": 8, "height": 2, "bits": "//8=", "pixel": 1}}},
    {"t": 22, "end": 40, "text": {"en": "bad"},
     "bitmap": {"en": {"width": 8, "height": 3, "bits": "//8="}}}
  ],
  "sounds": [
    {"t": 0, "file": "voice.wav", "fade_in": 10, "fade_out": 10, "end": 50, "volume": 2},
    {"t": 5, "game_sound": 33},
    {"t": 6, "game_sound": 34, "actor": "guard"},
    {"t": 6, "game_sound": 35, "actor": "nobody"},
    {"t": 7, "file": {"en": "en.wav", "fr": "fr.wav"}, "kind": "music"},
    {"t": 8, "file": "missing.wav"},
    {"t": 9, "file": 3}
  ],
  "events": [
    {"t": 2, "do": "moby_hide", "spawn_id": 11},
    {"t": 3, "do": "moby_hide", "spawn_id": 12, "on": false},
    {"t": 4, "do": "moby_kill", "spawn_id": 13},
    {"t": 4, "do": "moby_hide", "spawn_id": 404},
    {"t": 5, "do": "mission_flag", "byte": 3, "value": 2},
    {"t": 5, "do": "mission_flag", "byte": 4, "value": 0},
    {"t": 5, "do": "mission_flag", "byte": 99},
    {"t": 6, "do": "haze", "position": [1, 1, 1], "length": 20},
    {"t": 7, "do": "fade", "to": [1, 0, 0, 0.5], "length": 10},
    {"t": 20, "do": "fade", "to": [0, 0, 0, 0], "length": 5},
    {"t": 8, "do": "tie_hide", "tie": 7},
    {"t": 8, "do": "tie_hide", "tie": 8, "persistent": true},
    {"t": 9, "do": "air", "fog": {"colour": [0.5, 0.5, 0.5], "near": 2, "far": 40,
     "thickness": 0.5}, "background": [0, 0, 1], "length": 10},
    {"t": 40, "do": "air", "length": 10},
    {"t": 10, "do": "slow", "stretch": 2, "length": 10},
    {"t": 30, "do": "slow", "stretch": 1, "length": 0},
    {"t": 11, "do": "dance"},
    {"t": 12, "do": "moby_hide", "spawn_id": 11, "persistent": true},
    {"t": 59, "do": "play", "cutscene": "b_next"}
  ]
})";

// The scene the first plays next: no camera, and it asks for the first again (a loop).
const char* const kNext = R"({
  "format": "openrac-cutscene", "length": 3,
  "trigger": {"kind": "none"},
  "options": {"music": "stop", "hide_hud": false, "letterbox": false},
  "events": [{"t": 1, "do": "play", "cutscene": "a_intro"}]
})";

// Started by the end of the one before.
const char* const kAfter = R"({
  "format": "openrac-cutscene", "length": 2,
  "trigger": {"kind": "after", "cutscene": "b_next"},
  "options": {"music": "keep"},
  "events": [{"t": 0, "do": "mission_flag", "byte": 7, "value": 1}]
})";

// A volume that plays a variant while a flag holds; skippable, and played again when it is not.
const char* const kVolume = R"({
  "format": "openrac-cutscene", "length": 40,
  "trigger": {"kind": "volume", "once": false, "box": {"min": [48, 48, -1], "max": [52, 52, 3]}},
  "variants": [{"if": {"byte": 5, "is": 1}, "play": "d_variant"}, {"play": "nobody"}],
  "camera": {"keys": [{"t": 0, "eye": [50, 40, 5], "rotation": [0, 0, 0]}]},
  "sounds": [{"t": 0, "file": "voice.wav"}, {"t": 30, "file": "late.wav"}],
  "events": [{"t": 1, "do": "moby_hide", "spawn_id": 11, "on": false},
             {"t": 35, "do": "mission_flag", "byte": 8, "value": 1},
             {"t": 36, "do": "haze", "position": [0, 0, 0], "persistent": true},
             {"t": 37, "do": "tie_hide", "tie": 9}]
})";

// The variant: the hero is an actor, the camera cuts back, and it travels.
const char* const kVariant = R"({
  "format": "openrac-cutscene", "length": 20,
  "trigger": {"kind": "none"},
  "hero": {"mode": "actor"},
  "camera": {"keys": [{"t": 0, "eye": [0, 0, 5], "rotation": [0, 0, 0]}], "end": "cut"},
  "events": [{"t": 2, "do": "travel", "level": 4}]
})";

const char* const kTalk = R"({
  "format": "openrac-cutscene", "length": 10,
  "trigger": {"kind": "talk", "spawn_id": 20, "radius": 4},
  "events": [{"t": 0, "do": "mission_flag", "byte": 9, "value": 1, "persistent": true},
             {"t": 1, "do": "moby_hide", "spawn_id": 11}]
})";

const char* const kFlag = R"({
  "format": "openrac-cutscene", "length": 2,
  "trigger": {"kind": "flag", "flag": {"byte": 6, "is": 1}},
  "options": {"world": "hold"}
})";

const char* const kPickup = R"({
  "format": "openrac-cutscene", "length": 30,
  "trigger": {"kind": "pickup", "spawn_id": 21},
  "camera": {"keys": [{"t": 0, "eye": [0, 0, 5], "rotation": [0, 0, 0], "fov": 40}]},
  "sounds": [{"t": 0, "file": "voice.wav"}],
  "events": [{"t": 0, "do": "air", "fog": {"near": 1, "far": 2}, "length": 0},
             {"t": 0, "do": "tie_hide", "tie": 5}]
})";

// One that is not a cutscene, one for another game, and one of a later version that never starts.
const char* const kBroken = R"({"format": "openrac-cutscene", "length": )";
const char* const kOther = R"({"format": "openrac-cutscene", "game": "rac2", "length": 5})";
const char* const kLater = R"({"format": "openrac-cutscene", "version": 2, "length": 5,
  "trigger": {"kind": "none"}})";
const char* const kNotScene = R"({"format": "something else"})";

const char* const kBehaviours = R"({"format": 1, "mobys": [
  {"spawn_id": 30, "preset": "spin"},
  {"spawn_id": 31, "preset": "follow"},
  {"spawn_id": 32, "preset": "bob", "sequence": 2},
  {"spawn_id": 33, "preset": "patrol", "sequence": 4},
  {"class": 800, "preset": "wander", "position": [1, 2, 3], "scale": 2},
  {"class": 801, "preset": "spin", "position": [0, 0, 0]},
  {"spawn_id": 34, "preset": "nope"}
]})";

void write_pack() {
    const fs::path scenes = g_pack / "level_03" / "cutscenes";

    write_text(scenes / "a_intro.cutscene", kIntro);
    write_text(scenes / "b_next.cutscene", kNext);
    write_text(scenes / "c_volume.cutscene", kVolume);
    write_text(scenes / "d_variant.cutscene", kVariant);
    write_text(scenes / "e_talk.cutscene", kTalk);
    write_text(scenes / "f_flag.cutscene", kFlag);
    write_text(scenes / "g_pickup.cutscene", kPickup);
    write_text(scenes / "h_broken.cutscene", kBroken);
    write_text(scenes / "i_other.cutscene", kOther);
    write_text(scenes / "j_later.cutscene", kLater);
    write_text(scenes / "k_after.cutscene", kAfter);
    write_text(scenes / "l_not.cutscene", kNotScene);
    write_text(scenes / "readme.txt", "not a cutscene");
    write_text(scenes / "wave.bin", layer_bytes());
    write_text(scenes / "pose.bin", pose_bytes());
    write_text(g_pack / "level_04" / "behaviours.json", kBehaviours);
    write_text(g_pack / "level_05" / "behaviours.json", R"({"format": 2})");
}

// ---- Driving the runtime ----

int g_tick = 0;

// One tick: the pad read (with `buttons` held), the frame callbacks, the overlay and the gate.
void tick(std::uint16_t buttons = 0) {
    ++g_tick;
    note(std::format("-- tick {} level {} phase {}", g_tick, g_status.level, g_status.phase));
    std::uint8_t report[18] = {};

    report[0] = static_cast<std::uint8_t>(~buttons & 0xFF);
    report[1] = static_cast<std::uint8_t>((~buttons >> 8) & 0xFF);

    for (const Hook& h : g_pads) {
        reinterpret_cast<openrac_pad_fn>(h.fn)(h.user, 1, report, 18);
        reinterpret_cast<openrac_pad_fn>(h.fn)(h.user, 0, report, 18);
    }

    // The report as the game reads it, when a press was taken from the game.
    if (buttons != 0) {
        note(std::format("pad {:02X} {:02X}", report[0], report[1]));
    }

    for (const Hook& h : g_frames) {
        reinterpret_cast<openrac_frame_fn>(h.fn)(h.user);
    }

    openrac_overlay overlay{};

    overlay.size = sizeof overlay;
    overlay.rect = host_rect;
    reinterpret_cast<openrac_overlay_fn>(g_overlay.fn)(g_overlay.user, &overlay);

    std::string gate = "gate";

    for (const int slot : {0, 10, 11, 300}) {
        const int before = reinterpret_cast<openrac_moby_update_fn>(g_gate.fn)(
            g_gate.user, slot, OPENRAC_MOBY_BEFORE
        );
        const int after = reinterpret_cast<openrac_moby_update_fn>(g_gate.fn)(
            g_gate.user, slot, OPENRAC_MOBY_AFTER
        );

        gate += std::format(" {}:{}{}", slot, before, after);
    }

    note(gate);
}

void ticks(int n, std::uint16_t buttons = 0) {
    for (int i = 0; i < n; ++i) {
        tick(buttons);
    }
}

void party_rules(const std::uint8_t* data, std::uint32_t size) {
    reinterpret_cast<openrac_party_rules_fn>(g_rules.fn)(g_rules.user, data, size);
}

void level_three() {
    g_world.clear();
    g_uids.clear();
    place(0, -1, 0, 0, 0, 0);
    place(10, 10, 50, 1, 2, 0);
    place(11, 11, 51, 2, 2, 0);
    place(12, 12, 52, 3, 2, 0, OPENRAC_MOBY_HIDDEN);
    place(13, 13, 53, 4, 2, 0);
    place(20, 20, 60, 100, 0, 0);
    place(21, 21, 61, 120, 0, 0);
}

void level_four() {
    g_world.clear();
    g_uids.clear();
    place(0, -1, 0, 0, 0, 0);
    place(30, 30, 70, 1, 0, 0);
    place(31, 31, 71, 2, 0, 0);
    place(32, 32, 72, 3, 0, 0);
    place(33, 33, 73, 4, 0, 0, OPENRAC_MOBY_DEAD);
}

void set_hero(float x, float y, float z) {
    g_hero.position[0] = x;
    g_hero.position[1] = y;
    g_hero.position[2] = z;
}

void run() {
    g_hero.size = sizeof g_hero;
    g_hero.health = 3;
    g_hero.scale = 1;
    g_hero.flags = OPENRAC_POSE_STEADY;
    g_status.size = sizeof g_status;
    g_status.levels = 19;

    openrac_mod_info info{};

    info.size = sizeof info;
    openrac::editor_runtime::query(&info);
    CHECK(std::strcmp(info.id, "editor-runtime") == 0);

    const openrac_api api = make_api();

    CHECK(openrac::editor_runtime::load(&api, reinterpret_cast<openrac_mod*>(1)) == 0);
    // The cutscenes and the behaviours each take the frame; the cutscenes take the pad.
    CHECK(g_frames.size() == 2 && g_pads.size() == 1);
    CHECK(g_overlay.fn != nullptr && g_gate.fn != nullptr && g_rules.fn != nullptr);

    // The front end: no level, nothing read.
    g_status.level = -1;
    g_status.phase = OPENRAC_PLAY_NONE;
    tick();

    // Level 3 loads; its level_start scene plays from the first tick in play.
    level_three();
    g_status.level = 3;
    g_status.loads = 1;
    g_status.phase = OPENRAC_PLAY_LOADING;
    tick();
    CHECK(has("log 1 level 3: 9 cutscene(s)"));
    CHECK(g_warnings.count("h_broken.cutscene: not a cutscene (no value at byte 41)") == 1);
    CHECK(g_warnings.count("l_not.cutscene: not a cutscene (no \"format\")") == 1);
    CHECK(has("log 1 j_later.cutscene: version 2, playing the parts this player knows"));
    g_status.phase = OPENRAC_PLAY_PLAYING;
    tick();
    CHECK(g_last_hero_grab == 5);
    CHECK(has("hud_hide 1"));
    ticks(13);
    CHECK(g_camera_sets >= 13);
    // Each actor as its source says: the copy of a taken moby and the absent one are left out.
    CHECK(g_warnings.count("a_intro: actor \"copy\" is a moby another actor has") == 1);
    CHECK(g_warnings.count("a_intro: actor \"absent\" is missing, skipped") == 1);
    CHECK(
        has("moby_drive 10 1") && has("figure_create -> 0")
        && has("prop_create pack:level_03/cutscenes/crate.mesh -> 0")
    );
    CHECK(has("moby_hide 11 1") && has("moby_hide 12 0") && has("moby_kill 13"));
    CHECK(has("mission_state_clear 3 4") && has("tie_hide 7 1") && has("tie_hide 8 1"));
    CHECK(has("hero_sound_play 33 0") && has("moby_sound_play 10 34 0"));

    // Start is the player's while the scene plays: the game does not see it.
    tick(OPENRAC_PAD_START);
    ticks(4);

    // A menu over the scene silences its voices once, and the scene waits.
    g_status.phase = OPENRAC_PLAY_MENU;
    const int sets = g_calls["sound_set"];

    ticks(2);
    CHECK(g_calls["sound_set"] > sets);
    g_status.phase = OPENRAC_PLAY_PLAYING;
    ticks(42);

    // The scene's end, the camera's way back, then the next scene and the one after it.
    ticks(45);
    CHECK(g_calls["hero_release"] >= 2);
    // The end: the restored guard let go, the removed actors gone, the hero placed, the ties
    // and mobys hidden only for the scene back as they were (tie 8 and moby 11 were persistent).
    CHECK(has("moby_drive 10 0") && has("figure_remove 0") && has("prop_remove 0"));
    CHECK(has("hero_place (9.000 9.000 0.000) 1.500 2"));
    CHECK(has("tie_hide 7 0") && !has("tie_hide 8 0") && has("moby_hide 12 1"));
    CHECK((g_world[11].flags & OPENRAC_MOBY_HIDDEN) != 0);
    CHECK(g_world.count(300) == 0 && g_world.count(302) != 0);  // ship removed, extra kept
    CHECK(
        g_warnings.count("b_next: \"play\" of a_intro, which played just before: a loop, stopped")
        == 1
    );
    CHECK(g_world.count(13) == 0);  // moby_kill at 4
    CHECK(g_mission[3][3] == 2);
    CHECK(g_mission[3][7] == 1);  // k_after ran

    // Into the volume while flag 5 holds: the variant plays, travels and ends at once.
    g_mission[3][5] = 1;
    set_hero(50, 50, 0);
    ticks(6);
    CHECK(g_travel == 4);

    // Out and in again with the flag clear: the volume's own scene, skipped by Start.
    set_hero(0, 0, 0);
    tick();
    g_mission[3][5] = 0;
    set_hero(50, 50, 0);
    ticks(3);
    tick(OPENRAC_PAD_START);
    ticks(2);
    CHECK(g_mission[3][8] == 1);  // a skip still runs the flags

    // The party's host has scenes off: the talk scene starts skipped.
    set_hero(100, 1, 0);
    const std::uint8_t off = 0;

    party_rules(&off, 1);
    tick();
    tick(OPENRAC_PAD_CIRCLE);
    ticks(3);
    CHECK(g_mission[3][9] == 1);
    party_rules(nullptr, 0);

    // A flag set while the hero is free.
    set_hero(0, 0, 0);
    g_mission[3][6] = 1;
    ticks(5);

    // The pickup goes; its scene plays until the level loads again.
    g_world.erase(21);
    ticks(5);
    g_status.loads = 2;
    tick();

    // An airborne hero cannot start a scene; a dead one neither.
    g_hero.flags = OPENRAC_POSE_AIRBORNE;
    set_hero(50, 50, 0);
    ticks(2);
    g_hero.flags = OPENRAC_POSE_STEADY;
    ticks(2);

    // Level 4: the behaviours.
    level_four();
    g_status.level = 4;
    g_status.loads = 3;
    ticks(5);
    g_world.erase(30);
    g_world[35] = g_world[32];
    g_world[35].slot = 35;
    g_uids[35] = 32;
    g_world.erase(32);
    ticks(3);
    g_status.phase = OPENRAC_PLAY_MENU;
    tick();
    g_status.phase = OPENRAC_PLAY_PLAYING;
    level_four();
    g_status.loads = 4;
    ticks(3);
    // Each load of level 4 tries again what failed on the one before.
    CHECK(times("log 2 class 801: could not be made (not loaded, or no room)") == 2);
    CHECK(times("log 2 moby 31: another mod drives it, so it keeps that one") == 2);
    CHECK(has("log 1 level_04: 6 behaviours"));

    // Level 5's behaviours file is not one; level 6 has no pack folder of its own.
    g_status.level = 5;
    g_status.loads = 5;
    tick();
    g_status.level = 6;
    g_status.loads = 6;
    tick();
    CHECK(g_warnings.count("level_05/behaviours.json: not format 1 with a mobys array") == 1);
}

}  // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "openrac_editor_runtime_cutscenes_test";
    std::error_code e;

    fs::remove_all(root, e);
    g_pack = root / "pack";
    g_data = (root / "data").string();
    fs::create_directories(root / "data");
    write_pack();
    run();
    fs::remove_all(root, e);

    // The same joint rotations round to adjacent thousandths with the Windows and Linux
    // math libraries. Keep both complete traces, including the order of every call.
    constexpr std::uint64_t kWindowsTrace = 0x89CFF409C1162494ull;
    constexpr std::uint64_t kLinuxTrace = 0x38079B43FCE6747Dull;
    const std::uint64_t hash = fnv1a(g_trace);
    const bool matched = hash == kWindowsTrace || hash == kLinuxTrace;

    if (!matched) {
        std::fprintf(stderr, "%s", g_trace.c_str());
        std::fprintf(
            stderr, "the record's hash is %016llX\n", static_cast<unsigned long long>(hash)
        );
    }

    CHECK(matched);
    std::printf("%d checks, %d failed\n", g_checks, g_failures);

    return g_failures == 0 ? 0 : 1;
}
