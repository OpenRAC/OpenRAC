/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' weapon wheel, by hand: the decompilation has its instructions, and beside them C that
 * does the same and does not match. That C, without what it tried for the match. */
#include "common.h"
#include "vu0.h"

void func_L01_004D0E90(QuickSelectPanel *self, s32 idx) {
    extern s32 func_L01_004526F8(void);
    extern void func_003AAF00(void *, s32);
    extern WidgetColorWord *func_L01_004CC758(void *);
    extern void func_003AB988(void *, s32, s32);
    extern u8 *func_L01_004D25D0(u8 *, s32);
    extern void func_L01_004CD880(s32, s32 *, s32 *, s32 *);
    extern void func_003AB530(void *, s32, s32);
    extern void func_003ABBE0(void *, s32);
    extern void func_003ABBE8(void *, s32);
    extern s32 func_L01_00418DE0(s32, s32);
    extern s32 func_00396690(void);
    extern void func_L01_004CF498(void *, s32);
    extern void func_003AD590(void *, s32);
    extern void func_L01_004CF3A0(void *);
    extern f32 *func_003AB390(void *);
    s32 x, y, color;
    s32 sel_x, sel_y, sel_color;
    s32 previous, item;
    u32 limit;
    Widget3dBlock *widget;
    f32 scale, width;
    u32 slot_word;
    QuickSelectPage **pages;

    self->alternateBolts = func_L01_004526F8();
    pages = D_L01_001DFD68;
    if (D_L01_001DFD68[0] != 0) {
        int i;
        if (!D_001439F4[0]) {
            func_003AAF00(&self->left, 1);
            func_003AAF00(&self->right, 0);
        } else {
            func_003AAF00(&self->left, 0);
            func_003AAF00(&self->right, 1);
        }
        for (i = 0; i < 8; i++) {
            if (!D_L01_001DFD68[0]->slots[i].name)
                func_003AAF00(&self->slots[i], 0);
            else {
                func_003AAF00(&self->slots[i], 1);
                func_003AB988(&self->slots[i], D_L01_001DFD68[0]->slots[i].name, 0);
            }
            widget = (Widget3dBlock *)func_L01_004D25D0(D_L01_001D67C8[0] + 0x1FCA8, 0) + i;
            func_003AAF00(widget, 0);
            x = 0; y = 0; color = 0;
            func_L01_004CD880(D_L01_001DFD68[0]->slots[i].weapon, &x, &y, &color);
            widget = (Widget3dBlock *)func_L01_004D25D0(D_L01_001D67C8[0] + 0x1FCA8, 0) + i;
            func_003AAF00(widget, 1);
            func_003AB530(widget, x, y);
            func_003ABBE0(widget, 100);
            func_003ABBE8(widget, 100);
            {
                s32 w = D_L01_001DFD68[0]->slots[i].weapon;
                if (ITEM_004D0E90(w)->active) {
                    s32 level = ITEM_004D0E90(w)->level;
                    s32 enabled = level != 0;
                    s32 capacity = ITEM_004D0E90(w)->max;
                    if (capacity || enabled) {
                        s32 saved = 0;
                        if (level) {
                            func_L01_00418DE0(w, level - 1);
                            saved = ITEM_004D0E90(w)->max;
                            func_L01_00418DE0(w, level);
                        }
                        func_003ABBE0(widget, ITEM_004D0E90(w)->max - saved);
                        if (ITEM_004D0E90(w)->max > 0)
                            func_003ABBE8(widget, (D_00142DE0[w] >> 5) - saved);
                    }
                }
            }
        }
    }
    {
    s32 selected, present;
    if (self->selectionMode) selected = self->selected;
    else selected = func_00396690();
    sel_x = 0; sel_y = 0; sel_color = 0;
    present = ITEM_004D0E90(selected)->active;
    func_L01_004CD880(selected, &sel_x, &sel_y, &sel_color);
    func_L01_004CC758(self->selectedIcon)->word = sel_color;
    func_L01_004CF498(&self->hideWidgets[0], 1);
    func_L01_004CF498(&self->hideWidgets[1], 1);
    func_L01_004CF498(&self->hideWidgets[2], 1);
    func_L01_004CF498(&self->hideWidgets[3], 1);
    func_L01_004CF498(&self->hideWidgets[4], 1);
    {
        u32 w = func_L01_004CC758(&self->slots[0])->bytes[3];
        {
            int i;
            for (i = 1; i < 8; i++) {
                WidgetColorWord *c = func_L01_004CC758(&self->slots[i]);
                c->word = (c->word & 0xFFFFFF) | (w << 24);
            }
        }
        {
            WidgetColorWord *c = func_L01_004CC758(&self->left);
            c->word = (c->word & 0xFFFFFF) | (w << 24);
        }
        {
            WidgetColorWord *c = func_L01_004CC758(&self->right);
            c->word = (c->word & 0xFFFFFF) | (w << 24);
        }
    }
    func_L01_004CF498(&self->hideWidgets[5], 1);
    slot_word = func_L01_004CC758(&self->slotColors[0])->word;
    {
        int i;
        for (i = 0; i < 8; i++) {
            previous = i - 1;
            if (previous < 0) previous = 7;
            if (pages[idx] && pages[idx]->slots[i].name) {
                item = pages[idx]->slots[i].weapon;
                
                { QuickSelectWeaponEntry *rec = ITEM_004D0E90(item);
                if (rec->active && !D_001427F0[item] && rec->x84) {
                    u32 color = 0x70202080;
                    func_L01_004CC758(&self->slotColors[previous])->word = color;
                } else {
                    u32 color = 0x331465B7;
                    func_L01_004CC758(&self->slotColors[previous])->word = color;
                }
}
            }
            {
                WidgetColorWord *c = func_L01_004CC758(&self->slotColors[previous]);
                c->word = (c->word & 0xFFFFFF) | ((slot_word >> 24) << 24);
            }
        }
    }
    {
        WidgetColorWord *c = func_L01_004CC758(self->background);
        c->word = (c->word & 0xFFFFFF) | ((slot_word >> 24) << 24);
    }
    {
        u32 prompt_alpha = func_L01_004CC758(self->alphaSource)->word & 0xFF000000;
        {
            WidgetColorWord *c = func_L01_004CC758(self->prompt);
            c->word = (c->word & 0xFFFFFF) | prompt_alpha;
        }
    }
    {
        u32 alpha, alpha_2;
        alpha = func_L01_004CC758(self->ammoIcon)->word & 0xFF000000;
        alpha_2 = func_L01_004CC758(self->selectedIcon)->word & 0xFF000000;
        limit = func_L01_004CC758(self)->word & 0xFF000000;
        if (limit < alpha) alpha = limit;
        {
            WidgetColorWord *c = func_L01_004CC758(self->ammoIcon);
            if (limit < alpha_2) alpha_2 = limit;
            c->word = (c->word & 0xFFFFFF) | alpha;
        }
        {
            WidgetColorWord *c = func_L01_004CC758(self->selectedIcon);
            c->word = (c->word & 0xFFFFFF) | alpha_2;
        }
    }
    if (self->hideTimer && --self->hideTimer == 0 && self->hidden != 1) {
        self->hidden = 1;
        func_003AAF00(self->prompt, 0);
        func_003AD590(&self->hideWidgets[0], -1);
        func_003AD590(&self->hideWidgets[1], -1);
        func_003AD590(&self->hideWidgets[2], -1);
        func_003AD590(&self->hideWidgets[3], -1);
        func_003AD590(&self->hideWidgets[4], -1);
        func_003AD590(&self->hideWidgets[5], -1);
        func_L01_004CF3A0(&self->hideWidgets[0]);
        func_L01_004CF3A0(&self->hideWidgets[1]);
        func_L01_004CF3A0(&self->hideWidgets[2]);
        func_L01_004CF3A0(&self->hideWidgets[3]);
        func_L01_004CF3A0(&self->hideWidgets[4]);
        func_L01_004CF3A0(&self->hideWidgets[5]);
    }
    if (selected && present) {
        if (ITEM_004D0E90(selected)->max > 0) {
            width = (f32)(D_00142DE0[selected] >> 5) / (f32)ITEM_004D0E90(selected)->max;
            scale = D_L01_001DB718 * (0.5f - width * 0.5f);
            width *= 30.0f;
            scale = scale < 1.0f ? 1.0f : scale;
            width *= scale;
            width = width > 30.0f ? 30.0f : width;
        } else width = 30.0f;
        *func_003AB390(self->ammoBar) = width;
    }
    }
}
