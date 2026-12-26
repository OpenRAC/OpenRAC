/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The console's threads for Size Matters (NTSC-U). The game reads its files, loads a level and runs it
 * in threads of their own beside the main loop, which the shared kernel (common/lib/kernel.c) does not
 * run: there the games have one thread.
 *
 * One thread runs at a time, all of them on the host thread that called rac5_threads_run, each with a
 * host stack and a game stack of its own. A thread runs until it waits (WaitSema, SleepThread,
 * DelayThread, the vertical blank) or makes a thread of a higher priority ready, as on the console's one
 * processor; a lower number is the higher priority. The interrupts that would stop a thread in the
 * middle are not there: a loop that polls memory with no wait in it does not end.
 *
 * The scheduler has the host's own stack (`kernel`). When no thread can run, it moves the clock on to
 * the next thing that is due: the end of a DelayThread, or the vertical blank, which ends the port's
 * frame and runs the game's handlers. The clock stands still while a thread computes, so a run is the
 * same each time. */
#if defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#define _XOPEN_SOURCE 700
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <ucontext.h>
#endif

#include "game_protos.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/host_env.h"
#include "threads.h"

/* The threads at once, the main one included, and the semaphores. */
#define MAX_THREADS 12
#define MAX_SEMAS 64
/* Each thread's host stack. */
#define HOST_STACK_BYTES (4u * 1024 * 1024)
/* The game stacks of the threads the game makes: slots at the bottom of the port's stack region, the
 * main thread keeps the rest above them. The game's own stack buffers are not used: the port checks
 * every frame against that region. */
#define GUEST_SLOT_BYTES 0x12000u
/* The last words of a slot: a thread that ran past its stack has written over them. */
#define GUEST_SLOT_MARK 0x5AC35AC3u
/* One field of the 59.94 Hz picture, in microseconds. */
#define FIELD_MICROSECONDS 16683u

/* The states ReferThreadStatus gives (THS_...). */
enum {
    STATE_FREE = 0,
    STATE_RUN = 0x01,
    STATE_READY = 0x02,
    STATE_WAIT = 0x04,
    STATE_SUSPEND = 0x08,
    STATE_DORMANT = 0x10,
};

/* What a waiting thread waits for. The first three are the console's numbers (TSW_...). */
enum {
    WAIT_NONE = 0,
    WAIT_SLEEP = 1,
    WAIT_SEMA = 2,
    WAIT_DELAY = 3,
    WAIT_FIELD = 4
};

/* A thread. Its id is its index in `threads`. */
typedef struct {
    int state;      /* STATE_..., STATE_SUSPEND added to STATE_READY or STATE_WAIT */
    int waits;      /* WAIT_... */
    int sema;       /* the semaphore of WAIT_SEMA */
    int answer;     /* what the wait that ended returns: 0, or -1 when its semaphore went away */
    uint64_t until; /* the clock's value that ends WAIT_DELAY, the field that ends WAIT_FIELD */
    uint64_t order; /* the place in line among threads of one priority: the lowest runs first */
    int first_priority; /* as CreateThread got it */
    int priority;       /* now */
    int wakeups;        /* WakeupThread calls that came before their SleepThread */
    int leaves;         /* ExitDeleteThread: the scheduler deletes the thread */
    gaddr entry;        /* the game's function; 0 for the main thread */
    gaddr argument;     /* its argument */
    gaddr stack;        /* the game's own stack buffer and its size, for ReferThreadStatus */
    int stack_size;
    gaddr gp;
    gaddr guest_sp;   /* openrac_guest_sp while another thread runs */
    void* host_stack; /* the host stack, or the fiber on Windows */
#if !defined(_WIN32)
    ucontext_t context;
#endif
} thread;

/* A semaphore. Its id is its index + 1. */
typedef struct {
    int used;
    int count;
} sema;

static thread threads[MAX_THREADS];
static sema semas[MAX_SEMAS];
/* The thread that runs, 0 while the scheduler or a handler it calls does. */
static int current;
/* The last place in line given at the back, and at the front. */
static uint64_t line_back = 1u << 30, line_front = 1u << 30;
/* The clock, in microseconds, the next vertical blank on it, and the vertical blanks so far. */
static uint64_t now, next_field = FIELD_MICROSECONDS, fields;
/* What the last vertical blank returned: the field of the picture. */
static int last_field;
/* The game's start, which the main thread runs, and its result. */
static int (*main_function)(void);
static int main_result;

/* OPENRAC_TRACE_THREADS: every start, end and change of thread on stderr. */
static int trace(void) {
    static int on = -1;

    /* Read once. */
    if (on < 0) {
        on = openrac_env_string("OPENRAC_TRACE_THREADS") != NULL;
    }

    return on;
}

/* ---- The host's side: a stack each, and the change from one to another ---- */

#if defined(_WIN32)
static void* kernel;

static void to_kernel(int id) {
    (void)id;
    SwitchToFiber(kernel);
}

static void to_thread(int id) {
    SwitchToFiber(threads[id].host_stack);
}

static void thread_body(void);

static void CALLBACK fiber_body(void* unused) {
    (void)unused;
    thread_body();
}

static int make_stack(int id) {
    threads[id].host_stack = CreateFiberEx(0, HOST_STACK_BYTES, 0, fiber_body, NULL);
    return threads[id].host_stack != NULL;
}

static void free_stack(int id) {
    /* A thread that never started has none. */
    if (threads[id].host_stack != NULL) {
        DeleteFiber(threads[id].host_stack);
        threads[id].host_stack = NULL;
    }
}
#else
static ucontext_t kernel;

static void to_kernel(int id) {
    swapcontext(&threads[id].context, &kernel);
}

static void to_thread(int id) {
    swapcontext(&kernel, &threads[id].context);
}

static void thread_body(void);

static int make_stack(int id) {
    thread* t = &threads[id];

    t->host_stack = malloc(HOST_STACK_BYTES);

    /* No memory: the thread does not start. */
    if (t->host_stack == NULL || getcontext(&t->context) != 0) {
        free(t->host_stack);
        t->host_stack = NULL;
        return 0;
    }

    t->context.uc_stack.ss_sp = t->host_stack;
    t->context.uc_stack.ss_size = HOST_STACK_BYTES;
    t->context.uc_link = NULL;
    makecontext(&t->context, thread_body, 0);

    return 1;
}

static void free_stack(int id) {
    free(threads[id].host_stack);
    threads[id].host_stack = NULL;
}
#endif

/* ---- The scheduler ---- */

/* The game stack slot of thread `id`: its lowest address. The main thread has none. */
static gaddr guest_slot(int id) {
    return GUEST_STACK_BOTTOM + (gaddr)(id - 2) * GUEST_SLOT_BYTES;
}

/* The running thread gives up the processor; it goes on here once the scheduler takes it again. */
static void leave(void) {
    const int id = current;

    threads[id].guest_sp = openrac_guest_sp;
    to_kernel(id);
}

/* The running thread waits. Returns the wait's answer once it ends. */
static int wait_for(int what, uint64_t until, int sema_id) {
    thread* t = &threads[current];

    t->state = STATE_WAIT;
    t->waits = what;
    t->until = until;
    t->sema = sema_id;
    t->answer = 0;
    leave();

    return t->answer;
}

/* Thread `id` can run again: at the back of its priority's line. */
static void make_ready(int id, int answer) {
    thread* t = &threads[id];

    t->answer = answer;
    t->waits = WAIT_NONE;
    t->state = STATE_READY | (t->state & STATE_SUSPEND);
    t->order = ++line_back;
}

/* The ready thread that is next, 0 when there is none. */
static int next_thread(void) {
    int best = 0;

    for (int id = 1; id < MAX_THREADS; id++) {
        const thread* t = &threads[id];

        /* Only a ready thread, and not a suspended one. */
        if (t->state != STATE_READY) {
            continue;
        }

        /* The higher priority first, then the one that waited longer. */
        if (best == 0 || t->priority < threads[best].priority
            || (t->priority == threads[best].priority && t->order < threads[best].order)) {
            best = id;
        }
    }

    return best;
}

/* After a call that made a thread ready: the running one gives way to a higher priority. It keeps its
 * place at the head of its own line. A handler of the vertical blank changes nothing here: the
 * scheduler chooses when it returns. */
static void give_way(void) {
    /* No thread runs: a handler called. */
    if (current == 0) {
        return;
    }

    const int next = next_thread();

    /* Only a higher priority takes over. */
    if (next != 0 && threads[next].priority < threads[current].priority) {
        threads[current].state = STATE_READY;
        threads[current].order = --line_front;
        leave();
    }
}

/* Every thread whose delay is over can run again. */
static void end_delays(void) {
    for (int id = 1; id < MAX_THREADS; id++) {
        /* A suspended thread's wait ends as well. */
        if ((threads[id].state & STATE_WAIT) && threads[id].waits == WAIT_DELAY
            && threads[id].until <= now) {
            make_ready(id, 0);
        }
    }
}

/* No thread can run: the clock goes to the next delay's end or to the vertical blank. */
static void idle(void) {
    uint64_t due = next_field;

    /* The first delay that ends. */
    for (int id = 1; id < MAX_THREADS; id++) {
        if ((threads[id].state & STATE_WAIT) && threads[id].waits == WAIT_DELAY
            && threads[id].until < due) {
            due = threads[id].until;
        }
    }

    now = due;

    /* The vertical blank: the port's frame ends, and the game's handlers run. */
    if (now >= next_field) {
        next_field += FIELD_MICROSECONDS;
        fields++;
        openrac_guest_sp = GUEST_STACK_BOTTOM + (MAX_THREADS - 1) * GUEST_SLOT_BYTES;
        last_field = openrac_game_vsync();
        openrac_game_run_vsync_handlers();
        openrac_game_tick_boundary();

        for (int id = 1; id < MAX_THREADS; id++) {
            if ((threads[id].state & STATE_WAIT) && threads[id].waits == WAIT_FIELD
                && threads[id].until <= fields) {
                make_ready(id, 0);
            }
        }
    }

    end_delays();
}

static void end_thread(void);

/* A thread's first step: the game's function, then the end of the thread. */
static void thread_body(void) {
    thread* t = &threads[current];

    /* The main thread runs the port's start of the game. */
    if (t->entry == 0) {
        main_result = main_function();
    } else {
        GFN(void (*)(gaddr), t->entry)(t->argument);
    }

    end_thread();
}

uint64_t rac5_threads_clock(void) {
    return now;
}

int rac5_threads_run(int (*start)(void)) {
    main_function = start;
    threads[1].state = STATE_READY;
    threads[1].order = ++line_back;
    /* The console starts the main thread at priority 1 (assumed); the game sets its own soon. */
    threads[1].priority = threads[1].first_priority = 1;
    threads[1].guest_sp = GUEST_STACK_TOP;

    /* Without a stack for the main thread there is no game. */
    if (!make_stack(1)) {
        openrac_game_crash("no memory for the main thread's stack");
    }

#if defined(_WIN32)
    kernel = GetCurrentFiber();

    /* The program may run on a plain thread. */
    if (kernel == NULL || kernel == (void*)0x1E00) {
        kernel = ConvertThreadToFiber(NULL);
    }
#endif

    /* Until the main thread ends. */
    while (threads[1].state != STATE_DORMANT) {
        const int id = next_thread();

        /* Nothing to run: time goes on. */
        if (id == 0) {
            idle();
            continue;
        }

        thread* t = &threads[id];

        /* Trace level 2: every change. */
        if (trace() > 1) {
            fprintf(stderr, "[threads] %llu us: thread %d runs\n", (unsigned long long)now, id);
        }

        t->state = STATE_RUN;
        current = id;
        openrac_guest_sp = t->guest_sp;
        to_thread(id);
        current = 0;

        /* The slot's lowest word is the first that a stack too small would lose. */
        if (id != 1 && GREF(uint32_t, guest_slot(id)) != GUEST_SLOT_MARK) {
            openrac_game_crash("a thread of the game ran past its stack");
        }

        /* A thread that ended gives its host stack back; one that deleted itself is gone. */
        if (t->state == STATE_DORMANT && id != 1) {
            free_stack(id);
            /* ExitDeleteThread. */
            if (t->leaves) {
                memset(t, 0, sizeof *t);
            }
        }
    }

    return main_result;
}

/* ---- The game's calls: threads ---- */

/* Whether `id` is a thread that exists. 0 means the caller. */
static int known(int* id) {
    /* The caller's own. */
    if (*id == 0) {
        *id = current;
    }

    return *id >= 1 && *id < MAX_THREADS && threads[*id].state != STATE_FREE;
}

/* CreateThread: from {status, entry, stack, stack size, gp, priority, ...}. Its id, or -1. */
int game_CreateThread(gaddr parameters) {
    for (int id = 2; id < MAX_THREADS; id++) {
        thread* t = &threads[id];

        /* The first free place. */
        if (t->state == STATE_FREE) {
            memset(t, 0, sizeof *t);
            t->state = STATE_DORMANT;
            t->entry = GREF(gaddr, parameters + 4);
            t->stack = GREF(gaddr, parameters + 8);
            t->stack_size = GREF(int, parameters + 0xC);
            t->gp = GREF(gaddr, parameters + 0x10);
            t->priority = t->first_priority = GREF(int, parameters + 0x14);

            return id;
        }
    }

    return -1;
}

/* StartThread: a dormant thread starts with `argument`. Its id, or -1. */
int game_StartThread(int id, gaddr argument) {
    /* Only a dormant thread starts. */
    if (!known(&id) || threads[id].state != STATE_DORMANT || !make_stack(id)) {
        return -1;
    }

    thread* t = &threads[id];

    t->argument = argument;
    t->priority = t->first_priority;
    t->wakeups = 0;
    GREF(uint32_t, guest_slot(id)) = GUEST_SLOT_MARK;
    t->guest_sp = guest_slot(id) + GUEST_SLOT_BYTES;
    make_ready(id, 0);

    /* Trace level 1. */
    if (trace() > 0) {
        fprintf(
            stderr,
            "[threads] thread %d starts at 0x%08x with 0x%08x, priority %d\n",
            id,
            t->entry,
            argument,
            t->priority
        );
    }

    give_way();

    return id;
}

/* _StartThread: the system call behind it. */
int game__StartThread(int id, gaddr argument) {
    return game_StartThread(id, argument);
}

/* The running thread ends and can be started again. */
static void end_thread(void) {
    /* Trace level 1. */
    if (trace() > 0) {
        fprintf(stderr, "[threads] thread %d ends\n", current);
    }

    threads[current].state = STATE_DORMANT;
    leave();
}

/* ExitDeleteThread: the running thread ends and is gone. */
void game_ExitDeleteThread(void) {
    threads[current].leaves = 1;
    end_thread();
}

/* TerminateThread: another thread ends where it is. Its id, or -1. */
int game_TerminateThread(int id) {
    /* Not the caller, and not a thread that has ended. */
    if (!known(&id) || id == current || threads[id].state == STATE_DORMANT) {
        return -1;
    }

    threads[id].state = STATE_DORMANT;
    threads[id].waits = WAIT_NONE;
    free_stack(id);

    return id;
}

/* DeleteThread: a dormant thread is gone. Its id, or -1. */
int game_DeleteThread(int id) {
    /* Only a dormant thread. */
    if (!known(&id) || threads[id].state != STATE_DORMANT) {
        return -1;
    }

    memset(&threads[id], 0, sizeof threads[id]);

    return id;
}

/* ChangeThreadPriority: returns the priority before, or -1. */
int game_ChangeThreadPriority(int id, int priority) {
    /* A thread that has ended has no priority to change. */
    if (!known(&id) || threads[id].state == STATE_DORMANT) {
        return -1;
    }

    const int before = threads[id].priority;

    threads[id].priority = priority;
    threads[id].order = ++line_back;
    give_way();

    return before;
}

/* RotateThreadReadyQueue: the first thread of `priority` goes to the end of its line. */
int game_RotateThreadReadyQueue(int priority) {
    /* The caller is the first of its own line. */
    if (current != 0 && threads[current].priority == priority) {
        threads[current].state = STATE_READY;
        threads[current].order = ++line_back;
        leave();

        return priority;
    }

    int first = 0;

    /* The first of another line. */
    for (int id = 1; id < MAX_THREADS; id++) {
        if (threads[id].state == STATE_READY && threads[id].priority == priority
            && (first == 0 || threads[id].order < threads[first].order)) {
            first = id;
        }
    }

    /* The line may be empty. */
    if (first != 0) {
        threads[first].order = ++line_back;
    }

    return priority;
}

/* GetThreadId */
int game_GetThreadId(void) {
    return current;
}

/* ReferThreadStatus: the state of thread `id`, and its record of 0x30 bytes in `info`. */
int game_ReferThreadStatus(int id, gaddr info) {
    /* A thread that is not there. */
    if (!known(&id)) {
        return -1;
    }

    const thread* t = &threads[id];

    /* The caller may want the state only. */
    if (info != 0) {
        const uint32_t record[12] = {
            (uint32_t)t->state,
            t->entry,
            t->stack,
            (uint32_t)t->stack_size,
            t->gp,
            (uint32_t)t->first_priority,
            (uint32_t)t->priority,
            0,
            0,
            (uint32_t)(t->waits == WAIT_SEMA ? 2 : t->waits != WAIT_NONE),
            (uint32_t)t->sema,
            (uint32_t)t->wakeups,
        };
        memcpy(G(info), record, sizeof record);
    }

    return t->state;
}

/* SleepThread: waits for a WakeupThread, or takes one that came before. */
int game_SleepThread(void) {
    const int id = current;

    /* One is left over. */
    if (threads[id].wakeups > 0) {
        threads[id].wakeups--;
        return id;
    }

    return wait_for(WAIT_SLEEP, 0, 0) < 0 ? -1 : id;
}

/* WakeupThread: ends a SleepThread, or is kept for the next one. */
int game_WakeupThread(int id) {
    /* Not the caller, and not a thread that has ended. */
    if (id == 0 || !known(&id) || id == current || threads[id].state == STATE_DORMANT) {
        return -1;
    }

    /* A thread that does not sleep keeps it. */
    if ((threads[id].state & STATE_WAIT) && threads[id].waits == WAIT_SLEEP) {
        make_ready(id, 0);
        give_way();
    } else {
        threads[id].wakeups++;
    }

    return id;
}

/* iWakeupThread: the same from a handler. */
int game_iWakeupThread(int id) {
    return game_WakeupThread(id);
}

/* SuspendThread: thread `id` stops until ResumeThread, which this program does not have. */
int game_SuspendThread(int id) {
    /* Not the caller, and not a thread that has ended or is stopped already. */
    if (!known(&id) || id == current || threads[id].state == STATE_DORMANT
        || (threads[id].state & STATE_SUSPEND)) {
        return -1;
    }

    threads[id].state |= STATE_SUSPEND;

    return id;
}

/* DelayThread: waits `microseconds` of the scheduler's clock. */
int game_DelayThread(int microseconds) {
    /* A handler cannot wait. */
    if (current == 0) {
        return -1;
    }

    wait_for(WAIT_DELAY, now + (microseconds > 0 ? (uint64_t)microseconds : 0u), 0);

    return 0;
}

/* ---- The game's calls: semaphores ---- */

/* CreateSema: from {count, most, first count, ...}. Its id, or -1. */
int game_CreateSema(gaddr parameters) {
    for (int i = 0; i < MAX_SEMAS; i++) {
        /* The first free place. */
        if (!semas[i].used) {
            semas[i] = (sema){1, GREF(int, parameters + 8)};
            return i + 1;
        }
    }

    return -1;
}

/* Whether `id` is a semaphore that exists. */
static int known_sema(int id) {
    return id >= 1 && id <= MAX_SEMAS && semas[id - 1].used;
}

/* The thread that has waited longest for semaphore `id`, 0 for none. */
static int first_waiting(int id) {
    int first = 0;

    for (int i = 1; i < MAX_THREADS; i++) {
        if ((threads[i].state & STATE_WAIT) && threads[i].waits == WAIT_SEMA
            && threads[i].sema == id && (first == 0 || threads[i].order < threads[first].order)) {
            first = i;
        }
    }

    return first;
}

/* DeleteSema: the threads that wait for it go on with -1. */
int game_DeleteSema(int id) {
    /* A semaphore that is not there. */
    if (!known_sema(id)) {
        return -1;
    }

    semas[id - 1].used = 0;

    /* Each one that waited. */
    for (int waiting = first_waiting(id); waiting != 0; waiting = first_waiting(id)) {
        make_ready(waiting, -1);
    }

    give_way();

    return id;
}

/* SignalSema: the thread that waited longest goes on, or the count goes up. */
int game_SignalSema(int id) {
    /* A semaphore that is not there. */
    if (!known_sema(id)) {
        return -1;
    }

    const int waiting = first_waiting(id);

    /* The signal goes to a thread or into the count, not both. */
    if (waiting != 0) {
        make_ready(waiting, 0);
        give_way();
    } else {
        semas[id - 1].count++;
    }

    return id;
}

/* iSignalSema: the same from a handler. */
int game_iSignalSema(int id) {
    return game_SignalSema(id);
}

/* WaitSema: takes one off the count, or waits for a signal. The id, or -1. */
int game_WaitSema(int id) {
    /* A semaphore that is not there. */
    if (!known_sema(id)) {
        return -1;
    }

    /* A count is left. */
    if (semas[id - 1].count > 0) {
        semas[id - 1].count--;
        return id;
    }

    /* A handler cannot wait. */
    if (current == 0) {
        return -1;
    }

    /* The place in line is the time the wait began. */
    threads[current].order = ++line_back;

    return wait_for(WAIT_SEMA, 0, id) < 0 ? -1 : id;
}

/* PollSema: WaitSema that does not wait. The id, or -1 when the count is 0. */
int game_PollSema(int id) {
    /* Nothing to take. */
    if (!known_sema(id) || semas[id - 1].count <= 0) {
        return -1;
    }

    semas[id - 1].count--;

    return id;
}

/* ---- The game's calls: the picture ---- */

/* sceGsSyncV: waits for the next vertical blank. Returns the field that begins. */
int game_sceGsSyncV(int mode) {
    (void)mode;

    /* A handler cannot wait. */
    if (current != 0) {
        wait_for(WAIT_FIELD, fields + 1, 0);
    }

    return last_field;
}

/* sceDisplayWaitVblankStart: retail polls its counter of vertical blanks every millisecond. */
void game_sceDisplayWaitVblankStart__Fv(void) {
    game_sceGsSyncV(0);
}
