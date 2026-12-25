// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Immutable archive lookup and validation; payload views borrow the supplied package bytes.
#include "polaris/backends/vulkan/pipelines/shader_package.h"

#include <algorithm>
#include <utility>

// The dictionary is used where it lies in the archive, which only the advanced interface offers.
#define ZSTD_STATIC_LINKING_ONLY
#include <zstd.h>

#include "polaris/backends/vulkan/pipelines/shader_package_internal.h"

namespace openrac::vk {
using namespace package_detail;

bool ShaderPackage::load_index(Reader& input, std::uint64_t count, std::uint64_t block_count) {
    // An entry needs five words plus at least one block index; a block needs three words.
    if (!input.valid() || count > input.remaining() / (6 * kWordBytes)
        || block_count > input.remaining() / (3 * kWordBytes)) {
        return false;
    }

    // Each index entry is a key, its full size and the list of blocks that make it up.
    for (std::uint64_t n = 0; n < count; ++n) {
        const ShaderKey key{input.number(), input.number(), input.number()};
        const std::uint64_t size = input.number();
        const std::uint64_t parts = input.number();

        // An entry is one block a section, and its key follows the last one's.
        if (!input.valid() || !size || size > kMaxShaderBytes || !parts || parts > kProgramSections
            || (!m_entries.empty() && m_entries.back().key.key >= key.key)) {
            return false;
        }

        Entry entry{key, size, {}};

        // Read the block ids of this entry.
        for (std::uint64_t i = 0; i < parts; ++i) {
            const std::uint64_t id = input.number();

            // A block id past the block table means the index is damaged.
            if (!input.valid() || id >= block_count) {
                return false;
            }

            entry.blocks.push_back(static_cast<std::uint32_t>(id));
        }

        m_entries.push_back(std::move(entry));
    }

    return true;
}

bool ShaderPackage::load_dictionary(Reader& input) {
    const std::uint64_t size = input.number();
    const std::uint64_t checksum = input.number();
    const auto bytes = input.take(size);

    // A damaged dictionary would damage every block.
    if (!input.valid() || size > kDictionaryBytes || hash(bytes) != checksum) {
        return false;
    }

    m_dictionary = std::shared_ptr<const ZSTD_DDict>(
        ZSTD_createDDict_byReference(bytes.data(), bytes.size()), ZSTD_freeDDict
    );

    return m_dictionary != nullptr;
}

bool ShaderPackage::load_blocks(Reader& input, std::uint64_t count) {
    // Each block is its compressed size, raw size, checksum and then its bytes.
    for (std::uint64_t n = 0; n < count; ++n) {
        const std::uint64_t size = input.number();
        const std::uint64_t raw_size = input.number();
        const std::uint64_t checksum = input.number();
        const auto value = input.take(size);

        // A block past the archive's end, or larger than the writer makes, rejects the package.
        if (!input.valid() || !raw_size || raw_size > kMaxShaderBytes) {
            return false;
        }

        m_blocks.push_back({value, raw_size, checksum});
    }

    return true;
}

bool ShaderPackage::load(
    std::span<const char> bytes, std::string_view fingerprint, std::string& error
) {
    m_entries.clear();
    m_blocks.clear();
    const auto fail = [&] {
        m_entries.clear();
        m_blocks.clear();
        error = "incompatible or damaged OpenRAC shader package";
        return false;
    };
    Reader input(bytes);
    const auto magic = input.take(kMagic.size());

    // The file must start with the package's magic bytes.
    if (!input.valid() || std::string_view(magic.data(), magic.size()) != kMagic) {
        return fail();
    }

    const std::uint64_t length = input.number();
    const auto stored = input.take(length);

    // A package built for other shaders or another compiler has another fingerprint and is refused.
    if (!input.valid() || std::string_view(stored.data(), stored.size()) != fingerprint) {
        return fail();
    }

    const std::uint64_t count = input.number();
    const std::uint64_t block_count = input.number();

    // The whole input must be the index, the dictionary and the blocks, with nothing left over.
    if (!load_index(input, count, block_count) || !load_dictionary(input)
        || !load_blocks(input, block_count) || !input.done()) {
        return fail();
    }

    // Entry sizes must match the blocks that lookup will join.
    for (const auto& entry : m_entries) {
        std::uint64_t size = 0;

        // Add up the raw sizes of the entry's blocks.
        for (auto id : entry.blocks) {
            size += m_blocks[id].size;
        }

        // Entries whose block sizes do not add up to their size are damaged.
        if (size != entry.size) {
            return fail();
        }
    }

    return true;
}

bool ShaderPackage::append(const Block& block, std::vector<char>& out) const {
    // The checksum guards against a damaged block.
    if (hash(block.bytes) != block.checksum) {
        return false;
    }

    // Lookups run on several threads; each keeps its decoder, so none makes one a block.
    thread_local const std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> decoder(
        ZSTD_createDCtx(), ZSTD_freeDCtx
    );
    const std::size_t at = out.size();

    out.resize(at + static_cast<std::size_t>(block.size));

    return decoder
           && ZSTD_decompress_usingDDict(
                  decoder.get(),
                  out.data() + at,
                  static_cast<std::size_t>(block.size),
                  block.bytes.data(),
                  block.bytes.size(),
                  m_dictionary.get()
              ) == block.size;
}

std::vector<char> ShaderPackage::find(ShaderKey key) const {
    const auto found = std::lower_bound(
        m_entries.begin(), m_entries.end(), key.key, [](const auto& entry, std::uint64_t value) {
            return entry.key.key < value;
        }
    );

    // The entries are sorted by key, so a miss ends at the first larger key.
    if (found == m_entries.end() || found->key != key) {
        return {};
    }

    std::vector<char> out;

    out.reserve(static_cast<std::size_t>(found->size));

    // Join the entry's blocks back into the stored bytes.
    for (auto id : found->blocks) {
        // A block that does not decompress makes the whole entry a miss.
        if (!append(m_blocks[id], out)) {
            return {};
        }
    }

    return out;
}

}  // namespace openrac::vk
