/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Asks a game server for its status over TLS (docs/MP_PROTOCOL.md, "Server status"). */
#include "mp_status.h"

#include <stdio.h>
#include <stdlib.h>

#include "mp_net_internal.h"

#ifndef _WIN32
#include <pthread.h>
#endif

#define CONNECT_MS 1500
#define ANSWER_MS 4000

/* Who is through with a question. The second one to say so frees it. */
enum {
    ASKING,
    DONE,
    DROPPED
};

/* Sends the question and reads one frame. A short read keeps its prefix until the next poll. The
 * time measured is that of the question alone, after the handshake. */
static int read_reply(openrac_transport* stream, mp_status_job* job) {
    const uint8_t request[] = {0, 0, 0, 2, PACKET_STATUS, (uint8_t)job->version};
    const int64_t deadline = mp_net_host_ms() + ANSWER_MS;
    uint8_t head[4];
    size_t written = 0, have = 0, size = 0;
    int64_t sent = 0;

    while (mp_net_host_ms() < deadline) {
        int n;

        if (written < sizeof request) {
            n = openrac_transport_write(stream, request + written, sizeof request - written);

            if (n > 0) {
                written += (size_t)n;
                sent = mp_net_host_ms();
                continue;
            }
        } else if (have < sizeof head) {
            n = openrac_transport_read(stream, head + have, sizeof head - have);

            if (n > 0) {
                have += (size_t)n;

                if (have < sizeof head) {
                    continue;
                }

                reader length = {head, sizeof head};
                const int32_t bytes = mp_net_rd_i32(&length);

                if (bytes < 2 || bytes > (int32_t)sizeof job->reply) {
                    return 0;
                }

                size = (size_t)bytes;
                continue;
            }
        } else {
            const size_t at = have - sizeof head;

            n = openrac_transport_read(stream, job->reply + at, size - at);

            if (n > 0) {
                have += (size_t)n;

                if (at + (size_t)n < size) {
                    continue;
                }

                job->ping = (int)(mp_net_host_ms() - sent);
                return openrac_transport_secure(stream) ? (int)size : 0;
            }
        }

        if (!n) {
            return 0;
        }
#ifdef _WIN32
        Sleep(2);
#else
        nanosleep(&(struct timespec){.tv_nsec = 2000000}, NULL);
#endif
    }

    return 0;
}

#ifdef _WIN32
static DWORD WINAPI status_worker(void* argument) {
#else
static void* status_worker(void* argument) {
#endif
    mp_status_job* job = argument;
    openrac_ticket* ticket = NULL;
    char port[16];

    snprintf(port, sizeof port, "%d", job->port);

    openrac_transport* stream =
        openrac_transport_connect(job->host, port, CONNECT_MS, NULL, &ticket);

    if (stream) {
        if (job->key[0]) {
            openrac_transport_expect_key(stream, job->key);
        }

        job->size = read_reply(stream, job);

        const char* key = job->size ? openrac_transport_peer_key(stream) : NULL;

        if (key) {
            snprintf(job->key, sizeof job->key, "%s", key);
        } else {
            job->size = 0;
        }

        openrac_transport_close(stream);
        openrac_transport_forget(&ticket);
    }

    if (atomic_exchange(&job->state, DONE) == DROPPED) {
        free(job);
    }

    return 0;
}

static int start(mp_status_job* job) {
#ifdef _WIN32
    HANDLE thread = CreateThread(NULL, 0, status_worker, job, 0, NULL);

    if (!thread) {
        return 0;
    }

    CloseHandle(thread);
#else
    pthread_t thread;

    if (pthread_create(&thread, NULL, status_worker, job)) {
        return 0;
    }

    pthread_detach(thread);
#endif

    return 1;
}

mp_status_job* mp_status_ask(const char* host, int port, const char* key, int version) {
    mp_status_job* job = calloc(1, sizeof *job);

    if (job == NULL) {
        return NULL;
    }

    job->port = port;
    job->version = version;
    job->ping = -1;
    snprintf(job->host, sizeof job->host, "%s", host);
    snprintf(job->key, sizeof job->key, "%s", key);

    if (!start(job)) {
        free(job);
        return NULL;
    }

    return job;
}

int mp_status_done(mp_status_job* job) {
    return atomic_load(&job->state) == DONE;
}

void mp_status_drop(mp_status_job* job) {
    if (job != NULL && atomic_exchange(&job->state, DROPPED) == DONE) {
        free(job);
    }
}
