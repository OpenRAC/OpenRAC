// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "mpui/front/front.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

// The commands kept for a game that does not take them; past these the oldest goes.
constexpr std::size_t kMostCommands = 64;

// Copies `text` into a field of `size` bytes, cut between whole characters.
void copy_text(char* out, std::size_t size, std::string_view text) {
    std::size_t length = std::min(text.size(), size - 1);

    // Never half a character: its later bytes have 10 in their top bits.
    while (length > 0 && length < text.size()
           && (static_cast<unsigned char>(text[length]) & 0xC0u) == 0x80u) {
        --length;
    }

    std::memcpy(out, text.data(), length);
    out[length] = 0;
}

std::string_view screen_title(int screen) {
    switch (screen) {
        case OPENRAC_FRONT_ONLINE:
            return "ONLINE PLAY";
        case OPENRAC_FRONT_SERVERS:
            return "SERVERS";
        case OPENRAC_FRONT_FIND:
            return "FIND GAME";
        case OPENRAC_FRONT_CREATE:
            return "CREATE GAME";
        case OPENRAC_FRONT_LOBBY:
            return "LOBBY";
        case OPENRAC_FRONT_STAGING:
            return "STAGING";
        case OPENRAC_FRONT_RESULTS:
            return "GAME OVER";
        case OPENRAC_FRONT_FRIENDS:
            return "FRIENDS";
        case OPENRAC_FRONT_CLAN:
            return "CLAN";
        case OPENRAC_FRONT_STATS:
            return "STATS";
        case OPENRAC_FRONT_SETTINGS:
            return "ONLINE SETTINGS";
        case OPENRAC_FRONT_MAP_LOADS:
            return "LOADING";
        default:
            return "";
    }
}

// Returns whether `screen` belongs to a match and goes with it.
bool is_match_screen(int screen) {
    return screen == OPENRAC_FRONT_STAGING || screen == OPENRAC_FRONT_RESULTS
           || screen == OPENRAC_FRONT_MAP_LOADS;
}

}  // namespace

// ---- The frame ----

void Front::frame(Canvas& canvas, const openrac_front_state& state, const Input& input) {
    m_state = &state;
    m_ui.begin(canvas, input);
    follow_stage();
    follow_talk();

    // The game shows its own screen: nothing of the front end is drawn.
    if (!m_screens.empty()) {
        draw_screen();
        // A popup may close itself or open another while it is drawn, so a copy is walked.
        const std::vector<Popup> popups = m_popups;

        for (const Popup popup : popups) {
            draw_popup(popup);
        }

        m_popups.insert(m_popups.end(), m_opening.begin(), m_opening.end());
        m_opening.clear();

        draw_invitation();
        draw_notice();
        m_ui.draw_keys();
        const Frame places = frame_places(paint().picture().w);

        // The middle band says where the player is while no command needs it.
        if (!m_ui.draw_hints(places.hint_left, places.hint_middle, places.hint_right)) {
            draw_status(places.hint_middle);
        }
    }

    m_ui.end();
    m_state = nullptr;
}

void Front::follow_stage() {
    const int stage = m_state->stage;

    if (stage == m_stage) {
        return;
    }

    const int before = std::exchange(m_stage, stage);
    // What was open belonged to where the player was.
    m_popups.clear();

    switch (stage) {
        case OPENRAC_FRONT_STAGE_MENU:
            // From a room the player comes back to where they left the menu.
            if (before == OPENRAC_FRONT_STAGE_NONE || m_screens.empty()) {
                m_screens = {OPENRAC_FRONT_ONLINE};
            } else {
                std::erase_if(m_screens, [](int screen) {
                    return is_match_screen(screen) || screen == OPENRAC_FRONT_CREATE;
                });
                if (m_screens.empty()) {
                    m_screens = {OPENRAC_FRONT_ONLINE};
                }
            }
            break;
        case OPENRAC_FRONT_STAGE_ROOM:
        case OPENRAC_FRONT_STAGE_RESULTS:
        case OPENRAC_FRONT_STAGE_LOADING:
            if (m_screens.empty()) {
                m_screens = {OPENRAC_FRONT_ONLINE};
            }
            std::erase_if(m_screens, is_match_screen);
            m_screens.push_back(
                stage == OPENRAC_FRONT_STAGE_ROOM      ? OPENRAC_FRONT_STAGING
                : stage == OPENRAC_FRONT_STAGE_LOADING ? OPENRAC_FRONT_MAP_LOADS
                                                       : OPENRAC_FRONT_RESULTS
            );
            break;
        default:
            m_screens.clear();
            m_memory = {};
            return;
    }

    send(OPENRAC_FRONT_DO_OPENED, screen());
}

void Front::follow_talk() {
    const bool held =
        (m_ui.input().held & PRESS_L2) != 0 && !m_ui.editing() && m_state->can_talk != 0;

    // Only a change is told, so a lost frame cannot leave the microphone open.
    if (held != m_memory.talking) {
        m_memory.talking = held;
        send(OPENRAC_FRONT_DO_TALK, 0, held ? 1 : 0);
    }

    // With voice chat switched off the button offers to switch it on, where people talk.
    const bool talks_here = screen() == OPENRAC_FRONT_LOBBY || screen() == OPENRAC_FRONT_STAGING;

    if (m_state->voice_off != 0 && talks_here && m_popups.empty() && !m_ui.editing()
        && (m_ui.input().presses & PRESS_L2) != 0) {
        openrac_front_command then{};
        then.kind = OPENRAC_FRONT_DO_VOICE_ON;
        confirm(
            "VOICE CHAT",
            "Voice chat is off. Turn it on to hear the others here, and to talk while you hold the "
            "talk button?",
            then
        );
    }
}

void Front::draw_screen() {
    m_ui.begin_layer(screen_title(screen()), false);
    std::string_view title = screen_title(screen());
    std::string result;

    // The results are named by who won, once that is known.
    if (screen() == OPENRAC_FRONT_RESULTS && m_state->result_title[0] != 0) {
        result = capitals(m_state->result_title);
        title = result;
    }

    const Frame places = draw_frame(m_ui, title);

    switch (screen()) {
        case OPENRAC_FRONT_ONLINE:
            draw_online(*this, places.body);
            break;
        case OPENRAC_FRONT_SERVERS:
            draw_servers(*this, places.body);
            break;
        case OPENRAC_FRONT_FIND:
            draw_find(*this, places.body);
            break;
        case OPENRAC_FRONT_CREATE:
            draw_create(*this, places.body);
            break;
        case OPENRAC_FRONT_LOBBY:
            draw_lobby(*this, places.body);
            break;
        case OPENRAC_FRONT_STAGING:
            draw_staging(*this, places.body);
            break;
        case OPENRAC_FRONT_RESULTS:
            draw_results(*this, places.body);
            break;
        case OPENRAC_FRONT_FRIENDS:
            draw_friends(*this, places.body);
            break;
        case OPENRAC_FRONT_CLAN:
            draw_clan(*this, places.body);
            break;
        case OPENRAC_FRONT_STATS:
            draw_stats(*this, places.body);
            break;
        case OPENRAC_FRONT_SETTINGS:
            draw_settings(*this, places.body);
            break;
        case OPENRAC_FRONT_MAP_LOADS:
            // Nothing can be chosen or left while the map loads.
            draw_loading(*this, places.body);
            m_ui.end_layer();
            return;
        default:
            break;
    }

    // No screen has a use for Select itself.
    if (invited() && screen() != OPENRAC_FRONT_STAGING && m_ui.take(PRESS_SELECT)) {
        m_ui.sound(SOUND_SELECT);
        show(Popup::INVITATION);
    }

    // Back that no screen used closes the screen.
    if (m_ui.take(PRESS_BACK)) {
        m_ui.sound(SOUND_BACK);
        back();
    }

    m_ui.end_layer();
}

void Front::draw_status(const Area& area) {
    const openrac_front_link& link = m_state->link;
    constexpr float kPing = 44.0f;
    constexpr float kMicrophone = 18.0f;

    // The online menu has the server in its own box.
    if (link.server[0] == 0 || screen() == OPENRAC_FRONT_ONLINE) {
        return;
    }

    const float talk = m_state->talking != 0 ? kMicrophone : 0.0f;
    const float wide =
        std::min(paint().width(link.server, kSmallText) + 2.0f, area.w - kPing - talk - 12.0f);
    Area line{area.middle_x() - (wide + kPing + talk) * 0.5f, area.y, wide + kPing + talk, area.h};

    // The microphone lights while the player is heard.
    if (m_state->talking != 0) {
        paint().icon(Icon::TALKING, line.cut_left(kMicrophone), 11.0f, theme::kFriend);
    }

    paint().text(line.cut_left(wide), link.server, kSmallText, theme::kMuted);
    m_ui.ping(line, link.ping);
}

void Front::draw_popup(Popup popup) {
    switch (popup) {
        case Popup::PERSON:
            draw_person_popup(*this);
            break;
        case Popup::PICKER:
            draw_picker_popup(*this);
            break;
        case Popup::FILTERS:
            draw_filters_popup(*this);
            break;
        case Popup::INVITE:
            draw_invite_popup(*this);
            break;
        case Popup::CHAT:
            draw_chat_popup(*this);
            break;
        case Popup::QUICK:
            draw_quick_popup(*this);
            break;
        case Popup::REPORT:
            draw_report_popup(*this);
            break;
        case Popup::PENALTY:
            draw_penalty_popup(*this);
            break;
        case Popup::PROMPT:
            draw_prompt_popup(*this);
            break;
        case Popup::CONFIRM:
            draw_confirm_popup(*this);
            break;
        case Popup::INVITATION:
            draw_invitation_popup(*this);
            break;
    }
}

// ---- Messages ----

void Front::draw_notice() {
    const openrac_front_notice& notice = m_state->notice;

    if (notice.id == 0 || notice.id == m_answered) {
        return;
    }
    // A new message starts with an empty answer.
    if (notice.id != m_notice) {
        m_notice = notice.id;
        m_notice_text.clear();
    }

    const bool busy = notice.kind == OPENRAC_FRONT_NOTICE_BUSY;
    const bool asks = notice.kind == OPENRAC_FRONT_NOTICE_PASSWORD;
    constexpr float kWidth = 380.0f;
    constexpr float kLine = 18.0f;
    const auto lines = paint().wrap(notice.text, kBodyText, kWidth - 40.0f);
    const bool has_buttons = notice.accept[0] != 0 || notice.cancel[0] != 0;
    const float text_high = static_cast<float>(std::min<std::size_t>(lines.size(), 10)) * kLine;
    const float high = 62.0f + text_high + (asks ? 34.0f : 0.0f) + (has_buttons ? 38.0f : 6.0f);
    Area inside = begin_popup(*this, "notice", kWidth, high);

    Icon icon = Icon::INFO;
    Colour tone = theme::kGold;

    switch (notice.kind) {
        case OPENRAC_FRONT_NOTICE_WARNING:
            icon = Icon::WARNING;
            tone = theme::kWarning;
            break;
        case OPENRAC_FRONT_NOTICE_ERROR:
            icon = Icon::WARNING;
            tone = theme::kDanger;
            break;
        case OPENRAC_FRONT_NOTICE_PASSWORD:
            icon = Icon::LOCK;
            break;
        case OPENRAC_FRONT_NOTICE_BUSY:
            icon = Icon::HOURGLASS;
            break;
        default:
            break;
    }

    Area head = inside.cut_top(theme::kRow);
    paint().icon(icon, head.cut_left(20.0f), 16.0f, tone);
    head.cut_left(6.0f);
    paint().text(head, notice.title, kHeadingText, tone);
    inside.cut_top(8.0f);
    paint().wrapped(inside.cut_top(text_high + 2.0f), notice.text, kBodyText, theme::kGold, kLine);

    // A wait shows that it goes on.
    if (busy) {
        const Area track{inside.x, inside.y + 2.0f, inside.w, 3.0f};
        const auto phase = static_cast<float>(std::fmod(m_ui.time() * 0.7, 1.0));
        const float x = track.x + (track.w + 80.0f) * phase - 80.0f;
        paint().fill(track, theme::kField);
        paint().clip(track);
        paint()
            .fill_across({x, track.y, 80.0f, track.h}, theme::kGold.with_alpha(0.0f), theme::kGold);
        paint().unclip();
    }

    int answer = -1;

    if (asks) {
        inside.cut_top(4.0f);

        if (m_ui.text_field(
                inside.cut_top(24.0f), "notice text", m_notice_text, "Password", 32, true
            )
            && !m_notice_text.empty()) {
            answer = 1;
        }

        inside.cut_top(4.0f);
    }
    if (has_buttons) {
        Area row = inside.cut_bottom(26.0f);
        const bool both = notice.accept[0] != 0 && notice.cancel[0] != 0;
        const float wide = std::min(150.0f, (row.w - 12.0f) * 0.5f);
        row = Area{
            row.middle_x() - (both ? wide + 6.0f : wide * 0.5f),
            row.y,
            both ? wide * 2.0f + 12.0f : wide,
            row.h
        };

        if (notice.accept[0] != 0) {
            const Area at = both ? row.cut_left(wide) : row;
            const bool ready = !asks || !m_notice_text.empty();

            if (m_ui.button(at, Icon::NONE, notice.accept, ready)) {
                answer = 1;
            }
        }
        if (notice.cancel[0] != 0
            && m_ui.button(both ? row.cut_right(wide) : row, Icon::NONE, notice.cancel)) {
            answer = 0;
        }

        m_ui.hints(
            {{PRESS_ACCEPT, "SELECT"}, {PRESS_BACK, notice.cancel[0] != 0 ? "CANCEL" : "CLOSE"}}
        );

        if (m_ui.take(PRESS_BACK)) {
            m_ui.sound(SOUND_BACK);
            answer = notice.cancel[0] != 0 ? 0 : 1;
        }
    } else {
        m_ui.hints({});
    }

    m_ui.end_layer();

    if (answer >= 0) {
        m_answered = notice.id;
        m_ui.stop_editing();
        send(
            OPENRAC_FRONT_DO_ANSWER_NOTICE,
            static_cast<int>(notice.id),
            answer,
            0,
            asks && answer == 1 ? std::string_view(m_notice_text) : std::string_view()
        );
        m_notice_text.clear();
    }
}

void Front::draw_invitation() {
    const openrac_front_invitation& invitation = m_state->invitation;

    // The online menu has a place of its own for it, and a player in a room is busy with that game.
    if (!invited() || screen() == OPENRAC_FRONT_ONLINE || screen() == OPENRAC_FRONT_STAGING
        || !m_popups.empty()) {
        return;
    }

    const Area whole = paint().picture();
    constexpr float kButton = 14.0f;
    const float cue = m_ui.prompt_width(kButton, PRESS_SELECT);
    const std::string from = std::string(invitation.from) + " invites you";
    const float wide = std::clamp(
        std::max(paint().width(from, kBodyText), paint().width(invitation.text, kSmallText)) + cue
            + 58.0f,
        230.0f,
        whole.w * 0.6f
    );
    const float in = m_ui.glide_from(make_id("invitation", invitation.id), 0.0f, 1.0f, 0.2f);
    const Area card{whole.w - 40.0f - wide - 6.0f * in, 62.0f, wide, 44.0f};
    paint().push(in, 0.0f, 0.0f);
    paint().fill(card, theme::kPopup);
    paint().outline(card, theme::kLineHot);
    Area inside = card.inset(10.0f, 5.0f);
    paint().icon(Icon::FRIEND_ADD, inside.cut_left(18.0f), 15.0f, theme::kFriend);
    inside.cut_left(6.0f);
    const Area button = inside.cut_right(cue);
    m_ui.prompt({button.x, button.middle_y() - kButton * 0.5f}, kButton, PRESS_SELECT);
    inside.cut_right(8.0f);
    paint().text(inside.cut_top(17.0f), from, kBodyText, theme::kBright);
    paint().text(inside, invitation.text, kSmallText, theme::kGold);
    paint().pop();
}

void Front::answer_invitation(bool accept) {
    if (!invited()) {
        return;
    }

    const std::uint32_t id = m_state->invitation.id;

    m_answered_invitation = id;
    send(OPENRAC_FRONT_DO_ANSWER_INVITE, static_cast<int>(id), accept ? 1 : 0);
}

// ---- What the screens ask for ----

void Front::send(int kind, int id, int value, std::uint64_t key, std::string_view text) {
    openrac_front_command command{};
    command.kind = kind;
    command.id = id;
    command.value = value;
    command.key = key;
    copy_text(command.text, sizeof command.text, text);
    send(command);
}

void Front::send(const openrac_front_command& command) {
    if (m_commands.size() == kMostCommands) {
        m_commands.pop_front();
    }

    m_commands.push_back(command);
}

bool Front::take(openrac_front_command& out) {
    if (m_commands.empty()) {
        return false;
    }

    out = m_commands.front();
    m_commands.pop_front();

    return true;
}

void Front::open(int screen) {
    if (screen <= OPENRAC_FRONT_CLOSED || screen >= OPENRAC_FRONT_SCREENS || m_screens.empty()) {
        return;
    }

    // A screen that is open below comes back up instead of opening twice.
    if (const auto at = std::find(m_screens.begin(), m_screens.end(), screen);
        at != m_screens.end()) {
        m_screens.erase(at + 1, m_screens.end());
    } else {
        m_screens.push_back(screen);
    }

    m_memory.create_page = 0;
    send(OPENRAC_FRONT_DO_OPENED, screen);
}

void Front::back() {
    const int here = screen();

    if (here == OPENRAC_FRONT_ONLINE || m_screens.size() < 2) {
        send(OPENRAC_FRONT_DO_LEAVE_ONLINE);
    } else if (here == OPENRAC_FRONT_STAGING) {
        openrac_front_command leave{};
        leave.kind = OPENRAC_FRONT_DO_LEAVE_GAME;
        confirm("Leave game", "Do you want to leave this game?", leave);
    } else if (here == OPENRAC_FRONT_RESULTS) {
        // The game leaves the room, and the screen follows its stage.
        send(OPENRAC_FRONT_DO_LEAVE_GAME);
    } else {
        m_screens.pop_back();
        send(OPENRAC_FRONT_DO_OPENED, screen());
    }
}

void Front::close_popup() {
    if (!m_popups.empty()) {
        m_popups.pop_back();
    }
}

void Front::show_person(const openrac_front_person& person) {
    m_memory.person = person.key;
    m_memory.person_name = person.name;
    show(Popup::PERSON);
}

const openrac_front_person* Front::find_person(std::uint64_t key) const {
    const openrac_front_state& s = *m_state;
    const std::array<std::pair<const openrac_front_person*, int>, 5> lists{{
        {s.people, s.people_count},
        {s.friends, s.friend_count},
        {s.clan, s.clan_count},
        {s.recent, s.recent_count},
        {s.blocked, s.blocked_count},
    }};

    for (const auto& [people, count] : lists) {
        for (int n = 0; n < count; ++n) {
            if (people[n].key == key) {
                return &people[n];
            }
        }
    }
    for (int n = 0; n < s.result_count; ++n) {
        if (s.results[n].person.key == key) {
            return &s.results[n].person;
        }
    }

    return nullptr;
}

void Front::ask(
    std::string_view title,
    std::string_view help,
    const openrac_front_command& then,
    bool secret,
    int most,
    std::string_view text
) {
    m_memory.prompt = text;
    m_memory.prompt_most = most > 0 ? most : 32;
    m_memory.prompt_title = title;
    m_memory.prompt_help = help;
    m_memory.prompt_then = then;
    m_memory.prompt_secret = secret;
    show(Popup::PROMPT);
    m_ui.edit("prompt text");
}

void Front::confirm(
    std::string_view title, std::string_view help, const openrac_front_command& then
) {
    m_memory.prompt_title = title;
    m_memory.prompt_help = help;
    m_memory.prompt_note.clear();
    m_memory.prompt_then = then;
    show(Popup::CONFIRM);
}

}  // namespace openrac::mpui::front
