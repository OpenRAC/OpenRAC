// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Drive session groups through the menu's row contract, without a window or network.

#include <array>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

#include "debug/menu_multiplayer.h"
#include "debug/menu_ui.h"
#include "debug/voice.h"
#include "mpui/badges.h"
#include "openrac/mp_tab.h"
#include "openrac/player_login.h"
#if __has_include("openrac/social.h")
#include "openrac/social.h"
#endif
#include "settings.h"
#include "tests/check.h"

struct openrac_online_session openrac_online{};

namespace {
std::string selected, lines, requested;
std::array<int, MPUI_BADGES> drawn{};
int voice, chat, pings, permission, sent, choice, last_id;
openrac_mp_tab services{};

bool take_press(const char* title) {
    lines += title;
    lines += "\n";
    if (selected != title) {
        return false;
    }
    selected.clear();
    return true;
}

bool saw(std::string_view text) {
    return lines.find(text) != std::string::npos;
}

// Each press can trigger at most one handler. A new frame resets the widget ids.
void draw(void (*panel)(), const char* button = "") {
    selected = button;
    lines.clear();
    drawn.fill(0);
    ImGui::NewFrame();
    ImGui::Begin("Multiplayer");
    panel();
    ImGui::End();
    ImGui::EndFrame();
}

}  // namespace

int openrac_player_social(const char* command, char*, std::size_t) {
    requested = command;
    return 1;
}

#ifdef OPENRAC_SOCIAL_H
namespace {
openrac_social_profile profile{};
}

int openrac_social_refresh() {
    return 1;
}

const openrac_social_profile* openrac_social_read() {
    return &profile;
}

const char* openrac_social_key(std::int32_t) {
    return "";
}

int openrac_social_invisible(int enabled) {
    profile.invisible = enabled;
    return 1;
}

int openrac_social_block(const char* key) {
    requested = key;
    return 1;
}

int openrac_social_unblock(const char* key) {
    requested = key;
    return 1;
}

int openrac_social_accept(const char* id) {
    requested = id;
    return 1;
}

int openrac_social_decline(const char* id) {
    requested = id;
    return 1;
}

int openrac_social_open(const char* id) {
    requested = id;
    return 1;
}
#endif

namespace openrac::settings {
void set_game_option(std::string_view key, int value) {
    requested = key;
    choice = value;
}
}  // namespace openrac::settings

namespace openrac::frontend::debug_overlay {

float dp(float size) {
    return size;
}

const ui_colors::Colors& ui() {
    static const ui_colors::Colors palette;
    return palette;
}

void menu_badge(int id, ImU32 ink, ImVec2, float side) {
    CHECK(ink && id >= 0 && id < MPUI_BADGES && side > 0);
    ++drawn[static_cast<std::size_t>(id)];
}

bool menu_row(
    const char* title, ImU32, const RowRight& right, float width, const char*, const RowExtra* extra
) {
    if (extra && extra->icon) {
        extra->icon(nullptr, {0, 0}, 16);
    }
    if (right) {
        right(ImGui::GetWindowDrawList(), {320, 16});
    }
    // Four icon cells are reserved even with no platform name.
    if (drawn[MPUI_OTHER] && std::string_view(title) == "Rivet") {
        CHECK(width >= ImGui::GetFontSize() * 5 + ImGui::CalcTextSize("Deck").x);
    }
    return take_press(title);
}

bool menu_row(const char* title, ImU32) {
    return take_press(title);
}

bool menu_button(const char* title) {
    return take_press(title);
}

bool menu_switch(const char* title, bool, bool enabled, const RowExtra*) {
    return enabled && take_press(title);
}

void menu_note(const char* line, ImU32) {
    lines += line;
    lines += "\n";
}

void menu_heading(const char* title) {
    lines += title;
}

int menu_choice(
    const char* title, const std::string& value, bool, bool, bool, const char*, const RowExtra*
) {
    lines += value;
    return take_press(title);
}

const char* voice_udp_status() {
    return "Voice UDP connected";
}

void voice_player(const openrac_chat_member& player) {
    last_id = player.session;
}

}  // namespace openrac::frontend::debug_overlay

namespace {
namespace tab = openrac::frontend::debug_overlay::multiplayer;

void player_test() {
    auto& online = openrac_online;
    online.active = online.session = online.host = 1;
    online.tab = &services;
    auto& member = online.members[0];
    online.count = 1;
    member.session = 8;
    member.account = 42;
    member.team = 6;
    member.voice = 2;
    member.card = {2, 3, 5, 1, "", "1.9.1", "abcd", "none"};
    std::strcpy(member.name, "Rivet");
    online.seats[1] = {8, 1, 6};
    online.mute = [](std::int32_t id) {
        chat = id;
    };
    online.mute_ping = [](std::int32_t id, int local) {
        CHECK(id == 8);
        pings |= 1 << local;
    };
    online.voice_mute = [](const openrac_chat_member* p, int toggle) {
        CHECK(p->session == 8);
        voice ^= toggle;
        return voice;
    };
    draw(tab::players, "Rivet");
    CHECK(saw("1.9.1") && saw("abcd") && saw("Official build") && saw("Mods none"));
    CHECK(drawn[MPUI_TEAM + 6] && drawn[MPUI_PHONE] && drawn[MPUI_TOUCH]);
    draw(tab::players, "Mute P2 pings");
    CHECK(pings == 2 && !voice && !chat);
    draw(tab::players, "Mute chat");
    CHECK(chat == 8 && !voice);
    draw(tab::players, "Mute voice");
    CHECK(voice == 1 && last_id == 8);
    member.card.visibility = 1;
    draw(tab::players);
    CHECK(!saw("abcd") && !saw("1.9.1") && !drawn[MPUI_PHONE] && drawn[MPUI_HIDDEN]);
    draw(tab::players, "Block account");
    draw(tab::players, "Confirm action");
    CHECK(requested == "block 42");
    member.card.visibility = 2;
    member.card.platform = 4;
    std::strcpy(member.card.other, "Deck");
    draw(tab::players);
    CHECK(drawn[MPUI_OTHER] && saw("Rivet"));
}

// Opening one report shows its text and movement times and pages through the last minute.
void evidence_test() {
    static openrac_report_detail report{};
    report.id = 17;
    report.subject = report.sender[0] = 8;
    report.count = report.traffic = 1;
    std::strcpy(report.chat[0], "100% ready");
    report.traffic_ms[0] = 1234;
    report.samples = 60;
    report.state[0].age_ms = 59'999;
    report.state[0].flags = 5;
    report.state[59].has_health = 1;
    report.state[59].health = 12.5f;
    services.item = [](int page, int index, openrac_tab_case* row) {
        CHECK(page == OPENRAC_TAB_REPORTS);
        row->id = report.id;
        std::strcpy(row->player, "Rivet");
        return index == 0 ? 1 : 0;
    };
    services.evidence = [](int id) {
        CHECK(id == report.id);
        return 1;
    };
    services.detail = [](int id) -> const openrac_report_detail* {
        return id == report.id ? &report : nullptr;
    };
    draw(tab::admin, "View evidence");
    CHECK(saw("Rivet    100% ready") && saw("1.234") && saw("1 of 12"));
    CHECK(saw("59.999 s") && saw("speed, fire rate") && saw("HP unknown"));
    CHECK(!saw("HP 12.50"));
    for (int page = 1; page < 12; ++page) {
        draw(tab::admin, "Observations");
    }
    CHECK(saw("HP 12.50") && !saw("59.999 s"));
    draw(tab::admin, "Hide evidence");
    CHECK(!saw("100% ready") && !saw("HP 12.50"));
    services.item = [](int, int, openrac_tab_case*) {
        return 0;
    };
}

void moderation_test() {
    auto& f = openrac_online.filters;
    f.actions = 11;
    f.label = [](std::int32_t id, int op) -> const char* {
        return id != 8 ? nullptr : op == 6 ? "Report" : op == 0 && permission ? "Kick" : nullptr;
    };
    f.run = [](std::int32_t, int op) {
        sent = op + 1;
        return 1;
    };
    CHECK(!tab::can_admin());
    permission = 1;
    CHECK(tab::can_admin());
    draw(tab::admin, "Rivet");
    CHECK(drawn[MPUI_OTHER] && saw("Rivet"));
    draw(tab::admin, "Kick");
    permission = 0;
    draw(tab::admin, "Confirm action");
    CHECK(!sent && !tab::can_admin());
    permission = 1;
    draw(tab::admin, "Rivet");
    CHECK(drawn[MPUI_OTHER] && saw("Rivet"));
    draw(tab::admin, "Kick");
    draw(tab::admin, "Confirm action");
    CHECK(sent == 1);
    services.reason = [](int id) -> const char* {
        return id == 0 ? "Cheating" : nullptr;
    };
    services.issuer = [] {
        return "Account service";
    };
    services.report = [](std::int32_t id, int category, const char* note, int share) {
        CHECK(id == 8 && !category && !*note && !share);
        sent = 7;
        return 1;
    };
    draw(tab::players, "Rivet");
    draw(tab::players, "Report");
    CHECK(saw("Cheating"));
    draw(tab::players, "Send report");
    CHECK(sent == 7);
    services.report = nullptr;
    sent = 0;
    draw(tab::players, "Rivet");
    draw(tab::players, "Report");
    CHECK(!saw("Cheating"));
    draw(tab::players, "Confirm action");
    CHECK(sent == 7);

    // Request one snapshot per grant of server access. A partial page is a lower bound.
    permission = 0;
    services.operator_access = [] {
        return permission;
    };
    services.total = [](int list, int* page, int* more) {
        CHECK(list == OPENRAC_TAB_REPORTS);
        *page = 0;
        *more = 1;
        return choice ? 16 : -1;
    };
    services.ask = [](int list, int page) {
        CHECK(list == OPENRAC_TAB_REPORTS && page == 0);
        ++sent;
        return 1;
    };
    services.item = [](int, int, openrac_tab_case*) {
        return 0;
    };
    CHECK(!tab::can_admin());
    permission = 1;
    draw(tab::admin);
    draw(tab::admin);
    CHECK(sent == 8);
    choice = 1;
    draw(tab::admin);
    CHECK(saw("Pending reports    16+"));
    evidence_test();
    CHECK(saw("Games") || saw("Server"));
    permission = OPENRAC_TAB_READS_REPORTS;
    draw(tab::admin);
    CHECK(saw("Pending reports    16+") && !saw("Server"));
    permission = 0;
    CHECK(!tab::can_admin());
}

void command_test() {
    services.powers = [](std::int32_t id) {
        CHECK(id == 8);
        return static_cast<unsigned>(permission);
    };
    services.game_mutes = [] {
        return 1;
    };
    services.ip_warning = [] {
        return "Shared addresses";
    };
    services.length = [](int index, const char** label) {
        if (index < 0 || index > 1) {
            return -1;
        }
        if (label) {
            *label = index ? "1 day" : "10 min";
        }
        return index ? 1440 : 10;
    };
    services.operator_access = [] {
        return 0;
    };
    services.moderate = [](std::int32_t id, int op, int minutes, int team, const char* reason) {
        CHECK(id == 8 && !team && std::string_view(reason) == "Cheating");
        CHECK(op == OPENRAC_TAB_BAN_NETWORK && minutes == 1440);
        ++sent;
        return 1;
    };
    sent = 0;
    permission = 1 << OPENRAC_TAB_REPORT;
    CHECK(!tab::can_admin());
    permission |= 1 << OPENRAC_TAB_MUTE_CHAT;
    CHECK(tab::can_admin());
    draw(tab::admin, "Rivet");
    draw(tab::admin, "Mute chat");
    CHECK(saw("Until this game ends") && !saw("10 min") && !saw("Ban account"));
    permission = 1 << OPENRAC_TAB_BAN_NETWORK;
    draw(tab::admin, "Confirm action");
    CHECK(!sent);
    draw(tab::admin, "Ban network");
    CHECK(saw("10 min") && saw("Shared addresses"));
    draw(tab::admin, "Length");
    draw(tab::admin, "Confirm action");
    CHECK(saw("1 day") && sent == 1);
}

void service_test() {
    services.connection = [] {
        openrac_tab_link info{};
        info.server_ms = 54;
        info.host_ms = 120;
        info.loss = 3.25;
        info.udp = info.running = info.bound = info.tls = 1;
        std::memset(info.certificate, 'a', 64);
        std::memset(info.server_key, 'b', 64);
        return info;
    };
    draw(tab::connection);
    CHECK(saw("54 ms") && saw("120 ms") && saw("Packet loss") && saw("UDP connected"));
    CHECK(saw("TLS encrypted") && saw("aaaaaaaaaaaaaaaa") && saw("bbbbbbbbbbbbbbbb"));
    draw(tab::filters, "Show games with voice");
    CHECK(requested == "game_list_voice" && choice);
    services.count = [](int) {
        return 1;
    };
    services.name = [](int, int) {
        return "Max ping";
    };
    services.choice = [](int, int) {
        return 0;
    };
    services.value = [](int, int, int) {
        return "100 ms";
    };
    services.step = [](int host, int row, int by) {
        choice = host + row + by;
        return 1;
    };
    draw(tab::hosting, "Max ping");
    CHECK(saw("100 ms") && choice == 2);
    services.invitation = [](int i, openrac_tab_invite* invite) {
        *invite = {123, 19, 2, 8, "Ratchet", "Blackwater", "CTF"};
        return i == 0 ? 1 : 0;
    };
    services.answer = [](std::uint64_t id, int accept) {
        CHECK(id == 123);
        sent = 10 + accept;
        return 1;
    };
    services.contacts = [](openrac_tab_contact* rows, const char*) {
        rows[0] = {55, 1, "Skidd"};
        return 1;
    };
    openrac_online.host = 0;
    draw(tab::invites, "Join game");
    CHECK(sent == 11 && saw("Blackwater") && saw("19 s left"));
#ifdef OPENRAC_SOCIAL_H
    std::strcpy(profile.name, "Skidd");
    std::strcpy(profile.tag, "A1BC");
    profile.device_count = profile.trustees = 1;
    std::strcpy(profile.devices[0].label, "1234");
    draw(tab::account, "Invisible");
    CHECK(profile.invisible && saw("A1BC"));
    draw(tab::account);
    CHECK(saw("Trusted contacts") && saw("1234"));
#else
    draw(tab::friends);
    CHECK(saw("Skidd") && saw("Online"));
    draw(tab::blocked, "Unblock");
    CHECK(requested == "unblock 55");
#endif
}

}  // namespace

int main() {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {480, 720};
    io.Fonts->Build();
    player_test();
    moderation_test();
    command_test();
    service_test();
    ImGui::DestroyContext();
    return openrac::test::result();
}
