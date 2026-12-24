/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* Up Your Arsenal's list of rows that scrolls behind a window, each row's colours fading towards the
 * window's edges. The matching C draws the shadow of a row without an item through inline assembly
 * (its text, its colours and whether the frame is moved), which hostgen leaves out. Written out here. */
#include "common.h"

typedef struct {
    s32 item;
    u8 pad4[0x18];
    u32 color;
    u8 pad20[4];
} Row_004C48D0;

typedef struct {
    u8 pad0[4];
    s32 timer;
    u8 pad8[0x64];
    s32 offset;
    u8 pad70[0x10];
    s32 selected;
    u8 pad84[0xBC];
    Row_004C48D0 rows[42];
    u8 pad728[0x18];
    s32 count;
} Rows_004C48D0;

extern u8 D_L01_002446C0[];
extern f32 D_L01_001E0FD0; /* the height of a line */
extern s32 D_L01_001DAE44[];
extern u8 D_00143950[];
extern s32 D_001D4BC0, D_001D4BC4;
extern void func_003A9500(s32, s32, s32, s32);
extern s32 func_0038DBD8(s32 a, s32 b, f32 t); /* a colour between two */
extern void func_L01_00415A58(s32 x0, s32 y0, s32 x1, s32 y1, s32, s32, s32 color);
extern s32 func_00396968(s32 icon, s32 item);
extern void func_00396E50(s32 icon, s32 x, s32 y, s32 width, s32 height, u32 *colors);

#define ROWS_004C48D0 ((Rows_004C48D0 *)D_L01_002446C0)
/* A line of the screen, four further down when the frame is moved. */
#define LINE_004C48D0(y) ((s32)(D_L01_001E0FD0 * (y) + 0.5f) + (*(s32 *)D_00143950 != 0 ? 4 : 0))

/* How opaque a row is at x: 128 in the middle of the window, less towards its edges. */
static __inline__ s32 alpha_004C48D0(s32 x) {
    f64 away = 256.0f - (f32)x;
    s32 alpha;

    if (away < 0.0) {
        away = 0.0 - away;
    }

    alpha = 128 - (s32)(away * 0.75);
    return (alpha < 0 ? 0 : alpha) << 24;
}

void func_L01_004C48D0(void) {
    u32 colors[4];
    u32 rgb = 0x66CCFF;
    s32 pulse;
    s32 color;
    s32 x;
    s32 i;

    func_003A9500(58, 456, (s32)(D_L01_001E0FD0 * 292.0f + 0.5f), LINE_004C48D0(382.0f));

    if (ROWS_004C48D0->offset < 0) {
        ROWS_004C48D0->offset += 4;
    } else if (ROWS_004C48D0->offset > 0) {
        ROWS_004C48D0->offset -= 4;
    }

    pulse = ((ROWS_004C48D0->timer * 4) & 63) - 32;
    pulse = (pulse < 0 ? -pulse : pulse) + 64;
    color = func_0038DBD8(0x331465B7, 0, 0.8f);
    func_L01_00415A58(229, LINE_004C48D0(297.0f), 285, LINE_004C48D0(353.0f), D_001D4BC0, D_001D4BC4,
                      (pulse * 0x10202) | 0x80000000);
    func_L01_00415A58(231, LINE_004C48D0(299.0f), 283, LINE_004C48D0(351.0f), D_001D4BC0, D_001D4BC4, color);
    x = ROWS_004C48D0->offset - 45;

    for (i = -5; i < 7; i++, x += 56) {
        s32 n = i + ROWS_004C48D0->selected;

        if (n >= 0 && n < ROWS_004C48D0->count) {
            Row_004C48D0 *row = &ROWS_004C48D0->rows[n];
            s32 icon = func_00396968(0xEA97, row->item);
            u32 left = alpha_004C48D0(x + 2);
            u32 right = alpha_004C48D0(x + 40);

            if (row->item == 0) {
                s32 shadow;

                rgb = row->color;
                shadow = func_00396968(0xEA97, 1);
                colors[0] = colors[2] = left | rgb;
                colors[1] = colors[3] = right | rgb;
                func_00396E50(shadow, x + 2, LINE_004C48D0((f32)D_L01_001DAE44[0]), 40,
                              (s32)(D_L01_001E0FD0 * 40.0f + 0.5f), colors);
                rgb = 0xF0F0B0;
            }

            colors[0] = colors[2] = left | rgb;
            colors[1] = colors[3] = right | rgb;
            func_00396E50(icon, x + 2, LINE_004C48D0((f32)D_L01_001DAE44[0]), 40,
                          (s32)(D_L01_001E0FD0 * 40.0f + 0.5f), colors);
        }
    }
}
