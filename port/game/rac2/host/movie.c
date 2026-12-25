/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Going Commando's movie player entry, PlayFmvMovie (0x0034EF58, matched C in
 * the decompilation): (first sector, size, an EE buffer pool, the player's
 * state block, the audio channel, the volume). It starts the IPU decoder and its threads
 * (InitFmvPlaybackEngine), feeds the stream from the disc (sceCdRead at the
 * sector in the stream object's +4, from the first argument) and tears it all
 * down again. Threads, the IPU and the DMA it waits on are not in the port:
 * the shared native player plays the same stream in the window and owns its
 * buffers, and the game keeps its own movie transitions around the call. Its
 * result is the native player's: 1 when skipped, 0 at the end, as Deadlocked's
 * port answers its own (rac4-ntsc/host/movie.c).
 *
 * The audio channel is the one InitFmvPlaybackEngine registers the audio callback for
 * (sceMpegAddStrCallback, stream type 3). The PAL release passes g_language there: its movies carry
 * one channel per language (0, 2, 3, 4, 5), so the native player plays the same one. A movie
 * without that channel plays channel 0 (media::Movie::open).
 *
 * The console uploads the decoder's frame to the GS and each blank sends a list
 * (0x002B6480): the picture's sprites, then the title movie's pulsing "Press
 * START" (0x0027D4B8, while the title's stream plays) or the movie's subtitles
 * (0x0027D5C0). The port records the native player's frame as a port picture
 * and builds that list with the game's own code over it on each blank, sent as
 * the tick's display list.
 *
 * The movies are 16:9, squeezed into the 4:3 frame. The console draws them over
 * the frame's full height with the 16:9 option on, for a wide television to
 * stretch, otherwise 115/160 of it, a letterbox (BuildAspectBlitStrips,
 * 0x00284088). The port keeps that option off (options.c), so a window wider
 * than 4:3 gets the full height and the window shows the movie's ticks in a 16:9 box
 * (frontend::set_movie_playing), as such a television does.
 */
#include <stddef.h>
#include <stdint.h>

#include "openrac/frame.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac2.h"

/* g_pFmvGsBase: the movie's buffers; the list after the picture is built 0x1C81C0 in. */
#define FMV_GS_BASE GREF(int, OPENRAC_DATA(RAC2_ADDR(0x001B23C8u)))

/* The movie block's blank count (g_scene_playback_state's word 13), which the subtitles are shown
 * against and func_002B6480 steps by one. */
#define FMV_BLANKS GREF(int, OPENRAC_DATA(RAC2_ADDR(0x001B8840u)) + 0x34)

/* Builds the blank's list at `packet` (the game's): the picture's sprites, then what is over it. */
void func_002B6480(gaddr packet, int mode);
/* Sends the list at `tag` on DMA `channel` (the game's). */
void func_00127220(gaddr channel, gaddr tag);

/* The port picture the movie is drawn from (openrac_frame_picture_set). */
#define MOVIE_PICTURE 0x464D5632u /* 'FMV2' */

/* The rows of the frame the console's sprites show. */
#define MOVIE_ROWS 416

/* The letterbox: 115/160 of the frame's height, in the recorder's 512 x 448. */
#define LETTERBOX_ROWS (448.0f * 115.0f / 160.0f)
static const float LETTERBOX[4] =
    {0.0f, (448.0f - LETTERBOX_ROWS) / 2.0f, 512.0f, (448.0f + LETTERBOX_ROWS) / 2.0f};

/* Whether PlayFmvMovie was asked for the frame's full height in a picture that is 4:3. */
static int s_full_height;

/* Where func_002B6480's list has the tag of the console's sprites. */
#define STRIPS_TAG 0x10u

/* Records the native player's frame (`width` by `height` RGBA) where the list `list` has the
 * console's sprites. */
static void record_frame(gaddr list, const uint8_t* rgba, int width, int height) {
    const int full = s_full_height || openrac_game_picture_wider() > 1.0f;

    openrac_frame_anchor(openrac_frame_ram_cursor(list + STRIPS_TAG));
    openrac_frame_picture_set(
        MOVIE_PICTURE, rgba, width, height < MOVIE_ROWS ? height : MOVIE_ROWS
    );
    openrac_frame_picture(
        MOVIE_PICTURE, full ? NULL : LETTERBOX, 0x80808080u, OPENRAC_BLEND_OPAQUE
    );
}

/* A blank of the movie: the native player's frame, then the list the console's handler sends
 * (0x0034FFC0's func_002B6480 call, its first buffer's), sent to VIF1 as the tick's list. `blanks`
 * is how many of the movie's blanks have passed since the last one. */
static void movie_overlay(const uint8_t* rgba, int width, int height, int blanks) {
    const gaddr list = (gaddr)(FMV_GS_BASE + 0x1C81C0);

    record_frame(list, rgba, width, height);
    FMV_BLANKS += blanks - 1; /* the list steps it by the other one */
    func_002B6480(list, 0);
    func_00127220(0x10009000u, list & 0x0FFFFFFFu);
}

/* Plays the movie PlayFmvMovie is given (sector `first`, `second` bytes) in the native player, over
 * `pool`. `volume` asks for the frame's full height. Returns 1 when skipped, 0 at the end. */
int func_0034EF58(int first, int second, int pool, int state, int channel, int volume) {
    (void)state;
    /* As the console does: the base is the given pool while the movie plays, and 0 after.
     * Without it the list went to 0x1C81C0 itself, over the game's data there (Jamming
     * Array's map, which the save after its last scene then read). */
    FMV_GS_BASE = pool;
    s_full_height = volume;
    const int result =
        openrac_game_play_movie_over((uint32_t)first, (uint32_t)second, channel, 1, movie_overlay);

    FMV_GS_BASE = 0;

    return result;
}
