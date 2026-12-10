// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
// Exercise the actual C menu bridge on synthetic game memory: no disc assets or injected game code.
#include <cstdlib>
#include <cstring>

#include "check.h"
#include "openrac/game_host.h"
#include "openrac/memory.h"

namespace {
int vanilla_calls, requested = -1, mount = -1, result;
const openrac_front_end descriptor{.levels = 19};
openrac_map_config maps[] = {{.name = "Harbor", .level = 1}, {.name = "Arena", .level = 1}};
}  // namespace

extern "C" {
const openrac_front_end* openrac_game_front_end = &descriptor;
const openrac_map_config* openrac_game_destinations = maps;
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
bool caption_png = true;

const char* openrac_game_destination_dir(int index) {
    return index == 0 ? "harbor" : index == 1 ? "arena" : nullptr;
}

// Our PNGs: the picture one colour, the caption two; any other file missing.
unsigned char* openrac_game_load_png(const char* path, int* width, int* height) {
    const bool picture = std::strstr(path, "level_01/textures/flight_picture.png") != nullptr;
    const bool caption =
        caption_png && std::strstr(path, "level_01/textures/flight_caption.png") != nullptr;
    if (std::strcmp(path, "harbor/level_01/textures/ship_picture.png") == 0) {
        *width = 64;
        *height = 32;
        auto* rgba = static_cast<unsigned char*>(std::calloc(64 * 32, 4));
        for (int i = 0; i < 64 * 32; ++i) {
            rgba[i * 4 + 1] = 90;
            rgba[i * 4 + 3] = 255;
        }
        return rgba;
    }
    if (!picture && !caption) {
        return nullptr;
    }
    *width = picture ? 128 : 256;
    *height = picture ? 128 : 32;
    auto* rgba = static_cast<unsigned char*>(std::calloc(*width * *height, 4));
    for (int i = 0; i < *width * *height; ++i) {
        rgba[i * 4] = picture ? 200 : (i % 2 ? 255 : 0);
        rgba[i * 4 + 3] = 255;
    }
    return rgba;
}

void openrac_game_free_png(unsigned char* pixels) {
    std::free(pixels);
}

int rac1_ship_text_id(int id);

int func_00222848__game(gaddr) {
    return 0;
}

int func_0021BB90__game(gaddr) {
    return result;
}

// The stream screen: a read in flight (state 3) is decoded into state 2.
int stream_reads, registered_width = -1, registered_height = -1, flushes;

int func_002209A0__game(gaddr screen) {
    if (GREF(int, screen + 0x44) == 3) {
        GREF(int, screen + 0x44) = 2;
    } else if (GREF(int, screen + 0x44) == 2 && GREF(int, screen + 0x50) != 11) {
        ++stream_reads;  // the selected level's picture read again
        GREF(int, screen + 0x50) = 11;
        GREF(int, screen + 0x44) = 3;
    }
    return 0;
}

uint64_t func_00205660(int width, int height, gaddr, gaddr, int, int) {
    registered_width = width;
    registered_height = height;
    return 0x1234;
}

void func_0020C2F8(void) {
    ++flushes;
}

void func_L00_00290030__game(int) {
    ++vanilla_calls;
}

void func_0022F4A0(int level) {
    requested = level;
}

// No mod gives a caption here: the flights' pictures stay the disc's.
gaddr openrac_game_mod_text(uint32_t, uint32_t) {
    return 0;
}

void openrac_game_select_destination(int index) {
    mount = index;
    openrac_game_active_destination = index;
    openrac_game_map = index >= 0 ? &maps[index] : nullptr;
}

[[noreturn]] void openrac_game_crash(const char*) {
    std::abort();
}
}

// The large font of LEVEL, as the port copies it: once a level, after 120 frames of play (game
// mode 0, the memory's own).
static void capture_font(int level) {
    GREF(int, 0x0015EE84) = level;
    for (int frame = 0; frame < 120; ++frame) {
        rac1_flight_font_capture();
    }
}

int main() {
    openrac::runtime::Memory::create();
    constexpr gaddr menu = 0x10000, page = 0x11000, old_indices = 0x12000;
    func_L00_00290030(1);
    CHECK(vanilla_calls == 1 && requested == -1);
    openrac_game_destination_count = 2;
    GREF(gaddr, 0x001602E0) = old_indices;
    GREF(gaddr, 0x001D5F74) = page;
    GREF(gaddr, page + 0x40) = menu;
    for (int i = 1; i < 19; ++i) {
        GREF(int, 0x0013D618 + (i - 1) * 4) = i;
        GREF(short, 0x001DE0C0 + i * 12) = static_cast<short>(20000 + i);
    }
    func_00222848(menu);
    const gaddr rows = GREF(gaddr, menu + 0x34);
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
    GREF(int, menu + 0x40) = 18;  // the cursor on "Harbor": the template's name reads as it
    GREF(int, 0x001DE0C0 + 12 + 4) = 30001;
    CHECK(std::strcmp(static_cast<char*>(G(rac1_ship_destination_text(30001))), "Harbor") == 0);
    CHECK(static_cast<char*>(G(rac1_ship_destination_text(20001)))[0] == 0);
    GREF(int, menu + 0x40) = 0;
    CHECK(rac1_ship_destination_text(30001) == 0);
    GREF(int, menu + 0x40) = 18;
    GREF(int, 0x0013CC04) = 0x40;
    func_0021BB90(menu);
    func_L00_00290030(1);
    CHECK(mount == 0 && requested == 1);  // logical 19 never reaches the guest loader
    CHECK(GREF(gaddr, 0x001602E0) == old_indices);
    func_00222848(menu);
    GREF(int, menu + 0x40) = 19;
    func_0021BB90(menu);
    func_L00_00290030(1);
    CHECK(mount == 1 && requested == 1);  // destination 20 shares code, not its world, with 19
    CHECK(std::strcmp(static_cast<char*>(G(rac1_ship_destination_text(0x7B01))), "Arena") == 0);
    func_00222848(menu);
    GREF(int, menu + 0x40) = 0;
    func_0021BB90(menu);
    func_L00_00290030(1);
    CHECK(mount == -1 && requested == 1);  // same template, different world
    func_L00_00290030(2);
    CHECK(vanilla_calls == 2);  // ordinary planet-to-planet travel keeps its original code
    CHECK(GREF(int, 0x0013D618) == 1);
    CHECK(GREF(int, 0x0013D618 + 18 * 4) == 0);
    func_00222848(menu);
    GREF(int, menu + 0x40) = 18;
    GREF(gaddr, page + 0x40) = 0;  // an unfocused list cannot request a map
    func_0021BB90(menu);
    func_L00_00290030(1);
    CHECK(vanilla_calls == 3 && mount == -1);
    GREF(gaddr, page + 0x40) = menu;
    func_0021BB90(menu);
    result = -1;  // cancelling must discard a previously selected custom destination
    func_0021BB90(menu);
    result = 0;
    func_L00_00290030(1);
    CHECK(vanilla_calls == 4 && mount == -1);
    // The flight's lump: a texture table (count, 19 pictures, 6 languages of 19 captions).
    constexpr gaddr lump = 0x40000, table = lump + 0x200;
    GREF(int, lump + 4) = 0x100;
    GREF(int, lump + 0x4C) = 0x100;
    GREF(int, table) = 133;
    const gaddr own_picture = table + 0x400, own_caption = own_picture + 0x4420;
    for (int i = 1; i <= 133; ++i) {
        GREF(int, table + i * 4) = static_cast<int>((i < 20 ? own_picture : own_caption) - table);
    }
    const int texture[][6] = {{128, 128, 0x13, 0, 0, 1}, {256, 32, 0x13, 0, 0, 1}};
    std::memcpy(G(own_picture + 8), texture[0], sizeof(texture[0]));
    std::memcpy(G(own_caption + 8), texture[1], sizeof(texture[1]));
    const uint32_t made = own_caption + 0x2420 - lump;
    openrac_game_active_destination = -1;
    CHECK(rac1_flight_pictures(lump, made) == 0);  // the campaign's flights keep the disc's
    openrac_game_active_destination = 0;
    const int added = rac1_flight_pictures(lump, made);
    CHECK(added == 0x4420 + 0x2420);
    const gaddr picture = table + GREF(int, table + 2 * 4);
    CHECK(
        picture == lump + made && GREF(int, picture + 8) == 128 && GREF(int, picture + 16) == 0x13
    );
    CHECK(
        GREF(uint32_t, picture + 0x20) == (200u | 0x80u << 24)
        && GREF(uint8_t, picture + 0x420) == 0
    );
    for (int language = 0; language < 6; ++language) {
        CHECK(
            GREF(int, table + (0x14 + language * 19 + 1) * 4)
            == static_cast<int>(picture + 0x4420 - table)
        );
    }
    CHECK(
        GREF(int, table + 3 * 4) == static_cast<int>(own_picture - table)
    );  // other planets keep theirs
    const gaddr caption = picture + 0x4420;
    CHECK(GREF(uint8_t, caption + 0x420) == 0 && GREF(uint8_t, caption + 0x421) == 1);
    CHECK(GREF(uint32_t, caption + 0x20 + 1 * 4) == (255u | 0x80u << 24));
    CHECK(rac1_flight_pictures(0x80000, 0x1000) == 0);  // any other WAD as it is
    // The ship list's planet picture: the stream screen (flags 2) holds level 1's picture.
    constexpr gaddr screen = 0x50000, image = 0x60000;
    GREF(int, screen + 0x34) = 2;
    GREF(int, screen + 0x44) = 2;
    GREF(gaddr, screen + 0x48) = image;
    GREF(int, screen + 0x50) = 11;
    GREF(int, image + 8) = 64;
    GREF(int, image + 12) = 32;
    func_00222848(menu);
    GREF(int, menu + 0x40) = 18;  // the cursor on "Harbor"
    func_002209A0(screen);
    CHECK(stream_reads == 1 && registered_width == -1);  // read again for the destination
    func_002209A0(screen);
    CHECK(registered_width == 6 && registered_height == 5 && flushes == 1);
    CHECK(GREF(uint32_t, 0x001A01F0 + 0x258) == 0x1234);
    CHECK(
        GREF(uint32_t, image + 0x20) == (90u << 8 | 0x80u << 24)
        && GREF(uint8_t, image + 0x420) == 0
    );
    func_002209A0(screen);
    CHECK(stream_reads == 1 && flushes == 1);  // the same row: nothing again
    GREF(int, menu + 0x40) = 19;  // "Arena" has no picture of its own: the template's stays
    func_002209A0(screen);
    func_002209A0(screen);
    CHECK(stream_reads == 2 && flushes == 1);
    GREF(int, menu + 0x40) = 0;  // the template's own row
    func_002209A0(screen);
    func_002209A0(screen);
    CHECK(stream_reads == 3 && flushes == 1);
    // Without a caption PNG: the name in the game's large font (effect texture 1), copied from the
    // level's data. Every glyph a 10 x 12 block of full cover in the 256 x 128 font, advance 12.
    constexpr gaddr effects = 0x0018D540, payload = 0x200000, metrics = 0x001DF3D0;
    GREF(gaddr, 0x0015F560) = payload;
    GREF(uint16_t, effects + 16 + 8) = 0x100;  // texels at payload + 0x1000
    GREF(uint16_t, effects + 16 + 10) = 0;     // the CLUT at payload
    GREF(int16_t, effects + 16 + 12) = 8;
    GREF(int16_t, effects + 16 + 14) = 7;
    GREF(uint32_t, payload + 4) = 0x80u << 24;  // colour 1 (its CLUT place is 1)
    for (int y = 2; y < 14; ++y) {
        for (int x = 2; x < 12; ++x) {
            GREF(uint8_t, payload + 0x1000 + y * 256 + x) = 1;
        }
    }
    for (int c = 32; c < 128; ++c) {
        GREF(uint8_t, metrics + c * 4 + 3) = 12;
    }
    capture_font(1);
    caption_png = false;
    GREF(int, table + 2 * 4) = static_cast<int>(own_picture - table);  // the lump as it came
    for (int i = 0x14; i <= 133; i += 19) {
        GREF(int, table + (i + 1) * 4) = static_cast<int>(own_caption - table);
    }
    CHECK(rac1_flight_pictures(lump, made) == 0x4420 + 0x2420);
    const gaddr made_caption = table + GREF(int, table + (0x14 + 1) * 4);
    CHECK(made_caption == lump + made + 0x4420 && GREF(int, made_caption + 8) == 256);
    // "Harbor" (6 glyphs) scaled to 13-pixel capitals from row 9, centred, in the captions' blue.
    const auto cover = [&](int x, int y) {
        return GREF(uint8_t, made_caption + 0x420 + y * 256 + x);
    };
    int left = 256, right = -1, full = 0, outside = 0;
    for (int x = 0; x < 256; ++x) {
        full += cover(x, 15) == 0x80;
        outside += cover(x, 4) + cover(x, 26);
        if (cover(x, 15) != 0) {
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
    // As the disc's font: each glyph in its own cell, fading from its own top (alpha 0x80 down by 6
    // a row), and "p g y q j" start two rows higher in their cells than the glyphs beside them. Every
    // glyph then comes out as bright as the others.
    const auto clut_place = [](int i) {
        return (i & 0xE7) | ((i & 0x08) << 1) | ((i & 0x10) >> 1);
    };
    std::memset(G(payload + 0x1000), 0, 256 * 128);
    for (int k = 0; k < 12; ++k) {
        GREF(uint32_t, payload + clut_place(k + 1) * 4) = static_cast<uint32_t>(0x80 - 6 * k) << 24;
    }
    for (int c = 32; c < 128; ++c) {
        const int u = c % 16 * 16, v = (c / 16 - 2) * 16;
        const int top = std::strchr("pgyqj", c) != nullptr ? 0 : 2;
        GREF(uint8_t, metrics + c * 4) = static_cast<uint8_t>(u);
        GREF(uint8_t, metrics + c * 4 + 1) = static_cast<uint8_t>(v);
        GREF(uint8_t, metrics + c * 4 + 2) = static_cast<uint8_t>(2 - top);
        for (int y = 0; y < 12; ++y) {
            for (int x = 2; x < 12; ++x) {
                GREF(uint8_t, payload + 0x1000 + (v + top + y) * 256 + u + x) =
                    static_cast<uint8_t>(y + 1);
            }
        }
    }
    capture_font(2);
    maps[0].name = "Hop gyq jo";
    GREF(int, table + 2 * 4) = static_cast<int>(own_picture - table);
    for (int i = 0x14; i <= 133; i += 19) {
        GREF(int, table + (i + 1) * 4) = static_cast<int>(own_caption - table);
    }
    CHECK(rac1_flight_pictures(lump, made) == 0x4420 + 0x2420);
    // Each glyph (a run of lit columns): its peak and its mean cover, alike within a little.
    int glyphs = 0, low_peak = 0x80, low_mean = 0x80, high_mean = 0;
    for (int x = 0; x < 256;) {
        if (cover(x, 15) == 0) {
            ++x;
            continue;
        }
        int peak = 0, sum = 0, lit = 0;
        for (; x < 256 && cover(x, 15) != 0; ++x) {
            for (int y = 0; y < 32; ++y) {
                peak = cover(x, y) > peak ? cover(x, y) : peak;
                sum += cover(x, y) >= 0x40 ? cover(x, y) : 0;
                lit += cover(x, y) >= 0x40;
            }
        }
        ++glyphs;
        low_peak = peak < low_peak ? peak : low_peak;
        low_mean = sum / lit < low_mean ? sum / lit : low_mean;
        high_mean = sum / lit > high_mean ? sum / lit : high_mean;
    }
    CHECK(glyphs == 8 && low_peak == 0x80 && high_mean - low_mean <= 4);
    return openrac::test::result();
}
