/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The hero's colour pulse, flash and joint effects (rac1-pal/hand/level_hero_effects.c,
 * func_L00_00205FF0). The expected colours and values are worked out from the game's code by hand.
 */
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game/rac1-pal/hand/level_hero_effects.c"
/* Stops the program with the line and the condition when the condition is false. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
/* Checks that two floats agree to within float rounding. */
#define NEAR(a, b) CHECK(fabsf((a) - (b)) < 0.00001f)

/* The game's globals the hand C reads, defined here for the test. */
unsigned char hero_fx_state[0x4000], hero_fx_mode[4], hero_fx_settings[64];
int hero_fx_frame, hero_fx_joints[4];
unsigned int hero_fx_template_a[16], hero_fx_template_b[16], hero_fx_template_c[16];
float hero_fx_envelope[22];
/* The hero's moby, the other moby the effect may go on, and the hero's fields. */
static unsigned char object[0x100], other[0x100], *g;
/* Counts and arguments of the calls the hand C made, and the answers the stand-ins give. */
static int approached, countdowns, attached, detached, scaled, randomized, zero_period;
static int seen_joints[4], seen_detach[4], random_low, random_high;
static float tick_scale, sine_result, sine_phase;
/* Where hero_fx_trap jumps back to, as the game's trap stops it. */
static jmp_buf trap;

/* Checks the call the game makes to ease the effect's strength, and leaves the value as it is. */
float hero_fx_approach(float* p, float target, float step) {
    CHECK(p == (float*)(hero_fx_settings + 0x28));
    NEAR(target, hero_fx_mode[3] ? 1.8f : 1.0f);
    NEAR(step, 0.05f);
    ++approached;

    return *p;
}

/* Scales a tick count by the test's frame rate; a test makes the 110-tick period zero. */
int hero_fx_ticks(int n) {
    /* A zero period is how the test reaches the game's trap. */
    return zero_period && n == 110 ? 0 : (int)(0.5f + n * tick_scale);
}

/* Converts to float as the EE does. */
float hero_fx_float(int n) {
    return (float)n;
}

/* Truncates toward zero, as the EE's conversion does. */
int hero_fx_truncate(float n) {
    return (int)n;
}

/* Notes the phase asked for and returns the sine the test set. */
float hero_fx_sin(float n) {
    sine_phase = n;
    return sine_result;
}

/* Leaves the hand C as the game's trap would. */
void hero_fx_trap(void) {
    longjmp(trap, 1);
}

/* Counts down the effect's timer: 1 when it was already 0, 2 when it ends now, else 0. */
int hero_fx_countdown(short* p) {
    CHECK(p == (short*)(g + 0xFFC));
    ++countdowns;

    /* A timer at zero is not counted down. */
    if (*p == 0) {
        return 1;
    }

    /* A negative timer counts as 1, so it ends now. */
    if (*p < 1) {
        *p = 1;
    }

    --*p;

    return *p > 0 ? 0 : 2;
}

/* Notes the range asked for and returns a fixed 123. */
int hero_fx_random(int low, int high) {
    ++randomized;
    random_low = low;
    random_high = high;
    return 123;
}

/* Checks the node is the next of the hero's four and marks it attached to `joint`. */
void hero_fx_attach(void* moby, int joint, void* p) {
    unsigned char* node = p;

    CHECK(moby == object && attached < 4);
    CHECK(node == g + 0xEF0 + attached * 0x40);
    seen_joints[attached++] = joint;
    node[1] = 1;
}

/* Notes which of the four nodes was let go and clears it. */
void hero_fx_detach(void* moby, void* p) {
    unsigned char* node = p;

    CHECK(moby == object && detached < 4 && node[1]);
    seen_detach[detached++] = (int)(node - g - 0xEF0) / 0x40;
    memset(node, 0, 0x40);
}

/* Scales four floats in place by `scale`. */
void hero_fx_scale(void* out, void* in, float scale) {
    int i;

    CHECK(out == in);
    ++scaled;

    /* The four floats of one vector. */
    for (i = 0; i < 4; ++i) {
        ((float*)out)[i] = ((float*)in)[i] * scale;
    }
}

/* Clears the state and sets up the hero's moby, a timer of 100 and the templates the nodes copy. */
static void reset(void) {
    int i;
    float f;

    memset(hero_fx_state, 0, sizeof(hero_fx_state));
    memset(hero_fx_mode, 0, sizeof(hero_fx_mode));
    memset(object, 0, sizeof(object));
    memset(other, 0, sizeof(other));
    approached = countdowns = attached = detached = scaled = randomized = zero_period = 0;
    tick_scale = 1;
    sine_result = sine_phase = 0;
    hero_fx_frame = 0;
    g = hero_fx_state + 0xE1D;
    *(unsigned char**)(g + 0x1184) = object;
    *(unsigned char**)(g + 0x2080) = other;
    *(float*)(object + 0x2C) = 2;
    *(unsigned short*)(object + 0x34) = 0x204;
    *(short*)(g + 0xFFC) = 100;

    /* The joints the four nodes go on. */
    for (i = 0; i < 4; ++i) {
        hero_fx_joints[i] = 7 + i * 2;
    }

    /* Each node's template words; the third template is floats. */
    for (i = 0; i < 16; ++i) {
        hero_fx_template_a[i] = 0x12340000u + (unsigned)i;
        hero_fx_template_b[i] = 0x56780000u + (unsigned)i;
        f = (float)i + 0.5f;
        memcpy(hero_fx_template_c + i, &f, sizeof(f));
    }

    /* The strength envelope: a ramp of eighths. */
    for (i = 0; i < 22; ++i) {
        hero_fx_envelope[i] = (float)i * 0.125f;
    }
}

/* Returns the colour word the effect wrote into a moby. */
static unsigned int color(unsigned char* p) {
    return *(unsigned int*)(p + 0x90);
}

/* Checks which moby the effect colours, the colour over time, and when nothing is coloured. */
static void selection_and_color(void) {
    int mode;

    reset();
    func_L00_00205FF0();
    CHECK(approached == 1 && countdowns == 1 && attached == 0);
    CHECK(color(object) == 0x804CA044u && *(unsigned short*)(object + 0x34) == 0x214);
    NEAR(sine_phase, -3.141592741f);
    reset();
    hero_fx_frame = 165;
    sine_result = 1;
    *(int*)(g + 0x22A8) = 1;
    func_L00_00205FF0();
    CHECK(color(object) == 0x8064D0ACu);
    NEAR(sine_phase, 0);
    reset();
    sine_result = -1;
    tick_scale = 0.5f;
    hero_fx_frame = 11;
    func_L00_00205FF0();
    CHECK(color(object) == 0x8034702Cu);
    NEAR(sine_phase, -0.6f * 3.141592741f);

    /* Modes 1 to 3: mode 3 colours the hero's moby, the others the other moby. */
    for (mode = 1; mode <= 3; ++mode) {
        reset();
        g[0x20A4] = (unsigned char)mode;
        hero_fx_mode[3] = 1;
        func_L00_00205FF0();
        CHECK(approached == 1 && countdowns == 0);
        CHECK(color(mode == 3 ? object : other) == 0x804CA044u);
        CHECK(color(mode == 3 ? other : object) == 0);
    }

    reset();
    *(short*)(g + 0x22D8) = 1;
    func_L00_00205FF0();
    CHECK(approached == 1 && color(object) == 0 && countdowns == 0);
    g[0x20A4] = 1;
    func_L00_00205FF0();
    CHECK(color(other) == 0x804CA044u);
    reset();
    *(unsigned char**)(g + 0x1184) = NULL;
    func_L00_00205FF0();
    CHECK(approached == 1 && countdowns == 0);
    reset();
    zero_period = 1;

    /* A zero period stops in the game's trap before anything is coloured. */
    if (setjmp(trap) == 0) {
        func_L00_00205FF0();
        CHECK(0);
    }

    CHECK(color(object) == 0 && countdowns == 0);
}

/* Checks the flash colours while the flash timer runs, and that the timer is left alone. */
static void flash(void) {
    const short timers[] = {45, 42, 40, 20, 10, 0};

    const unsigned int colors[] =
        {0x804CA044u, 0x80456780u, 0x804040A8u, 0x804040A8u, 0x80467076u, 0x804CA044u};
    unsigned i;

    /* One colour for each value of the timer. */
    for (i = 0; i < sizeof(timers) / sizeof(*timers); ++i) {
        reset();
        *(short*)(g + 0x1EE) = timers[i];
        func_L00_00205FF0();
        CHECK(color(object) == colors[i]);
        CHECK(*(short*)(g + 0x1EE) == timers[i]);
    }

    reset();
    tick_scale = 2;
    *(short*)(g + 0x1EE) = 20;
    func_L00_00205FF0();
    CHECK(color(object) == 0x80467076u);
}

/* Checks that four nodes are attached with their templates, kept, then let go when the timer
 * ends. */
static void attachments(void) {
    int i, j;
    unsigned char* node;

    reset();
    object[0x53] = 1;
    *(short*)(g + 0xFFC) = 1;
    tick_scale = 0.5f;
    func_L00_00205FF0();
    CHECK(randomized == 1 && random_low == 25 && random_high == 100);
    CHECK(*(short*)(g + 0xFFC) == 123 && *(short*)(g + 0xFFE) == 2);
    CHECK(attached == 4 && scaled == 4 && detached == 0);

    /* Each node, with its joint and its copies of the templates. */
    for (i = 0; i < 4; ++i) {
        node = g + 0xEF0 + i * 0x40;
        CHECK(seen_joints[i] == hero_fx_joints[i] && node[3] == 1);
        CHECK(memcmp(node + 0x10, hero_fx_template_a + i * 4, 16) == 0);
        CHECK(memcmp(node + 0x20, hero_fx_template_b + i * 4, 16) == 0);

        /* The third template, scaled by the moby's scale of 2. */
        for (j = 0; j < 4; ++j) {
            NEAR(((float*)(node + 0x30))[j], (i * 4 + j + 0.5f) * 2);
        }

        NEAR(*(float*)(node + 0xC), 0.25f);
    }

    *(float*)(object + 0x2C) = 10;
    func_L00_00205FF0();
    CHECK(attached == 4 && scaled == 4 && randomized == 1);
    NEAR(*(float*)(g + 0xF20), 1); /* active nodes are not rescaled */
    NEAR(*(float*)(g + 0xEFC), 0.375f);
    *(short*)(g + 0xFFE) = 20;
    func_L00_00205FF0();
    CHECK(*(short*)(g + 0xFFE) == 21 && detached == 0);
    NEAR(*(float*)(g + 0xEFC), 2.625f);
    g[0xEF1 + 0x40] = 0;
    func_L00_00205FF0();
    CHECK(*(short*)(g + 0xFFE) == 0 && detached == 3);
    CHECK(seen_detach[0] == 0 && seen_detach[1] == 2 && seen_detach[2] == 3);
    reset();
    *(short*)(g + 0xFFC) = 0;
    func_L00_00205FF0();
    CHECK(randomized == 0 && attached == 0); /* wrong animation */
    object[0x53] = 1;
    func_L00_00205FF0();
    CHECK(randomized == 1 && attached == 4); /* already-expired timer */
}

/* Runs each check; a failed check stops the program. */
int main(void) {
    selection_and_color();
    flash();
    attachments();
    puts("hero effects tests passed");

    return 0;
}
