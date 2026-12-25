// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Deterministic archive serialization with shared compressed SPIR-V/reflection blocks.
#include <algorithm>
#include <atomic>
#include <climits>
#include <format>
#include <future>
#include <map>
#include <memory>
#include <new>
#include <stdexcept>
#include <thread>
#include <zstd.h>

#include "polaris/backends/vulkan/pipelines/shader_package.h"
#include "polaris/backends/vulkan/pipelines/shader_package_internal.h"

namespace openrac::vk {
namespace {
using namespace package_detail;

// Reads a bounded stage word count from the compilation-result codec's little-endian bytes.
std::uint32_t program_word(std::span<const char> bytes) {
    std::uint32_t value = 0;

    // Callers check that the encoded word fits before taking this view.
    for (unsigned n = 0; n < sizeof(value); ++n) {
        value |= std::uint32_t(static_cast<unsigned char>(bytes[n])) << (n * CHAR_BIT);
    }

    return value;
}

// Keeps stage boundaries stable across vertex/fragment pairings without changing encoded bytes.
std::vector<std::span<const char>> program_sections(std::span<const char> value) {
    // SPIR-V headers start with this magic and contain five words before any instructions.
    constexpr std::uint32_t kSpirvMagic = 0x07230203;
    constexpr std::uint32_t kSpirvHeaderWords = 5;
    constexpr std::size_t kCodeWordBytes = sizeof(std::uint32_t);
    std::vector<std::span<const char>> sections;
    std::size_t at = 0;

    // Keeping each count with its stage preserves the compilation-result codec during lookup.
    for (std::size_t stage = 0; stage < kShaderStages; ++stage) {
        // Markers and truncated vector headers are opaque entries, with no inferred boundaries.
        if (value.size() - at < kCodeWordBytes) {
            return {value};
        }

        const auto words = program_word(value.subspan(at, kCodeWordBytes));

        // Reject impossible vectors before multiplying the untrusted word count.
        if (words > (value.size() - at - kCodeWordBytes) / kCodeWordBytes) {
            return {value};
        }

        const auto bytes = static_cast<std::size_t>(words) * kCodeWordBytes;

        // Only compilation-result vectors get stage boundaries; arbitrary blobs stay intact.
        if (words
            && (words < kSpirvHeaderWords
                || program_word(value.subspan(at + kCodeWordBytes, kCodeWordBytes))
                       != kSpirvMagic)) {
            return {value};
        }

        sections.push_back(value.subspan(at, kCodeWordBytes + bytes));
        at += kCodeWordBytes + bytes;
    }

    // Reflection is independent of stage lengths and can share its own final blocks.
    if (at < value.size()) {
        sections.push_back(value.subspan(at));
    }

    return sections;
}

// Zstandard's highest standard level. Packing runs once a build; reading is as fast at any level.
constexpr int kPackLevel = 19;

// Stops the build when Zstandard reports an error in `result`; returns `result`.
std::size_t checked(std::size_t result) {
    // The codec's own text names what went wrong.
    if (ZSTD_isError(result)) {
        throw std::runtime_error(std::format("shader package: {}", ZSTD_getErrorName(result)));
    }

    return result;
}

// Compresses blocks at one level against one dictionary, which must outlive it.
class Packer {
public:
    // Prepares `dictionary` for blocks at `level`.
    Packer(std::span<const char> dictionary, int level)
        : m_context(ZSTD_createCCtx(), ZSTD_freeCCtx) {
        // Without a context nothing can be compressed.
        if (!m_context) {
            throw std::bad_alloc();
        }

        checked(ZSTD_CCtx_setParameter(m_context.get(), ZSTD_c_compressionLevel, level));
        checked(ZSTD_CCtx_loadDictionary(m_context.get(), dictionary.data(), dictionary.size()));
    }

    // Returns `block` as one frame.
    std::vector<char> pack(std::span<const char> block) {
        std::vector<char> out(ZSTD_compressBound(block.size()));

        out.resize(checked(
            ZSTD_compress2(m_context.get(), out.data(), out.size(), block.data(), block.size())
        ));

        return out;
    }

private:
    std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> m_context;  // Holds the dictionary too.
};

// Joins blocks unlike each other into the dictionary. Each round looks at the next few blocks and
// takes the one the dictionary so far helps least.
std::vector<char> build_dictionary(std::span<const std::vector<char>> blocks) {
    // More candidates a round choose better and take longer; 48 looks at every shader once.
    constexpr std::size_t kCandidates = 48;
    // Picking needs only the order of the sizes, which a fast level gives.
    constexpr int kPickLevel = 3;
    // A step prime to any block count a build has spreads the candidates over the whole package.
    constexpr std::size_t kStep = 7919;
    std::vector<char> out;

    // Take one block a round until the dictionary is full or every block was a candidate.
    for (std::size_t at = 0; at < blocks.size() && out.size() < kDictionaryBytes;
         at += kCandidates) {
        Packer packer(out, kPickLevel);
        const std::vector<char>* best = nullptr;
        std::size_t best_size = 0;

        // The block that still compresses worst in bytes has the most that is new.
        for (std::size_t n = at; n < std::min(at + kCandidates, blocks.size()); ++n) {
            const auto& block = blocks[n * kStep % blocks.size()];
            const auto size = packer.pack(block).size();

            // Keep the largest seen in this round.
            if (size > best_size) {
                best = &block;
                best_size = size;
            }
        }

        const auto take = std::min(best->size(), kDictionaryBytes - out.size());

        out.insert(out.end(), best->begin(), best->begin() + static_cast<std::ptrdiff_t>(take));
    }

    return out;
}

// Compresses every block against `dictionary`, on the machine's threads; the result keeps the
// blocks' order, so it does not depend on the number of threads.
std::vector<std::vector<char>> pack_blocks(
    std::span<const std::vector<char>> blocks, std::span<const char> dictionary
) {
    std::vector<std::vector<char>> packed(blocks.size());
    std::vector<std::future<void>> workers;
    std::atomic<std::size_t> next = 0;

    // Each worker takes the next block until none is left.
    for (unsigned n = 0; n < std::max(1u, std::thread::hardware_concurrency()); ++n) {
        workers.push_back(std::async(std::launch::async, [&] {
            Packer packer(dictionary, kPackLevel);

            // The shared counter gives each block to one worker.
            for (std::size_t at = next++; at < blocks.size(); at = next++) {
                packed[at] = packer.pack(blocks[at]);
            }
        }));
    }

    // A worker's exception is thrown again here.
    for (auto& worker : workers) {
        worker.get();
    }

    return packed;
}

// Owns the blocks and index while one archive is assembled.
class PackageBuilder {
public:
    // Appends one source-keyed entry, sharing byte-identical blocks with earlier entries.
    void add(const ShaderPackageEntry& entry) {
        const auto decoded = entry.uncompressed_size
                                 ? decompress_shader_blob(entry.value, entry.uncompressed_size)
                                 : std::vector<char>{};
        const auto value = entry.uncompressed_size ? std::span<const char>(decoded) : entry.value;

        // Entries that are empty or over the size limit are rejected when the package is built.
        if (value.empty() || value.size() > kMaxShaderBytes) {
            throw std::runtime_error("shader entry exceeds package limit");
        }

        const auto sections = program_sections(value);

        number(m_index, entry.key.key);
        number(m_index, entry.key.check);
        number(m_index, entry.key.length);
        number(m_index, value.size());
        number(m_index, sections.size());

        // A section is one block, so programs that differ in one stage share the others. Joining
        // the blocks gives the original bytes back.
        for (const auto section : sections) {
            number(m_index, block(section));
        }
    }

    // Writes the header, entry index, dictionary and blocks in their insertion order.
    [[nodiscard]] std::vector<char> finish(std::string_view fingerprint, std::size_t count) const {
        const auto dictionary = build_dictionary(m_blocks);
        const auto packed = pack_blocks(m_blocks, dictionary);
        std::vector<char> out(kMagic.begin(), kMagic.end());

        number(out, fingerprint.size());
        out.insert(out.end(), fingerprint.begin(), fingerprint.end());
        number(out, count);
        number(out, m_blocks.size());
        out.insert(out.end(), m_index.begin(), m_index.end());
        number(out, dictionary.size());
        number(out, hash(dictionary));
        out.insert(out.end(), dictionary.begin(), dictionary.end());

        // Each stored block is written with its compressed size, raw size and hash.
        for (std::size_t n = 0; n < packed.size(); ++n) {
            number(out, packed[n].size());
            number(out, m_blocks[n].size());
            number(out, hash(packed[n]));
            out.insert(out.end(), packed[n].begin(), packed[n].end());
        }

        return out;
    }

private:
    // Returns the id of the block equal to `bytes`, comparing them rather than trusting the hash.
    std::uint32_t block(std::span<const char> bytes) {
        auto& candidates = m_by_hash[hash(bytes)];

        // The same bytes reuse the stored block.
        for (auto candidate : candidates) {
            // A hash collision has other bytes.
            if (std::ranges::equal(m_blocks[candidate], bytes)) {
                return candidate;
            }
        }

        const auto id = static_cast<std::uint32_t>(m_blocks.size());

        candidates.push_back(id);
        m_blocks.emplace_back(bytes.begin(), bytes.end());

        return id;
    }

    std::vector<std::vector<char>> m_blocks;  // Raw blocks, compressed when the archive is done.
    std::map<std::uint64_t, std::vector<std::uint32_t>> m_by_hash;  // Candidates by raw checksum.
    std::vector<char> m_index;  // Serialized key and block references, preceding the block data.
};
}  // namespace

std::vector<char> encode_shader_package(
    std::string_view fingerprint, std::span<const ShaderPackageEntry> entries
) {
    std::vector<ShaderPackageEntry> sorted(entries.begin(), entries.end());

    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
        return a.key.key < b.key.key;
    });
    PackageBuilder builder;

    // Entries are added in key order, so the same input gives the same package.
    for (const auto& entry : sorted) {
        builder.add(entry);
    }

    return builder.finish(fingerprint, sorted.size());
}
}  // namespace openrac::vk
