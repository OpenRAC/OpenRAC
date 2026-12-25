// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Enhanced baker command-line dispatch for interior inference, GI and reflection transport.

#include <algorithm>
#include <array>
#include <bit>
#include <cfenv>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <new>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#if !defined(_WIN32)
#include <dlfcn.h>
#include <signal.h>
#include <unistd.h>
#include <unwind.h>
#endif

#include "common/json.h"
#include "common/profiler.h"
#include "polaris/enhanced/lighting/bake_material.h"
#include "polaris/enhanced/lighting/bake_workers.h"
#include "polaris/enhanced/lighting/probe_texture_encode.h"
#include "polaris/enhanced/tools/baker/batch.h"
#include "polaris/enhanced/tools/baker/batch_command.h"
#include "polaris/enhanced/tools/baker/output/debug_preview.h"
#include "polaris/enhanced/tools/baker/output/environment_stage.h"
#include "polaris/enhanced/tools/baker/output/gi_support_audit.h"
#include "polaris/enhanced/tools/baker/output/original_texture_cache.h"
#include "polaris/enhanced/tools/baker/output/probe_packaging.h"
#include "polaris/enhanced/tools/baker/output/report.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/coordinator.h"
#include "polaris/enhanced/tools/baker/pipeline/pipeline.h"
#include "polaris/enhanced/tools/baker/planning/structure_hints.h"
#include "polaris/enhanced/tools/baker/probe_device.h"
#include "polaris/enhanced/tools/baker/sources/activation.h"
#include "polaris/enhanced/tools/baker/sources/emission_migration.h"
#include "polaris/enhanced/tools/baker/sources/emission_prepare.h"
#include "polaris/enhanced/tools/baker/sources/emission_review.h"
#include "polaris/enhanced/tools/baker/sources/emission_textures.h"
#include "polaris/enhanced/tools/baker/sources/interior_prepare.h"
#include "polaris/enhanced/tools/baker/sources/interior_sources.h"
#include "polaris/enhanced/tools/baker/sources/interior_stage.h"
#include "polaris/enhanced/tools/baker/sources/level_scene.h"
#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"
#include "polaris/enhanced/tools/baker/sources/probe_grid.h"
#include "polaris/enhanced/tools/water/water_bake.h"
#include "polaris/enhanced/tools/water/water_source.h"

namespace fs = std::filesystem;
using namespace openrac;
using namespace openrac::lighting;

namespace {
// ---- Standalone command parsing ----

// Rejects partial and signed integer controls before any asset is loaded.
unsigned integer(std::string_view text) {
    unsigned out = 0;
    auto result = std::from_chars(text.data(), text.data() + text.size(), out);

    // The whole text must be a number.
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
        throw std::runtime_error("invalid integer option");
    }

    return out;
}

// Rejects trailing text and nonfinite scalar controls.
float real(const std::string& text) {
    std::size_t end = 0;
    const float value = std::stof(text, &end);

    // The whole text must be a finite number.
    if (end != text.size() || !std::isfinite(value)) {
        throw std::runtime_error("invalid float option");
    }

    return value;
}

// Prints the standalone preparation, inspection and transport entry points.
void usage() {
    std::cout
        << "Offline enhanced lighting bake (no game window)\n"
        << "openrac-enhanced-baker --inspect-emissive-task LEVELS_DIR REVIEW_JSON TASK_ID\n"
        << "openrac-enhanced-baker --calculate-mesh-emission LEVEL_DIR\n"
        << "openrac-enhanced-baker --migrate-mesh-emission LEVEL_DIR MATERIAL_OVERRIDES.json\n"
        << "openrac-enhanced-baker --bake-all --levels-dir DIR --output-dir DIR [--mods-dir DIR] "
           "[--update]\n"
        << "  --jobs N --memory-mib N\n"
        << "  --lz4-assets | --no-lz4-assets (lossless file compression; default on when "
           "available)\n"
        << "  --compression auto|none|bc6h|astc (colour: default auto; ASTC colour requires HDR "
           "support)\n"
        << "openrac-enhanced-baker --level-dir DIR [--inspect | --output FILE | --verify FILE]\n"
        << "openrac-enhanced-baker --audit-gi BAKE_DIR --receivers RECEIVERS.json\n"
        << "openrac-enhanced-baker --bake-bricks BAKE_DIR OUTPUT.orpb [RADIUS_MULTIPLIER]\n"
        << "openrac-enhanced-baker --hash-bricks INPUT.orpb OUTPUT.orpb\n"
        << "openrac-enhanced-baker --pack-runtime-bake BAKE_ROOT OUTPUT [--with-diagnostics]\n"
        << "openrac-enhanced-baker --bake-original-textures LEVEL_DIR LEVEL_BAKE_DIR\n"
        << "openrac-enhanced-baker --bake-free-bricks BAKE_DIR LEVEL_DIR OUTPUT.orpb "
           "[RADIUS_MULTIPLIER]\n"
        << "openrac-enhanced-baker --probe-header-bytes FILE (hex prefix, unwraps LZ4)\n"
        << "openrac-enhanced-baker --infer-interiors INPUT.json OUTPUT.json [SPACING]\n"
        << "openrac-enhanced-baker --prepare-level-interiors LEVEL_DIR GAMEPLAY.bin OUTPUT_DIR\n"
        << "openrac-enhanced-baker --prepare-level-emission LEVEL_DIR CATALOG.json DEFAULTS.json\n"
        << "openrac-enhanced-baker --print-emission-fingerprint LEVEL_DIR PROFILES_DIR\n"
        << "  --threads N (optional emission hashing worker budget)\n"
        << "openrac-enhanced-baker --decode-water LEVEL_DIR\n"
        << "openrac-enhanced-baker --bake-pokitaru-coast LEVEL_DIR X Y SIZE CELL\n"
        << "openrac-enhanced-baker --bake-coastal-wave PATCH.json PERIOD HEADING OFFSHORE_DEPTH\n"
        << "openrac-enhanced-baker --bake-ocean-spectrum PATCH.json OFFSHORE_DEPTH\n"
        << "openrac-enhanced-baker --bake-water INPUT.json OUTPUT.bin\n"
        << "  --print-interior-profile (interior stage cache identity, no scene load)\n"
        << "  --print-profile (resolved grid/quality defaults as JSON, no scene load)\n"
        << "  --batch-output DIR (prepare once, then read one JSON region plan on stdin)\n"
        << "  --debug-preview (with --batch-output: write bake-preview.html)\n"
        << "  --structure-preview DIR --level-dir LEVEL_DIR (preview structure placement without "
           "baking)\n"
        << "  --debug-preview-from BAKE_DIR --level-dir LEVEL_DIR [--no-prototypes] "
           "[--render-geometry] (preview an "
           "existing bake)\n"
        << "  --refresh-reflection-coverage BAKE_DIR --level-dir LEVEL_DIR (read-only surface "
           "audit)\n"
        << "  --prepare-interiors GAMEPLAY.bin (prepare interiors inside the batch process)\n"
        << "  --resume (with --batch-output: keep the grids a stopped bake verified)\n"
        << "  --spacing 128 (or X,Y,Z) --resolution 6 --rays 128 --bounces 2 --seed 1\n"
        << "  --tracy-wait SECONDS (wait up to 120 seconds for a Tracy capture)\n"
        << "  --threads 0 (all CPU threads; 1 for serial baking, same quality)\n"
        << "  --light-set 0 --environment 0.1 (uniform fallback radiance)\n"
        << "  --sky level|uniform --sky-intensity 1 (linear radiance multiplier)\n"
        << "  --bounds minX,minY,minZ,maxX,maxY,maxZ (optional local volume)\n"
        << "  --lattice-bounds minX,minY,minZ,maxX,maxY,maxZ (exact integer cell indices)\n"
        << "  --max-distance N (visibility range; default 1.5 times cell diagonal)\n"
        << "  --compare-coarse FILE (with --verify LOCAL_FILE)\n"
        << "Defaults: per-level probe-bake.json; explicit options override its settings.\n"
        << "Existing output files are never overwritten. Bakes stay local.\n";
}

// ---- Source preparation commands ----

// Runs interior inference through the same executable used for GI and reflection baking. Returns
// the exit code, 0.
int interior_command(int argc, char** argv) {
    // Input and output are required; the optional spacing remains in game units.
    if (argc != 4 && argc != 5) {
        throw std::runtime_error("--infer-interiors requires INPUT.json OUTPUT.json [SPACING]");
    }

    // The default floor-sample spacing is two game units.
    const float spacing = argc == 5 ? real(argv[4]) : 2.0f;
    const auto result = infer_interior_file(argv[2], argv[3], spacing);

    // Native diagnostics flow through main's existing failure handling.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    return 0;
}

// Runs native preparation alone for diagnostics and cold-cache regression checks. Returns the exit
// code, 0.
int prepare_interiors_command(int argc, char** argv) {
    // The standalone preparation stage needs a level, retained gameplay and an output directory.
    if (argc != 5) {
        throw std::runtime_error(
            "--prepare-level-interiors requires LEVEL_DIR GAMEPLAY.bin OUTPUT_DIR"
        );
    }

    const auto result = prepare_level_interiors(argv[2], argv[3], argv[4]);

    // Preserve the stage diagnostic through the existing command-line error boundary.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    return 0;
}

// Refreshes profiles before cache checks or scene loading without decoding meshes. Returns the
// exit code, 0.
int prepare_emission_command(int argc, char** argv) {
    // Paths are explicit so installed launchers use their matching tracked game profiles.
    if (argc != 5 && argc != 7) {
        throw std::runtime_error(
            "--prepare-level-emission requires LEVEL_DIR CATALOG.json DEFAULTS.json [--threads N]"
        );
    }

    BakeExecution execution{1};

    // Standalone preparation may use the same bounded hashing budget as automatic bakes.
    if (argc == 7) {
        // The optional thread count is at most 256.
        if (std::string_view(argv[5]) != "--threads" || integer(argv[6]) > 256) {
            throw std::runtime_error("emission threads must be between zero and 256");
        }

        execution.threads = integer(argv[6]);
    }

    const auto result = prepare_level_emission(argv[2], argv[3], argv[4], execution);

    // Source or publication errors keep the previous authored profile intact.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    std::cout << "emission_profile_changed " << static_cast<int>(*result) << '\n';

    return 0;
}

// Waits up to `seconds` for a Tracy capture to connect; throws when none does.
void wait_for_tracy(float seconds) {
    // Without a Tracy capture the wait fails.
    if (!profiling::wait_for_connection(
            std::chrono::milliseconds(static_cast<int>(seconds * 1000))
        )) {
        throw std::runtime_error("Tracy capture not connected (requires OPENRAC_TRACY)");
    }
}

// Runs a staged water bake, optionally waiting for a capture before the short numerical pipeline.
// Returns the exit code, 0.
int water_command(int argc, char** argv) {
    // Only the two required paths and an optional profiler wait are accepted.
    if (argc != 4 && argc != 6) {
        throw std::runtime_error(
            "--bake-water requires INPUT.json OUTPUT.bin [--tracy-wait SECONDS]"
        );
    }

    // A short bake can otherwise finish before an on-demand client connects.
    if (argc == 6) {
        const float seconds = real(argv[5]);

        // Profile waits retain the existing two-minute upper bound.
        if (std::string_view(argv[4]) != "--tracy-wait" || seconds < 0 || seconds > 120) {
            throw std::runtime_error("invalid water profiler wait");
        }

        // Waits stay on the controller, before any geometry is loaded.
        wait_for_tracy(seconds);
    }

    const auto result = openrac::lighting::water::bake(argv[2], argv[3]);

    // Failed staged pairs must never be installed by the caller.
    if (!result) {
        throw std::runtime_error(result.error().message);
    }

    return 0;
}

// ---- Crash report ----

#if !defined(_WIN32)
// Writes text to stderr from a signal handler (no allocation, no stdio).
void crash_write(const char* text) {
    std::size_t size = 0;

    // Count the text's length without calling into the library, which is unsafe in a signal
    // handler.
    while (text[size]) {
        ++size;
    }

    [[maybe_unused]] const auto written = ::write(STDERR_FILENO, text, size);
}

void crash_write_hex(std::uintptr_t value) {
    char text[2 + 16 + 1] = {'0', 'x'};
    int length = 2;

    // Write the hex digits, leaving out leading zeros.
    for (int shift = 60; shift >= 0; shift -= 4) {
        const unsigned digit = (value >> shift) & 0xF;

        // Skip leading zeros, but always write the last digit.
        if (digit || length > 2 || shift == 0) {
            text[length++] = static_cast<char>(digit < 10 ? '0' + digit : 'a' + digit - 10);
        }
    }

    text[length] = 0;
    crash_write(text);
}

// One stack frame: the module it is in and the offset inside it, which a build's symbols name.
_Unwind_Reason_Code crash_frame(_Unwind_Context* context, void* count) {
    auto& frames = *static_cast<int*>(count);
    const auto pc = static_cast<std::uintptr_t>(_Unwind_GetIP(context));

    // Stop after 32 frames.
    if (!pc || ++frames > 32) {
        return frames > 32 ? _URC_END_OF_STACK : _URC_NO_REASON;
    }

    crash_write("  at ");
    Dl_info info{};

    // Name the frame's module and offset when the loader knows them.
    if (dladdr(std::bit_cast<void*>(pc), &info) && info.dli_fname) {
        const char* name = info.dli_fname;

        // Keep only the file name of the module's path.
        for (const char* c = name; *c; ++c) {
            // A slash starts a new file name.
            if (*c == '/') {
                name = c + 1;
            }
        }

        crash_write(name);
        crash_write("+");
        crash_write_hex(pc - reinterpret_cast<std::uintptr_t>(info.dli_fbase));

        // Add the symbol's name when there is one.
        if (info.dli_sname) {
            crash_write(" ");
            crash_write(info.dli_sname);
        }
    } else {
        crash_write_hex(pc);
    }

    crash_write("\n");

    return _URC_NO_REASON;
}

// Names the fatal signal `sig` for the crash report.
const char* signal_name(int sig) {
    // A bad memory access through an unmapped address.
    if (sig == SIGSEGV) {
        return "SIGSEGV (bad memory access)";
    }

    // A bad memory access the bus refused.
    if (sig == SIGBUS) {
        return "SIGBUS (bad memory access)";
    }

    // An instruction the processor cannot run.
    if (sig == SIGILL) {
        return "SIGILL (illegal instruction)";
    }

    // A fault in arithmetic.
    if (sig == SIGFPE) {
        return "SIGFPE (arithmetic fault)";
    }

    // An abort.
    if (sig == SIGABRT) {
        return "SIGABRT (aborted)";
    }

    return "a fatal signal";
}

// A crash ends the bake with its cause and stack on stderr, so the launcher shows them.
void on_crash(int sig, siginfo_t* info, void*) {
    const char* name = signal_name(sig);

    crash_write("\nprobe bake: crashed with ");
    crash_write(name);

    // Faults name the address they hit; an abort has none.
    if (sig != SIGABRT) {
        crash_write(" at address ");
        crash_write_hex(reinterpret_cast<std::uintptr_t>(info->si_addr));
    }

    crash_write("\n");
    int frames = 0;

    _Unwind_Backtrace(crash_frame, &frames);
    // SA_RESETHAND restored the default action: raising again ends the process as the crash would.
    raise(sig);
}

void install_crash_report() {
    // Its own stack, so a stack overflow on the main thread is still reported.
    static char stack[64 * 1024];
    stack_t alternate{};

    alternate.ss_sp = stack;
    alternate.ss_size = sizeof(stack);
    sigaltstack(&alternate, nullptr);

    struct sigaction action{};
    action.sa_sigaction = on_crash;
    action.sa_flags = SA_SIGINFO | SA_RESETHAND | SA_ONSTACK;
    sigemptyset(&action.sa_mask);

    // Report each fatal signal.
    for (const int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) {
        sigaction(sig, &action, nullptr);
    }
}
#else
void install_crash_report() {}
#endif

// ---- Standalone commands ----

// Prints the emission texture fingerprint. Returns the exit code, 0.
int print_emission_fingerprint(int, char** argv) {
    std::cout << emission_texture_fingerprint(argv[2], argv[3]) << '\n';
    return 0;
}

// Prints the key of a mod's bake variant. Returns the exit code, 0.
int print_mod_key(int, char** argv) {
    std::cout << probe_variant_key(argv[2]) << '\n';
    return 0;
}

// Prints the input hash of a modded source. Returns the exit code, 0.
int print_modded_source(int, char** argv) {
    std::cout << probe_input_hash(argv[2], argv[3]) << '\n';
    return 0;
}

// Prints a level's mesh emission. Returns the exit code, 0.
int print_mesh_emission(int, char** argv) {
    std::cout << calculate_mesh_emission(argv[2]);
    return 0;
}

// Moves a level's mesh emission into the catalog. Returns the exit code, 0.
int migrate_emission(int, char** argv) {
    migrate_mesh_emission(argv[2], argv[3]);
    return 0;
}

// Inspects one emissive review task. Returns the exit code, 0.
int inspect_task(int argc, char** argv) {
    // The command takes three arguments.
    if (argc != 5) {
        throw std::runtime_error("--inspect-emissive-task requires LEVELS_DIR REVIEW_JSON TASK_ID");
    }

    inspect_emissive_task(argv[2], argv[3], argv[4], std::cout);

    return 0;
}

// One native process admits multiple levels while Python supplies preparation and plans. Returns
// the coordinator's exit code.
int coordinate(int, char**) {
    return coordinate_levels(std::cin, std::cout);
}

// Cache checks use a semantic water identity rather than the executable's build hash. Returns the
// exit code, 0.
int print_water_profile(int, char**) {
    std::cout << "{\"version\":1,\"algorithm\":\"native-water-v1\",\"format\":3}\n";
    return 0;
}

// Inspection exposes the declarative decoder without running numerical water baking. Returns the
// exit code, 0.
int decode_water(int, char** argv) {
    const auto decoded = water::decode_sources(argv[2]);

    // The water sources must decode.
    if (!decoded) {
        throw std::runtime_error(decoded.error().message);
    }

    std::cout << bake_json::json_text(*decoded) << '\n';

    return 0;
}

// The experimental patch is emitted separately from launcher water assets. Returns the exit code,
// 0.
int pokitaru_coast(int argc, char** argv) {
    // The coast bake takes five arguments.
    if (argc != 7) {
        throw std::runtime_error("--bake-pokitaru-coast requires LEVEL_DIR X Y SIZE CELL");
    }

    const auto patch = water::pokitaru_coast(
        argv[2], {real(argv[3]), real(argv[4])}, integer(argv[5]), real(argv[6])
    );

    // A failed coast bake is an error.
    if (!patch) {
        throw std::runtime_error(patch.error().message);
    }

    std::cout << *patch << '\n';

    return 0;
}

// The spectrum keeps its dominant coastal responses in one runtime sidecar. Returns the exit code,
// 0.
int ocean_spectrum(int argc, char** argv) {
    // The spectrum bake takes two arguments.
    if (argc != 4) {
        throw std::runtime_error("--bake-ocean-spectrum requires PATCH OFFSHORE_DEPTH");
    }

    const auto spectrum = water::ocean_spectrum(argv[2], real(argv[3]));

    // A failed spectrum bake is an error.
    if (!spectrum) {
        throw std::runtime_error(spectrum.error().message);
    }

    std::cout << *spectrum << '\n';

    return 0;
}

// Bakes one steady incoming mode before integrating any wave response with rendering. Returns the
// exit code, 0.
int coastal_wave(int argc, char** argv) {
    // The wave bake takes four arguments.
    if (argc != 6) {
        throw std::runtime_error("--bake-coastal-wave requires PATCH PERIOD HEADING DEPTH");
    }

    const auto wave = water::coastal_wave(argv[2], real(argv[3]), real(argv[4]), real(argv[5]));

    // A failed wave bake is an error.
    if (!wave) {
        throw std::runtime_error(wave.error().message);
    }

    std::cout << *wave << '\n';

    return 0;
}

// Audits a bake's GI at the given receivers. Returns the exit code, 0.
int audit_gi(int argc, char** argv) {
    // The audit takes a bake and a receivers file.
    if (argc != 5 || std::string_view(argv[3]) != "--receivers") {
        throw std::runtime_error("--audit-gi requires BAKE_DIR --receivers RECEIVERS.json");
    }

    std::cout << audit_gi_support(argv[2], argv[4]);

    return 0;
}

int bake_bricks(int argc, char** argv) {
    if (argc < 4 || argc > 5) {
        throw std::runtime_error("--bake-bricks requires BAKE_DIR OUTPUT.orpb [RADIUS_MULTIPLIER]");
    }

    std::cout << bake_probe_brick_sidecar(argv[2], argv[3], argc == 5 ? real(argv[4]) : 1.25f);

    return 0;
}

int hash_bricks(int argc, char** argv) {
    if (argc != 4) {
        throw std::runtime_error("--hash-bricks requires INPUT.orpb OUTPUT.orpb");
    }

    std::cout << hash_probe_brick_sidecar(argv[2], argv[3]);

    return 0;
}

int bake_free_bricks(int argc, char** argv) {
    if (argc < 5 || argc > 6) {
        throw std::runtime_error(
            "--bake-free-bricks requires BAKE_DIR LEVEL_DIR OUTPUT.orpb [RADIUS_MULTIPLIER]"
        );
    }

    std::cout
        << bake_probe_brick_sidecar(argv[2], argv[4], argc == 6 ? real(argv[5]) : 1.6f, argv[3]);

    return 0;
}

// Builds a standalone gameplay cache from a complete authoring bake.
int pack_runtime(int argc, char** argv) {
    if (argc < 4 || argc > 5 || (argc == 5 && std::string_view(argv[4]) != "--with-diagnostics")) {
        throw std::runtime_error(
            "--pack-runtime-bake requires BAKE_ROOT OUTPUT [--with-diagnostics]"
        );
    }

    pack_runtime_bake(argv[2], argv[3], argc == 5);
    std::cout << "Runtime bake: " << argv[3] << '\n';

    return 0;
}

// Refreshes a bake's reflection coverage report. Returns the exit code, 0.
int refresh_reflection_coverage(int argc, char** argv) {
    // The refresh takes a bake and a level.
    if (argc != 5 || std::string_view(argv[3]) != "--level-dir") {
        throw std::runtime_error(
            "--refresh-reflection-coverage requires BAKE_DIR --level-dir LEVEL_DIR"
        );
    }

    refresh_level_environment_coverage(argv[4], argv[2]);
    std::cout << "Refreshed read-only reflection coverage audit\n";

    return 0;
}

// Prints the size of a probe asset's header. Returns the exit code, 0.
int print_header_bytes(int, char** argv) {
    std::cout << probe_header_bytes(argv[2]) << '\n';
    return 0;
}

// Previews a level's structure hints. Returns the exit code, 0.
int structure_preview(int argc, char** argv) {
    // The preview takes an output folder and a level.
    if (argc != 5 || std::string_view(argv[3]) != "--level-dir") {
        throw std::runtime_error("--structure-preview requires OUTPUT_DIR --level-dir LEVEL_DIR");
    }

    fs::create_directories(argv[2]);
    const auto report = preview_structure_hints(argv[4], argv[2], std::cout);

    std::cout << "Structure placement: " << report.string() << '\n';

    return 0;
}

// Writes a debug preview from a finished bake. Returns the exit code, 0.
int debug_preview_from(int argc, char** argv) {
    const auto usage = [] {
        throw std::runtime_error(
            "--debug-preview-from requires BAKE_DIR --level-dir LEVEL_DIR "
            "[--no-prototypes] [--render-geometry]"
        );
    };

    if (argc < 5 || std::string_view(argv[3]) != "--level-dir") {
        usage();
    }

    bool prototypes = true, render_geometry = false;

    for (int i = 5; i < argc; ++i) {
        const std::string_view flag = argv[i];

        if (flag == "--no-prototypes" && prototypes) {
            prototypes = false;
        } else if (flag == "--render-geometry" && !render_geometry) {
            render_geometry = true;
        } else {
            usage();
        }
    }

    std::cout << "Bake preview: "
              << write_debug_preview(argv[4], argv[2], prototypes, render_geometry).string()
              << '\n';

    return 0;
}

// Interior cache identity stays independent of unrelated GI and reflection changes. Returns the
// exit code, 0.
int print_interior_profile(int, char**) {
    std::cout << interior_stage_profile() << '\n';
    return 0;
}

// One standalone command: the option that names it, the argument count it needs and what runs it.
struct Command {
    std::string_view option;            // The first argument, which names the command.
    int argc = 0;                       // The argument count it needs; 0 takes any past the option.
    int (*run)(int, char**) = nullptr;  // Runs it with main's arguments; returns the exit code.
};

// Commands that run before the bake thread is named.
constexpr Command kUnnamedCommands[] = {
    {"--print-emission-fingerprint", 4, print_emission_fingerprint},
    {"--print-mod-key", 3, print_mod_key},
    {"--print-modded-source", 4, print_modded_source},
};

int bake_original_texture_command(int, char** argv) {
    BakeThreadPool workers;

    std::cout << bake_original_textures(argv[2], argv[3], workers) << '\n';
    return 0;
}

// Commands checked before the level bakes, in the order they are matched.
constexpr Command kCommands[] = {
    {"--calculate-mesh-emission", 3, print_mesh_emission},
    {"--migrate-mesh-emission", 4, migrate_emission},
    {"--inspect-emissive-task", 0, inspect_task},
    {"--coordinate-levels", 2, coordinate},
    {"--print-water-profile", 2, print_water_profile},
    {"--decode-water", 3, decode_water},
    {"--bake-pokitaru-coast", 0, pokitaru_coast},
    {"--bake-ocean-spectrum", 0, ocean_spectrum},
    {"--bake-coastal-wave", 0, coastal_wave},
    // Version-specific decoding supplies bounded generic inputs to the numerical water pipeline.
    {"--bake-water", 0, water_command},
    {"--audit-gi", 0, audit_gi},
    {"--bake-bricks", 0, bake_bricks},
    {"--hash-bricks", 0, hash_bricks},
    {"--bake-free-bricks", 0, bake_free_bricks},
    {"--pack-runtime-bake", 0, pack_runtime},
    {"--bake-original-textures", 4, bake_original_texture_command},
    {"--refresh-reflection-coverage", 0, refresh_reflection_coverage},
    {"--probe-header-bytes", 3, print_header_bytes},
    {"--structure-preview", 0, structure_preview},
    {"--debug-preview-from", 0, debug_preview_from},
};

// Preparation commands, checked after the level bakes and batches.
constexpr Command kPreparationCommands[] = {
    {"--print-interior-profile", 2, print_interior_profile},
    // Interior preparation runs before transport loads the generated emission sources.
    {"--infer-interiors", 0, interior_command},
    // Stage-only preparation shares exactly the same implementation as persistent batches.
    {"--prepare-level-interiors", 0, prepare_interiors_command},
    // Automatic cache checks need refreshed emission before deciding whether transport is reusable.
    {"--prepare-level-emission", 0, prepare_emission_command},
};

// Runs the first of `commands` whose option is the first argument and whose count `argc` has.
// Returns its exit code; nothing when no command matches.
std::optional<int> dispatch(std::span<const Command> commands, int argc, char** argv) {
    // Find the command the first argument names.
    for (const auto& command : commands) {
        // The count must match, or any count past the option when the command takes any.
        if ((command.argc ? argc == command.argc : argc > 1)
            && std::string_view(argv[1]) == command.option) {
            return command.run(argc, argv);
        }
    }

    return std::nullopt;
}

// ---- Single-grid inspection, verification and baking ----

// The options of a single-grid inspection, verification or bake.
struct GridOptions {
    fs::path directory;                          // The level folder.
    fs::path overrides;                          // The level's override folder, if any.
    fs::path output;                             // Where the bake is written, if it bakes.
    fs::path verify;                             // The asset to verify, if it verifies.
    fs::path compare_coarse;                     // A coarse asset to compare the verified one with.
    bool inspect = false;                        // True to stop after describing the grid.
    bool game_rounding = false;                  // True to round like the game's FPU.
    bool print_profile = false;                  // True to print the resolved profile.
    LevelBakeProfile profile;                    // The level's bake profile.
    Float3 spacing{};                            // Probe spacing per axis.
    Float3 environment{};                        // Uniform fallback radiance.
    unsigned resolution = 0;                     // Probe map resolution.
    unsigned light_set = 0;                      // The level's light set.
    BakeSettings settings;                       // Solver settings.
    unsigned threads = 0;                        // Worker threads; 0 for all.
    std::optional<std::array<float, 6>> bounds;  // Optional local volume.
    bool lattice_bounds = false;  // Local coordinates name integer cells rather than world units.
    std::optional<float> max_distance;  // An explicit visibility range.
};

// Waits for a Tracy capture of `text` seconds, from 0 to 120.
void wait_for_tracy_option(const char* text) {
    const float seconds = real(text);

    // A Tracy wait is from 0 to 120 seconds.
    if (seconds < 0 || seconds > 120) {
        throw std::runtime_error("Tracy wait must be between 0 and 120 seconds");
    }

    wait_for_tracy(seconds);
}

// Resolves the level folder and its overrides first, so explicit CLI overrides win in any order,
// and waits for a Tracy capture when asked.
void read_level_paths(int argc, char** argv, GridOptions& options) {
    // Resolve the directory first: explicit CLI overrides win in any order.
    for (int i = 1; i + 1 < argc; ++i) {
        // Read the level folder and its overrides from the arguments.
        if (std::string_view(argv[i]) == "--level-dir") {
            options.directory = argv[++i];
        } else if (std::string_view(argv[i]) == "--level-overrides") {
            options.overrides = argv[++i];
        } else if (std::string_view(argv[i]) == "--tracy-wait") {
            wait_for_tracy_option(argv[++i]);
        }
    }
}

// Loads the level's profile into `options` as the defaults the arguments override.
void load_profile_defaults(GridOptions& options) {
    options.profile = options.directory.empty()
                          ? LevelBakeProfile{}
                          : load_level_bake_profile(options.directory, options.overrides);
    options.spacing = options.profile.sparse_spacing;
    options.environment = options.profile.activation.environment;
    options.resolution = options.profile.map_resolution;
    options.light_set = options.profile.activation.light_set;
    options.settings = options.profile.activation.bake;
    options.settings.texture_format = ProbeTextureFormat::Automatic;
}

// Reads `value` as one spacing for every axis or three comma-separated ones into `spacing`.
void read_spacing(const std::string& value, Float3& spacing) {
    // One number is used for every axis; otherwise three.
    if (value.find(',') == std::string::npos) {
        spacing.fill(real(value));
        return;
    }

    std::istringstream stream(value);
    std::string component;

    // Read the three coordinates.
    for (float& n : spacing) {
        // Fewer than three is an error.
        if (!std::getline(stream, component, ',')) {
            throw std::runtime_error("spacing needs X,Y,Z");
        }

        n = real(component);
    }

    // More than three is an error.
    if (std::getline(stream, component, ',') || value.back() == ',') {
        throw std::runtime_error("spacing needs exactly three coordinates");
    }
}

// Reads `value` as six comma-separated bounds.
std::array<float, 6> read_bounds(const std::string& value) {
    std::array<float, 6> parsed{};
    std::istringstream stream(value);
    std::string component;

    // Read the six coordinates.
    for (float& n : parsed) {
        // Fewer than six is an error.
        if (!std::getline(stream, component, ',')) {
            throw std::runtime_error("bounds needs six comma-separated coordinates");
        }

        n = real(component);
    }

    // More than six is an error.
    if (std::getline(stream, component, ',')) {
        throw std::runtime_error("bounds needs exactly six coordinates");
    }

    return parsed;
}

// Stores the sky options `argument` with `value` in `settings`; false when it is not one.
bool store_sky_option(std::string_view argument, const std::string& value, BakeSettings& settings) {
    // The sky is the level's or a uniform one.
    if (argument == "--sky") {
        // Only the two skies are known.
        if (value != "level" && value != "uniform") {
            throw std::runtime_error("sky must be level or uniform");
        }

        settings.use_level_sky = value == "level";
        return true;
    }

    // The sky's linear radiance multiplier.
    if (argument == "--sky-intensity") {
        settings.sky_intensity = real(value);

        // The sky intensity must not be negative.
        if (settings.sky_intensity < 0) {
            throw std::runtime_error("negative sky intensity");
        }

        return true;
    }

    return false;
}

// Stores the solver options `argument` with `value` in `options`; false when it is not one.
bool store_solver_option(
    std::string_view argument, const std::string& value, GridOptions& options
) {
    // Store the option by its name.
    if (argument == "--resolution") {
        options.resolution = integer(value);
    } else if (argument == "--light-set") {
        options.light_set = integer(value);
    } else if (argument == "--rays") {
        options.settings.rays_per_probe = integer(value);
        options.settings.adaptive_rays = false;
        options.profile.explicit_ray_policy = true;
    } else if (argument == "--bounces") {
        options.settings.bounces = integer(value);
    } else if (argument == "--threads") {
        options.threads = integer(value);
    } else if (argument == "--seed") {
        options.settings.seed = integer(value);
    } else {
        return store_sky_option(argument, value, options.settings);
    }

    return true;
}

// Stores the option `argument` with its `value` in `options`; throws for an unknown option.
void store_option(std::string_view argument, const std::string& value, GridOptions& options) {
    // Store the option by its name.
    if (argument == "--compression") {
        options.settings.texture_format = parse_probe_texture_format(value);
    } else if (argument == "--level-dir" || argument == "--level-overrides"
               || argument == "--tracy-wait") {
        // The first pass resolves level paths and waits before any asset loading.
    } else if (argument == "--output") {
        options.output = value;
    } else if (argument == "--verify") {
        options.verify = value;
    } else if (argument == "--compare-coarse") {
        options.compare_coarse = value;
    } else if (argument == "--max-distance") {
        options.max_distance = real(value);
    } else if (argument == "--spacing") {
        read_spacing(value, options.spacing);
    } else if (argument == "--bounds" || argument == "--lattice-bounds") {
        options.lattice_bounds = argument == "--lattice-bounds";
        options.bounds = read_bounds(value);
    } else if (argument == "--environment") {
        options.environment.fill(real(value));
    } else if (!store_solver_option(argument, value, options)) {
        throw std::runtime_error("unknown bake option");
    }
}

// Reads the options into `options`. True when `--help` asks for the usage instead.
bool read_options(int argc, char** argv, GridOptions& options) {
    // Read the options.
    for (int i = 1; i < argc; ++i) {
        const std::string_view argument = argv[i];

        // Print the usage.
        if (argument == "--help") {
            return true;
        }

        // Print the effective profile.
        if (argument == "--print-profile") {
            options.print_profile = true;
            continue;
        }

        // Inspect the level without baking.
        if (argument == "--inspect") {
            options.inspect = true;
            continue;
        }

        // Round like the game's FPU.
        if (argument == "--game-rounding") {
            options.game_rounding = true;
            continue;
        }

        // Every other option takes a value.
        if (i + 1 >= argc) {
            throw std::runtime_error("option needs a value");
        }

        const std::string value = argv[++i];

        store_option(argument, value, options);
    }

    return false;
}

// Prints the defaults the profile resolves to, for region planners.
void print_resolved_profile(const GridOptions& options) {
    // Machine-readable defaults for region planners: one C++ resolver
    // owns schema validation and default values for all consumers.
    auto resolved = options.profile;

    resolved.activation = {options.settings, options.light_set, options.environment};
    resolved.sparse_spacing = options.spacing;
    resolved.map_resolution = options.resolution;
    std::cout << describe_level_bake_profile(resolved);
}

// Checks the coarse comparison has an asset to verify and the bake writes over nothing.
void check_grid_outputs(const GridOptions& options) {
    // Comparing needs an asset to verify.
    if (!options.compare_coarse.empty() && options.verify.empty()) {
        throw std::runtime_error("--compare-coarse requires --verify LOCAL_FILE");
    }

    const auto& output = options.output;

    // A bake never writes over an earlier one.
    if (!output.empty()
        && (fs::exists(output) || fs::exists(output.string() + ".txt")
            || fs::exists(output.string() + ".tmp"))) {
        throw std::runtime_error("output exists; choose a new bake path");
    }
}

// A loaded level and the game and version its manifest names.
struct LoadedLevel {
    scene::LevelData level;  // The level.
    std::string game;        // The manifest's game.
    std::string version;     // The manifest's version.
};

// Loads the level of `options` after checking its manifest names an export the baker supports.
LoadedLevel load_grid_level(const GridOptions& options) {
    json::Value manifest;
    std::string error;

    // A manifest that does not parse is an error.
    if (!json::parse_file((options.directory / "manifest.json").string(), manifest, error)) {
        throw std::runtime_error(error);
    }

    LoadedLevel loaded{{}, manifest["game"].string(), manifest["version"].string()};

    // Only exports the baker supports are baked.
    if (!bake_identity_supported(loaded.game, loaded.version)) {
        throw std::runtime_error("expected a RAC1 PAL or NTSC, RAC2 or RAC3 PAL export");
    }

    // The --game-rounding option rounds toward zero.
    if (options.game_rounding) {
        std::fesetround(FE_TOWARDZERO);
    }

    std::cout << "Loading extracted level " << options.directory.string() << '\n' << std::flush;

    loaded.level = load_bake_scene_level(options.directory, options.overrides);

    // A level must know its number.
    if (loaded.level.level < 0) {
        throw std::runtime_error("level identity missing");
    }

    return loaded;
}

// Verifies the existing asset of `options` against `level` and reports its terrain coverage.
void verify_asset(const GridOptions& options, const scene::LevelData& level) {
    ProbeActivation expected;

    expected.bake = options.settings;
    expected.light_set = options.light_set;
    expected.environment = options.environment;
    ProbeAssetLoader loader(level, expected);
    const auto volume = loader.load_with_previous_defaults(options.verify, options.profile, true);

    std::cout << "Probe asset verified: " << volume.grid.game_version << " level "
              << volume.grid.level << ", " << volume.probes.size()
              << " probes; scene and settings match\n";

    // Report terrain coverage, against a coarse asset when given.
    if (options.compare_coarse.empty()) {
        report_terrain_coverage(level, volume, nullptr, std::cout);
    } else {
        const auto coarse = loader.load(options.compare_coarse, true);

        validate_probe_pair(coarse, volume);
        report_terrain_coverage(level, volume, &coarse, std::cout);
    }
}

// Applies the level's interior sources to `exported` and reports their emitters.
void add_interior_sources(
    const scene::LevelData& level,
    BakeSceneExport& exported,
    bake_detail::EmissionAverageCache& emission_cache
) {
    // The source sidecar is already part of the canonical scene fingerprint used at runtime.
    auto interior_report = apply_interior_sources(level, exported.scene, &emission_cache);

    // Interior sources must apply.
    if (!interior_report) {
        throw std::runtime_error(interior_report.error().message);
    }

    // Report the interior emitters when there are any.
    if (!interior_report->empty()) {
        std::cout << "interior_area_emitters " << exported.scene.area_emitters.size() << '\n';
    }
}

// Lays out the probe grid of `options` over `exported`, named for `loaded`'s level.
ProbeGrid probe_grid_for(
    const GridOptions& options, const BakeSceneExport& exported, const LoadedLevel& loaded
) {
    ProbeGrid grid;
    const auto& bounds = options.bounds;

    // Exact lattice endpoints retain the planner's narrow blend bands at fractional spacing.
    if (bounds && options.lattice_bounds) {
        grid = lattice_probe_grid(exported, *bounds, options.spacing, options.resolution);
    } else if (bounds) {
        grid = bounded_probe_grid(
            exported,
            {(*bounds)[0], (*bounds)[1], (*bounds)[2]},
            {(*bounds)[3], (*bounds)[4], (*bounds)[5]},
            options.spacing,
            options.resolution
        );
    } else {
        grid = sparse_probe_grid(exported, options.spacing, options.resolution);
    }

    // An explicit distance limit replaces the grid's.
    if (options.max_distance) {
        grid.max_distance = *options.max_distance;
        grid.validate();
    }

    grid.game_version = loaded.game + "-" + loaded.version;
    grid.level = static_cast<std::uint32_t>(loaded.level.level);
    grid.settings_hash = probe_bake_settings_hash(grid, options.settings);

    return grid;
}

// Bakes `grid` over `exported`, reporting progress from `start` at most every five seconds.
ProbeVolume bake_probes(
    const BakeSceneExport& exported,
    const GridOptions& options,
    bake_detail::EmissionAverageCache& emission_cache,
    const ProbeGrid& grid,
    std::chrono::steady_clock::time_point start
) {
    auto last = start;

    return ProbeBaker(exported.scene, options.settings, 0, nullptr, &emission_cache)
        .bake(
            grid,
            [&](std::size_t done, std::size_t total) {
                const auto now = std::chrono::steady_clock::now();

                // Report progress at the start, the end and every five seconds.
                if (done == 0 || done == total || now - last >= std::chrono::seconds(5)) {
                    std::cout << "Baked " << done << '/' << total << " probes\n" << std::flush;
                    last = now;
                }
            },
            options.threads
        );
}

// Encodes `volume`, checks the asset the renderer will use and writes it with `report`, finished
// with the counts and the time since `start`.
void publish_grid(
    const GridOptions& options,
    const ProbeGrid& grid,
    const ProbeVolume& volume,
    std::ostringstream& report,
    std::chrono::steady_clock::time_point start
) {
    const auto encoded =
        encode_baked_probes(volume, options.settings.texture_format, {options.threads});
    // Check the asset that will be used by the renderer before publishing.
    const auto decoded = decode_gpu_probes(encoded);

    // The written asset must decode to the same identity.
    if (!probe_identity_matches(
            decoded, grid.game_version, grid.level, grid.scene_hash, grid.settings_hash
        )) {
        throw std::runtime_error("probe asset round-trip identity mismatch");
    }

    const auto valid =
        std::count_if(volume.probes.begin(), volume.probes.end(), [](const Probe& p) {
            return p.valid;
        });
    const auto relocated =
        std::count_if(volume.probes.begin(), volume.probes.end(), [](const Probe& p) {
            return p.relocated;
        });
    const auto seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    report << "relocated_probes " << relocated << "\nvalid_probes " << valid << "\ninvalid_probes "
           << volume.probes.size() - static_cast<std::size_t>(valid) << "\nbake_seconds " << seconds
           << "\nasset_bytes " << encoded.size() << '\n';
    write_bake_file(options.output, encoded);
    const auto text = report.str();

    write_bake_file(
        options.output.string() + ".txt",
        std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size())
    );
    std::cout << "Saved " << options.output.string() << " (" << valid << '/' << volume.probes.size()
              << " valid probes, " << seconds << " s)\n";
}

// Describes the grid of `options` over `loaded`, and unless it only inspects, bakes, checks and
// writes it. Frees the loaded level before the bake. Returns the exit code, 0.
int bake_grid(const GridOptions& options, LoadedLevel& loaded) {
    const auto start = std::chrono::steady_clock::now();
    auto exported = export_probe_scene(loaded.level, options.light_set, options.environment);
    bake_detail::EmissionAverageCache emission_cache(exported.scene);

    add_interior_sources(loaded.level, exported, emission_cache);
    const auto grid = probe_grid_for(options, exported, loaded);
    std::ostringstream report;

    report
        << describe_probe_bake(loaded.level, exported, grid, options.settings, options.light_set);
    std::cout << report.str() << std::flush;

    // Inspecting stops before the bake.
    if (options.inspect) {
        return 0;
    }

    // Free the loader's copies of meshes/textures before building the BVH.
    loaded.level = scene::LevelData{};
    const auto volume = bake_probes(exported, options, emission_cache, grid, start);

    publish_grid(options, grid, volume, report, start);

    return 0;
}

// Inspects, verifies or bakes one probe grid of a level, as the arguments ask. Returns the exit
// code.
int single_grid_command(int argc, char** argv) {
    GridOptions options;

    read_level_paths(argc, argv, options);
    const profiling::Zone trace("Probe baker");

    load_profile_defaults(options);

    // Print the usage when asked.
    if (read_options(argc, argv, options)) {
        usage();
        return 0;
    }

    // A level and something to do are needed.
    if (options.directory.empty()
        || (!options.inspect && !options.print_profile && options.output.empty()
            && options.verify.empty())) {
        usage();
        return 1;
    }

    // Pick the compression the GPU supports when none is given.
    if (options.settings.texture_format == ProbeTextureFormat::Automatic) {
        options.settings.texture_format = detect_probe_texture_format();
    }

    // Print the defaults the profile resolves to, for region planners.
    if (options.print_profile) {
        print_resolved_profile(options);
        return 0;
    }

    check_grid_outputs(options);
    auto loaded = load_grid_level(options);

    // Verify an existing asset instead of baking.
    if (!options.verify.empty()) {
        verify_asset(options, loaded.level);
        return 0;
    }

    return bake_grid(options, loaded);
}

// Runs the command the arguments name. Returns the exit code.
int run(int argc, char** argv) {
    // Commands that need no named bake thread.
    if (const auto status = dispatch(kUnnamedCommands, argc, argv)) {
        return *status;
    }

    profiling::thread_name("Enhanced bake");

    // Standalone commands.
    if (const auto status = dispatch(kCommands, argc, argv)) {
        return *status;
    }

    const std::vector<std::string> arguments(argv + 1, argv + argc);

    // Launcher bakes own scheduling and publication directly, without a Python coordinator.
    if (std::find(arguments.begin(), arguments.end(), "--bake-all") != arguments.end()) {
        return run_bake_pipeline(arguments, std::cout);
    }

    // Standalone and coordinated batches share exactly the same level preparation code.
    if (std::find(arguments.begin(), arguments.end(), "--batch-output") != arguments.end()) {
        return run_batch_command(arguments, std::cin, std::cout);
    }

    // Preparation commands.
    if (const auto status = dispatch(kPreparationCommands, argc, argv)) {
        return *status;
    }

    return single_grid_command(argc, argv);
}
}  // namespace

// ---- Entry point ----

// Dispatches native enhanced-baker stages and reports failures at the command-line boundary.
int main(int argc, char** argv) {
    install_crash_report();

    // A thrown error is printed and the bake fails with exit code 1.
    try {
        return run(argc, argv);
    } catch (const NothingToBake& nothing) {
        std::cerr << "probe bake: " << nothing.what() << '\n';
        return kNothingToBake;
    } catch (const std::bad_alloc&) {
        std::cerr << "probe bake: out of memory; close other large apps and retry; use --jobs 1 "
                     "for command-line baking\n";
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "probe bake: " << error.what() << '\n';
        return 1;
    }
}
