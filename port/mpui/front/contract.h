/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The online front end as a game's C uses it. Once a frame the game fills an
 * openrac_front_state with what it knows and calls openrac_front_frame, which draws the screen the
 * player is on. What the player chose comes back as commands (openrac_front_take). The front end
 * keeps its own screens, selection and typed text; it reads no game memory and talks to no server.
 *
 * Every pointer in the state is the game's and is read only during the call. Every text is UTF-8
 * and ends with a zero. The game's thread alone calls these functions. */
#ifndef OPENRAC_MPUI_FRONT_CONTRACT_H
#define OPENRAC_MPUI_FRONT_CONTRACT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The front end's screens. */
enum openrac_front_screen_id {
    OPENRAC_FRONT_CLOSED, /* nothing is drawn: the game shows its own screen */
    OPENRAC_FRONT_ONLINE, /* the online menu */
    OPENRAC_FRONT_SERVERS,
    OPENRAC_FRONT_FIND,
    OPENRAC_FRONT_CREATE,
    OPENRAC_FRONT_LOBBY,
    OPENRAC_FRONT_STAGING,
    OPENRAC_FRONT_RESULTS,
    OPENRAC_FRONT_FRIENDS,
    OPENRAC_FRONT_CLAN,
    OPENRAC_FRONT_STATS,
    OPENRAC_FRONT_SETTINGS,
    OPENRAC_FRONT_MAP_LOADS, /* LOADING: a match's map is on its way */
    OPENRAC_FRONT_PAGE,      /* a page of the server's own (openrac_front_describe) */
    OPENRAC_FRONT_SCREENS
};

/* Where the game itself is. The front end follows it: a room opens STAGING, its start LOADING, its
 * end RESULTS. */
enum openrac_front_stage {
    OPENRAC_FRONT_STAGE_NONE,
    OPENRAC_FRONT_STAGE_MENU, /* in no game: logged in, or in local play */
    OPENRAC_FRONT_STAGE_ROOM, /* in a game's staging room */
    OPENRAC_FRONT_STAGE_RESULTS,
    OPENRAC_FRONT_STAGE_LOADING /* the match starts: its map loads */
};

/* A player's platform and device, numbered as openrac_player_card's. */
enum {
    OPENRAC_FRONT_WINDOWS,
    OPENRAC_FRONT_LINUX,
    OPENRAC_FRONT_MACOS,
    OPENRAC_FRONT_ANDROID,
    OPENRAC_FRONT_OTHER_PLATFORM,
    OPENRAC_FRONT_NO_CARD = 0x7E, /* an older client: nothing is known */
    OPENRAC_FRONT_HIDDEN_CARD = 0x7F
};

enum {
    OPENRAC_FRONT_XBOX_PAD,
    OPENRAC_FRONT_PLAYSTATION_PAD,
    OPENRAC_FRONT_SWITCH_PAD,
    OPENRAC_FRONT_OTHER_PAD,
    OPENRAC_FRONT_KEYBOARD,
    OPENRAC_FRONT_TOUCH
};

/* openrac_front_person::flags. */
enum {
    OPENRAC_FRONT_SELF = 1 << 0,
    OPENRAC_FRONT_IS_FRIEND = 1 << 1,
    OPENRAC_FRONT_BLOCKED = 1 << 2,
    OPENRAC_FRONT_HOST = 1 << 3,
    OPENRAC_FRONT_ADMIN = 1 << 4,
    OPENRAC_FRONT_HEAD_ADMIN = 1 << 5,
    OPENRAC_FRONT_GUEST = 1 << 6, /* no account: unranked */
    OPENRAC_FRONT_TALKING = 1 << 7,
    OPENRAC_FRONT_CAN_TALK = 1 << 8,
    OPENRAC_FRONT_MUTED_CHAT = 1 << 9,
    OPENRAC_FRONT_MUTED_VOICE = 1 << 10,
    OPENRAC_FRONT_MUTED_PINGS = 1 << 11,
    OPENRAC_FRONT_READY = 1 << 12,
    OPENRAC_FRONT_ONLINE_NOW = 1 << 13,
    OPENRAC_FRONT_JOINABLE = 1 << 14,    /* in a game with room for this player */
    OPENRAC_FRONT_REQUESTED = 1 << 15,   /* asked this player to be friends */
    OPENRAC_FRONT_INVITED = 1 << 16,     /* this player asked them */
    OPENRAC_FRONT_SECOND_SEAT = 1 << 17, /* shares a console with the row above */
    OPENRAC_FRONT_LEADER = 1 << 18,      /* a clan's leader */
    OPENRAC_FRONT_LOADING = 1 << 19,
    OPENRAC_FRONT_AWAY = 1 << 20,     /* lost the connection; the seat waits for them */
    OPENRAC_FRONT_NO_VOICE = 1 << 21, /* cannot be heard here: an older game, or voice is off */
    OPENRAC_FRONT_MODERATOR = 1 << 22 /* staff below an admin */
};

/* What an admin may do to a person (openrac_front_person::powers, and OPENRAC_FRONT_DO_ADMIN). */
enum {
    OPENRAC_FRONT_POWER_KICK = 1 << 0,
    OPENRAC_FRONT_POWER_MUTE_CHAT = 1 << 1,
    OPENRAC_FRONT_POWER_MUTE_VOICE = 1 << 2,
    OPENRAC_FRONT_POWER_BAN = 1 << 3,
    OPENRAC_FRONT_POWER_TEAM = 1 << 4, /* the host moves them to the other team */
    OPENRAC_FRONT_POWER_RENAME = 1 << 5
};

/* A player, wherever one is listed. */
typedef struct openrac_front_person {
    uint64_t key;    /* names them while the lists change */
    int32_t session; /* on this server, 0 when not on it */
    int32_t slot;    /* their place in a room, -1 for none */
    uint32_t flags;
    uint32_t powers;
    int ping; /* milliseconds, -1 unknown */
    int platform, input;
    int team; /* -1 none */
    int skin;
    int profile;     /* of openrac_front_state::profiles, -1 none; in local play alone */
    int rank;        /* 0 unranked */
    int volume;      /* their voice here, 0 to 200 per cent */
    int download;    /* with OPENRAC_FRONT_LOADING: per cent of the room's map, -1 failed */
    int games, wins; /* played with this player, -1 not known */
    char name[33];
    char tag[8]; /* the key's short tag, "7F3A" */
    char clan[17];
    char where[64]; /* "Bakisi Isles, Siege", "Lobby" */
    char platform_name[24];
    char version[40]; /* "1.24.0 (9f3a1c2)", with "custom" for a build of their own */
    char skin_name[32];
    char last_map[32]; /* where they last played together */
    char seen[32];     /* "2 days ago" for someone away */
} openrac_front_person;

/* openrac_front_server::flags. */
enum {
    OPENRAC_FRONT_SERVER_HERE = 1 << 0, /* the one this player is on */
    OPENRAC_FRONT_SERVER_FAVOURITE = 1 << 1,
    OPENRAC_FRONT_SERVER_RECENT = 1 << 2,
    OPENRAC_FRONT_SERVER_FRIENDS = 1 << 3,
    OPENRAC_FRONT_SERVER_OFFICIAL = 1 << 4, /* the hub lists it */
    OPENRAC_FRONT_SERVER_LOCKED = 1 << 5,
    OPENRAC_FRONT_SERVER_VOICE = 1 << 6,
    OPENRAC_FRONT_SERVER_RANKED = 1 << 7,
    OPENRAC_FRONT_SERVER_AWAY = 1 << 8,    /* it does not answer */
    OPENRAC_FRONT_SERVER_VERSION = 1 << 9, /* it takes another version of the game */
    OPENRAC_FRONT_SERVER_OWN = 1 << 10     /* this player added it by its address */
};

/* A game server. */
typedef struct openrac_front_server {
    uint64_t key;
    uint32_t flags;
    int players, capacity; /* capacity 0: not told */
    int games;
    int ping;
    int friends, admins; /* here now; admins -1 not told */
    char name[64];
    char region[32];
    char offers[64]; /* "Siege, CTF, Deathmatch" */
    char about[200];
} openrac_front_server;

/* openrac_front_game::flags. */
enum {
    OPENRAC_FRONT_GAME_LOCKED = 1 << 0,
    OPENRAC_FRONT_GAME_FULL = 1 << 1,
    OPENRAC_FRONT_GAME_VOICE = 1 << 2,
    OPENRAC_FRONT_GAME_TRUSTED = 1 << 3,
    OPENRAC_FRONT_GAME_STARTED = 1 << 4,
    OPENRAC_FRONT_GAME_FRIENDS = 1 << 5,
    OPENRAC_FRONT_GAME_INVITED = 1 << 6,
    OPENRAC_FRONT_GAME_PADS = 1 << 7,   /* pads and touch only */
    OPENRAC_FRONT_GAME_KEYS = 1 << 8,   /* keyboard and mouse only */
    OPENRAC_FRONT_GAME_REFUSED = 1 << 9 /* this player's card does not meet its rules */
};

/* An open game. */
typedef struct openrac_front_game {
    uint64_t key;
    uint32_t flags;
    int map, mode; /* the game's numbers, for the pictures and the filters */
    int players, most;
    int ping;
    int minutes; /* 0: no time limit */
    int seated;  /* the names below */
    char name[64];
    char host[33];
    char map_name[32];
    char mode_name[32];
    char rules[160];  /* "All weapons, vehicles on" */
    char reason[128]; /* why this player cannot join it, "" when they can */
    char people[8][33];
} openrac_front_game;

/* A chat room of the server's lobby. */
typedef struct openrac_front_room {
    int32_t id;
    int players, most;
    int here; /* 1: this player is in it */
    char name[32];
} openrac_front_room;

/* What a line of chat is. */
enum {
    OPENRAC_FRONT_LINE_CHAT,
    OPENRAC_FRONT_LINE_SYSTEM,
    OPENRAC_FRONT_LINE_WHISPER,
    OPENRAC_FRONT_LINE_WHISPER_SENT,
    OPENRAC_FRONT_LINE_TEAM
};

typedef struct openrac_front_line {
    uint64_t id; /* grows with each line */
    int kind;
    uint32_t flags; /* the sender's OPENRAC_FRONT_* person flags */
    int32_t session;
    int team;
    char name[33];
    char text[192];
} openrac_front_line;

/* What an option is. */
enum {
    OPENRAC_FRONT_OPTION_CHOICE, /* steps through values */
    OPENRAC_FRONT_OPTION_TOGGLE,
    OPENRAC_FRONT_OPTION_SLIDER,
    OPENRAC_FRONT_OPTION_TEXT,
    OPENRAC_FRONT_OPTION_SECRET, /* text shown as dots */
    OPENRAC_FRONT_OPTION_HEADING /* names the options under it */
};

/* One option of a list the game describes (a new game's rules, the settings). */
typedef struct openrac_front_option {
    int id;
    int kind;
    int page; /* the page or tab it is on */
    int enabled;
    int on;      /* a toggle's */
    float share; /* a slider's, 0 to 1 */
    float step;
    int most; /* a text's longest, in characters */
    char label[64];
    char value[64];
    char help[256]; /* one sentence, shown while it is selected */
} openrac_front_option;

/* One line of a player's record: a heading when `value` is empty. */
typedef struct openrac_front_fact {
    int page;
    char label[64];
    char value[32];
} openrac_front_fact;

/* A ranking the player can look at. */
typedef struct openrac_front_board {
    int32_t id;
    const char* name; /* "SIEGE" */
    int clans;        /* it ranks clans, not players */
} openrac_front_board;

/* A row of a ranking. */
typedef struct openrac_front_rank {
    uint64_t key;
    int place;
    uint32_t flags;
    char name[33];
    char clan[17];
    char score[16];
    char record[24]; /* "312 - 88" */
} openrac_front_rank;

/* A row of a match's results. */
typedef struct openrac_front_result {
    openrac_front_person person;
    int team;
    int won;
    char cells[5][16]; /* under openrac_front_state::result_heads */
} openrac_front_result;

/* What a message is, for its icon and its colour. */
enum {
    OPENRAC_FRONT_NOTICE_INFO,
    OPENRAC_FRONT_NOTICE_WARNING,
    OPENRAC_FRONT_NOTICE_ERROR,
    OPENRAC_FRONT_NOTICE_QUESTION,
    OPENRAC_FRONT_NOTICE_PASSWORD, /* asks for a text; the answer carries it */
    OPENRAC_FRONT_NOTICE_BUSY      /* waits, with no button unless `cancel` names one */
};

/* How far a server's rules are. */
enum {
    OPENRAC_FRONT_RULES_LOADING,
    OPENRAC_FRONT_RULES_READY,
    OPENRAC_FRONT_RULES_FAILED /* the server gave none that can be shown */
};

/* A server's rules and privacy policy, over the screen: to accept before the way in, or to read
 * again. They are shown before the menus too (OPENRAC_FRONT_STAGE_NONE). */
typedef struct openrac_front_rules {
    uint32_t id; /* 0: none */
    int state;
    int review;   /* only to read */
    int changed;  /* this player accepted other rules there before */
    int official; /* one of OpenRAC's own servers */
    int locked;   /* it asks for a password next */
    char server[64];
    char address[264];
    const char* rules; /* as the server writes them, a line each */
    const char* privacy;
} openrac_front_rules;

/* A message over the screen, one at a time. A new `id` is a new message. */
typedef struct openrac_front_notice {
    uint32_t id; /* 0: none */
    int kind;
    char title[64];
    char text[512];
    char accept[40]; /* the buttons' labels, "" for none */
    char cancel[40];
} openrac_front_notice;

/* An invitation to a game or a clan, shown on the online menu and as a card over the others. */
typedef struct openrac_front_invitation {
    uint32_t id; /* 0: none */
    int clan;    /* to join a clan, not a game */
    char from[33];
    char text[96]; /* "Bakisi Isles, Siege, 6/8" */
} openrac_front_invitation;

/* What a room waits for before its map can be played (openrac_front_match::map_wait). */
enum {
    OPENRAC_FRONT_MAP_HERE,   /* everyone has it */
    OPENRAC_FRONT_MAP_OWN,    /* this player's download */
    OPENRAC_FRONT_MAP_FAILED, /* the same, which failed and is tried again */
    OPENRAC_FRONT_MAP_OTHERS  /* somebody else's download */
};

/* The room this player is in. */
typedef struct openrac_front_match {
    int host, can_start, can_ready;
    int team_play, teams;
    int ready, players, most;
    int countdown; /* seconds, -1 none */
    int locked, map, mode;
    int minutes;
    int my_team;
    int map_wait; /* OPENRAC_FRONT_MAP_* */
    int download; /* this player's per cent of the map, with OPENRAC_FRONT_MAP_OWN */
    char name[64];
    char map_name[32];
    char mode_name[32];
    char rules[192];
    char voice[64];
    char host_name[33];
    char team_names[8][16];
} openrac_front_match;

/* The connection, for the menu's server line and the settings. */
typedef struct openrac_front_link {
    int ping;
    int loss;           /* per cent, -1 unknown */
    int udp;            /* 1 works, 0 blocked, -1 not known */
    int secure;         /* 1 encrypted */
    int players, games; /* on this server now */
    int friend_games;   /* games a friend is in */
    char server[64];
    char region[32];
    char fingerprint[24];
} openrac_front_link;

/* Everything a frame shows. Unknown counts are -1 unless a field says otherwise. */
typedef struct openrac_front_state {
    int stage; /* openrac_front_stage */
    int local; /* a game on this console alone: what needs a server is left out */
    int can_chat, can_talk, talking, holding_talk;
    int voice_off;    /* the server has voice chat, and this player has it switched off */
    int social;       /* friends and clans are answered (the launcher's session) */
    int searching;    /* the game list is being fetched */
    int quick_search; /* Quick Match is looking for a game */
    int filtered;     /* games the player's filters hide */
    int filters_on;   /* a filter is set */

    openrac_front_person me;
    int losses, ladder_size;
    openrac_front_link link;
    openrac_front_match match;
    openrac_front_notice notice;
    openrac_front_rules rules;
    openrac_front_invitation invitation;
    char motd[512];

    const openrac_front_person* friends;
    int friend_count;
    const openrac_front_server* servers;
    int server_count;
    const openrac_front_game* games;
    int game_count;
    const openrac_front_option* filters; /* what the game list shows */
    int filter_count;
    const openrac_front_room* rooms;
    int room_count;
    const openrac_front_person* people; /* in this lobby room, or in the game's room */
    int people_count;
    const openrac_front_person* recent; /* played with lately */
    int recent_count;
    const openrac_front_person* blocked;
    int blocked_count;
    const openrac_front_person* clan; /* the clan's members */
    int clan_count;
    char clan_name[33], clan_tag[17], clan_message[256];
    int clan_leader;                 /* this player leads it */
    const openrac_front_line* lines; /* oldest first */
    int line_count;
    const openrac_front_option* create; /* a new game's options, pages 0 rules, 1 weapons, ... */
    int create_count;
    const char* const* create_pages;
    int create_page_count;
    const openrac_front_option* settings;
    int setting_count;
    const char* const* setting_pages;
    int setting_page_count;
    const openrac_front_fact* facts;
    int fact_count;
    const char* const* fact_pages;
    int fact_page_count;
    const openrac_front_rank* ranks;
    int rank_count;
    const openrac_front_board* boards; /* the rankings this server keeps */
    int board_count;
    int board; /* the one in `ranks`, an index of `boards` */
    const openrac_front_result* results;
    int result_count;
    const char* result_heads[5];
    char voice_trouble[160];  /* why this player cannot talk, "" when nothing is wrong */
    char result_title[64];    /* "Blue team wins" */
    const char* const* skins; /* the skins this player may wear */
    const int32_t* skin_ids;
    int skin_count;
    const char* const* profiles; /* the profiles on this console, for local play */
    int profile_count;
    const char* quick[8];                 /* the quick messages, NULL past the last */
    int map_picture, map_plan;            /* pictures of the map on show, 0 none */
    char create_map[32], create_mode[32]; /* what the game being created has chosen */
    const char* const* reasons;           /* the ready reasons of a report and of an admin's act */
    int reason_count;
    char report_issuer[64]; /* who else may get a report, "" for nobody */
    int game_mutes;         /* this player's mutes end with the game: they have no length */
    int penalty_limit;      /* the longest ban or mute this player may give, minutes; 0 for any */
    int result_icons;       /* the results show everyone's platform and device */
    char map_about[200];

    /* LOADING: what the match is about. */
    char goal[256];
    const openrac_front_fact* terms; /* the rules; one without a value is a line by itself */
    int term_count;
    int weapon_pictures[8];
    int weapon_count;
    uint32_t weapons_on; /* a bit for each of them the match has */
} openrac_front_state;

/* What the player asked for. */
enum openrac_front_command_kind {
    OPENRAC_FRONT_DO_NOTHING,
    OPENRAC_FRONT_DO_LEAVE_ONLINE, /* log out, or leave local play */
    OPENRAC_FRONT_DO_OPENED,       /* id: the screen now up, so the game fetches what it shows */
    OPENRAC_FRONT_DO_QUICK_MATCH,
    OPENRAC_FRONT_DO_CANCEL,        /* stop a search or a join */
    OPENRAC_FRONT_DO_CONNECT,       /* key: a server */
    OPENRAC_FRONT_DO_FAVOURITE,     /* key: a server; value 1 or 0 */
    OPENRAC_FRONT_DO_ADD_SERVER,    /* text: its address; the player goes there */
    OPENRAC_FRONT_DO_REMOVE_SERVER, /* key: a server the player added */
    OPENRAC_FRONT_DO_SHOW_RULES,    /* key: a server, whose rules to read */
    OPENRAC_FRONT_DO_ANSWER_RULES,  /* id: the rules; value 1 accepts, or tries again */
    OPENRAC_FRONT_DO_REFRESH,       /* id: the screen's list */
    OPENRAC_FRONT_DO_FILTER,    /* id: a filter, 0 to clear them all; value: a step or a toggle's */
    OPENRAC_FRONT_DO_JOIN_GAME, /* key: a game; text: its password when it has one */
    OPENRAC_FRONT_DO_CREATE_STEP, /* id: an option; value: -1 or 1, a toggle's 0 or 1 */
    OPENRAC_FRONT_DO_CREATE_TEXT, /* id: an option; text */
    OPENRAC_FRONT_DO_CREATE_GAME,
    OPENRAC_FRONT_DO_SHOW_MAP,  /* key: a game, whose map to show */
    OPENRAC_FRONT_DO_ROOM,      /* id: a chat room */
    OPENRAC_FRONT_DO_SAY,       /* text; id 0 everyone, 1 this player's team */
    OPENRAC_FRONT_DO_SAY_QUICK, /* id: a quick message */
    OPENRAC_FRONT_DO_WHISPER,   /* key: a person; text */
    OPENRAC_FRONT_DO_TALK,      /* value: 1 while the talk button is held */
    OPENRAC_FRONT_DO_VOICE_ON,  /* switch voice chat on in the settings */
    OPENRAC_FRONT_DO_READY,     /* everyone on this console: ready, or not any more */
    OPENRAC_FRONT_DO_START,
    OPENRAC_FRONT_DO_LEAVE_GAME,
    OPENRAC_FRONT_DO_TEAM,          /* value: a team; id: the seat */
    OPENRAC_FRONT_DO_SKIN,          /* value: a skin; id: the seat */
    OPENRAC_FRONT_DO_PROFILE,       /* value: a profile, -1 none; id: the seat */
    OPENRAC_FRONT_DO_INVITE,        /* key: a friend */
    OPENRAC_FRONT_DO_JOIN_PERSON,   /* key: follow a friend into their game */
    OPENRAC_FRONT_DO_ADD_FRIEND,    /* key, or text: a name */
    OPENRAC_FRONT_DO_ANSWER_FRIEND, /* key; value 1 accepts */
    OPENRAC_FRONT_DO_REMOVE_FRIEND, /* key */
    OPENRAC_FRONT_DO_BLOCK,         /* key; value 1 or 0 */
    OPENRAC_FRONT_DO_MUTE_CHAT,     /* key; value 1 or 0 */
    OPENRAC_FRONT_DO_MUTE_VOICE,    /* key; value 1 or 0 */
    OPENRAC_FRONT_DO_MUTE_PINGS,    /* key; value 1 or 0 */
    OPENRAC_FRONT_DO_VOLUME,        /* key; value 0 to 200 */
    OPENRAC_FRONT_DO_REPORT,        /* key; id: the reason; value 1 shares it; text: a note */
    OPENRAC_FRONT_DO_ADMIN,         /* key; id: a power; value: minutes, 0 for ever; text: why */
    OPENRAC_FRONT_DO_INVITE_CLAN,   /* key */
    OPENRAC_FRONT_DO_CLAN,          /* id: OPENRAC_FRONT_CLAN_*; key: a member; text */
    OPENRAC_FRONT_DO_SETTING,       /* id: an option; value: a step or a toggle's; share */
    OPENRAC_FRONT_DO_SETTING_TEXT,  /* id; text */
    OPENRAC_FRONT_DO_ANSWER_NOTICE, /* id: the notice; value 1 accepts; text: a password */
    OPENRAC_FRONT_DO_ANSWER_INVITE, /* id: the invitation; value 1 accepts */
    OPENRAC_FRONT_DO_RANKS,         /* id: a board; value: the first place wanted */
    OPENRAC_FRONT_DO_SERVER         /* name: the server's own action; value; text: what was typed */
};

/* OPENRAC_FRONT_DO_CLAN's ids. */
enum {
    OPENRAC_FRONT_CLAN_CREATE, /* text: "NAME" */
    OPENRAC_FRONT_CLAN_LEAVE,
    OPENRAC_FRONT_CLAN_REMOVE,   /* key */
    OPENRAC_FRONT_CLAN_PROMOTE,  /* key */
    OPENRAC_FRONT_CLAN_WITHDRAW, /* key: take an invitation back */
    OPENRAC_FRONT_CLAN_MESSAGE,  /* text */
    OPENRAC_FRONT_CLAN_DISBAND
};

typedef struct openrac_front_command {
    int kind;
    int id;
    int value;
    float share;
    uint64_t key;
    char name[32];
    char text[256];
} openrac_front_command;

/* A device for the prompts (mpui::front::Device). */
enum {
    OPENRAC_FRONT_DEVICE_PLAYSTATION,
    OPENRAC_FRONT_DEVICE_XBOX,
    OPENRAC_FRONT_DEVICE_KEYBOARD,
    OPENRAC_FRONT_DEVICE_TOUCH
};

/* One frame's input. The bits of `presses`, `held` and `edits` are mpui/front/input.h's Press and
 * EditKey. The pointer is in shares of the game's 4:3 picture: below 0 and past 1 lie the sides of
 * a wider one. */
typedef struct openrac_front_input {
    float seconds;
    int device;
    uint32_t presses, held, edits;
    int has_pointer, touch, pointer_moved, pointer_down, pointer_pressed, pointer_released;
    float x, y, wheel;
    int extend, has_keyboard;
    const char* typed; /* NULL for nothing */
} openrac_front_input;

/* The press a keyboard's key makes in the menus (mpui/front/keys.h), by its USB HID number; 0 for a
 * key they do not use. */
uint32_t openrac_front_key_press(int usage);

/* The menu sounds openrac_front_frame asks for, one bit each. */
enum {
    OPENRAC_FRONT_SOUND_MOVE = 1,
    OPENRAC_FRONT_SOUND_SELECT = 2,
    OPENRAC_FRONT_SOUND_BACK = 4,
    OPENRAC_FRONT_SOUND_DENIED = 8
};

/* Draws one frame over the game's picture and reads its input. Returns the sounds to play. */
uint32_t openrac_front_frame(const openrac_front_state* state, const openrac_front_input* input);

/* Takes the oldest command. Returns 1, or 0 when there is none. */
int openrac_front_take(openrac_front_command* out);

/* Opens `screen` as the player would, over the online menu. OPENRAC_FRONT_PAGE is the server's first
 * page. */
void openrac_front_open(int screen);

/* Takes what the server describes for these menus (docs/port/MULTIPLAYER_LOBBY.md, section 4): its
 * own pages, the screens that offer them, and the commands it leaves out. It stays until the next
 * one, past openrac_front_reset() too. `json` is not kept; NULL forgets the last. Returns 0 for a
 * description that is refused, which changes nothing. */
int openrac_front_describe(const char* json, size_t size);

/* The screen up now, OPENRAC_FRONT_CLOSED before the menus and after openrac_front_reset. */
int openrac_front_screen(void);

/* 1 while the player types: letters are text then, not menu presses. */
int openrac_front_editing(void);

/* Forgets the screens and everything typed, at a logout or when the lobby goes away. */
void openrac_front_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* OPENRAC_MPUI_FRONT_CONTRACT_H */
