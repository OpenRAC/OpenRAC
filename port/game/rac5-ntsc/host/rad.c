/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The files and the time of Size Matters' films (NTSC-U). The films are Bink, whose decoder is the game's own C. It
 * asks RAD's driver on the console's second processor for the file and its bytes, and waits until the
 * request says that it is done. The port has no such processor: a request is done at once, through the
 * game's own file calls (ps2fio), as every other file of the disc is read. */
#include <stdint.h>
#include <string.h>

#include "game_protos.h"
#include "openrac/guest.h"

/* A request's state: 1 and 2 are waiting and running. */
enum {
    REQUEST_FAILED = 4,
    REQUEST_DONE = 5
};

/* What both requests begin with: the state, then the result. */
#define REQUEST_STATE 0x00u
#define REQUEST_RESULT 0x04u
/* An open request: the file's size, its name and the function to call at the end. */
#define OPEN_SIZE 0x08u
#define OPEN_NAME 0x0Cu
#define OPEN_COMPLETE 0x14u
/* A read request: where in the file, how much, where to, which file, and the function to call. */
#define READ_OFFSET 0x08u
#define READ_SIZE 0x0Cu
#define READ_TO 0x10u
#define READ_FILE 0x18u
#define READ_COMPLETE 0x1Cu

/* Reads asked for while one is under way: the function called at the end of a read asks for the next. */
#define MAX_WAITING 8
static gaddr waiting[MAX_WAITING];
static int waiting_count, reading;

/* A sector of the disc, and how much is read at a time. */
#define SECTOR_BYTES 2048
#define PIECE_BYTES (8 * SECTOR_BYTES)

/* The longest file name. */
#define NAME_BYTES 256u

/* The original (libraries.tsv). */
int game_BinkWait__game(gaddr film);

/* The bus clock's ticks in a millisecond. */
#define TICKS_A_MILLISECOND 147456u

/* RADTimerRead (0x01EAF868): the time in milliseconds, which the films are shown by. Retail counts the processor's
 * cycles. Here it is the scheduler's clock, as for the rest of the game: a film goes as fast as the game does. */
unsigned int game_RADTimerRead(void) {
    return (unsigned int)(game_GetTimerSystemTime() / TICKS_A_MILLISECOND);
}

/* BinkWait (0x01EA6C68): nonzero as long as the next picture is not due. The game's player asks again and again. On
 * the console the vertical blanks go on meanwhile; here they come only while the thread waits. */
int game_BinkWait(gaddr film) {
    const int early = game_BinkWait__game(film);

    if (early) {
        game_sceGsSyncV(0);
    }

    return early;
}

/* RAD_IOPQueueAsyncOpenFile (0x01EAF5C8): opens the file of `request`. 1: the request was taken. */
int game_RAD_IOPQueueAsyncOpenFile(gaddr request) {
    GFRAME(name, NAME_BYTES);
    char* path = (char*)G(name);
    int file;

    /* The disc library's form "cdrom0:\VID\X.BIK;1" in the game's own: "cdrom0:/VID/X.BIK". */
    strncpy(path, (const char*)G(GREF(gaddr, request + OPEN_NAME)), NAME_BYTES - 1);
    path[NAME_BYTES - 1] = '\0';
    path[strcspn(path, ";")] = '\0';

    for (char* c = path; *c != '\0'; c++) {
        /* The separator. */
        if (*c == '\\') {
            *c = '/';
        }
    }

    file = game_ps2fioOpen(name, 1, 0);
    GREF(int, request + REQUEST_RESULT) = file;

    /* The size, from the end of the file. */
    if (file >= 0) {
        GREF(int, request + OPEN_SIZE) = (int)game_ps2fioLseek(file, 0, 2);
        game_ps2fioLseek(file, 0, 0);
    }

    GREF(int, request + REQUEST_STATE) = file >= 0 ? REQUEST_DONE : REQUEST_FAILED;

    /* The caller may want a call at the end. */
    if (GREF(gaddr, request + OPEN_COMPLETE) != 0) {
        GFN(void (*)(gaddr), GREF(gaddr, request + OPEN_COMPLETE))(request);
    }

    return 1;
}

/* Reads `size` bytes of `file` to `to`. How many, or -1. The game's disc driver reads the last sector
 * whole (0x01EBF2D8) and so writes past the bytes asked for, which here would be film that is not shown
 * yet: the bytes go through a buffer with room for that. */
static int read_bytes(int file, gaddr to, int size) {
    static gaddr buffer;
    int done = 0;

    /* The first read. */
    if (buffer == 0) {
        buffer = openrac_guest_static(PIECE_BYTES + SECTOR_BYTES);
    }

    while (done < size) {
        const int wanted = size - done < PIECE_BYTES ? size - done : PIECE_BYTES;
        const int count = game_ps2fioRead(file, buffer, wanted);

        /* An error. */
        if (count < 0) {
            return -1;
        }

        memcpy(G(to + (gaddr)done), G(buffer), (size_t)count);
        done += count;

        /* The end of the file. */
        if (count < wanted) {
            break;
        }
    }

    return done;
}

/* Reads what `request` asks for and tells the caller. */
static void read_now(gaddr request) {
    const int file = GREF(int, request + READ_FILE);
    const int offset = GREF(int, request + READ_OFFSET);
    int count = -1;

    /* The place first: requests may come in any order. */
    if (game_ps2fioLseek(file, offset, 0) == offset) {
        count = read_bytes(file, GREF(gaddr, request + READ_TO), GREF(int, request + READ_SIZE));
    }

    GREF(int, request + REQUEST_RESULT) = count > 0 ? count : 0;
    GREF(int, request + REQUEST_STATE) = count >= 0 ? REQUEST_DONE : REQUEST_FAILED;

    /* The reader of the background buffer asks for the next piece in here. */
    if (GREF(gaddr, request + READ_COMPLETE) != 0) {
        GFN(void (*)(gaddr), GREF(gaddr, request + READ_COMPLETE))(request);
    }
}

/* RAD_IOPQueueAsyncReadAtTop (0x01EAF658): reads for `request`, before any other. 1: it was taken. */
int game_RAD_IOPQueueAsyncReadAtTop(gaddr request) {
    /* No room: the caller tries again. */
    if (waiting_count == MAX_WAITING) {
        return 0;
    }

    GREF(int, request + REQUEST_STATE) = 1;
    waiting[waiting_count++] = request;

    /* From the function at the end of a read: the loop below takes it. */
    if (reading) {
        return 1;
    }

    reading = 1;

    while (waiting_count > 0) {
        read_now(waiting[--waiting_count]);
    }

    reading = 0;

    return 1;
}

/* RAD_IOPGetIOStatus (0x01EAF5B8): 0, no error of the drive. */
int game_RAD_IOPGetIOStatus(void) {
    return 0;
}

/* RAD_IOPCancelFileAsyncs (0x01EAEF80): how many requests of `file` were taken back. None waits. */
int game_RAD_IOPCancelFileAsyncs(int file) {
    (void)file;
    return 0;
}

/* RAD_IOPCloseFile (0x01EAF100): closes `file`. How many of its requests were taken back. */
int game_RAD_IOPCloseFile(int file) {
    /* The film may not have been opened. */
    if (file >= 0) {
        game_ps2fioClose(file);
    }

    return 0;
}
