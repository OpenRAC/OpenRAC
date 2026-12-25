/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * RAC3 multiplayer integrity manifest 1. Addresses are for the loaded map after
 * rac3_pal60_program. MP_PROTOCOL.md records the extraction and field evidence. */

#include "mp_blake2b.h"
#include "mp_fairplay.h"
#include "mp_map_store.h"
#include "mp_net_internal.h"
#include "openrac/game_host.h"

struct map_tables {
    gaddr gadgets, classes;
    unsigned class_count;
    gaddr damage[5];
};

/* Map 40 through 55. Each lvl.vtbl ends its class triples with -1. */
// clang-format off
static const struct map_tables integrity_maps[] = {
#ifdef RAC3_PAL
    {0x3c2ed0, 0x3c3f00, 135, {0x246b34, 0x246b3c, 0x246fc8, 0x246cf4, 0x246a40}}, /* 40 */
    {0x3c2510, 0x3c3580, 150, {0x246b54, 0x246b5c, 0x247008, 0x246d14, 0x246a60}}, /* 41 */
    {0x3ba410, 0x3bb480, 139, {0x246b54, 0x246b5c, 0x247008, 0x246d14, 0x246a60}}, /* 42 */
    {0x3ba1d0, 0x3bb200, 133, {0x246b64, 0x246b6c, 0x246fa8, 0x246d24, 0x246a70}}, /* 43 */
    {0x3b9f50, 0x3baf80, 137, {0x246b24, 0x246b2c, 0x246fd8, 0x246ce4, 0x246a30}}, /* 44 */
    {0x3ba190, 0x3bb200, 134, {0x246b54, 0x246b5c, 0x246eb8, 0x246d14, 0x246a60}}, /* 45 */
    {0x3ca710, 0x3cb780, 105, {0x246af4, 0x246afc, 0x246ee8, 0x246cb4, 0x246a00}}, /* 46 */
    {0x3cab10, 0x3cbb80, 108, {0x246b44, 0x246b4c, 0x246f18, 0x246d04, 0x246a50}}, /* 47 */
    {0x3cb290, 0x3cc300, 106, {0x246bc4, 0x246bcc, 0x246fb8, 0x246d84, 0x246ad0}}, /* 48 */
    {0x3ca810, 0x3cb880, 108, {0x246af4, 0x246afc, 0x246f58, 0x246cb4, 0x246a00}}, /* 49 */
    {0x3d3ed0, 0x3d4f00, 135, {0x246b34, 0x246b3c, 0x246fc8, 0x246cf4, 0x246a40}}, /* 50 */
    {0x3d3510, 0x3d4580, 150, {0x246b54, 0x246b5c, 0x247008, 0x246d14, 0x246a60}}, /* 51 */
    {0x3cb410, 0x3cc480, 139, {0x246b54, 0x246b5c, 0x247008, 0x246d14, 0x246a60}}, /* 52 */
    {0x3cb1d0, 0x3cc200, 133, {0x246b64, 0x246b6c, 0x246fa8, 0x246d24, 0x246a70}}, /* 53 */
    {0x3caf50, 0x3cbf80, 137, {0x246b24, 0x246b2c, 0x246fd8, 0x246ce4, 0x246a30}}, /* 54 */
    {0x3cb190, 0x3cc200, 134, {0x246b54, 0x246b5c, 0x246eb8, 0x246d14, 0x246a60}}, /* 55 */
#else
    {0x3c3010, 0x3c4080, 135, {0x246cb4, 0x246cbc, 0x247148, 0x246e74, 0x246bc0}}, /* 40 */
    {0x3c2650, 0x3c3680, 150, {0x246cd4, 0x246cdc, 0x247188, 0x246e94, 0x246be0}}, /* 41 */
    {0x3ba550, 0x3bb580, 139, {0x246cd4, 0x246cdc, 0x247188, 0x246e94, 0x246be0}}, /* 42 */
    {0x3ba310, 0x3bb380, 133, {0x246ce4, 0x246cec, 0x247128, 0x246ea4, 0x246bf0}}, /* 43 */
    {0x3ba090, 0x3bb100, 137, {0x246ca4, 0x246cac, 0x247158, 0x246e64, 0x246bb0}}, /* 44 */
    {0x3ba2d0, 0x3bb300, 134, {0x246cd4, 0x246cdc, 0x247038, 0x246e94, 0x246be0}}, /* 45 */
    {0x3ca850, 0x3cb880, 105, {0x246c74, 0x246c7c, 0x247068, 0x246e34, 0x246b80}}, /* 46 */
    {0x3cac50, 0x3cbc80, 108, {0x246cc4, 0x246ccc, 0x247098, 0x246e84, 0x246bd0}}, /* 47 */
    {0x3cb3d0, 0x3cc400, 106, {0x246d44, 0x246d4c, 0x247138, 0x246f04, 0x246c50}}, /* 48 */
    {0x3ca950, 0x3cb980, 108, {0x246c74, 0x246c7c, 0x2470d8, 0x246e34, 0x246b80}}, /* 49 */
    {0x3d4010, 0x3d5080, 135, {0x246cb4, 0x246cbc, 0x247148, 0x246e74, 0x246bc0}}, /* 50 */
    {0x3d3650, 0x3d4680, 150, {0x246cd4, 0x246cdc, 0x247188, 0x246e94, 0x246be0}}, /* 51 */
    {0x3cb550, 0x3cc580, 139, {0x246cd4, 0x246cdc, 0x247188, 0x246e94, 0x246be0}}, /* 52 */
    {0x3cb310, 0x3cc380, 133, {0x246ce4, 0x246cec, 0x247128, 0x246ea4, 0x246bf0}}, /* 53 */
    {0x3cb090, 0x3cc100, 137, {0x246ca4, 0x246cac, 0x247158, 0x246e64, 0x246bb0}}, /* 54 */
    {0x3cb2d0, 0x3cc300, 134, {0x246cd4, 0x246cdc, 0x247038, 0x246e94, 0x246be0}}, /* 55 */
#endif
};
// clang-format on

/* A map's level with one player here is 40 to 49, and ten more with two (50 to 55). */
#define FIRST_SPLIT_LEVEL 50
#define SPLIT_LEVELS 10

/* func_L39_0063FDA8 and func_L39_006729B0 read 25 descriptors of 0x80 bytes.
 * Only append the named scalar fields, in guest (little-endian) representation.
 * Each pass covers the rules and every weapon. The server rotates through five
 * interleaved groups of class IDs and the corresponding regional damage globals.
 * 10 + 2 + 33 + 25 * 25 + 30 * 4 fits 800 even on the largest map.
 * The tables are those of `map`, the loaded program. The map byte is the number the program has
 * with one player here: consoles with one and with two players must agree in one match.
 * A custom map adds its own proof (mp_map_store.h), so players with other files do not agree. */
static void integrity_hash(uint8_t reply[32], const uint8_t challenge[42], int map, gaddr gs) {
    const struct map_tables* tables = &integrity_maps[map - 40];
    const unsigned sample = challenge[1];
    uint8_t data[800 + RAC3_MAP_PROOF];

    memcpy(data, challenge, 10);
    /* The split-screen program of a map holds the same sampled data. */
    data[10] = (uint8_t)(map >= FIRST_SPLIT_LEVEL ? map - SPLIT_LEVELS : map);
    data[11] = (uint8_t)rac3_mp_fix_flags();
    memcpy(data + 12, G(gs + 0x17C), 2);
    memcpy(data + 14, G(gs + 0x180), 30);
    data[44] = GREF(uint8_t, gs + 0x19F);
    unsigned n = 45;

    for (unsigned i = 0; i < 25; ++i) {
        const gaddr item = tables->gadgets + 128 * i;

        memcpy(data + n, G(item + 4), 4); /* primary and secondary classes */
        data[n + 4] = GREF(uint8_t, item + 8);
        data[n + 5] = GREF(uint8_t, item + 11);
        memcpy(data + n + 6, G(item + 0x1E), 2);
        data[n + 8] = GREF(uint8_t, item + 0x21);
        memcpy(data + n + 9, G(item + 0x24), 8);
        memcpy(data + n + 17, G(item + 0x30), 8);
        n += 25;
    }

    for (unsigned i = sample; i < tables->class_count; i += 5) {
        memcpy(data + n, G(tables->classes + i * 12), 4);
        n += 4;
    }

    if (rac3_map_store_proof(data + n)) {
        n += RAC3_MAP_PROOF;
    }

    mp_blake2b(reply, challenge + 10, data, n);
#ifdef RAC3_PAL
    data[11] = 1;
#else
    data[11] = 2;
#endif
    memcpy(data + 12, G(tables->damage[sample]), 4);
    mp_blake2b(reply + 16, challenge + 10, data, 16);
}

/* A challenge may arrive during the blocking load. Keep only this room's pending
 * work and never follow a server-provided address or length. */
void mp_net_integrity_receive(reader* r) {
    struct integrity_check* check = &room.integrity;

    if (!r->n) {
        return;
    }

    const int op = mp_net_rd_u8(r);

    /* As for STATE_GENERATION, TLS can get ahead of a late join's queued INFO/SLOTS. */
    if (op == FAIR_GENERATION && (r->n == 4 || (r->n == 5 && r->p[4] <= 1))) {
        if (room.in || lobby.join_waiting || lobby.create_waiting) {
            mp_fairplay_start((uint32_t)mp_net_rd_i32(r));
            dme.fair_activity = dme.fair_generation && r->n && mp_net_rd_u8(r);
        }

        return;
    }

    if (!room.in) {
        return;
    }

    if (op == 3 && r->n == 8 && !memcmp(r->p, check->challenge + 2, 8)) {
        check->waiting = check->pending = 0;
    } else if ((op == 0 || op == 1) && r->n == sizeof check->challenge && r->p[0] == 1
               && r->p[1] < 5) {
        memcpy(check->challenge, r->p, sizeof check->challenge);
        check->pending = 1;
        check->waiting = op == 0;
    } else if (mp_net_log()) {
        rac3_mp_log(
            "[warning] rac3: integrity drop session=%d op=%d size=%zu\n", srv.session, op, r->n
        );
    }
}

/* func_L39_00575CC8 may release slot zero once everybody has loaded. Share
 * the hero barrier for the first vote. Periodic checks never stop the map. */
int mp_net_integrity_ready(gaddr settings) {
    struct integrity_check* check = &room.integrity;

    if (check->pending) {
        const int map = openrac_game_loaded_overlay();

        if (map >= 40 && map <= 55 && mp_net_srv_room(46)) {
            uint8_t digests[32];

            integrity_hash(digests, check->challenge, map, settings);
            mp_net_srv_begin(PACKET_INTEGRITY, 2);
            mp_net_srv_bytes(check->challenge + 2, 8);
            mp_net_srv_bytes(digests, sizeof digests);
            mp_net_srv_end();
            check->pending = 0;

            if (mp_net_log()) {
                rac3_mp_log(
                    "[info] rac3: integrity reply session=%d client=%d map=%d sample=%d flags=%d\n",
                    srv.session,
                    mp_net_room_index_of(srv.session),
                    map,
                    check->challenge[1],
                    rac3_mp_fix_flags()
                );
            }
        }
    }

    return !check->waiting;
}
