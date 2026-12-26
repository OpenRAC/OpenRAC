/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The walking graph of mp_bot_nav.h. The map is cut into square cells seen from above; a cell has a
 * node for each floor found in it. From a node the eight cells around are tried: a ray down finds
 * the floor there, and level rays at the body's height say whether the way is open. A floor a
 * little higher is walked to, a higher one is jumped to, a lower one is dropped to, which is a way
 * in one direction only.
 *
 * A way is found with A*. A node where bots died or stuck costs more, so the next way goes around
 * it: lava and pits need no list of the map's own. */
#include "mp_bot_nav.h"

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mp_bot.h"
#include "mp_log.h"
#include "mp_ping.h"
#include "mp_ray.h"
#include "openrac/game_host.h"
#include "openrac/kept_data.h"
#include "rac3_version.h"

/* The side of a cell, in the game's units; a player is about one unit wide (measured). */
#define CELL_SIDE 1.5f
/* The collision's cube is 1,024 units a side (seen in game code: coll_line). */
#define WORLD_SIDE 1024.0f
#define CELLS_ACROSS 683
/* The most nodes the graph holds; the largest map needs about a third (measured). */
#define NODES_MOST 110000
#define NO_NODE (-1)
#define NEIGHBOURS 8

/* Heights over the floor: what a walk steps over, what a double jump reaches, how far a drop goes,
 * and the two at which a body needs a free way. All but the drop are the hero's (measured). */
#define STEP_UP 1.0f
#define JUMP_UP 3.2f
#define DROP_DOWN 14.0f
#define KNEE_HEIGHT 0.9f
#define HEAD_HEIGHT 1.7f
/* A player's feet are at most this far over the floor. */
#define STAND_FALL 2.0f
/* Two floors of one cell nearer than this are one. */
#define SAME_FLOOR 1.0f

/* The most cells a double jump crosses, and how much lower or higher it lands (measured). */
#define GAP_CELLS 4
#define GAP_UP 1.0f
#define GAP_DOWN 4.0f

/* The rays of one tick: many in the first seconds of a map, few after them. */
#define RAYS_AT_FIRST 500
#define RAYS_LATER 150
#define FIRST_TICKS 600
/* The bots of one machine learn a map together: the first one does the work and keeps the graph, the
 * others go slowly and look for its file this often. */
#define RAYS_WAITING 40
#define KEPT_EVERY 120
/* A graph that grew by this share of its nodes is kept again. */
#define KEPT_GROWTH 0.05f
/* Fewer nodes than this are a ledge, not a map. */
#define KEPT_LEAST 1000
/* The kept file's mark: another number for another struct node or other rules of what a way is. */
#define KEPT_VERSION 0x4E415602u

/* What a jump, a drop and a bad place add to the way's length, in units. */
#define JUMP_COST 3.0f
#define DROP_COST 1.0f
/* What a pad costs, and how far under its end the floor is looked for. */
#define LINK_COST 6.0f
#define LINK_FALL 30.0f
#define BAD_COST 25.0f
#define BAD_MOST 4
/* What each unit in a turret's reach adds, for each turret. */
#define WATCH_COST 1.0f
/* What each side of a place costs that has a wall or no floor. */
#define RIM_COST 0.6f

/* The seed's likes: the cells of an area on each side, and how much dearer the worst area is. A way
 * is at most this much longer than the shortest. */
#define AREA_CELLS 10
/* What a floor can be that takes a life (seen in game code: hero_surface_update_mp), and level 39's
 * height under which a fall does (seen in game code: collision_load). */
#define MATERIAL_WATER 0
#define MATERIAL_LAVA 11
#define MATERIAL_MUD 13
#define DEATH_HEIGHT RAC3_LADDR(39, 0x0024BC30u)
#define TASTE 0.7f

/* One floor of one cell. */
struct node {
    float z;
    int16_t x, y;           /* The cell. */
    int32_t below;          /* The next node of the same cell, NO_NODE for the last. */
    int32_t to[NEIGHBOURS]; /* The node each way leads to, NO_NODE for none. */
    uint8_t jump;           /* A bit for each way that needs a jump. */
    uint8_t bad;            /* How often a bot came to grief here, BAD_MOST at most. */
    uint8_t link;           /* The pad here, its number in nav.links plus 1, or 0. */
    uint8_t watched;        /* How many turrets reach this place. */
};

static const int8_t sides[NEIGHBOURS][2] =
    {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
/* The side that leads back from each side. */
static const uint8_t back[NEIGHBOURS] = {1, 0, 3, 2, 7, 6, 5, 4};

static struct {
    struct node* nodes;
    int32_t* cells; /* The first node of each cell. */
    int count;
    int next;       /* The first node whose ways are untried: they are tried in the order found. */
    int ticks;      /* Since the map was loaded. */
    int rays;       /* Left in this tick. */
    uint32_t taste; /* The seed of the likes. */
    uint64_t mark;  /* The map's mark, 0 before it is known. */
    int kept;       /* The nodes of the graph that was last read or kept. */
    struct mp_nav_link links[MP_NAV_LINKS];
    int32_t link_to[MP_NAV_LINKS]; /* The node each pad leads to. */
    int link_count;
    int links_new; /* The pads have no nodes yet. */
    int map;       /* The map it was made for. */
    /* A*'s own: the length so far, the node before, the heap and each node's search number. */
    float* length;
    int32_t* before;
    int32_t* heap;
    float* rank;
    uint32_t* seen;
    uint32_t search;
    int heap_count;
} nav;

/* What a kept graph starts with; its nodes follow. */
struct kept_head {
    uint32_t version;
    int32_t count;
    uint64_t mark; /* The map's (mp_ray_map_mark). */
};

/* ---- Rays ---- */

/* Returns 1 when a ray may go through `place`: the collision has nothing outside its cube. */
static int in_world(const float place[3]) {
    /* A comparison with a number that is not one is false, so it counts as outside. */
    for (int k = 0; k < 3; k++) {
        /* A place outside the world, or one that is no number, has no floor. */
        if (!(place[k] > 1.0f && place[k] < WORLD_SIDE - 1.0f)) {
            return 0;
        }
    }

    return 1;
}

/* Starts casting rays through the loaded map. Returns 0 when there is none. */
static int rays_begin(void) {
    return mp_ray_begin(mp_ping_line(openrac_game_loaded_overlay()));
}

/* Returns 1 when nothing solid is between two places at `height` over them. */
static int open_at(const float from[3], const float to[3], float height) {
    const float a[3] = {from[0], from[1], from[2] + height};
    const float b[3] = {to[0], to[1], to[2] + height};
    float hit[3];

    /* What is outside the map cannot be crossed. */
    if (!in_world(a) || !in_world(b)) {
        return 0;
    }

    nav.rays--;

    return !mp_ray_cast(a, b, 0, hit);
}

/* Returns 1 when a floor of the map's material `material` at the height `z` ends a life. */
static int deadly_floor(int material, float z) {
    return material == MATERIAL_WATER || material == MATERIAL_LAVA || material == MATERIAL_MUD
           || z <= GREF(float, OPENRAC_LDATA(39, DEATH_HEIGHT));
}

/* Finds the floor under (`x`, `y`) between the heights `from` and `to`. Returns 0 for none. */
static int floor_under(float x, float y, float from, float to, float* z) {
    const float a[3] = {x, y, from};
    const float b[3] = {x, y, to > 2.0f ? to : 2.0f};
    float hit[3];

    /* A cell at the edge of the cube has no floor. */
    if (!in_world(a) || !in_world(b) || a[2] <= b[2]) {
        return 0;
    }

    nav.rays--;

    /* There is no floor below. */
    if (!mp_ray_cast(a, b, 0, hit)) {
        return 0;
    }

    /* Nobody stands on what kills. */
    if (deadly_floor(mp_ray_material(), hit[2])) {
        return 0;
    }

    *z = hit[2];

    return 1;
}

int mp_nav_clear(const float from[3], const float to[3]) {
    /* Without a map nothing is in the way, and nothing is seen either. */
    if (!rays_begin()) {
        return 0;
    }

    const int clear = open_at(from, to, 0.0f);

    mp_ray_end();

    return clear;
}

int mp_nav_step(const float from[3], const float to[3], float fall) {
    float z;

    /* Without a map no step is known to be bad. */
    if (!rays_begin()) {
        return 1;
    }

    const int safe = open_at(from, to, 0.0f) && floor_under(to[0], to[1], to[2], to[2] - fall, &z);

    mp_ray_end();

    return safe;
}

/* ---- The graph ---- */

void mp_nav_reset(void) {
    free(nav.nodes);
    free(nav.cells);
    free(nav.length);
    free(nav.before);
    free(nav.heap);
    free(nav.rank);
    free(nav.seen);
    memset(&nav, 0, sizeof nav);
}

/* Makes an empty graph for the loaded map. Returns 0 without the memory. */
static int make_graph(void) {
    const uint32_t taste = nav.taste;

    const size_t cells = (size_t)CELLS_ACROSS * CELLS_ACROSS;

    mp_nav_reset();
    nav.nodes = malloc(NODES_MOST * sizeof *nav.nodes);
    nav.cells = malloc(cells * sizeof *nav.cells);
    nav.length = malloc(NODES_MOST * sizeof *nav.length);
    nav.before = malloc(NODES_MOST * sizeof *nav.before);
    nav.heap = malloc(NODES_MOST * sizeof *nav.heap);
    nav.rank = malloc(NODES_MOST * sizeof *nav.rank);
    nav.seen = calloc(NODES_MOST, sizeof *nav.seen);

    /* Without memory the bots have no graph. */
    if (!nav.nodes || !nav.cells || !nav.length || !nav.before || !nav.heap || !nav.rank
        || !nav.seen) {
        mp_nav_reset();
        return 0;
    }

    memset(nav.cells, 0xFF, cells * sizeof *nav.cells); /* NO_NODE in every cell. */
    nav.map = openrac_game_loaded_overlay();
    nav.taste = taste;

    return 1;
}

/* Returns the first node of cell (`x`, `y`)'s list, or null outside the map. */
static int32_t* cell_at(int x, int y) {
    return x >= 0 && y >= 0 && x < CELLS_ACROSS && y < CELLS_ACROSS
               ? &nav.cells[y * CELLS_ACROSS + x]
               : NULL;
}

/* Writes the place of node `n`, the middle of its cell, to `out`. */
static void node_place(int n, float out[3]) {
    out[0] = ((float)nav.nodes[n].x + 0.5f) * CELL_SIDE;
    out[1] = ((float)nav.nodes[n].y + 0.5f) * CELL_SIDE;
    out[2] = nav.nodes[n].z;
}

/* Returns the node of the floor at height `z` in a cell, made when it is new. NO_NODE when the
 * graph is full. */
static int node_at(int x, int y, float z) {
    int32_t* cell = cell_at(x, y);

    /* No node is in this cell. */
    if (cell == NULL) {
        return NO_NODE;
    }

    /* The floor may be known already. */
    for (int32_t n = *cell; n != NO_NODE; n = nav.nodes[n].below) {
        /* Two nodes this near in height are the same floor. */
        if (fabsf(nav.nodes[n].z - z) < SAME_FLOOR) {
            return n;
        }
    }

    /* A full graph still leads everywhere it has reached. */
    if (nav.count == NODES_MOST) {
        return NO_NODE;
    }

    struct node* made = &nav.nodes[nav.count];

    memset(made, 0, sizeof *made);
    memset(made->to, 0xFF, sizeof made->to); /* NO_NODE each way. */
    made->z = z;
    made->x = (int16_t)x;
    made->y = (int16_t)y;
    made->below = *cell;
    *cell = nav.count;

    return nav.count++;
}

/* Links node `n` to the floor at `z` of cell (`x`, `y`), and back when a walk does both. */
static void link_nodes(int n, int side, int x, int y, float z, int jump) {
    const int to = node_at(x, y, z);

    nav.nodes[n].to[side] = to;

    /* A step up needs a jump, and a small one can be walked. */
    if (jump) {
        nav.nodes[n].jump |= (uint8_t)(1u << side);
    } else if (to != NO_NODE && nav.nodes[n].z - z <= STEP_UP
               && nav.nodes[to].to[back[side]] == NO_NODE) {
        nav.nodes[to].to[back[side]] = n;
    }
}

/* Looks for a floor beyond a gap: the side has none, but a jump from the edge reaches one. */
static void try_gap(int n, int side) {
    float here[3];

    node_place(n, here);

    const float above[3] = {here[0], here[1], here[2] + JUMP_UP - 1.0f};

    /* A diagonal cell is longer than a straight one. */
    for (int k = 2; k <= (side < 4 ? GAP_CELLS : GAP_CELLS - 1); k++) {
        const int x = nav.nodes[n].x + k * sides[side][0], y = nav.nodes[n].y + k * sides[side][1];

        const float over[3] =
            {((float)x + 0.5f) * CELL_SIDE, ((float)y + 0.5f) * CELL_SIDE, above[2]};
        float z;

        /* A wall ends the jump. */
        if (!open_at(above, over, 0.0f)) {
            return;
        }

        /* A floor on the other side makes the gap a jump. */
        if (floor_under(over[0], over[1], over[2], here[2] - GAP_DOWN, &z)
            && z - here[2] <= GAP_UP) {
            link_nodes(n, side, x, y, z, 1);
            return;
        }
    }
}

/* Tries the way from node `n` to the side `side`. */
static void try_side(int n, int side) {
    /* The other node's walk was found to go both ways. */
    if (nav.nodes[n].to[side] != NO_NODE) {
        return;
    }

    const int x = nav.nodes[n].x + sides[side][0], y = nav.nodes[n].y + sides[side][1];
    const float middle_x = ((float)x + 0.5f) * CELL_SIDE, middle_y = ((float)y + 0.5f) * CELL_SIDE;

    float here[3], there[3] = {middle_x, middle_y, 0};

    node_place(n, here);

    /* A walk first: the floor is found from the body's height, so what hangs over it is not. */
    const int floor =
        floor_under(middle_x, middle_y, here[2] + HEAD_HEIGHT, here[2] - DROP_DOWN, &there[2]);

    /* The way must be free at the height of the body. */
    if (floor && there[2] - here[2] <= STEP_UP) {
        const float over[3] = {middle_x, middle_y, fmaxf(here[2], there[2])};

        /* A body crosses at its knee and its head. */
        if (open_at(here, over, KNEE_HEIGHT) && open_at(here, over, HEAD_HEIGHT)) {
            link_nodes(n, side, x, y, there[2], 0);

            /* A deep drop may be a gap with a floor behind it. */
            if (here[2] - there[2] > GAP_DOWN) {
                nav.nodes[n].to[side] = NO_NODE;
                try_gap(n, side);

                /* The way was free, so the two places join. */
                if (nav.nodes[n].to[side] == NO_NODE) {
                    link_nodes(n, side, x, y, there[2], 0);
                }
            }

            return;
        }
    }

    const float above[3] = {here[0], here[1], here[2] + JUMP_UP};

    /* Then a jump: up first, which a ceiling stops, and over. */
    if (floor_under(middle_x, middle_y, here[2] + JUMP_UP + KNEE_HEIGHT, here[2], &there[2])
        && there[2] - here[2] <= JUMP_UP && open_at(here, above, KNEE_HEIGHT)) {
        const float over[3] = {middle_x, middle_y, above[2]};

        /* What blocks the knees but not the head can be jumped on. */
        if (open_at(above, over, KNEE_HEIGHT)) {
            link_nodes(n, side, x, y, there[2], 1);
            return;
        }
    }

    /* Where the floor ends there can be a gap to jump over. */
    if (!floor) {
        try_gap(n, side);
    }
}

/* Adds the floor at most `fall` under `place` to the graph. Returns its node, or NO_NODE. */
static int add_place(const float place[3], float fall) {
    const int x = (int)(place[0] / CELL_SIDE), y = (int)(place[1] / CELL_SIDE);
    float z;

    /* The cell's middle can be over an edge the player stands beside. */
    if (!floor_under(
            ((float)x + 0.5f) * CELL_SIDE,
            ((float)y + 0.5f) * CELL_SIDE,
            place[2] + HEAD_HEIGHT,
            place[2] - fall,
            &z
        )) {
        return NO_NODE;
    }

    return node_at(x, y, z);
}

/* ---- The pads ---- */

void mp_nav_links(const struct mp_nav_link* links, int count) {
    const size_t bytes = (size_t)count * sizeof *links;

    /* The same pads as before have their nodes. */
    if (count == nav.link_count && memcmp(links, nav.links, bytes) == 0) {
        return;
    }

    memcpy(nav.links, links, bytes);
    nav.link_count = count;
    nav.links_new = 1;
}

/* Finds the nodes of the pads and of the places they lead to. */
static void place_links(void) {
    nav.links_new = 0;

    /* The pads may be others than before. */
    for (int n = 0; n < nav.count; n++) {
        nav.nodes[n].link = 0;
    }

    /* Both ends of a pad become places of the graph. */
    for (int i = 0; i < nav.link_count; i++) {
        const int from = add_place(nav.links[i].from, STAND_FALL);

        nav.link_to[i] = add_place(nav.links[i].to, LINK_FALL);

        /* A pad in the air, or one that leads to no floor, is no way. */
        if (from != NO_NODE && nav.link_to[i] != NO_NODE) {
            nav.nodes[from].link = (uint8_t)(i + 1);
        }
    }
}

/* ---- The kept graph ---- */

/* Writes the kept graph's name to `out`. */
static void kept_name(char out[40]) {
    snprintf(out, 40, "rac3-bots-%016" PRIx64, nav.mark);
}

/* Returns 1 when each of `count` nodes read from a file is one the search can use. */
static int nodes_sound(const struct node* nodes, int count) {
    /* Each number in the file is checked before it is used. */
    for (int n = 0; n < count; n++) {
        const struct node* node = &nodes[n];

        /* A place outside the map. */
        if (cell_at(node->x, node->y) == NULL || !(node->z > 0.0f && node->z < WORLD_SIDE)) {
            return 0;
        }

        /* A way to nowhere. */
        for (int side = 0; side < NEIGHBOURS; side++) {
            /* A neighbour must exist. */
            if (node->to[side] < NO_NODE || node->to[side] >= count) {
                return 0;
            }
        }
    }

    return 1;
}

/* Takes the graph that an earlier match or another bot kept. Returns 0 for none. */
static int read_kept(void) {
    const size_t most = sizeof(struct kept_head) + NODES_MOST * sizeof(struct node);
    unsigned char* data = malloc(most);
    struct kept_head head;
    char name[40];

    /* There is no kept graph. */
    if (data == NULL) {
        return 0;
    }

    kept_name(name);

    const size_t size = openrac_kept_data_read(name, data, most);

    memset(&head, 0, sizeof head);
    memcpy(&head, data, size < sizeof head ? 0 : sizeof head);

    const int usable = size >= sizeof head && head.version == KEPT_VERSION && head.mark == nav.mark
                       && head.count > 0 && head.count <= NODES_MOST
                       && size == sizeof head + (size_t)head.count * sizeof(struct node);

    /* A damaged file is as good as none. */
    if (usable) {
        memcpy(nav.nodes, data + sizeof head, (size_t)head.count * sizeof(struct node));
    }

    free(data);

    /* The bot's own few nodes are gone by now, so a bad graph leaves an empty one. */
    if (!usable) {
        return 0;
    }

    const int sound = nodes_sound(nav.nodes, head.count);

    nav.count = sound ? head.count : 0;
    nav.next = nav.count;
    nav.kept = nav.count;
    nav.links_new = nav.link_count > 0;
    memset(nav.cells, 0xFF, (size_t)CELLS_ACROSS * CELLS_ACROSS * sizeof *nav.cells);

    /* Each cell's list anew. */
    for (int n = 0; n < nav.count; n++) {
        int32_t* cell = cell_at(nav.nodes[n].x, nav.nodes[n].y);

        nav.nodes[n].below = *cell;
        nav.nodes[n].bad = 0;
        nav.nodes[n].watched = 0;
        nav.nodes[n].link = 0;
        *cell = n;
    }

    return sound;
}

/* Keeps the grown graph for the other bots and the next match. */
static void keep(void) {
    const size_t bytes = (size_t)nav.count * sizeof(struct node);
    const struct kept_head head = {KEPT_VERSION, nav.count, nav.mark};
    unsigned char* data = malloc(sizeof head + bytes);
    char name[40];

    nav.kept = nav.count;

    /* Without memory the graph is not kept, and the next match makes it again. */
    if (data == NULL) {
        return;
    }

    memcpy(data, &head, sizeof head);
    memcpy(data + sizeof head, nav.nodes, bytes);
    kept_name(name);
    openrac_kept_data_write(name, data, sizeof head + bytes);
    free(data);
}

void mp_nav_grow(const float place[3]) {
    /* Another map has other floors. */
    if (nav.map != openrac_game_loaded_overlay() && !make_graph()) {
        return;
    }

    /* There is no graph to grow, or the level has no collision yet. */
    if (nav.nodes == NULL || !rays_begin()) {
        return;
    }

    /* What somebody learned before is learned. */
    if (nav.mark == 0) {
        nav.mark = mp_ray_map_mark();
        read_kept();
    } else if (nav.kept == 0 && mp_bot_number() > 0 && nav.ticks % KEPT_EVERY == 0) {
        read_kept();
    }

    const int waits = nav.kept == 0 && mp_bot_number() > 0;

    nav.rays = waits ? RAYS_WAITING : nav.ticks < FIRST_TICKS ? RAYS_AT_FIRST : RAYS_LATER;
    nav.ticks++;
    add_place(place, STAND_FALL);

    /* Where a pad leads is a place to grow from too. */
    if (nav.links_new) {
        place_links();
    }

    /* Each node once, in the order found, until this tick's rays are used. */
    while (nav.next < nav.count && nav.rays > 0) {
        /* Each place is tried in all eight ways. */
        for (int side = 0; side < NEIGHBOURS; side++) {
            try_side(nav.next, side);
        }

        nav.next++;
    }

    /* The whole map, or a good part more of it than the kept graph has. */
    if (nav.next == nav.count && nav.count >= KEPT_LEAST
        && (float)(nav.count - nav.kept) > KEPT_GROWTH * (float)nav.count) {
        keep();
        rac3_mp_log("[info] rac3: the bots' map has %d places\n", nav.count);
    }

    mp_ray_end();
}

int mp_nav_grown(void) {
    return nav.count > 0 && nav.next == nav.count;
}

/* How many cells around a place its node is looked for in. */
#define LOOK_AROUND 4
/* A floor this far above or below a place is hardly the one meant. */
#define HEIGHT_WEIGHT 2.0f

/* Returns the node nearest to `place`, or NO_NODE when none is near. */
static int nearest_node(const float place[3]) {
    const int x = (int)(place[0] / CELL_SIDE), y = (int)(place[1] / CELL_SIDE);
    int best = NO_NODE;
    float least = INFINITY;

    /* A square of cells around the place. */
    for (int dy = -LOOK_AROUND; dy <= LOOK_AROUND; dy++) {
        /* The cells around, as the hero can stand between two. */
        for (int dx = -LOOK_AROUND; dx <= LOOK_AROUND; dx++) {
            const int32_t* cell = cell_at(x + dx, y + dy);

            /* Every floor of the cell. */
            for (int32_t n = cell != NULL ? *cell : NO_NODE; n != NO_NODE; n = nav.nodes[n].below) {
                const float away = hypotf((float)dx, (float)dy) * CELL_SIDE
                                   + HEIGHT_WEIGHT * fabsf(nav.nodes[n].z - place[2]);

                /* The nearest so far. */
                if (away < least) {
                    least = away;
                    best = n;
                }
            }
        }
    }

    return best;
}

/* ---- A way ---- */

/* Puts node `n` into the heap, or moves it up when its rank has fallen. */
static void heap_push(int n) {
    int at = nav.heap_count++;

    /* Up, past every parent that ranks after it. */
    while (at > 0 && nav.rank[nav.heap[(at - 1) / 2]] > nav.rank[n]) {
        nav.heap[at] = nav.heap[(at - 1) / 2];
        at = (at - 1) / 2;
    }

    nav.heap[at] = n;
}

/* Takes the node with the lowest rank out of the heap. */
static int heap_pop(void) {
    const int top = nav.heap[0];
    const int last = nav.heap[--nav.heap_count];
    int at = 0;

    /* Down, past the lower child, until the last node fits. */
    for (;;) {
        int child = 2 * at + 1;

        /* No child: the place is found. */
        if (child >= nav.heap_count) {
            break;
        }

        /* The lower of the two. */
        if (child + 1 < nav.heap_count
            && nav.rank[nav.heap[child + 1]] < nav.rank[nav.heap[child]]) {
            child++;
        }

        /* Both rank after it. */
        if (nav.rank[nav.heap[child]] >= nav.rank[last]) {
            break;
        }

        nav.heap[at] = nav.heap[child];
        at = child;
    }

    nav.heap[at] = last;

    return top;
}

/* Returns the straight distance between two nodes. */
static float between(int a, int b) {
    float p[3], q[3];

    node_place(a, p);
    node_place(b, q);

    return sqrtf(
        (p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1])
        + (p[2] - q[2]) * (p[2] - q[2])
    );
}

void mp_nav_taste(uint32_t seed) {
    nav.taste = seed;
}

/* Returns how the seed likes the area of node `n`: 1 for best, up to 1 + TASTE. */
static float liking(int n) {
    uint32_t mix = nav.taste ^ ((uint32_t)(nav.nodes[n].x / AREA_CELLS) * 0x9E3779B1u)
                   ^ ((uint32_t)(nav.nodes[n].y / AREA_CELLS) * 0x85EBCA77u);

    mix ^= mix >> 15;
    mix *= 0x2C1B3C6Du;
    mix ^= mix >> 13;

    return 1.0f + TASTE * (float)(mix & 0xFFu) / 255.0f;
}

/* Returns how many sides of node `n` lead nowhere. The rim of a pit and the foot of a wall have
 * many: feet slip off the one and get caught at the other. */
static int closed_sides(int n) {
    int closed = 0;

    /* A place that was not tried yet may still be open everywhere. */
    if (n >= nav.next) {
        return 0;
    }

    /* A wall or a pit is on this side. */
    for (int side = 0; side < NEIGHBOURS; side++) {
        closed += nav.nodes[n].to[side] == NO_NODE;
    }

    return closed;
}

/* Returns what the way from node `n` to its side `side` costs. */
static float side_cost(int n, int side) {
    const int to = nav.nodes[n].to[side];
    const float watch = WATCH_COST * (float)nav.nodes[to].watched;
    float cost = between(n, to) * (liking(to) + watch) + BAD_COST * (float)nav.nodes[to].bad
                 + RIM_COST * (float)closed_sides(to);

    /* A jump is slower than the ground, and shows the bot to everybody. */
    if (nav.nodes[n].jump & (1u << side)) {
        cost += JUMP_COST;
    } else if (nav.nodes[to].z < nav.nodes[n].z - STEP_UP) {
        /* A drop has no way back. */
        cost += DROP_COST;
    }

    return cost;
}

/* Notes that the search for node `to` reached node `next` from node `n`, `length` from the start. */
static void reach(int n, int next, float length, int to) {
    /* A node reached before by a way no longer than this one keeps it. */
    if (nav.seen[next] == nav.search && nav.length[next] <= length) {
        return;
    }

    nav.seen[next] = nav.search;
    nav.length[next] = length;
    nav.before[next] = n;
    nav.rank[next] = length + between(next, to);
    heap_push(next);
}

/* Searches from node `from` to node `to`. Returns the node it reached that is nearest to `to`. */
static int search_way(int from, int to) {
    int best = from;
    float least = between(from, to);

    nav.search++;
    nav.heap_count = 0;
    nav.length[from] = 0;
    nav.before[from] = NO_NODE;
    nav.rank[from] = least;
    nav.seen[from] = nav.search;
    heap_push(from);

    /* Until the place is reached or nothing is left; a node can be in the heap more than once, so
     * the heap's own end stops it too. */
    while (nav.heap_count > 0) {
        const int n = heap_pop();
        const float left = between(n, to);

        /* The way can end near the place when no floor leads to it. */
        if (left < least) {
            least = left;
            best = n;
        }

        /* The goal is reached. */
        if (n == to) {
            break;
        }

        /* Each way out of the node. */
        for (int side = 0; side < NEIGHBOURS; side++) {
            const int next = nav.nodes[n].to[side];

            /* There is no way to this side, or no room for one more. */
            if (next == NO_NODE || nav.heap_count == NODES_MOST) {
                continue;
            }

            const float length = nav.length[n] + side_cost(n, side);

            reach(n, next, length, to);
        }

        const int link = nav.nodes[n].link;

        /* The pad that stands here. */
        if (link != 0 && nav.heap_count < NODES_MOST) {
            reach(n, nav.link_to[link - 1], nav.length[n] + LINK_COST, to);
        }
    }

    return best;
}

/* Writes to `out` how node `n` is reached from the node `before`. */
static void step_to(const struct node* before, int n, struct mp_nav_point* out) {
    out->step = MP_NAV_WALK;

    /* The side that leads here says how. */
    for (int side = 0; side < NEIGHBOURS; side++) {
        /* This side leads there. */
        if (before->to[side] == n) {
            out->step = before->jump & (1u << side) ? MP_NAV_JUMP : MP_NAV_WALK;
            return;
        }
    }

    /* No side does, so the pad did. */
    if (before->link != 0 && nav.link_to[before->link - 1] == n) {
        const struct mp_nav_link* link = &nav.links[before->link - 1];

        out->step = link->step;
        memcpy(out->pad, link->from, sizeof out->pad);
    }
}

int mp_nav_way(const float from[3], const float to[3], struct mp_nav_point* out) {
    /* No graph yet. */
    if (nav.count == 0 || nav.map != openrac_game_loaded_overlay()) {
        return 0;
    }

    const int start = nearest_node(from);
    int goal = nearest_node(to);

    /* The hero stands outside the graph. */
    if (start == NO_NODE) {
        return 0;
    }

    /* A place far from every known floor: the nearest of all of them is the goal. */
    if (goal == NO_NODE) {
        float least = INFINITY;

        /* The goal is the place nearest to the one asked for that a way leads to. */
        for (int n = 0; n < nav.count; n++) {
            float place[3];

            node_place(n, place);

            const float away = hypotf(place[0] - to[0], place[1] - to[1]) + fabsf(place[2] - to[2]);

            /* The nearest so far. */
            if (away < least) {
                least = away;
                goal = n;
            }
        }
    }

    const int end = search_way(start, goal);
    int length = 0;

    /* The way is known backwards: count it, then write its first part in order. */
    for (int n = end; n != NO_NODE && n != start; n = nav.before[n]) {
        length++;
    }

    const int points = length < MP_NAV_POINTS ? length : MP_NAV_POINTS;
    int at = length;

    /* From the goal back to the start. */
    for (int n = end; n != NO_NODE && n != start; n = nav.before[n]) {
        /* A long way's end is left for the next search. */
        if (--at >= points) {
            continue;
        }

        const struct node* before = &nav.nodes[nav.before[n]];

        node_place(n, out[at].at);
        step_to(before, n, &out[at]);
    }

    return points;
}

/* Counts one more turret at height `z` on each floor of cell (`x`, `y`). */
static void watch_cell(int x, int y, float z, float reach) {
    const int32_t* first = cell_at(x, y);

    /* Each floor of the cell that is not far above or below. */
    for (int32_t n = first != NULL ? *first : NO_NODE; n != NO_NODE; n = nav.nodes[n].below) {
        /* This one is in reach. */
        if (fabsf(nav.nodes[n].z - z) < reach && nav.nodes[n].watched < UINT8_MAX) {
            nav.nodes[n].watched++;
        }
    }
}

void mp_nav_watch(const struct mp_nav_watcher* watchers, int count) {
    /* No graph yet. */
    if (nav.count == 0) {
        return;
    }

    /* The turrets that fell or changed hands since the last time watch no more. */
    for (int n = 0; n < nav.count; n++) {
        nav.nodes[n].watched = 0;
    }

    /* Only the cells around each turret are looked at. */
    for (int i = 0; i < count; i++) {
        const struct mp_nav_watcher* w = &watchers[i];
        const int x = (int)(w->at[0] / CELL_SIDE), y = (int)(w->at[1] / CELL_SIDE);
        const int cells = (int)(w->reach / CELL_SIDE);

        /* A square with the turret in its middle. */
        for (int c = 0; c < (2 * cells + 1) * (2 * cells + 1); c++) {
            const int dx = c % (2 * cells + 1) - cells, dy = c / (2 * cells + 1) - cells;

            /* The corners of the square are out of reach. */
            if (dx * dx + dy * dy <= cells * cells) {
                watch_cell(x + dx, y + dy, w->at[2], w->reach);
            }
        }
    }
}

void mp_nav_avoid(const float place[3], float radius) {
    /* No graph yet. */
    if (nav.count == 0) {
        return;
    }

    /* The whole list: this happens a few times a match. */
    for (int n = 0; n < nav.count; n++) {
        float at[3];

        node_place(n, at);

        /* A place where bots got stuck costs more from now on. */
        if (hypotf(at[0] - place[0], at[1] - place[1]) < radius && fabsf(at[2] - place[2]) < JUMP_UP
            && nav.nodes[n].bad < BAD_MOST) {
            nav.nodes[n].bad++;
        }
    }
}

int mp_nav_random(unsigned number, float out[3]) {
    /* No graph yet. */
    if (nav.count == 0) {
        return 0;
    }

    node_place((int)(number % (unsigned)nav.count), out);

    return 1;
}
