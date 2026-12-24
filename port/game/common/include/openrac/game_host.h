/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Between a game's program (main.cpp), the library replacements every game
 * shares (lib/) and what hostgen generates for each game (game_info.c,
 * libraries.c, port/tools/hostgen).
 *
 * The replacements are C, written against guest.h like the translated game:
 * their arguments are the game's values and addresses. They implement the
 * libraries' APIs as the games use them (libraries.tsv lists each one), from
 * what the game's own code shows and what is publicly known of each API;
 * nothing of Sony's is in them. Below them, the port never models the
 * console: a read is a read of the extracted disc image, a memory card is a
 * folder, a frame ends where the game waits for vsync, and the game's display
 * list goes to the port's renderer as data.
 */
#ifndef OPENRAC_GAME_HOST_H
#define OPENRAC_GAME_HOST_H

#include "openrac/guest.h"
#include "openrac/material.h"
#include "openrac/ui_item.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- The game, from its hostgen.json (generated game_info.c) ---- */

typedef struct openrac_game_info {
    const char* id;     /* "rac1-pal": port/game/<id>, the program openrac-<id> */
    const char* title;  /* "Ratchet & Clank (PAL)" */
    const char* game;   /* "rac1": the extractor's and the launcher's name for it */
    const char* serial; /* "SCES_509.16": its executable on the disc */
    int frame_rate;     /* 50 (PAL) or 60 */
    const char* entry;  /* the game's main, or NULL while it is not known */
    int tick_rate; /* the ticks a second the port runs it at: 60, or 50 for a disc whose code has
                           50 Hz built in (hostgen.json "tick_rate"; Going Commando's PAL) */
} openrac_game_info;

extern const openrac_game_info openrac_game;

/* Runs the game's entry (its main). Returns false if the game has none yet. */
int openrac_game_run(void);

/* The level program that is loaded, or OPENRAC_OVERLAY_EXE: which overlay a
 * code address means. Generated as "the executable" unless the game's
 * hostgen.json says the game provides it ("overlay_hook", in host/). */
int openrac_game_loaded_overlay(void);

/* Sets the level program back to `overlay` when a warm save-state is restored (mods.cpp). The game
 * with "overlay_hook" provides it beside openrac_game_loaded_overlay; otherwise it is generated as
 * doing nothing. */
void openrac_game_restore_overlay(int overlay);
/* The library state a save-state keeps beside game memory (lib/kernel.c): the handlers, the IOP's
 * memory, the RPC clients and the sound. Returns its size in bytes; saves it into `out`, which must
 * hold exactly that many (0, or -1 when it does not or no copy could be made); loads it from `in`
 * (0, or -1 when it is not one). Clears the level programs a cold save-state loads again. */
size_t openrac_game_snapshot_extra_size(void);
int openrac_game_snapshot_extra_save(void* out, size_t capacity);
int openrac_game_snapshot_extra_load(const void* in, size_t size);
void openrac_game_clear_level_programs(void);

/* Every function by code address (generated functions.c). */
void openrac_game_register_functions(void);

/* ---- Set by the program before the game starts ---- */

/* The disc's files, as the extractor wrote them (iso_data/<game>/): the file system's files,
 * every other sector as lumps, and sectors.tsv, the map from each sector to its file
 * (assets/disc/sector_map.h). The game reads its data by sector through the map; the image
 * itself is never opened. */
extern const char* openrac_game_disc_files;

/* Whether the map in openrac_game_disc_files could be read (lib/disc_files.cpp). */
int openrac_disc_available(void);
/* `size` bytes of the disc at byte `offset` (sector * 2048), into `dst`: 1, or 0 when the map
 * cannot give them (logged). Safe from any thread. */
int openrac_disc_read(uint64_t offset, void* dst, uint64_t size);
/* As openrac_disc_read, but stopping at the disc's end: the bytes read. */
uint64_t openrac_disc_read_some(uint64_t offset, void* dst, uint64_t size);
/* A file the extractor wrote, by its path in openrac_game_disc_files
 * ("programs/I5BOOTN.ELF.records"): its size, or UINT64_MAX when it is not there; and the first
 * `size` bytes of it into `dst` (1, or 0 when it is shorter or cannot be read). */
uint64_t openrac_disc_file_size(const char* path);
int openrac_disc_read_file(const char* path, void* dst, uint64_t size);
/* Portable presentation's own mechanical/chirp cues, mixed with game audio. */
void openrac_game_infobot_sound(int opening);
void openrac_game_special_sound(int item);
int openrac_game_special_available(int item);

/* A folder of edited levels (--mods), or NULL: its patches.tsv lists the disc
 * sectors that are read from files beside it instead (OpenRAC Editor's openrac/tools/pack.py writes
 * both). The disc image itself is never changed. */
extern const char* openrac_game_mods_dir;

/* An enabled map mod, or NULL for the campaign. The runtime checked map.json against this disc.
 * The map uses `level`'s program with its own data. Spawn is in game units, heading in radians.
 * Map sessions start a fresh game with memory cards disabled. */
struct openrac_map_config {
    const char* name;
    int level;
    float spawn[3];
    float heading;
    int skip_movies;
    int skip_cutscenes;
};
extern const struct openrac_map_config* openrac_game_map;

/* A registered ship destination, separate from the active map and its guest template ID. */
extern const struct openrac_map_config* openrac_game_destinations;
extern unsigned openrac_game_destination_count;
extern int
    openrac_game_active_destination; /* -1: the campaign; otherwise an index in that registry */
/* Counts the times the destination changed, so a reader can tell its mods folder may have. */
extern unsigned openrac_game_mods_generation;
/* Makes destination `index` the active one (-1: the campaign), with its map and mods folder. An
 * index outside the registry ends the program through openrac_game_crash. */
void openrac_game_select_destination(int index);
/* The folder destination `index`'s files are read from, or NULL for none. */
const char* openrac_game_destination_dir(int index);

/* The first memory card's folder (the second is beside it, <folder>.slot2). */
extern const char* openrac_game_card_dir;

/* The loaded mods that make a save modded, as a JSON array for the save mark:
 * [{"id":"randomizer","version":"1.0.0"}]. Only mods that can change the game or keep data with
 * it count: no built-in, no input or cosmetic mod. "[]" for none and in purist mode (--no-mods).
 * The mod loader sets it (game/common/mods.cpp) and rebuilds it when the mods' save data changes,
 * on the game's thread; never null after that. lib/mc.c writes it beside each save the game writes
 * (launcher/core/src/saves.rs reads it). */
extern const char* openrac_game_loaded_mods;

/* Borrowed until loader shutdown. Enumerate on the game thread from zero to the first null id.
 * Online counts all external modules and data mounts, even ones that leave saves unmarked. */
struct openrac_online_mod {
    const char* id;
    const char* name;
};
struct openrac_online_mod openrac_game_online_mod(unsigned index);

/* Returns 1 when memory card slot `slot` holds a player's save that has mods in it: its mark names
 * a mod that changed the game in progress, then or in a save it was continued from (lib/mc.c).
 * 0 for a plain save, an empty slot and a slot out of range. Reads files: call it seldom. */
int openrac_game_save_modded(int slot);

/* Fills `marks[0..slots)` with openrac_game_save_modded's answers when `*draws_left` has run out,
 * then sets it to wait about a second of draws again: a card page is drawn every frame and a save
 * written far less often. A caller sets `*draws_left` to 0 to look again at its next draw. */
void openrac_game_save_marks_follow(int* marks, int slots, int* draws_left);

/* The memory card slot of the save the game last read whole (Load Game) or wrote (a save), and that
 * save's seconds played; -1 for none since the start. lib/mc.c keeps them; a game's
 * save_slot_current reads them (openrac_api.save_slot_current). */
extern int openrac_game_save_in_use;
extern int32_t openrac_game_save_in_use_seconds;

/* Set by the mods' loader (interface 1.16, the mods' data kept with the saves; game/common/mods.cpp,
 * null until it loads), called by lib/mc.c: a save the game has just written at `path` (its mark set; `players` 0
 * for one of the blank slots the game writes on a fresh card), and a save it has just read whole
 * (Load Game) from `slot`. */
extern void (*openrac_game_save_written)(const char* path, int players);
extern void (*openrac_game_save_read)(const char* path, int slot);
/* The same, called by a game's host when the game starts a new game (Ratchet & Clank: NewGameInit,
 * rac1/host/boot.c), before the save it may write right after: the mods' data starts empty. A game
 * without it is still seen starting one once it plays with no save of its own (save_slot_current). */
extern void (*openrac_game_new_game)(void);

/* Online chat is installed by the game at login and removed when the game link closes.
 * All access runs on the game/window thread. The frontend owns input and version. */
struct openrac_player_card {
    int visibility, platform, input, official;
    char other[17], version[33], build[33], mods[5];
};

struct openrac_chat_member {
    int32_t session;
    uint64_t account;
    int32_t game_id; /* Medius id shown in Players and Player Details. */
    int client, team, muted;
    int ping_ms_plus_one; /* Zero until the server has measured this session. */
    unsigned ping_muted; /* One bit per local player on this console. */
    int voice, speaking; /* 0 absent, 1 ineligible, 2 eligible. Speaking is local playout. */
    char name[129];
    struct openrac_player_card card;
};

struct openrac_chat_line {
    int64_t time;
    int64_t
        shown; /* First match feed pass, or -1 while queued. Keep receipt time for other views. */
    int32_t sender;
    int32_t destination; /* Nonzero only for private lines. */
    int team, channel, quick;
    char name[129], text[129];
    struct openrac_player_card card;
};

/* ROSTER is indexed by game slot. Session zero means empty, team -1 individual. */
struct openrac_online_seat {
    int32_t session;
    int local, team;
};

/* Rendered camera and the first local character of each speaking console. The window
 * consumes these values synchronously, before the next overlay can replace the map. */
struct openrac_transport;

struct openrac_voice_scene {
    uint32_t revision;
    int mode, spatial, admitted;
    int64_t mute_until; /* Host milliseconds, -1 until lifted. The server may shorten this. */
    int mute_received;  /* A negotiated deadline supersedes the explanatory notices. */
    int game_muted;     /* A game-only notice from a server without deadline updates. */
    int lobby, push;    /* Named rooms require push to talk; the menus hold `push` in every room. */
    float eye[3], left[3];

    struct {
        int valid;
        float position[3];
    } heroes[24];
};

/* Map controls use the same indices for pad navigation and hit testing. Only the
 * window edits a draft. The map publishes the hit areas it actually drew, in
 * fractions of the 4:3 picture including both players' views. */
enum openrac_chat_action {
    OPENRAC_CHAT_SHIFT = 45,
    OPENRAC_CHAT_CAPS,
    OPENRAC_CHAT_SPACE,
    OPENRAC_CHAT_DONE,
    OPENRAC_CHAT_DELETE,
    OPENRAC_CHAT_CANCEL,
    OPENRAC_CHAT_CHANNEL,
    OPENRAC_CHAT_SWITCH,
    OPENRAC_CHAT_OLDER,
    OPENRAC_CHAT_NEWER,
    OPENRAC_CHAT_PLAYERS,
    OPENRAC_CHAT_MUTE,
    OPENRAC_CHAT_MUTE_VOICE,
    OPENRAC_CHAT_OPEN,
    OPENRAC_CHAT_TALK,
    OPENRAC_CHAT_ACTIONS
};

struct openrac_chat_editor {
    int open, team, quick, wheel, rejected, page, caps, choice, offset;
    int32_t player; /* The displayed session, independent of the roster's order. */
    uint64_t account;
    int order[8];
    char text[129];
    /* The window owns the byte selection. The HUD publishes the measured
     * caret stops and the draft's row in the same picture as its buttons. */
    int caret, anchor;
    float edit_x[129], edit_y, edit_half_h;
    /* A menu sound the map plays with its next picture: 3 a cursor move, 4 a choice. */
    int sound;
};

/* A tap on the draft requests typing. A drag only moves the selection. */
static inline int openrac_chat_keyboard_tap(
    const struct openrac_chat_editor* editor, int touch, int selecting, int dragged
) {
    return touch && selecting && !dragged && editor->open && !editor->quick && !editor->player;
}

struct openrac_chat_hit {
    float x, y, half_w, half_h;
};

struct openrac_match_hud {
    int visible, touch, views;
    int system_keyboard; /* The device can offer its own keyboard on a draft tap. */
    int mic_off, udp_blocked;
    float levels[64];     /* Playout by member index, before spatial gain. */
    char phrases[8][129]; /* Empty slots use the localised preset. */
    int scores[2];        /* Per-view visibility, also suppresses world markers. */
    /* Live scoreboard, published only by the map's drawing callback. */
    uint32_t score_tick;
    int score_pages, score_step, page_turn;
    int voice, talk, held, waiting;
    int pressed;         /* Any talk control (key, pad button or finger) is down. */
    int permission;      /* 1 requests microphone help, 2 already shown for this denial. */
    const char* warning; /* Static status text published with the voice snapshot. */
    const char* trouble; /* The same in the menus too, NULL while nothing is wrong. */
    struct openrac_chat_editor editor[2];
    struct openrac_chat_hit hit[2][OPENRAC_CHAT_ACTIONS];
    int pages;
    char keys[4][45][4]; /* Each disc key as one UTF-8 character. */
    uint16_t glyphs[256];
};

struct openrac_online_session {
    int active, match, staging, extended, input;
    struct openrac_match_hud hud;
    const struct openrac_mp_tab* tab; /* Optional online menu services for this game. */

    int32_t session, host;
    const char* version;
    const char* quick[8];
    int count, lines;
    struct openrac_chat_member members[64];
    struct openrac_online_seat seats[24];

    /* The scoring slots stop changing when the match ends. */
    struct {
        int32_t session;
        int local, team;
        uint64_t account;
    } results[24];
    struct openrac_chat_line history[64];
    /* A negative quick id sends text. Zero return means the line was refused. */
    int (*send)(int team, int quick, const char* text);
    void (*mute)(int32_t session);
    int64_t (*now)(void);

    /* Team markers. The frontend only selects a kind (1..4); the game owns the ray and HUD. */
    struct {
        unsigned players;
        int selection[2], release[2], touch;
    } ping;

    void (*mute_ping)(int32_t session, int local);
    struct openrac_voice_scene voice;
    void (*voice_setup)(const struct openrac_transport* link, const uint8_t* body, size_t size);
    void (*voice_tick)(int log);
    int (*voice_mute)(const struct openrac_chat_member* player, int toggle);
    /* Read a device label and return its key after a step, or -1 if there is no choice.
     * Pass zero for by to leave the selection alone. Key zero uses the default device. */
    int (*voice_device)(int input, int selected, int by, char label[128]);
    void (*voice_close)(int logout);
    /* The game thread owns relay framing. A failed send queues the same body on TCP. */
    int (*state_send)(const uint8_t* body, size_t size);
    /* Secure UDP setup, bind, state echo, state support and running bits, in that order. */
    unsigned (*network)(uint64_t* received, uint64_t* expected);
    size_t (*state_receive)(uint8_t* body, size_t capacity, unsigned* dropped);

    /* A negotiated game server supplies the available actions for each current session.
     * `trusted`: host for trusted players only (the server checks scores; none go on the wire). */
    struct {
        int platform, available, voice, same_input, same_platform, hidden, actions;
        int trusted;
        int32_t selected;
        int action;
        const char* (*label)(int32_t session, int action);
        int (*run)(int32_t session, int action);
    } filters;
};

extern struct openrac_online_session openrac_online;

/* Seconds left on a server voice mute. Zero permits capture and -1 waits for the server. */
static inline int openrac_voice_mute_seconds(int64_t now) {
    const struct openrac_voice_scene* voice = &openrac_online.voice;
    if (voice->game_muted || voice->mute_until < 0) {
        return -1;
    }
    return voice->mute_until > now ? (int)((voice->mute_until - now + 999) / 1000) : 0;
}

/* The in-match Players panel's entries, in order. An entry that does not apply to the shown
 * player is greyed and the cursor passes over it, as the pause menu's are (func_L39_005E4150). */
enum {
    OPENRAC_ROSTER_MUTE,
    OPENRAC_ROSTER_MUTE_VOICE,
    OPENRAC_ROSTER_CANCEL,
    OPENRAC_ROSTER_ROWS
};

static inline int openrac_roster_row(const struct openrac_chat_member* player, int row) {
    if (row == OPENRAC_ROSTER_CANCEL) {
        return 1;
    }
    if (!player || player->session == openrac_online.session) {
        return 0;
    }
    return row == OPENRAC_ROSTER_MUTE ? openrac_online.mute != 0
                                      : player->voice == 2 && openrac_online.voice_mute != 0;
}

/* The console's language setting (sceScfGetLanguage): 1 English, 2 French,
 * 3 Spanish, 4 German, 5 Italian. */
extern int openrac_game_language;

/* An option the game keeps in its own memory, which a console forgets at power off (rac1: the
 * language and the Sound page), remembered between runs in the port's settings (key game_*): its
 * value, or `fallback` while none is remembered; and remember one (the file is written when it
 * changed). "game_language" is the console's language above, which the port starts with. */
int openrac_game_option(const char* key, int fallback);
void openrac_game_set_option(const char* key, int value);

/* Read a saved quick message by wire id, or replace it when text is non-null. An empty
 * message restores the translated preset. The pointer lasts until that message changes. */
const char* openrac_game_quick_phrase(int id, const char* text);

/* ---- Provided by the program, called by the replacements ---- */

/* The game finished a frame and waits for vsync (sceGsSyncV): present what
 * the renderer has, pump input, keep the frame rate. Returns the field the
 * console would report (0 or 1, alternating). */
int openrac_game_vsync(void);

/* Called by the window's frame loop with the frame number, after each vertical blank, when a game
 * installs it (rac1: the direct start into a level, boot.c). */
extern void (*openrac_game_on_frame)(unsigned frame);

/* The player's bolts, when a game installs it (rac1/pal: boot.c): logged while a level plays for
 * the launcher's Discord presence. */
extern int (*openrac_game_bolts)(void);

/* What the player does beyond a level, when a game installs it (rac3: mp_presence.c, its
 * multiplayer): writes a line of at most `size` bytes to `out`, its end included, and returns 1;
 * "" when there is nothing beyond the level. 0 when it cannot tell now: the last line stands. Asked
 * once a frame and logged on a change for the launcher's Discord presence, so it holds no name,
 * room code or address. */
extern int (*openrac_game_presence)(char* out, int size);

/* The buttons a pressed Start also presses while Skip cutscenes is on (settings skip_cutscenes), when
 * a game installs it: what the game's own skip of the scene playing now takes, as the window's pad
 * bits (0x4000 Cross, 0x0F00 the four shoulders), or 0 while nothing skippable plays (rac1: boot.c,
 * the shoulders in a cutscene, Cross in the ship's landing and take-off). */
extern int (*openrac_game_skip_buttons)(void);

/* For crash reports (port/common/crash.h), sampled once a frame, when a game installs them (rac1:
 * boot.c): the game's mode word, where the hero is and where the camera is. Each returns 0 when it
 * has no answer now (no level loaded). */
extern int (*openrac_game_mode)(uint32_t* mode);
extern int (*openrac_game_hero_position)(float xyz[3]);
extern int (*openrac_game_camera_position)(float xyz[3]);

/* The on-screen pad's context (platform/touch_actions.h, game/common/frontend/touch_controls.h),
 * asked once a frame when a game installs it (rac1: port/game/rac1/host/touch.c). It writes the
 * context's name ("foot", "clank", "ship", "cutscene", "menu"; see game/common/touch/sets/) into
 * *context and the hints shown now ("swing_target") into hints. Returns the number of hints, or -1
 * when there is no context (the pad then shows the "default" set). It only reads game memory. */
#define OPENRAC_TOUCH_HINTS_MAX 4
extern int (*openrac_game_touch)(const char** context, const char* hints[OPENRAC_TOUCH_HINTS_MAX]);

/* For crash reports: the moby whose update was running when the program stopped. */
typedef struct openrac_game_moby {
    uint32_t address; /* in game memory */
    int32_t oclass;   /* its class */
    float position[3];
    int32_t uid; /* its id in the level's placements, or -1 */
} openrac_game_moby;

/* Asked while the report is written, not each frame: from a signal handler, so it only reads game
 * memory it has checked is there, and allocates nothing. 1 and `out` filled when a moby's update
 * was running (rac1: boot.c's func_00213C78, the moby update loop), 0 otherwise. */
extern int (*openrac_game_updating_moby)(openrac_game_moby* out);

/* For OPENRAC_TRACE (frontend.cpp), when a game installs it (rac1: boot.c): the hero's position,
 * rotation (game axes; z the yaw) and state id. 0 when there is none now (no level loaded). */
extern int (*openrac_game_hero)(float position[3], float rotation[3], int32_t* state);

/* For the picture's late camera latch (settings responsive_controls, frontend/camera_latch.cpp),
 * when a game installs it (rac1: camera_latch.c): the turn its follow camera would make over the
 * next `ticks` ticks (a fraction too) with the right stick held from now on at `right_x` (the pad's
 * byte, 128 centred), in radians about `axis` (game axes, the way the game turns the camera's
 * offset from the hero). `reads` counts the camera's stick reads so far, so that a tick without
 * one shows. Returns 0, with no turn, while that camera does not steer the view, its stick turn
 * is locked or the stick is centred. It only reads the game's memory. */
extern int (*openrac_game_camera_turn)(
    uint8_t right_x, float ticks, float* radians, float axis[3], unsigned* reads
);

/* For the picture, when a game installs it (rac1, rac2: class_scroll.c): how far the texture of the
 * moby at `moby`'s class has scrolled since the level loaded it, in ST units (4096 = one texture
 * width), into `st`. Returns 0, `st` untouched, for a class that never scrolled. Only reads the
 * game's memory. */
extern int (*openrac_game_moby_uv_scroll)(uint32_t moby, int16_t st[2]);

/* Camera turn speed from right stick sensitivity above 100% (the stick byte stops at a full
 * push). 1 = normal. Games multiply their stick camera turn by it (rac1, rac2: camera_latch.c). */
extern float openrac_game_camera_speed;

/* How much longer than the game's rate a tick lasts while the game's host C wants it (1 = the
 * rate): a part the console played slower than its rate because the pass took more than a
 * vertical blank (rac3's loading approach, while the level unpacks). Frames between ticks fill the
 * longer ticks. */
extern float openrac_game_tick_stretch;

/* A trap the game raised on purpose, or another reason the game cannot go on: writes a crash
 * report (<data>/crashes) and ends the program. */
#ifdef __cplusplus
[[noreturn]]
#else
_Noreturn
#endif
void openrac_game_crash(const char* reason);

/* A warning from the game's host C, as one line of the port's log (and so of the session's file a
 * player sends): something the port did instead of what the console would have (a crash the
 * console shares, skipped). */
void openrac_game_warn(const char* message);

/* A notable event of the game's host C, as one Info line of the port's log (and of the session's
 * file a player sends): what the game did online, a party joined. */
void openrac_game_note(const char* message);

/* Called while Start is held with skip_cutscenes on, when a game installs it: skips what the game
 * lets the port skip besides its own cutscenes (rac1/pal: the flight between planets, boot.c). */
extern void (*openrac_game_skip)(void);

/* A game whose flights between planets the window cannot tell from the front end's words: the flight
 * being drawn now (0 the first of its worlds, levels 98 down), or -1. NULL: the words decide. */
extern int (*openrac_game_flight)(void);

/* A game whose loading screens are not all the flight with its world (GameProfile::loading_world):
 * 0 while the screen playing draws no world of its own (a transition made of 2D alone), so its 2D is
 * drawn over the loading world's clear, not under it. NULL, or nonzero: the screen has its world. */
extern int (*openrac_game_loading_draws_world)(void);

/* The most class ranges openrac_front_end's ship_classes holds. */
#define OPENRAC_SHIP_CLASS_RANGES 6

/* What the window's own menus and drawing need of a game's front end, when a game installs it
 * (rac1: port/game/rac1/host/front_end.c, with each disc's addresses). NULL: the window adds
 * nothing to the game's menus. */
typedef struct openrac_front_end {
    /* The developer menu (debug_menu.cpp): the levels, by the game's own numbers, and a new game
     * started straight in one of them, as --level N with OPENRAC_DIRECT does. */
    int levels;
    const char* const* level_names;
    void (*start_level)(int level);
    /* The menus' sound for a widget (rac1: the confirm sound, 0x11, from the widget's moby). */
    void (*menu_sound)(int sound, gaddr moby);
    /* The front end's page menu, data in the boot program (rac1: debug_menu.cpp describes it). */
    gaddr page_menu;     /* +4 the page shown */
    gaddr options_list;  /* the Options list widget: +0x34 its items, 12 bytes each */
    gaddr options_items; /* the items the game gives it, ended by one without a label */
    gaddr video_item;    /* the item that opens the Video page, added where the game's lack it */
    gaddr language_page, language_title, language_list; /* what the Planets page is copied from */
    int16_t planets_text;                               /* "Planets" */
    const int16_t* planet_texts;                        /* each level's planet name, by level */
    gaddr video_page, video_list, video_rows; /* the Video options page, its list, its own rows */
    gaddr sound_hint;                         /* the Sound options page's hint widget */
    int32_t sound_list_seq, sound_hint_seq;   /* that page's frame animations */
    gaddr pad;        /* the first pad: +0x1C4 the buttons pressed this tick, +0x100 the sticks */
    gaddr video_mode; /* a byte: the game's own 50/60 Hz choice, kept at 60 Hz; 0 for none */
    /* The window (frontend.cpp): words of the boot program and the executable. */
    gaddr game_mode;  /* the game mode; 6 in the boot program is the flight between planets */
    gaddr light_bank; /* the directional light bank (relocated to the loaded program's copy) */
    gaddr level;      /* the level being played, or -1 */
    gaddr dialog;     /* the front end's dialog: +0 its kind, +0x1C its step (logged) */
    gaddr title_exit; /* the title loop's exit (logged) */
    gaddr ship_state; /* the ship's sequence word: 4 the flight through space (the flight world),
                         others drawn on the planet (0 take-off, 8 landing, 3 and 7 leaving it);
                         0 for a game without one */
    /* Writes the hero body first, then currently attached equipment mobys, up to capacity.
     * Returns the count written; zero or NULL means no readable shadow rig this frame. */
    unsigned (*hero_shadow_casters)(gaddr* addresses, unsigned capacity);
    /* A word: the game's language (rac1: 0 English, 2 French, 3 German, 4 Spanish, 5 Italian), for
     * the port's own texts in its menus (options_menu.cpp); 0 for none. */
    gaddr language;
    /* The mods' pages of the game's own menus (mod_ui.cpp, interface 1.7): the title's main menu
     * page, the Options page (whose frames a first-level page has), the memory card's prompt
     * widget (its drawing, for a question), and the 14 frame mobys' slots. */
    gaddr main_page, options_page, prompt, panel_slots;
    /* One of the menus' sounds on a widget's moby (rac1: 0 confirm, 1 cursor, 2 denied, 3 open,
     * 4 page change, the frame moby class's table). */
    void (*menu_cue)(int cue, gaddr moby);
    /* Frame moby `slot` cut to frame 0 of its seq `seq` (`last`: its last frame), then played at
     * `speed` frames a tick (1 on, -1 back), as the page menu's switch does. */
    void (*panel_animation)(int slot, int seq, int last, float speed);
    /* The fonts' glyph tables, normal, small and large (rac1: 4 bytes a character, its width the
     * signed byte 3, which the game's string width sums), for the width of a mod's page; 0 for
     * none. */
    gaddr fonts[3];
    /* Whether start_level works from inside a level too, not only over the title: the developer
     * menu then opens over a level as well (with F1, the pad's Select being the game's). */
    int start_level_anywhere;
    /* The game's occlusion mask this frame (0x80 bytes, rac1's UpdateOcclusion), whose fallbacks
     * outside the baked grid a level's code chooses (the fighter's octant masks); 0 for none. */
    gaddr occlusion;
    /* Photo mode's Ratchet: Hidden. Writes every moby that is part of the hero to be hidden with
     * him, up to capacity, and returns the count: his body and equipment, also a thrown item, and
     * the small mobys the shadow rig leaves out (Clank's antenna lamp). NULL: the window goes by
     * its own reading of the hero. */
    unsigned (*hero_mobys)(gaddr* addresses, unsigned capacity);
    /* Photo mode's Ship: Hidden: the classes of the ships, as inclusive ranges {first, last}; a
     * range whose last is 0 ends them. None: the game has no such row. */
    int16_t ship_classes[OPENRAC_SHIP_CLASS_RANGES][2];
    /* Optional flight over a map behind a menu, with progress from 0 to 1 in game units. */
    void (*backdrop_camera)(int level, float progress, float eye[3], float target[3]);
} openrac_front_end;

extern const openrac_front_end* openrac_game_front_end;

/* What the developer tools need of a game (docs/port/DEBUGGING.md, Going anywhere, game/common/
 * program/tools.cpp), when a game installs it (rac2: port/game/rac2/host/tools.c). NULL: the
 * tools' switches do nothing. Every call on the game's thread, at a vertical blank; a member a game
 * has not got is NULL. */
typedef struct openrac_game_tools {
    /* Gives the hero what `what` names: everything (the debug loadout), all, weapons, gadgets,
     * bolts:N, or an item's number.
     * Returns how many things changed, -1 when the word means nothing to this game. */
    int (*give)(const char* what);
    /* Puts the hero back at full health (each tick while OPENRAC_INVINCIBLE is on). */
    void (*heal)(void);
    /* Puts the hero at `xyz`, in game units. Returns 0 when no level runs. */
    int (*teleport)(const float xyz[3]);
    /* Ends the in-game scene playing, the way the game's own skip does. Returns 0 when none plays. */
    int (*end_scene)(void);
    /* The game's state as JSON members (no braces), at most `size` bytes with the end: what the
     * hero holds and where he is, for OPENRAC_STATE_DUMP. Returns the length written. */
    int (*state_json)(char* out, int size);
    /* Loads an authored streamed scene chunk in the current level. 0 if unavailable. */
    int (*load_scene_chunk)(int chunk);
} openrac_game_tools;

extern const openrac_game_tools* openrac_game_tools_host;

/* The mods' pages (openrac_api.ui_page, ui_main_item, ui_pause_item) for a game whose host C draws
 * them itself, in a page of its own menus, when a game installs it (rac2: port/game/rac2/host/
 * mod_pages.c). The port keeps what a page shows, its cursor, its questions and its events
 * (game/common/mod_ui.cpp) and has the pad while one is on the screen; the game puts the items in
 * its menus, says which of them is on the screen, draws openrac_mod_pages_view() and plays the
 * sounds. Every call on the game's thread. A game without it (and without the front end's widgets,
 * openrac_front_end) shows no page of a mod's. */
typedef struct openrac_mod_pages_host {
    /* The item whose page is on the screen now, its switch over: a main-menu item's index (0 to
     * openrac_mod_pages_items(0) - 1), OPENRAC_MOD_PAGES_PAUSE plus a pause item's index,
     * OPENRAC_MOD_PAGES_SPECIALS for the Specials row's, or -1. */
    int (*shown)(void);
    /* Whether the title's main menu itself is on the screen, settled. */
    int (*main_menu)(void);
    /* From the main menu: main-menu item `index`'s page opened (a mod's ui_open). */
    void (*open_main)(int index);
    /* Back to the game's page the item's page was opened from. */
    void (*go_back)(void);
    /* One of the menus' sounds (OPENRAC_UI_SOUND_*). */
    void (*sound)(int cue);
} openrac_mod_pages_host;

#define OPENRAC_MOD_PAGES_PAUSE 0x100
#define OPENRAC_MOD_PAGES_SPECIALS 0x200

extern const openrac_mod_pages_host* openrac_game_mod_pages;

/* The mods' items: of the title's main menu (`pause` 0), of the pause menu's Options page (1) or of
 * its Specials page (3: one row for all of them, named by the item's label, or with several by
 * the list of them it opens). Their count, and item `index`'s label in the game's letters (at most
 * `size` bytes with the end), and for a main-menu item the game's item it goes after (0 New Game,
 * 1 Load Game, 2 Options). `pause` 2 (4 for Specials) gives the item's page title instead of its
 * label (the label when the page has none). */
int openrac_mod_pages_items(int pause);
int openrac_mod_pages_label(int pause, int index, char* out, int size);
int openrac_mod_pages_after(int index);

/* Whether a mod draws `moby` as platinum (openrac_api.moby_material, interface 1.23): 1 when the
 * material on it this level load is OPENRAC_MOBY_MATERIAL_PLATINUM, else 0. For the game's own
 * effects of that moby, which the renderer cannot tie to it: Going Commando's bolt coin trail
 * (rac2/host/platinum_trail.c). From the game's thread (mod_play.cpp). */
int openrac_moby_platinum(gaddr moby);

/* Whether a mod draws `moby` as obsidian (OPENRAC_MOBY_MATERIAL_OBSIDIAN, interface 1.24): 1 when
 * the material on it this level load is obsidian, with its glow colour (0xRRGGBB, 0xFFFFFF the
 * default) in `*rgb` when `rgb` is not null; else 0. For the same effects as openrac_moby_platinum.
 * From the game's thread (mod_play.cpp). */
int openrac_moby_obsidian(gaddr moby, uint32_t* rgb);

#define OPENRAC_MOD_PAGES_TEXT 64
#define OPENRAC_MOD_PAGES_ROWS 256 /* OPENRAC_UI_LIST_ITEMS_MAX */
#define OPENRAC_MOD_PAGES_FOOTER 3

/* What the page on the screen shows, in the game's letters: its title, its rows (a label, a
 * choice's value, the row's flags) with the cursor's, its footer; while a question is open, the
 * question in `question` and its answers are Cross and Triangle. */
typedef struct openrac_mod_pages_row {
    char label[OPENRAC_MOD_PAGES_TEXT];
    char value[OPENRAC_MOD_PAGES_TEXT];
    uint32_t flags; /* OPENRAC_MOD_PAGES_ROW_* */
} openrac_mod_pages_row;

#define OPENRAC_MOD_PAGES_ROW_TEXT 0x1u     /* a line of text: the cursor does not stop there */
#define OPENRAC_MOD_PAGES_ROW_DISABLED 0x2u /* drawn dim */
#define OPENRAC_MOD_PAGES_ROW_CHOICE 0x4u   /* Left and Right step its value */

typedef struct openrac_mod_pages_view {
    char title[OPENRAC_MOD_PAGES_TEXT];
    int rows;
    int cursor;
    openrac_mod_pages_row row[OPENRAC_MOD_PAGES_ROWS];
    int list; /* 1 for a page made with OPENRAC_UI_LIST: a label on the left, a value on the right */
    int footer_lines;
    char footer[OPENRAC_MOD_PAGES_FOOTER][OPENRAC_MOD_PAGES_TEXT];
    int asking;
    char question[4 * OPENRAC_MOD_PAGES_TEXT];
} openrac_mod_pages_view;

/* Fills `out` with the page on the screen; 0 when none of a mod's is. */
int openrac_mod_pages_view_of(openrac_mod_pages_view* out);

/* What the mods' play calls need of a game (sdk/include/openrac/openrac_mod.h, interface 1.8:
 * multiplayer), when a game installs it (rac1: port/game/rac1/host/play.c, with each disc's
 * addresses). NULL: the calls answer that the game has none. Everything on the game's thread. */

/* What the game is doing: openrac_mod.h's OPENRAC_PLAY_* values (mods.cpp checks they agree). */
#define OPENRAC_GAME_PHASE_NONE 0
#define OPENRAC_GAME_PHASE_FRONT_END 1
#define OPENRAC_GAME_PHASE_LOADING 2
#define OPENRAC_GAME_PHASE_PLAYING 3
#define OPENRAC_GAME_PHASE_SCENE 4
#define OPENRAC_GAME_PHASE_MENU 5

/* A shared progress section: openrac_mod.h's OPENRAC_SHARED_* values (mod_play.cpp checks they agree). */
#define OPENRAC_GAME_SHARED_GOLD_WEAPONS 1
#define OPENRAC_GAME_SHARED_SKILL_POINTS 2
#define OPENRAC_GAME_SHARED_LEVEL_FLAGS 3
#define OPENRAC_GAME_SHARED_SPECIAL_ITEMS 4

/* A pose of the hero or of a figure: openrac_pose's fields after its size, the same meanings. */
typedef struct openrac_game_pose {
    int32_t level;
    float position[3];
    float rotation[3];
    float scale;
    float velocity[3];
    int32_t state;
    int32_t health;
    int32_t item;
    uint32_t seq;
    uint32_t frame;
    uint32_t next_frame;
    float anim_time;
    float anim_speed;
    uint32_t flags;
} openrac_game_pose;

/* A moby of the level as the world calls see it: openrac_moby's fields after its size. */
typedef struct openrac_game_moby_state {
    int32_t slot;
    int32_t key;
    int32_t oclass;
    uint32_t flags;
    uint32_t state;
    float position[3];
    float rotation[3];
    float scale;
    uint32_t seq;
    uint32_t frame;
    uint32_t next_frame;
    float anim_time;
    float anim_speed;
} openrac_game_moby_state;

/* A shot of the hero's weapon (interface 1.29): openrac_weapon_shot's fields after its size. */
typedef struct openrac_game_weapon_shot {
    int32_t item;
    int32_t slot;
    int32_t oclass;
    int32_t owner;
    int32_t target;
    uint32_t serial;
    uint32_t flags;
    float position[3];
    float direction[3];
    float speed;
} openrac_game_weapon_shot;

/* A shot that ended (interface 1.29): openrac_shot_end's fields after its size. */
typedef struct openrac_game_shot_end {
    int32_t item;
    int32_t slot;
    int32_t oclass;
    int32_t owner;
    int32_t target;
    uint32_t serial;
    uint32_t flags;
    int32_t reason;
    float position[3];
} openrac_game_shot_end;

/* A shot the game runs, made for a mod (interface 1.29): openrac_spawn_live's fields after its
 * size. */
typedef struct openrac_game_spawn_live {
    int32_t oclass;
    int32_t item;
    int32_t owner;
    int32_t target;
    uint32_t flags;
    float position[3];
    float velocity[3];
} openrac_game_spawn_live;

/* How a moby of the level was deleted (interface 1.9): openrac_moby_deletion's fields after its
 * size. */
typedef struct openrac_game_moby_deletion {
    int32_t by;
    int32_t by_class;
    int32_t by_mod;
    int32_t oclass;
    uint32_t loads;
} openrac_game_moby_deletion;

/* How the game ran the level's mobys in the last tick, and a moby in it (interface 1.9):
 * openrac_moby_run's fields after its size. */
typedef struct openrac_game_moby_run {
    uint32_t runs;
    float camera[3];
    uint32_t menu_ticks;
    int32_t menu;
    float level_camera[3];
    int32_t level_mode;
    int32_t context;
    int32_t update_dist;
    int32_t draw_dist;
    int32_t drawn;
    int32_t ran;
    float distance;
} openrac_game_moby_run;

/* What a body wears and holds, and a shot (interface 1.9): openrac_held's and openrac_shot's
 * fields after their size. */
#define OPENRAC_GAME_HELD_MAX 8

typedef struct openrac_game_held_piece {
    int32_t slot;
    int32_t part;
    int32_t item;
    int32_t oclass;
    int32_t joint;
    uint32_t flags;
    float position[3];
    float rotation[3];
    uint32_t seq;
    uint32_t frame;
    uint32_t next_frame;
    float anim_time;
    float anim_speed;
} openrac_game_held_piece;

typedef struct openrac_game_held {
    int32_t count;
    openrac_game_held_piece pieces[OPENRAC_GAME_HELD_MAX];
} openrac_game_held;

typedef struct openrac_game_shot {
    int32_t item;
    float position[3];
    float velocity[3];
    float aim[4];
} openrac_game_shot;

/* A shot with more to say (openrac_shot2, after its size). A weapon that is no single shot is a
 * track: the flags say where in it this one is, aux[0] which of the player's tracks it is. */
#define OPENRAC_GAME_SHOT_START 0x1u
#define OPENRAC_GAME_SHOT_MOVE 0x2u
#define OPENRAC_GAME_SHOT_STOP 0x4u
#define OPENRAC_GAME_SHOT_BURST 0x8u

typedef struct openrac_game_shot2 {
    int32_t item;
    float position[3];
    float velocity[3];
    float aim[4];
    uint32_t flags;
    int32_t target_key;
    float velocity2[3];
    float aux[4];
} openrac_game_shot2;

typedef struct openrac_infobot_presentation {
    float position[3];
    float openness;
    float scale;
    int special_item;
    float time, yaw;
} openrac_infobot_presentation;

/* The options of one of the game's own particle effects (openrac_api.particle_spawn_ex, 1.33): the
 * fields of openrac_particle_spawn, already checked by the port. */
typedef struct openrac_game_particle_spawn {
    uint32_t kind;
    float position[3];
    float velocity[3];
    float size;
    uint32_t life_ticks;
    uint32_t color;
    uint32_t color_end;
    /* Bit 0: the effect's secondary spawns. */
    uint32_t flags;
    /* -1 for the game's own texture and blend; else one byte. */
    int32_t texture;
    int32_t blend;
    /* The smoke's spin rate. */
    float rot;
} openrac_game_particle_spawn;

typedef struct openrac_game_play {
    /* The levels, by the game's own numbers, and their names. */
    int levels;
    const char* const* level_names;
    /* The phase now (OPENRAC_GAME_PHASE_*), the level played or loading (-1 none), and the level
     * programs loaded since the start (a new count: the last level's mobys are gone). */
    int (*phase)(int32_t* level);
    uint32_t (*loads)(void);
    /* The hero's pose as he is drawn: 1 and `out` filled, 0 with no hero now. */
    int (*hero_pose)(openrac_game_pose* out);
    /* A figure: a moby that looks like the hero and runs none of his logic, made in the level
     * loaded (0: no room); whether `moby` is still the one made (the level's program not loaded
     * again since, the moby not reused); put in a pose; taken out. */
    gaddr (*figure_spawn)(void);
    int (*figure_alive)(gaddr moby);
    void (*figure_pose)(gaddr moby, const openrac_game_pose* pose);
    void (*figure_remove)(gaddr moby);
    /* From the front end: a new game in `level` (`save` null), or the `size` bytes of a save
     * restored and continued in its level (or in `level` when 0 or more). 1 started, 0 refused (a
     * save the game does not take). */
    int (*start)(int level, const uint8_t* save, uint32_t size);
    /* In a level: leaves it for `level`. 1 on the way, 0 refused. */
    int (*travel)(int level);
    /* The progress now as a save (the memory card file's bytes) into `out` when it has `size`
     * bytes; returns the save's size, 0 for none. */
    uint32_t (*save_capture)(uint8_t* out, uint32_t size);
    /* The memory card's saves: the folder in the card's (openrac_game_card_dir) and the file name
     * of save `slot` in it (printf's %d), how many slots there are, and what a save's bytes hold:
     * 1 and the fields for one the game would load, 0 otherwise. */
    const char* save_folder;
    const char* save_file;
    int save_slots;
    int (*save_info)(
        const uint8_t* save,
        uint32_t size,
        int32_t* level,
        int32_t* bolts,
        int32_t* gold_bolts,
        int32_t* seconds
    );

    /* The world (interface 1.9): the level's mobys by slot (their index in its array). */
    /* The live ones into `out` (at most `max`), how many there are; the slot of a placed moby by
     * its key (its record in the level's file: the same on every machine), -1 for none. */
    int (*mobys)(openrac_game_moby_state* out, int max);
    int32_t (*moby_slot)(int32_t key);
    /* A live moby's address by its slot, 0 for none; one put in a pose, deleted, made (of a class
     * the level has: its slot, -1 for none). */
    gaddr (*moby_at)(int32_t slot);
    int32_t (*slot_of)(gaddr moby);
    void (*moby_pose)(gaddr moby, const openrac_game_pose* pose);
    void (*moby_kill)(gaddr moby);
    int32_t (*moby_spawn)(int32_t oclass);
    /* The hero's moby's slot, -1 for none. */
    int32_t (*hero_slot)(void);
    /* While a moby's update runs (a gate's call before it): the hero is at `position` for it, his
     * moby the one at `moby` (0: his own); undone after the update. */
    void (*stand_in)(const float position[3], gaddr moby);
    /* A hit posted to `victim` (the game's message: MobyGetHitMessage reads it), from `attacker`
     * (0: none), of the weapon or attack `mask`, `damage`, at `position` moving at `velocity`. */
    void (*post_hit)(
        gaddr victim,
        gaddr attacker,
        uint32_t mask,
        float damage,
        const float position[3],
        const float velocity[3]
    );
    /* Up to 8 points besides the camera that keep the mobys near them running (each moby's update
     * distance), until set again. */
    void (*eyes)(const float* xyz, int count);
    /* The player's bolts after adding `add`. */
    int32_t (*bolts)(int32_t add);
    /* The level's mobys kept running under the game's menus (1) or not (0). */
    void (*keep_running)(int on);
    /* What the hero wears and holds (1 and `out` filled, 0 with no hero); a figure made to wear and
     * hold `held` (each tick it is posed: what is left out comes off); the shots the hero fired
     * since the last call (at most `max` into `out`, how many); a figure firing `shot`, hitting
     * nothing (1, or 0 for a weapon it cannot fire). NULL for a game without them. */
    int (*hero_held)(openrac_game_held* out);
    void (*figure_held)(gaddr figure, const openrac_game_held* held);
    int (*hero_shots)(openrac_game_shot* out, int max);
    int (*figure_shot)(gaddr figure, const openrac_game_shot* shot);
    /* The level's scenes (interface 1.9: openrac_api.scene_playing, play_scene): the one playing
     * (its number in the level, -1 for none) and its frames played into `frame`; a scene to start
     * as the level's own trigger does, once the player is in control (-1 drops one waiting): 1
     * asked, 0 refused (no level). NULL for a game without them. */
    int32_t (*scene_playing)(int32_t* frame);
    int (*scene_start)(int32_t scene);
    /* A moby hidden from drawing (1, as the game hides one) or shown (0) (interface 1.9:
     * openrac_api.moby_hide); the last deletion the game made of the moby in `slot` this level
     * load into `out` (1, or 0 for none seen: openrac_api.moby_deletion). NULL for a game without
     * them. */
    void (*moby_hide)(gaddr moby, int hidden);
    int (*moby_deletion)(int32_t slot, openrac_game_moby_deletion* out);
    /* Where the game's camera is into `out` (1, or 0 outside a level: openrac_api.camera_position).
     * NULL for a game without it. */
    int (*camera_position)(float out[3]);
    /* How the last tick ran the level's mobys and the moby in `slot` (-1 none) into `out` (1, or 0
     * outside a level: openrac_api.moby_run). NULL for a game without it. */
    int (*moby_run)(int32_t slot, openrac_game_moby_run* out);
    /* hero_shots and figure_shot with more to say (openrac_api.hero_shots2, figure_shot2). NULL for
     * a game without them. */
    int (*hero_shots2)(openrac_game_shot2* out, int max);
    int (*figure_shot2)(gaddr figure, const openrac_game_shot2* shot);
    /* The world this game's discs belong to (openrac_api.world_family): two with the same text
     * can share a game. NULL for a game that does not say. */
    const char* world_family;
    /* The sim digest of `level` as loaded (openrac_api.sim_digest): two games with the same one
     * can share that level; 0 for a level not loaded or not known. NULL for a game without it. */
    uint32_t (*sim_digest)(int level);
    /* A party's game saves as a game loaded from the card does, whatever the title did (`on` 1,
     * asked each frame while it lasts), and the card's state is put back after (`on` 0: 1 when
     * done, 0 while a write still runs: ask again). NULL for a game without it. */
    int (*card_session)(int on);
    /* Whether a save's bytes can be handed to the game, whole, for saves from elsewhere: save_info
     * reads only the head (for rac1 the SDK's openrac/games/rac1_save.h). NULL for a game without
     * it. */
    int (*save_check)(const uint8_t* save, uint32_t size);
    /* The card filter, for the mods' calls: openrac_game_card_filter and its fellows (lib/mc.c).
     * NULL for a game without it. */
    int (*card_filter)(int mode, const char* folder);
    void (*card_slot)(int slot);
    int (*card_write)(int slot, const uint8_t* bytes, uint32_t size);
    uint32_t (*card_saves)(void);
    /* Whether the world is drawn under the pause menu while it keeps running (1, the start) or the
     * picture stands (0): openrac_api.play_live_picture. NULL for a game without it. */
    void (*live_picture)(int on);
    /* The hero put at `position` facing `yaw` with OPENRAC_PLACE_* `flags` once the player is in
     * control (openrac_api.hero_place): 1 asked, 0 refused (no level, no hero). NULL for a game
     * without it. */
    int (*hero_place)(const float position[3], float yaw, uint32_t flags);
    /* The shared progress (openrac_api.shared_read, shared_give, mission_state_read and write;
     * rac1/host/shared.c): a section's size or -1, 1 merged or 0, 1 read or 0, 1 merged or 0. NULL
     * for a game without it. */
    int (*shared_read)(int tag, void* out, uint32_t size);
    int (*shared_give)(int tag, const void* data, uint32_t size);
    int (*mission_state_read)(int level, uint8_t* out);
    int (*mission_state_write)(int level, const uint8_t* in);
    /* A dead hero kept down, brought back or sent to his checkpoint (openrac_api.hero_revive and
     * its OPENRAC_REVIVE_* flags): 1 asked, 0 refused. NULL for a game without it. */
    int (*hero_revive)(const float position[3], uint32_t flags);
    /* The mission a moby of the level goes with, -1 for none. NULL for a game without it. */
    int32_t (*moby_mission)(int32_t slot);
    /* The game's camera scripts (openrac_api.on_camera_script and its fellows; rac1/host/
     * camera_script.c): the next start or end not yet told (1, or 0 for none), the view of the one
     * running (1, or 0 for none), one shown here (id >= 0; OPENRAC_GAME_CAMERA_END_EASED or _CUT
     * ends it; 1 asked, 0 refused) and its view (1 while it is asked or up). NULL for a game without
     * them. */
    int (*camera_script_next)(int32_t* id, int32_t* started);
    int (*camera_script_view)(float eye[3], float rotation[3], float where[3], int32_t* stand_in);
    int (*camera_script_play)(int32_t id);
    int (*camera_script_show)(const float eye[3], const float rotation[3]);
    /* stand_in, and the update also sees the player's hero `state`, his `health` and
     * OPENRAC_STAND_IN_* `flags` (openrac_api.hero_stand_in_as). NULL for a game without it. */
    void (*stand_in_as)(
        const float position[3], gaddr moby, int32_t state, int32_t health, uint32_t flags
    );
    /* In the gate's call after an update under a stand-in, what it did to the hero: 1, or 0 with no
     * stand-in on. NULL for a game without it. */
    int (*stand_in_read)(
        float position[3], float* yaw, int32_t* state, int32_t* health, uint32_t* flags
    );
    /* The hero held as a grab holds him, on his way to the place asked, and let go (openrac_api
     * hero_grab, hero_hold_at, hero_release): 1 asked, 0 refused. NULL for a game without it. */
    int (*hero_grab)(int animation, uint32_t flags);
    int (*hero_hold_at)(const float position[3], float yaw);
    int (*hero_let_go)(void);
    /* Into `blocked`, whether the level's walls and ground stand on the line (1, or 0 outside a
     * level: openrac_api.level_line). NULL for a game without it. */
    int (*level_line)(const float from[3], const float to[3], int* blocked);
    /* The memory card slot the game in progress saves into (the one it was loaded from or last
     * saved to), -1 for none (openrac_api.save_slot_current). NULL for a game without it. */
    int (*save_slot_current)(void);
    /* The hero moved by a mod (interface 1.12): the hook point of his whole update, whose holder
     * may set his pose (its name or id, as a mod asks for it: Ratchet & Clank's Hero_Update), and
     * the pose put on him with what his update does after his movement to show him: 1, or 0 with
     * no hero now (openrac_api.hero_set_pose). NULL for a game without it. */
    const char* hero_update_hook;
    int (*hero_set_pose)(const openrac_game_pose* pose);
    /* The collision triangles in the box [lo, hi] (openrac_api.collision_triangles, the same
     * layout: corners, normal, type, moby slot), up to `max` into `out`: how many there are, 0
     * outside a level. Reads the game's memory only. NULL for a game without it. */
    int (*collision_triangles)(const float lo[3], const float hi[3], void* out, int max);
    /* The hero's moby (its address), 0 outside a level (openrac_api.hero_set_joints). NULL for a
     * game without it. */
    uint32_t (*hero_moby)(void);
    /* A mod's camera (openrac_api.camera_set): its eye and rows (forward, left, up, three floats
     * each), or NULL to let it go: 1, or 0 outside a level. And the camera the game made itself
     * for its last view (openrac_api.camera_view): 1, or 0 without one. NULL for a game without
     * them. */
    int (*camera_set)(const float eye[3], const float rows[9]);
    int (*camera_view)(float eye[3], float rows[9]);
    /* The game's own camera shake on the level camera (openrac_api.camera_shake): channel 0 or 1,
     * amplitude, and the countdown in the game's ticks (converted by the game's scale_ticks):
     * 1, or 0 outside a level or for a channel it lacks. NULL for a game without it. */
    int (*camera_shake)(int channel, float amplitude, int frames);
    /* One of the hero's own sounds (openrac_api.hero_sound_play): entry `sound` of his class's
     * sound table on him, looped or once: its voice, or -1. And one of his voices stopped, if it
     * still plays on him (hero_sound_stop). NULL for a game without them. */
    int (*hero_sound_play)(int sound, int loop);
    void (*hero_sound_stop)(int voice);
    /* Hit points taken from the hero as a hit does (openrac_api.hero_hurt): his health after, or
     * -1 with no hero. NULL for a game without it. */
    int (*hero_hurt)(int damage);
    /* Clears the flags of a level's mission state that `flags` names: 1 done, 0 not. NULL for a game
     * without it. */
    int (*mission_state_clear)(int level, const uint8_t* flags);
    /* Whether the destination is playing its landing scene. NULL when unsupported. */
    int (*landing)(int level);
    /* One of the game's own particle effects with its options (openrac_api.particle_spawn_ex):
     * 1 made, 0 the pool full, -1 for a kind this game lacks or no level being played. NULL for a
     * game without it. */
    int (*particle_spawn_ex)(const openrac_game_particle_spawn* spawn);
    /* A particle texture for the game's particle renderer (openrac_api.particle_texture_register): `indices`
     * 1024 bytes and `clut` 1024 bytes, the game's own formats. Returns the id (128 to 255), 0 when all
     * ids are taken, -1 for no level being played. NULL for a game without it. */
    int (*particle_texture_register)(const uint8_t* indices, const uint8_t* clut);
    /* The game's own segment query for a mod (openrac_api.collision_line): the nearest of the
     * level's faces (with `level`) and the mobys' (with `mobys`, all but `ignore`) between two
     * points, the game seeing nothing of it: 1 for a hit (its point, its face's normal, the face's
     * surface type or -1 for a creature's joint shape, the moby or 0), 0 for none or outside a
     * level. NULL for a game without it. */
    int (*collision_line)(
        const float from[3],
        const float to[3],
        int level,
        int mobys,
        uint32_t ignore,
        float point[3],
        float normal[3],
        int32_t* surface,
        uint32_t* moby
    );
    /* The skeleton joint of the hero's attach point `point` on the moby at `moby` (one of the
     * hero's class), as openrac_held_piece.joint names them (openrac_api.prop_attach,
     * OPENRAC_ATTACH_HELD); -1 for one the game does not have. NULL for a game without it. */
    int (*attach_point_joint)(uint32_t moby, int point);
    int (*pickup_animation)(int kind, int item);
    /* A portable pickup presentation keeps the level background visible. */
    int (*pickup_background)(void);
    int (*infobot_presentation)(openrac_infobot_presentation* out);
    /* Copies of a level's placed enemies (openrac_api moby_copy_check, moby_copy): why the moby at
     * `moby` may not be copied (OPENRAC_COPY_*, 0 when it may; negative outside a level or once the
     * level's own data is gone), and its copy `index` made at a clear spot beside it: the copy's
     * slot, -1 for none. NULL for a game without them. */
    int (*moby_copy_check)(uint32_t moby);
    int32_t (*moby_copy)(uint32_t moby, int index);
    /* The pool of spawned mobys (openrac_api moby_pool_raise, moby_pool_status): asks for `extra`
     * more spare slots in the levels loaded from now on, returning the slots granted; and fills
     * out[0..4] (the spare slots in all, alive, free, added to this load, asked for): 1 for a level,
     * 0 for none, negative for an unreadable one. NULL for a game without them. */
    int (*moby_pool_raise)(int extra);
    int (*moby_pool_status)(int32_t out[5]);
    /* The hero's weapons and their shots (openrac_api weapon_refire, moby_spawn_live, moby_status,
     * weapon_record; interface 1.29): fires the shot `serial` again turned by `yaw` and `pitch`
     * (only while openrac_game_weapon_fired tells it), returning the copy's slot or -1; makes a shot
     * the game runs, returning its slot or -1; puts the moby in `slot` under a status
     * (OPENRAC_MOBY_STATUS_*) for `ticks`, 1 done or 0; and the game address of weapon `item`'s
     * record, 0 for none. NULL for a game without them. */
    int32_t (*weapon_refire)(uint32_t serial, float yaw, float pitch);
    int32_t (*moby_spawn_live)(const openrac_game_spawn_live* spawn);
    int (*moby_status)(int32_t slot, uint32_t status, int32_t ticks);
    gaddr (*weapon_record)(int32_t item);
    /* Weapon `item`'s target picks taking every enemy in range, drawn last frame or not (1), or
     * the game's drawn ones (0) (openrac_api weapon_ignore_culling; interface 1.30): 1 for a weapon
     * the game has this for, 0 otherwise. NULL for a game without it. */
    int (*weapon_ignore_culling)(int32_t item, int enabled);
    /* The class of the moby at `moby`, read from the moby's own field whether or not the level's list
     * holds it (so the vendor's preview mobys too): -1 for an address past the game's RAM, 0, or
     * outside a level. Reads the game's memory only. NULL for a game without it (interface 1.33:
     * openrac_api.moby_model_at then answers OPENRAC_HOOK_UNKNOWN). */
    int32_t (*moby_class_at)(gaddr moby);
    /* Whether the view is built from a camera the game did not make (a mod's camera_set, or the
     * developer camera): the baked zone visibility is made for the game's own camera and does not
     * apply to it. 1 or 0. NULL for a game without it (never overridden). */
    int (*camera_overridden)(void);
    /* hero_sound_play and hero_sound_stop on any moby of the level (openrac_api.moby_sound_play,
     * moby_sound_stop), and the volume group the game's music streams play in (openrac_api
     * music_volume), -1 for none. NULL for a game without them. */
    int (*moby_sound_play)(gaddr moby, int sound, int loop);
    void (*moby_sound_stop)(gaddr moby, int voice);
    int (*music_group)(void);
    /* A placed moby's spawn id (the record's uid), -1 for none (openrac_api.moby_uid). NULL for a
     * game without it. */
    int32_t (*moby_uid)(int32_t slot);
    /* Whether the world of this tick is one the game draws only to read its frame back (rac1: the
     * vendor's screen as it comes up), which the console never shows: the window draws it for the
     * read and keeps the picture before it on the screen. 1 or 0, asked on a tick that drew a
     * world. NULL for a game without one. */
    int (*world_read_back)(void);
    /* 1 when the game never uses the memory the mods' blocks go in (guest.h, GUEST_MOD_BLOCKS), so
     * openrac_api.guest_block gives them out; 0 for a game not checked for it, which has none. */
    int mod_blocks;
} openrac_game_play;

#define OPENRAC_GAME_CAMERA_END_EASED (-1)
#define OPENRAC_GAME_CAMERA_END_CUT (-2)

extern const openrac_game_play* openrac_game_play_host;

/* Set by the mods' loader (interface 1.9), called by the game: before (phase 0) and after (phase
 * 1) a moby's update in the moby loop, by its slot; 1 before skips the update. And a hit posted to a
 * moby (victim and attacker by slot, -1 for none): 1 takes it back, as if never posted. NULL: no
 * mod asked. */
extern int (*openrac_game_moby_update)(int32_t slot, int phase);
/* The metal detector is about to give a buried moby's bolts (rac1/host/metal_detect.c): 0 holds it
 * back. NULL while no mod asked. */
extern int (*openrac_game_metal_detect)(int32_t slot, int32_t key);
/* Set by the mods' loader (interface 1.29), called by the game once a tick before the mods' tick
 * callbacks: a shot of the hero's weapon fired, and one that ended. NULL: no mod asked. */
extern void (*openrac_game_weapon_fired)(const openrac_game_weapon_shot* shot);
extern void (*openrac_game_shot_ended)(const openrac_game_shot_end* end);
/* Set by the mods' loader (interface 1.29), called by the game: draws the moby at `moby` with the
 * look a mod gave weapon `item` (openrac_api.weapon_look), returning 1, or 0 for none; and ties the
 * particle record at `record` to that look (render-only), or unties it (item -1). NULL: no mod asked
 * for a look. */
extern int (*openrac_game_moby_look)(gaddr moby, int32_t item);
extern void (*openrac_game_particle_look)(gaddr record, int32_t item);
extern int (*openrac_game_moby_hit)(
    int32_t victim,
    int32_t attacker,
    uint32_t mask,
    float damage,
    const float position[3],
    const float velocity[3]
);

/* Host rendering and menus use the game's descriptor, not a particular disc's level count.
 * These are program/template IDs; a named map still runs one of those programs. */
static inline int openrac_front_end_has_level(const openrac_front_end* front_end, int level) {
    return front_end != NULL && level >= 0 && level < front_end->levels;
}

/* Whether the running game's descriptor contains this template program. */
static inline int openrac_game_has_level(int level) {
    return openrac_front_end_has_level(openrac_game_front_end, level);
}

/* The active map's name, or the descriptor's label; no duplicate host name table. */
static inline const char* openrac_game_level_name(int level) {
    /* A level the game does not have is the boot program's. */
    if (!openrac_game_has_level(level)) {
        return "boot";
    }

    /* A named map running this level's program goes by the map's name. */
    if (openrac_game_map != NULL && level == openrac_game_map->level) {
        return openrac_game_map->name;
    }

    /* A descriptor without level names gives every level the same label. */
    return openrac_game_front_end->level_names != NULL ? openrac_game_front_end->level_names[level]
                                                       : "unnamed level";
}

/* The game sends a DMA chain (sceDmaSend): channel is the game address of
 * the channel's registers (0x10009000 is VIF1, the display list; 0x1000A000
 * is the GIF), tag the address of the chain's first tag. The renderer reads
 * it as data, the way OpenGOAL reads Jak's DMA chains. */
void openrac_game_dma_send(gaddr channel, gaddr tag);

/* The display and drawing environment, decoded from the GS register values
 * the game puts (sceGsPutDispEnv, sceGsPutDrawEnv). */
typedef struct openrac_game_display {
    int width, height; /* the frame buffer shown, in pixels */
    int frame_base;    /* its address in the GS's memory, in 2048-word pages */
    int frame_width;   /* in 64-pixel units */
    int psm;           /* its pixel format */
    int x, y;          /* where the console put it on the screen */
} openrac_game_display;

void openrac_game_set_display(const openrac_game_display* display);
void openrac_game_set_video_mode(int interlace, int mode, int field_mode);

/* An image the game uploads to the GS's memory (sceGsExecLoadImage): its
 * destination and the game address of its pixels. The renderer turns it
 * into a texture (port/renderer, TexturePool); nothing models GS memory. */
typedef struct openrac_game_image {
    int base, width_units,
        psm; /* destination: base (64-word blocks), width (64-pixel units), format */
    int x, y, width, height;
    gaddr pixels;
} openrac_game_image;

void openrac_game_load_image(const openrac_game_image* image);

/* For the renderer tests (OPENRAC_LIST_STREAM, docs/port/RENDER_ORACLE.md): whether calls are
 * recorded now. The calls below do nothing otherwise. */
int openrac_game_list_armed(void);
/* Window frames since the player got control (as OPENRAC_PRESS's c entries count), -1 before. */
long openrac_game_since_control(void);

/* A game routine the port draws natively, as a call the PS2 model can run from the retail
 * program. */
typedef struct openrac_game_list_routine {
    unsigned entry, a0, a1, a2; /* The routine and its arguments. */
    unsigned gp;                /* The program's gp. */
    unsigned list_pointer;      /* The word holding the list's write pointer, in the model. */
    unsigned place;             /* The same word here: its value is where the output goes. */
} openrac_game_list_routine;

/* How the model writes the texture uploads a routine queues (rac1's PartProc): the routine that
 * writes the queue to the list, the queue's count and the VRAM cursor (both in the model), and
 * how far past the cursor the model puts the textures, clear of the port's later uploads. */
typedef struct openrac_game_list_uploads {
    unsigned routine, queue, cursor, lead;
} openrac_game_list_uploads;

/* Records a call. ranges holds count triples (address in the model, address read here, bytes)
 * of game memory the routine reads: a level's copy of the routine reads its own copy of the
 * globals, which the model puts at the executable's addresses. count 0: the routine reads more
 * than can be named, and the model gets the whole game memory on the ticks it pictures. */
void openrac_game_list_call(
    const openrac_game_list_routine* call, const unsigned* ranges, int count
);
/* Records a call that reads the whole game memory and queues texture uploads. */
void openrac_game_list_call_uploads(
    const openrac_game_list_routine* call, const openrac_game_list_uploads* uploads
);

/* The game reading a rectangle of the GS's memory back (sceGsExecStoreImage):
 * the source, and the game address the pixels go to. The renderer answers
 * reads of the frame buffer with the frame it drew. */
void openrac_game_store_image(const openrac_game_image* image);

/* The game's own renderers were asked to draw these layers this frame (bits: 1 sky, 2 terrain,
 * 4 ties, 8 shrubs, 16 mobys; renderer::Bucket's order). Its renderer entry points call this in
 * the port, where they hand over to the port's renderers: the window draws a layer only in a
 * frame the game drew it (no world behind a loading card or a menu over black). A game that never
 * calls it gets its world drawn whenever it has a camera. */
#define OPENRAC_DRAW_SKY 1u
#define OPENRAC_DRAW_TERRAIN 2u
#define OPENRAC_DRAW_TIES 4u
#define OPENRAC_DRAW_SHRUBS 8u
#define OPENRAC_DRAW_MOBYS 16u
void openrac_game_draw(unsigned layers);
/* The world drawn next this frame (its terrain, openrac_game_draw) is a level's whose mobys a menu's
 * own moby context hides (Ratchet & Clank's pause menu while a party plays): the window takes the
 * mobys listed when the terrain is drawn for the frame's world, and draws the menu's picture of the
 * frame (sceGsExecStoreImage, read back once as it opens) from that live world. All of the menu's
 * 2D goes over that world, and the mobys it draws with its own camera (its frame objects) are drawn
 * on the screen at their place in its 2D, with that camera, after the world's depth is cleared. */
void openrac_game_world_under_menu(void);

/* The frame's world is being drawn now, with the camera the game holds: as the terrain's draw names
 * it (openrac_game_draw), for a game whose world can have no terrain (Going Commando's flights and the
 * scenes played in them), named at its sky. The first world drawn in a frame keeps its camera. */
void openrac_game_world_view(void);
/* Rendering notification only: an explicit gameplay write to a moby's RGB. */
void openrac_game_moby_colour(gaddr object, unsigned colour);

/* The moby at `moby`'s current pose, for the game's own use: each joint marked in `marks` (128
 * bytes: nonzero for a joint to evaluate, byte 0x7F the joint count) gets its pose matrix, four rows
 * of four floats, in the scratchpad at 0x70000000 + 0x40 * joint, as the game's hand-written chain
 * evaluator leaves it. Nothing without the window's evaluator. */
void openrac_game_moby_chain(gaddr moby, gaddr marks);

/* The game's local pose decoder (MobyAnimDecodeLocalPose, PAL func_L00_00255B90) has left the moby's
 * joint records in the scratchpad (0x70000000 + 0x40 * joint: quaternion, scale, translation): the
 * port's own joint modifiers of that moby (a mod's, openrac_api.hero_set_joints) are composed into
 * them, as the port's evaluator composes them for drawing and for the pose matrices. The items worn
 * on Ratchet (the O2 mask, the helmets) copy his head's chain from these records (pack_pose): without
 * this they kept his pose without the mod's offsets. Nothing for any other moby or with none set. */
void openrac_game_moby_local_pose(gaddr moby);

/* The game's moby renderer was asked to draw `count` mobys from `first` (0x100 bytes each; count
 * -1: the whole list, the world's draw). A list drawn on its own (the page menu's frame objects)
 * may be drawn with a camera of its own: the window draws those mobys as that camera saw them.
 * Nonzero: the caller puts a moby marker in the 2D list where the game's packets would have gone
 * (the renderer's kMobyMarker), so that mobys drawn into a texture are drawn there in order. */
int openrac_game_mobys_drawn(gaddr first, int count);

/* A textured quad the game draws in the world (rac1: func_001F7EF8, the draw callbacks' quad
 * routine): its corners in world space (x, y, z, w), the strip 0 1 2, 1 2 3; RGBA bytes and
 * normalised ST per corner; the GS registers CLAMP_1, TEX0_1, TEX1_1 and ALPHA_1 it draws with;
 * and, for an effect texture, where its pixels are.
 * The window draws the frame's quads after the mobys (renderer/effects/effects.h). */
typedef struct openrac_game_quad {
    float corner[4][4];
    uint32_t rgba[4];
    float st[4][2];
    uint64_t clamp, tex0, tex1, alpha;
    /* Where the texture's pixels (PSMT8) and CLUT (16 x 16 PSMCT32) are in the game's memory, as
     * its effect texture paging sends them to TEX0's blocks; 0 when the texture is already in the
     * GS's memory some other way. */
    uint32_t pixels, clut;
    /* Where those two were found: 1 this frame's paging records, 2 the sources the same TEX0 had
     * when it was last paged in, 0 nowhere. */
    uint32_t source;
    /* A stable identity for the thing the quad draws (a record or a pool slot), the same from one
     * tick to the next, or 0 for none. With GameProfile::interpolates_effect_quads, a quad drawn
     * between ticks is moved part way from the last tick's quad of the same id. */
    uint32_t id;
    /* The moby the quad belongs to (the argument of the draw callback that drew it), or 0. A frame
     * between ticks may move it with the moby's body (an engine's flame), so that it stays where it
     * is on the moby; the window decides which owners' quads sit on them. */
    uint32_t parent;
    /* A physical attachment whose current-tick geometry follows this moby's displayed transform;
     * 0 for world-space effects, including trails emitted by a moving callback owner. */
    uint32_t attachment;
    /* The moby whose draw callback drew the quad, for hiding the quad with it (photo mode); 0:
     * parent says it, or nothing does. Unlike parent it never moves the quad. */
    uint32_t owner;
} openrac_game_quad;

void openrac_game_effect_quad(const openrac_game_quad* quad);

/* A quad the game draws in the world with a native material (openrac/material.h), for host C that
 * owns every part of the quad's draw state: corners, colours and texel coordinates (fractions of
 * the image across and down) as openrac_game_quad's; the material; the image as the game keeps it
 * (openrac/ui_item.h; not read with OPENRAC_MATERIAL_UNTEXTURED); id, parent and attachment as
 * openrac_game_quad's. No marker goes with it and the display list around it gives it nothing. */
typedef struct openrac_game_material_quad {
    float corner[4][4];
    uint32_t rgba[4];
    float st[4][2];
    openrac_material material;
    openrac_game_ui_image image;
    uint32_t id;
    uint32_t parent;
    uint32_t attachment;
} openrac_game_material_quad;

/* Draws `quad` with the frame's other effect quads, in call order. Its image is read now (or from
 * what openrac_game_image_keep kept there) and kept with the tick; nothing reads game memory for it
 * later. 1 when the window takes it; 0 when it does not (no window, a material out of range, an
 * image it cannot read): the caller then draws it its older way. */
int openrac_game_material_effect_quad(const openrac_game_material_quad* quad);

/* The game is handing over the `bytes` bytes at `data` (an image's pixels or palette) and may not
 * keep them there: an image it sends once and draws from then on without sending it again (rac3's
 * HUD bank, sent from a buffer it decompresses into and reuses). Images the window draws from that
 * address (openrac_frame_ui_item, openrac_frame_picture_image) read these bytes, as they are now,
 * instead of what game memory holds later, until the game hands over other bytes there. A copy of
 * the game's own data; nothing about where the console kept it. */
void openrac_game_image_keep(gaddr data, uint32_t bytes);

/* The game is about to make a picture of two others: each of its `bytes` bytes is the byte of
 * `set` where its bit of `mask` is on (lowest bit first), else the byte of `clear` (rac1's and
 * rac2's map: explored parts from the yellow map, the rest from the gray one). A texture pack then
 * dumps and replaces the two pictures, not each picture made of them, and the window puts the
 * pack's two together by the mask. A copy of the game's data; nothing in game memory changes. */
void openrac_game_masked_picture(gaddr set, gaddr clear, gaddr mask, uint32_t bytes);

/* Another program has replaced the game's memory (a game that starts another executable over it):
 * every image openrac_game_image_keep kept was the old program's and is let go, so images are read
 * from game memory again until the new program hands its own over. Game thread only. */
void openrac_game_images_forget(void);

/* Another program has replaced the game's memory: the window lets go of what it kept from the old
 * program's frames (its level, the last frame it drew a world in, the pictures it kept), as after a
 * savestate, so the new program's screens without a world of their own are drawn over black, not
 * over the old program's last world. Game thread only. */
void openrac_game_program_replaced(void);

/* The marker of the quad just given to openrac_game_effect_quad, for the display list: the game
 * puts (OPENRAC_EFFECT_QUAD_MARKER << 48 | marker) in it with an A+D write to the NOP register
 * where the console's quad packet would have gone, and the window draws that quad with the TEST
 * and ZBUF the list left in effect there. 0 when there is none (no window, or no quad). */
#define OPENRAC_EFFECT_QUAD_MARKER 0x4551u
uint32_t openrac_game_effect_quad_marker(void);

/* A scoped attachment for strips in a display list delayed by one tick: write this tag in bits
 * 48-63 and the parent moby's address in bits 0-31 to NOP; address 0 ends the scope. The frontend
 * moves these vertices from the previous parent transform to its displayed transform; with
 * OPENRAC_PREVIOUS_EFFECT_PARENT_POSITION_ONLY set too, by the parent's move alone (its world
 * offsets kept, not turned with it: what is drawn on the hero, his weapon and his shield). */
#define OPENRAC_PREVIOUS_EFFECT_PARENT_MARKER 0x4550u
#define OPENRAC_PREVIOUS_EFFECT_PARENT_POSITION_ONLY (1ull << 32)

/* Where the game's moby renderer draws the world's mobys, for the display list: the game puts
 * (OPENRAC_WORLD_MOBYS_MARKER << 48) in it with an A+D write to the NOP register where the world's
 * moby packets would have gone. The strips the game sent before it, after the world's marker (its
 * draw callback lists run between the ties and the mobys), are drawn before the shrubs and mobys,
 * as the console drew them (renderer::EffectStrip::before_mobys). */
#define OPENRAC_WORLD_MOBYS_MARKER 0x4D57u

/* Where the game's shrub renderer starts, for the display list. Its strips between the world
 * marker and this NOP tag belong before the shrubs, including both layers of Hoven's ice. */
#define OPENRAC_WORLD_SHRUBS_MARKER 0x5357u

/* World-space explosion; optional visual water response, with no gameplay side effects. */
void openrac_game_water_explosion(const float position[3], float radius, float strength);

/* A sky shell the game drew this frame (rac1: SkyDrawShell) and the matrix it was drawn with: 16
 * floats, the game's rows (x, y, z axes, then the translation, in the sky's own units), each row
 * one column of the window's column-major matrix. */
void openrac_game_sky_shell(int shell, const float* matrix);

/* A textured quad of the 2D layer (rac1: DrawTexturedQuad, the HUD's sprite routines): four corners
 * in strip order (0-1-2, 1-2-3) in the chip's 12.4 screen coordinates as the game computes them,
 * their texel coordinates (12.4 both ways), the depth, the colour (RGBAQ's low word) and the
 * texture (TEX0). The window draws it natively: the index to put in the display list's marker, or
 * -1 to send the game's own packet (no window, or the 2D layer replayed). */
typedef struct openrac_game_ui_rect {
    uint32_t x[4], y[4];
    uint32_t u[4], v[4];
    uint32_t z;
    uint32_t rgba;
    uint64_t tex0;
    /* 1: a glyph of text; 2: sent as a sprite (corners 0 and 3); 4: a colour for each corner
     * (`corners`; each triangle in its last corner's, as the GS draws unshaded); 8: no texture
     * (flat colour, TEX0 left as it was); 16: the texture's wrap (CLAMP_1) set to `clamp` first;
     * 32: shaded between the corners' colours (Gouraud); 64: a glyph drawn as text's drop shadow
     * (renderer::kUiShadow: the text drawn again in black at (+1, +1) before it). Going Commando's
     * gradients, boxes and rings use 4 to 32; a record that leaves them 0 draws as before. */
    uint32_t flags;
    uint32_t corners[4];
    uint64_t clamp;
} openrac_game_ui_rect;

int openrac_game_ui_quad(const openrac_game_ui_rect* quad);

/* How far, in the game's screen pixels (512 across its 4:3 picture), the HUD's elements anchored to
 * a side of the screen are moved out past that side: the width a wider picture gained there when
 * the player's HUD setting is "Edges", else 0. */
int openrac_game_hud_side(void);

/* A line of text a mod shows in the game's HUD (mod interface 1.12, openrac_api.hud_text_set): its
 * text (ends with a 0), its centre on the game's 4:3 screen (0 to 1 across and down), its size (1
 * the font's 16 pixels a glyph), its colour (0xAABBGGRR, 0 to 255 each, 128 the font's shade) and flags (1 the small
 * font, 2 a shadow under it). */
typedef struct openrac_game_hud_text {
    char text[64];
    float x;
    float y;
    float scale;
    uint32_t rgba;
    uint32_t flags;
} openrac_game_hud_text;

/* The mods' HUD lines of this level load, up to `max` into `out`; returns how many there are. The
 * game draws them after its own HUD's elements. */
int openrac_game_hud_texts(openrac_game_hud_text* out, int max);
int openrac_game_ammo_panel_offset(int handle, int* x, int* y);
int openrac_game_rac1_weapon_hud_icon(int native_icon);
/* Whether a mod hides the game's own HUD now (openrac_api.hud_hide): 1, else 0. */
int openrac_game_hud_hidden(void);

/* How many times wider than the game's 4:3 the picture is (the player's aspect setting): its
 * horizontal tangent is the game's times this. 1 for a 4:3 picture, and without a window. */
float openrac_game_picture_wider(void);

/* Whether cutscenes keep the frame they were made for (the expanded_cutscenes setting is off) and
 * the picture is wider than 4:3: 1 or 0. */
int openrac_game_cutscenes_framed(void);

/* Whether this tick wants the scene crop (a cutscene made for 16:9, wanted 1): the frame then cuts
 * the top and bottom the game's bars would cover, easing in and out over a few ticks. The picture
 * only. Called each tick; 0 eases back to the wide view. */
void openrac_game_scene_crop(int wanted);

/* How many times the player's Field of View opens the gameplay camera's tangents (both of them),
 * at least 1: the frame's view tests open by as much, so that what the wider view shows is not
 * culled. 1 at 100%, below it, and while the setting does not apply (cutscenes, the debug camera). */
float openrac_game_view_opened(void);

/* A game fix's flag, by its setting key (port/game/<game>/differences.json, kind "fix";
 * game/common/fixes.h): nonzero while the port's fix is on, 0 for the console's behaviour. The
 * pointer stays good for the program's life and follows the player's setting, so the code a fix
 * changes asks once and reads it from then on:
 *
 *     static const unsigned char* fix;
 *     if (!fix) fix = openrac_game_fix("fix_wide_liquids");
 *     if (*fix) ...
 *
 * A key this disc's list does not have reads as always on (and is logged). */
const unsigned char* openrac_game_fix(const char* key);

/* A live particle the game's particle renderer would draw (rac1: PartProc): its 0x40-byte record
 * (+0x01 bits 0-1 the render kind: 0 camera-facing sprite, 1 flat quad, 2 line, 3 ribbon; +0x03
 * ALPHA_1's low byte; +0x04 RGBA; +0x08 rotation, 256 steps a turn; +0x09 near (low nibble, 1/4
 * units) and far (high nibble, 32 units); +0x0C size in 1/210000 units, or the second colour of a
 * line or ribbon; +0x10 position, +0x1C a ribbon's half width; +0x20 a line or ribbon's other end,
 * +0x2C its width factor) and where its texture is in the game's memory (PSMT8 pixels, 1 << log2_side a
 * side, 16 x 16 PSMCT32 CLUT; 0 for none). The window draws the frame's particles after the effect quads,
 * back to front (renderer/effects/effects.h). `id`: what the particle is from one tick to the next (its slot,
 * or for one the game makes anew each tick, what it is attached to), or 0 for none; with
 * GameProfile::interpolates_effect_quads a frame between ticks moves it from the last tick's. */
void openrac_game_particle(
    const uint8_t* record, uint32_t pixels, uint32_t clut, int log2_side, uint32_t id
);

/* A sky sprite (rac1: SkySpriteProc, the stars and glows between the sky shells): its 0x20-byte
 * record (+0x03 ALPHA_1's low byte, +0x04 RGBA, +0x08 rotation in radians, +0x10 position around
 * the eye, +0x1C size) and the TEX0 of its sky texture. The window draws them behind the world. */
void openrac_game_sky_sprite(const uint8_t* record, uint64_t tex0);

/* Plays a PSS movie from the disc in the window, blocking as the game's own player does: `bytes`
 * bytes at sector `lsn`, the ADPCM channel `channel` (the language; channel 0 when the file has no
 * such channel). Start skips it when `start_skips` (the console's readMpeg rule for the caller).
 * Returns 1 if skipped, 0 if played to the end or when there is no window to play it in. */
int openrac_game_play_movie(uint32_t lsn, uint32_t bytes, int channel, int start_skips);

/* openrac_game_play_movie as a game whose player draws each movie frame with a display list of its
 * own: on each of the movie's vertical blanks `overlay` gets the picture (RGBA, rows top to
 * bottom), puts it where the console's decoder leaves it in the GS's memory
 * (openrac_game_load_picture) and sends the list the console's player sends then, which the window
 * draws as a tick of the game (Going Commando's: the picture, then its title's "Press START" or the
 * movie's subtitles). `blanks` is how many of the movie's blanks have passed since the last call,
 * by the sound heard: what the game's own blank count goes up by, so that the subtitles keep to the
 * sound when the window draws fewer frames. NULL shows the picture alone. */
int openrac_game_play_movie_over(
    uint32_t lsn,
    uint32_t bytes,
    int channel,
    int start_skips,
    void (*overlay)(const uint8_t* rgba, int width, int height, int blanks)
);

/* A picture the game's decoder leaves in a frame buffer's memory (a movie's frame), PSMCT32 at
 * image's base and width (x, y, psm and pixels are not read), its RGBA rows in the port's memory
 * (the native player decodes outside the game's). The list's draws from that block read it as a
 * texture, not as the frame drawn, until openrac_game_forget_picture. */
void openrac_game_load_picture(const openrac_game_image* image, const uint8_t* pixels);

/* Forgets the pictures openrac_game_load_picture put at block `base`: the GS's memory there is
 * what the game draws again (a movie's frames in the displayed buffer, once it is over). */
void openrac_game_forget_picture(int base);

/* The buttons of a pad, in the console's bit order (active low, as the pad
 * library reports them) and its analog values; false if none is connected. */
/* Ratchet & Clank's blend snapshot: moby `moby`'s current pose (its keys A and B and the blend
 * between them) written at `dst` as a keyframe, as the game's VU0 routine leaves it in a blend slot.
 * Nonzero when written. */
int openrac_game_moby_snapshot(gaddr moby, gaddr dst);

/* Nonzero: no memory card is inserted in either port (--no-card). */
extern int openrac_game_no_card;

/* Where the game's memory card library keeps the command sceMcSync reports (a word, 0 while none has
 * finished) and its result (a word), for the port's (lib/mc.c): its commands finish at once and leave
 * both there, as the console's library leaves them for its sceMcSync, so that the game's memory holds
 * the library's state as on the console. Called by the game's host C at start-up (rac1/pal: boot.c,
 * the addresses in rac1_version.h); without a call they are lib/mc.c's own. */
void openrac_game_mc_state(gaddr command, gaddr result);

/* The card filter (lib/mc.c says how it works): what the game's writes to its saves do while a
 * party plays: 0 reach the card, 1 are dropped, 2 go to the card folder `folder`, into the slot
 * openrac_game_card_slot named (-1: the game's). The game is told they worked. 0 for a mode or
 * folder that cannot be. */
int openrac_game_card_filter(int mode, const char* folder);
void openrac_game_card_slot(int slot);
/* Writes a whole save as `slot` of the folder redirected to; 1 when it is in place. */
int openrac_game_card_write(int slot, const uint8_t* bytes, uint32_t size);
/* How many of the game's own saves have reached that folder. */
uint32_t openrac_game_card_saves(void);

/* --level N: the level a new game starts in (the game's own number), or -1 for the game's own
 * first level. For getting to a level directly, as the behaviour checker's level write does. */
extern int openrac_game_start_level;

/* Non-zero: a new game goes straight into openrac_game_start_level from the title, as
 * OPENRAC_DIRECT does (--moby-states sets it). */
extern int openrac_game_direct_start;

int openrac_game_pad(int port, uint16_t* buttons, uint8_t analog[4]);

/* The game's DualShock 2 motor values: small on (nonzero) or off, large speed 0..255. Sent by the
 * pad library replacements each time the game reads the pad; the window plays them. */
void openrac_game_set_motors(int port, int small_motor, int large_motor);

/* The game's own text entry is up (an on-screen keyboard): nonzero, the player's keyboard types
 * into it (each frame it is up), and no longer presses the pad; zero, it is the pad's again. Off
 * holds back the keys still held, so the Return that ended the typing is not also Start. */
void openrac_game_text_input(int on);

/* Takes up to `max` codes typed since the last call while text input is on: a character's
 * Unicode code point, or 8 Backspace, 9 Tab, 10 Return and 27 Escape. Returns how many; 0
 * without a window. */
int openrac_game_text_take(uint32_t* codes, int max);

/* The mods' pad callbacks (game/common/mods.h, docs/port/MODS.md): each report scePad2Read fills,
 * `size` bytes at `report`, before the game reads it. Null while no mod asked for one. */
extern void (*openrac_game_pad_report_hook)(int port, uint8_t* report, int size);
/* After the mods changed a report (openrac_game_pad_report_hook): what the port does with the
 * buttons as they leave it (Start's skip), on the report's buttons and pressures. */
void openrac_game_pad_after_mods(int port, uint8_t* report, int size);
/* openrac_game_pad, then through the mods' callbacks as a report and back: for the port's own
 * readers of the pad (the movie player). */
int openrac_game_pad_through_mods(int port, uint16_t* buttons, uint8_t analog[4]);

/* A PNG file as 8-bit RGBA rows (width * height * 4 bytes), or NULL when it cannot be read or the
 * build has no image reader (no window). Free it with openrac_game_free_png. */
unsigned char* openrac_game_load_png(const char* path, int* width, int* height);
void openrac_game_free_png(unsigned char* pixels);

/* The game's text lookup, asked for a text id: the game address of a string of the port's own (the
 * rows it adds to the game's options), or 0 when the id is the game's. */
gaddr openrac_game_text(int id);

/* What a mod's text is keyed by: openrac_mod.h's OPENRAC_TEXT_* values (mod_api/visuals.cpp checks
 * they agree). */
#define OPENRAC_GAME_TEXT_ID 0u
#define OPENRAC_GAME_TEXT_LINE 1u
#define OPENRAC_GAME_TEXT_CAPTION 2u

/* The mods' text (openrac_api.text_table) of `kind` (OPENRAC_GAME_TEXT_*) and `key`:
 * its game address, or 0 when no mod has it (the game's own text stays). */
gaddr openrac_game_mod_text(uint32_t kind, uint32_t key);

/* The key of a line the game has no id for (OPENRAC_GAME_TEXT_LINE): the 32-bit FNV-1a of `line`'s
 * bytes up to its 0, in game memory. */
uint32_t openrac_game_text_hash(gaddr line);

/* The port's settings as rows (options_menu.h), for a game whose options page is its own host C
 * (Going Commando: rac2/host/options.c) rather than the front end's widgets: how many rows;
 * a row's name and value now as the game's text (the language of openrac_front_end.language, its
 * accented letters at the font's codes), each cut to `size` bytes with its end; a row moved by
 * `by` (1 the next value, -1 the one before), saved and applied as the overlay's menus do; and one
 * of the port's own words (the page's name, "Video") as the game's text. Without a window there
 * are no rows: 0, empty texts, nothing moved. */
int openrac_game_option_rows(void);
void openrac_game_option_row_text(int row, char* label, char* value, int size);
void openrac_game_option_step(int row, int by);
void openrac_game_option_word(const char* english, char* out, int size);

/* Nonzero only while the enhanced Novalis water replacement is ready and enabled. */
/* 0 for original water, 1 for enhanced local water, 2 for a full ocean replacement. */
int openrac_game_enhanced_water(void);

/* ---- Developer tools ---- */

/* What the game's host C keeps for its profile's diagnostics (GameProfile::diagnostics, which the
 * window hands it), or NULL while it keeps nothing. rac1: host/collision_notes.h's watch. */
extern void* openrac_game_diagnostics;

/* ---- Inside the replacements ---- */

/* Interrupt handlers the game installed (AddIntcHandler, sceGsSyncVCallback,
 * AddDmacHandler): called by the replacements where the console would raise
 * the interrupt. */
void openrac_game_run_vsync_handlers(void);
/* After those handlers: the mods' tick boundary (openrac_api.on_tick_boundary), where a warm
 * save-state may be taken or restored. */
void openrac_game_tick_boundary(void);
void openrac_game_run_dmac_handlers(int channel);
/* The kernel's state of a program that LoadExecPS2 ended (its interrupt, DMA and vsync handlers,
 * semaphores, threads, RPC clients, system calls): the next executable starts with none, as on the
 * console, whose kernel forgets them when it loads another (Up Your Arsenal's multiplayer). */
void openrac_game_kernel_reset(void);

#ifdef __cplusplus
}
#endif

/* The native frame recorder (openrac_frame_*). */
#include "openrac/frame.h"

#endif /* OPENRAC_GAME_HOST_H */
