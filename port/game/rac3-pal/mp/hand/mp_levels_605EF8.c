/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The update of a player's weapon ring in the multiplayer's display. The decompilation's C sets two of the
 * variables of its second loop in an asm body, which hostgen does not read: here they are C. The types are
 * the decompilation's, from the file this goes into. */
#include "common.h"

#define COLOR_00605EF8 0x00FFFFFFu
#define ALPHA_00605EF8 0xFF000000u
#define SELECTED_00605EF8 0x331465B7u /* the ring's colours, without their opacity */
#define EMPTY_00605EF8 0x70202080u

extern QuickSelectHeroMp* func_L39_0061BF38(s32);
extern QuickSelectSlotMp** D_L39_0024BD48[];

#define SLOT_00605EF8(i) ((*D_L39_0024BD48[pl])[i])
#define SET_ALPHA_00605EF8(widget, alpha)                                                          \
    do {                                                                                           \
        s32* color_ = func_L39_006010E0(widget);                                                   \
        *color_ = (*color_ & COLOR_00605EF8) | (alpha);                                            \
    } while (0)

/* A number the game keeps scrambled: its byte says where the eight bytes to put together are, one in each
 * row of a table. */
static s16 Unscramble_00605EF8(const ScrambledValueKeyMp* number, const u8* table, s32 row_bytes) {
    const s32 column = number->key;
    ScrambleBufferMp bytes;
    u32 low;
    u32 high;
    s32 i;

    if (column == 0) {
        return 0;
    }

    for (i = 0; i < 8; i++) {
        bytes.b[i] = table[(((u32)number - column + 3 * i) & 7) * row_bytes + column + 1];
    }

    low = bytes.w[0] ^ (u32)number;
    high = bytes.w[1] ^ low;
    return (s16)((high >> 16) / (((high ^ (high >> 16)) << 16) + 1));
}

void func_L39_00605EF8(QuickSelectPanelMp* self, s32 pl) {
    QuickSelectHeroMp* player = func_L39_0061BF38(pl);
    u32 icon[3];
    u32 alpha;
    u32 ammo;
    u32 selected;
    u32 limit;
    s32 weapon;
    s32 shown;
    s32 i;

    if (D_L39_0024BD48[pl] != 0 && player != 0) {
        const s32 second = D_001A5810.bA4[player->idx] != 0;

        func_003AAF00(&self->w5C8, !second);
        func_003AAF00(&self->w5F8, second);

        for (i = 0; i < 8; i++) {
            Widget3dBlockMp* bar;

            if (SLOT_00605EF8(i).w0 == 0) {
                func_003AAF00(&self->slots[i], 0);
            } else {
                func_003AAF00(&self->slots[i], 1);
                func_003AB988(&self->slots[i], SLOT_00605EF8(i).w0, 0);
            }

            bar = (Widget3dBlockMp*)func_L01_004D25D0(D_L39_00242A50 + 0x1FCA8, pl) + i;
            func_003AAF00(bar, 0);

            if (SLOT_00605EF8(i).id <= 0) {
                continue;
            }

            icon[0] = icon[1] = icon[2] = 0;
            func_L39_00602258(pl, SLOT_00605EF8(i).id, &icon[0], &icon[1], &icon[2]);
            {
                s32* color = func_L39_006010E0(&self->slots[i]);
                *color = (*color & ALPHA_00605EF8) | (icon[2] & COLOR_00605EF8);
            }

            bar = (Widget3dBlockMp*)func_L01_004D25D0(D_L39_00242A50 + 0x1FCA8, pl) + i;
            func_003AAF00(bar, 1);
            func_003AB530(bar, icon[0], icon[1]);
            func_003ABBE0(bar, 100);
            func_003ABBE8(bar, 100);

            if (D_L39_0049C890[SLOT_00605EF8(i).id].b8 != 0) {
                s16 level;

                func_003ABBE0(bar, 5);
                level =
                    Unscramble_00605EF8(&player->h1A62[SLOT_00605EF8(i).id], D_L39_0049C340, 129);
                func_003ABBE8(bar, level >= 4 ? 3 : level);
            }
        }
    }

    weapon = player->w478;
    shown = func_L39_00648AE0(player, weapon) != 0 ? D_L39_0049C890[weapon].b21 : weapon;

    if (D_L39_0049C890[shown].h1E == 0) {
        weapon = 0;
    }

    if (self->selectionMode != 0) {
        weapon = self->selected;
    }

    icon[0] = icon[1] = icon[2] = 0;
    func_L39_00602258(pl, weapon, &icon[0], &icon[1], &icon[2]);
    *func_L39_006010E0(self->selectedIcon) = icon[2];

    for (i = 0; i < 5; i++) {
        func_L01_004CF498(&self->hide[i], 1);
    }

    /* Everything of the ring is as opaque as its first slot. */
    alpha = *func_L39_006010E0(&self->slots[0]) & ALPHA_00605EF8;

    for (i = 1; i < 8; i++) {
        SET_ALPHA_00605EF8(&self->slots[i], alpha);
    }

    SET_ALPHA_00605EF8(&self->w5C8, alpha);
    SET_ALPHA_00605EF8(&self->w5F8, alpha);
    func_L01_004CF498(&self->hide[5], 1);
    alpha = *func_L39_006010E0(&self->slotColors[0]) & ALPHA_00605EF8;

    for (i = 0; i < 8; i++) {
        Widget3dBlockMp* before = &self->slotColors[(i + 7) & 7];

        if (D_L39_0024BD48[pl] != 0 && SLOT_00605EF8(i).w0 != 0) {
            u32 color = SELECTED_00605EF8;

            player = func_L39_0061BF38(pl);

            if (SLOT_00605EF8(i).id > 0 && D_L39_0049C890[SLOT_00605EF8(i).id].b8 != 0
                && Unscramble_00605EF8(&player->h1A52[SLOT_00605EF8(i).id], D_L39_00483A00, 209)
                       == 0
                && D_L39_0049C890[SLOT_00605EF8(i).id].h1E != 0) {
                color = EMPTY_00605EF8;
            }

            *func_L39_006010E0(before) = color;
        }

        SET_ALPHA_00605EF8(before, alpha);
    }

    SET_ALPHA_00605EF8(self->background, alpha);
    alpha = *func_L39_006010E0(self->alphaSource) & ALPHA_00605EF8;
    SET_ALPHA_00605EF8(self->prompt, alpha);

    ammo = *func_L39_006010E0(self->ammoIcon) & ALPHA_00605EF8;
    selected = *func_L39_006010E0(self->selectedIcon) & ALPHA_00605EF8;
    limit = *func_L39_006010E0(self->limit) & ALPHA_00605EF8;
    SET_ALPHA_00605EF8(self->ammoIcon, ammo > limit ? limit : ammo);
    SET_ALPHA_00605EF8(self->selectedIcon, selected > limit ? limit : selected);

    if (self->hideTimer != 0 && --self->hideTimer == 0 && self->hidden != 1) {
        self->hidden = 1;
        func_003AAF00(self->prompt, 0);

        for (i = 0; i < 6; i++) {
            func_003AD590(&self->hide[i], -1);
        }

        for (i = 0; i < 6; i++) {
            func_L01_004CF3A0(&self->hide[i]);
        }
    }
}
