// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Exercise the actual C menu bridge on synthetic game memory: no disc assets or injected game code.
// The addresses and offsets are the stand-in rac1.h's (PAL v2.00); the pictures, fonts and names
// are made up for the test.
#include <cstdlib>
#include <cstring>

#include "check.h"
#include "openrac/game_host.h"
#include "openrac/memory.h"

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and
// G, the game memory's C macros, cast through void*.

namespace {
// What the stand-ins saw and what they answer, as the test sets it.
struct Seen {
    // What the stand-ins saw: the original travel's calls, the level and destination asked for,
    // and what the game's own menu handler returns.
    int vanilla_calls = 0;
    int requested = -1;  // The level asked for.
    int mount = -1;      // The destination mounted.
    int result = 0;      // What the game's own menu handler returns.
    // True while the caption PNG is there; the font test turns it off.
    bool caption_png = true;
    // What the stream screen stand-in and the texture calls saw: reads, the registered size,
    // flushes.
    int stream_reads = 0;
    int registered_width = -1;   // The width the texture registration saw.
    int registered_height = -1;  // The height the texture registration saw.
    int flushes = 0;             // The texture uploads' flushes.
};

// The stand-ins are the game's C functions, which take no context.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the stand-ins have no context.
Seen g_seen;
// The front end the bridge reads: the game's 19 planets.
const openrac_front_end kDescriptor = [] {
    openrac_front_end descriptor{};
    descriptor.levels = 19;
    return descriptor;
}();
// The two custom destinations, both built on level 1's world.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the font test renames one.
openrac_map_config g_maps[] = {
    {.name = "Harbor",
     .level = 1,
     .spawn = {},
     .heading = 0.0f,
     .skip_movies = 0,
     .skip_cutscenes = 0},
    {.name = "Arena",
     .level = 1,
     .spawn = {},
     .heading = 0.0f,
     .skip_movies = 0,
     .skip_cutscenes = 0},
};
}  // namespace

// The host's C the bridge calls, and the stand-ins for the game's functions it wraps.
// NOLINTBEGIN(readability-identifier-naming, bugprone-reserved-identifier): the game's and the
// host's C names, which the bridge links against.
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the host's C state.
extern "C" {
const openrac_front_end* openrac_game_front_end = &kDescriptor;
const openrac_map_config* openrac_game_destinations = g_maps;
unsigned openrac_game_destination_count = 0;
int openrac_game_active_destination = -1;
const openrac_map_config* openrac_game_map = nullptr;
int func_00222848(gaddr menu);
int func_0021BB90(gaddr menu);
void func_L00_00290030(int target);
gaddr rac1_ship_destination_text(int id);
int rac1_flight_pictures(gaddr to, uint32_t made);
int func_002209A0(gaddr screen);
void rac1_flight_font_capture(void);
const char* openrac_game_mods_dir = "mods";

// Returns the folder of destination `index`; any other index has none.
const char* openrac_game_destination_dir(int index) {
    // Destination 0 is the harbour's folder, 1 the arena's.
    if (index == 0) {
        return "harbor";
    }

    // Any other index than the two has no folder.
    if (index != 1) {
        return nullptr;
    }

    return "arena";
}

// The test's PNGs: the picture one colour, the caption two; any other file missing.
unsigned char* openrac_game_load_png(const char* path, int* width, int* height) {
    const bool picture = std::strstr(path, "level_01/textures/flight_picture.png") != nullptr;

    const bool caption =
        g_seen.caption_png && std::strstr(path, "level_01/textures/flight_caption.png") != nullptr;

    // The ship list's own picture: one green 64 x 32 image.
    if (std::strcmp(path, "harbor/level_01/textures/ship_picture.png") == 0) {
        *width = 64;
        *height = 32;
        // NOLINTNEXTLINE(cppcoreguidelines-no-malloc, cppcoreguidelines-owning-memory): the bridge frees it.
        auto* rgba = static_cast<unsigned char*>(std::calloc(std::size_t{64} * 32, 4));

        // Every texel green and opaque.
        for (int i = 0; i < 64 * 32; ++i) {
            rgba[i * 4 + 1] = 90;
            rgba[i * 4 + 3] = 255;
        }

        return rgba;
    }

    // Any other file than the two flight pictures is missing.
    if (!picture && !caption) {
        return nullptr;
    }

    *width = picture ? 128 : 256;
    *height = picture ? 128 : 32;
    const std::size_t texels = static_cast<std::size_t>(*width) * *height;
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc, cppcoreguidelines-owning-memory): the bridge frees it.
    auto* rgba = static_cast<unsigned char*>(std::calloc(texels, 4));

    // The picture all one red, the caption's texels red and black by turns.
    for (int i = 0; i < *width * *height; ++i) {
        const unsigned char caption_red = i % 2 ? 255 : 0;

        rgba[static_cast<std::size_t>(i) * 4] = picture ? 200 : caption_red;
        rgba[i * 4 + 3] = 255;
    }

    return rgba;
}

// Frees a PNG openrac_game_load_png gave.
void openrac_game_free_png(unsigned char* pixels) {
    // NOLINTNEXTLINE(cppcoreguidelines-no-malloc, cppcoreguidelines-owning-memory): calloc made it.
    std::free(pixels);
}

// The bridge's mapping from a row's text id to the game's own.
int rac1_ship_text_id(int id);

// Stands in for the game's menu builder: the bridge does its own work around it.
int func_00222848__game(gaddr) {
    return 0;
}

// Stands in for the game's menu handler, returning what the test set in `result`.
int func_0021BB90__game(gaddr) {
    return g_seen.result;
}

// The stream screen: a read in flight (state 3) is decoded into state 2.
// Stands in for the game's stream screen: one step of its read each call.
int func_002209A0__game(gaddr screen) {
    // A read in flight finishes this call.
    if (GREF(int, screen + 0x44) == 3) {
        GREF(int, screen + 0x44) = 2;
    } else if (GREF(int, screen + 0x44) == 2 && GREF(int, screen + 0x50) != 11) {
        // A finished read (state 2) of another level than 11 starts a read of level 11 again.
        ++g_seen.stream_reads;  // the selected level's picture read again
        GREF(int, screen + 0x50) = 11;
        GREF(int, screen + 0x44) = 3;
    }

    return 0;
}

// Stands in for the game's texture registration: records the size and returns a fixed TEX0.
// NOLINTNEXTLINE(readability-function-size): the game function's own six parameters.
uint64_t func_00205660(int width, int height, gaddr, gaddr, int, int) {
    g_seen.registered_width = width;
    g_seen.registered_height = height;
    return 0x1234;
}

// Stands in for the game's flush of the texture uploads.
void func_0020C2F8(void) {
    ++g_seen.flushes;
}

// Stands in for the game's original travel: counts each call.
void func_L00_00290030__game(int) {
    ++g_seen.vanilla_calls;
}

// Stands in for the game's level request: records the level asked for.
void func_0022F4A0(int level) {
    g_seen.requested = level;
}

// Stands in for the mods' texts: no mod gives a caption, so the flights' pictures stay the disc's.
gaddr openrac_game_mod_text(uint32_t, uint32_t) {
    return 0;
}

// Mounts destination `index`, or none at -1, as the host would.
void openrac_game_select_destination(int index) {
    g_seen.mount = index;
    openrac_game_active_destination = index;
    openrac_game_map = index >= 0 ? &g_maps[index] : nullptr;
}

// Stops the test: the bridge never crashes on its own memory.
[[noreturn]] void openrac_game_crash(const char*) {
    std::abort();
}
}

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)
// NOLINTEND(readability-identifier-naming, bugprone-reserved-identifier)

namespace {

// Copies the large font of `level` as the port does: once a level, after 120 frames of play (game
// mode 0, the memory's own).
void capture_font(int level) {
    GREF(int, 0x0015EE84) = level;

    // One call a frame, as the port makes.
    for (int frame = 0; frame < 120; ++frame) {
        rac1_flight_font_capture();
    }
}

// The menu, its page and the game's old row indices, in the test's memory.
constexpr gaddr kMenu = 0x10000;
constexpr gaddr kPage = 0x11000;
constexpr gaddr kOldIndices = 0x12000;

// The flight's lump: a texture table (count, 19 pictures, 6 languages of 19 captions).
constexpr gaddr kLump = 0x40000;
constexpr gaddr kTable = kLump + 0x200;

// The lump's own picture and caption, and where the bridge puts the ones it makes.
constexpr gaddr kOwnPicture = kTable + 0x400;
constexpr gaddr kOwnCaption = kOwnPicture + 0x4420;
constexpr uint32_t kMade = kOwnCaption + 0x2420 - kLump;

// The stream screen and its picture.
constexpr gaddr kScreen = 0x50000;
constexpr gaddr kImage = 0x60000;

// The game's effect textures, the large font's payload and its glyph metrics.
constexpr gaddr kEffects = 0x0018D540;
constexpr gaddr kPayload = 0x200000;
constexpr gaddr kMetrics = 0x001DF3D0;

// Returns the cover of texel (`x`, `y`) of the made caption at `made_caption`.
uint8_t cover(gaddr made_caption, int x, int y) {
    return GREF(uint8_t, made_caption + 0x420 + y * 256 + x);
}

// Returns the CLUT place of colour `i`, as the GS's CSM1 layout keeps it.
int clut_place(int i) {
    return (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
}

// Checks that the menu lists the two destinations after the game's 18 planets, with their names.
void test_the_menu_lists_the_destinations() {
    func_L00_00290030(1);
    CHECK(g_seen.vanilla_calls == 1 && g_seen.requested == -1);
    openrac_game_destination_count = 2;
    GREF(gaddr, 0x001602E0) = kOldIndices;
    GREF(gaddr, 0x001D5F74) = kPage;
    GREF(gaddr, kPage + 0x40) = kMenu;

    // The game's 18 planet rows and their text ids, 20001 upwards.
    for (int i = 1; i < 19; ++i) {
        GREF(int, 0x0013D618 + (i - 1) * 4) = i;
        GREF(short, 0x001DE0C0 + i * 12) = static_cast<short>(20000 + i);
    }

    func_00222848(kMenu);
    const gaddr rows = GREF(gaddr, kMenu + 0x34);

    CHECK(rows != 0x001D6648);
    CHECK(GREF(short, rows + 18 * 12) == 0x7B00);
    CHECK(GREF(short, rows + 19 * 12) == 0x7B01);
    CHECK(GREF(short, rows + 20 * 12) == 0);
    CHECK(std::strcmp(static_cast<char*>(G(rac1_ship_destination_text(0x7B00))), "Harbor") == 0);
    CHECK(rac1_ship_destination_text(20001) == 0);
    // The template's own row keeps its name through a text of its own; the game's id behind it.
    CHECK(GREF(short, rows) == 0x7B00 + 0x80 + 1);
    CHECK(GREF(short, rows + 12) == 20002);
    CHECK(rac1_ship_text_id(0x7B00 + 0x80 + 1) == 20001);
    CHECK(rac1_ship_text_id(20002) == 20002);
    GREF(int, kMenu + 0x40) = 18;  // the cursor on "Harbor": the template's name reads as it
    GREF(int, 0x001DE0C0 + 12 + 4) = 30001;
    CHECK(std::strcmp(static_cast<char*>(G(rac1_ship_destination_text(30001))), "Harbor") == 0);
    CHECK(static_cast<char*>(G(rac1_ship_destination_text(20001)))[0] == 0);
    GREF(int, kMenu + 0x40) = 0;
    CHECK(rac1_ship_destination_text(30001) == 0);
}

// Checks that a destination chosen in the menu is mounted, and that planet travel, an unfocused
// list and a cancel keep the original.
void test_a_chosen_destination_is_mounted() {
    GREF(int, kMenu + 0x40) = 18;
    GREF(int, 0x0013CC04) = 0x40;
    func_0021BB90(kMenu);
    func_L00_00290030(1);
    CHECK(g_seen.mount == 0 && g_seen.requested == 1);  // logical 19 never reaches the guest loader
    CHECK(GREF(gaddr, 0x001602E0) == kOldIndices);
    func_00222848(kMenu);
    GREF(int, kMenu + 0x40) = 19;
    func_0021BB90(kMenu);
    func_L00_00290030(1);
    CHECK(
        g_seen.mount == 1 && g_seen.requested == 1
    );  // destination 20 shares code, not its world, with 19
    CHECK(std::strcmp(static_cast<char*>(G(rac1_ship_destination_text(0x7B01))), "Arena") == 0);
    func_00222848(kMenu);
    GREF(int, kMenu + 0x40) = 0;
    func_0021BB90(kMenu);
    func_L00_00290030(1);
    CHECK(g_seen.mount == -1 && g_seen.requested == 1);  // same template, different world
    func_L00_00290030(2);
    CHECK(g_seen.vanilla_calls == 2);  // ordinary planet-to-planet travel keeps its original code
    CHECK(GREF(int, 0x0013D618) == 1);
    CHECK(GREF(int, 0x0013D618 + 18 * 4) == 0);
    func_00222848(kMenu);
    GREF(int, kMenu + 0x40) = 18;
    GREF(gaddr, kPage + 0x40) = 0;  // an unfocused list cannot request a map
    func_0021BB90(kMenu);
    func_L00_00290030(1);
    CHECK(g_seen.vanilla_calls == 3 && g_seen.mount == -1);
    GREF(gaddr, kPage + 0x40) = kMenu;
    func_0021BB90(kMenu);
    g_seen.result = -1;  // cancelling must discard a previously selected custom destination
    func_0021BB90(kMenu);
    g_seen.result = 0;
    func_L00_00290030(1);
    CHECK(g_seen.vanilla_calls == 4 && g_seen.mount == -1);
}

// Checks that the flight pictures of a destination are the mod's, its caption made for each
// language, and that the campaign and other WADs keep the disc's.
void test_the_flight_pictures() {
    // The flight's lump: a texture table (count, 19 pictures, 6 languages of 19 captions).

    GREF(int, kLump + 4) = 0x100;
    GREF(int, kLump + 0x4C) = 0x100;
    GREF(int, kTable) = 133;

    // Every picture and caption entry points at the lump's own texture.
    for (int i = 1; i <= 133; ++i) {
        GREF(int, kTable + i * 4) = static_cast<int>((i < 20 ? kOwnPicture : kOwnCaption) - kTable);
    }

    const int texture[][6] = {{128, 128, 0x13, 0, 0, 1}, {256, 32, 0x13, 0, 0, 1}};
    std::memcpy(G(kOwnPicture + 8), texture[0], sizeof(texture[0]));
    std::memcpy(G(kOwnCaption + 8), texture[1], sizeof(texture[1]));

    openrac_game_active_destination = -1;
    CHECK(rac1_flight_pictures(kLump, kMade) == 0);  // the campaign's flights keep the disc's
    openrac_game_active_destination = 0;
    const int added = rac1_flight_pictures(kLump, kMade);

    CHECK(added == 0x4420 + 0x2420);
    const gaddr picture = kTable + GREF(int, kTable + 2 * 4);

    CHECK(
        picture == kLump + kMade && GREF(int, picture + 8) == 128 && GREF(int, picture + 16) == 0x13
    );
    CHECK(
        GREF(uint32_t, picture + 0x20) == (200u | 0x80u << 24)
        && GREF(uint8_t, picture + 0x420) == 0
    );

    // Each of the six languages' captions for level 1 points at the made caption.
    for (int language = 0; language < 6; ++language) {
        CHECK(
            GREF(int, kTable + (0x14 + language * 19 + 1) * 4)
            == static_cast<int>(picture + 0x4420 - kTable)
        );
    }

    CHECK(
        GREF(int, kTable + 3 * 4) == static_cast<int>(kOwnPicture - kTable)
    );  // other planets keep theirs
    const gaddr caption = picture + 0x4420;

    CHECK(GREF(uint8_t, caption + 0x420) == 0 && GREF(uint8_t, caption + 0x421) == 1);
    CHECK(GREF(uint32_t, caption + 0x20 + 1 * 4) == (255u | 0x80u << 24));
    CHECK(rac1_flight_pictures(0x80000, 0x1000) == 0);  // any other WAD as it is
}

// Checks the ship list's planet picture: read again for a destination, and the template's kept
// for one without its own.
void test_the_ship_list_picture() {
    // The ship list's planet picture: the stream screen (flags 2) holds level 1's picture.

    GREF(int, kScreen + 0x34) = 2;
    GREF(int, kScreen + 0x44) = 2;
    GREF(gaddr, kScreen + 0x48) = kImage;
    GREF(int, kScreen + 0x50) = 11;
    GREF(int, kImage + 8) = 64;
    GREF(int, kImage + 12) = 32;
    func_00222848(kMenu);
    GREF(int, kMenu + 0x40) = 18;  // the cursor on "Harbor"
    func_002209A0(kScreen);
    CHECK(
        g_seen.stream_reads == 1 && g_seen.registered_width == -1
    );  // read again for the destination
    func_002209A0(kScreen);
    CHECK(g_seen.registered_width == 6 && g_seen.registered_height == 5 && g_seen.flushes == 1);
    CHECK(GREF(uint32_t, 0x001A01F0 + 0x258) == 0x1234);
    CHECK(
        GREF(uint32_t, kImage + 0x20) == (90u << 8 | 0x80u << 24)
        && GREF(uint8_t, kImage + 0x420) == 0
    );
    func_002209A0(kScreen);
    CHECK(g_seen.stream_reads == 1 && g_seen.flushes == 1);  // the same row: nothing again
    GREF(int, kMenu + 0x40) = 19;  // "Arena" has no picture of its own: the template's stays
    func_002209A0(kScreen);
    func_002209A0(kScreen);
    CHECK(g_seen.stream_reads == 2 && g_seen.flushes == 1);
    GREF(int, kMenu + 0x40) = 0;  // the template's own row
    func_002209A0(kScreen);
    func_002209A0(kScreen);
    CHECK(g_seen.stream_reads == 3 && g_seen.flushes == 1);
}

// Sets up the game's large font as 10 x 12 blocks of full cover, advance 12, and captures it.
void set_up_the_block_font() {
    // Without a caption PNG: the name in the game's large font (effect texture 1), copied from the
    // level's data. Every glyph a 10 x 12 block of full cover in the 256 x 128 font, advance 12.

    GREF(gaddr, 0x0015F560) = kPayload;
    GREF(uint16_t, kEffects + 16 + 8) = 0x100;  // texels at payload + 0x1000
    GREF(uint16_t, kEffects + 16 + 10) = 0;     // the CLUT at payload
    GREF(int16_t, kEffects + 16 + 12) = 8;
    GREF(int16_t, kEffects + 16 + 14) = 7;
    GREF(uint32_t, kPayload + 4) = 0x80u << 24;  // colour 1 (its CLUT place is 1)

    // A 10 x 12 block of full cover per glyph cell, from texel (2, 2).
    for (int y = 2; y < 14; ++y) {
        // The glyph's columns 2 to 11.
        for (int x = 2; x < 12; ++x) {
            GREF(uint8_t, kPayload + 0x1000 + y * 256 + x) = 1;
        }
    }

    // Every printable character advances 12 pixels.
    for (int c = 32; c < 128; ++c) {
        GREF(uint8_t, kMetrics + c * 4 + 3) = 12;
    }

    capture_font(1);
}

// Checks the caption made without a caption PNG, in the block font: "Harbor" centred in the
// captions' blue; returns the made caption's address.
gaddr test_the_caption_in_the_block_font() {
    set_up_the_block_font();
    g_seen.caption_png = false;
    GREF(int, kTable + 2 * 4) = static_cast<int>(kOwnPicture - kTable);  // the lump as it came

    // Every language's caption for level 1 is the lump's own again.
    for (int i = 0x14; i <= 133; i += 19) {
        GREF(int, kTable + (i + 1) * 4) = static_cast<int>(kOwnCaption - kTable);
    }

    CHECK(rac1_flight_pictures(kLump, kMade) == 0x4420 + 0x2420);
    const gaddr made_caption = kTable + GREF(int, kTable + (0x14 + 1) * 4);

    CHECK(made_caption == kLump + kMade + 0x4420 && GREF(int, made_caption + 8) == 256);
    // "Harbor" (6 glyphs) scaled to 13-pixel capitals from row 9, centred, in the captions' blue.
    int left = 256;
    int right = -1;
    int full = 0;
    int outside = 0;

    // Count the full cover on row 15 and anything outside rows 5 to 25.
    for (int x = 0; x < 256; ++x) {
        full += cover(made_caption, x, 15) == 0x80;
        outside += cover(made_caption, x, 4) + cover(made_caption, x, 26);

        // A lit texel on row 15 widens the caption's span.
        if (cover(made_caption, x, 15) != 0) {
            left = left < x ? left : x;
            right = x;
        }
    }

    CHECK(full > 40 && outside == 0);
    CHECK(left > 80 && right < 176 && std::abs((left + right) / 2 - 128) <= 4);
    CHECK(
        GREF(uint32_t, made_caption + 0x20 + 0x80 * 4)
        == (29u | 123u << 8 | 211u << 16 | 0x80u << 24)
    );

    return made_caption;
}

// Sets up the game's large font as the disc's: each glyph in its own cell, fading from its own
// top, and captures it.
void set_up_the_disc_font() {
    // As the disc's font: each glyph in its own cell, fading from its own top (alpha 0x80 down by
    // 6 a row), and "p g y q j" start two rows higher in their cells than the glyphs beside them.
    // Every glyph then comes out as bright as the others.
    std::memset(G(kPayload + 0x1000), 0, std::size_t{256} * 128);

    // The CLUT's alpha falls by 6 a row from 0x80.
    for (int k = 0; k < 12; ++k) {
        GREF(uint32_t, kPayload + clut_place(k + 1) * 4) = static_cast<uint32_t>(0x80 - 6 * k)
                                                           << 24;
    }

    // Each printable character in its own 16 x 16 cell of the 256 x 128 font.
    for (int c = 32; c < 128; ++c) {
        const int u = c % 16 * 16;
        const int v = (c / 16 - 2) * 16;
        const int top = std::strchr("pgyqj", c) != nullptr ? 0 : 2;

        GREF(uint8_t, kMetrics + c * 4) = static_cast<uint8_t>(u);
        GREF(uint8_t, kMetrics + c * 4 + 1) = static_cast<uint8_t>(v);
        GREF(uint8_t, kMetrics + c * 4 + 2) = static_cast<uint8_t>(2 - top);

        // Each of the glyph's 12 rows takes the CLUT entry of its own row.
        for (int y = 0; y < 12; ++y) {
            // The glyph's columns 2 to 11.
            for (int x = 2; x < 12; ++x) {
                GREF(uint8_t, kPayload + 0x1000 + (v + top + y) * 256 + u + x) =
                    static_cast<uint8_t>(y + 1);
            }
        }
    }

    capture_font(2);
}

// Checks that every glyph of a caption made in the disc's font, at `made_caption`, comes out as
// bright as the others.
void test_the_caption_in_the_disc_font(gaddr made_caption) {
    set_up_the_disc_font();
    g_maps[0].name = "Hop gyq jo";
    GREF(int, kTable + 2 * 4) = static_cast<int>(kOwnPicture - kTable);

    // Every language's caption for level 1 is the lump's own again.
    for (int i = 0x14; i <= 133; i += 19) {
        GREF(int, kTable + (i + 1) * 4) = static_cast<int>(kOwnCaption - kTable);
    }

    CHECK(rac1_flight_pictures(kLump, kMade) == 0x4420 + 0x2420);
    // Each glyph (a run of lit columns): its peak and its mean cover, alike within a little.
    int glyphs = 0;
    int low_peak = 0x80;
    int low_mean = 0x80;
    int high_mean = 0;

    // Walk the caption's row 15 one run of lit columns at a time; each run is a glyph.
    for (int x = 0; x < 256;) {
        // A dark column is the gap between two glyphs.
        if (cover(made_caption, x, 15) == 0) {
            ++x;
            continue;
        }

        int peak = 0;
        int sum = 0;
        int lit = 0;

        // The run of lit columns that make up this glyph.
        for (; x < 256 && cover(made_caption, x, 15) != 0; ++x) {
            // Every row of the column counts towards the glyph's peak and mean.
            for (int y = 0; y < 32; ++y) {
                peak = cover(made_caption, x, y) > peak ? cover(made_caption, x, y) : peak;
                sum += cover(made_caption, x, y) >= 0x40 ? cover(made_caption, x, y) : 0;
                lit += cover(made_caption, x, y) >= 0x40;
            }
        }

        ++glyphs;
        low_peak = peak < low_peak ? peak : low_peak;
        low_mean = sum / lit < low_mean ? sum / lit : low_mean;
        high_mean = sum / lit > high_mean ? sum / lit : high_mean;
    }

    CHECK(glyphs == 8 && low_peak == 0x80 && high_mean - low_mean <= 4);
}

}  // namespace

// Checks the menu bridge, the flight pictures, the ship list's picture and the made caption in
// turn, each on the memory the step before left.
int main() {
    openrac::runtime::Memory::create();
    test_the_menu_lists_the_destinations();
    test_a_chosen_destination_is_mounted();
    test_the_flight_pictures();
    test_the_ship_list_picture();
    const gaddr made_caption = test_the_caption_in_the_block_font();

    test_the_caption_in_the_disc_font(made_caption);

    return openrac::test::result();
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)
