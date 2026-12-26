/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The online menu and Multiplayer tab edit the same preferences. Compare the live values
 * before formatting rows so an unchanged frame does no menu construction. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "mp_filters.h"
#include "mp_front_parts.h"
#include "mp_text.h"
#include "mpui/words.h"
#include "openrac/game_host.h"
#include "openrac/social.h"

#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))
#define MESSAGES 8
#define PHRASE_BYTES 128
#define DEVICE_KEY_MAX 1000000

/* Rows have stable ids even when the quick wheel is rearranged. */
enum setting_id {
    VOICE_ON,
    VOLUME,
    MIC_MUTE,
    PUSH,
    TALK_PAD,
    MICROPHONE,
    OUTPUT,
    INPUT_LEVEL,
    GATE,
    SPATIAL,
    MONO,
    SAVER,
    CHAT_ON,
    FILTER,
    QUICK_ONLY,
    CHAT_EVENTS,
    CHAT_PAD,
    PING_PAD,
    CARD,
    INVISIBLE,
    LINES,
    DURATION,
    CHAT_SIZE,
    BACKGROUND,
    MARKERS,
    BADGES,
    SPEAKERS,
    BESIDE,
    PHRASE_HEADING,
    PHRASE_FIRST,
    WHEEL_HEADING = PHRASE_FIRST + MESSAGES,
    WHEEL_FIRST,
    LIST_HEADING = WHEEL_FIRST + MESSAGES,
    LIST_FIRST,
    HOST_HEADING = LIST_FIRST + MP_FILTER_COUNT,
    HOST_FIRST,
    SETTING_COUNT = HOST_FIRST + MP_FILTER_COUNT
};

enum setting_page {
    VOICE,
    CHAT,
    PRIVACY,
    DISPLAY,
    CONNECTION
};

static const char* const pages[] = {"VOICE", "CHAT", "PRIVACY", "DISPLAY", "CONNECTION"};

/* Limits and defaults follow debug/voice.cpp, debug/chat.cpp and mp_chat_hud.c. */
typedef struct {
    int page, kind;
    const char* key;
    const char* label;
    const char* help;
    int initial, low, high, step;
    const char* unit;
} preference;

#define SWITCH(page, key, label, help, initial)                                                    \
    {page, OPENRAC_FRONT_OPTION_TOGGLE, key, label, help, initial, 0, 1, 0, NULL}
#define CHOICE(page, key, label, help, high)                                                       \
    {page, OPENRAC_FRONT_OPTION_CHOICE, key, label, help, 0, 0, high, 0, NULL}
#define SLIDER(page, key, label, help, initial, low, high, step, unit)                             \
    {page, OPENRAC_FRONT_OPTION_SLIDER, key, label, help, initial, low, high, step, unit}

static const preference options[] = {
    [VOICE_ON] = SWITCH(
        VOICE,
        "game_voice",
        "VOICE CHAT",
        "Hear and talk to other players on servers with voice chat.",
        0
    ),
    [VOLUME] = SLIDER(
        VOICE,
        "game_voice_volume",
        "VOICE VOLUME",
        "Set how loud other players sound.",
        80,
        0,
        100,
        1,
        "%"
    ),
    [MIC_MUTE] =
        SWITCH(VOICE, "game_voice_mute", "MUTE ME", "Listen without sending your voice.", 0),
    [PUSH] = SWITCH(
        VOICE,
        "game_voice_push",
        "PUSH TO TALK",
        "Hold a button to talk or turn this off for voice detection in games.",
        0
    ),
    [TALK_PAD] = CHOICE(
        VOICE,
        "game_voice_pad",
        "TALK BUTTON:",
        "Hold this button to talk in the lobby or with push to talk.",
        5
    ),
    [MICROPHONE] = CHOICE(
        VOICE,
        "game_voice_input",
        "MICROPHONE:",
        "Choose which microphone picks up your voice.",
        DEVICE_KEY_MAX
    ),
    [OUTPUT] = CHOICE(
        VOICE,
        "game_voice_output",
        "OUTPUT:",
        "Play voices with game audio or on a separate device.",
        DEVICE_KEY_MAX
    ),
    [INPUT_LEVEL] = SLIDER(
        VOICE,
        "game_voice_mic",
        "MIC VOLUME",
        "Set how loud your voice sounds to others.",
        100,
        0,
        200,
        1,
        "%"
    ),
    [GATE] = SLIDER(
        VOICE,
        "game_voice_gate",
        "DETECTION LEVEL",
        "Raise this to keep background noise from opening the microphone.",
        5,
        0,
        100,
        1,
        "%"
    ),
    [SPATIAL] = SWITCH(
        VOICE,
        "game_voice_3d",
        "3D SOUND",
        "Hear players from their direction and distance in the game.",
        1
    ),
    [MONO] = SWITCH(VOICE, "game_voice_mono", "MONO VOICE", "Hear voices equally in both ears.", 0),
    [SAVER] = SWITCH(VOICE, "game_voice_saver", "DATA SAVER", "Use less data for voice chat.", 0),
    [CHAT_ON] = SWITCH(CHAT, "game_chat", "TEXT CHAT", "Send and receive chat messages.", 1),
    [FILTER] = SWITCH(
        CHAT,
        "game_chat_filter",
        "SWEAR FILTER",
        "Hide swear words in messages and player names.",
        1
    ),
    [QUICK_ONLY] =
        SWITCH(CHAT, "game_quick_only", "QUICK CHAT ONLY", "Use only the quick messages.", 0),
    [CHAT_EVENTS] = SWITCH(
        CHAT,
        "game_chat_events",
        "JOIN AND LEAVE MESSAGES",
        "Show when players join or leave the room.",
        1
    ),
    [CHAT_PAD] = CHOICE(
        CHAT, "game_chat_pad", "QUICK CHAT BUTTON:", "Hold this button to pick a quick message.", 3
    ),
    [PING_PAD] = CHOICE(
        CHAT,
        "game_ping_pad",
        "TEAM PING BUTTON:",
        "Tap to mark a spot or hold to choose a marker.",
        3
    ),
    [CARD] = SWITCH(
        PRIVACY,
        "game_card_visible",
        "SHOW MY PLAYER CARD",
        "Show your system, controls and game version to other players.",
        1
    ),
    [INVISIBLE] = SWITCH(PRIVACY, NULL, "INVISIBLE", "Appear offline to friends.", 0),
    [LINES] = SLIDER(
        DISPLAY,
        "game_chat_lines",
        "CHAT LINES",
        "Set how many messages stay on screen during a game.",
        5,
        1,
        10,
        1,
        ""
    ),
    [DURATION] = SLIDER(
        DISPLAY,
        "game_chat_seconds",
        "CHAT TIME",
        "Set how long each message stays on screen.",
        8,
        2,
        30,
        1,
        " s"
    ),
    [CHAT_SIZE] = SLIDER(
        DISPLAY,
        "game_chat_size",
        "CHAT TEXT SIZE",
        "Make chat easier to read in a game.",
        100,
        75,
        160,
        5,
        "%"
    ),
    [BACKGROUND] = SLIDER(
        DISPLAY,
        "game_chat_background",
        "CHAT BACKGROUND",
        "Darken the area behind messages.",
        0,
        0,
        100,
        5,
        "%"
    ),
    [MARKERS] =
        SWITCH(DISPLAY, "game_ping_markers", "TEAM MARKERS", "Show spots marked by team pings.", 1),
    [BADGES] = SWITCH(
        DISPLAY,
        "game_score_badges",
        "SCOREBOARD DEVICE ICONS",
        "Show system and control icons on the scoreboard.",
        1
    ),
    [SPEAKERS] = SWITCH(
        DISPLAY, "game_voice_overlay", "SHOW SPEAKERS", "Show who is speaking during a game.", 1
    ),
    [BESIDE] = SWITCH(
        DISPLAY,
        "game_split_screen",
        "SIDE BY SIDE SPLIT SCREEN",
        "Put two players' views side by side, not one above the other.",
        0
    )
};

static const char* const talk_buttons[] =
    {"Mic / Misc 1", "Left paddle", "Right paddle", "Touchpad", "Misc 2", "D-pad down"};
static const char* const chat_buttons[] = {"D-pad up", "Misc 1", "Touchpad", "Right paddle"};
static const char* const ping_buttons[] =
    {"D-pad right", "Right paddle 2", "Left paddle 2", "Misc 3"};
static const char* const directions[] = {
    "NORTH:", "NORTH EAST:", "EAST:", "SOUTH EAST:", "SOUTH:", "SOUTH WEST:", "WEST:", "NORTH WEST:"
};
static const char* const order_keys[] =
    {"game_quick_n",
     "game_quick_ne",
     "game_quick_e",
     "game_quick_se",
     "game_quick_s",
     "game_quick_sw",
     "game_quick_w",
     "game_quick_nw"};

/* Only inputs to row construction are cached. Keys and text stay in their original stores. */
typedef struct {
    int values[SETTING_COUNT];
    int profile, locked, language;
    int selectable[2];
    char devices[2][128];
    char phrases[MESSAGES][PHRASE_BYTES + 1];
} preferences;

_Static_assert(COUNT(options) == PHRASE_HEADING, "Keep preference ids in the table order");
_Static_assert(COUNT(order_keys) == MESSAGES, "Each wheel direction needs its own saved id");
_Static_assert(sizeof openrac_online.hud.phrases[0] == PHRASE_BYTES + 1, "Chat message size");

static preferences previous;
static openrac_front_option rows[SETTING_COUNT];

/* Button conflicts follow debug/match_buttons.h. The four ping choices are disjoint. */
static int conflict(int talk, int chat) {
    static const int shared[] = {-1, 0, 3, 2};
    return shared[chat] == talk;
}

/* A damaged wheel is displayed in its original order, like the in-game editor. */
static void read_wheel(preferences* current) {
    unsigned seen = 0;
    int* order = current->values + WHEEL_FIRST;
    for (int i = 0; i < MESSAGES; ++i) {
        const int id = openrac_game_option(order_keys[i], i);
        order[i] = id < 0 ? 0 : id >= MESSAGES ? MESSAGES - 1 : id;
        seen |= 1u << order[i];
        const char* phrase = openrac_game_quick_phrase(i, NULL);
        const size_t length = strlen(phrase);

        /* A phrase too long for the chat packet falls back to its preset. */
        if (length <= PHRASE_BYTES) {
            memcpy(current->phrases[i], phrase, length + 1);
        }
    }

    if (seen != (1u << MESSAGES) - 1) {
        for (int i = 0; i < MESSAGES; ++i) {
            order[i] = i;
        }
    }

    current->language = openrac_game_language;
}

/* A filter row always uses the Multiplayer tab's choice, including the voice default. */
static void read_preferences(preferences* current) {
    const openrac_social_profile* profile = openrac_social_read();
    int* values = current->values;
    for (int i = 0; i < COUNT(options); ++i) {
        const preference* opt = &options[i];
        if (opt->key) {
            const int v = openrac_game_option(opt->key, opt->initial);
            values[i] = v < opt->low ? opt->low : v > opt->high ? opt->high : v;
        }
    }

    if (profile) {
        current->profile = 1;
        current->locked = profile->locked;
        values[INVISIBLE] = profile->invisible;
    }

    if (conflict(values[TALK_PAD], values[CHAT_PAD])) {
        values[CHAT_PAD] = 0;
    }

    /* The worker enumerates devices off the game thread. */
    if (values[VOICE_ON] && openrac_online.voice_device) {
        for (int i = 0; i < 2; ++i) {
            current->selectable[i] =
                openrac_online.voice_device(i == 0, values[MICROPHONE + i], 0, current->devices[i])
                >= 0;
        }
    }

    read_wheel(current);
    for (int host = 0; host <= 1; ++host) {
        const int first = host ? HOST_FIRST : LIST_FIRST;
        for (int i = 0; i < mp_filter_count(host); ++i) {
            values[first + i] = mp_filter_choice(host, i);
        }
    }
}

/* The contract holds shorter labels than some device names and saved phrases. */
static void display_value(openrac_front_option* row, const char* text) {
    size_t n = strlen(text);
    if (n >= sizeof row->value) {
        n = sizeof row->value - 1;

        /* Leave every visible UTF-8 character complete. */
        while (n && ((unsigned char)text[n] & 0xC0) == 0x80) {
            --n;
        }
    }

    memcpy(row->value, text, n);
    row->value[n] = 0;
}

/* Return the reason this setting is unavailable, or NULL for a live control. */
static const char* disabled(int id, const preferences* current) {
    const int* v = current->values;
    if (((id > VOICE_ON && id <= SAVER) || id == SPEAKERS) && !v[VOICE_ON]) {
        return "Turn on voice chat first.";
    }

    if ((id == MICROPHONE || id == OUTPUT) && !current->selectable[id - MICROPHONE]) {
        return "Connect a device and join a server with voice chat.";
    }

    if (id == GATE && v[PUSH]) {
        return "Turn off push to talk to use voice detection.";
    }

    if (id == INVISIBLE && !current->profile) {
        return "Sign in to your player account first.";
    }

    if (id == INVISIBLE && current->locked) {
        return "Unlock your account in the launcher first.";
    }

    if (!v[CHAT_ON]
        && (id == QUICK_ONLY || id == CHAT_EVENTS || id == CHAT_PAD
            || (id >= LINES && id <= BACKGROUND) || (id >= PHRASE_FIRST && id < LIST_HEADING))) {
        return "Turn on text chat first.";
    }

    if (v[QUICK_ONLY] && id >= PHRASE_FIRST && id < WHEEL_HEADING) {
        return "Turn off quick chat only to write your own messages.";
    }

    return NULL;
}

/* Row indices are the command ids. The heading rows are never selectable. `label` and `help` are
 * English, shown in the game's language. */
static openrac_front_option* describe(
    int id, int page, int kind, const char* label, const char* help
) {
    openrac_front_option* row = &rows[id];
    *row = (openrac_front_option){.id = id, .kind = kind, .page = page, .enabled = 1};
    snprintf(row->label, sizeof row->label, "%s", openrac_say(label));
    snprintf(row->help, sizeof row->help, "%s", openrac_say(help));
    return row;
}

/* A slider's step and share are fractions of its full range. */
static void describe_option(int id, const preferences* current) {
    const preference* opt = &options[id];
    const int v = current->values[id];
    openrac_front_option* row = describe(id, opt->page, opt->kind, opt->label, opt->help);
    if (opt->kind == OPENRAC_FRONT_OPTION_TOGGLE) {
        row->on = v;
    } else if (opt->kind == OPENRAC_FRONT_OPTION_SLIDER) {
        const float range = (float)(opt->high - opt->low);
        row->share = (float)(v - opt->low) / range;
        row->step = (float)opt->step / range;
        snprintf(row->value, sizeof row->value, "%d%s", v, opt->unit);
    } else if (id == MICROPHONE || id == OUTPUT) {
        const char* device = current->devices[id - MICROPHONE];
        display_value(row, device[0] ? device : openrac_say("Default"));
    } else if (id == TALK_PAD) {
        display_value(row, openrac_say(talk_buttons[v]));
    } else if (id == CHAT_PAD) {
        display_value(row, openrac_say(chat_buttons[v]));
    } else {
        display_value(row, openrac_say(ping_buttons[v]));
    }
}

/* A custom phrase follows its preset when two directions trade places. The presets shown are the
 * lobby's; on a map the same direction holds that mode's phrase. */
static void describe_wheel(const preferences* current) {
    describe(PHRASE_HEADING, CHAT, OPENRAC_FRONT_OPTION_HEADING, "QUICK MESSAGES", "");
    describe(WHEEL_HEADING, CHAT, OPENRAC_FRONT_OPTION_HEADING, "WHEEL PRESETS", "");

    for (int i = 0; i < MESSAGES; ++i) {
        const int id = current->values[WHEEL_FIRST + i];
        const char* preset = mp_text_quick(0, mp_text_quick_slot(MP_QUICK_LOBBY, id));
        const char* phrase = current->phrases[id];
        openrac_front_option* text =
            describe(PHRASE_FIRST + i, CHAT, OPENRAC_FRONT_OPTION_TEXT, directions[i], "");
        openrac_say_with(
            text->help,
            sizeof text->help,
            "Write a message or enter \"{0}\" to restore the preset.",
            (const char* const[]){preset, NULL}
        );
        text->most = PHRASE_BYTES;
        display_value(text, *phrase && !current->values[QUICK_ONLY] ? phrase : preset);
        openrac_front_option* choice = describe(
            WHEEL_FIRST + i,
            CHAT,
            OPENRAC_FRONT_OPTION_CHOICE,
            directions[i],
            "Swap this preset and its custom message with another direction."
        );
        display_value(choice, preset);
    }
}

/* The Multiplayer tab's rules() uses mp_filter_choice, mp_filter_value and mp_filter_step
 * through mp_tab.c. Keep both lists in the filter module's order. */
static void describe_filters(const preferences* current, int host) {
    static const char* const list_help[] =
        {"Choose which controls the host may use.",
         "Include games hosted on Windows.",
         "Include games hosted on Linux.",
         "Include games hosted on macOS.",
         "Include games hosted on Android.",
         "Include games hosted on other systems.",
         "Hide games above this ping.",
         "Show only games for trusted players.",
         "Show all games or only those with voice chat.",
         "Choose whether to hide games hosted by blocked players.",
         "Hide games that need a password.",
         "Hide games with no free spots.",
         "Show only games you can join."};
    static const char* const host_help[] =
        {"Choose which controls players may use in games you host.",
         "Let Windows players join your games.",
         "Let Linux players join your games.",
         "Let macOS players join your games.",
         "Let Android players join your games.",
         "Let players on other systems join your games.",
         "Set the highest ping allowed in games you host.",
         "Let only trusted players join your games.",
         "Choose who can talk in games you host.",
         "Choose whether blocked players can join your games.",
         "Keep games you host out of the public list.",
         "Remove inactive players from games you host.",
         "Let players join while your match runs."};
    _Static_assert(COUNT(list_help) == MP_FILTER_COUNT, "Each game filter needs help");
    _Static_assert(COUNT(host_help) == MP_FILTER_COUNT, "Each hosting rule needs help");
    const int first = host ? HOST_FIRST : LIST_FIRST;
    const int platforms = mp_filter_platforms(host);
    describe(
        first - 1, CONNECTION, OPENRAC_FRONT_OPTION_HEADING, host ? "HOSTING" : "FIND GAME", ""
    );
    for (int i = 0; i < mp_filter_count(host); ++i) {
        const int id = first + i;
        char label[64];
        openrac_say_with(
            label,
            sizeof label,
            "{0}:",
            (const char* const[]){openrac_say(mp_filter_name(host, i)), NULL}
        );
        openrac_to_capitals(label);

        openrac_front_option* row = describe(
            id, CONNECTION, OPENRAC_FRONT_OPTION_CHOICE, label, host ? host_help[i] : list_help[i]
        );
        display_value(row, openrac_say(mp_filter_value(host, i, current->values[id])));

        /* The filter module always requires at least one platform. */
        if (i >= MP_FILTER_WINDOWS && i <= MP_FILTER_OTHER
            && platforms == (1 << (i - MP_FILTER_WINDOWS))) {
            row->enabled = 0;
            snprintf(
                row->help, sizeof row->help, "%s", openrac_say("Allow another platform first.")
            );
        }
    }
}

/* Commands can arrive after a profile edit or a device change. Recheck before applying one. */
static void update_rows(void) {
    preferences current = {0};
    read_preferences(&current);

    if (rows[0].label[0] && !memcmp(&previous, &current, sizeof current)) {
        return;
    }

    previous = current;
    for (int id = 0; id < COUNT(options); ++id) {
        describe_option(id, &current);
    }

    describe_wheel(&current);
    for (int i = 0; i < LIST_HEADING; ++i) {
        const char* reason = disabled(i, &current);
        if (reason && rows[i].kind != OPENRAC_FRONT_OPTION_HEADING) {
            rows[i].enabled = 0;
            snprintf(rows[i].help, sizeof rows[i].help, "%s", openrac_say(reason));
        }
    }

    describe_filters(&current, 0);
    describe_filters(&current, 1);
}

void rac3_front_fill_settings(openrac_front_state* state) {
    static const char* names[COUNT(pages)];

    update_rows();
    for (int i = 0; i < COUNT(pages); ++i) {
        names[i] = openrac_say(pages[i]);
    }

    state->settings = rows;
    state->setting_count = COUNT(rows);
    state->setting_pages = names;
    state->setting_page_count = COUNT(pages);
}

/* Do not overwrite the hidden end of a saved message if the player accepted its preview. */
static void edit_phrase(int id, const openrac_front_command* command) {
    const char* text = command->text;
    if (!memchr(text, 0, sizeof command->text) || !strcmp(text, rows[id].value)) {
        return;
    }

    const int wire = previous.values[WHEEL_FIRST + id - PHRASE_FIRST];
    char clean[PHRASE_BYTES + 1] = {0};
    if (*text && !mp_text_clean(clean, (const uint8_t*)text, strlen(text), 0)) {
        return;
    }

    /* Typing the preset back restores it. */
    if (!strcmp(clean, mp_text_quick(0, mp_text_quick_slot(MP_QUICK_LOBBY, wire)))) {
        clean[0] = 0;
    }

    openrac_game_quick_phrase(wire, clean);
}

/* Distinct directions must still cover all eight wire ids after an edit. */
static void move_preset(int id, int by) {
    const int old = previous.values[id];
    const int next = (old + MESSAGES + by) % MESSAGES;
    for (int i = 0; i < MESSAGES; ++i) {
        if (previous.values[WHEEL_FIRST + i] == next) {
            openrac_game_set_option(order_keys[i], old);
            openrac_game_set_option(order_keys[id - WHEEL_FIRST], next);
            return;
        }
    }
}

/* A device stores its stable key. Pad choices skip the other action's button. */
static void step_choice(int id, int by) {
    if (id >= LIST_FIRST) {
        const int host = id >= HOST_FIRST;
        mp_filter_step(host, id - (host ? HOST_FIRST : LIST_FIRST), by);
        return;
    }

    if (id >= WHEEL_FIRST) {
        move_preset(id, by);
        return;
    }

    const preference* opt = &options[id];
    const int* v = previous.values;
    if (id == MICROPHONE || id == OUTPUT) {
        char name[128];
        const int key = openrac_online.voice_device(id == MICROPHONE, v[id], by, name);

        if (key >= 0) {
            openrac_game_set_option(opt->key, key);
        }

        return;
    }

    const int count = opt->high + 1;
    int next = (v[id] + count + by) % count;
    if ((id == TALK_PAD && conflict(next, v[CHAT_PAD]))
        || (id == CHAT_PAD && conflict(v[TALK_PAD], next))) {
        next = (next + count + by) % count;
    }

    openrac_game_set_option(opt->key, next);
}

int rac3_front_settings_command(const openrac_front_command* command) {
    const int text = command->kind == OPENRAC_FRONT_DO_SETTING_TEXT;
    if (!text && command->kind != OPENRAC_FRONT_DO_SETTING) {
        return 0;
    }

    const int id = command->id;
    if ((unsigned)id >= SETTING_COUNT) {
        return 1;
    }

    update_rows();
    const openrac_front_option* row = &rows[id];
    if (!row->enabled || text != (row->kind == OPENRAC_FRONT_OPTION_TEXT)) {
        return 1;
    }

    if (text) {
        edit_phrase(id, command);
    } else if (row->kind == OPENRAC_FRONT_OPTION_CHOICE && command->value) {
        step_choice(id, command->value > 0 ? 1 : -1);
    } else if (row->kind == OPENRAC_FRONT_OPTION_TOGGLE) {
        /* Account visibility is acknowledged and saved by the launcher. */
        if (id == INVISIBLE) {
            openrac_social_invisible(!!command->value);
        } else {
            openrac_game_set_option(options[id].key, !!command->value);
        }
    } else if (row->kind == OPENRAC_FRONT_OPTION_SLIDER && isfinite(command->share)) {
        const preference* opt = &options[id];
        const float share = fminf(1, fmaxf(0, command->share));
        const int steps = (opt->high - opt->low) / opt->step;
        const int position = (int)(share * (float)steps + 0.5f);
        openrac_game_set_option(opt->key, opt->low + position * opt->step);
    }

    return 1;
}
