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
 * The picture is drawn as the console draws it, with what goes over it: the
 * decoder's frame is uploaded to the GS at g_fmvFrameTbp (D_001A72DC, the
 * BITBLTBUF 0x0034FE18 builds: 8 pages wide, PSMCT32), and each blank the
 * vertical blank handler (0x0034FFC0) sends the list 0x002B6480 builds at
 * g_pFmvGsBase + 0x1C81C0: the picture's sprites, then the title movie's
 * pulsing "Press START" (0x0027D4B8, while the title's stream plays) or the
 * movie's subtitles (0x0027D5C0). The port uploads the native player's picture
 * there and builds that list with the game's own code on each blank, sent as
 * the tick's display list.
 *
 * The movies are 16:9, squeezed into the 4:3 frame. Before playing, the console's
 * PlayFmvMovie builds the list's strips (BuildAspectBlitStrips, 0x00284088): full
 * height with the 16:9 option on, for a wide television to stretch, otherwise 115/160
 * of it, a letterbox. The port keeps that option off (options.c), so a window wider
 * than 4:3 gets the full height and the window stretches the movie's ticks to its
 * width (frontend::set_movie_playing), as such a television does.
 */
#include <stdint.h>
#include <string.h>

#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "rac2.h"

/* g_pFmvGsBase: the movie's buffers; the list after the picture is built 0x1C81C0 in. The
 * picture's place in the GS's memory, in bytes (its block is this over 256). */
#define FMV_GS_BASE GREF(int, OPENRAC_DATA(RAC2_ADDR(0x001B23C8u)))
#define FMV_FRAME_TBP GREF(int, OPENRAC_DATA(RAC2_ADDR(0x001A72DCu)))

/* The movie block's blank count (g_scene_playback_state's word 13), which the subtitles are shown
 * against and func_002B6480 steps by one. */
#define FMV_BLANKS GREF(int, OPENRAC_DATA(RAC2_ADDR(0x001B8840u)) + 0x34)

/* Builds the blank's list at `packet` (the game's): the picture's sprites, then what is over it. */
void func_002B6480(gaddr packet, int mode);
/* Builds the list's strips (the game's BuildAspectBlitStrips): full height or the letterbox. */
void func_00284088(int use_given, int full_height);
/* Sends the list at `tag` on DMA `channel` (the game's). */
void func_00127220(gaddr channel, gaddr tag);

/* A blank of the movie: the picture to where the decoder's chain puts it, then the list the
 * console's handler sends (0x0034FFC0's func_002B6480 call, its first buffer's), sent to VIF1 as
 * the tick's list. */
/* What PlayFmvMovie was given for the strips when the window is not wider than 4:3. */
static int s_strips_given;

/* The list's strips for the window as it is now: full height in a window wider than 4:3, which
 * stretches the movie to its width (frontend::picture_aspect), else as the game was asked. */
static void movie_strips(void) {
    /* A window wider than 4:3 stretches the movie itself, so the strips take the full height. */
    if (openrac_game_picture_wider() > 1.0f) {
        func_00284088(1, 1);
    } else {
        func_00284088(s_strips_given, s_strips_given);
    }
}

/* Hands the native player's frame (`width` by `height` RGBA) to the GS and sends the blank's
 * list, `blanks` of the movie's blanks after the last one. */
static void movie_overlay(const uint8_t* rgba, int width, int height, int blanks) {
    const gaddr list = (gaddr)(FMV_GS_BASE + 0x1C81C0);
    /* The list's sprites read the top left 512 x 512 of a 1024 x 1024 texture (TEX0's TW and
     * TH, from BuildAspectBlitStrips): the picture is put there that size, the rows under it
     * black, as nothing is drawn there. */
    static uint8_t pixels[512 * 512 * 4];
    const openrac_game_image picture = {FMV_FRAME_TBP >> 8, 8, 0, 0, 0, 512, 512, 0};

    /* A frame bigger than the 512 x 512 the sprites read would not fit, so it is not shown. */
    if (width > 512 || height > 512) {
        return;
    }

    /* Copy row by row, as the frame is narrower than the texture's 512 texels. */
    for (int y = 0; y < height; ++y) {
        memcpy(pixels + (size_t)y * 512 * 4, rgba + (size_t)y * width * 4, (size_t)width * 4);
    }

    openrac_game_load_picture(&picture, pixels);

    movie_strips();
    FMV_BLANKS += blanks - 1; /* the list steps it by the other one */
    func_002B6480(list, 0);
    func_00127220(0x10009000u, list & 0x0FFFFFFFu);
}

/* Plays the movie PlayFmvMovie is given (sector `first`, `second` bytes) in the native player, over
 * `pool`. `volume` is what the strips are built from. Returns 1 when skipped, 0 at the end. */
int func_0034EF58(int first, int second, int pool, int state, int channel, int volume) {
    (void)state;
    /* As the console does: the base is the given pool while the movie plays, and 0 after.
     * Without it the list went to 0x1C81C0 itself, over the game's data there (Jamming
     * Array's map, which the save after its last scene then read). */
    FMV_GS_BASE = pool;
    s_strips_given = volume;
    movie_strips();
    const int result =
        openrac_game_play_movie_over((uint32_t)first, (uint32_t)second, channel, 1, movie_overlay);

    openrac_game_forget_picture(FMV_FRAME_TBP >> 8);
    FMV_GS_BASE = 0;

    return result;
}
