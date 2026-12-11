// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// openrac-extractor IMAGE --game GAME [--proj-path DIR] [--extract] [--validate]
//                   [--decompile] [--compile] [--json]
//
// Sets a game up from the image of the player's own disc (extractor.h). The
// command line is tools/extractor.py's; --json prints the launcher's JSON
// lines (report.h). Exit status 0, or 1 after "error NNNN: ...".

#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

#include "extract/extractor.h"

namespace openrac::extract {
namespace {

// The help text, printed for -h and after every command-line error.
constexpr const char* kUsage =
    "usage: openrac-extractor IMAGE --game GAME [--proj-path DIR] [--extract] [--validate]\n"
    "                         [--decompile] [--compile] [--json]\n"
    "\n"
    "Sets a game up from the image (.iso) of your own disc. With no step named, runs\n"
    "them all. GAME is rac1, rac2, rac3 or rac4; DIR defaults to the current folder.\n";

// What the command line asks for.
struct CommandLine {
    Options options;    // The image, the game, the project folder and the steps.
    bool json = false;  // True for --json: the launcher's JSON lines.
};

// Prints `problem` and the help text to the error stream; returns the exit status 2 for main.
int usage(const char* problem) {
    std::fprintf(stderr, "openrac-extractor: %s\n%s", problem, kUsage);
    return 2;
}

// Reads the value of the option `name` when argv[`i`] is it, in the "--name=value" form or as the
// next argument, which `i` then moves to. Empty when argv[`i`] is another argument, or is `name`
// with no argument after it.
std::optional<std::string> option_value(std::string_view name, int argc, char** argv, int& i) {
    const std::string_view arg = argv[i];

    // The "--name=value" form: the value follows the equals sign.
    if (arg.starts_with(name) && arg.size() > name.size() && arg[name.size()] == '=') {
        return std::string(arg.substr(name.size() + 1));
    }

    // The "--name value" form: the value is the next argument, which must exist.
    if (arg == name && i + 1 < argc) {
        return std::string(argv[++i]);
    }

    return std::nullopt;
}

// Reads argv[`i`], with its value when it takes one, into `line`. False when it is no argument
// the extractor knows, or a second image.
bool read_argument(CommandLine& line, int argc, char** argv, int& i) {
    const std::string_view arg = argv[i];
    std::optional<std::string> value = option_value("--game", argc, argv, i);

    // --game has a short form, -g.
    if (!value) {
        value = option_value("-g", argc, argv, i);
    }

    // Each flag has a short and a long form; --proj-path and --json have only the long one.
    if (value) {
        line.options.game = *value;
    } else if (auto proj = option_value("--proj-path", argc, argv, i)) {
        line.options.proj = *proj;
    } else if (arg == "-e" || arg == "--extract") {
        line.options.extract = true;
    } else if (arg == "-v" || arg == "--validate") {
        line.options.validate = true;
    } else if (arg == "-d" || arg == "--decompile") {
        line.options.decompile = true;
    } else if (arg == "-c" || arg == "--compile") {
        line.options.compile = true;
    } else if (arg == "--json") {
        line.json = true;
    } else if (!arg.starts_with('-') && line.options.image.empty()) {
        // The first argument that is not a flag is the image.
        line.options.image = std::string(arg);
    } else {
        return false;
    }

    return true;
}

}  // namespace
}  // namespace openrac::extract

// Reads tools/extractor.py's command line and runs the steps it names. Exits 2 with the help text
// for a command line it cannot use, 0 for --help, otherwise with run()'s status.
int main(int argc, char** argv) {
    using openrac::extract::usage;
    openrac::extract::CommandLine line;

    // Every argument is a step flag, an option with a value, or the image.
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];

        // Help is printed and the program ends with success, before anything is checked.
        if (arg == "-h" || arg == "--help") {
            std::fputs(openrac::extract::kUsage, stdout);
            return 0;
        }

        // An argument the extractor does not know ends the program with the help text.
        if (!openrac::extract::read_argument(line, argc, argv, i)) {
            return usage(("unknown argument " + std::string(arg)).c_str());
        }
    }

    // The image is the only required argument; without it there is nothing to set up.
    if (line.options.image.empty()) {
        return usage("no image named");
    }

    const std::string& game = line.options.game;

    // Only the games the extractor has a table for are accepted.
    if (game != "rac1" && game != "rac2" && game != "rac3" && game != "rac4") {
        return usage("--game must be rac1, rac2, rac3 or rac4");
    }

    openrac::extract::Reporter report(line.json);

    return openrac::extract::run(line.options, report);
}
