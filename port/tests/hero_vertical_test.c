/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* func_L00_002147C0 (rac1 PAL's hero vertical motion, level_hero_vertical.c) with its callees
 * stood in for: gravity and the terminal limit, the impulse ramp, the timed step sequence, the
 * hover and helipack heights, and the axis it moves on. The expected values pin the function's
 * results for these inputs. */
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MACRO_ADDR
#include "../game/rac1-pal/hand/level_hero_vertical.c"
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
/* The hero's float, int and short fields by byte offset. */
#define HF(o) (*(float*)(D_0013F450 + (o)))
#define HI(o) (*(int*)(D_0013F450 + (o)))
#define HS(o) (*(short*)(D_0013F450 + (o)))
/* The hero's record, and the record whose word at 0x2600 holds the input bits. */
_Alignas(16) char D_0013F450[0x2400], D_0013A5E0[0x2700];
/* The helipack flag. */
unsigned char D_0013D5CA;
/* Two game values the motion reads, set by reset. */
float D_0015EE6C, D_0015EE70;
/* A game value the hover state reads; 14 unless a case sets it. */
int D_0015EE84;
/* What the stand-ins answer and count, and the axis the vector stand-ins work on. */
static int classification, classify_calls, transitions, sets, adds, subtracts, eases, axis;
/* The last ease's goal and step. */
static float ease_target, ease_amount;
/* The timed sequence's steps. */
static HeroVerticalStep steps[4];

/* Fails the test unless `a` and `b` agree to within 0.00001. */
static void near(float a, float b) {
    CHECK(fabsf(a - b) < 0.00001f);
}

/* The game's ground classification for mode 3: returns `classification`, counted. */
int func_L00_0020DB30(int a) {
    CHECK(a == 3);
    ++classify_calls;
    return classification;
}

/* A game call that returns its argument. */
int func_001F9850(int a) {
    return a;
}

/* The game's state transition, counted. */
int func_L00_00217570(int a, int b) {
    CHECK(a == 1 && b == 0);
    ++transitions;
    return 0;
}

/* The game's vector difference; w comes from `a`. */
void func_001F9BF0(void* o, void* a, void* b) {
    float *out = o, *x = a, *y = b;

    /* x, y and z. */
    for (int i = 0; i < 3; ++i) {
        out[i] = x[i] - y[i];
    }

    out[3] = x[3];
}

/* Returns the component of `v` on the axis under test. */
float func_L00_002342F8(float* v) {
    return v[axis];
}

/* The game's ease of `*v` toward `goal` by at most `step`; records its arguments. */
float func_00214D28(float* v, float goal, float step) {
    ++eases;
    ease_target = goal;
    ease_amount = step;

    /* Up or down toward the goal, never past it. */
    if (*v < goal) {
        *v = fminf(*v + step, goal);
    } else {
        *v = fmaxf(*v - step, goal);
    }

    return *v;
}

/* Copies `in` with its component on the axis set to `z`, counted. */
void func_L00_002343A0(float* out, float* in, float z) {
    ++sets;
    memmove(out, in, 16);
    out[axis] = z;
}

/* The game's square root. */
float func_001F9B50(float x) {
    return sqrtf(x);
}

/* Copies `in` with `dz` added on the axis, counted. */
void func_L00_00234090(float* out, float* in, float dz) {
    ++adds;
    memmove(out, in, 16);
    out[axis] += dz;
}

/* Copies `in` with `dz` taken off on the axis, counted. */
void func_L00_00233D50(float* out, float* in, float dz) {
    ++subtracts;
    memmove(out, in, 16);
    out[axis] -= dz;
}

/* Clears the hero, the steps and the counts; sets the state, its ticks, a position of (3, 4, 2)
 * and the values every case starts from. */
static void reset(int state, int ticks) {
    memset(D_0013F450, 0, sizeof D_0013F450);
    memset(D_0013A5E0, 0, sizeof D_0013A5E0);
    memset(steps, 0, sizeof steps);
    HI(0x2084) = state;
    HI(0x198) = ticks;
    HF(0xE0) = 3;
    HF(0xE4) = 4;
    HF(0xE8) = 2;
    HF(0xEC) = 123;
    HF(0x118) = -100;
    HF(0x430) = HF(0x48C) = 1;
    D_0015EE6C = 0.02f;
    D_0015EE70 = 0.01f;
    D_0015EE84 = 14;
    D_0013D5CA = 0;
    classification = classify_calls = transitions = sets = adds = subtracts = eases = 0;
    axis = 2;
}

/* Checks that only the position's z moved, to `z`. */
static void result(float z) {
    near(HF(0xE0), 3);
    near(HF(0xE4), 4);
    near(HF(0xE8), z);
    near(HF(0xEC), 123);
}

/* Returns the hero's timed sequence, at 0x3D0 of its record. */
static HeroVerticalSequence* sequence(void) {
    return (HeroVerticalSequence*)(D_0013F450 + 0x3D0);
}

/* Runs the vertical motion in each case of the file comment. */
int main(void) {
    _Static_assert(sizeof(HeroVerticalStep) == 12, "retail step stride");

    /* The retail offsets hold only where a pointer is 4 bytes. */
    if (sizeof(void*) == 4) {
        CHECK(offsetof(HeroVerticalSequence, arr) == 0x14);
        CHECK(offsetof(HeroVerticalSequence, idx) == 0x18);
        CHECK(offsetof(HeroVerticalSequence, cnt) == 0x1C);
        CHECK(offsetof(HeroVerticalSequence, val) == 0x20);
    }

    reset(0, 20);
    HF(0x4A0) = 0.1f;
    func_L00_002147C0();
    result(1.9f);
    reset(0, 20);
    HF(0x4A0) = 2;
    HF(0x118) = 1;
    func_L00_002147C0();
    result(0.9f); /* Previous vertical speed minus 0.1. */
    reset(0, 20);
    HF(0xE8) = -10;
    func_L00_002147C0();
    result(-1); /* Terminal limit. */
    reset(0, 2);
    HI(0x420) = 3;
    func_L00_002147C0();
    result(-0.48f);
    CHECK(sets == 1 && subtracts == 1);

    /* States 0x1C and 0x4C wait 10 ticks before gravity starts. */
    for (int state = 0x1C; state <= 0x4C; state += 0x30) {
        reset(state, 9);
        HF(0x4A0) = 0.1f;
        func_L00_002147C0();
        result(2);
        CHECK(sets == 0 && subtracts == 0);
        HI(0x198) = 10;
        func_L00_002147C0();
        result(1.9f);
    }

    reset(0, 20);
    HF(0x428) = 3;
    HF(0x42C) = 2;
    HF(0x4A0) = 0.1f;
    func_L00_002147C0();
    result(4.9f);
    near(HF(0x428), 0);
    near(HF(0x42C), 5);
    CHECK(adds == 1);

    /* Ramp activation: input bit, initially empty impulse, or state 18. */
    for (int gate = 0; gate < 4; ++gate) {
        reset(gate == 2 ? 18 : 0, 15);
        HF(0x430) = 1;
        HF(0x48C) = 2;
        HF(0x488) = 0;
        HS(0x498) = 2;
        HF(0x4A0) = 0.5f;
        HF(0x428) = 0.25f;
        HF(0x42C) = 0.5f;

        /* Gate 0: the input bit. */
        if (gate == 0) {
            *(int*)(D_0013A5E0 + 0x2600) = 0x40;
        }

        /* Gate 1: an empty impulse. */
        if (gate == 1) {
            HF(0x428) = HF(0x42C) = 0;
        }

        func_L00_002147C0();
        near(HF(0x430), gate == 3 ? 1 : 2);
        result(gate == 3 ? 1.75f : 2 + sqrtf(2) - (gate == 1 ? 0 : 0.5f) - 0.5f);
    }

    reset(0, 16);
    HF(0x48C) = 2;
    HS(0x498) = 1;
    func_L00_002147C0();
    near(HF(0x430), 1); /* Ramp timeout. */
    reset(0, 0);
    HF(0x48C) = 2;
    HS(0x498) = 1;
    HF(0x430) = 1.5f;
    func_L00_002147C0();
    near(HF(0x430), 2); /* Overshoot clamp. */
    /* Timed entries: initial index, duration equality, sentinel and slope. */
    reset(0, 5);
    HS(0x41C) = 1;
    HI(0x3D0) = 5;
    HI(0x3D4) = 10;
    HeroVerticalSequence* seq = sequence();

    seq->arr = steps;
    seq->idx = -1;
    steps[0] = (HeroVerticalStep){4, 2, 2};
    steps[1] = (HeroVerticalStep){-999999.0f, -1, 3};
    func_L00_002147C0();
    CHECK(seq->idx == 0 && seq->cnt == 0);
    near(seq->val, 0.04f);
    result(2.04f);
    func_L00_002147C0();
    CHECK(seq->idx == 0 && seq->cnt == 1);
    near(seq->val, 0.06f);
    func_L00_002147C0();
    CHECK(seq->idx == 1 && seq->cnt == 0);
    near(seq->val, 0.06f);
    func_L00_002147C0();
    CHECK(seq->cnt == 1);
    near(seq->val, 0.05f);
    HI(0x198) = 10;
    func_L00_002147C0();
    CHECK(seq->cnt == 1);
    HI(0x198) = 4;
    func_L00_002147C0();
    CHECK(seq->cnt == 1);
    /* Hover/helipack state: thresholds and classification multiplier. */
    float heights[] = {1.7f, 1.8f, 2.1f, 2.2f, 2.7f, 2.8f};

    /* On foot, then with the helipack. */
    for (int heli = 0; heli < 2; ++heli) {
        /* Heights on both sides of each threshold. */
        for (int i = 0; i < 6; ++i) {
            reset(14, 0);
            D_0013D5CA = (unsigned char)heli;
            classification = heli ? 3 : 0;
            HF(0x88) = heights[i];
            HF(0xE8) = 0;
            func_L00_002147C0();
            /* The lift shrinks above each height threshold, which differ with the helipack. */
            float factor = heli ? (heights[i] > 2.7f   ? 0.47f
                                   : heights[i] > 2.1f ? 0.7f
                                                       : 1)
                                : (heights[i] > 2.1f   ? 0.45f
                                   : heights[i] > 1.7f ? 0.7f
                                                       : 1);
            near(ease_target, 0.14f * factor * (heli ? 1.25f : 1));
            near(ease_amount, 1.5f);
            CHECK(eases == 1);
            result(ease_target);
        }
    }

    reset(14, 5);
    D_0015EE84 = 0;
    classification = 3;
    func_L00_002147C0();
    CHECK(transitions == 1 && eases == 0);
    result(2);
    reset(14, 6);
    D_0015EE84 = 0;
    classification = 3;
    func_L00_002147C0();
    CHECK(transitions == 0);
    reset(14, 8);
    HF(0xE8) = 0;
    func_L00_002147C0();
    CHECK(eases == 0 && sets == 1);
    reset(14, 0);
    D_0013D5CA = 1;
    classification = 3;
    HS(0x22D8) = 1;
    HF(0xE8) = 0;
    func_L00_002147C0();
    near(ease_target, 0.14f);
    CHECK(classify_calls == 1);
    reset(0, 20);
    axis = 0;
    HF(0x110) = -100;
    HF(0x4A0) = 0.25f;
    func_L00_002147C0();
    near(HF(0xE0), 2.75f);
    near(HF(0xE8), 2);
    puts("hero vertical: impulse, sequence, hover gates and gravity passed");

    return 0;
}
