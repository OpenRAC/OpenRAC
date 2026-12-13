// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Characterisation tests for the probe and reflection library (enhanced/lighting/), written before
// the refactor that splits its long functions: the capture and GI hashes, the reflection asset's
// checks, encoding and every version it reads, the GGX filter, the probe file's versions and
// planes, the depth planes, the frame search, the region selector and the probe samplers. The
// expected values were copied from a run of the code as it is today (CODING_CONVENTIONS.md 20.4
// and 24.2): they say what the code does, not what it should do. A value marked "pinned as found"
// looks wrong and is kept so a refactor that changes it is noticed.
//
// Values that only copy bits or use exact arithmetic are pinned exactly, by hashes of their bytes.
// Values that pass through the C library's pow, sin, cos or atan2 are pinned to a tolerance, so
// they hold on every platform's library.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "enhanced/lighting/bake_lz4.h"
#include "enhanced/lighting/environment.h"
#include "enhanced/lighting/environment_filter.h"
#include "enhanced/lighting/probe_depth.h"
#include "enhanced/lighting/probe_fit.h"
#include "enhanced/lighting/probe_regions.h"
#include "enhanced/lighting/probes.h"
#include "tests/check.h"

using namespace openrac::lighting;

namespace {
constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ull;
constexpr std::uint64_t kFnvPrime = 0x100000001B3ull;

// Returns the FNV-1a hash of `bytes` as 16 hex digits.
std::string bytes_hash(std::span<const std::uint8_t> bytes) {
    std::uint64_t hash = kFnvOffset;

    // One byte at a time.
    for (const std::uint8_t byte : bytes) {
        hash = (hash ^ byte) * kFnvPrime;
    }

    return std::format("{:016x}", hash);
}

// Returns the hash of the bytes of `values`.
template <class T>
std::string values_hash(const std::vector<T>& values) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(values.data());

    return bytes_hash({bytes, values.size() * sizeof(T)});
}

// Checks `got` against the pinned text; on a mismatch prints what the code gave between markers,
// so it can be compared or pinned again.
void pin(const char* name, const std::string& got, std::string_view expected) {
    // A mismatch is a failure, with the text the code gave.
    if (got != expected) {
        std::fprintf(stderr, "pin %s differs\n", name);
        std::printf("@@PIN %s\n%s@@END\n", name, got.c_str());
        ++openrac::test::failures();
    }
}

// Checks `got` against the pinned numbers to `tolerance`, relative above 1; on a mismatch prints
// what the code gave between markers.
void pin_near(
    const char* name, const std::vector<double>& got, std::string_view expected, double tolerance
) {
    std::istringstream in{std::string(expected)};
    std::vector<double> want;
    double value = 0;

    // Read every pinned number.
    while (in >> value) {
        want.push_back(value);
    }

    bool same = want.size() == got.size();

    // Compare each number.
    for (std::size_t i = 0; same && i < got.size(); ++i) {
        same = std::abs(got[i] - want[i]) <= tolerance * std::max(1.0, std::abs(want[i]));
    }

    // A mismatch is a failure, with the numbers the code gave.
    if (!same) {
        std::string text;

        // Six numbers to a line.
        for (std::size_t i = 0; i < got.size(); ++i) {
            text += std::format("{:.6f}{}", got[i], i % 6 == 5 ? "\n" : " ");
        }

        std::fprintf(stderr, "pin %s differs\n", name);
        std::printf("@@PIN %s\n%s\n@@END\n", name, text.c_str());
        ++openrac::test::failures();
    }
}

// Returns "ok" when `operation` returns, or the message it throws.
std::string outcome(const std::function<void()>& operation) {
    // Run it and name its error.
    try {
        operation();
    } catch (const std::exception& error) {
        return error.what();
    }

    return "ok";
}

// Returns the float as text that reads back to the same bits.
std::string exact(float value) {
    return std::format("{}", value);
}

// Returns a vector as text.
std::string exact(const Float3& value) {
    return exact(value[0]) + "," + exact(value[1]) + "," + exact(value[2]);
}

// Returns a frame as text.
std::string exact(const ProbeFrame& frame) {
    return exact(frame.axis[0]) + "," + exact(frame.axis[1]) + "/" + exact(frame.pitch[0]) + ","
           + exact(frame.pitch[1]) + "/" + exact(frame.roll[0]) + "," + exact(frame.roll[1]);
}

// ---- Reflection captures ----

// A frame turned by a 3-4-5 triangle in yaw.
constexpr ProbeFrame kYawed{{0.6f, 0.8f}, {1, 0}, {1, 0}};
// A frame turned in yaw, pitch and roll.
constexpr ProbeFrame kRolled{{0.8f, 0.6f}, {0.6f, 0.8f}, {0.28f, 0.96f}};

// Returns two captures: one world-aligned, one turned with its own projection box.
std::vector<EnvironmentProbe> two_captures() {
    std::vector<EnvironmentProbe> probes{
        EnvironmentProbe({1, 2, 3}, {-4, -5, -6}, {7, 8, 9}),
        EnvironmentProbe({0.5f, 0, 1}, {-2, -2, -2}, {3, 3, 3})
    };

    probes[1].frame = kYawed;
    probes[1].projection_minimum = {-3, -3, -3};
    probes[1].projection_maximum = {3, 3, 4};

    return probes;
}

// Returns two influence regions: one using its capture's box, one with its own rolled proxy.
std::vector<EnvironmentInfluence> two_regions() {
    return {
        EnvironmentInfluence{1, kYawed, {-1, -1, -1}, {1, 1, 1}},
        EnvironmentInfluence{
            0,
            kRolled,
            {0, 0, 0},
            {2, 2, 2},
            EnvironmentProjection{kRolled, {-5, -5, -5}, {5, 5, 6}}
        }
    };
}

// The capture hash, with each kind of frame, region and proxy.
void capture_hash() {
    auto probes = two_captures();
    auto regions = two_regions();
    std::string text;

    text += std::format("{:016x}\n", environment_capture_hash({}));
    text += std::format("{:016x}\n", environment_capture_hash({}, 0x1234567890ABCDEFull));
    text += std::format("{:016x}\n", environment_capture_hash(probes, 7));
    probes[0].frame.roll = {0.6f, 0.8f};
    text += std::format("{:016x}\n", environment_capture_hash(probes, 7));
    text += std::format("{:016x}\n", environment_capture_hash(probes, 7, regions));
    regions[0].frame.roll = {0, 1};
    text += std::format("{:016x}\n", environment_capture_hash(probes, 7, regions));
    regions.push_back(EnvironmentInfluence{2, {}, {0, 0, 0}, {1, 1, 1}});
    text += outcome([&] { (void)environment_capture_hash(probes, 7, regions); }) + "\n";
    pin("capture hash", text, R"(a8c7f832281a39c5
e1d8dc3e0d0463d2
fcdf0aee5a0588eb
7d214ce61575243a
f899f37cace89c9b
6be52678bfe7892e
invalid reflection influence capture
)");
}

// Returns a CPU reflection asset of two captures, resolution 8, with every texel set.
EnvironmentAsset cpu_asset() {
    EnvironmentAsset asset;

    asset.resolution = 8;
    asset.level = 3;
    asset.scene_hash = 0xA1B2C3D4E5F60718ull;
    asset.settings_hash = 0xB1C2D3E4F5061728ull;
    asset.gi_hash = 0xC0FFEE0011223344ull;
    asset.probes = two_captures();
    asset.pixels.resize(std::size_t(asset.width()) * asset.height());

    // A different finite colour per texel.
    for (std::size_t i = 0; i < asset.pixels.size(); ++i) {
        const float a = float(i % 13) * 0.25f;
        const float b = float(i % 7) * 0.5f;

        asset.pixels[i] = pack_environment_colour({a, b, a + b});
    }

    return asset;
}

// Returns the outcome of validating `asset` after `change`.
std::string validated(const std::function<void(EnvironmentAsset&)>& change) {
    auto asset = cpu_asset();

    change(asset);
    return outcome([&] { asset.validate(); });
}

// EnvironmentAsset::validate's layout checks.
void validate_layout() {
    std::string text;

    text += validated([](auto&) {}) + "\n";
    text += validated([](auto& a) { a.resolution = 2; }) + "\n";
    text += validated([](auto& a) { a.resolution = 512; }) + "\n";
    text += validated([](auto& a) { a.resolution = 12; }) + "\n";
    text += validated([](auto& a) { a.probes.clear(); }) + "\n";
    text += validated([](auto& a) { a.pixels.pop_back(); }) + "\n";
    text += validated([](auto& a) {
                a.gpu_bytes.resize(probe_texture_bytes(a.colour_format, a.width(), a.brdf_row()));
                a.brdf.resize(std::size_t{kEnvironmentBrdfSize} * kEnvironmentBrdfSize);
                a.pixels.clear();
            })
            + "\n";
    text += validated([](auto& a) {
                a.gpu_bytes.resize(probe_texture_bytes(a.colour_format, a.width(), a.brdf_row()));
                a.brdf.resize(3);
            })
            + "\n";
    text += validated([](auto& a) { a.gpu_bytes.resize(5); }) + "\n";
    pin("validate layout", text, R"(ok
invalid environment atlas layout
invalid environment atlas layout
invalid environment atlas layout
invalid environment atlas layout
invalid environment atlas layout
ok
invalid environment atlas layout
invalid environment atlas layout
)");
}

// EnvironmentAsset::validate's capture, region, proxy and texel checks. A box message names the
// capture's world position but an axis of its own turned frame: pinned as found.
void validate_boxes() {
    std::string text;

    text += validated([](auto& a) { a.probes[0].frame.axis = {1, 1}; }) + "\n";
    text += validated([](auto& a) { a.probes[0].minimum[1] = 8; }) + "\n";
    text += validated([](auto& a) { a.probes[1].maximum[2] = 0.5f; }) + "\n";
    text += validated([](auto& a) { a.probes[1].position[0] = NAN; }) + "\n";
    text += validated([](auto& a) { a.probes[1].projection_maximum[2] = 0.5f; }) + "\n";
    text += validated([](auto& a) {
                a.probes[1].maximum[2] = 0.5f;
                a.influences = two_regions();
            })
            + "\n";
    text += validated([](auto& a) {
                a.influences.assign(kEnvironmentProbeLimit + 1, two_regions()[0]);
            })
            + "\n";
    text += validated([](auto& a) {
                a.influences = two_regions();
                a.influences[0].capture = 2;
            })
            + "\n";
    text += validated([](auto& a) {
                a.influences = two_regions();
                a.influences[1].frame.pitch = {2, 0};
            })
            + "\n";
    text += validated([](auto& a) {
                a.influences = two_regions();
                a.influences[1].maximum[0] = 0;
            })
            + "\n";
    text += validated([](auto& a) {
                a.influences = two_regions();
                a.influences[1].projection->frame.roll = {0, 0};
            })
            + "\n";
    text += validated([](auto& a) {
                a.influences = two_regions();
                a.influences[1].projection->minimum[2] = INFINITY;
            })
            + "\n";
    text += validated([](auto& a) { a.pixels[5] = 31u << 6; }) + "\n";
    text += validated([](auto& a) { a.pixels[5] = 31u << 17; }) + "\n";
    text += validated([](auto& a) { a.pixels[5] = 31u << 27; }) + "\n";
    pin("validate boxes", text, R"(invalid environment orientation
invalid environment influence/projection box at 1.000000,2.000000,3.000000 axis 1
invalid environment influence/projection box at 0.500000,0.000000,1.000000 axis 2
invalid environment influence/projection box at nan,0.000000,1.000000 axis 0
invalid environment influence/projection box at 0.500000,0.000000,1.000000 axis 2
ok
too many reflection influence regions
invalid reflection influence reference/orientation
invalid reflection influence reference/orientation
invalid reflection influence bounds
invalid reflection proxy orientation
invalid reflection proxy bounds
nonfinite environment radiance
nonfinite environment radiance
nonfinite environment radiance
)");
}

// Writes `bytes` to `path`.
void write_file(const std::filesystem::path& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream file(path, std::ios::binary);

    file.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
}

// Returns `size` bytes of a pattern started from `seed`.
std::vector<std::uint8_t> pattern(std::size_t size, unsigned seed) {
    std::vector<std::uint8_t> bytes(size);

    // Each byte from its index.
    for (std::size_t i = 0; i < size; ++i) {
        bytes[i] = std::uint8_t((i * 37 + seed) % 251);
    }

    return bytes;
}

// The GI hash over the files a reflection bake reads, from disk, memory and LZ4 frames.
void gi_hash() {
    const auto root = std::filesystem::temp_directory_path() / "openrac_lighting_pin_gi";
    std::string text;

    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    text += outcome([&] { (void)environment_gi_hash(root); }) + "\n";
    write_file(root / "sparse.orpg", pattern(100, 1));
    write_file(root / "region-2.orpg", pattern(20'000, 2));
    write_file(root / "region-3.txt", pattern(10, 3));
    write_file(root / "other.orpg", pattern(10, 4));
    write_file(root / "region-0.orpg", {});
    text += std::format("{:016x}\n", environment_gi_hash(root));

    const auto memory = pattern(30, 5);
    const auto normal = std::filesystem::absolute(root).lexically_normal();
    const EnvironmentGiPayloads loaded{{normal / "sparse.orpg", memory}};

    text += std::format("{:016x}\n", environment_gi_hash(root, loaded));

    // A compressed file hashes as its payload.
    if (bake_lz4_available()) {
        const std::vector<std::uint8_t> zeros(5000, 7);

        std::string packed;

        write_file(root / "region-1.orpg", compress_bake_asset(zeros));
        packed += std::format("{:016x}\n", environment_gi_hash(root));
        write_file(root / "region-1.orpg", zeros);
        packed += std::format("{:016x}\n", environment_gi_hash(root));
        pin("gi hash lz4", packed, R"(eda0382b9677d9ae
eda0382b9677d9ae
)");
    }

    std::filesystem::remove_all(root);
    pin("gi hash", text, R"(reflection bake requires GI assets
972610845fcc9386
6b0adc2f3a6ac685
)");
}

// The reflection file encoder: CPU texels, GPU planes and the refusal of compressed CPU texels.
void encode() {
    auto asset = cpu_asset();
    std::string text;

    asset.influences = two_regions();
    auto bytes = encode_environment(asset);

    text += std::format("0x{:X} {}\n", bytes.size(), bytes_hash(bytes));

    asset.influences.clear();
    bytes = encode_environment(asset);
    text += std::format("0x{:X} {}\n", bytes.size(), bytes_hash(bytes));

    auto gpu = cpu_asset();

    gpu.influences = two_regions();
    gpu.gpu_bytes = pattern(probe_texture_bytes(gpu.colour_format, gpu.width(), gpu.brdf_row()), 9);
    gpu.brdf.resize(std::size_t{kEnvironmentBrdfSize} * kEnvironmentBrdfSize);

    // A BRDF texel per index.
    for (std::size_t i = 0; i < gpu.brdf.size(); ++i) {
        gpu.brdf[i] = std::uint32_t(i * 2654435761u) & 0x07BF7BFFu;
    }

    bytes = encode_environment(gpu);
    text += std::format("0x{:X} {}\n", bytes.size(), bytes_hash(bytes));

    auto compressed = cpu_asset();

    compressed.colour_format = ProbeTextureFormat::Bc6h;
    compressed.pixels.assign(std::size_t(compressed.width()) * compressed.height(), 0);
    text += outcome([&] { (void)encode_environment(compressed); }) + "\n";
    pin("encode", text, R"(0x5BA8 85c099cf51e6281f
0x5AE0 23c624cee83aecc8
0x5BA8 d149b33187fb7f90
compressed environment asset requires an encoded radiance plane
)");
}

// Appends a little-endian word.
void put(std::vector<std::uint8_t>& out, std::uint32_t value) {
    // Low byte first.
    for (unsigned i = 0; i < 4; ++i) {
        out.push_back(std::uint8_t(value >> (i * 8)));
    }
}

// Appends the bits of each float.
void put(std::vector<std::uint8_t>& out, std::span<const float> values) {
    // One word each.
    for (const float value : values) {
        put(out, std::bit_cast<std::uint32_t>(value));
    }
}

// Returns `asset` written as reflection file `version` (6 to 10), by hand.
std::vector<std::uint8_t> environment_file(const EnvironmentAsset& asset, unsigned version) {
    const auto magic = std::format("ORENV{:03}", version);
    std::vector<std::uint8_t> out(magic.begin(), magic.end());

    put(out, version);
    put(out, asset.resolution);
    put(out, unsigned(asset.probes.size()));
    put(out, asset.level);

    // Each hash, low half first.
    for (const auto hash : {asset.scene_hash, asset.settings_hash, asset.gi_hash}) {
        put(out, std::uint32_t(hash));
        put(out, std::uint32_t(hash >> 32));
    }

    put(out, std::uint32_t(asset.colour_format));

    // Version 8 counts the regions.
    if (version >= 8) {
        put(out, unsigned(asset.influences.size()));
    }

    // Each capture.
    for (const auto& probe : asset.probes) {
        put(out, probe.frame.axis);

        // Version 7 adds the pitch.
        if (version >= 7) {
            put(out, probe.frame.pitch);
        }

        // Version 10 adds the roll.
        if (version >= 10) {
            put(out, probe.frame.roll);
        }

        // The position and boxes.
        for (const auto& v :
             {probe.position,
              probe.minimum,
              probe.maximum,
              probe.projection_minimum,
              probe.projection_maximum}) {
            put(out, v);
        }
    }

    // Each region, from version 8.
    for (const auto& region :
         version >= 8 ? asset.influences : std::vector<EnvironmentInfluence>{}) {
        put(out, region.capture);
        put(out, region.frame.axis);
        put(out, region.frame.pitch);

        // Version 10 adds the roll.
        if (version >= 10) {
            put(out, region.frame.roll);
        }

        put(out, region.minimum);
        put(out, region.maximum);

        // Version 9 adds the proxy.
        if (version >= 9) {
            const auto proxy = region.projection.value_or(
                EnvironmentProjection{
                    asset.probes[region.capture].frame,
                    asset.probes[region.capture].projection_minimum,
                    asset.probes[region.capture].projection_maximum
                }
            );

            put(out, proxy.frame.axis);
            put(out, proxy.frame.pitch);

            // Version 10 adds the roll.
            if (version >= 10) {
                put(out, proxy.frame.roll);
            }

            put(out, proxy.minimum);
            put(out, proxy.maximum);
        }
    }

    // The radiance rows, then the BRDF table.
    for (std::size_t i = 0; i < std::size_t(asset.width()) * asset.brdf_row(); ++i) {
        put(out, asset.pixels[i]);
    }

    // Each BRDF texel.
    for (unsigned y = 0; y < kEnvironmentBrdfSize; ++y) {
        // Each column.
        for (unsigned x = 0; x < kEnvironmentBrdfSize; ++x) {
            put(out, asset.pixels[std::size_t(asset.brdf_row() + y) * asset.width() + x]);
        }
    }

    return out;
}

// Returns every field of a decoded reflection asset as text, the texels by hash.
std::string summary(const EnvironmentAsset& asset) {
    std::string text = std::format(
        "{} {} {:x} {:x} {:x} {} {} {}\n",
        asset.resolution,
        asset.level,
        asset.scene_hash,
        asset.settings_hash,
        asset.gi_hash,
        std::uint32_t(asset.colour_format),
        asset.probes.size(),
        asset.influences.size()
    );

    // Each capture.
    for (const auto& p : asset.probes) {
        text += exact(p.frame) + " " + exact(p.position) + " " + exact(p.minimum) + " "
                + exact(p.maximum) + " " + exact(p.projection_minimum) + " "
                + exact(p.projection_maximum) + "\n";
    }

    // Each region.
    for (const auto& r : asset.influences) {
        text += std::format("{} ", r.capture) + exact(r.frame) + " " + exact(r.minimum) + " "
                + exact(r.maximum);

        // Its proxy, when it has one.
        if (r.projection) {
            text += " proxy " + exact(r.projection->frame) + " " + exact(r.projection->minimum)
                    + " " + exact(r.projection->maximum);
        }

        text += "\n";
    }

    text += std::format(
        "{} {} {} {} {} {}\n",
        asset.pixels.size(),
        values_hash(asset.pixels),
        asset.gpu_bytes.size(),
        bytes_hash(asset.gpu_bytes),
        asset.brdf.size(),
        values_hash(asset.brdf)
    );

    return text;
}

// Reads every reflection file version, the CPU and GPU decoders, and the files they refuse.
void decode() {
    auto asset = cpu_asset();
    std::string text;

    asset.influences = two_regions();

    // Each version the reader takes.
    for (unsigned version = 6; version <= 10; ++version) {
        auto source = asset;

        // Older files have no regions, so their captures must hold their centres.
        if (version < 8) {
            source.influences.clear();
        }

        std::string read;

        const auto result =
            outcome([&] { read = summary(decode_environment(environment_file(source, version))); });

        text += std::format("v{}\n", version) + read + result + "\n";
    }

    const auto current = encode_environment(asset);

    text += "gpu\n" + summary(decode_gpu_environment(current));

    // A compressed file reads the same.
    if (bake_lz4_available()) {
        pin("decode lz4",
            summary(decode_environment(compress_bake_asset(current))),
            R"(8 3 a1b2c3d4e5f60718 b1c2d3e4f5061728 c0ffee0011223344 0 2 2
1,0/1,0/1,0 1,2,3 -4,-5,-6 7,8,9 -4,-5,-6 7,8,9
0.6,0.8/1,0/1,0 0.5,0,1 -2,-2,-2 3,3,3 -3,-3,-3 3,3,4
1 0.6,0.8/1,0/1,0 -1,-1,-1 1,1,1 proxy 0.6,0.8/1,0/1,0 -3,-3,-3 3,3,4
0 0.8,0.6/0.6,0.8/0.28,0.96 0,0,0 2,2,2 proxy 0.8,0.6/0.6,0.8/0.28,0.96 -5,-5,-5 5,5,6
5760 aef5330224d76af2 6656 f5728e8669532e5d 4096 05585c634587e82a
)");
    }

    auto bad = current;

    bad[3] = 'X';
    text += outcome([&] { (void)decode_environment(bad); }) + "\n";
    bad = current;
    bad[8] = 9;
    text += outcome([&] { (void)decode_environment(bad); }) + "\n";
    bad = current;
    bad.push_back(0);
    text += outcome([&] { (void)decode_environment(bad); }) + "\n";
    bad = current;
    bad[16] = 0;
    text += outcome([&] { (void)decode_environment(bad); }) + "\n";
    bad = current;
    bad[52] = 0x01;
    bad[53] = 0x02;
    text += outcome([&] { (void)decode_environment(bad); }) + "\n";
    bad = current;
    bad.resize(40);
    text += outcome([&] { (void)decode_environment(bad); }) + "\n";
    pin("decode", text, R"(v6
8 3 a1b2c3d4e5f60718 b1c2d3e4f5061728 c0ffee0011223344 0 2 0
1,0/1,0/1,0 1,2,3 -4,-5,-6 7,8,9 -4,-5,-6 7,8,9
0.6,0.8/1,0/1,0 0.5,0,1 -2,-2,-2 3,3,3 -3,-3,-3 3,3,4
5760 aef5330224d76af2 6656 f5728e8669532e5d 4096 05585c634587e82a
ok
v7
8 3 a1b2c3d4e5f60718 b1c2d3e4f5061728 c0ffee0011223344 0 2 0
1,0/1,0/1,0 1,2,3 -4,-5,-6 7,8,9 -4,-5,-6 7,8,9
0.6,0.8/1,0/1,0 0.5,0,1 -2,-2,-2 3,3,3 -3,-3,-3 3,3,4
5760 aef5330224d76af2 6656 f5728e8669532e5d 4096 05585c634587e82a
ok
v8
8 3 a1b2c3d4e5f60718 b1c2d3e4f5061728 c0ffee0011223344 0 2 2
1,0/1,0/1,0 1,2,3 -4,-5,-6 7,8,9 -4,-5,-6 7,8,9
0.6,0.8/1,0/1,0 0.5,0,1 -2,-2,-2 3,3,3 -3,-3,-3 3,3,4
1 0.6,0.8/1,0/1,0 -1,-1,-1 1,1,1
0 0.8,0.6/0.6,0.8/1,0 0,0,0 2,2,2
5760 aef5330224d76af2 6656 f5728e8669532e5d 4096 05585c634587e82a
ok
v9
8 3 a1b2c3d4e5f60718 b1c2d3e4f5061728 c0ffee0011223344 0 2 2
1,0/1,0/1,0 1,2,3 -4,-5,-6 7,8,9 -4,-5,-6 7,8,9
0.6,0.8/1,0/1,0 0.5,0,1 -2,-2,-2 3,3,3 -3,-3,-3 3,3,4
1 0.6,0.8/1,0/1,0 -1,-1,-1 1,1,1 proxy 0.6,0.8/1,0/1,0 -3,-3,-3 3,3,4
0 0.8,0.6/0.6,0.8/1,0 0,0,0 2,2,2 proxy 0.8,0.6/0.6,0.8/1,0 -5,-5,-5 5,5,6
5760 aef5330224d76af2 6656 f5728e8669532e5d 4096 05585c634587e82a
ok
v10
8 3 a1b2c3d4e5f60718 b1c2d3e4f5061728 c0ffee0011223344 0 2 2
1,0/1,0/1,0 1,2,3 -4,-5,-6 7,8,9 -4,-5,-6 7,8,9
0.6,0.8/1,0/1,0 0.5,0,1 -2,-2,-2 3,3,3 -3,-3,-3 3,3,4
1 0.6,0.8/1,0/1,0 -1,-1,-1 1,1,1 proxy 0.6,0.8/1,0/1,0 -3,-3,-3 3,3,4
0 0.8,0.6/0.6,0.8/0.28,0.96 0,0,0 2,2,2 proxy 0.8,0.6/0.6,0.8/0.28,0.96 -5,-5,-5 5,5,6
5760 aef5330224d76af2 6656 f5728e8669532e5d 4096 05585c634587e82a
ok
gpu
8 3 a1b2c3d4e5f60718 b1c2d3e4f5061728 c0ffee0011223344 0 2 2
1,0/1,0/1,0 1,2,3 -4,-5,-6 7,8,9 -4,-5,-6 7,8,9
0.6,0.8/1,0/1,0 0.5,0,1 -2,-2,-2 3,3,3 -3,-3,-3 3,3,4
1 0.6,0.8/1,0/1,0 -1,-1,-1 1,1,1 proxy 0.6,0.8/1,0/1,0 -3,-3,-3 3,3,4
0 0.8,0.6/0.6,0.8/0.28,0.96 0,0,0 2,2,2 proxy 0.8,0.6/0.6,0.8/0.28,0.96 -5,-5,-5 5,5,6
0 cbf29ce484222325 6656 f5728e8669532e5d 4096 05585c634587e82a
unsupported environment asset; rebake reflections
unsupported environment asset version
environment asset size mismatch
invalid environment asset bounds
invalid influence count
unsupported environment asset; rebake reflections
)");
}

// Returns a sum of the colours of `asset`'s texels, each weighted by its place.
double weighted_texels(const EnvironmentAsset& asset) {
    double sum = 0;

    // Each texel, with a weight from its index.
    for (std::size_t i = 0; i < asset.pixels.size(); ++i) {
        const auto colour = unpack_environment_colour(asset.pixels[i]);

        sum += double(colour[0] + 2 * colour[1] + 3 * colour[2]) * double(i % 11 + 1);
    }

    return sum;
}

// The GGX filter of one capture's faces into its mips.
void filter() {
    auto asset = cpu_asset();
    std::vector<Float3> faces(std::size_t(6) * asset.resolution * asset.resolution);

    asset.pixels.assign(asset.pixels.size(), 0);

    // A smooth colour per source texel.
    for (std::size_t i = 0; i < faces.size(); ++i) {
        faces[i] = {float(i % 17) * 0.1f, float(i % 5) * 0.2f, float(i / 64) * 0.3f};
    }

    filter_environment(asset, 1, faces, 8);
    const double one = weighted_texels(asset);

    filter_environment(asset, 0, faces, 3);
    const double both = weighted_texels(asset);

    const std::string errors =
        outcome([&] { filter_environment(asset, 0, faces, 0); }) + "\n"
        + outcome([&] { filter_environment(asset, 2, faces, 8); }) + "\n"
        + outcome([&] { filter_environment(asset, 0, std::span(faces).first(10), 8); }) + "\n";

    pin_near(
        "filter",
        {one, both},
        R"(8616.908203 17032.937012
)",
        1e-4
    );
    pin("filter errors", errors, R"(invalid environment filter input
invalid environment filter input
invalid environment filter input
)");
}

// ---- Probe grids ----

// Returns a 3x3x2 probe grid turned in yaw, with every map texel, moment and probe set.
ProbeVolume probe_volume(ProbeFrame frame = kYawed) {
    ProbeGrid grid;

    grid.origin = {1, 2, 3};
    grid.frame = frame;
    grid.spacing = {4, 5, 6};
    grid.dimensions = {3, 3, 2};
    grid.max_distance = 20;
    grid.level = 7;
    grid.scene_hash = 0xD1D2D3D4D5D6D7D8ull;
    grid.settings_hash = 0xE1E2E3E4E5E6E7E8ull;
    auto volume = ProbeVolume::allocate(grid);

    // Each probe's state and offset.
    for (std::size_t p = 0; p < volume.probes.size(); ++p) {
        volume.probes[p].valid = p % 5 != 3;
        volume.probes[p].relocated = p % 4 == 1;
        volume.probes[p].offset = grid.frame.to_world({float(p % 3) * 0.25f, -0.5f, 0.125f});
    }

    // Each texel's light and moments.
    for (std::size_t i = 0; i < volume.irradiance.size(); ++i) {
        const float mean = 1 + float(i % 19) * 0.75f;

        volume.irradiance[i] = {float(i % 7) * 0.3f, float(i % 11) * 0.2f, float(i % 3) * 0.5f};
        volume.distance_moments[i] = {mean, mean * mean + float(i % 4) * 0.5f};
    }

    return volume;
}

// Returns the volume's maps and probes as numbers.
std::vector<double> volume_numbers(const ProbeVolume& volume) {
    double light = 0;
    double moments = 0;
    std::vector<double> out;

    // Each texel, weighted by its index.
    for (std::size_t i = 0; i < volume.irradiance.size(); ++i) {
        const double weight = double(i % 13 + 1);
        const auto& e = volume.irradiance[i];
        const auto& m = volume.distance_moments[i];

        light += (e[0] + 2 * e[1] + 3 * e[2]) * weight;
        moments += (m[0] + 0.01 * m[1]) * weight;
    }

    out.push_back(light);
    out.push_back(moments);

    // Each probe.
    for (const auto& p : volume.probes) {
        out.push_back(p.offset[0] + 2 * p.offset[1] + 4 * p.offset[2]);
        out.push_back(double(p.valid) + 2 * double(p.relocated));
    }

    return out;
}

// The gutters copied around each probe's map.
void gutters() {
    auto volume = probe_volume();

    volume.encoded_irradiance.resize(3);
    update_probe_gutters(volume);
    pin("gutters",
        std::format(
            "{} {} {}\n",
            volume.encoded_irradiance.size(),
            values_hash(volume.irradiance),
            values_hash(volume.distance_moments)
        ),
        R"(0 c8563cfcc930a19a fde76531ca49b88d
)");
}

// Returns the grid fields of a decoded probe file.
std::string grid_summary(const ProbeGrid& grid) {
    return std::format(
               "{} {} {} {:x} {:x} ",
               grid.bake_version,
               grid.game_version,
               grid.level,
               grid.scene_hash,
               grid.settings_hash
           )
           + exact(grid.origin) + " " + exact(grid.frame) + " " + exact(grid.spacing)
           + std::format(
               " {} {} {} {} ",
               grid.dimensions[0],
               grid.dimensions[1],
               grid.dimensions[2],
               grid.map_resolution
           )
           + exact(grid.max_distance) + "\n";
}

// Returns `bytes` with `count` bytes at `at` removed.
std::vector<std::uint8_t> cut(std::vector<std::uint8_t> bytes, std::size_t at, std::size_t count) {
    bytes.erase(bytes.begin() + std::ptrdiff_t(at), bytes.begin() + std::ptrdiff_t(at + count));
    return bytes;
}

// The probe file's versions, its planes as read back, and the files it refuses.
void probe_files() {
    auto volume = probe_volume();

    update_probe_gutters(volume);
    const auto bytes = encode_probes(volume);
    const auto decoded = decode_probes(bytes);
    std::string text = std::format("0x{:X} {}\n", bytes.size(), bytes_hash(bytes));

    text += grid_summary(decoded.grid);
    pin_near(
        "probe planes",
        volume_numbers(decoded),
        R"(35455.929388 69372.510000 0.300000 1.000000 0.850000 3.000000
1.400000 1.000000 0.300000 0.000000 0.850000 1.000000
1.400000 3.000000 0.300000 1.000000 0.850000 1.000000
1.400000 0.000000 0.300000 3.000000 0.850000 1.000000
1.400000 1.000000 0.300000 1.000000 0.850000 2.000000
1.400000 1.000000 0.300000 1.000000 0.850000 1.000000
1.400000 3.000000
)",
        1e-4
    );

    const auto gpu = decode_gpu_probes(bytes);

    text += std::format(
        "gpu {} {} 0x{:X}\n", gpu.irradiance.size(), gpu.gpu_offset, gpu.gpu_bytes.size()
    );
    pin_near(
        "probe gpu planes",
        volume_numbers(gpu),
        R"(0.000000 0.000000 0.300000 1.000000 0.850000 3.000000
1.400000 1.000000 0.300000 0.000000 0.850000 1.000000
1.400000 3.000000 0.300000 1.000000 0.850000 1.000000
1.400000 0.000000 0.300000 3.000000 0.850000 1.000000
1.400000 1.000000 0.300000 1.000000 0.850000 2.000000
1.400000 1.000000 0.300000 1.000000 0.850000 1.000000
1.400000 3.000000
)",
        1e-4
    );

    // Older versions lack the roll, then the pitch, then the depth tag.
    auto upright = probe_volume(ProbeFrame{{0.6f, 0.8f}, {1, 0}, {1, 0}});

    update_probe_gutters(upright);
    const auto current = encode_probes(upright);
    const std::size_t pitch_at = 16 + upright.grid.game_version.size() + 4 + 16 + 12 + 8;
    const std::size_t depth_at = pitch_at + 16 + 12 + 12 + 8 + 8;

    // Each older version.
    for (const unsigned version : {9u, 8u, 7u, 6u}) {
        auto older = cut(current, pitch_at + 8, 8);

        // Version 8 and 7 lack the pitch.
        if (version <= 8) {
            older = cut(older, pitch_at, 8);
        }

        // Version 6 lacks the depth tag.
        if (version == 6) {
            older = cut(older, depth_at - 16, 4);
        }

        older[4] = std::uint8_t(version);
        std::string read;
        const auto result = outcome([&] { read = grid_summary(decode_probes(older).grid); });

        text += std::format("v{} ", version) + read + result + "\n";
    }

    auto bad = current;

    bad[4] = 5;
    text += outcome([&] { (void)decode_probes(bad); }) + "\n";
    bad = current;
    bad[0] = 0;
    text += outcome([&] { (void)decode_probes(bad); }) + "\n";
    bad = current;
    bad[12] = 0;
    text += outcome([&] { (void)decode_probes(bad); }) + "\n";
    bad = current;
    bad[8] = 4;
    text += outcome([&] { (void)decode_probes(bad); }) + "\n";
    bad = current;
    bad.push_back(0);
    text += outcome([&] { (void)decode_probes(bad); }) + "\n";

    const auto header = current.size() - upright.plane_sizes()[0] - upright.plane_sizes()[1]
                        - upright.plane_sizes()[2];

    bad = current;
    bad[header + upright.plane_sizes()[0] + 3] = 0x7F;
    text += outcome([&] { (void)decode_probes(bad); }) + "\n";
    bad = current;
    bad[header + upright.plane_sizes()[0] + upright.plane_sizes()[1] + 6] = 0x00;
    bad[header + upright.plane_sizes()[0] + upright.plane_sizes()[1] + 7] = 0x38;
    text += outcome([&] { (void)decode_probes(bad); }) + "\n";
    pin("probe files", text, R"(0xC280 14413b70eb65e2fa
5 rac1-pal 7 d1d2d3d4d5d6d7d8 e1e2e3e4e5e6e7e8 1,2,3 0.6,0.8/1,0/1,0 4,5,6 3 3 2 6 20
gpu 0 128 0xC280
v9 5 rac1-pal 7 d1d2d3d4d5d6d7d8 e1e2e3e4e5e6e7e8 1,2,3 0.6,0.8/1,0/1,0 4,5,6 3 3 2 6 20
ok
v8 5 rac1-pal 7 d1d2d3d4d5d6d7d8 e1e2e3e4e5e6e7e8 1,2,3 0.6,0.8/1,0/1,0 4,5,6 3 3 2 6 20
ok
v7 5 rac1-pal 7 d1d2d3d4d5d6d7d8 e1e2e3e4e5e6e7e8 1,2,3 0.6,0.8/1,0/1,0 4,5,6 3 3 2 6 20
ok
v6 5 rac1-pal 7 d1d2d3d4d5d6d7d8 e1e2e3e4e5e6e7e8 1,2,3 0.6,0.8/1,0/1,0 4,5,6 3 3 2 6 20
ok
unsupported probe file version; rebake with this version of the baker
unknown probe asset format
invalid probe identity
unsupported probe bake revision; rebake with this version of the baker
probe payload size mismatch
invalid packed probe moments
invalid packed probe validity
)");
}

// Returns a probe volume of `format` depth whose planes are a byte pattern.
ProbeVolume depth_volume(ProbeDepthFormat format) {
    ProbeVolume volume;

    volume.grid.dimensions = {3, 2, 2};
    volume.depth_format = format;
    volume.probes.resize(volume.grid.probe_count());
    std::size_t size = 0;

    // Room for every plane.
    for (const auto plane : volume.plane_sizes()) {
        size += plane;
    }

    volume.gpu_bytes = pattern(size, 11);
    return volume;
}

// The UNORM depth planes, decoded.
void depth() {
    std::string text;

    // Each UNORM layout.
    for (const auto format : {ProbeDepthFormat::Rg8, ProbeDepthFormat::Rg16}) {
        const auto values = decode_probe_depth(depth_volume(format));

        text += std::format("{} {}\n", values.size(), values_hash(values));
    }

    pin("depth", text, R"(4096 800c0c6b8f94456a
4096 ffc2ca193f7faaf9
)");
}

// The frame search and fit, on point sets with no symmetric ties.
void frame_search() {
    const std::vector<Float3> points{
        {0, 0, 0}, {10, 3, 1}, {12, 7, 2}, {4, 9, 0.5f}, {-2, 5, 3}, {6, 1, 4}, {9, 8, 1}, {3, 3, 6}
    };
    std::vector<double> numbers;
    unsigned calls = 0;

    // Scored by distance from a known yaw and pitch.
    const auto score = [&](ProbeFrame f) {
        ++calls;
        const double yaw = std::atan2(f.axis[1], f.axis[0]) * 180 / 3.14159265358979;
        const double pitch = std::atan2(f.pitch[1], f.pitch[0]) * 180 / 3.14159265358979;
        const double roll = std::atan2(f.roll[1], f.roll[0]) * 180 / 3.14159265358979;

        return (yaw - 23.7) * (yaw - 23.7) + (pitch - 11.2) * (pitch - 11.2)
               + 0.5 * (roll - 31.4) * (roll - 31.4);
    };
    const auto add = [&](const ProbeFrame& f) {
        numbers.insert(
            numbers.end(), {f.axis[0], f.axis[1], f.pitch[0], f.pitch[1], f.roll[0], f.roll[1]}
        );
        numbers.push_back(calls);
        calls = 0;
    };

    add(search_probe_frame(points, score));
    add(search_probe_frame(points, score, {}, false));
    add(search_probe_frame(points, score, {}, true, true));
    const std::vector<ProbeFrame> seeds{kYawed};

    add(search_probe_frame(std::span(points).first(1), score, seeds));
    add(fit_probe_frame(points));
    add(fit_probe_frame(std::span(points).first(5)));
    add(fit_probe_frame(std::span(points).first(2)));
    pin_near(
        "frame search",
        numbers,
        R"(0.915663 0.401948 0.980955 0.194234 1.000000 0.000000
305.000000 0.915663 0.401948 1.000000 0.000000 1.000000
0.000000 71.000000 0.915663 0.401948 0.980955 0.194234
0.853551 0.521010 948.000000 0.915663 0.401948 0.980955
0.194234 1.000000 0.000000 233.000000 0.379479 -0.925200
0.997314 -0.073238 1.000000 0.000000 0.000000 0.294064
-0.955786 0.997743 -0.067145 1.000000 0.000000 0.000000
1.000000 0.000000 1.000000 0.000000 1.000000 0.000000
0.000000
)",
        1e-4
    );
}

// Returns five grids laid out along X, 40 apart, one of them turned.
std::vector<ProbeGrid> region_grids() {
    std::vector<ProbeGrid> grids(5);

    // Each grid along X.
    for (std::size_t i = 0; i < grids.size(); ++i) {
        grids[i].origin = {float(i) * 40, 0, 0};
        grids[i].spacing = {4, 4, 4};
        grids[i].dimensions = {3, 3, 3};
    }

    grids[3].frame = kYawed;
    return grids;
}

// The region selector over a camera path, with and without a frustum.
void region_selector() {
    const auto grids = region_grids();
    ProbeRegionSelector selector;
    std::vector<double> numbers;
    // A column-major clip matrix whose w is world X, so grids behind X = 0 fall outside.
    const std::array<float, 16> clip{0, 0, 1, 1, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, -1, 0};
    const auto record = [&] {
        // Each slot.
        for (const auto& slot : selector.slots) {
            numbers.push_back(slot.region);
            numbers.push_back(slot.weight);
        }
    };

    // A walk along X and back.
    for (const float x : {0.f, 10.f, 50.f, 90.f, 130.f, 170.f, 60.f}) {
        selector.update(grids, {x, 4, 4}, 0.2f);
        record();
    }

    selector.update(grids, {100, 4, 4}, 0.1f, &clip);
    record();
    selector.update(grids, {-100, 4, 4}, 1.f, &clip);
    record();

    std::string errors;

    selector.fade_seconds = 0;
    errors += outcome([&] { selector.update(grids, {}, 0.1f); }) + "\n";
    selector.fade_seconds = 1;
    errors += outcome([&] { selector.update(grids, {}, NAN); }) + "\n";
    pin_near(
        "region selector",
        numbers,
        R"(0.000000 0.400000 1.000000 0.400000 2.000000 0.156250
0.000000 0.800000 1.000000 0.800000 2.000000 0.361023
0.000000 0.934387 1.000000 1.000000 2.000000 0.761023
0.000000 0.534387 1.000000 0.934387 2.000000 1.000000
0.000000 0.134387 1.000000 0.534387 2.000000 0.934387
4.000000 0.400000 1.000000 0.134387 2.000000 0.534387
0.000000 0.400000 1.000000 0.534387 2.000000 0.934387
0.000000 0.200000 1.000000 0.734387 2.000000 1.000000
-1.000000 0.000000 -1.000000 0.000000 -1.000000 0.000000
)",
        1e-5
    );
    pin("region selector errors", errors, R"(invalid probe region fade settings
invalid probe region fade settings
)");
}

// Appends a sample as numbers, a leading 0 when there is none.
void add_sample(std::vector<double>& out, const std::optional<ProbeSample>& sample) {
    out.push_back(sample ? 1 : 0);

    // Its fields.
    if (sample) {
        out.insert(
            out.end(),
            {sample->irradiance[0],
             sample->irradiance[1],
             sample->irradiance[2],
             sample->weight,
             sample->confidence,
             sample->coverage,
             sample->visibility}
        );
    }
}

// The points and normals the samplers are pinned at.
struct Receiver {
    Float3 position;  // Where.
    Float3 normal;    // Facing.
};

// Returns receivers across, at the edge of and outside the test grids.
std::vector<Receiver> receivers() {
    return {
        {{3, 6, 5}, {0, 0, 1}},
        {{2, 7, 6}, {1, 0, 0}},
        {{-1, 9, 4}, {0, 1, 0}},
        {{4, 4, 9}, {0.6f, 0, -0.8f}},
        {{0, 12, 7}, {-1, 1, 0}},
        {{1.5f, 2.5f, 3.5f}, {0, 0, -1}},
        {{100, 100, 100}, {0, 0, 1}},
        {{3, 6, 5}, {0, 0, 0}},
        {{3, NAN, 5}, {0, 0, 1}}
    };
}

// The grid samplers on expanded maps, encoded and linear, local and sparse.
void samplers() {
    auto linear = probe_volume();

    update_probe_gutters(linear);
    const auto decoded = decode_probes(encode_probes(linear));
    std::vector<double> numbers;

    // Each receiver.
    for (const auto& r : receivers()) {
        add_sample(numbers, sample_probes(linear, r.position, r.normal));
        add_sample(numbers, sample_local_probes(linear, r.position, r.normal, 0.3f, {0.1f, 0, 0}));
        add_sample(numbers, sample_probes(decoded, r.position, r.normal, 0.05f));
        add_sample(numbers, sample_local_probes(decoded, r.position, r.normal));
        numbers.push_back(probe_grid_support(linear, r.position, r.normal, 0.02f, {}));
    }

    const auto gpu = decode_gpu_probes(encode_probes(linear));
    const auto error = outcome([&] { (void)sample_probes(gpu, {3, 6, 5}, {0, 0, 1}); });

    pin_near(
        "samplers",
        numbers,
        R"(1.000000 0.881792 1.118168 0.154420 0.266273 0.831431
0.885090 1.000000 1.000000 0.884879 1.113731 0.154790
0.306724 0.864256 0.899287 1.000000 1.000000 0.872006
1.099326 0.156804 0.269988 0.833667 0.885002 1.000000
1.000000 0.872002 1.099220 0.156812 0.266273 0.831431
0.885090 1.000000 0.885090 1.000000 1.014231 1.231533
0.062250 0.314774 0.852354 0.972324 0.899238 1.000000
0.918686 1.227106 0.085965 0.315161 0.836861 0.983796
0.862954 1.000000 0.990609 1.228233 0.064945 0.314968
0.851285 0.973456 0.896057 1.000000 0.998250 1.227817
0.063446 0.314873 0.852621 0.972324 0.899520 0.972324
1.000000 0.410563 1.151850 0.342102 0.136714 0.684998
0.823693 0.999095 1.000000 0.313294 1.209923 0.248367
0.162767 0.746484 0.804397 0.999689 1.000000 0.402627
1.145721 0.338428 0.139944 0.694301 0.822412 0.998955
1.000000 0.409906 1.141026 0.345489 0.136775 0.685306
0.823693 0.999545 0.823693 0.000000 0.000000 0.000000
0.000000 1.000000 1.000000 0.788061 1.619248 0.915257
0.192271 0.673018 0.766202 1.000000 1.000000 0.808473
1.615474 0.931012 0.207342 0.688787 0.759097 1.000000
1.000000 0.780943 1.593428 0.918604 0.194606 0.675989
0.765545 1.000000 1.000000 0.779943 1.593714 0.917825
0.192271 0.673018 0.766202 1.000000 0.766202 0.000000
0.000000 0.000000 0.000000 1.000000 0.000000 0.000000
0.000000 0.000000 1.000000 0.000000 0.000000 0.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
0.000000
)",
        1e-4
    );
    pin("samplers error", error + "\n", R"(CPU probe sampling requires expanded offline maps
)");
}

// Returns a dense volume inside `probe_volume`'s grid, with its own light.
ProbeVolume dense_volume() {
    ProbeGrid grid;

    grid.origin = {1.5f, 3, 4};
    grid.frame = kYawed;
    grid.spacing = {2, 2, 2};
    grid.dimensions = {3, 3, 3};
    grid.max_distance = 20;
    auto volume = ProbeVolume::allocate(grid);

    // Each probe is valid but one.
    for (std::size_t p = 0; p < volume.probes.size(); ++p) {
        volume.probes[p].valid = p != 13;
    }

    // Each texel's light and moments.
    for (std::size_t i = 0; i < volume.irradiance.size(); ++i) {
        const float mean = 0.5f + float(i % 23) * 0.5f;

        volume.irradiance[i] = {float(i % 5) * 0.4f, 0.25f, float(i % 9) * 0.1f};
        volume.distance_moments[i] = {mean, mean * mean + 0.25f};
    }

    update_probe_gutters(volume);
    return volume;
}

// Sampling across a sparse volume and dense volumes and regions.
void volumes_and_regions() {
    auto coarse = probe_volume();

    update_probe_gutters(coarse);
    const auto dense = dense_volume();
    std::vector<double> numbers;
    const std::vector<WeightedProbeRegion> one{{&dense, 1}};
    const std::vector<WeightedProbeRegion> mixed{{&dense, 0.5f}, {nullptr, 1}, {&dense, 0}};
    const std::vector<WeightedProbeRegion> over{{&dense, 2}, {&dense, 0.75f}};

    // Each receiver.
    for (const auto& r : receivers()) {
        add_sample(numbers, sample_probe_volumes(coarse, nullptr, r.position, r.normal));
        add_sample(numbers, sample_probe_volumes(coarse, &dense, r.position, r.normal));
        add_sample(
            numbers, sample_probe_volumes(coarse, &dense, r.position, r.normal, 0.2f, {0, 0.1f, 0})
        );

        // Each set of regions, with its support.
        for (const auto* regions : {&one, &mixed, &over}) {
            ProbeRegionSupport support;

            add_sample(
                numbers, sample_probe_regions(coarse, *regions, r.position, r.normal, {}, &support)
            );
            numbers.push_back(support.dense);
            numbers.push_back(support.sparse);
        }
    }

    const std::vector<WeightedProbeRegion> four(4, {&dense, 1});
    const auto error =
        outcome([&] { (void)sample_probe_regions(coarse, four, {3, 6, 5}, {0, 0, 1}); });

    pin_near(
        "volumes and regions",
        numbers,
        R"(1.000000 0.881792 1.118168 0.154420 0.266273 0.831431
0.885090 1.000000 1.000000 0.755179 0.934071 0.159246
0.275128 0.839661 0.892444 1.000000 1.000000 0.758265
0.925624 0.163882 0.293209 0.844325 0.886751 1.000000
1.000000 0.755179 0.934071 0.159246 0.275128 0.839661
0.892444 1.000000 0.212052 0.787948 1.000000 0.818485
1.026119 0.156833 0.270701 0.835546 0.888767 1.000000
0.106026 0.893974 1.000000 0.660219 0.795998 0.162866
0.281769 0.845833 0.897961 1.000000 0.371092 0.628908
1.000000 1.014231 1.231533 0.062250 0.314774 0.852354
0.972324 0.899238 1.000000 0.987111 1.078338 0.168638
0.339081 0.872368 0.973626 0.899238 1.000000 0.917287
1.079497 0.181428 0.321245 0.856306 0.980197 0.867772
1.000000 0.987111 1.078338 0.168638 0.339081 0.872368
0.973626 0.899238 0.156077 0.843923 1.000000 1.000671
1.154936 0.115444 0.326927 0.862361 0.972975 0.899238
0.078038 0.921961 1.000000 0.966771 0.963442 0.248429
0.357310 0.887378 0.974602 0.899238 0.273135 0.726865
1.000000 0.410563 1.151850 0.342102 0.136714 0.684998
0.823693 0.999095 1.000000 0.410563 1.151850 0.342102
0.136714 0.684998 0.823693 0.999095 1.000000 0.359735
1.185109 0.289576 0.162776 0.739332 0.806565 0.997216
1.000000 0.410563 1.151850 0.342102 0.136714 0.684998
0.823693 0.999095 0.000000 1.000000 1.000000 0.410563
1.151850 0.342102 0.136714 0.684998 0.823693 0.999095
0.000000 1.000000 1.000000 0.410563 1.151850 0.342102
0.136714 0.684998 0.823693 0.999095 0.000000 1.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
1.000000 0.788061 1.619248 0.915257 0.192271 0.673018
0.766202 1.000000 1.000000 0.788061 1.619248 0.915257
0.192271 0.673018 0.766202 1.000000 1.000000 0.809824
1.615220 0.932059 0.210224 0.691802 0.758394 1.000000
1.000000 0.788061 1.619248 0.915257 0.192271 0.673018
0.766202 1.000000 0.000000 1.000000 1.000000 0.788061
1.619248 0.915257 0.192271 0.673018 0.766202 1.000000
0.000000 1.000000 1.000000 0.788061 1.619248 0.915257
0.192271 0.673018 0.766202 1.000000 0.000000 1.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
0.000000 0.000000 0.000000 0.000000 0.000000 0.000000
)",
        1e-4
    );
    pin("regions error", error + "\n", R"(too many active probe regions
)");
}
}  // namespace

int main() {
    capture_hash();
    validate_layout();
    validate_boxes();
    gi_hash();
    encode();
    decode();
    filter();
    gutters();
    probe_files();
    depth();
    frame_search();
    region_selector();
    samplers();
    volumes_and_regions();
    return openrac::test::result();
}
