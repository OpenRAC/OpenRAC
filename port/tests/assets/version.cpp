// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The table of game versions, and the byte reader.
//
// Checks the table's entries for each release, its lookups by name and by boot file, and the
// byte reader and writer. The expected serials and rates are the table's own rows.

#include "assets/version.h"

#include "assets/bytes.h"
#include "tests/check.h"

using namespace openrac::assets;

namespace {

// Checks the Ratchet & Clank and Going Commando rows: serials, regions, rates and boot lookups.
void first_games() {
    CHECK(versions().size() == 11);
    const GameVersion* pal = find_version("rac1-pal");

    CHECK(pal != nullptr);

    // The PAL entry's fields are read only when it was found.
    if (pal) {
        CHECK(pal->key == "rac1/pal");
        CHECK(pal->serial == "SCES_509.16");
        CHECK(pal->region == Region::Pal);
        CHECK(pal->frame_rate == 50);
        CHECK(find_version_by_boot(pal->serial, pal->boot_sha1) == pal);
    }

    // Ratchet & Clank's two PAL releases share SCES_509.16, told apart by the executable's bytes.
    const GameVersion* pal1 = find_version("rac1/pal1");
    const GameVersion* jp = find_version("rac1/jp");

    CHECK(pal1 && jp);

    // Both PAL releases and the Japanese one are compared only when all three were found.
    if (pal && pal1 && jp) {
        CHECK(pal1->serial == pal->serial && pal1->boot_sha1 != pal->boot_sha1);
        CHECK(find_version_by_boot(pal1->serial, pal1->boot_sha1) == pal1);
        CHECK(pal1->region == Region::Pal && pal1->frame_rate == 50);
        CHECK(jp->serial == "SCPS_150.37" && jp->region == Region::NtscJ && jp->frame_rate == 60);
    }

    // Going Commando's three releases: two of them boot SCUS_972.68, told apart by its bytes.
    const GameVersion* gc = find_version("rac2/ntsc");
    const GameVersion* gc2 = find_version("rac2-ntsc2");
    const GameVersion* gc_pal = find_version("rac2/pal");

    CHECK(gc && gc2 && gc_pal);

    // The three releases are compared only when all three were found.
    if (gc && gc2 && gc_pal) {
        CHECK(gc->serial == gc2->serial && gc->boot_sha1 != gc2->boot_sha1);
        CHECK(find_version_by_boot(gc2->serial, gc2->boot_sha1) == gc2);
        CHECK(find_version_by_boot(gc->serial, gc->boot_sha1) == gc);
        CHECK(gc2->region == Region::NtscU && gc2->frame_rate == 60);
        CHECK(gc_pal->region == Region::Pal && gc_pal->frame_rate == 50);
    }
}

// Checks the Up Your Arsenal and Deadlocked rows, an unknown boot and the serial lookup.
void later_games() {
    // Up Your Arsenal's PAL disc, rac3-decomp's own target, at 50 Hz.
    const GameVersion* uya_pal = find_version("rac3-pal");

    CHECK(uya_pal != nullptr);

    // The PAL disc's fields are read only when it was found.
    if (uya_pal) {
        CHECK(uya_pal->game == Game::Rac3 && uya_pal->serial == "SCES_524.56");
        CHECK(uya_pal->region == Region::Pal && uya_pal->frame_rate == 50);
        CHECK(find_version_by_boot(uya_pal->serial, uya_pal->boot_sha1) == uya_pal);
    }

    const GameVersion* rac4 = find_version("rac4/ntsc");

    CHECK(rac4 != nullptr && rac4->game == Game::Rac4 && rac4->frame_rate == 60);
    // Deadlocked's PAL disc, Ratchet: Gladiator: known by its boot, at 50 Hz.
    const GameVersion* gladiator = find_version("rac4-pal");

    CHECK(gladiator != nullptr);

    // The Gladiator disc's fields are read only when it was found.
    if (gladiator) {
        CHECK(gladiator->game == Game::Rac4 && gladiator->serial == "SCES_532.85");
        CHECK(gladiator->region == Region::Pal && gladiator->frame_rate == 50);
        CHECK(find_version_by_boot(gladiator->serial, gladiator->boot_sha1) == gladiator);
    }

    CHECK(find_version_by_boot("SCES_509.16", "00") == nullptr);
    Game game{};

    CHECK(game_of_serial("SCES_524.56", game) && game == Game::Rac3);
    CHECK(!game_of_serial("SLUS_200.00", game));
}

// Writes values with ByteWriter and reads them back, and checks that a read past the end throws.
void byte_reader() {
    ByteWriter w;

    w.put<u32>(0x11223344);
    w.put<s16>(-2);
    w.put_bytes(std::span<const u8>(reinterpret_cast<const u8*>("abc\0"), 4));
    const ByteView v(w.bytes());

    CHECK(v.u32_at(0) == 0x11223344);
    CHECK(v.s16_at(4) == -2);
    CHECK(v.string_at(6, 16) == "abc");
    bool threw = false;

    // A four-byte read at 8 runs past the 10 bytes written, so it throws AssetError.
    try {
        (void)v.u32_at(8);
    } catch (const AssetError&) {
        threw = true;
    }

    CHECK(threw);
}

}  // namespace

// Checks the version table, then writes values with ByteWriter and reads them back.
// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main() {
    first_games();
    later_games();
    byte_reader();

    return openrac::test::result();
}
