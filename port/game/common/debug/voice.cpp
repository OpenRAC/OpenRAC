// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

// The game owns the online roster. Only plain snapshots cross to voice/session.cpp.
#ifdef OPENRAC_VOICE
#include "debug/voice.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <format>
#include <optional>
#include <string>

#include "common/env.h"
#include "common/log.h"
#include "debug/match_buttons.h"
#include "debug/menu_ui.h"
#include "debug_overlay.h"
#include "frontend/shortcuts.h"
#include "openrac/social.h"
#include "settings.h"
#include "voice/session.h"

namespace openrac::frontend::debug_overlay {
namespace {

struct Preference {
    std::uint64_t account = 0;
    int session = 0;
    int volume = 100;
    bool muted = false;

    bool matches(const openrac_chat_member& player) const {
        return player.account ? player.account == account : !account && session == player.session;
    }
};

struct Controls {
    SDL_Scancode key = SDL_SCANCODE_UNKNOWN;
    SDL_JoystickID pad = 0;
    std::optional<SDL_FingerID> finger;
};

struct Panel {
    voice::Session link;
    voice::Status status{};
    Controls controls{};
    std::array<Preference, 64> preferences{};
    bool testing = false;
    int last_panel = -1;
    std::int64_t next_log = 0;
};

// The session's playback queue has stable storage for the lifetime of the SDL callback.
Panel& panel() {
    static Panel state;
    return state;
}

constexpr std::array pad_names{
    "Mic / Misc 1", "Left paddle", "Right paddle", "Touchpad", "Misc 2", "D-pad down"
};

int option(const char* name, int initial = 0, int maximum = 1) {
    return std::clamp(settings::game_option(name, initial), 0, maximum);
}

// A guest setting lasts one connection. The launcher owns the preferences of bound accounts.
void save_preference(const Preference& value) {
    if (value.account) {
        settings::set_game_option(
            std::format("game_volume_{}", value.account), value.volume + (value.muted ? 256 : 0)
        );
    }
}

Preference* preference(const openrac_chat_member& player, bool create) {
    create |= player.account != 0;
    Preference* empty = nullptr;
    for (auto& saved : panel().preferences) {
        if (saved.matches(player)) {
            return &saved;
        }
        if (!saved.session && !empty) {
            empty = &saved;
        }
    }
    if (create && !empty) {
        // A long-running client can meet more than 64 players. Evict a departed
        // player's setting only, so a current player can always be silenced.
        for (auto& saved : panel().preferences) {
            const auto present = [&](const openrac_chat_member& member) {
                return saved.matches(member);
            };
            if (std::none_of(
                    openrac_online.members, openrac_online.members + openrac_online.count, present
                )) {
                empty = &saved;
                break;
            }
        }
    }
    if (create && empty) {
        *empty = {player.account, player.session};
        if (player.account) {
            const int saved =
                settings::game_option(std::format("game_volume_{}", player.account), 100);
            empty->volume = std::clamp(saved & 255, 0, 200);
            empty->muted = (saved & 256) != 0;
        }
        return empty;
    }
    return nullptr;
}

void setup(const openrac_transport* stream, const std::uint8_t* body, std::size_t size) {
    openrac_peer peer{};
    if (openrac_transport_peer(stream, &peer)) {
        panel().link.setup(peer, {body, size}, static_cast<std::uint32_t>(openrac_online.session));
    }
}

void disconnect(int logout) {
    auto& p = panel();
    p.link.close();
    p.status = {};
    p.testing = false;
    p.controls = {};
    p.next_log = 0;
    for (auto& pref : p.preferences) {
        if (logout || !pref.account) {
            pref = {};
        }
    }
}

// Whether the talk controls are the game's: its window has the keyboard. A scripted run
// (OPENRAC_KEYS) drives a window that may never get the focus (a hidden test client), so its
// keys count as the focused window's.
bool focused() {
    return SDL_GetKeyboardFocus() != nullptr || !s.script.empty() || !s.script_file.empty();
}

// City voice is push to talk, regardless of the match setting.
bool push_only() {
    return (!openrac_online.match && !openrac_online.staging) || option("game_voice_push");
}

// Server state survives notice dismissal, local settings changes and microphone tests.
bool server_muted() {
    return openrac_online.now && openrac_voice_mute_seconds(openrac_online.now()) != 0;
}

// Only an eligible player with a focused game can start push to talk.
bool may_press() {
    return openrac_online.active
           && (openrac_online.match || openrac_online.staging || openrac_online.voice.lobby)
           && panel().link.ready() && openrac_online.voice.admitted && option("game_voice")
           && push_only() && !server_muted() && !option("game_voice_mute") && !s.menu_open
           && !s.photo.on
           && (!chat_captures(0) || (openrac_online.hud.views == 2 && !chat_captures(1)))
           && focused();
}

void snapshot(voice::Scene& scene) {
    const auto& view = openrac_online.voice;
    scene.revision = view.admitted ? view.revision : 0;
    scene.teams = view.mode == 2;
    scene.listener.spatial =
        view.spatial && !s.menu_open && !s.paused && option("game_voice_3d", 1);
    scene.listener.mono = option("game_voice_mono") != 0;
    std::ranges::copy(view.eye, scene.listener.eye.begin());
    std::ranges::copy(view.left, scene.listener.left.begin());
    scene.gain = static_cast<float>(option("game_voice_volume", 80, 100)) / 100;
    std::size_t count = 0;
    for (int i = 0; i < openrac_online.count; ++i) {
        auto& member = openrac_online.members[i];
        member.speaking = 0;
        auto& level = openrac_online.hud.levels[i];
        level = 0;
        // Keep silent peers in the snapshot so the mixer can distinguish blocks from departures.
        if (!scene.revision || (member.session == openrac_online.session && member.voice != 2)) {
            continue;
        }
        const auto id = static_cast<std::uint32_t>(member.session);
        if (member.session == openrac_online.session) {
            scene.local = id;
            scene.team = member.team;
            member.speaking = panel().status.sending;
            level = panel().status.meter;
            continue;
        }
        if (count >= scene.sources.size()) {
            continue;
        }
        auto& source = scene.sources[count++];
        source.session = id;
        source.team = member.team;
        const char* key = openrac_social_key(member.session);
        if (member.voice != 2 || openrac_social_blocked(key)) {
            source.volume = 0.F;
            member.speaking = false;
            continue;
        }
        if (*key && openrac_social_read() && !openrac_social_read()->locked) {
            const auto* voice = openrac_social_settings(key);
            source.volume = !voice         ? 1.F
                            : voice->muted ? 0.F
                                           : static_cast<float>(voice->volume) / 100;
        } else if (const auto* pref = preference(member, false)) {
            source.volume = pref->muted ? 0.F : static_cast<float>(pref->volume) / 100;
        }
        for (int slot = 0; slot < 24; ++slot) {
            const auto& seat = openrac_online.seats[slot];
            if (seat.session == member.session && !seat.local) {
                source.slot = slot;
                source.located = view.spatial && view.heroes[slot].valid;
                std::ranges::copy(view.heroes[slot].position, source.position.begin());
                break;
            }
        }
        const auto& speakers = panel().status.speaking;
        const auto found = std::ranges::find(speakers, id);
        member.speaking = source.volume > 0 && found != speakers.end();
        // Read the peak paired with this session in the same audio snapshot.
        if (member.speaking) {
            level = panel().status.levels[static_cast<std::size_t>(found - speakers.begin())];
        }
    }
    if (scene.teams && scene.team < 0) {
        scene.local = 0;
    }
}

void tick(int logging) {
    auto& p = panel();
    const bool on = option("game_voice") && p.link.ready();
    if (!on) {
        p.link.tick({}, false);
        p.controls = {};
        p.testing = false;
        p.status = {};
        openrac_online.hud.permission = 0;
        for (int i = 0; i < openrac_online.count; ++i) {
            openrac_online.members[i].speaking = 0;
        }
        return;
    }
    p.status = p.link.status();
    voice::Settings config{};
    snapshot(config.scene);
    config.input = option("game_voice_input", 0, 1'000'000);
    config.output = option("game_voice_output", 0, 1'000'000);
    config.push = push_only();
    config.mute = server_muted() || option("game_voice_mute") != 0;
    config.saver = option("game_voice_saver") != 0;
    config.tone = env::flag(env::Var::VoiceTone);
    config.microphone = static_cast<float>(option("game_voice_mic", 100, 200)) / 100;
    config.threshold = static_cast<float>(option("game_voice_gate", 5, 100)) / 200;
    if (!may_press()) {
        p.controls = {};
        openrac_online.voice.push = 0;
    } else if (!openrac_online.match && !openrac_online.voice.lobby) {
        p.controls.finger.reset();
    }
    if (!s.menu_open || !SDL_GetKeyboardFocus() || config.mute) {
        p.testing = false;
    }
    config.test = p.testing;
    const auto& keys = p.controls;
    config.held =
        keys.finger || keys.pad || keys.key != SDL_SCANCODE_UNKNOWN || openrac_online.voice.push;
    // The OS owns its permission dialog. Ask the lobby for help once,
    // after a denied capture attempt, even if it occurred on a map.
    auto& permission = openrac_online.hud.permission;
    if (!p.status.denied) {
        permission = 0;
    } else if (!permission && !config.mute && (config.test || !config.push || config.held)) {
        permission = 1;
    }
    p.link.tick(config, true);
    if (logging && openrac_online.now() >= p.next_log) {
        p.next_log = openrac_online.now() + 2000;
        log::info(
            "voice session={} revision={} udp={} mic={} sent={} received={} drops={} status={}",
            openrac_online.session,
            config.scene.revision,
            p.status.connected,
            p.status.input,
            p.status.sent,
            p.status.received,
            p.status.dropped,
            p.status.notice
        );
        for (const auto& source : config.scene.sources) {
            if (source.session
                && std::ranges::find(p.status.speaking, source.session)
                       != p.status.speaking.end()) {
                log::info(
                    "voice speaker={} slot={} team={}", source.session, source.slot, source.team
                );
            }
        }
    }
}

void switch_option(const char* key, const char* label, int initial = 0) {
    const int current = option(key, initial);
    if (menu_switch(label, current != 0)) {
        settings::set_game_option(key, !current);
    }
}

void volume(const char* key, const char* label, int initial, int maximum = 100) {
    const int current = option(key, initial, maximum);
    const int next = menu_percent_slider(label, {current, 0, maximum, 1});
    if (current != next) {
        settings::set_game_option(key, next);
    }
}

// Both menus use the audio worker's latest device names. A missing saved device can
// still be reset to the default, even if the last device has been unplugged.
int voice_device(int input, int selected, int by, char label[128]) noexcept {
    const auto devices = panel().link.list();
    const auto& list = input ? devices.inputs : devices.outputs;
#ifdef __ANDROID__
    constexpr const char* microphone = "Built-in if available";
#else
    constexpr const char* microphone = "System default";
#endif
    const char* name = input ? microphone : "Game audio";
    int current = 0;
    int count = 1;

    // The default is always the first choice.
    if (selected) {
        name = "Unavailable";
    }

    for (const auto& entry : list) {
        // A zero key marks the end of the snapshot.
        if (!entry.key) {
            break;
        }

        // The key survives device reordering.
        if (selected == entry.key) {
            current = count;
            name = entry.label.data();
        }

        ++count;
    }

    std::snprintf(label, 128, "%s", name);

    // No named devices and no saved override leave only the default.
    if (count == 1 && !selected) {
        return -1;
    }

    const int next = (current + by % count + count) % count;
    return next ? list[static_cast<std::size_t>(next - 1)].key : 0;
}

// Store the chosen key using the same settings file as the game menu.
void device(const char* key, const char* label, int input) {
    char name[128];
    const int selected = option(key, 0, 1'000'000);
    voice_device(input, selected, 0, name);

    // Refresh the snapshot on a step in case a device was unplugged.
    if (const int by = menu_choice(label, name)) {
        const int next = voice_device(input, selected, by, name);

        if (next >= 0) {
            settings::set_game_option(key, next);
        }
    }
}

const char* warning() {
    const auto& state = panel().status;
    if (server_muted()) {
        return "Muted by server";
    }
    if (state.blocked) {
        return "Voice is blocked on this network";
    }
    if (state.secondary) {
        return "Listen only (another game has the microphone)";
    }
    if (state.denied) {
        return "Listen only (microphone not available)";
    }
    if (state.separate_failed) {
        return "Voice output unavailable";
    }
    if (openrac_online.voice.admitted && openrac_online.voice.revision) {
        for (int i = 0; i < openrac_online.count; ++i) {
            const auto& player = openrac_online.members[i];
            if (player.session == openrac_online.session && player.voice == 1) {
                return openrac_online.voice.mode == 2
                           ? "Team radio needs all local players on one team"
                           : "Waiting for local player slots";
            }
        }
    }
    if (state.notice == 1) {
        return "Waiting for a speaker slot";
    }
    if (state.notice == 2) {
        return "Muted by server";
    }
    return nullptr;
}
}  // namespace

void install_voice() {
    panel().link.reserve();
    openrac_online.voice_setup = setup;
    openrac_online.voice_tick = tick;
    openrac_online.voice_device = voice_device;
    openrac_online.voice_close = disconnect;
    openrac_online.voice_mute = [](const openrac_chat_member* player, int toggle) -> int {
        const char* key = openrac_social_key(player->session);
        if (*key && openrac_social_read() && !openrac_social_read()->locked) {
            const auto* social = openrac_social_settings(key);
            if (toggle) {
                const int volume = social ? social->volume : 100;
                (void)openrac_social_set_voice(key, volume, !social || !social->muted);
                social = openrac_social_settings(key);
            }
            return openrac_social_blocked(key) || (social && social->muted);
        }
        auto* saved = preference(*player, toggle != 0);
        if (saved && toggle) {
            saved->muted = !saved->muted;
            save_preference(*saved);
        }
        return saved && saved->muted;
    };
    openrac_online.network = [](std::uint64_t* received, std::uint64_t* expected) {
        return panel().link.network(*received, *expected);
    };
    openrac_online.state_send = [](const std::uint8_t* body, std::size_t size) -> int {
        return panel().link.send_state({body, size});
    };
    openrac_online.state_receive = [](std::uint8_t* body, std::size_t capacity, unsigned* dropped) {
        return panel().link.receive_state({body, capacity}, *dropped);
    };
}

void close_voice() {
    disconnect(1);
}

void mix_voice(std::span<float> output, float gain) {
    panel().link.mix(output, gain);
}

bool voice_event(const SDL_Event& event, bool talk_button) {
    auto& c = panel().controls;
    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST
        || event.type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
        c = {};
        return false;
    }
    // A different finger may already be steering the on-screen pad. Track this
    // finger independently of the drawer's single ImGui pointer.
    if (talk_button && (openrac_online.match || openrac_online.voice.lobby) && !c.finger
        && may_press()) {
        c.finger = event.tfinger.fingerID;
        return true;
    }
    if ((event.type == SDL_EVENT_FINGER_UP || event.type == SDL_EVENT_FINGER_CANCELED
         || event.type == SDL_EVENT_FINGER_MOTION)
        && c.finger == event.tfinger.fingerID) {
        if (event.type != SDL_EVENT_FINGER_MOTION) {
            c.finger.reset();
        }
        return true;
    }
    if (event.type == SDL_EVENT_GAMEPAD_REMOVED && c.pad == event.gdevice.which) {
        c.pad = 0;
    }
    if (event.type == SDL_EVENT_KEY_UP && c.key != SDL_SCANCODE_UNKNOWN
        && c.key == event.key.scancode) {
        c.key = SDL_SCANCODE_UNKNOWN;
        return true;
    }
    if (event.type != SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.type != SDL_EVENT_GAMEPAD_BUTTON_UP
        && event.type != SDL_EVENT_KEY_DOWN) {
        return false;
    }
    if (!may_press()) {
        return false;
    }
    if (event.type == SDL_EVENT_KEY_DOWN) {
        if (!event.key.repeat && shortcuts::hit(shortcuts::Id::PushToTalk, event.key)) {
            c.key = event.key.scancode;
            return true;
        }
        return false;
    }
    const auto selected = static_cast<std::size_t>(option("game_voice_pad", 0, 5));
    if (match_buttons::talk[selected] == SDL_GAMEPAD_BUTTON_DPAD_DOWN) {
        // Outside plain play talk needs Select held, so letting go of it ends talk there.
        if (event.type == SDL_EVENT_GAMEPAD_BUTTON_UP
            && event.gbutton.button == SDL_GAMEPAD_BUTTON_BACK && c.pad == event.gbutton.which
            && !dpad_free(event.gbutton.which)) {
            c.pad = 0;
            return false;
        }
        if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN
            && event.gbutton.button == SDL_GAMEPAD_BUTTON_DPAD_DOWN
            && !dpad_chord(event.gbutton.which)) {
            return false;
        }
    }
    if (event.gbutton.button != match_buttons::talk[selected]) {
        return false;
    }
    if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
        c.pad = event.gbutton.which;
    } else if (c.pad == event.gbutton.which) {
        c.pad = 0;
    }
    return true;
}

// The per-view HUD uses the same roster snapshot as playback. Keep the
// touch control and any permission warning off the lobby's modal screens.
void update_voice_hud() {
    auto& hud = openrac_online.hud;
    const auto& p = panel();
    hud.voice = hud.visible && p.link.ready() && option("game_voice");
    hud.warning = hud.voice ? warning() : nullptr;
    hud.trouble = p.link.ready() && option("game_voice") ? warning() : nullptr;
    hud.talk = hud.voice && hud.touch && may_press();
    hud.held = hud.talk && p.controls.finger.has_value();
    hud.pressed =
        hud.voice
        && (p.controls.finger || p.controls.pad || p.controls.key != SDL_SCANCODE_UNKNOWN);
    hud.waiting = hud.voice && p.status.notice == 1;
    hud.udp_blocked = hud.voice && p.status.blocked;
    hud.mic_off = hud.voice
                  && (p.status.denied || p.status.secondary || server_muted()
                      || p.status.notice == 2 || option("game_voice_mute"));
}

const char* voice_udp_status() {
    const auto& p = panel();
    if (!p.link.ready()) {
        return "Voice UDP unavailable";
    }
    if (!option("game_voice")) {
        return "Voice UDP idle";
    }
    return p.status.blocked     ? "Voice UDP blocked"
           : p.status.connected ? "Voice UDP connected"
                                : "Voice UDP connecting";
}

void voice_menu_tick() {
    auto& p = panel();
    if (s.menu_open && p.link.ready()) {
        if (p.last_panel < ImGui::GetFrameCount() - 1) {
            p.testing = false;
        }
        // A paused game can still adjust volume, stop capture and test input.
        tick(0);
    }
}

void voice_panel(bool controls) {
    if (controls) {
        const int index = option("game_voice_pad", 0, 5);
        const int by = menu_choice("Push to talk", pad_names[static_cast<std::size_t>(index)]);
        if (by) {
            const int chat = match_buttons::resolve(option("game_chat_pad", 0, 3), index);
            settings::set_game_option(
                "game_voice_pad",
                match_buttons::step(
                    match_buttons::talk,
                    index,
                    by,
                    match_buttons::quick[static_cast<std::size_t>(chat)]
                )
            );
        }
        return;
    }
    auto& p = panel();
    p.last_panel = ImGui::GetFrameCount();
    switch_option("game_voice", "Voice chat");
    if (!p.link.ready()) {
        menu_note("This server has no secure voice.");
        return;
    }
    if (!option("game_voice")) {
        return;
    }
    if (const char* reason = warning()) {
        menu_note(reason);
        // Timed restrictions count down even when the player dismisses the notice.
        if (server_muted()) {
            const int seconds = openrac_voice_mute_seconds(openrac_online.now());
            if (seconds > 0) {
                menu_note(std::format("Microphone off for {} more seconds", seconds).c_str());
            }
        }
#ifdef _WIN32
        if (p.status.denied) {
            menu_note("Allow desktop apps under Privacy & security > Microphone.");
        }
#endif
    } else if (!p.status.connected) {
        menu_note("Checking UDP...");
    } else if (!openrac_online.voice.admitted) {
        menu_note("Join a game room to talk.");
    } else if (!openrac_online.voice.revision) {
        menu_note("Waiting for the room's voice list.");
    } else {
        menu_note(
            openrac_online.voice.mode == 2 ? "Team radio. All local players must share a team."
                                           : "Everyone in this room can hear you."
        );
    }
    switch_option("game_voice_mute", "Mute me");
    const bool lobby = !openrac_online.match && !openrac_online.staging;
    const bool push = push_only();
    if (lobby) {
        menu_note("Hold to talk in the lobby. Voice detection is for games only.");
    }
    if (menu_choice("Talk mode", push ? "Push to talk" : "Voice detection", true, true, !lobby)) {
        settings::set_game_option("game_voice_push", !push);
    }
    if (push) {
        menu_note(
            std::format(
                "Hold {} or {}. Change bindings in Controls.",
                shortcuts::label(shortcuts::Id::PushToTalk),
                pad_names[static_cast<std::size_t>(option("game_voice_pad", 0, 5))]
            )
                .c_str()
        );
    }
    device("game_voice_input", "Microphone", 1);
    device("game_voice_output", "Output", 0);
    volume("game_voice_mic", "Mic volume", 100, 200);
    volume("game_voice_gate", "Detection level", 5);
    ImGui::ProgressBar(std::clamp(p.status.meter * 2.F, 0.F, 1.F), {-1, dp(8)}, "");
    // The same restriction applies to loopback and normal talk.
    if (menu_switch(
            "Test microphone locally", p.testing, !server_muted() && !option("game_voice_mute")
        )) {
        p.testing = !p.testing;
    }
    menu_note("Use headphones to avoid echo. Mic tests stay on this device.");
    volume("game_voice_volume", "Voice volume", 80);
    switch_option("game_voice_3d", "3D sound", 1);
    switch_option("game_voice_mono", "Mono voice");
    menu_switch("Nearby enemies", false, false);
    menu_note("Enemy voice is unavailable in team games.");
    switch_option("game_voice_saver", "Data saver");
}

void voice_player(const openrac_chat_member& player) {
    if (!panel().link.ready() || !openrac_online.voice.revision
        || player.session == openrac_online.session) {
        return;
    }
    if (player.voice != 2) {
        menu_note(player.voice ? "Voice unavailable for these seats" : "No voice");
        return;
    }
    const auto* saved = preference(player, false);
    const bool muted = openrac_online.voice_mute && openrac_online.voice_mute(&player, 0);
    int gain = saved ? saved->volume : 100;
    const char* key = openrac_social_key(player.session);
    const bool profile = *key && openrac_social_read() && !openrac_social_read()->locked;
    if (profile) {
        const auto* voice = openrac_social_settings(key);
        gain = voice ? voice->volume : 100;
    }
    const int next = menu_percent_slider("Player volume", {gain, 0, 200, 5}, !muted);
    if (next != gain) {
        if (profile) {
            openrac_social_set_voice(key, next, muted);
            return;
        }
        if (auto* change = preference(player, true)) {
            change->volume = next;
            save_preference(*change);
        }
    }
}
}  // namespace openrac::frontend::debug_overlay
#endif
