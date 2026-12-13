/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * The bigger moby pool (rac1/host/moby_pool.c, PAL's table): while the level loader runs, the
 * gameplay header it named gets at least 768 spare slots as its decompression ends (but on the
 * three levels whose heap has no room); nothing else that is decompressed changes, nor the header
 * outside a run, and the loader's argument and result pass through, and each run is told as a new
 * moby array. And the tick's run list keeps its target list to 511 mobys, the rest still run.
 * With fix_bigger_moby_pool off, the disc's count stays and the list runs on as on a console. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Stops the test with the failed line and condition when `c` is false. */
#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #c);                                             \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include "../game/rac1/host/moby_pool.c"

/* Guest memory: the first 4 MB and the scratchpad, at their addresses. */
enum {
    RAM = 0x400000
};

/* Each run of the loader is a new moby array (boot.c's generation). */
static int rebuilt;

/* Counts each new moby array the pool tells of. */
void rac1_mobys_rebuilt(void) {
    ++rebuilt;
}

/* The guest's memory base, its size and the custom map, which the pool's code reads. */
uint8_t* openrac_guest_base;
uint32_t openrac_guest_ram_size = GUEST_RAM_SIZE; /* the console's 32 MiB arena */
const struct openrac_map_config* openrac_game_map;

/* Reserves the guest's address space and makes its first 4 MB and its scratchpad usable. */
static void map_guest(void) {
    const size_t span = GUEST_SCRATCHPAD + GUEST_SCRATCHPAD_SIZE;
#ifdef _WIN32
    uint8_t* p = VirtualAlloc(NULL, span, MEM_RESERVE, PAGE_NOACCESS);

    CHECK(p != NULL);
    CHECK(VirtualAlloc(p, RAM, MEM_COMMIT, PAGE_READWRITE) != NULL);
    CHECK(
        VirtualAlloc(p + GUEST_SCRATCHPAD, GUEST_SCRATCHPAD_SIZE, MEM_COMMIT, PAGE_READWRITE)
        != NULL
    );
#else
    uint8_t* p = mmap(NULL, span, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);

    CHECK(p != MAP_FAILED);
    CHECK(mprotect(p, RAM, PROT_READ | PROT_WRITE) == 0);
    CHECK(mprotect(p + GUEST_SCRATCHPAD, GUEST_SCRATCHPAD_SIZE, PROT_READ | PROT_WRITE) == 0);
#endif
    openrac_guest_base = p;
}

/* The relocation window; empty, so no address moves. */
gaddr openrac_relocate_low = 0, openrac_relocate_high = 0;

/* Returns `a` as it is: this test relocates nothing. */
gaddr openrac_relocate_data(gaddr a) {
    return a;
}

/* Returns `a` as it is, whatever level `from` names. */
gaddr openrac_relocate_level_data(int from, gaddr a) {
    (void)from;
    return a;
}

/* Imported classes (foreign_class.c): none in this test, so the pool runs as retail. */
void rac1_foreign_worlds_load(void) {}

/* Returns no imported classes. */
int rac1_foreign_class_count(void) {
    return 0;
}

/* The mods' eyes for the run list (world.c): none in this test. */
int rac1_moby_eyes(const float** xyz) {
    *xyz = 0;
    return 0;
}

/* The run list's record (world.c, play.c): the level's mobys current, one level load. */
int rac1_level_mobys_current(void) {
    return 1;
}

/* Returns one program load. */
uint32_t rac1_program_loads(void) {
    return 1;
}

/* The warnings the pool has given. */
static int warnings;

/* Counts a warning and drops its text. */
void openrac_game_warn(const char* message) {
    (void)message;
    ++warnings;
}

/* fix_bigger_moby_pool, as the player set it. */
static unsigned char fix_on = 1;

/* Returns the fix's byte, the only fix the pool asks for. */
const unsigned char* openrac_game_fix(const char* key) {
    CHECK(strcmp(key, "fix_bigger_moby_pool") == 0);
    return &fix_on;
}

/* The level load state, the gameplay header, another WAD and the header's moby section offset. */
enum {
    LOAD_STATE = 0x00173F00,
    HEADER = 0x100000,
    OTHER = 0x140000,
    SECTION = 0x2000
};

/* A gameplay header at `at`: the moby section at +SECTION, `placed` mobys and `spare` spare. */
static void header(gaddr at, int placed, int spare) {
    GREF(int, at + 0x44) = SECTION;
    GREF(int, at + SECTION) = placed;
    GREF(int, at + SECTION + 4) = spare;
}

/* Returns the spare moby count of the header at `at`. */
static int spare_of(gaddr at) {
    return GREF(int, at + SECTION + 4);
}

/* Checks that a custom map's spawn moves the hero only on its own level, after the sim digest. */
static void check_map_spawn(void) {
    struct openrac_map_config map = {"Arena", 9, {20.0f, 30.0f, 4.0f}, 1.25f, 1, 0};
    const gaddr first = HEADER + SECTION + 0x10;
    const gaddr hero = first + 0x78;

    header(HEADER, 2, 256);
    memset(G(first), 0, 2 * 0x78);
    GREF(int, first) = 0x78;
    GREF(int, hero) = 0x78;
    GREF(int, first + 0x18) = 500;
    GREF(float, first + 0x30) = 99.0f;
    GREF(float, hero + 0x30) = 132.0f;
    openrac_game_map = &map;
    GREF(int, 0x0015EE84u) = 8;
    g_header = HEADER;
    rac1_wad_decompressed(HEADER);
    CHECK(GREF(float, hero + 0x30) == 132.0f); /* another level is untouched */
    /* The level's sim digest, of the records as they came, for that level alone. */
    const uint32_t digest = rac1_sim_digest(8);

    CHECK(digest != 0 && rac1_sim_digest(map.level) == 0);
    GREF(int, 0x0015EE84u) = map.level;
    g_header = HEADER;
    rac1_wad_decompressed(HEADER);
    /* Read before a map's spawn moves the hero's record. */
    CHECK(rac1_sim_digest(map.level) == digest && rac1_sim_digest(8) == 0);
    CHECK(GREF(float, first + 0x30) == 99.0f); /* other classes are untouched */

    /* The spawn's x, y and z, each in its place. */
    for (unsigned axis = 0; axis < 3; ++axis) {
        CHECK(GREF(float, hero + 0x30 + axis * 4) == map.spawn[axis]);
    }

    CHECK(GREF(float, hero + 0x44) == map.heading);
    openrac_game_map = NULL;
    GREF(float, hero + 0x30) = 123.0f;
    g_header = HEADER;
    rac1_wad_decompressed(HEADER);
    CHECK(GREF(float, hero + 0x30) == 123.0f); /* normal campaign */
}

/* The loader as the game runs it: its header decompressed (with another WAD before it), the spare
 * count read as the C reads it. */
static int shipped, seen, other_seen, loads, last_arg;

/* Stands in for the loader: decompresses another WAD, then the header with `shipped` spare. */
gaddr func_L00_002422D8__hooked(int a0) {
    ++loads;
    last_arg = a0;
    header(OTHER, 7, 256);
    rac1_wad_decompressed(OTHER);
    other_seen = spare_of(OTHER);
    header(HEADER, 1569, shipped);
    rac1_wad_decompressed(HEADER);
    seen = spare_of(HEADER);

    return 0x01234560u;
}

/* `count` live mobys in an array at ARRAY, each active (drawn last tick), in no group, of class
 * slot i % 3, with mode 0x1000 on all but every tenth; the tick's run list built. */
enum {
    ARRAY = 0x200000,
    NEXT_TABLE = 0x001C8480
};

static gaddr run(int count) {
    memset(G(ARRAY), 0, (size_t)(count + 1) * 0x100u);

    /* Each moby of the array, live and active. */
    for (int i = 0; i < count; ++i) {
        const gaddr m = ARRAY + (gaddr)i * 0x100u;

        GREF(signed char, m + 0x21) = -1;
        GREF(unsigned char, m + 0x22) = (unsigned char)(i % 3);
        GREF(unsigned char, m + 0x31) = 1;
        GREF(unsigned short, m + 0x34) = i % 10 == 9 ? 0 : 0x1000;
    }

    GREF(unsigned char, ARRAY + (gaddr)count * 0x100u + 0x20) = 0xFF;
    GREF(gaddr, 0x00160018u) = ARRAY;
    GREF(gaddr, NEXT_TABLE) = 0xA5A5A5A5u;

    return func_0020E6B8();
}

/* How many mobys the run list starting at `first` links. */
static int run_length(gaddr first) {
    int n = 0;

    /* Follows the links at +0x28 until the null that ends the list. */
    for (gaddr m = first; m != 0; m = GREF(gaddr, m + 0x28)) {
        ++n;
    }

    return n;
}

/* The room CreateMoby has left: free slots (0xFE) count, used ones do not, and the slots from the
 * 0xFF mark to the pool's end are all free. */
static void check_pool_room(void) {
    enum {
        FIRST = 0x300000u,
        POOL_END = FIRST + 4 * 0x100u
    };

    GREF(gaddr, OPENRAC_DATA(RAC1_ADDR(0x0016001Cu))) = FIRST;
    GREF(gaddr, OPENRAC_DATA(RAC1_ADDR(0x00160020u))) = POOL_END;

    /* Every slot of the pool. */
    for (int i = 0; i < 4; i++) {
        GREF(uint8_t, FIRST + i * 0x100u + 0x20u) = 0x01; /* all in use */
    }

    CHECK(!rac1_moby_pool_room(1));
    GREF(uint8_t, FIRST + 0x100u + 0x20u) = 0xFE;
    CHECK(rac1_moby_pool_room(1) && !rac1_moby_pool_room(2));
    GREF(uint8_t, FIRST + 0x300u + 0x20u) = 0xFF; /* never used from here: one more */
    CHECK(rac1_moby_pool_room(2) && !rac1_moby_pool_room(3));
    GREF(gaddr, OPENRAC_DATA(RAC1_ADDR(0x0016001Cu))) = 0; /* no level */
    CHECK(!rac1_moby_pool_room(1));
}

/* Checks the spawn, the pool's room, the spare count by level and fix, and the run list. */
int main(void) {
    map_guest();
    check_map_spawn();
    check_pool_room();
    GREF(int, 0x0015EE84u) = 9; /* Gaspar */
    GREF(gaddr, LOAD_STATE + 4) = HEADER;

    /* A level's 256 become 768; a WAD decompressed elsewhere in the run keeps its own. */
    shipped = 256;
    CHECK(func_L00_002422D8(1) == 0x01234560u);
    CHECK(loads == 1 && last_arg == 1 && rebuilt == 1);
    CHECK(seen == 768 && other_seen == 256);
    CHECK(GREF(int, HEADER + SECTION) == 1569);

    /* Drek's fleet's 400 become 768 too; a count above 768 stays. */
    shipped = 400;
    func_L00_002422D8(0);
    CHECK(seen == 768 && last_arg == 0);
    shipped = 1000;
    func_L00_002422D8(0);
    CHECK(seen == 1000);

    /* Rilgar, Blarg Station and Quartu keep the disc's count: their heap has no room. */
    /* Every level of the game, 0 to 18. */
    for (int level = 0; level < 19; ++level) {
        GREF(int, 0x0015EE84u) = level;
        shipped = 256;
        func_L00_002422D8(0);
        CHECK(seen == (level == 5 || level == 6 || level == 15 ? 256 : 768));
    }

    GREF(int, 0x0015EE84u) = 9;

    /* Outside a loader run, the same header decompressed again stays as it is. */
    header(HEADER, 1569, 256);
    rac1_wad_decompressed(HEADER);
    CHECK(spare_of(HEADER) == 256);

    /* Each run raises the header its own load state names. */
    GREF(gaddr, LOAD_STATE + 4) = OTHER;
    shipped = 256;
    func_L00_002422D8(1);
    CHECK(seen == 256 && other_seen == 768);

    /* A tick with 100 mobys: the 90 with 0x1000 in the target table, in array order, NULL after;
     * the run list links all 100, class slot by class slot. */
    GREF(gaddr, 0x70000700u) = 0xA5A5A5A5u; /* past retail's 224 class slots */
    gaddr first = run(100);

    CHECK(run_length(first) == 100 && first == ARRAY);
    CHECK(GREF(gaddr, 0x70000700u) == 0xA5A5A5A5u); /* the console's arena leaves it alone */
    CHECK(GREF(gaddr, 0x001C7C80u) == ARRAY && GREF(gaddr, 0x001C7C80u + 4) == ARRAY + 0x100);
    CHECK(GREF(gaddr, 0x001C7C80u + 9 * 4) == ARRAY + 10 * 0x100); /* the tenth has no 0x1000 */
    CHECK(GREF(gaddr, 0x001C7C80u + 90 * 4) == 0 && warnings == 0);

    /* 900 (810 with 0x1000): 511 in the table, its NULL in its last word, the next table and the
     * scratchpad's group flags untouched, all 900 still run; one warning, once. */
    first = run(900);
    CHECK(run_length(first) == 900);
    CHECK(GREF(gaddr, 0x001C7C80u + 510 * 4) != 0 && GREF(gaddr, 0x001C7C80u + 511 * 4) == 0);
    CHECK(GREF(gaddr, NEXT_TABLE) == 0xA5A5A5A5u);

    /* The scratchpad's group flags. */
    for (gaddr f = 0x70000C80u; f != 0x70000D00u; ++f) {
        CHECK(GREF(unsigned char, f) == 0);
    }

    CHECK(warnings == 1);
    run(900);
    CHECK(warnings == 1);

    /* Switched off: the disc's 256 stay, and 570 mobys (513 with 0x1000) fill the table past its
     * 511 into the next one, as retail's list does; no warning. */
    fix_on = 0;
    shipped = 256;
    GREF(gaddr, LOAD_STATE + 4) = HEADER;
    func_L00_002422D8(0);
    CHECK(seen == 256);
    first = run(570);
    CHECK(run_length(first) == 570);
    CHECK(GREF(gaddr, 0x001C7C80u + 511 * 4) != 0);
    CHECK(GREF(gaddr, NEXT_TABLE) == ARRAY + 568 * 0x100 && GREF(gaddr, NEXT_TABLE + 4) == 0);
    CHECK(warnings == 1);
    puts("moby_pool: ok");

    return 0;
}
