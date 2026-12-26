// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

#include "mpui/front/front.h"

#include <algorithm>
#include <array>
#include <utility>

#include "mpui/front/common.h"

namespace openrac::mpui::front {
namespace {

// The commands kept for a game that does not take them; past these the oldest goes.
constexpr std::size_t kMostCommands = 64;

std::string_view screen_title(int screen) {
    switch (screen) {
        case OPENRAC_FRONT_ONLINE:
            return say("ONLINE PLAY");
        case OPENRAC_FRONT_SERVERS:
            return say("SERVERS");
        case OPENRAC_FRONT_FIND:
            return say("FIND GAME");
        case OPENRAC_FRONT_CREATE:
            return say("CREATE GAME");
        case OPENRAC_FRONT_LOBBY:
            return say("LOBBY");
        case OPENRAC_FRONT_STAGING:
            return say("STAGING");
        case OPENRAC_FRONT_RESULTS:
            return say("GAME OVER");
        case OPENRAC_FRONT_FRIENDS:
            return say("FRIENDS");
        case OPENRAC_FRONT_CLAN:
            return say("CLAN");
        case OPENRAC_FRONT_STATS:
            return say("STATS");
        case OPENRAC_FRONT_SETTINGS:
            return say("ONLINE SETTINGS");
        case OPENRAC_FRONT_MAP_LOADS:
            return say("LOADING");
        default:
            return "";
    }
}

// Returns whether `screen` belongs to where the player was and goes with it: a match's screens and
// the server's pages.
bool goes_with_stage(int screen) {
    return screen == OPENRAC_FRONT_STAGING || screen == OPENRAC_FRONT_RESULTS
           || screen == OPENRAC_FRONT_MAP_LOADS || screen >= OPENRAC_FRONT_SCREENS;
}

// Returns what a server calls the screen `screen` in a page's `on`, "" for one that offers no page
// on its command bar. The online menu has the pages among its commands.
std::string_view place_name(int screen) {
    switch (screen) {
        case OPENRAC_FRONT_FIND:
            return "find";
        case OPENRAC_FRONT_CREATE:
            return "create";
        case OPENRAC_FRONT_LOBBY:
            return "lobby";
        case OPENRAC_FRONT_STAGING:
            return "staging";
        case OPENRAC_FRONT_RESULTS:
            return "results";
        default:
            return "";
    }
}

}  // namespace

// ---- The frame ----

void Front::frame(Canvas& canvas, const openrac_front_state& state, const Input& input) {
    m_state = &state;
    m_ui.begin(canvas, input);
    follow_stage();

    // Local play has no server, though the last one's pages are kept.
    if (state.local == 0) {
        follow_server();
    }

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
        draw_rules();
        draw_notice();
        m_ui.draw_keys();
        const Frame places = frame_places(paint().picture().w);

        // The middle band says where the player is while no command needs it.
        if (!m_ui.draw_hints(places.hint_left, places.hint_middle, places.hint_right)) {
            draw_status(places.hint_middle);
        }
    } else if (state.rules.id != 0) {
        // The way into online play stops at a server's rules before there are menus.
        m_ui.begin_layer("before the menus", false);
        const Frame places = draw_frame(m_ui, say("ONLINE PLAY"));

        m_ui.end_layer();
        draw_rules();
        m_ui.draw_hints(places.hint_left, places.hint_middle, places.hint_right);
    }

    m_ui.end();
    m_pages.run(input.seconds, m_commands);
    m_state = nullptr;
}

int Front::base_screen() const {
    return m_state->local != 0 ? OPENRAC_FRONT_CREATE : OPENRAC_FRONT_ONLINE;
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
                m_screens = {base_screen()};
            } else {
                std::erase_if(m_screens, [](int screen) {
                    return goes_with_stage(screen) || screen == OPENRAC_FRONT_CREATE;
                });
                if (m_screens.empty()) {
                    m_screens = {base_screen()};
                }
            }
            break;
        case OPENRAC_FRONT_STAGE_ROOM:
        case OPENRAC_FRONT_STAGE_RESULTS:
        case OPENRAC_FRONT_STAGE_LOADING:
            if (m_screens.empty()) {
                m_screens = {base_screen()};
            }
            std::erase_if(m_screens, goes_with_stage);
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
            say("VOICE CHAT"),
            say("Voice chat is off. Turn it on to hear the others here, and to talk while you hold "
                "the talk button?"),
            then
        );
    }
}

void Front::draw_screen() {
    const int page = m_screens.back() - kFirstPage;
    std::string result;
    std::string_view title = screen_title(screen());

    if (page >= 0) {
        result = capitals(m_pages.page(page)->title);
        title = result;
    }

    m_ui.begin_layer(
        page >= 0 ? "server page " + m_pages.page(page)->id : std::string(title), false
    );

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
        case OPENRAC_FRONT_PAGE:
            draw_server_page(*this, places.body, page);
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
    if (invited() && screen() != OPENRAC_FRONT_STAGING) {
        if (m_ui.take(PRESS_SELECT)) {
            m_ui.sound(SOUND_SELECT);
            show(Popup::INVITATION);
        }
    } else if (m_state->local == 0) {
        offer_page();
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
        case Popup::PROFILE:
            draw_profile_popup(*this);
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
    const auto lines = paint().wrap(notice.text, kBodyText, message_width(kWidth));
    const bool has_buttons = notice.accept[0] != 0 || notice.cancel[0] != 0;
    const float text_high = static_cast<float>(std::min<std::size_t>(lines.size(), 10)) * kLine;
    const float high = theme::kRow + 9.0f + text_high + (asks ? 34.0f : 0.0f)
                       + (has_buttons ? theme::kAnswer + 12.0f
                          : busy      ? 8.0f
                                      : 0.0f);
    Area inside = begin_message(*this, "notice", kWidth, high);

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

    draw_message_head(*this, inside.cut_top(theme::kRow), icon, notice.title, kHeadingText, tone);
    inside.cut_top(8.0f);
    paint().wrapped(
        inside.cut_top(text_high + 1.0f), notice.text, kBodyText, theme::kGold, kLine, Align::CENTRE
    );

    // A wait shows that it goes on.
    if (busy) {
        draw_wait(*this, inside);
    }

    int answer = -1;

    if (asks) {
        inside.cut_top(4.0f);

        if (m_ui.text_field(
                inside.cut_top(24.0f), "notice text", m_notice_text, say("Password"), 32, true
            )
            && !m_notice_text.empty()) {
            answer = 1;
        }

        inside.cut_top(4.0f);
    }
    if (has_buttons) {
        const Area row = inside.cut_bottom(theme::kAnswer);
        const bool both = notice.accept[0] != 0 && notice.cancel[0] != 0;
        const int count = both ? 2 : 1;

        if (notice.accept[0] != 0) {
            const bool ready = !asks || !m_notice_text.empty();

            if (m_ui.button(answer_area(row, count, 0), notice.accept, ready)) {
                answer = 1;
            }
        }
        if (notice.cancel[0] != 0
            && m_ui.button(answer_area(row, count, count - 1), notice.cancel)) {
            answer = 0;
        }

        m_ui.hints(
            {{PRESS_ACCEPT, say("SELECT")},
             {PRESS_BACK, notice.cancel[0] != 0 ? say("CANCEL") : say("CLOSE")}}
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

void Front::draw_rules() {
    const std::uint32_t id = m_state->rules.id;

    if (id == 0 || id == m_answered_rules) {
        return;
    }

    const int answer = draw_rules_popup(*this);

    if (answer >= 0) {
        m_answered_rules = id;
        send(OPENRAC_FRONT_DO_ANSWER_RULES, static_cast<int>(id), answer);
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
    const std::string from = say("{0} invites you", invitation.from);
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

// ---- The server's own pages ----

void Front::describe(Description description) {
    describe_pages([&] { m_pages.describe(std::move(description)); });
}

void Front::describe_pages(const std::function<void()>& change) {
    // The pages open now, by name: their places may change.
    std::vector<std::string> names;

    for (const int screen : m_screens) {
        const ScreenSpec* page = m_pages.page(screen - kFirstPage);
        names.push_back(page != nullptr ? page->id : std::string());
    }

    change();

    std::vector<int> screens;

    for (std::size_t n = 0; n < m_screens.size(); ++n) {
        const int page = m_pages.find(names[n]);

        if (m_screens[n] < kFirstPage) {
            screens.push_back(m_screens[n]);
        } else if (page >= 0) {
            screens.push_back(kFirstPage + page);
        }
    }

    m_screens = std::move(screens);
}

void Front::reset() {
    ServerPages pages = std::move(m_pages);
    *this = Front();
    m_pages = std::move(pages);
}

void Front::follow_server() {
    // Not over a map that loads, nor over what the player is in the middle of.
    if (m_screens.empty() || m_stage == OPENRAC_FRONT_STAGE_LOADING || popup_open()
        || m_ui.editing() || m_state->notice.id != 0 || m_state->rules.id != 0) {
        return;
    }

    if (const int page = m_pages.take_shown(); page >= 0) {
        open_page(page);
    }
}

void Front::offer_page() {
    const std::vector<int> pages = m_pages.offered(place_name(screen()));

    if (pages.empty()) {
        return;
    }

    // A narrow picture has no room for a long title beside the screen's own commands.
    m_ui.add_hint({PRESS_SELECT, wide() ? capitals(m_pages.page(pages[0])->title) : say("SERVER")});

    if (m_ui.take(PRESS_SELECT)) {
        m_ui.sound(SOUND_SELECT);
        open_page(pages[0]);
    }
}

void Front::run(const Action& action, int value) {
    switch (action.kind) {
        case ActionKind::BACK:
            back();
            break;
        case ActionKind::OPEN:
            if (const int page = m_pages.find(action.target); page >= 0) {
                m_pages.settle();
                open_page(page);
            }
            break;
        case ActionKind::SERVER: {
            openrac_front_command command{};
            command.kind = OPENRAC_FRONT_DO_SERVER;
            command.value = value;
            copy_text(command.name, sizeof command.name, action.target);
            send(command);
            break;
        }
        case ActionKind::GAME:
            run_game(action.target);
            break;
        case ActionKind::NONE:
            break;
    }
}

void Front::run_game(std::string_view name) {
    struct Named {
        std::string_view name;
        int screen;
    };

    static constexpr std::array<Named, 8> kScreens{{
        {"find", OPENRAC_FRONT_FIND},
        {"create", OPENRAC_FRONT_CREATE},
        {"lobby", OPENRAC_FRONT_LOBBY},
        {"friends", OPENRAC_FRONT_FRIENDS},
        {"clan", OPENRAC_FRONT_CLAN},
        {"stats", OPENRAC_FRONT_STATS},
        {"servers", OPENRAC_FRONT_SERVERS},
        {"settings", OPENRAC_FRONT_SETTINGS},
    }};
    const openrac_front_match& match = m_state->match;
    const bool room = m_stage == OPENRAC_FRONT_STAGE_ROOM;
    m_pages.settle();

    if (room && name == "ready" && match.can_ready != 0) {
        send(OPENRAC_FRONT_DO_READY);
    } else if (room && name == "start" && match.host != 0 && match.can_start != 0) {
        send(OPENRAC_FRONT_DO_START);
    } else if (room && name == "leave") {
        openrac_front_command leave{};
        leave.kind = OPENRAC_FRONT_DO_LEAVE_GAME;
        confirm(say("Leave game"), say("Do you want to leave this game?"), leave);
    } else if (m_stage == OPENRAC_FRONT_STAGE_MENU && name == "quick_match") {
        send(OPENRAC_FRONT_DO_QUICK_MATCH);
    } else if (m_stage == OPENRAC_FRONT_STAGE_MENU) {
        // A room's screens stand over the menu's, so these open from the menu alone.
        for (const Named& each : kScreens) {
            if (each.name == name) {
                open(each.screen);
                return;
            }
        }

        m_ui.sound(SOUND_DENIED);
    } else {
        m_ui.sound(SOUND_DENIED);
    }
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
    // The server's own actions go at a pace it answers.
    if (command.kind == OPENRAC_FRONT_DO_SERVER) {
        m_pages.send(command, false);
        return;
    }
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
    if (screen > OPENRAC_FRONT_CLOSED && screen < OPENRAC_FRONT_PAGE) {
        push_screen(screen);
    } else if (screen == OPENRAC_FRONT_PAGE && m_pages.page(0) != nullptr) {
        open_page(0);
    }
}

void Front::push_screen(int screen) {
    if (m_screens.empty()) {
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
    send(OPENRAC_FRONT_DO_OPENED, this->screen());
}

void Front::back() {
    const int here = screen();

    if (here == OPENRAC_FRONT_ONLINE || m_screens.size() < 2) {
        send(OPENRAC_FRONT_DO_LEAVE_ONLINE);
    } else if (here == OPENRAC_FRONT_STAGING && m_state->local == 0) {
        openrac_front_command leave{};
        leave.kind = OPENRAC_FRONT_DO_LEAVE_GAME;
        confirm(say("Leave game"), say("Do you want to leave this game?"), leave);
    } else if (here == OPENRAC_FRONT_RESULTS || here == OPENRAC_FRONT_STAGING) {
        // The game leaves the room, and the screen follows its stage. In local play it asks first.
        send(OPENRAC_FRONT_DO_LEAVE_GAME);
    } else {
        m_pages.settle();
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
