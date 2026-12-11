// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Adapted from ReRAC (https://github.com/re-rac/rerac), crates/rc-extract/src/lib.rs and
// json.rs (the JSON-lines stream of docs/plan/launcher_contract.md): ISC License,
// Copyright (c) 2026 ReRAC contributors.
//
// What the extractor tells whoever runs it. Failures carry OpenGOAL's numbers
// for the same failures (its extractor's ExtractorErrorCode), as
// tools/extractor.py does, so a player's report reads the same in both
// projects; 4060 and up are OpenRAC's own. Output is either lines for a
// person or, with --json, one JSON object per line for the launcher:
//
//   {"type":"progress","stage":"identify|copy|decompile","done":N,"total":N,"file":"..."}
//   {"type":"info","message":"..."}
//   {"type":"disc","serial":"...","version":"rac1/pal","region":"PAL","game":"rac1",
//    "title":"...","supported":true,"boot_sha1":"..."}
//   {"type":"error","code":4002,"message":"..."}
//   {"type":"done","elapsed_ms":N}
//
// Every run ends with exactly one "done" or one "error" line, and nothing
// after it. Progress lines are limited to about ten a second; each stage ends
// with a line where done == total.

#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>

namespace openrac::extract {

// The numbered failures: OpenGOAL's numbers where it has the same failure, 4060 and up OpenRAC's.
enum class ErrorCode : int {
    NoBootExecutable = 4000,  // no SYSTEM.CNF, or the file it names is missing
    UnknownVersion = 4001,    // not a version of this game OpenRAC knows
    UnknownBuild = 4002,      // the serial is known, its boot executable is not
    WrongFileCount = 4011,    // the image does not hold the files of its build
    WrongContents = 4012,     // the files are not those of the build
    NotIso = 4020,            // not an ISO 9660 image
    DecompileFailed = 4030,   // the disc's data is not what its layout says
    NotImageFile = 4040,      // not a disc image file (.iso)
    ImageTooSmall = 4041,     // too small for a PS2 disc
    NotYet = 4060,            // OpenRAC: this step does not exist yet for this game
    NoSpace = 4061,           // OpenRAC: not enough free space where the files go
    CannotWrite = 4062,       // OpenRAC: a file or folder could not be written
    CannotRead = 4063,        // OpenRAC: the image could not be read, or is truncated
};

// Returns what `code` means, in one sentence for the player.
std::string_view error_text(ErrorCode code);

// A failure of the extractor: its number and the detail of this case (a path, a count). what() is
// the whole line, "error NNNN: meaning (detail)".
class ExtractError : public std::runtime_error {
public:
    // Makes the failure `code`; `detail` may be empty.
    explicit ExtractError(ErrorCode code, std::string detail = {});

    // Returns the failure's number.
    ErrorCode code() const { return m_code; }

    // Returns the detail of this case; empty when there is none.
    const std::string& detail() const { return m_detail; }

private:
    ErrorCode m_code;      // The failure's number.
    std::string m_detail;  // The detail of this case.
};

// The stages a progress line names.
enum class Stage {
    Identify,
    Copy,
    Decompile,
};

// What identify learned, as the "disc" line reports it.
struct DiscReport {
    std::string serial;      // The disc's serial.
    std::string version;     // The build's key, such as "rac1/pal"; empty when it is not known.
    std::string region;      // The build's region, or SYSTEM.CNF's VMODE, or "unknown".
    std::string game;        // "rac1" to "rac4", or "unknown".
    std::string title;       // The build's or the game's title, or the volume name.
    bool supported = false;  // True when the build is in the table.
    std::string boot_sha1;   // The boot executable's SHA-1, lower-case hex.
};

// Prints what the extractor tells whoever runs it, as lines for a person or as JSON lines.
//
// It does not own the streams. One thread uses it.
class Reporter {
public:
    // Lines for a person go to `out` (failures to `err`); JSON lines all go
    // to `out`.
    explicit Reporter(bool json, std::FILE* out = stdout, std::FILE* err = stderr);

    // Returns whether the output is JSON lines.
    bool json() const { return m_json; }

    // Prints `message` as an info line, or as it is for a person.
    void info(std::string_view message);
    // Prints how far `stage` is: `done` of `total` bytes, at `file`. Only JSON output has progress
    // lines, about ten a second, and always the one where `done` equals `total`.
    void progress(Stage stage, std::uint64_t done, std::uint64_t total, std::string_view file);
    // Prints what the disc is: a "disc" line, or a one-line summary for a person.
    void disc(const DiscReport& disc);
    // Prints the failure: an "error" line, or the whole message on the error stream for a person.
    void error(const ExtractError& error);
    // Ends a run that succeeded: the "done" line with the time the run took; nothing for a person.
    void done();

private:
    // Writes `text` and a newline to `to`, and flushes it.
    void line(std::FILE* to, const std::string& text);

    bool m_json;       // True for JSON lines.
    std::FILE* m_out;  // Where lines go; the caller owns it.
    std::FILE* m_err;  // Where a person's failures go; the caller owns it.

    // When the Reporter was made, for the "done" line's elapsed_ms.
    std::chrono::steady_clock::time_point m_start;
    // When the last progress line was printed, to keep them to about ten a second.
    std::chrono::steady_clock::time_point m_last_progress{};
};

// `text` as a JSON string, quotes included.
std::string json_string(std::string_view text);

}  // namespace openrac::extract
