/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * What the servers send: the dispatch of each packet to the module that owns what it changes,
 * the hub's own packets (the account, the servers' list, the stats), the lost-link handling, and
 * the pump the game's frame calls (mp_net_pump, from the lobby's pump and DME's update).
 *
 * Owns no state of its own: it reads the frames (mp_link.c) and applies them to `room`, `lobby`,
 * `stats`, `dme` and the net objects. */

#include "mp_bot.h"
#include "mp_custom_map.h"
#include "mp_known.h"
#include "mp_net_internal.h"
#include "mp_repeat.h"
#include "mp_replay.h"
#include "mp_rules.h"
#include "mp_score_pings.h"
#include "mp_text.h"
#include "mpui/words.h"
#include "openrac/game_host.h"
#include "openrac/player_login.h"

/* Do not let an oversized or embedded-NUL host silently select a different TLS peer. */
static int region_address(reader* r, net_city* city) {
    if (r->n < 10) {
        return 0;
    }

    const size_t n = (size_t)r->p[0] * 256 + r->p[1];

    if (n != 65535 && (n > 253 || n > r->n - 10 || memchr(r->p + 2, 0, n))) {
        return 0;
    }

    mp_net_rd_text(r, city->host, sizeof city->host);
    city->port = mp_net_rd_i32(r);
    city->players = mp_net_rd_i32(r);
    return (city->host[0] == 0 || mp_text_prints(city->host)) && city->port > 0
           && city->port <= 65535 && city->players >= 0;
}

/* The hub's regions: name, host (empty: the hub's own address), port, players. */
static void on_regions(reader* r) {
    const int count = mp_net_rd_u8(r);

    if (net_login.hubless || count > NET_CITIES) {
        return;
    }

    net_city rows[NET_CITIES] = {0};

    for (int i = 0; i < count; i++) {
        rows[i].id = -1;
        mp_net_rd_text(r, rows[i].name, sizeof rows[i].name);

        if (!region_address(r, &rows[i])) {
            return;
        }
    }

    /* The optional names follow every region, including entries beyond the first 16. */
    for (int i = 0; i < count && r->n >= 2; i++) {
        mp_net_rd_text(r, rows[i].server, sizeof rows[i].server);
    }

    memcpy(lobby.regions, rows, sizeof rows);
    lobby.regions_count = count;

    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: online: %d cities listed\n", lobby.regions_count);
    }

    /* A city list request waiting for the hub is answered now. */
    if (lobby.locations_waiting) {
        mp_net_lobby_reply_locations();
    }
}

/* The index in lobby.regions of the hub's server ID, -1 when it is not listed. */
static int servers_find(int32_t id) {
    /* The region table is small, so it is searched in order. */
    for (int i = 0; i < lobby.regions_count; i++) {
        /* The hub's server id is the region's key. */
        if (lobby.regions[i].id == id) {
            return i;
        }
    }

    return -1;
}

/* The hub's live list (PACKET_SERVERS): a server added (or listed again), its counts changed, or
 * gone. The city the game picked and the one connected to are indices: they follow a removal. */
static void on_servers(reader* r) {
    const int opcode = mp_net_rd_u8(r);
    const int32_t id = mp_net_rd_i32(r);

    if (id <= 0 || id >= OWN_CITY_FIRST || net_login.hubless) {
        return;
    }

    int k = servers_find(id);

    /* An added server is filled in; a known one is changed or removed in place. */
    if (opcode == SERVERS_ADDED) {
        net_city row = {.id = id, .live = 1, .games = -1, .ping = -1};

        const int whole = mp_net_field(r, row.name, sizeof row.name) && row.name[0]
                          && mp_net_field(r, row.server, sizeof row.server)
                          && region_address(r, &row) && mp_server_details(&row, *r);

        if (whole && k < 0) {
            k = mp_net_adopt_city(id, row.host, row.port);
        }

        if (!whole || (k < 0 && lobby.regions_count == NET_CITIES)) {
            if (mp_net_log()) {
                rac3_mp_log("[warning] rac3: city drop=invalid-or-full id=%d\n", id);
            }

            return;
        }

        if (k < 0) {
            k = lobby.regions_count++;
        }

        lobby.regions[k] = row;

        /* The city is logged only when OPENRAC_RAC3_NET_LOG asks for it. */
        if (mp_net_log()) {
            char city[NET_CITY_TEXT + 1];

            mp_net_city_text(k, NET_CITY_TEXT, city, sizeof city);
            rac3_mp_log("[info] rac3: online: city listed: %s\n", city);
        }
    } else if (opcode == SERVERS_CHANGED && k >= 0) {
        net_city row = lobby.regions[k];

        if (r->n < 4) {
            return;
        }

        row.players = mp_net_rd_i32(r);

        if (row.players < 0 || !mp_server_details(&row, *r)) {
            return;
        }

        lobby.regions[k] = row;
    } else if (opcode == SERVERS_REMOVED && k >= 0) {
        if (mp_net_log()) {
            rac3_mp_log("[info] rac3: city removed slot=%d id=%d\n", mp_net_city_slot(k), id);
        }

        if (!mp_net_keep_city(k)) {
            mp_net_remove_city(k);
        }
    } else {
        return;
    }

    /* WATCH has no end marker. Leave the request pending through the initial burst
     * so the first arrival cannot end the retail list before its siblings. */
    if (opcode == SERVERS_ADDED) {
        lobby.watched_ms = mp_net_host_ms();
    }
}

/* Read high then low. C does not order the two operands of a bitwise OR. */
static uint64_t read_time(reader* r) {
    const uint32_t high = (uint32_t)mp_net_rd_i32(r);
    const uint32_t low = (uint32_t)mp_net_rd_i32(r);

    return (uint64_t)high << 32 | low;
}

/* func_0014EB98 uses low-delay samples for clock correction. Reject late echoes,
 * including TIME(0) from the loading worker. A long poll gap retires its probe. */
int mp_net_clock_reply(reader r, int64_t now) {
    if (r.n != 16) {
        return 0;
    }

    const uint64_t sent = read_time(&r);
    const uint64_t server = read_time(&r);

    if (!sent || sent != (uint64_t)server_clock.probe || sent > (uint64_t)now
        || server > INT64_MAX - CLOCK_SAMPLE_RTT_MS) {
        return 0;
    }

    server_clock.probe = 0;
    const int64_t rtt = now - (int64_t)sent;

    if (rtt > CLOCK_SAMPLE_RTT_MS) {
        return 0;
    }

    const int64_t sample = (int64_t)server + rtt / 2 - now;
    const int best = !server_clock.accepted || rtt < server_clock.best_rtt;

    if (best) {
        server_clock.best_rtt = rtt;
    }

    if (!server_clock.known && best) {
        server_clock.smoothed = (double)sample;
    } else if (server_clock.known && rtt <= server_clock.best_rtt + 60) {
        const double delta = ((double)sample - server_clock.smoothed) / CLOCK_SMOOTHING;

        server_clock.smoothed += delta > 2 ? 2 : delta < -2 ? -2 : delta;
    }

    server_clock.offset = (int64_t)floor(server_clock.smoothed + 0.5);
    server_clock.rtt = rtt;
    server_clock.accepted++;

    if (!server_clock.known && server_clock.accepted >= 2) {
        server_clock.known = 1;
        server_clock.last = 0;
    }

    for (int i = 0; i < ROOM_MAX; i++) {
        if (dme.reported[i]) {
            mp_net_latency_sample(i, (int)(rtt / 2));
        }
    }

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: clock session=%d rtt=%lld offset=%lld samples=%u\n",
            srv.session,
            (long long)rtt,
            (long long)server_clock.offset,
            server_clock.accepted
        );
    }

    return 1;
}

/* Keeps a refusal to tell when the link is gone (srv_lost): the game's text `text` (0 none) over
 * the port's line `detail`. */
static void keep_refusal(net_link* link, int text, const char* detail) {
    link->refusal_text = text;
    snprintf(link->refusal, sizeof link->refusal, "%s", detail);
}

/* Refusal can precede DME and even HELLO. func_L39_006D34D8 assigns 0x31
 * to JOIN_STARTED and 0x28 to a failed connection. The latter has no retail
 * protocol/width detail, so preserve the server's explanation in the notice:
 * the game's "Connection failed" over the server's requirement. */
static void refusal(net_link* link, int reason, reader* r) {
    const int joining = link == &srv && lobby.join_waiting;

    if (link == &srv && link->filters && lobby.create_waiting) {
        /* A trusted-only game is refused FILTERED when the hub has no fresh score for this account
         * at or above the server's minimum (a guest, a new account, scores off). The manager's
         * update (func_L39_006862D0) names an error by level 39's table D_004AE0C8: 0x33 is "NO
         * UNRESERVED SLOTS" (0x12F6), 0x2A "CREATE GAME FAILED" (0x12F0), and most others the
         * network error 0x1189. Then the reason, which the game has no words for. */
        const int trusted = reason == ERROR_FILTERED && lobby.create_trusted;

        rac3_mp_ui_join_error(trusted ? 0x2A : reason == ERROR_FILTERED ? 0x33 : 1);

        if (trusted) {
            rac3_mp_ui_game_notice_detail(
                TEXT_CREATE_GAME_FAILED,
                "Only players with a trusted player score can host this game. Your score is "
                "missing or too low."
            );
        }

        return;
    }

    if (joining && link->filters) {
        /* func_L39_006A3AB0 chooses its localized box from net+0x634 and
         * the security level. Preserve the first failure in the lobby context. */
        int code = 2, message = 0x28;

        if (reason == ERROR_PARTY_FULL) {
            code = 1;
            message = 0x32;
        } else if (reason == ERROR_MATCH_STARTED) {
            code = 4;
            message = 0x31;
        } else if (reason == ERROR_FILTERED) {
            code = 3;
            message = 0x33;
        } else if (reason == ERROR_ROOM_PASSWORD) {
            message = 0x0A;
        } else if (reason == ERROR_TRY_LATER || reason == ERROR_SECURE_ONLY) {
            message = 1;
        }

        GREF(int32_t, NET_BLOCK + 0x634) = code;
        rac3_mp_ui_join_error(message);
        char detail[32] = "";

        if (r->n >= 2) {
            mp_net_rd_text(r, detail, sizeof detail);
        }

        const char* why = "Game not available.";

        switch (reason) {
            case ERROR_PARTY_FULL:
                why = "Game full.";
                break;
            case ERROR_MATCH_STARTED:
                why = "Match already started.";
                break;
            case ERROR_ROOM_PASSWORD:
                why = "Wrong password. Try again.";
                break;
            case ERROR_SECURE_ONLY:
                why = "Use a secure connection.";
                break;
            case ERROR_TRY_LATER:
                why = "Too many tries. Wait and try again.";
                break;
            case ERROR_POLICY_CHANGED:
            case ERROR_RESERVATION_EXPIRED:
                why = "Refresh the list and try again.";
                break;
            case ERROR_INCOMPATIBLE:
                why = "This game needs another version or room size.";
                break;
            case ERROR_FILTERED:
                why = !strcmp(detail, "ping")        ? "Your ping is too high."
                      : !strcmp(detail, "measuring") ? "Measuring ping. Try again in a moment."
                      : !strcmp(detail, "input")     ? "Switch your input device."
                      : !strcmp(detail, "platform")  ? "This platform is not allowed."
                      : !strcmp(detail, "trust")     ? "Trusted players only."
                                                     : "Check the game's rules.";
                break;
        }

        rac3_mp_ui_game_notice_detail(TEXT_CONNECTION_FAILED, why);
        return;
    }

    if (reason == ERROR_MATCH_STARTED && joining) {
        GREF(int32_t, NET_BLOCK + 0x634) = 4;
        rac3_mp_ui_join_error(0x31);
    } else if (reason == ERROR_INCOMPATIBLE) {
        char detail[64] = "";

        if (r->n >= 2) {
            mp_net_rd_text(r, detail, sizeof detail);
        }

        if (joining) {
            GREF(int32_t, NET_BLOCK + 0x634) = 2;
            rac3_mp_ui_join_error(0x28);
        }

        char message[192];

        if (!strncmp(detail, "update ", 7)) {
            snprintf(message, sizeof message, "Please update the game.");
        } else if (!strncmp(detail, "server-old ", 11)) {
            snprintf(message, sizeof message, "This server is too old.");
        } else if (detail[0]) {
            openrac_say_with(
                message,
                sizeof message,
                "This server needs {0}.",
                (const char* const[]){detail, NULL}
            );
        } else {
            snprintf(message, sizeof message, "This server needs another version of the game.");
        }

        if (link->state != 1) {
            keep_refusal(link, TEXT_CONNECTION_FAILED, message);
        }

        rac3_mp_ui_game_notice_detail(TEXT_CONNECTION_FAILED, message);
    }
}

/* Both links run the same exchange. Closing a refused attempt prevents a late offer
 * or LOGGED_IN from granting a guest session after a failed signature. */
static void login_failed(net_link* link, int reason) {
    const int conflict =
        link == &srv && link->login == LOGIN_PROOF && reason == ERROR_ALREADY_PLAYING;

    if (conflict || reason == ERROR_MODS || reason == ERROR_ADDRESS_LIMIT) {
        if (conflict) {
            openrac_player_conflict();
        }

        /* A city login can fail during JOIN, before DME can queue the retail dialog. */
        if (lobby.join_waiting) {
            GREF(int32_t, NET_BLOCK + 0x634) = 2;
            rac3_mp_ui_join_error(0x28);
        }
    }

    /* The game's words: "Account already logged in." (0x1288) and "Login failed! Please check your
     * account details and try again." (0x128B); mods have none, so "Login failed" over the
     * reason. */
    const int text = reason == ERROR_ADDRESS_LIMIT ? TEXT_CONNECTION_FAILED
                     : reason == ERROR_MODS        ? TEXT_LOGIN_FAILED
                     : conflict                    ? TEXT_LOGGED_IN
                                                   : TEXT_LOGIN_REFUSED;
    const char* message = reason == ERROR_MODS ? "Please turn off mods and try again." : "";

    /* The address cap applies before either link has a session. */
    if (reason == ERROR_ADDRESS_LIMIT) {
        message = "Too many connections from your address.";
    }

    if (mp_net_log()) {
        rac3_mp_log(
            "[warning] rac3: login refused link=%s session=%d phase=%d reason=%d\n",
            link == &hub ? "hub" : "game",
            link->session,
            link->login,
            reason
        );
    }

    keep_refusal(link, text, message);

    if (link == &hub) {
        rac3_mp_ui_game_notice_detail(text, message);
    }

    if (lobby.login_waiting && (link == &hub || net_login.direct || net_login.hubless)) {
        mp_net_lobby_reply_login(M_LOGIN_FAILED);
    }

    mp_net_link_close(link);
}

/* The hub owns stats and city watches. A city owns its own UI and admission.
 * Only a direct server answers the disc login itself. */
static void login_ready(net_link* link, int32_t account, const char* name) {
    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: login accepted link=%s session=%d account=%d method=%s\n",
            link == &hub ? "hub" : "game",
            link->session,
            account,
            link->login == LOGIN_PROOF   ? "proof"
            : link->login == LOGIN_GUEST ? "guest"
                                         : "legacy"
        );
    }

    link->account = account;
    link->login = LOGIN_READY;

    if (net_login.hubless && lobby.login_waiting) {
        net_login.hubless_session = link->session;
    }

    if (link == &hub || net_login.direct || (net_login.hubless && lobby.login_waiting)) {
        mp_text_label(net_login.name, sizeof net_login.name, name);
        mp_text_label(lobby.name, sizeof lobby.name, name);
        net_login.account = account;
        net_login.tried_ms = 0;

        if (lobby.login_waiting) {
            mp_net_lobby_reply_login(M_SUCCESS);
        }
    }

    if (link == &hub) {
        lobby.watching = 1;
        lobby.watched_ms = mp_net_host_ms();
        lobby.regions_count = 0;
        mp_net_own_cities(0);
        mp_net_hub_begin(PACKET_SERVERS, SERVERS_WATCH);
        mp_net_srv_text(NET_FAMILY);
        mp_net_srv_u8(2);
        mp_net_srv_end();

        if (account > 0) {
            mp_net_profile_load(account, 1);
        }
    } else {
        if (account > 0 && (net_login.direct || net_login.hubless)) {
            mp_net_profile_load(account, 0);
        }

        mp_filters_profile(NULL, 0);

        if (account > 0) {
            mp_filters_refresh_blocks();
        }

        mp_chat_open();

        if (srv.features & FEATURE_UI) {
            mp_net_srv_begin(PACKET_UI, UI_GET);
            mp_net_srv_text(NET_FAMILY);
            mp_net_srv_u8(UI_SCHEMA);
            mp_net_srv_end();
        }

        mp_net_lobby_ready();
    }
}

/* Checks the rules the offer names against what the player accepted. Returns 0 when the login stops
 * here: the player is asked, and connects again after that. */
static int rules_accepted(net_link* link, reader offer) {
    const char* key = openrac_transport_peer_key(link->stream);
    char policy[65];

    if (!mp_net_offer_policy(offer, policy)) {
        login_failed(link, ERROR_SESSION_INVALID);
        return 0;
    }

    /* The player who brings a bot has accepted them. */
    if (mp_bot()) {
        return 1;
    }

    /* Without TLS there is no key to accept rules from; only a test's server is such a one. */
    if (!policy[0] || key == NULL || mp_known_accepted(key, policy)) {
        return 1;
    }

    if (mp_net_log()) {
        rac3_mp_log("[info] rac3: login asks=rules session=%d\n", link->session);
    }

    /* Not over a match: the seat there is given up, and the lobby asks. */
    if (!mp_resume_active()) {
        mp_rules_ask(link->host, link->port, key);
    }

    mp_net_link_close(link);

    return 0;
}

/* The offer follows HELLO, including when OPENRAC_SERVER is a standalone server.
 * Never send a launcher proof or an installation id on a plain connection. */
static void login_offer(net_link* link, reader* r) {
    if (!link->stream || link->state != 1 || link->login != LOGIN_OFFER || r->n < 12) {
        login_failed(link, ERROR_SESSION_INVALID);
        return;
    }

    mp_net_rd_i32(r);
    mp_net_rd_i32(r);
    mp_net_rd_i32(r);
    link->features = mp_net_rd_u8(r);
    /* Only the two complete game offers can carry a final chat byte. Remove it
     * first so discovery checks the same token and policy with either server. */
    link->quick_match = link->chat = link->notices = 0;
    int rebind = 0;
    size_t flags_after = 0;
    /* A server that repeats says before that byte how many of our frames it has. */
    if (link == &srv && mp_resume_repeating()
        && r->n == OFFER_RESUME_BYTES + OFFER_POLICY_BYTES + 4 + 1) {
        reader count = {r->p + OFFER_RESUME_BYTES + OFFER_POLICY_BYTES, 4};

        mp_resume_delivered((uint32_t)mp_net_rd_i32(&count));
        flags_after = 4;
        r->n -= 4;
    }
    if (link == &srv
        && (r->n == OFFER_RESUME_BYTES + 1
            || r->n == OFFER_RESUME_BYTES + OFFER_POLICY_BYTES + 1)) {
        const unsigned offer = r->p[--r->n + flags_after];
        link->chat = offer & OFFER_CHAT;
        link->filters = !!(offer & OFFER_FILTERS);
        link->quick_match = link->filters && (offer & OFFER_QUICK_MATCH);
        link->locked = !!(offer & OFFER_LOCKED);
        link->rooms = link->chat && link->filters && (offer & OFFER_ROOMS);
        link->invites = link->rooms && (offer & OFFER_INVITES);
        rebind = offer & OFFER_RECONNECT;
        /* Requested with CLIENT_CHAT; a server without the chat byte has no notices either. */
        link->notices = link->chat && (offer & OFFER_NOTICES);
    }

    if (link == &hub && !(link->features & FEATURE_SERVERS)) {
        net_login.direct = 1; /* hub_pump opens the game link with the right challenge role. */
        return;
    }

    if (link == &srv && !rules_accepted(link, *r)) {
        return;
    }

    if (link == &srv && mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: login offer session=%d city=%d policy=%d chat=%d notices=%d\n",
            link->session,
            net_login.region,
            r->n > OFFER_RESUME_BYTES,
            link->chat,
            link->notices
        );
    }

    if (link == &srv && mp_resume_offer(*r, rebind)) {
        return;
    }

    if ((link->features & FEATURE_KEYS) && openrac_transport_secure(link->stream)) {
        link->login = LOGIN_CHALLENGE;
        tx = link;
        mp_net_srv_begin(PACKET_ACCOUNT, ACCOUNT_BEGIN);
        mp_net_srv_end();
    } else if (openrac_env_string("OPENRAC_SIGNER")) {
        login_failed(link, ERROR_SESSION_INVALID);
    } else {
        login_ready(link, 0, net_login.requested);
    }
}

/* Pass exactly one complete challenge to the launcher, on the link that requested it. */
static void login_challenge(net_link* link, reader* r) {
    char answer[8193];
    const size_t length = (size_t)mp_net_rd_u16(r);

    if (link->login != LOGIN_CHALLENGE || length != r->n || !length) {
        login_failed(link, ERROR_SESSION_INVALID);
        return;
    }

    /* A bot has no key of its own: the ticket is its proof. */
    if (mp_bot()) {
        link->login = LOGIN_BOT;
        tx = link;
        mp_net_srv_begin(PACKET_ACCOUNT, ACCOUNT_BOT);
        mp_net_srv_text(mp_bot_ticket());
        mp_net_srv_end();
        return;
    }

    const enum openrac_login_result result =
        openrac_player_answer(link == &hub, (const char*)r->p, length, answer, sizeof answer);

    if (result == OPENRAC_LOGIN_FAILED) {
        login_failed(link, ERROR_SESSION_INVALID);
        return;
    }

    const int guest = result == OPENRAC_LOGIN_GUEST;

    link->login = guest ? LOGIN_GUEST : LOGIN_PROOF;
    tx = link;
    mp_net_srv_begin(PACKET_ACCOUNT, guest ? ACCOUNT_GUEST : ACCOUNT_PROOF);

    if (guest) {
        mp_net_srv_text(net_login.requested);
    }

    mp_net_srv_text(answer);
    mp_net_srv_end();
}

/* LOGGED_IN has a positive or zero 32-bit account, printable label, empty token and
 * created=0. Unnamed key holders have id zero too, but never a guest label. */
static int login_accepted(net_link* link, reader* r) {
    const int bot = link->login == LOGIN_BOT;

    if ((link->login != LOGIN_PROOF && link->login != LOGIN_GUEST && !bot) || r->n < 14
        || mp_net_rd_i32(r) != 0) {
        return 0;
    }

    const int32_t account = mp_net_rd_i32(r);
    const size_t length = (size_t)mp_net_rd_u16(r);

    if (account < 0 || length < 1 || length > 16 || r->n != length + 3 || r->p[length] != 0xFF
        || r->p[length + 1] != 0xFF || r->p[length + 2] != 0) {
        return 0;
    }

    for (size_t i = 0; i < length; ++i) {
        if (r->p[i] < 0x20 || r->p[i] > 0x7E) {
            return 0;
        }
    }

    const int guest = length >= 6 && !memcmp(r->p, "Guest ", 6);

    if ((link->login == LOGIN_GUEST) != guest || ((guest || bot) && account != 0)) {
        return 0;
    }

    char name[17];

    memcpy(name, r->p, length);
    name[length] = 0;
    login_ready(link, account, name);

    return 1;
}

/* A response on one service cannot advance the other service's login. */
static void on_account(net_link* link, reader* r) {
    const int opcode = mp_net_rd_u8(r);

    if (opcode == ACCOUNT_CHALLENGE) {
        login_challenge(link, r);
    } else if (opcode != ACCOUNT_LOGGED_IN || !login_accepted(link, r)) {
        login_failed(link, ERROR_SESSION_INVALID);
    }
}

/* A player can keep and submit the exact signed bytes. Neither this copy nor
 * an ACK is a ranking decision. Only the indexer checks trust and the signature. */
static void results_packet(reader frame) {
    if (!srv.stream || srv.login != LOGIN_READY || !openrac_transport_secure(srv.stream)
        || !frame.n) {
        return;
    }

    const int op = mp_net_rd_u8(&frame);

    if (op == RESULTS_INDEX && frame.n == 1 && frame.p[0] == 1) {
        srv.verified_index = 1;
        return;
    }

    if (op == RESULTS_START) {
        mp_net_results_start(frame);
        return;
    }

    static const char domain[] = "OpenRAC/SIGNED_RESULT";

    if (op != RESULTS_SIGNED_RESULT || frame.n < sizeof domain + 1 + 16 + 32 + 64 || frame.n > 2048
        || memcmp(frame.p, domain, sizeof domain) || frame.p[sizeof domain] != 1) {
        mp_net_drop(srv.session, PACKET_RESULTS, -1, "result-envelope");
        return;
    }

    const int saved = openrac_player_result(frame.p, frame.n);

    if (saved && srv.account > 0 && srv.out_len <= LINK_OUT - LINK_FRAME_MAX) {
        mp_net_srv_begin(PACKET_RESULTS, RESULTS_ACK);
        mp_net_srv_u8(0);
        mp_net_srv_bytes(frame.p + frame.n - 64, 64);
        mp_net_srv_end();
    }

    if (srv.account > 0 && srv.account == hub.account && mp_net_hub_logged_in()
        && hub.verified_index && hub.out_len <= LINK_OUT - LINK_FRAME_MAX) {
        mp_net_hub_begin(PACKET_RESULTS, RESULTS_SIGNED_RESULT);
        mp_net_srv_bytes(frame.p, frame.n);
        mp_net_srv_end();
    }

    if (mp_net_log()) {
        rac3_mp_log(
            "[info] rac3: result copy session=%d saved=%d bytes=%zu\n", srv.session, saved, frame.n
        );
    }
}

/* A server's NOTICE: its text, then, on a link that negotiated OFFER_NOTICES and only when bytes
 * follow, the operator's kind u8 and action string. A text alone stays legal (a legacy server, a
 * menu response). A malformed trailer keeps the text and drops the action: nothing is ever sent
 * for a notice until the player chooses it in the box (rac3_mp_ui_server_notice). */
void mp_net_notice(reader* r) {
    char text[NOTICE_TEXT_BYTES + 1], action[40] = "";
    int kind = NOTICE_INFO;

    mp_net_rd_text(r, text, sizeof text);

    if (srv.notices && r->n > 0) {
        reader trailer = *r;
        const int read_kind = mp_net_rd_u8(&trailer);
        int ok = read_kind <= NOTICE_MAINTENANCE && trailer.n >= 2;

        if (ok) {
            /* An empty action is -1 (or 0); a present one is "server:" and the key. */
            static const char prefix[] = "server:";
            const size_t skip = sizeof prefix - 1;
            const int16_t length = (int16_t)mp_net_rd_u16(&trailer);
            const size_t n = length < 0 ? (length == -1 ? 0 : SIZE_MAX) : (size_t)length;

            ok = n == trailer.n
                 && (n == 0
                     || (n > skip && n <= skip + NOTICE_ACTION_KEY
                         && !memcmp(trailer.p, prefix, skip)));

            for (size_t i = skip; ok && i < n; i++) {
                const uint8_t c = trailer.p[i];

                ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
            }

            if (ok && n) {
                memcpy(action, trailer.p + skip, n - skip);
                action[n - skip] = 0;
            }
        }

        if (ok) {
            kind = read_kind;
        } else {
            action[0] = 0;
            mp_net_drop(srv.session, PACKET_UI, UI_NOTICE, "notice-trailer");
        }
    }

    rac3_mp_log(
        "[info] rac3: online: the server says (kind=%d action=%s): %s\n",
        kind,
        action[0] ? action : "-",
        text
    );

    if (srv.notices) {
        rac3_mp_ui_server_notice(text, kind, action);
    } else {
        rac3_mp_ui_notice(text);
    }
}

/* Takes one frame from the game server, of packet `id`. */
static void on_frame(int id, reader* r) {
    /* Each packet kind has its own handler. */
    switch (id) {
        case PACKET_HELLO: {
            const int32_t greeting = mp_net_rd_i32(r);

            if (greeting <= 0) {
                mp_net_link_close(&srv);
                break;
            }

            srv.admin = 0;

            if (r->n) {
                if (r->n != 5 || mp_net_rd_u8(r) != 1) {
                    mp_net_link_close(&srv);
                    break;
                }

                srv.protocol_min = mp_net_rd_u16(r);
                srv.protocol_max = mp_net_rd_u16(r);

                if (srv.protocol_min > RELAY_PROTOCOL || srv.protocol_max < RELAY_PROTOCOL) {
                    keep_refusal(
                        &srv,
                        TEXT_CONNECTION_FAILED,
                        srv.protocol_min > RELAY_PROTOCOL ? "Please update the game."
                                                          : "This server is too old."
                    );
                    mp_net_link_close(&srv);
                    break;
                }

                srv.admin = 1;
            }

            if (!mp_resume_hello(greeting)) {
                srv.session = greeting;
            }

            srv.state = 1;
            rac3_mp_log("[info] rac3: online: session %d\n", srv.session);

            break;
        }
        case PACKET_ACCOUNT:
            on_account(&srv, r);
            break;
        case PACKET_STATS:
            if (srv.verified_index && (net_login.direct || net_login.hubless) && r->n) {
                mp_net_stats_answer(mp_net_rd_u8(r), r);
            }

            break;
        case PACKET_RESULTS:
            results_packet(*r);
            break;
        case PACKET_INTEGRITY:
            mp_net_integrity_receive(r);
            break;
        case PACKET_ADMIN:
        case PACKET_SANCTION:
            if (!mp_admin_packet(id, *r)) {
                mp_net_drop(srv.session, id, -1, "admin-frame");
            }

            break;
        case PACKET_PARTY:
            mp_net_on_party(r);
            break;
        case PACKET_ERROR: {
            const int reason = mp_net_rd_u8(r);

            if (reason == ERROR_ADDRESS_LIMIT) {
                if (!r->n) {
                    login_failed(&srv, reason);
                }

                break;
            }

            if (reason == ERROR_RESUME_REFUSED) {
                mp_reconnect_cancel();
                mp_net_link_close(&srv);
                break;
            }

            if (reason == ERROR_GAME_DATA) {
                /* The joint stop and the required check have texts of their own. Never echo another. */
                static const char stopped[] = "Game data does not match.";
                static const char required[] = "This server needs the game data check.";
                char detail[64];
                const int whole = mp_net_field(r, detail, sizeof detail) && !r->n;

                rac3_mp_ui_game_notice_detail(
                    TEXT_CONNECTION_FAILED,
                    whole && !strcmp(detail, stopped) ? stopped
                    : whole && !strcmp(detail, required)
                        ? required
                        : "Your game data does not match this server's."
                );

                if (mp_net_log()) {
                    rac3_mp_log("[warning] rac3: data check failed session=%d\n", srv.session);
                }

                break;
            }

            /* A card update can carry a mod refusal even after admission. */
            if (reason == ERROR_MODS || reason == ERROR_ALREADY_PLAYING
                || (srv.login != LOGIN_READY && reason != ERROR_INCOMPATIBLE)) {
                login_failed(&srv, reason);
                break;
            }

            if (mp_net_log()) {
                rac3_mp_log("[warning] rac3: refusal session=%d reason=%d\n", srv.session, reason);
            }

            refusal(&srv, reason, r);

            /* A refused join fails the game's waiting join request. */
            if (lobby.join_waiting) {
                mp_net_lobby_reply_join(
                    reason == ERROR_ROOM_PASSWORD ? M_INVALID_PASSWORD
                    : reason == ERROR_TRY_LATER   ? M_SERVER_ERROR
                                                  : M_GAME_NOT_FOUND,
                    get32(lobby.join_req + 0x28)
                );
            }

            /* A refused create fails the game's waiting create request. */
            if (lobby.create_waiting) {
                mp_net_lobby_reply_create_failed();
            }

            /* A refused list answers the game's waiting list request with no games. */
            if (lobby.list_waiting) {
                lobby.games_count = 0;
                mp_net_lobby_reply_list();
            }

            break;
        }
        case PACKET_SECURE_UDP:
            if (srv.login == LOGIN_READY && openrac_transport_secure(srv.stream)) {
                reader offer = *r;
                const int version = mp_net_rd_u8(&offer);
                const int extensions = mp_net_rd_i32(&offer);
                const int session = mp_net_rd_i32(&offer);
                const int required = EXT_SECURE_UDP | EXT_RELAY_STATE;

                srv.state_relay = r->n == 81 && version == 1 && session == srv.session
                                  && (extensions & required) == required;
                srv.state_repeat = srv.state_relay && (extensions & EXT_STATE_REPEAT);
                mp_repeat_reset();

                if (srv.state_repeat) {
                    mp_resume_repeats();
                }

                if (openrac_online.voice_setup) {
                    openrac_online.voice_setup(srv.stream, r->p, r->n);
                }
            }

            break;
        case PACKET_STATE_GENERATION:
            /* The TLS stream defines match boundaries for both copies of the movement stream. */
            if (srv.state_relay && r->n == 4
                && (room.in || lobby.join_waiting || lobby.create_waiting)) {
                const uint32_t generation = (uint32_t)mp_net_rd_i32(r);

                if (generation != dme.state_generation) {
                    /* A match starts or ends here. Between two generations of one match the
                     * windows and the unconfirmed packets stay, so nothing in flight is lost. */
                    if (!generation || !dme.state_generation) {
                        dme.state_first = generation;
                        memset(dme.movement, 0, sizeof dme.movement);
                        mp_repeat_reset();
                    }

                    dme.state_generation = generation;
                    dme.state_sequence = 0;

                    if (mp_net_log()) {
                        rac3_mp_log(
                            "[info] rac3: state generation=%u session=%d\n", generation, srv.session
                        );
                    }
                }
            }

            break;
        case PACKET_PING:
            if (srv.login == LOGIN_READY && srv.chat) {
                mp_ping_receive(*r);
            }

            break;
        case PACKET_INVITE:
            mp_match_packet(*r);
            break;
        case PACKET_ROOMS:
            if (r->n && (*r->p == 4 || *r->p == 5)) {
                mp_connection_reply(*r);
            } else {
                mp_filters_capture(id, *r);
                mp_chat_receive(id, *r);
            }

            break;
        case PACKET_VOICE_ROSTER:
        case PACKET_CHAT:
        case PACKET_WHISPER:
        case PACKET_CHAT2:
        case PACKET_CARD:
        case PACKET_ROSTER:
            mp_filters_capture(id, *r);
            mp_chat_receive(id, *r);
            break;
        case PACKET_MAPS:
            mp_custom_receive((struct mp_custom_frame){r->p, r->n});
            break;
        case PACKET_UDP:
            login_offer(&srv, r);
            break;
        case PACKET_REGIONS: /* from a game server from before the hub, named directly */
            on_regions(r);
            break;
        case PACKET_UI: {
            const int opcode = mp_net_rd_u8(r);

            /* A description replaces the lobby screens; a notice is shown to the player. */
            if (opcode == UI_DESCRIPTION) {
                const int32_t revision = mp_net_rd_i32(r);

                /* None keeps the game's own screens; a refused one keeps the screens in force. */
                if (r->n > 0 && rac3_mp_ui_describe((const char*)r->p, r->n)) {
                    rac3_mp_log("[info] rac3: online: lobby screens, revision %d\n", revision);
                }

                srv.ui_answered = 1;

                /* A news request that waited for the description is answered now. */
                if (lobby.news_waiting) {
                    mp_net_lobby_reply_news();
                }
            } else if (opcode == UI_NOTICE) {
                mp_net_notice(r);
            }

            break;
        }
        case PACKET_TIME:
            if (srv.filters && r->n > 24) {
                if (!mp_score_pings((reader){r->p + 24, r->n - 24})) {
                    break;
                }

                r->n = 24;
            }

            if (srv.filters && r->n == 24) {
                /* TIME(-1, nonce) is not a client clock request. Echo all 64 bits. */
                mp_net_srv_begin(PACKET_TIME, -1);
                mp_net_srv_i64(-1);
                mp_net_srv_bytes(r->p + 16, 8);
                mp_net_srv_end();
                r->n = 16;
            }

            if (!mp_net_clock_reply(*r, mp_net_host_ms()) && mp_net_log()) {
                rac3_mp_log("[info] rac3: clock rejected session=%d\n", srv.session);
            }

            break;
        default:
            break; /* Unused data. */
    }
}

/* Normal TIME probes also serve as keep-alives. Only the game server's
 * answers feed the DME clock. The hub has a separate request budget. */
static void link_keep_alive(net_link* l) {
    const int64_t ms = mp_net_host_ms();

    const int64_t every = l == &hub                   ? HUB_KEEP_ALIVE_MS
                          : server_clock.accepted < 3 ? 500
                                                      : KEEP_ALIVE_MS;

    /* A keep-alive goes only on a greeted link, once per interval, when the buffer has room. */
    if (l->state != 1 || ms - l->alive_ms < every || l->out_len + 32 >= LINK_OUT) {
        return;
    }

    /* Only the latest probe's echo counts. On a link slower than the interval,
     * a new probe would void every echo still in flight. */
    if (l == &srv && server_clock.probe && ms - server_clock.probe < CLOCK_SAMPLE_RTT_MS) {
        return;
    }

    l->alive_ms = ms;

    if (l == &srv) {
        server_clock.probe = ms;
    }

    tx = l;
    mp_net_srv_begin(PACKET_TIME, -1);
    mp_net_srv_i32((int32_t)(ms >> 32));
    mp_net_srv_i32((int32_t)ms);
    mp_net_srv_end();
}

/* Reads what L's server sent and hands every whole frame to ON. Whether L is still connected. */
static int link_pump(net_link* l, void (*on)(int, reader*)) {
    /* A link that is down has nothing to read. */
    if (l->stream == NULL) {
        return 0;
    }

    const int64_t now = mp_net_host_ms();

    /* A TIME response after HELLO cannot extend a missing offer or challenge.
     * A retry needs a new link so a late answer cannot complete the next login. */
    if (l->login != LOGIN_READY && now - l->login_ms >= LOGIN_GIVE_UP_MS) {
        rac3_mp_log(
            "[warning] rac3: login timed out link=%s session=%d phase=%d\n",
            l == &hub ? "hub" : "game",
            l->session,
            l->login
        );
        mp_net_link_close(l);
        return 0;
    }

    /* A gap in the game's reads (a map loading) is not the server's silence. */
    if (now - l->pumped_ms > PUMP_GAP_MS) {
        l->heard_ms = now;
    }

    if (l == &srv && now - l->pumped_ms > CLOCK_LOAD_GAP_MS) {
        /* Retire the sample without exceeding the server's TIME budget
         * on a series of slow frames. A long load is already past due. */
        server_clock.probe = 0;
    }

    l->pumped_ms = now;

    /* The socket is read until it has no more data, closes, or the buffer is full. */
    for (;;) {
        /* A full buffer waits until its frames are handled. */
        if (l->in_len == LINK_IN) {
            break;
        }

        const int n = mp_net_link_read(l);

        /* More data may be waiting, so the socket is read again. */
        if (n > 0) {
            l->in_len += (size_t)n;
            l->heard_ms = now;
            continue;
        }

        /* Closed, or failed for another reason than having nothing yet (reset, unreachable): a
         * link that only fails would otherwise look connected for ever. */
        if (n == 0) {
            rac3_mp_log(
                "[warning] rac3: online: the %s closed the connection\n",
                l == &hub ? "hub" : "server"
            );
            mp_net_link_close(l);
        }

        break;
    }

    /* A game server that answers nothing, not even the clock asked every KEEP_ALIVE_MS, is gone. */
    if (l == &srv && l->state == 1 && now - l->heard_ms > SERVER_SILENT_MS) {
        rac3_mp_log(
            "[warning] rac3: online: the server has sent nothing for %d s\n",
            SERVER_SILENT_MS / 1000
        );
        mp_net_link_close(l);
    }

    size_t at = 0;

    /* Each whole frame in the buffer goes to the handler: a 4-byte big-endian length, then the
     * frame. */
    while (l->in_len - at >= 4) {
        const uint8_t* p = l->in + at;
        const size_t len = (size_t)p[0] << 24 | (size_t)p[1] << 16 | (size_t)p[2] << 8 | p[3];

        /* Without a valid length there is no next frame boundary. */
        if (len == 0 || len > 65536u - 4) {
            mp_net_link_close(l);
            return 0;
        }

        /* A frame not wholly arrived waits for the next read. */
        if (l->in_len - at - 4 < len) {
            break;
        }

        reader r = {p + 5, len - 1};

        if (l == &srv
            && (p[4] == PACKET_RELAY || p[4] == PACKET_RELAY_STATE
                || (p[4] == PACKET_PARTY && r.n && r.p[0] != PARTY_LIST
                    && r.p[0] < PARTY_CREATE2))) {
            if (!mp_net_enqueue(p[4], r)) {
                break;
            }

            if (p[4] == PACKET_RELAY) {
                mp_replay_receive();
            }
        } else {
            on(p[4], &r);

            if (p[4] == PACKET_SECURE_UDP || p[4] == PACKET_UDP) {
                /* The link only needs the keys in the live channel. */
                memset(l->in + at + 5, 0, len - 1);
            }
        }

        at += 4 + len;

        if (!l->stream) {
            break;
        }
    }

    memmove(l->in, l->in + at, l->in_len - at);
    l->in_len -= at;
    link_keep_alive(l);

    return l->stream != NULL;
}

/* The game server's link went without mp_net_srv_close (it closed, failed, stopped taking data or went
 * silent): the party ends as on PARTY_END, every lobby request waiting for it is answered, the
 * games it listed are forgotten (the next request connects again, after SERVER_RETRY_MS). A server
 * that had greeted is not told of here: the game tells it itself, as on the console. A match
 * running shows its network-error box in the HUD (keep_players_begin, mp_dme.c), and in the lobby
 * and the staging room the next request that goes unanswered makes the manager's update
 * (func_L39_006862D0) show text 0x1189, "A network error occurred, please check your network
 * connection.", with Disconnect, which logs out (func_L39_00688108). A notice of the port's own
 * as well would tell it twice. */
static void srv_lost(int greeted) {
    static int told_unanswered;
    const int was_in = room.in;

    if (net_login.direct || net_login.hubless) {
        mp_net_stats_forget();
    }

    rac3_mp_log(
        "[warning] rac3: online: lost the game server%s\n",
        !greeted ? " before it answered"
        : was_in ? " and its party"
                 : ""
    );
    mp_net_party_gone();
    srv.session = 0;
    rac3_mp_ui_reset();
    mp_net_lobby_forget_server();
    mp_net_lobby_give_up(1);

    /* Reset discards the old session's notices. Report the refusal or the TLS error afterwards,
     * the latter under the game's "Connection failed". */
    if (srv.refusal_text) {
        rac3_mp_ui_game_notice_detail(srv.refusal_text, srv.refusal);
        return;
    }

    if (srv.failure) {
        rac3_mp_ui_game_notice_detail(TEXT_CONNECTION_FAILED, srv.failure);
        return;
    }

    /* A server that had greeted: the game tells the loss itself (above). */
    if (greeted) {
        told_unanswered = 0;
    } else if (!told_unanswered) {
        /* Once until a server answers: the next request tries again every SERVER_RETRY_MS. */
        told_unanswered = 1;
        /* A server from before this protocol (or another service on the port) takes the
         * connection and never greets: the game's own "Connection timed out. Please try
         * connecting again at a later time." */
        rac3_mp_ui_game_notice(TEXT_TIMED_OUT);
    }
}

/* Reads the game server's frames; a link that closed without mp_net_srv_close is lost (srv_lost). */
static void srv_pump(void) {
    /* A link to read. */
    if (srv.stream != NULL) {
        link_pump(&srv, on_frame);

        if (srv.stream && srv.state_relay) {
            mp_net_drain_state();
        }

        /* Not yet seen greeted: open, or greeted once its state is 1. */
        if (srv_up < 2) {
            srv_up = srv.state == 1 ? 2 : 1;
        }
    }

    if (mp_resume_pump()) {
        return;
    }

    /* Closed so that the player can read the server's rules: what waits for it goes on waiting. */
    if (srv.stream == NULL && mp_rules_waiting()) {
        srv_up = 0;
        srv.session = 0;
    }

    /* Open when last seen and closed now: lost. */
    if (srv_up != 0 && srv.stream == NULL) {
        const int greeted = srv_up == 2;

        srv_up = 0;
        srv_lost(greeted);
    }
}

/* The hub's answer to a login: the game's own login failures for the hub's reasons. */
static void hub_login_failed(int reason) {
    static const char* const why[] = {
        [HUB_ERROR_WRONG_PASSWORD] = "the password is not the account's",
        [ERROR_INVALID_ACCOUNT] = "the hub takes no such name or password (4 to 32 characters)",
        [ERROR_TRY_LATER] = "too many attempts, or the hub cannot answer now",
    };
    const int32_t status = reason == HUB_ERROR_WRONG_PASSWORD ? M_INVALID_PASSWORD
                           : reason == ERROR_INVALID_ACCOUNT  ? M_ACCOUNT_NOT_FOUND
                           : reason == ERROR_TRY_LATER        ? M_SERVER_ERROR
                                                              : M_LOGIN_FAILED;
    rac3_mp_log(
        "[warning] rac3: online: the hub refused the login of %s: %s\n",
        net_login.name,
        reason >= 0 && reason < (int)(sizeof why / sizeof why[0]) && why[reason] != NULL
            ? why[reason]
            : "refused"
    );

    /* Only a login the game is waiting on gets the failure as its reply. */
    if (lobby.login_waiting) {
        mp_net_lobby_reply_login(status);
    }
}

/* Takes one frame from the hub, of packet `id`. */
static void on_hub_frame(int id, reader* r) {
    /* Each packet kind has its own handler. */
    switch (id) {
        case PACKET_HELLO:
            if (r->n < 4 || (hub.session = mp_net_rd_i32(r)) <= 0) {
                mp_net_link_close(&hub);
                break;
            }

            hub.state = 1;
            break;
        case PACKET_UDP:
            login_offer(&hub, r);
            break;
        case PACKET_ACCOUNT:
            on_account(&hub, r);
            break;
        case PACKET_RESULTS:
            if (r->n == 2 && r->p[0] == RESULTS_INDEX && r->p[1] == 1 && hub.stream
                && openrac_transport_secure(hub.stream)) {
                hub.verified_index = 1;
            } else if (r->n == 66 && r->p[0] == RESULTS_ACK && mp_net_log()) {
                rac3_mp_log(
                    "[info] rac3: result receipt session=%d status=%u\n",
                    hub.session,
                    (unsigned)r->p[1]
                );
            }

            break;
        case PACKET_STATS:
            mp_net_stats_answer(mp_net_rd_u8(r), r);
            break;
        case PACKET_ERROR: {
            const int reason = mp_net_rd_u8(r);

            if (reason == ERROR_ADDRESS_LIMIT) {
                if (!r->n) {
                    login_failed(&hub, reason);
                }

                break;
            }

            refusal(&hub, reason, r);

            /* An error answers the waiting login if there is one; otherwise it refuses the oldest
             * stats request. */
            if (reason == ERROR_MODS || (hub.login != LOGIN_OFFER && hub.login != LOGIN_READY)) {
                login_failed(&hub, reason);
            } else if (lobby.login_waiting) {
                hub_login_failed(reason);
            } else {
                mp_net_stats_refused(reason);
            }

            break;
        }
        case PACKET_REGIONS:
            on_regions(r);
            break;
        case PACKET_SERVERS:
            on_servers(r);
            break;
        default:
            break; /* the clock's answers */
    }
}

/* Reads the hub's frames and sends the stats requests its budget allows; a hub that is a game
 * server hands the login over to it. */
static void hub_pump(void) {
    /* With no hub link there is nothing to read or send. */
    if (hub.stream == NULL) {
        return;
    }

    /* A lost hub link fails the stats requests and the waiting login. */
    if (!link_pump(&hub, on_hub_frame)) {
        mp_net_stats_forget();
        lobby.watching = 0; /* a new hub link watches again */

        /* It took the connection and never answered: as good as none. */
        if (lobby.login_waiting && hub.login == LOGIN_OFFER && !hub.refusal_text
            && !net_login.direct && mp_net_hubless_open()) {
            return;
        }

        /* The game's waiting login fails with the hub. */
        if (lobby.login_waiting) {
            mp_net_lobby_reply_login(M_LOGIN_FAILED);
        }
    }

    mp_net_stats_pump();

    /* A server that turned out to be a game server takes the login on its own link. */
    if (net_login.direct && hub.stream != NULL) {
        /* A fresh game link requests a GAME challenge at the same address. */
        mp_net_link_close(&hub);
        rac3_mp_log(
            "[info] rac3: online: %s:%s is a game server, not a hub\n",
            net_login.host,
            net_login.port
        );

        /* The game's waiting login fails if the game server cannot be reached. */
        if (lobby.login_waiting && !mp_net_srv_open(net_login.name)) {
            mp_net_lobby_reply_login(M_LOGIN_FAILED);
        }
    }
}

/* Carries out the player's answer about a server's rules. */
static void rules_pump(void) {
    const int answer = mp_rules_tick();

    rac3_mp_ui_hold_wait(mp_rules_waiting());

    if (answer > 0) {
        /* The server just accepted is asked at once, not after the wait between two tries. */
        net_login.tried_ms = 0;
        mp_net_srv_ensure();
    }

    /* The game's own LOGIN page says only that the login failed. */
    if (answer < 0 && lobby.login_waiting) {
        rac3_mp_ui_game_notice_detail(
            TEXT_LOGIN_FAILED, "You did not accept this server's rules. Log in again to see them."
        );
    }

    /* Declined, or not reached any more: nothing goes on waiting for it. */
    if (answer < 0 || (answer > 0 && srv.stream == NULL)) {
        mp_net_lobby_give_up(1);
    }
}

/* Everything that waits for a frame of the game: the server's packets, the lobby's callbacks. */
void mp_net_pump(void) {
    /* Blocking Medius waits pump the links without necessarily calling SyncV.
     * Keep the usual once-per-tick batching during gameplay. */
    if (!dme.joined) {
        mp_net_link_flush(&hub);
        mp_net_link_flush(&srv);
    }

    hub_pump();
    srv_pump();
    rules_pump();
    mp_custom_tick();
    mp_match_tick();
    mp_connection_tick();
    mp_servers_tick();

    if (net_login.direct || net_login.hubless) {
        mp_net_stats_pump();
    }

    /* func_L39_006DA680 can block the screen manager while pumping Medius.
     * Start the keyboard outside packet parsing since its modal loop also pumps. */
    if ((lobby.channel_waiting || lobby.list_waiting || lobby.create_waiting || lobby.join_waiting)
        && mp_filters_prompt() && openrac_game_loaded_overlay() == 39) {
        rac3_mp_ui_channel_password();
    }

    mp_chat_tick();
    mp_net_admit();
    mp_net_party_clock_ready();
    mp_net_lobby_give_up(0);

    /* The game's join request is answered on the next frame after it, once its connection
     * exists. */
    if (dme.join_due
        && (!room.in || !dme.connected || srv.stream == NULL
            || mp_net_room_index_of(srv.session) < 0)) {
        mp_net_party_gone();
    }

    if (dme.join_due && dme.connected && room.in && mp_net_room_index_of(srv.session) >= 0) {
        /* dme_join_session's answer: joined (status 0), then the others. The host callback is for a
         * change of host only (it raises net + 0x169, and the staging room leaves on it). */
        dme.join_due = 0;
        dme.joined = 1;
        mp_net_dme_conn_refresh();
        rac3_mp_log(
            "[info] rac3: online: in the game room as client %d (host %d)\n",
            GREF(int32_t, dme.conn + CONN_MY_INDEX),
            GREF(int32_t, dme.conn + CONN_HOST_INDEX)
        );
        mp_net_dme_callback(dme.cb_joined, 0, 0, 0);
        mp_net_dme_report_members();
    }
}
