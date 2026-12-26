// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The online front end: which screen the player is on, the popups over it, and what each keeps
// between frames. A screen is a function in screens/ that draws the state the game gave and sends
// commands back through here.

#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "mpui/front/chrome.h"
#include "mpui/front/contract.h"
#include "mpui/front/server_pages.h"
#include "mpui/front/ui.h"

namespace openrac::mpui::front {

// A popup over the screen, in the order they opened.
enum class Popup : std::uint8_t {
    PERSON,      // A player's card with everything one can do about them.
    PICKER,      // The own player's team and skin.
    PROFILE,     // Whose profile the own player has, in local play.
    FILTERS,     // What the game list shows.
    INVITE,      // Friends to invite to this game.
    CHAT,        // The room's chat, where the screen has no space for it.
    QUICK,       // The quick messages.
    REPORT,      // Why a player is reported.
    PENALTY,     // How long and why, for an admin.
    PROMPT,      // One line of text: a password, a name, a whisper.
    CONFIRM,     // Yes or no before something that cannot be undone.
    INVITATION,  // The invitation this player got, to accept or decline.
};

// What the screens and popups keep between frames.
struct Memory {
    int server_tab = 0;
    int friend_tab = 0;
    int stat_tab = 0;
    int setting_tab = 0;
    int create_page = 0;
    std::uint64_t game = 0;        // The game selected on the list.
    std::uint64_t person = 0;      // The player the person popups are about.
    std::string person_name;       // Their name, kept if they leave meanwhile.
    std::int32_t person_seat = 0;  // The own seat the picker is for.
    std::string draft;             // The chat line being written.
    std::string prompt;            // The prompt's text.
    std::string prompt_title;
    std::string prompt_help;
    std::string prompt_note;  // A line of the game's own under a text that a server wrote.
    openrac_front_command prompt_then{};  // Sent with the prompt's text, or after a confirmation.
    bool prompt_secret = false;
    int prompt_most = 32;
    int power = 0;    // The penalty being given, a bit of powers.
    int minutes = 2;  // Its length, an index of the lengths offered.
    int reason = 0;
    bool share = false;  // The report goes to its other recipient too.
    bool team_chat = false;
    std::uint64_t seen_line = 0;  // The newest chat line the player has had on screen.
    float chat_scroll = 0.0f;     // Units above the newest line.
    bool talking = false;
    int game_mode = -1;           // The game list's tab, -1 for every mode.
    int command = 0;              // The online menu's command last under the selection.
    std::string command_page;     // The same when it opens a page of the server's: its id.
    std::uint64_t shown_map = 0;  // The game whose map was asked for last.
    std::uint32_t rules = 0;      // The rules on show, how far they were, and since when.
    int rules_state = -1;
    double rules_since = 0.0;
};

// The front end's state. The game's thread owns the one there is.
class Front {
public:
    // Draws a frame of `state` on `canvas` and reads `input`.
    void frame(Canvas& canvas, const openrac_front_state& state, const Input& input);

    // Takes the oldest command; false when there is none.
    bool take(openrac_front_command& out);

    // Opens `screen` over the online menu.
    void open(int screen);

    int screen() const {
        return m_screens.empty()               ? OPENRAC_FRONT_CLOSED
               : m_screens.back() < kFirstPage ? m_screens.back()
                                               : OPENRAC_FRONT_PAGE;
    }

    // Takes what the server describes; reset() keeps it.
    void describe(Description description);

    void forget_description() {
        describe_pages([this] { m_pages.forget(); });
    }

    // Closes everything and forgets what was typed.
    void reset();

    std::uint32_t take_sounds() { return m_ui.take_sounds(); }

    bool editing() const { return m_ui.editing(); }

    // ---- For the screens ----

    Ui& ui() { return m_ui; }

    Painter& paint() { return m_ui.paint(); }

    const openrac_front_state& state() const { return *m_state; }

    Memory& memory() { return m_memory; }

    // The server's own pages.
    ServerPages& pages() { return m_pages; }

    // Opens page `index` of the server's.
    void open_page(int index) { push_screen(kFirstPage + index); }

    // Does what an item of a server's page asks for; `value` goes to the server with it.
    void run(const Action& action, int value);

    // Whether the picture has room for a third column.
    bool wide() { return paint().picture().w > 700.0f; }

    void send(
        int kind, int id = 0, int value = 0, std::uint64_t key = 0, std::string_view text = {}
    );
    void send(const openrac_front_command& command);
    // Closes the screen on top, or leaves online play from the menu.
    void back();

    void show(Popup popup) { m_opening.push_back(popup); }

    void close_popup();

    bool popup_open() const { return !m_popups.empty(); }

    // Opens the card of `person`.
    void show_person(const openrac_front_person& person);
    // Returns the player `key` from any list of the state, or null when they are gone.
    const openrac_front_person* find_person(std::uint64_t key) const;
    // Asks for a line of text of at most `most` characters, `text` to begin with, then sends `then`
    // with it.
    void ask(
        std::string_view title,
        std::string_view help,
        const openrac_front_command& then,
        bool secret = false,
        int most = 32,
        std::string_view text = {}
    );
    // Asks before sending `then`.
    void confirm(std::string_view title, std::string_view help, const openrac_front_command& then);
    // Accepts or declines the invitation on show, which then goes away.
    void answer_invitation(bool accept);

    // Whether an invitation waits for an answer.
    bool invited() const {
        return m_state->invitation.id != 0 && m_state->invitation.id != m_answered_invitation;
    }

private:
    // The screens from this one on are the server's pages, by index.
    static constexpr int kFirstPage = OPENRAC_FRONT_SCREENS;

    // Brings `screen` up, or back up when it is open below.
    void push_screen(int screen);
    // Runs `change` on the pages and keeps the ones that are open and still there.
    void describe_pages(const std::function<void()>& change);
    // Opens the page the server wants shown, when nothing is in its way.
    void follow_server();
    // Offers the server's page for this screen on the command bar.
    void offer_page();
    // Runs one of the game's own commands for a page.
    void run_game(std::string_view name);
    // Returns the screen under every other: the online menu, or CREATE GAME in local play.
    int base_screen() const;
    // Moves to the screen the game's own stage calls for.
    void follow_stage();
    void draw_screen();
    void draw_popup(Popup popup);
    // The server's line and the player's own, beside the title.
    void draw_status(const Area& area);
    // The rules of a server on the way in, over the screen or before the first one.
    void draw_rules();
    // The game's message, over everything.
    void draw_notice();
    // The card of an invitation, on the screens that do not show it themselves. Select opens it.
    void draw_invitation();
    // Keeps the talk command in step with the button.
    void follow_talk();

    Ui m_ui;
    const openrac_front_state* m_state = nullptr;  // Only during frame().
    std::vector<int> m_screens;
    std::vector<Popup> m_popups;
    std::deque<openrac_front_command> m_commands;
    Memory m_memory;
    ServerPages m_pages;
    int m_stage = OPENRAC_FRONT_STAGE_NONE;
    std::uint32_t m_answered = 0;  // The last notice and invitation answered: neither shows again.
    std::uint32_t m_answered_invitation = 0;
    std::uint32_t m_answered_rules = 0;
    std::string m_notice_text;
    std::uint32_t m_notice = 0;
    std::vector<Popup> m_opening;  // Opened during this frame, drawn from the next.
};

// The screens, each in the frame's body.
void draw_online(Front& front, Area body);
void draw_servers(Front& front, Area body);
void draw_find(Front& front, Area body);
void draw_create(Front& front, Area body);
void draw_lobby(Front& front, Area body);
void draw_staging(Front& front, Area body);

void draw_loading(Front& front, Area body);
void draw_results(Front& front, Area body);
void draw_friends(Front& front, Area body);
void draw_clan(Front& front, Area body);
void draw_stats(Front& front, Area body);
void draw_settings(Front& front, Area body);
void draw_server_page(Front& front, Area body, int index);

// The popups, each a layer of its own.
void draw_person_popup(Front& front);
void draw_picker_popup(Front& front);
void draw_profile_popup(Front& front);
void draw_filters_popup(Front& front);
void draw_invite_popup(Front& front);
void draw_chat_popup(Front& front);
// Opens the chat's popup, ready to type in with a keyboard.
void show_chat(Front& front);
void draw_quick_popup(Front& front);
void draw_report_popup(Front& front);
void draw_penalty_popup(Front& front);
void draw_prompt_popup(Front& front);
void draw_confirm_popup(Front& front);
void draw_invitation_popup(Front& front);
// Returns the answer to the state's rules: 1 accepts, or tries again; 0 closes; -1 none yet.
int draw_rules_popup(Front& front);

}  // namespace openrac::mpui::front
