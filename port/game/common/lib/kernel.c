/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The EE kernel and the services of the I/O processor that the game reaches
 * through it (libraries.tsv). The port has no second processor and no
 * kernel: the game is single-threaded and polls, so these keep its handlers
 * (called where the console would raise the interrupt), answer at once, and
 * leave the IOP's services to the replacements of the libraries above them
 * (disc, memory card, pads, sound). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "guest_span.h"
#include "openrac/game_host.h"
#include "openrac/game_lib.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "openrac/sound_engine.h"

/* Optional opaque payload callbacks for cold snapshots, implemented by this game's kernel shim. */
size_t openrac_game_snapshot_extra_size(void);
int openrac_game_snapshot_extra_save(void* out, size_t capacity);
int openrac_game_snapshot_extra_load(const void* in, size_t size);

#if defined(__cplusplus)
extern "C" {
#endif

/* The handlers each table holds. */
#define MAX_HANDLERS 8

/* A handler the game added for an interrupt cause or a DMA channel. */
typedef struct {
    int cause;     /* the interrupt cause or DMA channel it is for */
    gaddr handler; /* the game's function; 0 for a free slot */
    int arg;       /* the `next` the game passed, kept and never read */
    gaddr data;    /* AddDmacHandler2: the handler's second argument */
    int with_data; /* called as handler(cause, data, 0) */
} handler;

/* The game's interrupt handlers (AddIntcHandler) and DMA handlers (AddDmacHandler); a
 * handler's id is its slot + 1. */
static handler intc[MAX_HANDLERS], dmac[MAX_HANDLERS];
/* The function sceGsSyncVCallback set, called after the vertical blank handlers; 0 for none. */
static gaddr vsync_callback;

/* Puts a handler for `cause` in the first free slot of `table`. Its id (slot + 1), or -1 when
 * the table is full. */
static int add(handler* table, int cause, gaddr fn, int arg) {
    /* The first free slot takes the handler. */
    for (int i = 0; i < MAX_HANDLERS; i++) {
        /* A slot with no function is free. */
        if (table[i].handler == 0) {
            table[i] = (handler){cause, fn, arg, 0, 0};
            return i + 1;
        }
    }

    return -1;
}

/* Frees handler `id` of `table` when it is for `cause`. 0 when it was, -1 otherwise. */
static int remove_handler(handler* table, int cause, int id) {
    /* An id out of range, or one added for another cause, removes nothing. */
    if (id >= 1 && id <= MAX_HANDLERS && table[id - 1].cause == cause) {
        table[id - 1].handler = 0;
        return 0;
    }

    return -1;
}

/* The interrupt causes of the console's INTC that the game uses. */
#define INTC_VBLANK_START 2

void openrac_game_run_vsync_handlers(void) {
    /* Every live vertical blank handler runs, in slot order. */
    for (int i = 0; i < MAX_HANDLERS; i++) {
        /* Only the vertical blank start interrupt is raised by the port. */
        if (intc[i].handler != 0 && intc[i].cause == INTC_VBLANK_START) {
            /* A handler added with AddIntcHandler2 takes its argument as well. */
            if (intc[i].with_data) {
                GFN(int (*)(int, gaddr, gaddr), intc[i].handler)(intc[i].cause, intc[i].data, 0);
            } else {
                GFN(int (*)(int), intc[i].handler)(intc[i].cause);
            }
        }
    }

    /* The callback runs after the handlers, once one is set. */
    if (vsync_callback != 0) {
        GFN(void (*)(void), vsync_callback)();
    }
}

void openrac_game_run_dmac_handlers(int channel) {
    /* Every live handler of this channel runs, in slot order. */
    for (int i = 0; i < MAX_HANDLERS; i++) {
        /* Handlers of other channels wait for their own transfer. */
        if (dmac[i].handler != 0 && dmac[i].cause == channel) {
            /* A handler added with AddDmacHandler2 takes its argument as well. */
            if (dmac[i].with_data) {
                GFN(int (*)(int, gaddr, gaddr), dmac[i].handler)(channel, dmac[i].data, 0);
            } else {
                GFN(int (*)(int), dmac[i].handler)(channel);
            }
        }
    }
}

/* AddIntcHandler */
int openrac_lib_AddIntcHandler(int cause, gaddr fn, int next) {
    return add(intc, cause, fn, next);
}

/* AddIntcHandler2 (system call 0x10, as AddIntcHandler): the handler also gets an argument of
 * the caller's, handler(cause, arg, 0). */
int openrac_lib_AddIntcHandler2(int cause, gaddr fn, int next, gaddr arg) {
    int id = add(intc, cause, fn, next);

    /* Only a handler that found a slot gets the argument. */
    if (id > 0) {
        intc[id - 1].data = arg;
        intc[id - 1].with_data = 1;
    }

    return id;
}

/* RemoveIntcHandler */
int openrac_lib_RemoveIntcHandler(int cause, int id) {
    return remove_handler(intc, cause, id);
}

/* AddDmacHandler */
int openrac_lib_AddDmacHandler(int channel, gaddr fn, int next) {
    return add(dmac, channel, fn, next);
}

/* AddDmacHandler2 (system call 0x12, as AddDmacHandler): the handler also
 * gets an argument of the caller's, handler(channel, arg, 0). */
int openrac_lib_AddDmacHandler2(int channel, gaddr fn, int next, gaddr arg) {
    int id = add(dmac, channel, fn, next);

    /* Only a handler that found a slot gets the argument. */
    if (id > 0) {
        dmac[id - 1].data = arg;
        dmac[id - 1].with_data = 1;
    }

    return id;
}

/* RemoveDmacHandler */
int openrac_lib_RemoveDmacHandler(int channel, int id) {
    return remove_handler(dmac, channel, id);
}

/* sceGsSyncVCallback: the previous callback is returned. */
gaddr openrac_lib_sceGsSyncVCallback(gaddr fn) {
    gaddr old = vsync_callback;

    vsync_callback = fn;
    return old;
}

/* Interrupt and DMA controller masks: nothing to mask. */
int openrac_lib_EnableIntc(int cause) {
    (void)cause;
    return 0;
} /* EnableIntc */

int openrac_lib_DisableIntc(int cause) {
    (void)cause;
    return 0;
} /* DisableIntc */

int openrac_lib_DisableDmac(int channel) {
    (void)channel;
    return 0;
} /* DisableDmac */

int openrac_lib_EnableDmac(int channel) {
    (void)channel;
    return 0;
} /* EnableDmac */

/* DIntr and EIntr return whether interrupts were on before (the EIE bit of
 * the console's Status register). The game brackets its critical sections
 * with them: DIntr finds interrupts on, the EIntr closing the bracket finds
 * them off. */
int openrac_lib_DIntr(void) {
    return 1;
} /* DIntr */

int openrac_lib_EIntr(void) {
    return 0;
} /* EIntr */

/* Threads: only the movie player makes them, and it is to be replaced as a
 * whole (libraries.tsv, libmpeg). They are given ids and never run. As in
 * the kernel, a call on a thread returns its id; terminating one fails (-1),
 * as for a thread that has already ended. */
static int next_thread = 2;

/* A thread id the port has: 0 (the calling thread), 1 (the one thread that
 * runs) or one CreateThread handed out. */
static int known_thread(int id) {
    return id >= 0 && id < next_thread;
}

int openrac_lib_CreateThread(gaddr param) {
    (void)param;
    return next_thread++;
} /* CreateThread */

int openrac_lib_DeleteThread(int id) {
    return id;
} /* DeleteThread */

int openrac_lib_StartThread(int id, gaddr arg) { /* StartThread */
    (void)arg;
    openrac_guest_missing("StartThread (threads do not run in the port)");
    return id;
}

int openrac_lib_TerminateThread(int id) {
    (void)id;
    return -1;
} /* TerminateThread */

int openrac_lib_ChangeThreadPriority(int id, int priority) {
    return known_thread(id) ? priority : -1; /* the console: -1 for a thread it does not have */
} /* ChangeThreadPriority */

int openrac_lib_RotateThreadReadyQueue(int priority) {
    return priority;
} /* RotateThreadReadyQueue: the priority rotated */

int openrac_lib_GetThreadId(void) {
    return 1;
} /* GetThreadId */

/* Semaphores: counted, never waited on (one thread). */
/* The semaphores the port can hand out at once; id is slot + 1. */
#define MAX_SEMAS 32
/* Each semaphore's count, the most and the first count it was made with, and whether its slot is taken. */
static int semas[MAX_SEMAS];
static int sema_limits[MAX_SEMAS][2];
static int sema_used[MAX_SEMAS];

int openrac_lib_CreateSema(gaddr params) { /* CreateSema: {count, max_count, init_count, ...} */

    /* The first free slot becomes the semaphore, with the game's initial count. */
    for (int i = 0; i < MAX_SEMAS; i++) {
        /* A slot no CreateSema holds is free. */
        if (!sema_used[i]) {
            sema_used[i] = 1;
            semas[i] = GREF(int, params + 8);
            sema_limits[i][0] = GREF(int, params + 4);
            sema_limits[i][1] = semas[i];
            return i + 1;
        }
    }

    return -1;
}

int openrac_lib_DeleteSema(int id) { /* DeleteSema */

    /* An id out of range is ignored; the count is left for the next CreateSema to overwrite. */
    if (id >= 1 && id <= MAX_SEMAS) {
        sema_used[id - 1] = 0;
    }

    return id;
}

int openrac_lib_SignalSema(int id) { /* SignalSema */

    /* An id out of range is ignored. */
    if (id >= 1 && id <= MAX_SEMAS) {
        semas[id - 1]++;
    }

    return id;
}

int openrac_lib_WaitSema(int id) { /* WaitSema */

    /* With one thread nothing can wait: a zero count stays zero and the call returns. */
    if (id >= 1 && id <= MAX_SEMAS && semas[id - 1] > 0) {
        semas[id - 1]--;
    }

    return id;
}

/* Caches: nothing to flush. */
int openrac_lib_EnableCache(int which) {
    (void)which;
    return 0;
} /* EnableCache */

void openrac_lib_FlushCache(int which) {
    (void)which;
} /* FlushCache */

/* The IOP: no second processor. Transfers to it complete at once, its RPC
 * servers are bound and answer, its heap hands out addresses that are never
 * used, modules load. */
int openrac_lib_sceSifDmaStat(unsigned int id) {
    (void)id;
    return -1;
} /* sceSifDmaStat: done */

/* The second processor's memory, for what the game parks there: the "stash"
 * (IOP_stash_daemon, RPC server 0x11) keeps data the game sends with
 * sceSifSetDma and fetches back by RPC. Nothing else of the IOP is modelled. */
#define IOP_BYTES (2u * 1024 * 1024)
static uint8_t iop_memory[IOP_BYTES];

/* sceSifSetDma(transfers, count): each transfer is {source, destination,
 * size, attributes}, the destination an address in the IOP's memory. */
unsigned int openrac_lib_sceSifSetDma(gaddr transfers, int count) { /* sceSifSetDma */
    int i;

    /* Each 16-byte transfer record is copied on its own. */
    for (i = 0; i < count; i++) {
        uint32_t t[4];
        memcpy(t, G(transfers + (gaddr)i * 16u), 16);

        /* A transfer that would reach past the IOP's memory is dropped whole. */
        if (t[1] < IOP_BYTES && t[2] <= IOP_BYTES - t[1]) {
            memcpy(iop_memory + t[1], G(t[0]), t[2]);
        }
    }

    return 1;
}

/* The IOP's memory from an address on, as sceSifSetDma left it, and how many bytes follow; NULL
 * past its end. */
const uint8_t* openrac_iop_bytes(uint32_t address, size_t* available) {
    /* Past the end of the IOP's memory there is nothing to read. */
    if (address >= IOP_BYTES) {
        return NULL;
    }

    *available = IOP_BYTES - address;

    return iop_memory + address;
}

/* Which RPC server each bound client is for, by client address. */
#define RPC_CLIENTS 16
static gaddr rpc_client[RPC_CLIENTS];
static unsigned int rpc_server[RPC_CLIENTS];
/* How many binds and calls OPENRAC_TRACE_SIF has logged; it logs the first 32 of each. */
static unsigned int sif_bind_calls;
static unsigned int sif_rpc_calls;

/* Opaque snapshot payload for the state this replacement library keeps outside guest RAM. */
typedef struct {
    uint8_t magic[8]; /* "ORACXTRA" */
    uint32_t version; /* 1; a payload of another version is refused */
    /* The rest is the state of this file under the same names, then the sound engine's. */
    handler intc[MAX_HANDLERS];
    handler dmac[MAX_HANDLERS];
    gaddr vsync_callback;
    uint8_t iop_memory[IOP_BYTES];
    gaddr rpc_client[RPC_CLIENTS];
    unsigned int rpc_server[RPC_CLIENTS];
    unsigned int sif_bind_calls;
    unsigned int sif_rpc_calls;
    uint8_t sound[OPENRAC_SOUND_SNAPSHOT_SIZE];
} openrac_game_snapshot_extra;

size_t openrac_game_snapshot_extra_size(void) {
    return sizeof(openrac_game_snapshot_extra);
}

int openrac_game_snapshot_extra_save(void* out, size_t capacity) {
    /* The caller's buffer must be exactly one payload. */
    if (out == NULL || capacity != sizeof(openrac_game_snapshot_extra)) {
        return -1;
    }

    openrac_game_snapshot_extra* state = calloc(1, sizeof(*state));

    /* No memory for the copy: no payload. */
    if (state == NULL) {
        return -1;
    }

    memcpy(state->magic, "ORACXTRA", 8);
    state->version = 1;
    memcpy(state->intc, intc, sizeof(intc));
    memcpy(state->dmac, dmac, sizeof(dmac));
    state->vsync_callback = vsync_callback;
    memcpy(state->iop_memory, iop_memory, sizeof(iop_memory));
    memcpy(state->rpc_client, rpc_client, sizeof(rpc_client));
    memcpy(state->rpc_server, rpc_server, sizeof(rpc_server));
    state->sif_bind_calls = sif_bind_calls;
    state->sif_rpc_calls = sif_rpc_calls;

    /* The sound engine cannot save its state, so the payload would be incomplete. */
    if (openrac_sound_snapshot_save(state->sound, sizeof(state->sound)) != 0) {
        free(state);
        return -1;
    }

    memcpy(out, state, sizeof(*state));
    free(state);

    return 0;
}

int openrac_game_snapshot_extra_load(const void* in, size_t size) {
    /* Only a payload of exactly this build's size is read. */
    if (in == NULL || size != sizeof(openrac_game_snapshot_extra)) {
        return -1;
    }

    openrac_game_snapshot_extra* state = malloc(sizeof(*state));

    /* No memory for the copy: nothing is loaded. */
    if (state == NULL) {
        return -1;
    }

    memcpy(state, in, sizeof(*state));

    /* A payload of another kind or version is refused before anything changes. */
    if (memcmp(state->magic, "ORACXTRA", 8) != 0 || state->version != 1) {
        free(state);
        return -1;
    }

    /* The sound engine refused its part, so nothing of this file changes either. */
    if (openrac_sound_snapshot_load(state->sound, sizeof(state->sound)) != 0) {
        free(state);
        return -1;
    }

    memcpy(intc, state->intc, sizeof(intc));
    memcpy(dmac, state->dmac, sizeof(dmac));
    vsync_callback = state->vsync_callback;
    memcpy(iop_memory, state->iop_memory, sizeof(iop_memory));
    memcpy(rpc_client, state->rpc_client, sizeof(rpc_client));
    memcpy(rpc_server, state->rpc_server, sizeof(rpc_server));
    sif_bind_calls = state->sif_bind_calls;
    sif_rpc_calls = state->sif_rpc_calls;
    free(state);

    return 0;
}

/* True when OPENRAC_TRACE_SIF is set and not empty: the first SIF binds and calls go to the log. */
static int trace_sif(void) {
    const char* value = openrac_env_string("OPENRAC_TRACE_SIF");

    return value != NULL && value[0] != '\0';
}

/* Returns the RPC server number `client` was bound to; 0 for a client never bound. */
static unsigned int server_of(gaddr client) {
    int i;

    /* The table is searched by client address. */
    for (i = 0; i < RPC_CLIENTS; i++) {
        /* The first entry with this client is its binding. */
        if (rpc_client[i] == client) {
            return rpc_server[i];
        }
    }

    return 0;
}

void openrac_lib_sceSifInitRpc(int mode) {
    (void)mode;
} /* sceSifInitRpc */

/* Binding succeeds at once: the word at 0x24 of the client (its server) is
 * what the game waits on to become non-zero. */
int openrac_lib_sceSifBindRpc(gaddr client, unsigned int number, int mode) { /* sceSifBindRpc */
    int i;
    uint32_t one = 1;

    /* Only the first 32 binds are logged, to keep the log short. */
    if (trace_sif() && sif_bind_calls++ < 32) {
        fprintf(stderr, "SIF bind client=%08x server=%08x mode=%d\n", client, number, mode);
        fflush(stderr);
    }

    (void)mode;

    /* A rebind reuses the client's entry; a new client takes the first free one. */
    for (i = 0; i < RPC_CLIENTS; i++) {
        /* A free entry or the client's own takes the binding; a full table drops it. */
        if (rpc_client[i] == 0 || rpc_client[i] == client) {
            rpc_client[i] = client;
            rpc_server[i] = number;
            break;
        }
    }

    memcpy(G(client + 0x24u), &one, 4);
    return 0;
}

int openrac_lib_sceSifCallRpc(
    gaddr client,
    int number,
    int mode,
    gaddr send,
    int ssize,
    gaddr receive,
    int rsize,
    gaddr end,
    gaddr end_param
) { /* sceSifCallRpc */
    const unsigned int server = server_of(client);
    uint32_t bound;
    (void)mode;
    (void)ssize;

    /* Only the first 32 calls are logged, to keep the log short. */
    if (trace_sif() && sif_rpc_calls++ < 32) {
        uint32_t client_word_14, client_word_18, client_word_1c, client_server;
        char caller[160];
        memcpy(&client_word_14, G(client + 0x14u), 4);
        memcpy(&client_word_18, G(client + 0x18u), 4);
        memcpy(&client_word_1c, G(client + 0x1cu), 4);
        memcpy(&client_server, G(client + 0x24u), 4);
        openrac_host_caller(1, caller, sizeof caller);
        fprintf(
            stderr,
            "SIF call caller=%s client=%08x server=%08x fields=%08x/%08x/%08x server_ptr=%08x "
            "fn=%d mode=%d send=%08x/%d recv=%08x/%d end=%08x param=%08x\n",
            caller,
            client,
            server,
            client_word_14,
            client_word_18,
            client_word_1c,
            client_server,
            number,
            mode,
            send,
            ssize,
            receive,
            rsize,
            end,
            end_param
        );
        fflush(stderr);
    }
    /* An unbound client has no IOP server to receive this request. Reporting
     * success without completing an async call leaves the game's wait loop
     * spinning forever on its untouched receive buffer. Unbound is what the
     * game's own memory says: the client's server word (+0x24), which binding
     * sets and the console's sceSifCallRpc sends with the request, still 0.
     * The table above only says which server a bound client is for (it holds
     * RPC_CLIENTS of them); a call replayed on its own, without the binds
     * before it, still sees the binding. */
    memcpy(&bound, G(client + 0x24u), 4);

    /* An unbound client fails the call, so the game does not wait for an answer. */
    if (bound == 0) {
        return -1;
    }

    /* The stash: function 2 says where it is in the IOP's memory and how long,
     * then where the held weapons' sound banks go; function 1 copies from the
     * address sent into the receive buffer. */
    if (server_of(client) == 0x11) {
        const uint32_t base = 0x00080000u, bytes = 0x00170000u;
        /* The weapons' sound banks: Going Commando's and Up Your Arsenal's
         * three weapon slots, 0xC800 bytes each, which the game sends with
         * sceSifSetDma and loads with snd_BankLoadFromIOP (rac3 0x0039A798,
         * 0x0042D110; rac2 g_sound_bank_buffer). Their third word: the games
         * keep it, Ratchet & Clank reads two. Below the stash, apart from it
         * (assumed). Unanswered it was what the stack held, 0 in the runs
         * seen: the first slot's bank then sat at IOP address 0, which
         * snd_BankLoadFromIOP takes for no bank (lib/snd.c), and the weapon
         * in that slot played nothing; another value would have put the
         * banks in the stash or past the IOP's memory. */
        const uint32_t weapon_banks = 0x00058000u, unused = 0;

        /* Function 2 answers where the stash lies in the IOP's memory (assumed). */
        if (number == 2 && rsize >= 8) {
            memcpy(G(receive), &base, 4);
            memcpy(G(receive + 4u), &bytes, 4);

            /* The weapons' banks, then a word no game reads, when the buffer has them. */
            if (rsize >= 16) {
                memcpy(G(receive + 8u), &weapon_banks, 4);
                memcpy(G(receive + 12u), &unused, 4);
            }
        } else if (number == 1 && rsize > 0) {
            uint32_t from;
            memcpy(&from, G(send), 4);

            /* A read past the IOP's memory leaves the receive buffer as it was. */
            if (from < IOP_BYTES && (uint32_t)rsize <= IOP_BYTES - from) {
                memcpy(G(receive), iop_memory + from, openrac_guest_span(receive, (size_t)rsize));
            }
        }

        /* An asynchronous call names a function to run when it ends; it ends now. */
        if (end != 0) {
            GFN(void (*)(gaddr), end)(end_param);
        }
    }

    return 0;
}

int openrac_lib_sceSifCheckStatRpc(gaddr client) {
    (void)client;
    return 0;
} /* sceSifCheckStatRpc: idle */

int openrac_lib_sceSifInitIopHeap(void) {
    return 0;
} /* sceSifInitIopHeap */

int openrac_lib_sceSifAllocIopHeap(int size) {
    (void)size;
    return 0x00100000;
} /* sceSifAllocIopHeap */

int openrac_lib_sceSifFreeIopHeap(int at) {
    (void)at;
    return 0;
} /* sceSifFreeIopHeap */

int openrac_lib_sceSifLoadModuleBuffer(
    gaddr module, int size, gaddr args
) { /* sceSifLoadModuleBuffer */
    (void)module;
    (void)size;
    (void)args;
    return 1;
}

int openrac_lib_sceSifSyncIop(void) {
    return 1;
} /* sceSifSyncIop */

int openrac_lib_sceSifRebootIop(gaddr image) {
    (void)image;
    return 1;
} /* sceSifRebootIop */

/* fileio: the game reads no asset this way (debug output and rom0: settings
 * only). Writes to the console's terminal go to the log. */
int openrac_lib_sceFsReset(void) {
    return 0;
} /* sceFsReset */

int openrac_lib_sceOpen(gaddr name, int flags, ...) { /* sceOpen */
    (void)flags;
    fprintf(stderr, "[game] sceOpen(\"%s\"): no files in the port\n", (const char*)G(name));
    return -1;
}

int openrac_lib_sceClose(int fd) {
    (void)fd;
    return 0;
} /* sceClose */

int openrac_lib_sceLseek(int fd, int offset, int whence) { /* sceLseek */
    (void)fd;
    (void)offset;
    (void)whence;
    return -1;
}

int openrac_lib_sceRead(int fd, gaddr buf, int size) { /* sceRead */
    (void)fd;
    (void)buf;
    (void)size;
    return -1;
}

int openrac_lib_sceWrite(int fd, gaddr buf, int size) { /* sceWrite */

    /* | fd == 2)|Only the terminal's standard output and error have a place to go: the log. */
    if (fd == 1 || fd == 2) {
        fprintf(stderr, "[game] %.*s", size, (const char*)G(buf));
        return size;
    }

    return -1;
}

/* The scf library: the console's system settings. */
int openrac_lib_sceScfGetLanguage(void) { /* sceScfGetLanguage */
    return openrac_game_language;
}

void openrac_lib_sceScfGetLocalTimefromRTC(
    gaddr clock
) { /* sceScfGetLocalTimefromRTC: the clock is local already */
    (void)clock;
}

/* SetGsCrt(interlace, mode, field): the display mode; the port shows the
 * game's frames in its window whatever the mode. */
void openrac_lib_SetGsCrt(int interlace, int mode, int field) {
    openrac_game_set_video_mode(interlace, mode, field);
} /* SetGsCrt */

/* GsPutIMR(mask): which GS events interrupt; the port has no GS interrupts,
 * but keeps the mask for GsGetIMR (0x70), which reads it back: before any
 * GsPutIMR the 0xFF00 (all masked) that the game's sceGsResetGraph puts at
 * boot and the console's kernel answers in the title. */
static uint64_t gs_imr = 0xFF00;

void openrac_lib_GsPutIMR(unsigned int mask) {
    gs_imr = mask;
} /* GsPutIMR */

unsigned long long openrac_lib_GsGetIMR(void) {
    return gs_imr;
} /* GsGetIMR */

/* ---- The other EE kernel services the game's libraries call ----
 *
 * Each is a system call stub in the program (addiu $v1, N; syscall; jr $ra).
 * Which service a number is comes from the open-source ps2sdk's table of EE
 * kernel calls (ee/kernel/include/syscallnr.h, AFL 2.0); the argument
 * layouts from its kernel.h and osd_config.h. Facts only: nothing of the
 * console's own kernel is reproduced. The port has one thread and no
 * interrupts, so what would wait for an event finds it has happened. */

/* Exit (KExit, 0x04): the program ends. Only the start-up code calls it,
 * when the memory map it sets up does not fit. */
void openrac_lib_Exit(int status) {
    fprintf(stderr, "[game] Exit(%d)\n", status);
    exit(status);
} /* Exit */

/* ExitThread (0x23): the calling thread ends. crt0 gives it to the main
 * thread as its return address; the port's one thread is the game, so the
 * program ends (the console's main never returns). */
void openrac_lib_ExitThread(void) {
    fprintf(stderr, "[game] ExitThread\n");
    exit(0);
} /* ExitThread */

/* SetAlarm (0xFC): the callback runs once `time` horizontal blanks have
 * passed, from the timer interrupt. The port has no interrupts and treats
 * every wait as already over: it runs the callback at once. */
static int next_alarm = 1;

int openrac_lib_SetAlarm(unsigned short time, gaddr callback, gaddr common) { /* SetAlarm */
    int id = next_alarm++;

    /* An alarm with no callback only takes an id. */
    if (callback != 0) {
        GFN(void (*)(int, unsigned short, gaddr), callback)(id, time, common);
    }

    return id;
}

/* ReferThreadStatus (0x30): the 0x30-byte status record of a thread
 * (status, entry, stack, stack size, gp, initial and current priority,
 * attributes, option, wait type, wait id, wake-up count). The port's one
 * thread is always running (status 1). */
int openrac_lib_ReferThreadStatus(int id, gaddr info) { /* ReferThreadStatus */
    uint32_t status[12] = {0};
    status[0] = 1; /* THS_RUN */
    status[5] = 1; /* initial priority */
    status[6] = 1; /* current priority */

    /* A null record pointer gets nothing written. */
    if (info != 0) {
        memcpy(G(info), status, sizeof status);
    }

    return id;
}

/* SleepThread (0x32), WakeupThread (0x33, and _iWakeupThread, -0x34),
 * SuspendThread (0x37): one thread, which the wake-up it waits for (an
 * alarm, above) has already reached. */
int openrac_lib_SleepThread(void) {
    return openrac_lib_GetThreadId();
} /* SleepThread */

int openrac_lib_WakeupThread(int id) {
    return id;
} /* WakeupThread */

int openrac_lib_SuspendThread(int id) {
    return id;
} /* SuspendThread */

/* EndOfHeap (0x3E): the top of the area sbrk may grow into. The game's stack
 * is outside its RAM in the port (GUEST_STACK_TOP), so the heap reaches the
 * RAM boundary, except for RAC1's expanded target-table and collision-grid reservations. */
gaddr openrac_lib_EndOfHeap(void) {
    uint32_t reserve = 0;

    /* With expanded RAM, Ratchet & Clank keeps its larger tables above the heap. */
    if (openrac_guest_ram_size > GUEST_RAM_SIZE && openrac_game.game != NULL
        && strcmp(openrac_game.game, "rac1") == 0) {
        reserve = OPENRAC_EXPANDED_RAC1_RESERVE;
    }

    return GUEST_RAM + openrac_guest_ram_size - reserve;
} /* EndOfHeap */

/* PollSema (0x45, and iPollSema): WaitSema without the wait: the semaphore's
 * id when its count was above zero (and is now one less), else negative. */
int openrac_lib_PollSema(int id) { /* PollSema */

    /* Only a taken semaphore with a count above zero can be polled down. */
    if (id >= 1 && id <= MAX_SEMAS && sema_used[id - 1] && semas[id - 1] > 0) {
        semas[id - 1]--;
        return id;
    }

    return -1;
}

/* ReferSemaStatus (0x47): the semaphore's 0x18-byte record (count, most, first count, threads waiting,
 * attributes, option) and its id, or negative for one nothing made. No thread ever waits here. */
int openrac_lib_ReferSemaStatus(int id, gaddr info) { /* ReferSemaStatus */

    /* The console refuses an id no CreateSema gave. */
    if (id < 1 || id > MAX_SEMAS || !sema_used[id - 1]) {
        return -1;
    }

    const int status[6] = {semas[id - 1], sema_limits[id - 1][0], sema_limits[id - 1][1]};
    memcpy(G(info), status, sizeof status);
    return id;
}

/* The system settings word (GetOsdConfigParam 0x4B, SetOsdConfigParam 0x4A):
 * bit 0 S/PDIF off, bits 1-2 screen type, 3 video output, 4 non-Japanese,
 * 5-12 PS1 driver, 13-15 version, 16-20 language, 21-31 time zone. Until the
 * game sets one, it says: version 1, the language of the port's settings
 * (the same numbering: 1 English, 2 French, ...), 4:3, no time-zone offset. */
static uint32_t osd_config;
static int osd_config_set;

/* Returns the settings word: the game's own once SetOsdConfigParam set one, else the default
 * above. */
static uint32_t osd_config_word(void) {
    /* Once the game set the word, it reads back what it set. */
    if (osd_config_set) {
        return osd_config;
    }

    return (1u << 4) | (1u << 13) | (((uint32_t)openrac_game_language & 31u) << 16);
}

void openrac_lib_SetOsdConfigParam(gaddr config) { /* SetOsdConfigParam */

    /* A null pointer sets nothing. */
    if (config != 0) {
        memcpy(&osd_config, G(config), 4);
        osd_config_set = 1;
    }
}

void openrac_lib_GetOsdConfigParam(gaddr config) { /* GetOsdConfigParam */

    /* A null pointer gets nothing written. */
    if (config != 0) {
        uint32_t word = osd_config_word();
        memcpy(G(config), &word, 4);
    }
}

/* GetOsdConfigParam2 (0x6F): `size` bytes of the extended settings from
 * `offset` (daylight saving, time and date formats): all zero, the
 * console's defaults (standard time, 24-hour clock, YYYYMMDD). */
void openrac_lib_GetOsdConfigParam2(gaddr config, int size, int offset) { /* GetOsdConfigParam2 */
    (void)offset;

    /* A null pointer or no bytes asked for gets nothing written. */
    if (config != 0 && size > 0) {
        memset(G(config), 0, openrac_guest_span(config, (size_t)size));
    }
}

/* The memory map (GetMemorySize 0x7F, _InitTLB 0x82, _SetTLBEntry 0x56):
 * the start-up code sizes RAM and maps the TLB from it. The port's guest
 * memory is 32 MB and has no TLB. */
int openrac_lib_GetMemorySize(void) {
    return (int)openrac_guest_ram_size;
} /* GetMemorySize */

int openrac_lib__InitTLB(void) {
    return 0;
} /* _InitTLB */

int openrac_lib__SetTLBEntry(
    unsigned int index, unsigned int mask, unsigned int hi, unsigned int lo0, unsigned int lo1
) { /* _SetTLBEntry */
    (void)mask;
    (void)hi;
    (void)lo0;
    (void)lo1;
    return (int)index;
}

/* Kernel patching (SetSyscall 0x74, GetEntryAddress 0x5B, Copy 0x5A,
 * FindAddress 0x83): the start-up code replaces kernel routines with its
 * own. The port has no kernel: the table of system calls is kept (so what is
 * read back is what was set), copies into kernel memory go nowhere, and a
 * search of kernel memory finds nothing (0). A copy whose both ends are in
 * the game's RAM is done. */
#define SYSCALLS 256
static gaddr syscall_table[SYSCALLS];

void openrac_lib_SetSyscall(int number, gaddr handler) { /* SetSyscall */
    syscall_table[(unsigned int)number % SYSCALLS] = handler;
}

gaddr openrac_lib_GetEntryAddress(int number) { /* GetEntryAddress */
    return syscall_table[(unsigned int)number % SYSCALLS];
}

int openrac_lib_Copy(gaddr dest, gaddr src, int size) { /* Copy */

    /* Only a copy wholly inside the game's RAM is done; kernel memory is not there. */
    if (size > 0 && dest < openrac_guest_ram_size && (uint32_t)size <= openrac_guest_ram_size - dest
        && src < openrac_guest_ram_size && (uint32_t)size <= openrac_guest_ram_size - src) {
        memmove(G(dest), G(src), (size_t)size);
    }

    return 0;
}

/* System call -0x5A: Copy's number in the form for interrupt handlers, which
 * the console's kernel does not implement: a call made on the console copies
 * nothing and answers 0. */
int openrac_lib_iCopy(gaddr dest, gaddr src, int size) { /* iCopy */
    (void)dest;
    (void)src;
    (void)size;
    return 0;
}

gaddr openrac_lib_FindAddress(gaddr start, gaddr end, gaddr value) { /* FindAddress */
    (void)start;
    (void)end;
    (void)value;
    return 0;
}

/* SetVSyncFlag (0x73): at the next vertical blank the kernel stores 1 in
 * *flag and the GS's status register in *csr (64 bits). The game spins on
 * the flag; in the port the blank has come: both are stored now. */
void openrac_lib_SetVSyncFlag(gaddr flag, gaddr csr) { /* SetVSyncFlag */
    uint32_t one = 1;
    uint64_t status = 0;

    /* The status register is written only when the game asked for it. */
    if (csr != 0) {
        memcpy(G(csr), &status, 8);
    }

    /* The flag the game spins on is set, as the blank has come. */
    if (flag != 0) {
        memcpy(G(flag), &one, 4);
    }
}

/* The SIF (sceSifStopDma 0x6B, sceSifSetDChain 0x78, sceSifSetReg 0x79,
 * sceSifGetReg 0x7A): the link to the IOP, which the port does not have.
 * Its registers keep what is written; the IOP's status flags (register 4)
 * always read as up and its command system ready (0x10000, 0x20000), so a
 * wait for the IOP ends at once. */
#define SIF_REGS 8
static int sif_reg[SIF_REGS], sif_sysreg[SIF_REGS];

void openrac_lib_sceSifStopDma(void) {} /* sceSifStopDma */

void openrac_lib_sceSifSetDChain(void) {} /* sceSifSetDChain */

int openrac_lib_sceSifSetReg(unsigned int reg, int value) { /* sceSifSetReg */
    int* file = (reg & 0x80000000u) ? sif_sysreg : sif_reg;
    unsigned int i = reg & 0x7FFFFFFFu;

    /* A register past the eight kept is not stored; 0 is returned as its old value. */
    if (i < SIF_REGS) {
        int old = file[i];
        file[i] = value;
        return old;
    }

    return 0;
}

int openrac_lib_sceSifGetReg(unsigned int reg) { /* sceSifGetReg */
    const int* file = (reg & 0x80000000u) ? sif_sysreg : sif_reg;
    unsigned int i = reg & 0x7FFFFFFFu;

    /* A register past the eight kept reads as 0. */
    if (i >= SIF_REGS) {
        return 0;
    }

    /* Register 4 reads with the IOP up and its command system ready, so waits for the IOP end. */
    if (!(reg & 0x80000000u) && i == 4) {
        return file[i] | 0x30000;
    }

    return file[i];
}

/* Deci2Call (0x7C): the development kit's debug link. Function 16 (kputs)
 * writes a string to the console's terminal, which goes to the log; the
 * others (open, close, send, poll, ...) fail, as on a console without the
 * link. */
int openrac_lib_Deci2Call(int function, gaddr args) { /* Deci2Call */

    /* Only kputs has somewhere to go; the rest fail as without the debug link. */
    if (function == 16 && args != 0) {
        uint32_t text;
        memcpy(&text, G(args), 4);

        /* A null string writes nothing. */
        if (text != 0) {
            fprintf(stderr, "[game] %s", (const char*)G(text));
        }

        return 0;
    }

    return -1;
}

/* Guest RAM and its aliases share native storage; no separate PS2 data cache. */
void openrac_lib_SyncDCache(gaddr start, gaddr end) {
    (void)start;
    (void)end;
}

void openrac_lib_InvalidDCache(gaddr start, gaddr end) {
    openrac_lib_SyncDCache(start, end);
}

/* ---- The system calls the game's libkernel has and nothing in the game makes ----
 *
 * klib.o comes whole: every stub of the object is in the program, called or
 * not. The ones below have no caller (no jal, j or address of them in any
 * program). The port answers them as the console's kernel answered calls
 * made on the retail code in an emulator, with arguments of the kinds the
 * calls the game does make get, where that answer is the port's too, and
 * otherwise as a port without a kernel can. Numbers and argument layouts
 * from the open-source ps2sdk's syscallnr.h and kernel.h, as above. */

/* System call 0 (no service in the table). On the console the call did not
 * come back to the game within 600 frames; the port has no kernel and
 * answers 0. */
int openrac_lib_RFU000(void) {
    return 0;
} /* RFU000 */

/* ResumeT3IntrDispatch (0x08): the kernel's own resumption of a timer
 * interrupt's dispatch; the port takes no interrupts. */
void openrac_lib_ResumeT3IntrDispatch(int id) {
    (void)id;
} /* ResumeT3IntrDispatch */

/* Interrupt2Iop (0x0C): raises an interrupt on the IOP, which the port does
 * not have; the console answers 0. */
int openrac_lib_Interrupt2Iop(int cause) {
    (void)cause;
    return 0;
} /* Interrupt2Iop */

/* ReleaseAlarm (0xFE; the game's stub makes it in the interrupt form, -0xFE):
 * an alarm the port has already run (SetAlarm runs its callback at once) is
 * no longer pending; the console answers 0 for an alarm it does not have. */
int openrac_lib_ReleaseAlarm(int id) {
    (void)id;
    return 0;
} /* ReleaseAlarm */

/* ReleaseWaitThread (0x2D, iReleaseWaitThread -0x2E): no thread of the port
 * ever waits, so there is no wait to release: -1, as the console answers for
 * a thread it does not have. */
int openrac_lib_ReleaseWaitThread(int id) {
    (void)id;
    return -1;
} /* ReleaseWaitThread */

/* CancelWakeupThread (0x35, iCancelWakeupThread -0x36): the number of
 * wake-ups the thread had pending, which it gives up: none in the port (a
 * wake-up reaches its thread at once); the console answers 0 for a thread it
 * does not have, too. */
int openrac_lib_CancelWakeupThread(int id) {
    (void)id;
    return 0;
} /* CancelWakeupThread */

/* ResumeThread (0x39, iResumeThread -0x3A): the thread's id, or -1 for a
 * thread the port does not have (as the console). */
int openrac_lib_ResumeThread(int id) {
    return known_thread(id) ? id : -1;
} /* ResumeThread */

/* SetGsHParam (0x4E): the console's horizontal display parameters (its
 * OSD screen position); the port places the picture itself. */
void openrac_lib_SetGsHParam(gaddr a, gaddr b, gaddr c, gaddr d) {
    (void)a;
    (void)b;
    (void)c;
    (void)d;
} /* SetGsHParam */

/* SetEventFlag (0x52): event flags, which this kernel reserves; the console
 * answers 0. */
int openrac_lib_SetEventFlag(int flag, unsigned int bits) {
    (void)flag;
    (void)bits;
    return 0;
} /* SetEventFlag */

/* DisableIntcHandler (0x5D) and DisableDmacHandler (0x5F): switch one
 * handler of a cause or channel off. The port calls every handler it has at
 * its set points; the console answers with the cause or channel. */
int openrac_lib_DisableIntcHandler(int cause, int id) {
    (void)id;
    return cause;
} /* DisableIntcHandler */

int openrac_lib_DisableDmacHandler(int channel, int id) {
    (void)id;
    return channel;
} /* DisableDmacHandler */

/* DisableCache (0x62): nothing to switch off (EnableCache, above). */
int openrac_lib_DisableCache(int which) {
    (void)which;
    return 0;
} /* DisableCache */

/* GetCop0 (0x63, iGetCop0 -0x67): a register of the EE's system control
 * coprocessor. The port has none; register 15 (PRId) says what processor
 * this is, which the console answers as 0x2E20 (implementation 0x2E, the
 * R5900, revision 0x20). */
unsigned int openrac_lib_GetCop0(int reg) {
    return reg == 15 ? 0x2E20u : 0u;
} /* GetCop0 */

/* SetCPUTimerHandler (0x6C) and SetPgifHandler (0x72): handlers for the
 * COP0 timer and the PS1 mode's interface, which the port has neither of. */
void openrac_lib_SetCPUTimerHandler(gaddr handler) {
    (void)handler;
} /* SetCPUTimerHandler */

void openrac_lib_SetPgifHandler(gaddr handler) {
    (void)handler;
} /* SetPgifHandler */

/* _ExecOSD (0x7B): back to the console's browser; the program ends. */
void openrac_lib__ExecOSD(int argc, gaddr argv) {
    (void)argc;
    (void)argv;
    fprintf(stderr, "[game] ExecOSD\n");
    exit(0);
} /* _ExecOSD */

#if defined(__cplusplus)
}
#endif

/* LoadExecPS2 ended the program: the next starts with no handler, semaphore, thread, RPC client or
 * system call of its own (game_host.h). */
void openrac_game_kernel_reset(void) {
    memset(intc, 0, sizeof intc);
    memset(dmac, 0, sizeof dmac);
    vsync_callback = 0;
    memset(semas, 0, sizeof semas);
    memset(sema_used, 0, sizeof sema_used);
    memset(rpc_client, 0, sizeof rpc_client);
    memset(rpc_server, 0, sizeof rpc_server);
    memset(syscall_table, 0, sizeof syscall_table);
    memset(sif_reg, 0, sizeof sif_reg);
    memset(sif_sysreg, 0, sizeof sif_sysreg);
    next_thread = 2;
}
