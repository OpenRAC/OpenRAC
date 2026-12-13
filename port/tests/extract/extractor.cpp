// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-extract/tests/extract/
// synthetic.rs: ISC License, Copyright (c) 2026 ReRAC contributors.
//
// openrac-extractor's steps on synthetic discs (tests/disc/synthetic_disc.h)
// written to a temporary folder, against a table of builds made for them: no
// byte of a real disc, and no real build's checksum is needed.

#include "extract/extractor.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "assets/disc/checksum.h"
#include "tests/check.h"
#include "tests/disc/synthetic_disc.h"

namespace fs = std::filesystem;
using namespace openrac;
using namespace openrac::extract;
using openrac::assets::Game;
using openrac::assets::GameVersion;
using openrac::assets::Region;

namespace {

// What one run of the extractor gave.
struct Run {
    int status;          // The exit status run() returned.
    std::string output;  // Its stdout and stderr, in order.
};

// Returns the whole file at `path`; empty when it cannot be read.
std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);

    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Runs the extractor with `options`, its report as JSON lines when `json`, and keeps its output.
Run run_with(const Options& options, bool json) {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(std::tmpfile(), &std::fclose);
    std::FILE* out = file.get();
    Reporter report(json, out, out);
    const int status = run(options, report);

    std::fflush(out);
    std::fseek(out, 0, SEEK_SET);
    std::string text;
    char buffer[4096];
    std::size_t n = 0;

    // Read the temporary file back until it ends.
    while ((n = std::fread(buffer, 1, sizeof buffer, out)) != 0) {
        text.append(buffer, n);
    }

    return {status, text};
}

// A temporary folder of its own, removed with all it holds when the owner goes. Not copied.
class Scratch {
public:
    // Makes a new folder under the system's temporary folder, its name random.
    Scratch() {
        m_dir = fs::temp_directory_path()
                / ("openrac-extract-test-" + std::to_string(std::random_device{}()));
        fs::create_directories(m_dir);
    }

    // Removes the folder and everything in it, ignoring errors.
    ~Scratch() {
        std::error_code ec;

        fs::remove_all(m_dir, ec);
    }

    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    Scratch(Scratch&&) = delete;
    Scratch& operator=(Scratch&&) = delete;

    // Returns the folder.
    [[nodiscard]] const fs::path& dir() const { return m_dir; }

    // Writes `bytes` to the file `name` in the folder and returns its path.
    [[nodiscard]] fs::path write(
        const std::string& name, const std::vector<assets::u8>& bytes
    ) const {
        const fs::path p = m_dir / name;
        std::ofstream out(p, std::ios::binary);

        out.write(
            reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
        );

        return p;
    }

private:
    // The folder, made by the constructor.
    fs::path m_dir;
};

// Returns a build of the table made for these tests: NTSC-U, its boot executable's SHA-1 `sha1`.
GameVersion fake_version(
    std::string_view id,
    std::string_view key,
    Game game,
    std::string_view serial,
    std::string_view sha1
) {
    return GameVersion{
        id, key, game, Region::NtscU, "Test", serial, "RATCHETANDCLANK", "1.00", 0, "", 0, sha1, 60
    };
}

// Returns the code of the last error line of a JSON report; 0 when there is none.
int last_error_code(const std::string& json) {
    const std::size_t at = json.rfind("\"type\":\"error\",\"code\":");

    return at == std::string::npos ? 0 : std::stoi(json.substr(at + 22));
}

// Checks that JSON strings escape quotes, backslashes, new lines and control characters.
void json_strings() {
    CHECK(json_string("a\"b\\c\n") == "\"a\\\"b\\\\c\\n\"");
    CHECK(json_string(std::string_view("\x01", 1)) == "\"\\u0001\"");
}

// Checks that an image without the .iso name, or one under the minimum size, is refused.
void image_checks() {
    const Scratch s;
    const fs::path notiso = s.write("disc.bin", std::vector<assets::u8>(10));

    // A .bin file is not taken as an image.
    try {
        check_image_file(notiso, 0);
        CHECK(false);
    } catch (const ExtractError& e) {
        CHECK(e.code() == ErrorCode::NotImageFile);
    }

    const fs::path small = s.write("disc.iso", std::vector<assets::u8>(10));

    // Ten bytes are under a minimum of 1000.
    try {
        check_image_file(small, 1000);
        CHECK(false);
    } catch (const ExtractError& e) {
        CHECK(e.code() == ErrorCode::ImageTooSmall);
    }
}

// Runs the extract step on `o` and checks its report and the files it wrote: the boot
// executable `elf`, whose SHA-1 is `sha`, and the build information.
void check_extract(Options& o, const std::vector<assets::u8>& elf, const std::string& sha) {
    o.extract = true;
    const Run extracted = run_with(o, true);

    CHECK(extracted.status == 0);
    CHECK(
        extracted.output.find(
            "\"type\":\"disc\",\"serial\":\"SCUS_971.99\",\"version\":\"rac1/ntsc\""
        )
        != std::string::npos
    );
    CHECK(
        extracted.output.ends_with("\n")
        && extracted.output.rfind("\"type\":\"done\"") != std::string::npos
    );
    const fs::path iso_data = o.proj / "iso_data" / "rac1";

    CHECK(fs::exists(iso_data / "SYSTEM.CNF"));
    CHECK(fs::exists(iso_data / "SCUS_971.99"));
    CHECK(fs::exists(iso_data / "disc.iso"));
    CHECK(!fs::exists(o.proj / "iso_data" / "_temp"));
    CHECK(slurp(iso_data / "SCUS_971.99").size() == elf.size());
    const std::string info = slurp(iso_data / "buildinfo.json");

    CHECK(info.find("\"version\": \"rac1/ntsc\"") != std::string::npos);
    CHECK(info.find("\"elf_sha1\": \"" + sha + "\"") != std::string::npos);
    CHECK(info.find("\"files\": 2") != std::string::npos);
}

// Runs the decompile step on `o`, after check_extract, and checks the files it wrote.
void check_decompile(Options& o) {
    o.extract = false;
    o.decompile = true;
    const Run decompiled = run_with(o, false);

    CHECK(decompiled.status == 0);
    const fs::path out = o.proj / "decompiler_out" / "rac1";

    CHECK(fs::file_size(out / "toc.bin") == 0x2960);
    CHECK(fs::exists(out / "levels/01/level_header.bin"));
    CHECK(fs::exists(out / "levels/01/gameplay_ntsc.bin"));
    CHECK(!fs::exists(out / "levels/01/scene"));  // indexed, not copied
    const std::string lumps = slurp(out / "lumps.tsv");

    CHECK(lumps.find("global/mpegs/021.bin\t") != std::string::npos);
    CHECK(lumps.find("levels/01/scene/00_ntsc.bin\t") != std::string::npos);
    CHECK(fs::exists(out / "decompileinfo.json"));
    CHECK(!fs::exists(o.proj / "decompiler_out" / "_temp"));
}

// Checks the extract step's files and report, then the decompile step's, on a synthetic rac1 disc.
void extract_then_decompile() {
    const Scratch s;
    const std::vector<assets::u8> elf = test::fake_elf("Ratchet & Clank");
    const std::string sha = assets::disc::to_hex(assets::disc::sha1(elf));

    const GameVersion known[] = {
        fake_version("rac1-ntsc", "rac1/ntsc", Game::Rac1, "SCUS_971.99", sha)
    };
    Options o;

    o.image = s.write("game.iso", test::rac1_disc("SCUS_971.99", elf));
    o.game = "rac1";
    o.proj = s.dir() / "proj";
    o.minimum_size = 0;
    o.known = known;

    check_extract(o, elf, sha);
    check_decompile(o);

    // Every step: the compile step does not exist yet.
    o.decompile = false;
    const Run all = run_with(o, true);

    CHECK(all.status == 1);
    CHECK(last_error_code(all.output) == 4060);
}

// Checks the error codes for another build, another game, a non-game disc and a non-ISO file.
void refusals() {
    const Scratch s;
    const std::vector<assets::u8> elf = test::fake_elf("Ratchet & Clank");
    const std::string sha = assets::disc::to_hex(assets::disc::sha1(elf));
    Options o;

    o.image = s.write("game.iso", test::rac1_disc("SCUS_971.99", elf));
    o.game = "rac1";
    o.proj = s.dir() / "proj";
    o.minimum_size = 0;
    o.extract = true;

    // The serial is known, its boot executable is another build. The hash outlives the
    // version, whose field only views it.
    const std::string other_sha1(40, '0');

    const GameVersion other_build[] = {
        fake_version("rac1-ntsc", "rac1/ntsc", Game::Rac1, "SCUS_971.99", other_sha1)
    };
    o.known = other_build;
    Run r = run_with(o, true);

    CHECK(r.status == 1 && last_error_code(r.output) == 4002);
    CHECK(r.output.find("game.json") != std::string::npos);  // the line a maintainer adds
    CHECK(!fs::exists(o.proj / "iso_data" / "rac1"));

    // A disc of another game of the series.
    const GameVersion right[] = {
        fake_version("rac1-ntsc", "rac1/ntsc", Game::Rac1, "SCUS_971.99", sha)
    };
    o.known = right;
    o.game = "rac2";
    r = run_with(o, true);
    CHECK(r.status == 1 && last_error_code(r.output) == 4001);

    // Not a PlayStation 2 game disc.
    o.game = "rac1";
    o.image = s.write("other.iso", test::make_iso(40, {{"README.TXT", test::bytes_of("hello")}}));
    r = run_with(o, true);
    CHECK(r.status == 1 && last_error_code(r.output) == 4000);

    // Not an ISO 9660 image at all.
    o.image = s.write("junk.iso", std::vector<assets::u8>(std::size_t{64} * 2048, 0x5a));
    r = run_with(o, false);
    CHECK(r.status == 1 && r.output.starts_with("error 4020:"));
}

// Checks that a known disc whose layout the decompile step does not know is extracted, not
// decompiled.
void unknown_layout_does_not_decompile() {
    const Scratch s;
    const std::vector<assets::u8> elf = test::fake_elf("Going Commando");
    const std::string sha = assets::disc::to_hex(assets::disc::sha1(elf));

    const GameVersion known[] = {
        fake_version("rac2-ntsc", "rac2/ntsc", Game::Rac2, "SCUS_972.68", sha)
    };
    Options o;

    o.image = s.write(
        "rac2.iso",
        test::make_iso(40, {{"SYSTEM.CNF", test::system_cnf("SCUS_972.68")}, {"SCUS_972.68", elf}})
    );
    o.game = "rac2";
    o.proj = s.dir() / "proj";
    o.minimum_size = 0;
    o.known = known;
    o.extract = true;
    CHECK(run_with(o, true).status == 0);
    o.extract = false;
    o.decompile = true;
    const Run r = run_with(o, true);

    CHECK(r.status == 1 && last_error_code(r.output) == 4060);
}

}  // namespace

// Runs each check of the extractor.
// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main() {
    json_strings();
    image_checks();
    extract_then_decompile();
    refusals();
    unknown_layout_does_not_decompile();

    return openrac::test::result();
}
