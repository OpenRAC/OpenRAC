/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* A gun of the multiplayer's heroes with two muzzles, each frame, with the 60 Hz numbers of tables/pal60.tsv. The matching C has one
 * variable for two eights, a shot's state and the frames before a call: only the second one becomes 9, so no change to
 * a literal of it does. The types, the item's decoding and the sprite are the file's own. */
#include "common.h"

/* The muzzle the next shot leaves from: the two take turns. */
static __inline__ void muzzle_005210A0(TwinGunVars* p, vu0_v4* out) {
    func_0038CC88(out, &p->origin[p->h64 ? 1 : 0], 0x10);
}

/* Points the shot at the place aimed at, and keeps whose it is. */
static __inline__ void aim_005210A0(TwinGunVars* p, struct Moby* target) {
    vu0_v4 from;

    muzzle_005210A0(p, &from);
    vec_sub_ba(&p->direction, &p->target_pos, &from);
    func_0038CF68(&p->direction, &p->direction, 20.0f);
    p->target_id = func_L39_0061D780(target);
    p->target = target;
}

/* A shot leaves: the animation, the sound, and its effect along the way to what it hit. */
static __inline__ void fire_005210A0(
    struct Moby* o, TwinGunVars* p, TwinGunPlayer* player, TwinGunShotEvent* hit
) {
    Vec4f* right = &o->matrix[1];
    struct Moby* other = 0;
    vu0_v4 from, to, way;

    func_L39_00621D60(player, -1);
    o->anim_speed = 3.0f;
    if (o->cur_seq != 2) {
        func_003C3A10(o, 2, 0, 0);
    }
    o->anim_speed = 3.0f;
    p->h66 = 1;
    p->sound = func_L01_003F2058(D_L39_004701E0, player->sound);
    if (hit->target_id != 0xFFFFFFFF) {
        void* handle = func_L39_0061D1D8(hit->target_id);

        if (handle) {
            other = (*(TwinGunObjectVTable**)((u8*)handle + 0x14))->object(handle);
        }
    }
    muzzle_005210A0(p, &from);
    p->h64 = !p->h64;
    if (other) {
        /* hit->point is from the middle of what was hit */
        to.x = hit->point[0];
        to.y = hit->point[1];
        to.z = hit->point[2];
        to.w = 0.0f;
        vec_add_ab(&to, &to, &other->position);
        vec_sub_ab(&way, &to, &from);
        func_0038CF68(&way, &way, 1.16666675f);
    } else {
        /* hit->normal's way, or straight ahead when that is more than 30 degrees off */
        way.x = hit->normal[0];
        way.y = hit->normal[1];
        way.z = hit->normal[2];
        way.w = 0.0f;
        func_0038CE20(&to, right, -1.0f);
        func_0038CF68(&way, &way, 1.0f);
        if (func_0038CE68(&way, &to) < 0.866f) {
            way = to;
        }
        func_0038CE20(&way, &way, 1.16666675f);
    }
    func_L39_005F33E0(3, 0, o);
    if (func_003D3CB0(&o->position, &from, 0, (void*)p->player->f424, 0)) {
        /* something is between the hero's arm and the muzzle: the shot starts just before it, straight ahead */
        vec_sub_ba(&to, &D_L39_0025F760, &o->position);
        func_0038CF68(&to, &to, func_0038CEA8(&to) - 0.05f);
        vec_add_ab(&from, &to, &o->position);
        func_0038CF68(&way, right, -1.16666675f);
    }
    func_L39_00533790(o, player, &from, &way, 0x10001, 1, cfg_005210A0(player, 1)->f30);
    func_L01_00404A10(func_L39_00521FE0, o);
    func_L39_00521BC0(o);
}

void func_L39_005210A0(struct Moby* o) {
    TwinGunVars* p = o->pvar;
    Vec4f* right = &o->matrix[1];
    struct Moby* target = 0;
    TwinGunPlayer* player;
    TwinGunScratchBuf code;
    TwinGunShotEvent hit;
    vu0_v4 v;
    u32 item;
    s32 state;

    if ((u8)o->state == 0) {
        o->pad_30[0] = 0xFF;
        p->sound = -1;
        p->h52 = 0;
        o->state = 1;
        func_L39_0061C4D0(o, &p->player);
        p->h66 = 1;
    }
    player = p->player;
    DECODE_005210A0(item, &player->key, code);
    if (item == 1) {
        player->vtable->set(player, 0x1D, 1, 0, 1);
    }
    if (o->prev_seq == o->cur_seq && (o->anim_flags & 2)) {
        func_L01_00444F38(o, 1, 0, 2, 0);
    }

    /* both muzzles, from the model's space */
    func_0038D000(&v, &D_L39_0024A9A0, o->matrix);
    vec_add_ab(&v, &v, &o->position);
    p->origin[0] = v;
    func_0038D000(&v, &D_L39_0024A9B0, o->matrix);
    vec_add_ab(&v, &v, &o->position);
    p->origin[1] = v;

    func_0038CF68(&p->direction, right, -1.0f);
    if (player->f1310) {
        /* a place given: there, and at the target too once f1250 is over 0.8; along the camera's way before */
        muzzle_005210A0(p, &v);
        vec_sub_ab(&p->direction, &player->v12B0, &v);
        if (player->f1250 > 0.8f) {
            sprite_005210A0(
                player,
                o,
                func_L39_005FFD20(&player->f1338, &player->f133C, 1, 150.0f),
                0,
                0x56,
                0.7f
            );
            target = player->target;
        } else {
            sprite_005210A0(
                player,
                o,
                func_L39_005FFD20(&player->f1338, &player->f133C, 0, 150.0f),
                0,
                0x56,
                0.7f
            );
            if (func_0038CE68(&p->direction, right) > 0.0f) {
                func_0038CF68(&p->direction, player->camera + 0x200, 20.0f);
            } else {
                func_0038CF68(&p->direction, &p->direction, 20.0f);
            }
        }
    } else {
        p->direction = player->v3B0;
        func_0038CF68(&p->direction, &p->direction, 20.0f);
        target = func_L39_006472D0(
            player,
            p,
            &p->direction,
            0.05235988f,
            0.05235988f,
            35.0f,
            0.7853982f,
            0.6108652353286743f,
            1
        );
    }
    if (player->b1A08) {
        func_0038CF68(&p->direction, right, -20.0f);
        target = 0;
    }

    if (target) {
        u8* size;

        p->target_pos = *(vu0_v4*)&target->position;
        size = func_00382348(target);
        if (size) {
            /* up its own axis by the height its data has */
            func_0038CE20(&v, &target->matrix[2], *(f32*)(size + 0x10));
            vec_add_ab(&p->target_pos, &p->target_pos, &v);
        }
        DECODE_005210A0(item, &player->key, code);
        if (item != 0x1D) {
            f32 held = (player->f1250 - 0.8f) / 0.19999999f;
            u32 colour = 0xFF0F0FFF;

            if (held > 1.0f) {
                held = 1.0f;
            } else if (held < 0.0f) {
                held = 0.0f;
            }
            if (func_L39_00639D90(player)) {
                colour = func_0038DBD8(0xFF0FFFFF, 0xFF0F0FFF, held);
            }
            sprite_005210A0(
                player,
                o,
                colour,
                &p->target_pos,
                0x26,
                fabs_asm(0.9f - func_0038CF00(player->camera, &p->target_pos) / 150.0f * 0.65f)
            );
            if (size) {
                /* moved on by v1240 a frame, for 0.8 of the frames the shot's way takes */
                f32 flight = func_0038CF00(p, &p->target_pos) / 1.16666675f;

                func_0038CE20(&v, &player->v1240, flight * 0.8f);
                vec_add_ab(&p->target_pos, &p->target_pos, &v);
            }
        }
        aim_005210A0(p, target);
    } else {
        p->target = 0;
        p->target_id = 0xFFFFFFFF;
    }

    /* a shot leaves in state 8 */
    state = func_L39_006732D0(player->a1A40, 0, 1, &hit);
    if (((u8)func_L39_00673498(player->a1A40, 0) && player->f470 >= 23) || state == 8
        || state == 4) {
        p->h50 = 20;
        p->h52++;
        p->counter = 0;
        if (state == 8) {
            fire_005210A0(o, p, player, &hit);
        } else if (state == 4 && p->h66 == 1) {
            func_L39_005F33E0(4, 0, o);
            p->h66 = 0;
        }
    } else {
        p->counter++;
        if (player->f30C >= 16 && p->counter >= 9) {
            func_L39_00622288(player);
        }
        if (p->counter >= 21) {
            p->h66 = 1;
        }
        if (p->h50 <= 0) {
            p->h52 = 0;
        }
    }

    if (p->sound >= 0 && (state != 8 || !player->b1A07)) {
        func_L01_003F2278(p->sound, player->sound);
        p->sound = -1;
    }
    if (p->sound > 0 && !func_L01_003F1FC0(p->sound - 1, player->sound)) {
        p->sound = -1;
    }
}
