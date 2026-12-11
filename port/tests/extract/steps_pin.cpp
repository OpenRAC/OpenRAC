// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Pins what the extractor's steps print and write, for the refactor of extract/extractor.cpp:
// identify, extract_disc and decompile_disc. The expected values were read from a run of the code
// before the refactor, odd ones included (--validate alone copies the files too). The discs are
// the synthetic ones of tests/disc/synthetic_disc.h, written to a temporary folder, against a
// table of builds made for them; no byte of a real disc.

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

#include "assets/disc/checksum.h"
#include "extract/extractor.h"
#include "tests/check.h"
#include "tests/disc/synthetic_disc.h"

namespace {

namespace fs = std::filesystem;
using openrac::assets::Game;
using openrac::assets::GameVersion;
using openrac::assets::Region;
using openrac::assets::u8;
using openrac::extract::Options;
using openrac::extract::Reporter;

// The serial of the synthetic RAC1 disc, which is also its boot executable's name.
constexpr std::string_view kSerial = "SCUS_971.99";

// What a run returned and printed.
struct Run {
    int status = 0;      // run()'s exit status.
    std::string output;  // Everything it printed, both streams in order.
};

// A folder of its own under the system's temporary folder, removed with everything in it when
// the owner goes.
class Scratch {
public:
    // Makes the folder.
    Scratch() {
        m_dir = fs::temp_directory_path()
                / ("openrac-extract-pin-" + std::to_string(std::random_device{}()));
        fs::create_directories(m_dir);
    }

    // Removes the folder and what is in it.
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
    [[nodiscard]] fs::path write(const std::string& name, const std::vector<u8>& bytes) const {
        const fs::path path = m_dir / name;
        std::ofstream out(path, std::ios::binary);

        out.write(
            reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())
        );

        return path;
    }

private:
    fs::path m_dir;  // The folder.
};

// Returns the whole of the file at `path`; empty when it cannot be read.
std::string slurp(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);

    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Closes a C stream; the deleter of TempFile.
struct FileCloser {
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): the deleter is the stream's one owner
    void operator()(std::FILE* file) const { std::fclose(file); }
};

// A temporary C stream, closed (and so removed) when its owner goes.
using TempFile = std::unique_ptr<std::FILE, FileCloser>;

// Runs the steps `options` names, printing as JSON lines when `json`, and returns what happened.
Run run_with(const Options& options, bool json) {
    const TempFile out(std::tmpfile());
    Reporter report(json, out.get(), out.get());
    const int status = openrac::extract::run(options, report);
    std::string text;
    std::vector<char> buffer(4096);
    std::size_t n = 0;

    std::fflush(out.get());
    std::fseek(out.get(), 0, SEEK_SET);

    // Read back everything the run printed.
    while ((n = std::fread(buffer.data(), 1, buffer.size(), out.get())) != 0) {
        text.append(buffer.data(), n);
    }

    return {status, text};
}

// A build for the table: the RAC1 NTSC key, with the serial and boot executable hash given.
GameVersion test_version(std::string_view serial, std::string_view sha1) {
    return GameVersion{
        "rac1-ntsc",
        "rac1/ntsc",
        Game::Rac1,
        Region::NtscU,
        "Test",
        serial,
        "RATCHETANDCLANK",
        "1.00",
        0,
        "",
        0,
        sha1,
        60
    };
}

// The synthetic RAC1 disc, its boot executable's hash and a table that knows it, in a scratch
// folder; options() asks for nothing yet.
class Fixture {
public:
    Fixture()
        : m_elf(openrac::test::fake_elf("Ratchet & Clank")),
          m_sha1(openrac::assets::disc::to_hex(openrac::assets::disc::sha1(m_elf))),
          m_known{test_version(kSerial, m_sha1)} {
        m_image = m_scratch.write("game.iso", openrac::test::rac1_disc(kSerial, m_elf));
    }

    // Returns options on the disc for rac1 in the scratch folder's "proj", with no step named.
    [[nodiscard]] Options options() const {
        Options o;

        o.image = m_image;
        o.game = "rac1";
        o.proj = m_scratch.dir() / "proj";
        o.minimum_size = 0;
        o.known = m_known;

        return o;
    }

    // Returns the boot executable's SHA-1.
    [[nodiscard]] const std::string& sha1() const { return m_sha1; }

    // Returns the scratch folder.
    [[nodiscard]] const Scratch& scratch() const { return m_scratch; }

private:
    Scratch m_scratch;                 // Where the disc and the project are.
    std::vector<u8> m_elf;             // The boot executable.
    std::string m_sha1;                // Its SHA-1, lower-case hex.
    std::vector<GameVersion> m_known;  // The table: the one build, viewing m_sha1.
    fs::path m_image;                  // The disc image.
};

// Returns the lines of `text`, each without its newline.
std::vector<std::string> lines_of(std::string_view text) {
    std::vector<std::string> lines;
    std::size_t start = 0;

    // One line per newline; text after the last newline is a line too.
    while (start < text.size()) {
        const std::size_t end = std::min(text.find('\n', start), text.size());

        lines.emplace_back(text.substr(start, end - start));
        start = end + 1;
    }

    return lines;
}

// Says whether the disc image line is one of the two forms: a hard link, or a copy.
bool is_disc_iso_line(std::string_view line, const fs::path& image) {
    return line == "  disc.iso: linked to " + image.string()
           || line == "  disc.iso: copied from " + image.string();
}

// ---- Extracting ----

// An extract for a person prints the disc, each file and where the files went, in this order.
void test_a_person_reads_each_step_of_an_extract() {
    const Fixture f;
    Options o = f.options();

    o.extract = true;
    const Run r = run_with(o, false);
    const std::vector<std::string> lines = lines_of(r.output);
    const std::string folder = (o.proj / "iso_data" / "rac1").string();

    CHECK(r.status == 0);
    CHECK(lines.size() == 7);

    // Too few lines to compare one by one.
    if (lines.size() != 7) {
        return;
    }

    CHECK(lines[0] == "SCUS_971.99: Test (NTSC-U, rac1/ntsc)");
    CHECK(lines[1] == "game.iso: 2 files on the disc, boot executable SCUS_971.99");
    CHECK(lines[2] == "  SYSTEM.CNF: 59 bytes");
    CHECK(lines[3] == "  SCUS_971.99: 5000 bytes");
    CHECK(
        lines[4]
        == "validated: Test (NTSC-U, SCUS_971.99), boot executable SHA-1 matches "
           "games/rac1/game.json"
    );
    CHECK(is_disc_iso_line(lines[5], fs::absolute(o.image)));
    CHECK(lines[6] == "extracted to " + folder);
}

// The JSON lines of an extract: identify's two lines, the disc, each stage's whole line, done last.
void test_json_lines_of_an_extract() {
    const Fixture f;
    Options o = f.options();

    o.extract = true;
    const Run r = run_with(o, true);
    const std::vector<std::string> lines = lines_of(r.output);

    CHECK(r.status == 0);
    CHECK(lines.size() >= 4);
    CHECK(
        lines.at(0)
        == R"({"type":"progress","stage":"identify","done":0,"total":1,"file":"SYSTEM.CNF"})"
    );
    CHECK(
        lines.at(1)
        == R"({"type":"progress","stage":"identify","done":1,"total":1,"file":"SCUS_971.99"})"
    );
    CHECK(
        lines.at(2)
        == R"({"type":"disc","serial":"SCUS_971.99","version":"rac1/ntsc","region":"NTSC-U",)"
           R"("game":"rac1","title":"Test","supported":true,"boot_sha1":")"
               + f.sha1() + R"("})"
    );
    CHECK(
        r.output.find(R"({"type":"progress","stage":"copy","done":5059,"total":5059,"file":""})")
        != std::string::npos
    );
    CHECK(
        r.output.find(R"({"type":"info","message":"  SCUS_971.99: 5000 bytes"})")
        != std::string::npos
    );
    CHECK(lines.back().starts_with(R"({"type":"done","elapsed_ms":)"));
}

// buildinfo.json records the serial, the build, the boot executable's hash and the files' hash.
void test_buildinfo_records_the_extract() {
    const Fixture f;
    Options o = f.options();

    o.extract = true;
    CHECK(run_with(o, true).status == 0);
    CHECK(
        slurp(o.proj / "iso_data" / "rac1" / "buildinfo.json")
        == "[\n  {\n    \"serial\": \"SCUS_971.99\",\n    \"version\": \"rac1/ntsc\",\n"
           "    \"elf_sha1\": \""
               + f.sha1()
               + "\",\n    \"files\": 2,\n"
                 "    \"contents\": "
                 "\"f94b1808cb765ac37b6eb774791cfb1196897435a35b9016a6600c6cb183ffce\",\n"
                 "    \"image\": \"game.iso\"\n  }\n]\n"
    );
    CHECK(fs::exists(o.proj / "iso_data" / "rac1" / "disc.iso"));
}

// --validate alone runs the whole of --extract: it copies the files too.
void test_validate_alone_copies_the_files_too() {
    const Fixture f;
    Options o = f.options();

    o.validate = true;
    CHECK(run_with(o, true).status == 0);
    CHECK(fs::exists(o.proj / "iso_data" / "rac1" / "SCUS_971.99"));
    CHECK(fs::exists(o.proj / "iso_data" / "rac1" / "buildinfo.json"));
    CHECK(!fs::exists(o.proj / "decompiler_out"));
}

// A build the table lacks prints the line a maintainer would add to game.json before the failure.
void test_an_unknown_build_prints_the_line_a_maintainer_adds() {
    const Fixture f;
    Options o = f.options();
    const std::string other_sha1(40, '0');
    const GameVersion other_build[] = {test_version(kSerial, other_sha1)};

    o.known = other_build;
    o.extract = true;
    const Run r = run_with(o, false);
    const std::vector<std::string> lines = lines_of(r.output);

    CHECK(r.status == 1);
    CHECK(lines.size() == 4);
    CHECK(lines.at(0) == "SCUS_971.99: Ratchet & Clank, a build OpenRAC does not know");
    CHECK(
        lines.at(1)
        == "If this is a genuine disc OpenRAC does not know yet, a maintainer can add it to "
           "games/<game>/game.json:"
    );
    CHECK(
        lines.at(2)
        == R"({"serial": "SCUS_971.99", "boot": {"sha1": ")" + f.sha1() + R"(", "size": 5000}})"
    );
    CHECK(
        lines.at(3)
        == "error 4002: the boot executable is not the build OpenRAC knows for this serial (a "
           "different revision, or a damaged image) (SCUS_971.99 with a boot executable of "
           "SHA-1 "
               + f.sha1() + ")"
    );
}

// A disc whose file table holds a name outside the safe characters is refused before any copy.
void test_an_unsafe_file_name_is_refused() {
    const Fixture f;
    const std::vector<u8> elf = openrac::test::fake_elf("Ratchet & Clank");
    Options o = f.options();

    o.image = f.scratch().write(
        "odd.iso",
        openrac::test::make_iso(
            40,
            {{"SYSTEM.CNF", openrac::test::system_cnf(kSerial)},
             {std::string(kSerial), elf},
             {"A$B.TXT", openrac::test::bytes_of("x")}}
        )
    );
    o.extract = true;
    const Run r = run_with(o, false);

    CHECK(r.status == 1);
    CHECK(r.output.ends_with(
        "error 4020: the image is not an ISO 9660 disc image (a file name OpenRAC will not "
        "write: A$B.TXT)\n"
    ));
    CHECK(!fs::exists(o.proj / "iso_data" / "_temp"));
}

// ---- Identifying ----

// The table's serial matches the disc's in any case.
void test_the_serial_matches_in_any_case() {
    const Fixture f;
    const std::string lower_serial = "scus_971.99";
    const GameVersion lower[] = {test_version(lower_serial, f.sha1())};
    const openrac::assets::disc::IsoImage iso = openrac::extract::open_image(f.options().image);
    const openrac::extract::Identity id = openrac::extract::identify(iso, lower);

    CHECK(id.version == &lower[0]);
    CHECK(id.serial == "SCUS_971.99");
    CHECK(id.disc_version == "1.00");
    CHECK(id.vmode == "NTSC");
    CHECK(id.volume == "RATCHETANDCLANK");
    CHECK(id.boot_size == 5000);
    CHECK(id.boot_sha1 == f.sha1());
}

// A serial of the table with another boot executable names the game but no build.
void test_a_known_serial_with_another_build_names_only_the_game() {
    const Fixture f;
    const std::string other_sha1(40, '0');

    const GameVersion other_build[] =
        {test_version("SLUS_000.01", ""), test_version(kSerial, other_sha1)};
    const openrac::assets::disc::IsoImage iso = openrac::extract::open_image(f.options().image);
    const openrac::extract::Identity id = openrac::extract::identify(iso, other_build);
    const openrac::extract::DiscReport report = openrac::extract::disc_report(id);

    CHECK(id.version == nullptr);
    CHECK(id.game == Game::Rac1);
    CHECK(report.version.empty());
    CHECK(report.region == "NTSC");
    CHECK(report.game == "rac1");
    CHECK(report.title == "Ratchet & Clank");
    CHECK(!report.supported);
}

// A SYSTEM.CNF that names a boot executable the disc lacks is refused with that name.
void test_a_boot_executable_missing_from_the_disc_is_refused() {
    const Fixture f;
    Options o = f.options();

    o.image = f.scratch().write(
        "noboot.iso",
        openrac::test::make_iso(40, {{"SYSTEM.CNF", openrac::test::system_cnf(kSerial)}})
    );
    o.extract = true;
    const Run r = run_with(o, false);

    CHECK(r.status == 1);
    CHECK(
        r.output
        == "error 4000: the image has no boot executable (no SYSTEM.CNF, or the file it names is "
           "missing) (SYSTEM.CNF boots /SCUS_971.99, which is not on the disc)\n"
    );
}

// ---- Decompiling ----

// A decompile for a person prints the counts and the folder; lumps.tsv lists written files first.
void test_a_person_reads_each_step_of_a_decompile() {
    const Fixture f;
    Options o = f.options();

    o.extract = true;
    CHECK(run_with(o, true).status == 0);
    o.extract = false;
    o.decompile = true;
    const Run r = run_with(o, false);
    const fs::path out = o.proj / "decompiler_out" / "rac1";

    CHECK(r.status == 0);
    CHECK(
        r.output
        == "  6 files written, 8 lumps indexed in lumps.tsv\n  0 lumps unpacked\ndecompiled to "
               + out.string() + "\n"
    );
    CHECK(
        slurp(out / "lumps.tsv")
        == "# path\toffset in disc.iso\tbytes\ntoc.bin\t3072000\t10592\n"
           "levels/01/level_header.bin\t3092480\t9268\nlevels/01/overlay.bin\t3104896\t32\n"
           "levels/01/core_data.bin\t3105024\t80\nlevels/01/gameplay_ntsc.bin\t3108864\t2048\n"
           "levels/01/gameplay_pal.bin\t3110912\t2048\nboot/SCUS_971.99\t45056\t5000\n"
           "boot/SYSTEM.CNF\t43008\t59\nglobal/save_game.bin\t3133440\t2048\n"
           "global/credits_images_pal/000.bin\t3139584\t2048\n"
           "global/mpegs/021.bin\t3135488\t1000\nglobal/mpegs/040.bin\t3137536\t500\n"
           "levels/01/scene/00_ntsc.bin\t3112960\t4096\nlevels/01/scene/00_pal.bin\t3117056\t4096\n"
    );
    CHECK(
        slurp(out / "decompileinfo.json")
        == "{\n  \"version\": \"rac1/ntsc\",\n  \"format\": 1,\n  \"levels\": 1\n}\n"
    );
    CHECK(fs::file_size(out / "levels/01/overlay.bin") == 32);
    CHECK(!fs::exists(out / "levels/01/unpacked"));
    CHECK(!fs::exists(out / "boot"));
}

// A decompile with no extract before it is refused and names the folder it looked in.
void test_decompile_without_an_extract_is_refused() {
    const Fixture f;
    Options o = f.options();

    o.decompile = true;
    const Run r = run_with(o, false);

    CHECK(r.status == 1);
    CHECK(
        r.output
        == "error 4030: the disc's data is not what this build's layout says (a damaged image) ("
               + (o.proj / "iso_data" / "rac1").string()
               + " has no extracted disc: run --extract first)\n"
    );
}

// A decompile of an extract whose build is not in the table any more is refused.
void test_decompile_of_a_build_the_table_lacks_is_refused() {
    const Fixture f;
    Options o = f.options();

    o.extract = true;
    CHECK(run_with(o, true).status == 0);
    GameVersion pal = test_version(kSerial, f.sha1());

    pal.key = "rac1/pal";
    const GameVersion none[] = {pal};

    o.known = none;
    o.extract = false;
    o.decompile = true;
    const Run r = run_with(o, false);

    CHECK(r.status == 1);
    CHECK(r.output.ends_with("(buildinfo.json names rac1/ntsc)\n"));
    CHECK(r.output.starts_with("error 4030: "));
}

}  // namespace

// NOLINTNEXTLINE(bugprone-exception-escape): a test; an exception ends it, and ctest counts a failure
int main() {
    test_a_person_reads_each_step_of_an_extract();
    test_json_lines_of_an_extract();
    test_buildinfo_records_the_extract();
    test_validate_alone_copies_the_files_too();
    test_an_unknown_build_prints_the_line_a_maintainer_adds();
    test_an_unsafe_file_name_is_refused();
    test_the_serial_matches_in_any_case();
    test_a_known_serial_with_another_build_names_only_the_game();
    test_a_boot_executable_missing_from_the_disc_is_refused();
    test_a_person_reads_each_step_of_a_decompile();
    test_decompile_without_an_extract_is_refused();
    test_decompile_of_a_build_the_table_lacks_is_refused();

    return openrac::test::result();
}
