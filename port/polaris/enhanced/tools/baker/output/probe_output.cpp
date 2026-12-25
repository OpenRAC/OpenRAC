// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Probe output writes and readback checks, with diagnostics buffered until ordered retirement.

#include "polaris/enhanced/tools/baker/output/probe_output.h"

#include <algorithm>
#include <format>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "common/profiler.h"
#include "polaris/enhanced/tools/baker/output/report.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/probe_rounding.h"
#include "polaris/enhanced/tools/baker/sources/probe_fingerprint.h"

namespace openrac::lighting {
namespace {
namespace fs = std::filesystem;

// Reject aliases and paths outside the selected bake before decoding owned asset bytes.
fs::path checked_probe_path(const fs::path& root, const std::string& name) {
    const fs::path relative(name);

    // A plain .orpg file name only.
    if (name.empty() || name.find_first_of("/\\:") != std::string::npos
        || relative.extension() != ".orpg" || relative != relative.filename()) {
        throw std::runtime_error("invalid registered GI asset name");
    }

    const auto path = fs::canonical(root / relative);

    // The file must stay inside the bake folder.
    if (path.parent_path() != root) {
        throw std::runtime_error("registered GI asset escapes bake directory");
    }

    return path;
}

// Retains runtime arithmetic and geometric diagnostics before any output is reported as verified.
void verify_output(
    const ProbeFileOutput& file, const ProbeOutputContext& context, std::ostream& diagnostics
) {
    const RuntimeProbeRounding rounding;
    auto checked = verify_probe_file(file.path, file.grid, file.bytes);

    // Invalid readback cannot participate in coverage or publication.
    if (!checked) {
        throw std::runtime_error(checked.error().message);
    }

    // Runtime rounding must preserve the settings identity used during baking.
    if (checked->grid.settings_hash != probe_bake_settings_hash(checked->grid, context.settings)) {
        throw std::runtime_error("probe batch settings differ under runtime rounding");
    }

    report_terrain_coverage(context.level, *checked, nullptr, diagnostics);
}

// Writes the original metadata after verification, using completion time rather than submission time.
void write_report(const ProbeFileOutput& file) {
    std::string report = file.report;

    report += std::format(
        "relocated_probes {}\nvalid_probes {}\ninvalid_probes {}\n"
        "bake_seconds {}\nasset_bytes {}\nverified_runtime_rounding 1\n",
        file.counts.relocated,
        file.counts.valid,
        file.counts.total - file.counts.valid,
        std::chrono::duration<double>(std::chrono::steady_clock::now() - file.started).count(),
        file.bytes.size()
    );
    write_bake_file(
        file.path.string() + ".txt",
        std::span(reinterpret_cast<const std::uint8_t*>(report.data()), report.size())
    );
}

}  // namespace

Result<ProbeVolume> verify_probe_file(
    const std::filesystem::path& path, const ProbeGrid& grid, std::span<const std::uint8_t> encoded
) {
    // File and format errors return to the owning batch controller.
    try {
        const profiling::Zone timing("Verify written probe asset");
        const auto checksum = bake_json::verify_file_checksum(path, encoded);

        // Only an exact saved-file checksum can authorize the in-memory format checks.
        if (!checksum) {
            return unexpected(checksum.error());
        }

        auto volume = decode_probes(encoded);

        // The file must describe the grid that submitted this output.
        if (!probe_identity_matches(
                volume, grid.game_version, grid.level, grid.scene_hash, grid.settings_hash
            )) {
            return unexpected(Error{"probe batch identity mismatch"});
        }

        return volume;
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

Result<std::string> write_probe_output(
    const ProbeFileOutput& file, const ProbeOutputContext& context
) {
    // File and format errors return to the owning batch controller.
    try {
        const profiling::Zone timing("Write and verify probe output");

        write_bake_file(file.path, file.bytes);
        std::ostringstream diagnostics;

        verify_output(file, context, diagnostics);
        write_report(file);
        diagnostics << "Verified " << file.path.filename().string() << '\n';
        return diagnostics.str();
    } catch (const std::exception& error) {
        return unexpected(Error{error.what()});
    }
}

json::Value verify_probe_registry(const fs::path& root, const json::Value& result) {
    const auto registry = bake_json::document(root / "sparse.orpg.regions.json");
    const auto& regions = result["regions"];

    if (result["version"].number() != 1 || !result["verified"].boolean()
        || result["sparse"].string() != "sparse.orpg" || !regions.is_array()
        || regions.items().size() > 1024 || !bake_json::equivalent(regions, registry["regions"])) {
        throw std::runtime_error("invalid or unverified probe registration: " + root.string());
    }

    return registry;
}

std::vector<fs::path> registered_probe_files(const fs::path& root, const json::Value& result) {
    std::vector<fs::path> files;
    std::set<fs::path> checked;

    const auto add = [&](const std::string& name) {
        const auto path = checked_probe_path(root, name);

        if (!checked.insert(path).second) {
            throw std::runtime_error("duplicate registered GI asset");
        }

        files.push_back(path);
    };

    add("sparse.orpg");

    for (const auto& name : result["regions"].items()) {
        if (!name.is_string() || !name.string().starts_with("region-")) {
            throw std::runtime_error("invalid dense GI registration");
        }

        add(name.string());
    }

    return files;
}

std::vector<ProbeVolume> load_registered_probes(
    std::span<const fs::path> files, const json::Value& result, bool gpu_only
) {
    std::vector<ProbeVolume> volumes;

    volumes.reserve(files.size());

    for (const auto& file : files) {
        auto bytes = bake_json::source_bytes(file);

        volumes.push_back(gpu_only ? decode_gpu_probes(std::move(bytes)) : decode_probes(bytes));
        const auto& grid = volumes.back().grid;

        if (grid.game_version != result["game_version"].string()
            || grid.level != result["level"].number(-1)
            || grid.scene_hash != volumes.front().grid.scene_hash
            || std::to_string(grid.scene_hash) != result["scene_hash"].string()) {
            throw std::runtime_error("registered GI grid identity disagrees with bake");
        }
    }

    return volumes;
}
}  // namespace openrac::lighting
