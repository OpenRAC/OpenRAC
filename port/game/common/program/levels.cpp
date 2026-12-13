// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The levels as the program reads them: each level's program, for the runtime's relocation of the
// functions levels share (load_level_program), and --check-levels, which reads every extracted
// level as the window would, optionally with --mods overrides (check_levels).

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include "common/breadcrumbs.h"
#include "common/log.h"
#include "openrac/elf.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "openrac/memory.h"
#include "program/program.h"

#ifdef OPENRAC_HAS_DISC
#include "assets/disc/disc.h"
#include "assets/disc/wad.h"
#endif
#ifdef OPENRAC_FRONTEND
#include "scene/level.h"
#endif

namespace openrac::program {
namespace {

#ifdef OPENRAC_HAS_DISC
// Going Commando's programs (games/rac2/decomp/docs/build/levels.md): G/LEVELn.WAD, which holds level n but
// for the museum, level 30, in G/LEVEL21.WAD. Its word pair at +0x10 gives the level data's sector,
// which opens with the (offset, size) of the program. The image is opened once.
bool rac2_level_program(int level, std::vector<std::uint8_t>* bytes) {
    constexpr int kMuseum = 30;
    constexpr int kMuseumFile = 21;
    constexpr std::uint64_t kSector = 2048;
    static std::optional<assets::disc::IsoImage> iso;
    static bool tried = false;
    // The disc's files, read through their sector map (assets/disc/sector_map.h).
    const fs::path image = g_options.data / "iso_data" / openrac_game.game;

    // A disc that cannot be read is warned about once a level and gives no program.
    try {
        // The image is opened on the first call only, and a failure is not tried again.
        if (!tried) {
            tried = true;
            iso.emplace(assets::disc::IsoImage::open(image));
        }

        // The image did not open.
        if (!iso) {
            return false;
        }

        // Reads the little-endian word at `at` of `from`.
        const auto word = [](const std::vector<std::uint8_t>& from, std::size_t at) {
            std::uint32_t value = 0;
            std::memcpy(&value, from.data() + at, sizeof(value));
            return value;
        };
        const std::string name =
            std::format("G/LEVEL{}.WAD", level == kMuseum ? kMuseumFile : level);
        const assets::disc::IsoEntry* file = iso->find(name);

        // This disc has no file for the level.
        if (file == nullptr) {
            return false;
        }

        // The file's first 0x18 bytes hold the level's number at +0x08 (assumed).
        const std::uint64_t start = file->lba * kSector;
        const std::vector<std::uint8_t> head = iso->read_bytes(start, 0x18);

        // A file that holds another level is not this level's program.
        if (static_cast<int>(word(head, 0x08)) != level) {
            return false;
        }

        const std::uint64_t data = start + word(head, 0x10) * kSector;
        const std::vector<std::uint8_t> slot = iso->read_bytes(data, 8);

        *bytes = iso->read_bytes(data + word(slot, 0), word(slot, 4));
        return !bytes->empty();
    } catch (const std::exception& e) {
        log::warn("level {}'s program cannot be read from {}: {}", level, image.string(), e.what());
        return false;
    }
}
#endif

#ifdef OPENRAC_HAS_DISC
// Up Your Arsenal and Deadlocked both have a table of contents at sector 1001. The global headers
// are followed by the level table, with three (header sector, sector count) pairs per level.
// Both level headers store the file's first sector at +4 and level number at +8. The level data
// sector and the overlay's slot within that data differ by game (extractor/wads.py and
// games/rac4/decomp/tools/levels.py).
// NOLINTNEXTLINE(readability-function-size): per-game branches owned by P3-02; module passes do layout and comments only
bool toc_level_program(int level, bool deadlocked, std::vector<std::uint8_t>* bytes) {
    constexpr std::uint32_t kTocSector = 1001;
    constexpr std::uint64_t kSector = 2048;
    constexpr std::size_t kTocLimit = 0x200000;
    constexpr std::size_t kPair = 24;
    constexpr std::size_t kDeadlockedLevelTable = 0xC430;
    const std::uint32_t level_header_size = deadlocked ? 0xC68 : 0x60;
    const std::size_t data_sector_field = deadlocked ? 0x18 : 0x10;
    const std::size_t overlay_slot = deadlocked ? 8 : 0;
    static std::optional<assets::disc::IsoImage> iso;
    static std::vector<std::uint8_t> toc;
    static bool tried = false;
    // The disc's files, read through their sector map (assets/disc/sector_map.h).
    const fs::path image = g_options.data / "iso_data" / openrac_game.game;

    // A disc that cannot be read is warned about and gives no program.
    try {
        // The image and its table of contents are read on the first call only.
        if (!tried) {
            tried = true;
            iso.emplace(assets::disc::IsoImage::open(image));
            const std::uint64_t sectors = iso->sector_count();
            const std::uint64_t size = sectors > kTocSector ? (sectors - kTocSector) * kSector : 0;

            toc = iso->read_bytes(kTocSector * kSector, std::min<std::uint64_t>(kTocLimit, size));
        }

        // The image did not open, or it has no table of contents.
        if (!iso || toc.empty()) {
            return false;
        }

        // Reads the little-endian word at `at` of `from`, 0 past its end.
        const auto word = [](const std::vector<std::uint8_t>& from, std::size_t at) {
            std::int32_t value = 0;

            // A word that does not fit in `from` reads as 0.
            if (at + 4 <= from.size()) {
                std::memcpy(&value, from.data() + at, sizeof(value));
            }

            return value;
        };
        // The size of the header at sector `lba` of the table, 0 when it is not a header the
        // games use (wads.HEADER_KINDS).
        const auto header_size = [&](std::int32_t lba) -> std::uint32_t {
            // A header lies after the table's first sector.
            if (lba <= static_cast<std::int32_t>(kTocSector)) {
                return 0;
            }

            const std::size_t at = (static_cast<std::size_t>(lba) - kTocSector) * kSector;
            const auto size = static_cast<std::uint32_t>(word(toc, at));

            // A header's first word is its size, one of the sizes the games use (assumed).
            switch (size) {
                // The known header sizes; one whose 8 bytes run past the table is not a header.
                case 0x60:
                case 0xC68:
                case 0x1018:
                case 0x1818:
                case 0x2A0:
                case 0x137C:
                case 0x26F0:
                    return at + 8 <= toc.size() ? size : 0;
                // Any other first word is not a header.
                default:
                    return 0;
            }
        };

        // Deadlocked has eight fixed-size global headers. Up Your Arsenal finds the first entry
        // whose first two pairs point at headers and whose third does too or is empty.
        std::size_t table = deadlocked ? kDeadlockedLevelTable : 0;

        // Ends at the level table, or when the table of contents runs out or makes no sense.
        while (!deadlocked) {
            // The level table was not found before the end.
            if (table + kPair > toc.size()) {
                return false;
            }

            // Each pair is a header's sector and its sector count, 8 bytes apart.
            const std::int32_t first = word(toc, table);
            const std::int32_t second = word(toc, table + 8);
            const std::int32_t third = word(toc, table + 16);

            // This is the level table.
            if (header_size(first) != 0 && header_size(second) != 0
                && (third == 0 || header_size(third) != 0)) {
                break;
            }

            const std::int32_t size = word(toc, table);

            // Zero padding goes a word at a time.
            if (size == 0) {
                table += 4;
                continue;
            }

            // A global header is 8 bytes to 64 KiB, in whole words; anything else is not one.
            if (size < 8 || size > 0x10000 || size % 4 != 0) {
                return false;
            }

            table += static_cast<std::size_t>(size);
        }

        // At most 100 levels, as wads.MAX_LEVELS has it.
        for (std::size_t at = table; at + kPair <= toc.size() && at < table + 100 * kPair;
             at += kPair) {  // wads.MAX_LEVELS
            // Each of the level's three pairs may point at its level header.
            for (std::size_t pair = 0; pair < 3; ++pair) {
                const std::int32_t lba = word(toc, at + pair * 8);

                // Only a level header has the level's number and data.
                if (header_size(lba) != level_header_size) {
                    continue;
                }

                const std::size_t header = (static_cast<std::size_t>(lba) - kTocSector) * kSector;

                // The header is another level's.
                if (header + level_header_size > toc.size() || word(toc, header + 8) != level) {
                    continue;
                }

                const std::int32_t file_sector = word(toc, header + 4);
                const std::int32_t data_sector = word(toc, header + data_sector_field);

                // A header with no file sector or no data sector does not locate the level's
                // program.
                if (file_sector <= 0 || data_sector < 0) {
                    return false;
                }

                const std::uint64_t data =
                    (static_cast<std::uint64_t>(file_sector) + data_sector) * kSector;
                const std::vector<std::uint8_t> slot = iso->read_bytes(data + overlay_slot, 8);
                const std::int32_t offset = word(slot, 0);
                const std::int32_t size = word(slot, 4);

                // The level has no program.
                if (offset < 0 || size <= 0) {
                    return false;
                }

                std::vector<std::uint8_t> raw = iso->read_bytes(data + offset, size);

                // A program that is not WAD-compressed is used as it is.
                *bytes =
                    assets::disc::is_wad(raw) ? assets::disc::wad_decompress(raw) : std::move(raw);
                return !bytes->empty();
            }
        }
    } catch (const std::exception& e) {
        log::warn("level {}'s program cannot be read from {}: {}", level, image.string(), e.what());
    }

    return false;
}
#endif

// A level's program straight from the player's image (<data>/iso_data/<game>/disc.iso, kept by the
// set-up), for the games whose disc layout is known. The image is opened once.
bool level_program_from_disc(int level, std::vector<std::uint8_t>* bytes) {
#ifdef OPENRAC_HAS_DISC
    // Going Commando reads its own disc layout.
    if (std::string(openrac_game.game) == "rac2") {
        return rac2_level_program(level, bytes);
    }

    // Up Your Arsenal and Deadlocked share the table of contents layout.
    const std::string game = openrac_game.game;

    // One function reads both games' tables; the game picks where the level data sector sits.
    if (game == "rac3" || game == "rac4") {
        return toc_level_program(level, game == "rac4", bytes);
    }

    static std::optional<assets::disc::Disc> disc;
    static bool tried = false;

    // The disc is opened on the first call only, and a failure is not tried again.
    if (!tried) {
        tried = true;
        // The disc's files, read through their sector map (assets/disc/sector_map.h).
        const fs::path image = g_options.data / "iso_data" / openrac_game.game;

        // Only rac1's layout is known here; another game has no disc to read.
        if (std::string(openrac_game.game) == "rac1") {
            // A disc that does not open is warned about once.
            try {
                disc.emplace(assets::disc::Disc::open(image, assets::disc::rac1_layout()));
            } catch (const std::exception& e) {
                log::warn(
                    "the level programs cannot be read from {}: {}", image.string(), e.what()
                );
            }
        }
    }

    // There is no disc to read from.
    if (!disc) {
        return false;
    }

    // A level the disc cannot give is warned about and has no program.
    try {
        assets::disc::LevelFiles files = disc->level(static_cast<std::uint32_t>(level));

        // A level with no program of its own gives nothing.
        if (files.overlay) {
            *bytes = std::move(*files.overlay);
            return true;
        }
    } catch (const std::exception& e) {
        log::warn("level {}'s program cannot be read from the disc's files: {}", level, e.what());
    }
#else
    (void)level;
    (void)bytes;
#endif

    return false;
}

}  // namespace

void load_level_program(int level) {
    crash::level_breadcrumb("level program load", level);
    char name[8];  // two digits and the end, with room to spare

    std::snprintf(name, sizeof(name), "%02d", level);
    const fs::path path =
        g_options.data / "decompiler_out" / openrac_game.game / "levels" / name / "overlay.bin";
    std::vector<std::uint8_t> bytes;

    // The decompiler's copy comes first; the disc is read only when it is missing.
    if (!runtime::read_file(path, &bytes) && !level_program_from_disc(level, &bytes)) {
        crash::level_breadcrumb("level program missing", level);
        log::error(
            "level {}'s program is in neither {} nor the disc's files: the functions levels share "
            "are not "
            "relocated, and the game will misbehave (the hero's heading ignores the camera)",
            level,
            path.string()
        );
        return;
    }

    log::verbose("level {}'s program: {} bytes", level, bytes.size());
    crash::level_breadcrumb("level program relocation", level);
    std::uint32_t entry = 0;

    // The program is a run of sections, each a 16-byte head (address, size, unused, entry) and its
    // bytes (assumed). It ends at the first section that does not fit or names another entry.
    for (std::size_t at = 0; at + 16 <= bytes.size();) {
        std::uint32_t head[4];

        std::memcpy(head, bytes.data() + at, sizeof(head));

        // The first section's entry is the program's.
        if (entry == 0) {
            entry = head[3];
        }

        // A section of another program, or one cut short, ends the run.
        if (head[3] != entry || at + 16 + head[1] > bytes.size()) {
            break;
        }

        openrac_guest_add_level_program(level, head[0], bytes.data() + at + 16, head[1]);
        at += 16 + head[1];
    }

    crash::level_breadcrumb("level program ready", level);
}

extern "C" void openrac_game_clear_level_programs(void) {
    openrac_guest_clear_level_programs();
}

#ifdef OPENRAC_FRONTEND
// NOLINTNEXTLINE(readability-function-size): per-game branches owned by P3-02; module passes do layout and comments only
int check_levels(const fs::path& levels, const fs::path& mods) {
    const fs::path stamp = levels / std::format("verified-{}.json", scene::kManifestFormat);
    std::error_code ignored;

    // A check of the levels alone starts with no stamp, so a failed check leaves none.
    if (mods.empty()) {
        fs::remove(stamp, ignored);
        fs::remove(levels / "verified.json", ignored);  // the stamp before formats were named
    }

    std::vector<int> ids;

    // rac1's levels are a fixed list: 0 to 18, then 98 and 99 (assumed).
    if (std::string(openrac_game.game) == "rac1") {
        // The 19 levels of the campaign (assumed).
        for (int i = 0; i < 19; ++i) {
            ids.push_back(i);
        }

        ids.push_back(98);
        ids.push_back(99);
    } else {
        // A later game's levels are what its disc has (extractor/extract.py port): every level
        // folder there. The export writes its stamp last, so a folder that is there is whole.
        for (const auto& entry : fs::directory_iterator(levels, ignored)) {
            int id = 0;
            const std::string name = entry.path().filename().string();

            // level_NN exactly: not a copy left beside it (level_05-old) or a hidden one.
            if (entry.is_directory() && std::sscanf(name.c_str(), "level_%d", &id) == 1
                && name == std::format("level_{:02d}", id)) {
                ids.push_back(id);
            }
        }

        std::sort(ids.begin(), ids.end());

        // A folder with no level in it was never filled from the disc.
        if (ids.empty()) {
            log::error("{} has no levels: read them from the disc first", levels.string());
            return 1;
        }
    }

    int bad = 0;
    int newer = 0;  // levels of a newer format than this game reads: the game is out of date

    // Each level is loaded as the window would load it, and every failure is counted.
    for (const int id : ids) {
        const fs::path dir = levels / std::format("level_{:02d}", id);
        scene::LevelData level;
        std::string error;

        // With --mods the level is loaded with its edited placements.
        const fs::path edited =
            mods.empty() ? fs::path{} : mods / std::format("level_{:02d}", id) / "placements.json";

        // A level that does not load is counted, and one too new for this game too.
        if (!scene::load_level(dir, level, error, {.edited = edited})) {
            log::error("level {:02d}: {}", id, error);
            ++bad;
            newer += error.find("newer than this game") != std::string::npos;
            continue;
        }

        // The flight world has only its ships' textures; every other one has ground to stand on.
        if (id != 98 && (level.vertices.empty() || level.models.empty())) {
            log::error(
                "level {:02d}: it has nothing to draw ({} models, {} vertices)",
                id,
                level.models.size(),
                level.vertices.size()
            );
            ++bad;
            continue;
        }

        // A level with missing textures cannot be drawn as the game draws it.
        if (level.missing_images > 0) {
            log::error("level {:02d}: {} of its textures are missing", id, level.missing_images);
            ++bad;
            continue;
        }

        log::info(
            "level {:02d}: {} models, {} vertices, {} textures",
            id,
            level.models.size(),
            level.vertices.size(),
            level.images.size()
        );

        // Mods that changed the level are said too.
        if (level.overridden_models > 0 || level.overridden_images > 0) {
            log::info(
                "level {:02d}: loaded {} modded model(s) and {} modded texture(s)",
                id,
                level.overridden_models,
                level.overridden_images
            );
        }
    }

    // Levels newer than the game mean the game, not the levels, needs building again.
    if (newer > 0) {
        log::error(
            "{} of {} levels in {} are of a newer format than this game reads: build the game "
            "again (the "
            "launcher's \"Build the game\"; tools/build_port.py)",
            newer,
            ids.size(),
            levels.string()
        );
        return 1;
    }

    // Any level that cannot be drawn fails the check, and no stamp is written.
    if (bad > 0) {
        // The levels need reading again, or the mod files need repairing.
        if (mods.empty()) {
            log::error(
                "{} of {} levels in {} cannot be drawn: read them from the disc again (the "
                "launcher's "
                "\"Get the levels ready\"; extractor/extract.py port --replace)",
                bad,
                ids.size(),
                levels.string()
            );
        } else {
            log::error(
                "{} of {} modded levels cannot be drawn from {}: repair or remove the named mod "
                "files",
                bad,
                ids.size(),
                mods.string()
            );
        }

        return 1;
    }

    // The stamp says every level can be drawn; a stamp that cannot be written fails the check.
    if (std::FILE* f = std::fopen(stamp.string().c_str(), "wb")) {
        const std::string text = std::format(
            "{{\"format\": {}, \"levels\": {}, \"program\": \"{}\"}}\n",
            scene::kManifestFormat,
            ids.size(),
            program_name()
        );
        std::fwrite(text.data(), 1, text.size(), f);
        // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the stamp's file, opened by the if above and closed here
        std::fclose(f);
    } else {
        log::error("cannot write {}", stamp.string());
        return 1;
    }

    // A modded check names the mods' folder rather than the stamp.
    if (mods.empty()) {
        log::info("all {} levels can be drawn: {}", ids.size(), stamp.string());
    } else {
        log::info(
            "all {} levels can be drawn with mod overrides from {}", ids.size(), mods.string()
        );
    }

    return 0;
}
#endif

}  // namespace openrac::program
