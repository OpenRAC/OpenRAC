/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The game's custom online maps (docs/port/MULTIPLAYER_MAPS.md): downloads the room's map, keeps it
 * in the player's data folder, checks it, and puts it over the base map when the match loads. One
 * map at a time. Called on the game thread; the download runs on its own thread. mp_map_store.cpp. */
#ifndef RAC3_MP_MAP_STORE_H
#define RAC3_MP_MAP_STORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The states of a map, as the protocol sends them: 0 to 100 is the percent downloaded. */
#define RAC3_MAP_READY 200
#define RAC3_MAP_FAILED 201

/* The largest map file, in bytes. */
#define RAC3_MAP_MOST_BYTES (32u << 20)

/* A map and the server that has it. */
typedef struct {
    uint8_t digest[32]; /* the file's SHA-256 */
    uint32_t size;      /* the file's, in bytes */
    int base;           /* the disc's map it stands on, 40 to 49 */
    char host[254];
    int port;
    char key[65];       /* the server's TLS key; no other server may answer */
    uint8_t ticket[16]; /* this session's right to download */
} rac3_map_offer;

/* Gets the map of `offer` ready: from the player's folder, else from the server. A second call for
 * the same map only renews its server and ticket. A call for another map drops the one before. */
void rac3_map_store_want(const rac3_map_offer* offer);

/* Drops the wanted map: its download stops. A file that is there stays. */
void rac3_map_store_forget(void);

/* Returns the state of the wanted map, or 0 without one. */
int rac3_map_store_state(void);

/* The match loads level `level`: when it is the wanted map's base and the map is ready, the map goes
 * over it from here on. Any other level is the disc's again. Returns whether a custom map is on. */
int rac3_map_store_enter(int level);

/* Puts the map into the gameplay data just unpacked at `file`, `size` bytes with room for `room`.
 * Nothing changes when no custom map is on. */
void rac3_map_store_gameplay(uint8_t* file, size_t size, size_t room);

/* Writes the map's solid ground to `ground`, which has room for `room` bytes, from the level data
 * just unpacked at `level`. `header` is the level's own list of its parts, 48 words. Returns the
 * ground's size, 0 when the disc's stays. */
size_t rac3_map_store_ground(
    const uint8_t* header, const uint8_t* level, size_t size, uint8_t* ground, size_t room
);

/* What the players of a match compare: the map's SHA-256 and a byte that says which of its parts
 * went in. Returns 0, and writes nothing, when no custom map is on. */
#define RAC3_MAP_PROOF 33
int rac3_map_store_proof(uint8_t proof[RAC3_MAP_PROOF]);

/* Returns a number that names the wanted map once it is ready, another for each map, else 0. */
uint32_t rac3_map_store_serial(void);

/* Copies the wanted map's menu picture to `bytes`: 256 colours of 4 bytes, as the console keeps
 * them (128 is solid), then a byte for each pixel. It is the photo (256 x 128), or the plan from
 * above (256 x 256) with `plan`. Returns 0 when the map has none or is not ready. */
int rac3_map_store_picture(int plan, uint8_t* bytes);

#ifdef __cplusplus
}
#endif

#endif /* RAC3_MP_MAP_STORE_H */
