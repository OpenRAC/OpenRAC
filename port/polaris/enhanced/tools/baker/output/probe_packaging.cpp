// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Builds and writes probe lookup assets and compact gameplay caches.

#include "polaris/enhanced/tools/baker/output/probe_packaging.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "polaris/assets/textures/original_texture_cache.h"
#include "polaris/enhanced/lighting/bake_lz4.h"
#include "polaris/enhanced/lighting/environment.h"
#include "polaris/enhanced/tools/baker/batch.h"
#include "polaris/enhanced/tools/baker/output/probe_output.h"
#include "polaris/enhanced/tools/baker/pipeline/bake_json.h"
#include "polaris/enhanced/tools/baker/pipeline/coordinator_protocol.h"
#include "polaris/enhanced/tools/baker/pipeline/pipeline_internal.h"
#include "polaris/enhanced/tools/baker/pipeline/stage_file.h"
#include "polaris/enhanced/tools/baker/planning/batch_grids.h"
#include "polaris/enhanced/tools/baker/planning/brick_placement.h"
#include "polaris/enhanced/tools/baker/planning/structure_hints.h"

namespace openrac::lighting {
namespace {
namespace fs = std::filesystem;

// A failed staged write or move must prevent publication of the package.
void require_written(Result<void> result) {
    if (!result) {
        throw std::runtime_error(result.error().message);
    }
}

// Publishes a complete brick lookup and its optional free-capture atlas atomically.
void publish_bricks(
    const fs::path& path,
    const ProbeBricks& lookup,
    std::span<const std::uint8_t> captures,
    bool compress = true
) {
    require_written(write_stage_stream(path, [&](std::ostream& stream) {
        write_probe_brick_asset(stream, lookup, captures, compress);
    }));
}

// The coordinator owns its staged directory. An explicit bake shares publication via CacheLock.
std::string bake_brick_lookup(
    const fs::path& directory,
    const fs::path& output,
    float radius_multiplier,
    const fs::path& free_level,
    std::optional<bool> staged_compression,
    BakeExecution execution = {},
    const fs::path& overrides = {},
    std::span<const BrickProbe> authored_positions = {},
    std::span<const PlayableSurfaceSample> authored_surfaces = {},
    const PreparedProbeBatch* batch = nullptr
) {
    const auto start = std::chrono::steady_clock::now();
    const auto root = fs::canonical(directory);

    if (output.extension() != ".orpb"
        || (!staged_compression && !free_level.empty()
            && fs::weakly_canonical(fs::absolute(output)).parent_path() == root)) {
        throw std::runtime_error(
            "use an .orpb output; free captures need a separate output directory"
        );
    }

    const auto floors =
        batch
            ? brick_floors(
                  batch->plan.spatial ? std::span<const EnvironmentFloorSample>(batch->plan.floors)
                                      : std::span<const EnvironmentFloorSample>{}
              )
            : brick_floors(root);
    std::vector<ProbeVolume> volumes;

    if (batch) {
        // The batch has already verified its sparse output against the transport settings.
        volumes.push_back(
            decode_gpu_probes(read_bake_asset(root / "sparse.orpg", kMaxProbeAssetBytes))
        );
    } else {
        const auto result = bake_json::document(root / "bake-result.json");

        verify_probe_registry(root, result);
        volumes = load_registered_probes(registered_probe_files(root, result), result, true);
    }

    FreeSurfaceReport surface_report;
    ProbeBricks bricks;
    ProbeBrickStats stats;
    std::size_t duplicates = 0, capacity = 0, atlas_bytes = 0;

    const auto probes =
        free_level.empty()
            ? import_brick_probes(
                  volumes.front(), std::span(volumes).subspan(1), radius_multiplier, duplicates
              )
            : bake_free_captures(
                  floors,
                  free_level,
                  root,
                  volumes,
                  radius_multiplier,
                  surface_report,
                  bricks,
                  stats,
                  staged_compression.has_value(),
                  execution,
                  overrides,
                  authored_positions,
                  authored_surfaces,
                  batch
              );

    if (staged_compression && probes.empty()) {
        return {};
    }

    for (const auto& volume : volumes) {
        capacity += volume.atlas_capacity();
        atlas_bytes += volume.gpu_bytes.size() - volume.gpu_offset;
    }

    const auto fingerprint =
        brick_source_fingerprint(volumes.front(), std::span(volumes).subspan(1));

    if (free_level.empty()) {
        bricks = build_probe_bricks(probes, fingerprint, stats);
    } else {
        bricks.rebind_source(fingerprint);
    }

    bricks.validate(fingerprint, capacity);

    if (std::endian::native != std::endian::little) {
        throw std::runtime_error("brick output requires a little-endian host");
    }

    const auto uncovered =
        audit_brick_floors(bricks, probes, floors, surface_report.gravity_centre);
    const auto stamp = root / "openrac-bake.json";

    const auto captures = free_level.empty()
                              ? std::span<const std::uint8_t>{}
                              : std::span<const std::uint8_t>(volumes.back().gpu_bytes);

    if (staged_compression) {
        publish_bricks(output, bricks, captures, *staged_compression);
    } else {
        const bool compress =
            !fs::exists(stamp) || bake_json::document(stamp)["asset_storage"].string() == "lz4-v1";
        const pipeline::CacheLock lock(fs::absolute(output).parent_path());

        publish_bricks(output, bricks, captures, compress);
    }

    const auto quantile = [&](std::size_t target) {
        std::size_t sum = 0;

        for (std::size_t i = 0; i < stats.candidate_histogram.size(); ++i) {
            sum += stats.candidate_histogram[i];

            if (sum >= target) {
                return i;
            }
        }

        return std::size_t(0);
    };
    const auto& w = bricks.words;
    std::ostringstream out;

    const auto write_coverage = [&](const char* name, const SurfaceCoverage& coverage) {
        out << ",\"" << name << "\":{\"samples\":" << coverage.samples
            << ",\"missing_before\":" << coverage.missing_before
            << ",\"missing_after\":" << coverage.missing_after << "}";
    };
    out << "{\"placement\":\"" << (free_level.empty() ? "imported" : "free") << "\""
        << ",\"probes\":" << probes.size() << ",\"duplicates\":" << duplicates
        << ",\"floor_queries\":" << floors.size() * 3
        << ",\"uncovered_floor_queries\":" << uncovered << ",\"lists\":" << w[17]
        << ",\"bricks_16\":" << stats.bricks_by_size[0]
        << ",\"bricks_8\":" << stats.bricks_by_size[1]
        << ",\"bricks_4\":" << stats.bricks_by_size[2]
        << ",\"bricks_2\":" << stats.bricks_by_size[3]
        << ",\"candidate_median\":" << quantile((stats.occupied_cells + 1) / 2)
        << ",\"candidate_p95\":" << quantile((stats.occupied_cells * 95 + 99) / 100)
        << ",\"candidate_max\":" << stats.candidate_histogram.size() - 1 << ",\"overflow_percent\":"
        << 100. * double(stats.overflow_cells) / double(stats.occupied_cells)
        << ",\"uncapped_candidate_max\":" << stats.uncapped_max << ",\"capped_percent\":"
        << 100. * double(stats.capped_cells) / double(stats.occupied_cells)
        << ",\"boundary_blend_percent\":"
        << 100. * double(stats.blend_cells) / double(stats.occupied_cells)
        << ",\"visibility_pruned_percent\":"
        << (stats.candidate_assignments ? 100. * double(stats.visibility_pruned_candidates)
                                              / double(stats.candidate_assignments)
                                        : 0.)
        << ",\"lighting_pruned_percent\":"
        << (stats.candidate_assignments ? 100. * double(stats.lighting_pruned_candidates)
                                              / double(stats.candidate_assignments)
                                        : 0.)
        << ",\"hash_bytes\":" << 4 * (w[12] - w[11]) << ",\"list_bytes\":" << 4 * (w[14] - w[13])
        << ",\"id_bytes\":" << 4 * (w[15] - w[14])
        << ",\"record_bytes\":" << 4 * (((5ull * w[16] + 3) & ~3ull))
        << ",\"coverage_bytes\":" << 4 * (w.size() - w[15] - ((5ull * w[16] + 3) & ~3ull))
        << ",\"lookup_bytes\":" << 4 * w.size() << ",\"atlas_payload_bytes\":" << atlas_bytes;

    if (!free_level.empty()) {
        out << ",\"surface_probes_added\":" << surface_report.added;
        write_coverage("surface_floors", surface_report.floors);
        write_coverage("surface_walls", surface_report.walls);
        write_coverage("surface_ceilings", surface_report.ceilings);
        write_coverage("surface_water", surface_report.water);
        write_coverage("distant_surfaces", surface_report.distant);
        write_coverage("cutscene_surfaces", surface_report.cutscene);
        write_coverage("authored_surfaces", surface_report.authored);
        out << ",\"distant_probes_added\":" << surface_report.distant_added
            << ",\"cutscene_views\":" << surface_report.cutscene_views
            << ",\"cutscene_probes_added\":" << surface_report.cutscene_added
            << ",\"farthest_surface_distance\":" << surface_report.farthest_surface;
    }

    out << ",\"seconds\":"
        << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << "}\n";

    return out.str();
}
}  // namespace

std::string bake_probe_brick_sidecar(
    const fs::path& directory,
    const fs::path& output,
    float radius_multiplier,
    const fs::path& free_level
) {
    return bake_brick_lookup(directory, output, radius_multiplier, free_level, std::nullopt);
}

std::string hash_probe_brick_sidecar(const fs::path& source, const fs::path& output) {
    if (source.extension() != ".orpb" || output.extension() != ".orpb") {
        throw std::runtime_error("perfect region hash requires two .orpb paths");
    }

    const pipeline::CacheLock lock(fs::absolute(output).parent_path());

    if (fs::exists(output)) {
        throw std::runtime_error("perfect region hash requires a new output path");
    }

    auto asset = read_probe_brick_asset(source);
    const auto before_bytes = asset.lookup.words.size() * sizeof(std::uint32_t);
    const auto& words = asset.lookup.words;

    if (words.size() < 24) {
        throw std::runtime_error("missing probe lookup");
    }

    asset.lookup.validate(std::uint64_t(words[2]) | (std::uint64_t(words[3]) << 32), 1u << 30);
    asset.lookup.upgrade();

    if (asset.lookup.free_placement() && asset.captures.empty()) {
        auto capture_path = source;

        capture_path.replace_extension(".orpg");
        asset.captures = read_bake_asset(capture_path, kMaxProbeAssetBytes);
    }

    publish_bricks(output, asset.lookup, asset.captures);
    std::ostringstream report;

    report << "{\"lookup_bytes_before\":" << before_bytes
           << ",\"lookup_bytes_after\":" << asset.lookup.words.size() * sizeof(std::uint32_t)
           << ",\"packed_bytes_before\":" << fs::file_size(source)
           << ",\"packed_bytes_after\":" << fs::file_size(output) << "}\n";

    return report.str();
}

std::string bake_automatic_bricks(
    const PreparedProbeBatch& batch,
    bool compress,
    BakeExecution execution,
    std::span<const BrickProbe> authored_positions,
    std::span<const PlayableSurfaceSample> authored_surfaces
) {
    return bake_brick_lookup(
        batch.options.output_directory,
        batch.options.output_directory / kStandaloneProbeBricks,
        1.6f,
        batch.options.level_directory,
        compress,
        execution,
        batch.options.level_overrides,
        authored_positions,
        authored_surfaces,
        &batch
    );
}

FreeProbeField read_free_probe_field(const fs::path& directory) {
    const auto sparse_bytes = read_bake_asset(directory / "sparse.orpg", kMaxProbeAssetBytes);
    auto asset = read_probe_brick_asset(directory / kStandaloneProbeBricks);
    const auto sparse_gpu = decode_gpu_probes(sparse_bytes);
    const auto capture_gpu = decode_gpu_probes(asset.captures);

    if (!asset.lookup.free_placement()
        || !prepare_probe_brick_lookup(asset.lookup, sparse_gpu, {}, &capture_gpu)) {
        throw std::runtime_error("expected a standalone free probe field");
    }

    return {decode_probes(sparse_bytes), decode_probes(asset.captures), std::move(asset.lookup)};
}

namespace {
// A cache path component can contain only the numeric identity written by the baker.
bool digits(std::string_view text) {
    return !text.empty() && text.find_first_not_of("0123456789") == std::string_view::npos;
}

// Matches the level discovery rules used by the bake pipeline.
bool numbered_level(std::string_view name) {
    return name.starts_with("level_") && digits(name.substr(6));
}

// A destination label carries a user-facing ID, independent of its cache key.
bool destination_id(std::string_view id) {
    return !id.empty()
           && id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-")
                  == std::string_view::npos;
}

// A published level, including a sky-only scene, has a verified result.
bool published_level(const fs::path& path) {
    if (!fs::is_directory(path)) {
        return false;
    }

    if (fs::canonical(path) != path) {
        throw std::runtime_error("registered level redirects outside its bake path");
    }

    const auto result = path / "bake-result.json";

    return fs::is_regular_file(result) && bake_json::document(result)["verified"].boolean();
}

// Legacy batch registries recorded only the destination label. Keep every published variant so
// the runtime can select the right one using its original key, even with such a registry.
std::set<fs::path> published_variants(const fs::path& root) {
    std::set<fs::path> levels;
    const auto variants = root / "variants";

    if (!fs::is_directory(variants)) {
        return levels;
    }

    if (fs::canonical(variants) != variants) {
        throw std::runtime_error("variant cache redirects outside its registered path");
    }

    for (const auto& variant : fs::directory_iterator(variants)) {
        const auto key = variant.path().filename().string();

        if (!digits(key) || !variant.is_directory()) {
            continue;
        }

        if (fs::canonical(variant.path()) != variant.path()) {
            throw std::runtime_error("variant cache redirects outside its registered path");
        }

        for (const auto& level : fs::directory_iterator(variant.path())) {
            const auto name = level.path().filename().string();

            if (numbered_level(name) && published_level(level.path())) {
                levels.emplace(fs::path("variants") / key / name);
            }
        }
    }

    return levels;
}

// Resolves the verified batch rows to base exports or their content-keyed mod variants.
std::set<fs::path> package_levels(const fs::path& root, const json::Value& report) {
    auto levels = published_variants(root);

    for (const auto& row : report["levels"].items()) {
        const std::string_view label = row["level"].string();
        const auto slash = label.find('/');
        const bool destination = slash != std::string_view::npos;
        const auto name = destination ? label.substr(slash + 1) : label;

        if (!row["verified"].boolean() || !numbered_level(name)
            || (destination && !destination_id(label.substr(0, slash)))) {
            throw std::runtime_error("runtime packaging needs verified level registrations");
        }

        const fs::path level(name);
        const bool base = published_level(root / level);

        if (base) {
            levels.insert(level);
        }

        // Current registries identify the exact variant. Older registries may omit the key
        // even when the campaign task was baked with a mod mounted.
        if (const auto& key = row["variant"]; !key.is_null()) {
            if (digits(key.string())
                && levels.contains(fs::path("variants") / key.string() / level)) {
                continue;
            }
        } else if ((!destination && base) || std::ranges::any_of(levels, [&](const auto& path) {
                       return path.has_parent_path() && path.filename() == level;
                   })) {
            continue;
        }

        throw std::runtime_error("missing verified bake for " + std::string(label));
    }

    return levels;
}

// Copies diagnostic files apart from the runtime assets and manifests written by the packager.
void copy_diagnostics(const fs::path& source, const fs::path& output) {
    for (const auto& entry : fs::directory_iterator(source)) {
        const auto name = entry.path().filename();
        const auto extension = name.extension();

        if (name == "bake-result.json" || name == "openrac-bake.json"
            || name == "sparse.orpg.regions.json" || extension == ".orpg" || extension == ".orpb"
            || extension == ".orpe" || extension == ".lock") {
            continue;
        }

        fs::copy(
            entry.path(),
            output / name,
            fs::copy_options::recursive | fs::copy_options::skip_symlinks
        );
    }
}

// Validates a lookup against the full bake before attempting to detach its free capture atlas.
bool detach_bricks(
    const fs::path& source,
    std::span<const fs::path> files,
    const json::Value& result,
    ProbeBrickAsset& bricks
) {
    const auto volumes = load_registered_probes(files, result, true);
    const auto& sparse = volumes.front();
    const auto regions = std::span(volumes).subspan(1);

    // Imported lookups still address the regional atlas.
    if (!bricks.lookup.free_placement()) {
        if (!bricks.captures.empty()) {
            throw std::runtime_error("imported probe lookup has an unexpected capture atlas");
        }

        return prepare_probe_brick_lookup(bricks.lookup, sparse, regions, nullptr);
    }

    // Older sidecars wrote the capture atlas beside the lookup.
    if (bricks.captures.empty()) {
        bricks.captures = read_bake_asset(source / "probe-bricks.orpg", kMaxProbeAssetBytes);
    }

    const auto captures = decode_gpu_probes(bricks.captures);

    if (!prepare_probe_brick_lookup(bricks.lookup, sparse, regions, &captures)) {
        return false;
    }

    const auto fingerprint = brick_source_fingerprint(sparse, {}, &captures);

    bricks.lookup.rebind_source(fingerprint);
    bricks.lookup.validate(fingerprint, sparse.atlas_capacity() + captures.atlas_capacity());

    return true;
}

// Rebinds verified reflection pixels to their new runtime GI manifest.
void copy_runtime_environment(const fs::path& source, const fs::path& output, bool standalone) {
    const auto file = source / "environment.orpe";

    if (!standalone) {
        fs::copy_file(file, output / file.filename());
        return;
    }

    auto asset = decode_gpu_environment(read_bake_asset(file, kMaxEnvironmentAssetBytes));

    if (asset.gi_hash != environment_gi_hash(source)) {
        throw std::runtime_error("reflections do not match their source GI: " + source.string());
    }

    asset.gi_hash = environment_gi_hash(output);
    auto bytes = encode_environment(asset);

    if (bake_lz4_available()) {
        auto compressed = compress_bake_asset(bytes);

        if (!compressed.empty()) {
            bytes = std::move(compressed);
        }
    }

    require_written(write_stage_file(
        output / file.filename(), {reinterpret_cast<const char*>(bytes.data()), bytes.size()}
    ));
}

// Copies one level's verified runtime assets and the manifests that describe them.
void pack_level(const fs::path& source, const fs::path& output, bool diagnostics) {
    auto result = bake_json::document(source / "bake-result.json");

    if (result["version"].number() != 1 || !result["verified"].boolean()
        || fs::exists(source / kRuntimeBakeMarker)) {
        throw std::runtime_error("packaging requires a full verified bake: " + source.string());
    }

    fs::create_directory(output);
    fs::copy_file(source / "openrac-bake.json", output / "openrac-bake.json");
    const auto textures = renderer::original_texture_cache::kDirectory;

    if (fs::is_directory(source / textures)) {
        fs::create_directory(output / textures);

        for (const auto& entry : fs::directory_iterator(source / textures)) {
            if (entry.is_regular_file() && !entry.is_symlink()
                && entry.path().extension() == ".bin") {
                fs::copy_file(entry.path(), output / textures / entry.path().filename());
            }
        }
    }

    if (diagnostics) {
        copy_diagnostics(source, output);
    }

    auto fields = result.members();

    if (!diagnostics) {
        fields.erase("structure_placement");
    }

    // Sky-only levels retain their completion record and have no probe assets.
    if (!result["empty"].boolean()) {
        const auto registry = verify_probe_registry(source, result);
        const auto files = registered_probe_files(source, result);

        fs::copy_file(files.front(), output / "sparse.orpg");
        const auto lookup =
            source
            / (result["brick_lookup"].string() == kStandaloneProbeBricks ? kStandaloneProbeBricks
                                                                         : kProbeBrickSidecar);

        if (!result["brick_lookup"].is_null() && !fs::is_regular_file(lookup)) {
            throw std::runtime_error("missing registered brick lookup: " + lookup.string());
        }

        bool standalone = false;

        if (fs::is_regular_file(lookup)) {
            auto bricks = read_probe_brick_asset(lookup);

            standalone = detach_bricks(source, files, result, bricks);
            const auto name = standalone ? kStandaloneProbeBricks : kProbeBrickSidecar;

            publish_bricks(output / name, bricks.lookup, bricks.captures);
            fields["brick_lookup"] = pipeline::parsed(coordinator_string(name));
        }

        // The sparse fallback survives on every level. Keep dense grids when they are still used.
        if (standalone) {
            fields["regions"] = pipeline::parsed("[]");
            fields.erase("structure_placement");
            auto retained = registry.members();

            retained["regions"] = fields["regions"];
            pipeline::save(output / "sparse.orpg.regions.json", bake_json::object_value(retained));
        } else {
            std::size_t index = 1;

            for (const auto& region : result["regions"].items()) {
                fs::copy_file(files[index++], output / region.string());
            }

            fs::copy_file(source / "sparse.orpg.regions.json", output / "sparse.orpg.regions.json");
        }

        if (!result["environment"].is_null()) {
            if (result["environment"].string() != "environment.orpe") {
                throw std::runtime_error("invalid reflection registration");
            }

            copy_runtime_environment(source, output, standalone);
        }
    }

    pipeline::save(output / "bake-result.json", bake_json::object_value(fields));
    pipeline::save(output / kRuntimeBakeMarker, pipeline::parsed("{\"version\":1}"));
}
}  // namespace

void pack_runtime_bake(const fs::path& source, const fs::path& output, bool diagnostics) {
    const auto root = fs::canonical(source);
    const auto destination = fs::canonical(fs::absolute(output).parent_path()) / output.filename();
    const auto stage = destination.parent_path() / (destination.filename().string() + ".partial");
    const pipeline::CacheLock source_lock(root);
    const auto report = bake_json::document(root / "bake-all-result.json");

    if (report["version"].number() != 1 || !report["levels"].is_array()
        || report["levels"].items().empty() || fs::exists(root / kRuntimeBakeMarker)
        || fs::exists(destination) || !fs::create_directory(stage)) {
        throw std::runtime_error("runtime packaging needs a complete bake and a new output path");
    }

    try {
        for (const auto& relative : package_levels(root, report)) {
            const auto level_source = root / relative;

            if (fs::canonical(level_source) != level_source) {
                throw std::runtime_error("registered level escapes the bake directory");
            }

            fs::create_directories((stage / relative).parent_path());
            pack_level(level_source, stage / relative, diagnostics);
        }

        fs::copy_file(root / "bake-all-result.json", stage / "bake-all-result.json");
        pipeline::save(stage / kRuntimeBakeMarker, pipeline::parsed("{\"version\":1}"));
        require_written(rename_stage_file(stage, destination));
    } catch (...) {
        pipeline::remove_cache_child(stage, destination.parent_path());
        throw;
    }
}
}  // namespace openrac::lighting
