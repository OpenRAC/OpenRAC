// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Session settings and actions shared by the desktop menu and the touch drawer.

#include "debug/menu_multiplayer.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

#include "debug/menu_ui.h"
#ifdef OPENRAC_VOICE
#include "debug/voice.h"
#endif
#include "mpui/badges.h"
#include "openrac/game_host.h"
#include "openrac/mp_tab.h"
#include "openrac/player_login.h"
#if __has_include("openrac/social.h")
#include "openrac/social.h"
#endif
#include "settings.h"

namespace openrac::frontend::debug_overlay::multiplayer {
namespace {

// The first nine commands are the server's ordinary moderation permissions.
constexpr int kReport = OPENRAC_TAB_REPORT;
constexpr int kHostBlock = 9;
constexpr int kLists = 3;

struct Contacts {
    std::array<openrac_tab_contact, 32> rows{};
    int count = -1;
    bool asked = false;
};

struct Selection {
    int session = 0;
    std::uint64_t account = 0;
    int action = -1;
    int reason = 0, length = 0, team = 0;
    bool share = false;
    char note[257]{};

    bool matches(const openrac_chat_member& player) const {
        return session == player.session && account == player.account;
    }
};

struct Session {
    int owner = 0;
    Selection player, admin;
    std::array<Contacts, kLists> contacts;
    int page = OPENRAC_TAB_REPORTS;
    int confirm = -1;
    int evidence_id = 0;      // Only one report can hold the evidence buffer.
    int sample_page = 0;      // Five observations per page.
    double requested_at = 0;  // Allow a retry if the report has already been reviewed.
    bool asked_reports = false, edit = false;
    int length = 0;
    std::string code;
    char notice[257]{}, reason[129]{};
    std::string feedback;
    double until = 0;
};

Session& state() {
    static Session data;
    // Never carry a pending confirmation into the next connection.
    if (data.owner != openrac_online.session) {
        data = {};
        data.owner = openrac_online.session;
    }
    return data;
}

void result(bool ok) {
    state().feedback =
        ok ? "Request sent" : "Could not send. Check your connection and permissions.";
    state().until = ImGui::GetTime() + 3;
}

void feedback() {
    if (state().until > ImGui::GetTime()) {
        menu_note(state().feedback.c_str());
    }
}

// A bounded social command always uses the account id confirmed by the launcher or roster.
bool change(std::string_view action, std::uint64_t account) {
    if (!account || account > INT32_MAX) {
        return false;
    }
    char reply[64]{};
    return openrac_player_social(
        std::format("{} {}", action, account).c_str(), reply, sizeof reply
    );
}

void refresh_blocks() {
    state().contacts = {};
    if (const auto* api = openrac_online.tab; api && api->blocks_changed) {
        api->blocks_changed();
    }
}

void contact_list(int which) {
    constexpr std::array names = {"buddies", "clanInbox", "ignored"};
    auto& data = state().contacts[static_cast<std::size_t>(which)];
    const auto* api = openrac_online.tab;
    if (api && api->contacts && (menu_row("Refresh", ui().gold) || !data.asked)) {
        data.asked = true;
        data.count = api->contacts(data.rows.data(), names[static_cast<std::size_t>(which)]);
    }
    if (data.count < 0 || data.count > static_cast<int>(data.rows.size())) {
        menu_note("Sign in through the launcher to see this list.");
        return;
    }
    if (!data.count) {
        menu_note(
            which == 0   ? "No friends yet"
            : which == 1 ? "No invitations"
                         : "No blocked players"
        );
    }
    for (int i = 0; i < data.count; ++i) {
        const auto& row = data.rows[static_cast<std::size_t>(i)];
        ImGui::PushID(row.id);
        if (which == 0) {
            menu_note(
                std::format("{}    {}", row.name, row.online ? "Online" : "Offline").c_str(),
                row.online ? ui().gold : ui().soft
            );
        } else {
            menu_note(row.name, ui().gold);
            const bool accept = which == 1 && menu_row("Join clan");
            if (accept || menu_row(which == 1 ? "Decline" : "Unblock")) {
                const bool ok = change(
                    which == 2 ? "unblock"
                    : accept   ? "acceptClan"
                               : "dismissClan",
                    row.id
                );
                if (ok) {
                    refresh_blocks();
                }
                result(ok);
                ImGui::PopID();
                break;
            }
        }
        ImGui::PopID();
    }
    feedback();
}

#ifdef OPENRAC_SOCIAL_H
// The launcher owns the snapshot. Re-read it after every successful mutation.
const openrac_social_profile* profile() {
    if (menu_row("Refresh account", ui().gold)) {
        result(openrac_social_refresh());
    }
    feedback();
    return openrac_social_read();
}

std::string person(const openrac_social_person& p) {
    return std::format("{} #{}", *p.name ? p.name : "Player", p.tag);
}
#endif

// Use a single stable id per session. An ellipsis keeps long names clear of the marks.
bool player_row(const openrac_chat_member& player, bool selected) {
    const auto& card = player.card;
    const auto marks = mpui_marks(card.visibility, card.platform, card.input, card.other);
    const bool own = player.session == openrac_online.session;
    const int team = player.team;
    RowExtra extra;
    if (mpui_team_ink(team)) {
        extra.icon = [team](ImDrawList*, ImVec2 at, float side) {
            menu_badge(MPUI_TEAM + team, mpui_team_ink(team) | 0xFF000000u, at, side);
        };
    }
    const float side = ImGui::GetFontSize() * 1.25f;
    const bool quiet = player.voice == 2 && !own && openrac_online.voice_mute
                       && openrac_online.voice_mute(&player, 0);
    const int icons[] =
        {marks.input,
         marks.platform,
         player.speaking ? MPUI_TALKING
         : quiet         ? MPUI_QUIET
                         : MPUI_NONE,
         own                                     ? MPUI_SELF
         : player.session == openrac_online.host ? MPUI_HOST
                                                 : MPUI_NONE};
    const float label_width = ImGui::CalcTextSize(marks.label).x;
    const auto right = [&](ImDrawList* draw, ImVec2 edge) {
        for (int icon : icons) {
            // Reserve the short platform name with its question mark, outside the name's ellipsis.
            if (icon == MPUI_OTHER && label_width > 0) {
                edge.x -= label_width;
                draw->AddText(
                    {edge.x, edge.y - ImGui::GetFontSize() * 0.5f}, ui().gold, marks.label
                );
            }
            if (icon >= 0) {
                edge.x -= side;
                menu_badge(
                    icon,
                    icon == MPUI_TALKING ? ui().amber : ui().gold,
                    {edge.x, edge.y - side / 2},
                    side
                );
            }
        }
    };
    return menu_row(
        player.name,
        selected || own ? ui().gold : ui().text,
        right,
        side * 4 + label_width,
        "person",
        &extra
    );
}

void details(const openrac_chat_member& player) {
    const auto& card = player.card;
    if (card.visibility == 2) {
        menu_note(
            std::format("{}    {} build", card.version, card.official ? "Official" : "Custom")
                .c_str(),
            ui().gold
        );
        menu_note(
            std::format(
                "Commit {}    Mods {}",
                *card.build ? card.build : "unknown",
                *card.mods ? card.mods : "unknown"
            )
                .c_str()
        );
        if (card.platform == 4 && *card.other) {
            menu_note(card.other);
        }
    } else {
        menu_note(card.visibility == 1 ? "Player card hidden" : "No player card");
    }
    if (player.ping_ms_plus_one > 0) {
        menu_note(std::format("Server ping   {} ms", player.ping_ms_plus_one - 1).c_str());
    }
}

void block_player(const openrac_chat_member& player) {
    bool ok = false;
#ifdef OPENRAC_SOCIAL_H
    const char* key = openrac_social_key(player.session);
    if (*key) {
        ok = openrac_social_block(key);
    } else
#endif
    {
        ok = change("block", player.account);
    }
    if (ok) {
        refresh_blocks();
        // Legacy servers have only local per-channel controls.
        if (!openrac_online.tab || !openrac_online.tab->blocks_changed) {
            if (openrac_online.mute && !player.muted) {
                openrac_online.mute(player.session);
            }
            if (openrac_online.voice_mute && !openrac_online.voice_mute(&player, 0)) {
                openrac_online.voice_mute(&player, 1);
            }
            for (int seat = 0; seat < 2; ++seat) {
                if (openrac_online.mute_ping && !(player.ping_muted & (1u << seat))) {
                    openrac_online.mute_ping(player.session, seat);
                }
            }
        }
    }
    result(ok);
}

// Keep the two seats and all three channels independent.
void local_controls(const openrac_chat_member& player) {
    if (openrac_online.mute && menu_switch("Mute chat", player.muted)) {
        openrac_online.mute(player.session);
    }
#ifdef OPENRAC_VOICE
    if (player.voice == 2 && openrac_online.voice_mute
        && menu_switch("Mute voice", openrac_online.voice_mute(&player, 0))) {
        openrac_online.voice_mute(&player, 1);
    }
    voice_player(player);
#endif
    if (openrac_online.mute_ping && openrac_online.host) {
        const bool pair = std::ranges::any_of(openrac_online.seats, [&](const auto& seat) {
            return seat.session == player.session && seat.local == 1;
        });
        for (int local = 0; local < (pair ? 2 : 1); ++local) {
            const char* label = !pair ? "Mute pings" : local ? "Mute P2 pings" : "Mute P1 pings";
            if (menu_switch(label, (player.ping_muted & (1u << local)) != 0)) {
                openrac_online.mute_ping(player.session, local);
            }
        }
    }
}

// Let the server define both lists. The last duration may mean permanent.
const char* reason_choice(int& index, const openrac_mp_tab& api) {
    const char* current = api.reason(index);
    if (!current) {
        return nullptr;
    }
    const int step = menu_choice("Reason", current, index > 0, api.reason(index + 1) != nullptr);
    if (step && api.reason(index + step)) {
        index += step;
    }
    return api.reason(index);
}

int duration_choice(int& index, const openrac_mp_tab& api) {
    const char* label = nullptr;
    if (api.length(index, &label) < 0 || !label) {
        return -1;
    }
    const int by = menu_choice("Length", label, index > 0, api.length(index + 1, nullptr) >= 0);
    if (by && api.length(index + by, nullptr) >= 0) {
        index += by;
    }
    return api.length(index, nullptr);
}

void report_fields(Selection& pick, const openrac_mp_tab& api) {
    reason_choice(pick.reason, api);
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##report", "What happened? (optional)", pick.note, sizeof pick.note);
    menu_note("Includes recent chat and available gameplay evidence.");
    if (*api.issuer()) {
        if (menu_switch("Also send to the account provider", pick.share)) {
            pick.share = !pick.share;
        }
        menu_note(api.issuer());
    } else {
        pick.share = false;
    }
}

// Report is a player action. Only permitted moderation commands appear here.
constexpr std::array<const char*, OPENRAC_TAB_BAN_IP + 1> kCommands =
    {"Kick player",
     "Mute chat",
     "Mute voice",
     "Ban account",
     "Ban device",
     "Ban network",
     nullptr,
     "Grant server admin",
     "Revoke server admin",
     "Require name change",
     "Change team",
     "Ban IP address"};

bool permitted(unsigned powers, int op) {
    return static_cast<unsigned>(op) < kCommands.size() && kCommands[static_cast<std::size_t>(op)]
           && (powers & (1u << op));
}

void moderation(const openrac_mp_tab& api, const openrac_chat_member& player, Selection& pick) {
    const auto powers = api.powers(player.session);
    for (int i = 0; i <= OPENRAC_TAB_BAN_IP; ++i) {
        if (permitted(powers, i) && menu_row(kCommands[static_cast<std::size_t>(i)])) {
            pick = {player.session, player.account, i};
        }
    }
    const int op = pick.action;
    if (!permitted(powers, op)) {
        pick.action = -1;
        return;
    }
    menu_note(
        std::format("{}    {}", kCommands[static_cast<std::size_t>(op)], player.name).c_str(),
        ui().gold
    );
    const bool assignment =
        op == OPENRAC_TAB_TEAM || op == OPENRAC_TAB_GRANT || op == OPENRAC_TAB_REVOKE;
    const char* reason =
        assignment ? kCommands[static_cast<std::size_t>(op)] : reason_choice(pick.reason, api);
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##custom_reason", "Custom reason (optional)", pick.note, 129);
    if (*pick.note) {
        reason = pick.note;
    }
    int minutes = 0;
    if (op == OPENRAC_TAB_TEAM) {
        if (menu_choice("Move to", pick.team ? "Team 2" : "Team 1")) {
            pick.team ^= 1;
        }
    } else if ((op == OPENRAC_TAB_MUTE_VOICE || op == OPENRAC_TAB_MUTE_CHAT) && api.game_mutes()) {
        menu_note("Until this game ends");
    } else if (op != OPENRAC_TAB_GRANT && op != OPENRAC_TAB_REVOKE && op != OPENRAC_TAB_KICK) {
        minutes = duration_choice(pick.length, api);
    }
    if (op == OPENRAC_TAB_BAN_NETWORK || op == OPENRAC_TAB_BAN_IP) {
        menu_note(api.ip_warning(), ui().amber);
    }
    if (reason && minutes >= 0 && menu_button("Confirm action")) {
        result(api.moderate(player.session, op, minutes, pick.team, reason));
        pick = {};
    } else if (menu_row("Cancel")) {
        pick = {};
    }
}

// The server may revoke a power while the confirmation is open.
void actions(const openrac_chat_member& player, Selection& pick, bool admin_only) {
    auto& f = openrac_online.filters;
    const auto* api = openrac_online.tab;
    if (admin_only && api && api->powers) {
        moderation(*api, player, pick);
        return;
    }
    constexpr int kBlock = -2;
    bool can_block = player.account > 0 && player.account <= INT32_MAX;
#ifdef OPENRAC_SOCIAL_H
    can_block |= *openrac_social_key(player.session) != 0;
#endif
    if (!admin_only && can_block && menu_row("Block account", ui().err)) {
        pick.action = kBlock;
    }
    if (f.label && f.run) {
        for (int i = 0; i < f.actions; ++i) {
            if (admin_only != (i < kHostBlock && i != kReport)) {
                continue;
            }
            const char* label = f.label(player.session, i);
            if (label && menu_row(label)) {
                pick.action = i;
            }
        }
    }
    const bool block = pick.action == kBlock && can_block;
    const int op = pick.action;
    const char* label = block ? "Block account"
                        : op >= 0 && op < f.actions && f.label && f.run
                            ? f.label(player.session, op)
                            : nullptr;
    if (!label) {
        pick.action = -1;
        return;
    }
    const bool reporting = op == kReport && api && api->report;
    if (reporting) {
        report_fields(pick, *api);
    }
    menu_note(std::format("{}    {}", label, player.name).c_str(), ui().gold);
    if (menu_button(reporting ? "Send report" : "Confirm action")) {
        if (block) {
            block_player(player);
        } else if (reporting) {
            result(api->report(player.session, pick.reason, pick.note, pick.share));
        } else {
            result(f.run(player.session, op));
        }
        pick = {};
    } else if (menu_row("Cancel")) {
        pick = {};
    }
}

bool allowed(int session) {
    if (const auto* api = openrac_online.tab; api && api->powers) {
        const auto powers = api->powers(session);
        for (int i = 0; i <= OPENRAC_TAB_BAN_IP; ++i) {
            if (permitted(powers, i)) {
                return true;
            }
        }
        return false;
    }
    const auto& f = openrac_online.filters;
    for (int op = 0; f.run && f.label && op < std::min(f.actions, kHostBlock); ++op) {
        if (op != kReport && f.label(session, op)) {
            return true;
        }
    }
    return false;
}

void roster(bool privileged) {
    auto& pick = privileged ? state().admin : state().player;
    bool found = false;
    for (int i = 0; i < openrac_online.count; ++i) {
        const auto& player = openrac_online.members[i];
        if (!player.session || (privileged && !allowed(player.session))) {
            continue;
        }
        ImGui::PushID(player.session);
        if (player_row(player, pick.matches(player))) {
            pick = pick.matches(player) ? Selection{} : Selection{player.session, player.account};
        }
        if (pick.matches(player)) {
            found = true;
            details(player);
            if (player.session != openrac_online.session) {
                if (!privileged) {
                    local_controls(player);
                }
                actions(player, pick, privileged);
            }
        }
        ImGui::PopID();
    }
    if (!found) {
        pick = {};
    }
    feedback();
}

// A server can add filter choices without changing the group table.
void rules(bool host) {
    const auto* api = openrac_online.tab;
    if (api && api->count) {
        for (int n = 0; n < api->count(host); ++n) {
            const int choice = api->choice(host, n);
            const char* title = api->name(host, n);
            const char* value = api->value(host, n, choice);
            if (title && value) {
                if (const int by = menu_choice(title, value)) {
                    api->step(host, n, by);
                }
            }
        }
        return;
    }
    auto& f = openrac_online.filters;
    const auto option = [](const char* key, const char* label, int& current) {
        if (menu_switch(label, current)) {
            current = !current;
            settings::set_game_option(key, current);
        }
    };
    if (host) {
        option("game_host_hidden", "Hide my games from listings", f.hidden);
        option("game_host_platform", "My platform only", f.same_platform);
        option("game_host_input", "My input only", f.same_input);
        option("game_host_trusted", "Trusted players only", f.trusted);
    } else {
        option("game_list_available", "Show open games I can join", f.available);
        option("game_list_voice", "Show games with voice", f.voice);
    }
}

// A moderator reads the reports; an admin decides them.
bool manages(const openrac_mp_tab& api) {
    return api.operator_access() == OPENRAC_TAB_MANAGES;
}

// Translate every set bit into the same checks and conditions used by the observer.
template <std::size_t N>
std::string report_flags(int mask, const std::array<const char*, N>& labels) {
    std::string words;
    for (std::size_t i = 0; i < N; ++i) {
        // A single observation can explain more than one check.
        if (static_cast<unsigned>(mask) & (1u << i)) {
            if (!words.empty()) {
                words += ", ";
            }
            words += labels[i];
        }
    }
    return words.empty() ? "none" : words;
}

// Show measurements in game units and keep missing values distinct from zero.
void observation(const openrac_report_sample& sample) {
    constexpr std::array kChecks{"speed", "position jump", "fire rate", "ammo", "health", "damage"};
    constexpr std::array kContext{
        "spawn", "dead", "placed", "knockback", "delay", "loss", "riding", "stale"
    };
    const std::string hp = sample.has_health ? std::format("{:.2f}", sample.health) : "unknown";
    const auto vehicle = sample.vehicle == 255 ? "unknown" : std::to_string(sample.vehicle);
    menu_note(
        std::format(
            "{:.3f} s before    Position {:.2f}, {:.2f}, {:.2f}    HP {}",
            sample.age_ms / 1000.0,
            sample.x,
            sample.y,
            sample.z,
            hp
        )
            .c_str(),
        ui().gold
    );
    menu_note(
        std::format(
            "Weapon {}    Vehicle {}    Ammo mask {:04X}    Shot interval {} ms\n"
            "Damage {} from weapon {}    Conditions {}",
            sample.weapon,
            vehicle,
            sample.ammo_mask,
            sample.interval_ms,
            sample.damage,
            sample.damage_weapon,
            report_flags(sample.context, kContext)
        )
            .c_str()
    );
    menu_note(
        std::format("Checks raised    {}", report_flags(sample.flags, kChecks)).c_str(),
        sample.flags ? ui().amber : ui().soft
    );
}

// Display server movement times separately from the observer's last minute of samples.
void report_gameplay(const openrac_report_detail& detail) {
    if (detail.traffic) {
        std::string times;
        for (int i = 0; i < detail.traffic; ++i) {
            times += std::format("  {:.3f}", detail.traffic_ms[i] / 1000.0);
        }
        menu_note(("Server movement times in seconds before the report" + times).c_str());
    }
    // A server review or a text report may have no player observations.
    if (!detail.samples) {
        menu_note("No player observations");
        return;
    }
    constexpr int kPerPage = 5;
    const int pages = (detail.samples + kPerPage - 1) / kPerPage;
    auto& page = state().sample_page;
    menu_note(
        std::format(
            "Last 60 seconds    Player slot {}    {} observations", detail.slot, detail.samples
        )
            .c_str(),
        ui().gold
    );
    menu_note("The reporting player recorded these values. Check the conditions before deciding.");
    page = std::clamp(page, 0, pages - 1);
    const int step = menu_choice(
        "Observations", std::format("{} of {}", page + 1, pages), page > 0, page + 1 < pages
    );
    page = std::clamp(page + step, 0, pages - 1);
    const int end = std::min(detail.samples, (page + 1) * kPerPage);
    for (int i = page * kPerPage; i < end; ++i) {
        observation(detail.state[i]);
    }
}

// Review the exact report id selected, even if the server replaces the list meanwhile.
void report_evidence(const openrac_mp_tab& api, const openrac_tab_case& row) {
    auto& panel = state();
    // Older servers only offer the summary.
    if (!api.evidence || !api.detail) {
        return;
    }
    const bool open = panel.evidence_id == row.id;
    if (menu_row(open ? "Hide evidence" : "View evidence")) {
        panel.evidence_id = 0;
        if (!open && api.evidence(row.id)) {
            panel.evidence_id = row.id;
            panel.requested_at = ImGui::GetTime();
            panel.sample_page = 0;
        }
    }
    if (panel.evidence_id != row.id) {
        return;
    }
    const auto* detail = api.detail(row.id);
    if (!detail) {
        // A report can disappear when another administrator reviews it.
        menu_note(
            ImGui::GetTime() - panel.requested_at < 5.0
                ? "Loading evidence..."
                : "Evidence unavailable. Refresh the report list or reopen the evidence."
        );
        return;
    }
    if (detail->count) {
        menu_note("Reported chat    May contain offensive language", ui().gold);
    } else {
        menu_note("No chat attached");
    }
    for (int i = 0; i < detail->count; ++i) {
        const int sender = detail->sender[i];
        std::string who = std::format("Player {}", sender);
        if (sender == detail->subject) {
            who = row.player;
        } else if (sender == detail->observer) {
            who = row.author;
        }
        menu_note(
            std::format(
                "{:.3f} s before    {}    {}", detail->chat_ms[i] / 1000.0, who, detail->chat[i]
            )
                .c_str(),
            ui().text
        );
    }
    report_gameplay(*detail);
}

// Keep a destructive operation attached to an entry even when the order changes.
void case_actions(const openrac_mp_tab& api, const openrac_tab_case& row) {
    auto& panel = state();
    const bool game = panel.page == OPENRAC_TAB_GAMES;
    const bool report = panel.page == OPENRAC_TAB_REPORTS;
    if (game) {
        menu_note(
            std::format("{}   {}   {}/{}", row.code, row.player, row.players, row.capacity).c_str(),
            ui().gold
        );
    } else if (report) {
        const char* reason = api.reason(row.reason);
        menu_note(
            std::format("{}   {}   by {}", row.player, reason ? reason : "Report", row.author)
                .c_str(),
            ui().gold
        );
        menu_note(
            std::format(
                "{} chat lines    {}", row.lines, row.samples ? "Gameplay attached" : "No gameplay"
            )
                .c_str()
        );
    } else {
        menu_note(
            std::format(
                "{}   {}",
                row.player,
                row.seconds < 0 ? "Permanent" : std::format("{} s left", row.seconds)
            )
                .c_str(),
            ui().gold
        );
    }
    if (*row.text) {
        menu_note(row.text);
    }
    if (report) {
        report_evidence(api, row);
        if (!manages(api)) {
            return;
        }
        const bool accept = menu_row("Accept report");
        if (accept || menu_row("Dismiss report")) {
            result(api.review(row.id, accept));
        }
        return;
    }
    const bool confirming = panel.confirm == row.id && panel.code == row.code;
    if (!row.allowed) {
        if (confirming) {
            panel.confirm = -1;
        }
        return;
    }
    if (confirming) {
        const int minutes = panel.edit ? duration_choice(panel.length, api) : 0;
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint(
            "##reason", "Reason (required)", panel.reason, sizeof panel.reason
        );
        if (*panel.reason && minutes >= 0
            && menu_button(
                game         ? "Confirm close"
                : panel.edit ? "Confirm change"
                             : "Confirm lift"
            )) {
            result(
                game         ? api.close(row.code, panel.reason)
                : panel.edit ? api.edit(row.id, minutes, panel.reason)
                             : api.lift(row.id, panel.reason)
            );
            panel.confirm = -1;
        }
        if (menu_row("Cancel")) {
            panel.confirm = -1;
        }
        return;
    }
    const bool edit = !game && api.edit && menu_row("Change length");
    if (edit || menu_row(game ? "Close game" : "Lift restriction", ui().err)) {
        panel.confirm = row.id;
        panel.code = row.code;
        panel.edit = edit;
        panel.reason[0] = 0;
        panel.length = 0;
    }
}

void admin_pages(const openrac_mp_tab& api) {
    auto& panel = state();
    constexpr std::array pages = {"Pending reports", "Games", "Restrictions"};
    int first = 0, more_reports = 0;
    const int pending = api.total(OPENRAC_TAB_REPORTS, &first, &more_reports);
    if (pending < 0 && !panel.asked_reports) {
        panel.asked_reports = true;
        api.ask(OPENRAC_TAB_REPORTS, 0);
    }
    if (pending >= 0) {
        menu_note(
            std::format("Pending reports    {}{}", first * 16 + pending, more_reports ? "+" : "")
                .c_str(),
            ui().gold
        );
    }
    if (!manages(api)) {
        panel.page = OPENRAC_TAB_REPORTS;
    } else if (const int by =
                   menu_choice("Server", pages[static_cast<std::size_t>(panel.page - 1)])) {
        panel.page = (panel.page - 1 + by + 3) % 3 + 1;
        panel.confirm = -1;
        result(api.ask(panel.page, 0));
    }
    int page = 0, more = 0;
    const int count = api.total(panel.page, &page, &more);
    if (menu_row(count < 0 ? "Load list" : "Refresh list")) {
        result(api.ask(panel.page, page));
    }
    if (count >= 0) {
        const int step = menu_choice(
            "Page", std::format("{}   ({}{})", page + 1, count, more ? "+" : ""), page > 0, more
        );
        if (step) {
            result(api.ask(panel.page, page + step));
        }
    }
    if (manages(api)) {
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint(
            "##message", "Message to everyone on the server", panel.notice, sizeof panel.notice
        );
        if (*panel.notice && menu_row("Send server notice", ui().gold)) {
            result(api.broadcast(panel.notice));
            panel.notice[0] = 0;
        }
    }
    for (int i = 0; i < count; ++i) {
        openrac_tab_case row{};
        if (api.item(panel.page, i, &row)) {
            ImGui::PushID(row.id);
            ImGui::PushID(row.code);
            case_actions(api, row);
            ImGui::PopID();
            ImGui::PopID();
        }
    }
}

}  // namespace

void clear() {
    if (state().owner) {
        state() = {};
    }
}

void players() {
    if (!openrac_online.count) {
        menu_note("Waiting for players");
    }
    roster(false);
}

bool can_admin() {
    const auto* api = openrac_online.tab;
    if (api && api->operator_access && api->operator_access()) {
        return true;
    }
    auto& panel = state();
    panel.asked_reports = false;
    panel.evidence_id = 0;
    panel.confirm = -1;
    panel.page = OPENRAC_TAB_REPORTS;
    panel.notice[0] = panel.reason[0] = 0;
    if (panel.admin.session && !allowed(panel.admin.session)) {
        panel.admin = {};
    }
    for (int i = 0; i < openrac_online.count; ++i) {
        if (allowed(openrac_online.members[i].session)) {
            return true;
        }
    }
    return false;
}

void admin() {
    const auto* api = openrac_online.tab;
    if (api && api->operator_access && api->operator_access()) {
        admin_pages(*api);
    }
    roster(true);
}

void filters() {
    rules(false);
}

void hosting() {
    rules(true);
}

void friends() {
#ifdef OPENRAC_SOCIAL_H
    if (const auto* data = profile()) {
        if (!data->friend_count) {
            menu_note("No friends yet");
        }
        for (int i = 0; i < data->friend_count && i < 32; ++i) {
            const auto& contact = data->friends[i];
            const char* status = !contact.online    ? "Offline"
                                 : contact.joinable ? "Joinable"
                                                    : "Online";
            menu_note(
                std::format("{}    {}", person(contact.player), status).c_str(),
                contact.online ? ui().gold : ui().soft
            );
            if (contact.online && *contact.presence) {
                menu_note(contact.presence);
            }
        }
        return;
    }
#endif
    contact_list(0);
}

void invites() {
    const auto* api = openrac_online.tab;
    if (api && api->invitation && api->answer) {
        openrac_tab_invite invite{};
        for (int i = 0; i < 16 && api->invitation(i, &invite); ++i) {
            ImGui::PushID(std::to_string(invite.id).c_str());
            menu_note(
                std::format("{}    {}    {} s left", invite.name, invite.map, invite.seconds)
                    .c_str(),
                ui().gold
            );
            menu_note(
                std::format("{}    {}/{}", invite.mode, invite.players, invite.capacity).c_str()
            );
            if (openrac_online.host) {
                menu_note("Return to the lobby to join.");
            }
            const bool accept = !openrac_online.host && menu_row("Join game");
            const bool decline = menu_row("Decline");
            ImGui::PopID();
            if (accept || decline) {
                result(api->answer(invite.id, accept));
                break;
            }
        }
        menu_heading("Account invites");
    }
#ifdef OPENRAC_SOCIAL_H
    if (const auto* data = profile()) {
        if (!data->inbox_count) {
            menu_note("No account invitations or requests");
        }
        for (int i = 0; i < data->inbox_count && i < 16; ++i) {
            const auto& note = data->inbox[i];
            const bool game = note.kind == OPENRAC_SOCIAL_GAME;
            const char* kind = game                               ? "Game"
                               : note.kind == OPENRAC_SOCIAL_CLAN ? "Clan"
                                                                  : "Friend request";
            menu_note(std::format("{}    {}", kind, person(note.from)).c_str(), ui().gold);
            if (*note.target) {
                menu_note(note.target);
            }
            ImGui::PushID(note.id);
            const bool accept = menu_row(game ? "Review server" : "Accept");
            const bool decline = menu_row("Decline");
            ImGui::PopID();
            if (accept || decline) {
                const std::string id = note.id;
                result(
                    decline ? openrac_social_decline(id.c_str())
                    : game  ? openrac_social_open(id.c_str())
                            : openrac_social_accept(id.c_str())
                );
                break;
            }
        }
        return;
    }
#endif
    contact_list(1);
}

void blocked() {
#ifdef OPENRAC_SOCIAL_H
    if (const auto* data = profile()) {
        if (!data->block_count) {
            menu_note("No blocked players");
        }
        for (int i = 0; i < data->block_count && i < 64; ++i) {
            const auto& entry = data->blocks[i];
            ImGui::PushID(entry.key);
            menu_note(person(entry).c_str(), ui().gold);
            const bool lift = menu_row("Unblock");
            ImGui::PopID();
            if (lift) {
                const std::string key = entry.key;
                const bool ok = openrac_social_unblock(key.c_str());
                if (ok) {
                    refresh_blocks();
                }
                result(ok);
                break;
            }
        }
        return;
    }
#endif
    contact_list(2);
}

void account() {
#ifdef OPENRAC_SOCIAL_H
    if (const auto* data = profile()) {
        menu_note(
            std::format("{} #{}", *data->name ? data->name : "Player", data->tag).c_str(), ui().gold
        );
        if (data->locked) {
            menu_note("Account locked. Open the launcher to recover it.");
        }
        if (menu_switch("Invisible", data->invisible, !data->locked)) {
            result(openrac_social_invisible(!data->invisible));
            return;
        }
        menu_heading("Recovery");
        menu_note("Recovery words set");
        menu_note("No server needs them. Type them only in the launcher.");
        menu_note(data->backup ? "Backup enabled" : "No backup");
        menu_note(std::format("Trusted contacts    {}", data->trustees).c_str());
        if (data->blocked_until > data->now) {
            menu_note("Recovery on hold");
        } else if (data->ready) {
            menu_note(data->ready > data->now ? "Recovery waiting period" : "Recovery ready");
        } else if (data->recovered) {
            menu_note("Account recovered");
        }
        menu_heading("Linked devices");
        if (!data->device_count) {
            menu_note("No linked devices");
        }
        for (int i = 0; i < data->device_count && i < 16; ++i) {
            const auto& device = data->devices[i];
            menu_note(
                std::format("{}{}", device.label, device.current ? "    This device" : "").c_str()
            );
        }
        return;
    }
#endif
    for (int i = 0; i < openrac_online.count; ++i) {
        const auto& player = openrac_online.members[i];
        if (player.session == openrac_online.session) {
            menu_note(player.name, ui().gold);
            menu_note(player.account ? "Manage your account in the launcher." : "Guest");
            return;
        }
    }
    menu_note("No account information available");
}

void connection() {
    const auto* api = openrac_online.tab;
    if (!api || !api->connection) {
        return;
    }
    const auto link = api->connection();
    if (link.seconds > 0) {
        menu_note(std::format("Reconnecting    {} s left", link.seconds).c_str(), ui().amber);
    }
    const auto ping = [](const char* label, int time) {
        menu_note(
            std::format("{}    {}", label, time >= 0 ? std::format("{} ms", time) : "No sample")
                .c_str()
        );
    };
    ping("Server", link.server_ms);
    if (openrac_online.host) {
        ping("Host", link.host_ms);
    }
    menu_note(
#ifdef OPENRAC_VOICE
        link.udp < 0 ? voice_udp_status() :
#endif
        link.udp <= 0                 ? "UDP unavailable"
        : !link.running               ? "UDP idle"
        : !link.bound                 ? "UDP connecting"
        : link.relay && !link.healthy ? "UDP interrupted"
                                      : "UDP connected",
        ui().gold
    );
    if (link.loss >= 0 && link.loss <= 100) {
        menu_note(
            std::format(
                "Packet loss    {:.1f}%   ({} received, {} missing)",
                link.loss,
                link.received,
                link.missing
            )
                .c_str()
        );
    } else {
        menu_note("Packet loss    No sample");
    }
    menu_note(
        link.tls ? (*link.protocol ? link.protocol : "TLS encrypted") : "No TLS encryption",
        link.tls ? ui().gold : ui().err
    );
    const auto fingerprint = [](const char* label, std::string_view digits) {
        if (digits.size() == 64) {
            menu_heading(label);
            // Keep the entire digest readable in a narrow drawer.
            for (std::size_t offset = 0; offset < digits.size(); offset += 16) {
                menu_note(std::string(digits.substr(offset, 16)).c_str());
            }
        }
    };
    if (link.tls) {
        fingerprint("Certificate fingerprint", link.certificate);
        fingerprint("Server key", link.server_key);
    }
}

}  // namespace openrac::frontend::debug_overlay::multiplayer
