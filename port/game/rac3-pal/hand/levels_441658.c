/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (c) 2026 the OpenRAC contributors */
/* The levels' pose blend and pose matrices routines, in C: hand-written VU0 macro-mode assembly
 * in the decompilation (ASM_FUNC in src/levels/shared/L01_00440AD8.c, one copy in each level).
 * Written from what the routines' instructions do, operation for operation; handdiff.py checks
 * each against hostgen's translation of the retail routine. */
#include "common.h"

typedef struct {
    f32 v[4];
} Vec;

static Vec *vec(u8 *p) {
    return (Vec *)((u32)p & ~15);
}

/* Moves `count` joints of `pose` toward `target` by `t`. A joint is a quaternion and two vectors,
 * 48 bytes; the quaternion is mixed the short way round and normalised. */
void func_L01_00441658(u8 *pose, u8 *target, s32 count, f32 t) {
    f32 rest = 1.0f - t;
    Vec qa = *vec(pose);
    Vec qb = *vec(target);
    Vec a1 = *vec(pose + 16);
    Vec b1 = *vec(target + 16);
    Vec a2 = *vec(pose + 32);
    Vec b2 = *vec(target + 32);

    do {
        Vec sum;
        Vec product;
        Vec square;
        u32 bits;
        union {
            f32 f;
            u32 u;
        } dot;
        f32 length;
        f32 scale;
        int i;

        for (i = 0; i < 4; i++) {
            qa.v[i] = qa.v[i] * rest;
            qb.v[i] = qb.v[i] * t;
        }
        for (i = 0; i < 3; i++) {
            a1.v[i] = a1.v[i] * rest;
            b1.v[i] = b1.v[i] * t;
            a2.v[i] = a2.v[i] * rest;
            b2.v[i] = b2.v[i] * t;
        }
        for (i = 0; i < 4; i++) {
            sum.v[i] = qa.v[i] + qb.v[i];
            product.v[i] = qa.v[i] * qb.v[i];
        }
        for (i = 0; i < 3; i++) {
            a1.v[i] = a1.v[i] + b1.v[i];
            a2.v[i] = a2.v[i] + b2.v[i];
        }
        for (i = 0; i < 4; i++) {
            square.v[i] = sum.v[i] * sum.v[i];
        }
        dot.f = product.v[1] + product.v[0];
        dot.f = dot.f + 1.0f * product.v[2];
        dot.f = dot.f + 1.0f * product.v[3];
        length = square.v[0] + square.v[1];
        length = length + 1.0f * square.v[2];
        length = length + 1.0f * square.v[3];
        bits = dot.u;

        /* The two quaternions point away from each other: take their difference instead. */
        if ((s32)bits < 0) {
            for (i = 0; i < 4; i++) {
                sum.v[i] = qa.v[i] - qb.v[i];
            }
            for (i = 0; i < 4; i++) {
                square.v[i] = sum.v[i] * sum.v[i];
            }
            length = square.v[0] + square.v[1];
            length = length + 1.0f * square.v[2];
            length = length + 1.0f * square.v[3];
        }
        scale = 1.0f / __builtin_sqrtf(length);

        *vec(pose + 16) = a1;
        *vec(pose + 32) = a2;
        qa = *vec(pose + 48);
        qb = *vec(target + 48);
        a1 = *vec(pose + 64);
        b1 = *vec(target + 64);
        a2 = *vec(pose + 80);
        b2 = *vec(target + 80);
        count--;
        for (i = 0; i < 4; i++) {
            sum.v[i] = sum.v[i] * scale;
        }
        target += 48;
        *vec(pose) = sum;
        pose += 48;
    } while (count > 0);
}

/* Turns `count` joint records in the scratchpad into matrices in place, each under its parent's.
 * A record is a quaternion, a scale and a translation; the translation's w of the next record
 * holds that record's parent matrix (`root` for the first). */
void func_L01_00441558(s32 count, u8 *root, f32 scale) {
    u8 *joint = (u8 *)0x70000000;
    u8 *end = (u8 *)(((u32)count << 6) + 0x70000000);
    u8 *parent = root;
    Vec q = *vec(joint);
    f32 one = 0.0f + 1.0f;
    f32 twice[4];
    int i;

    for (i = 0; i < 4; i++) {
        twice[i] = q.v[i] + q.v[i];
    }
    do {
        f32 w[3], x[3], y1, y2, z2;
        Vec p0, p1, p2, p3, size, move, r0, r1, r2, row[4];
        u8 *next;

        for (i = 0; i < 3; i++) {
            w[i] = twice[i] * q.v[3];
        }
        for (i = 0; i < 3; i++) {
            x[i] = twice[i] * q.v[0];
        }
        y1 = twice[1] * q.v[1];
        y2 = twice[2] * q.v[1];
        z2 = twice[2] * q.v[2];

        r2.v[0] = 0.0f - w[1];
        r1.v[0] = 0.0f + w[2];
        p0 = *vec(parent);
        p1 = *vec(parent + 16);
        r2.v[1] = 0.0f + w[0];
        p2 = *vec(parent + 32);
        r0.v[0] = one - y1;
        r1.v[1] = one - x[0];
        r2.v[2] = one - x[0];
        p3 = *vec(parent + 48);
        r0.v[1] = x[1] - w[2];
        r1.v[2] = y2 - w[0];
        r2.v[0] = r2.v[0] + x[2];
        q = *vec(joint + 64);
        r0.v[2] = x[2] + w[1];
        r1.v[0] = r1.v[0] + x[1];
        r2.v[1] = r2.v[1] + y2;
        size = *vec(joint + 16);
        move = *vec(joint + 32);
        r0.v[0] = r0.v[0] - z2;
        r1.v[1] = r1.v[1] - z2;
        r2.v[2] = r2.v[2] - y1;
        for (i = 0; i < 3; i++) {
            move.v[i] = move.v[i] * scale;
        }
        for (i = 0; i < 3; i++) {
            r0.v[i] = r0.v[i] * size.v[0];
            r1.v[i] = r1.v[i] * size.v[1];
            r2.v[i] = r2.v[i] * size.v[2];
        }
        for (i = 0; i < 4; i++) {
            twice[i] = q.v[i] + q.v[i];
        }
        next = *(u8 **)((u32)(joint + 108) & ~3);

        for (i = 0; i < 4; i++) {
            f32 sum;

            sum = p0.v[i] * r0.v[0];
            sum = sum + p1.v[i] * r0.v[1];
            row[0].v[i] = sum + p2.v[i] * r0.v[2];
            sum = p0.v[i] * r1.v[0];
            sum = sum + p1.v[i] * r1.v[1];
            row[1].v[i] = sum + p2.v[i] * r1.v[2];
            sum = p0.v[i] * r2.v[0];
            sum = sum + p1.v[i] * r2.v[1];
            row[2].v[i] = sum + p2.v[i] * r2.v[2];
            sum = p0.v[i] * move.v[0];
            sum = sum + p1.v[i] * move.v[1];
            sum = sum + p2.v[i] * move.v[2];
            row[3].v[i] = sum + p3.v[i] * 1.0f;
        }
        parent = next;
        *vec(joint) = row[0];
        *vec(joint + 16) = row[1];
        *vec(joint + 32) = row[2];
        *vec(joint + 48) = row[3];
        joint += 64;
    } while (joint != end);
}
