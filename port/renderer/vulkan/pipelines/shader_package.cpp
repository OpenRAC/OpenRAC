// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Immutable archive lookup and validation; payload views borrow the supplied package bytes.
#include "renderer/vulkan/pipelines/shader_package.h"

#include <algorithm>
#include <utility>

#include "renderer/vulkan/pipelines/shader_package_internal.h"

namespace openrac::vkgl {
using namespace package_detail;

bool ShaderPackage::load_index(Reader& input, std::uint64_t count, std::uint64_t chunk_count) {
    // An entry needs five words plus at least one chunk index; a chunk needs three words.
    if (!input.valid() || count > input.remaining() / (6 * kWordBytes)
        || chunk_count > input.remaining() / (3 * kWordBytes)) {
        return false;
    }

    // Each index entry is a key, its full size and the list of chunks that make it up.
    for (std::uint64_t n = 0; n < count; ++n) {
        const ShaderKey key{input.number(), input.number(), input.number()};
        const std::uint64_t size = input.number();
        const std::uint64_t parts = input.number();
        const auto minimum_parts = size / kChunkBytes + (size % kChunkBytes != 0);

        // Four independently chunked sections add at most three blocks to contiguous chunking.
        if (!input.valid() || !size || size > kMaxShaderBytes || !parts
            || parts > input.remaining() / kWordBytes || parts < minimum_parts
            || parts > minimum_parts + kProgramSections - 1
            || (!m_entries.empty() && m_entries.back().key.key >= key.key)) {
            return false;
        }

        Entry entry{key, size, {}};

        // Read the chunk ids of this entry.
        for (std::uint64_t i = 0; i < parts; ++i) {
            const std::uint64_t id = input.number();

            // A chunk id past the chunk table means the index is damaged.
            if (!input.valid() || id >= chunk_count) {
                return false;
            }

            entry.chunks.push_back(static_cast<std::uint32_t>(id));
        }

        m_entries.push_back(std::move(entry));
    }

    return true;
}

bool ShaderPackage::load_chunks(Reader& input, std::uint64_t count) {
    // Each chunk is its compressed size, raw size, checksum and then its bytes.
    for (std::uint64_t n = 0; n < count; ++n) {
        const std::uint64_t size = input.number();
        const std::uint64_t raw_size = input.number();
        const std::uint64_t checksum = input.number();

        // A damaged header or a chunk larger than the writer makes rejects the package.
        if (!input.valid() || !raw_size || raw_size > kChunkBytes || size > input.remaining()) {
            return false;
        }

        const auto value = input.take(size);

        // The checksum guards against a damaged chunk.
        if (hash(value) != checksum) {
            return false;
        }

        m_chunks.push_back({value, raw_size});
    }

    return true;
}

bool ShaderPackage::load(
    std::span<const char> bytes, std::string_view fingerprint, std::string& error
) {
    m_entries.clear();
    m_chunks.clear();
    const auto fail = [&] {
        m_entries.clear();
        m_chunks.clear();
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
    const std::uint64_t chunk_count = input.number();

    // The whole input must be the index and the chunks, with nothing left over.
    if (!load_index(input, count, chunk_count) || !load_chunks(input, chunk_count)
        || !input.done()) {
        return fail();
    }

    // Entry sizes must match the chunks that lookup will concatenate.
    for (const auto& entry : m_entries) {
        std::uint64_t size = 0;

        // Add up the raw sizes of the entry's chunks.
        for (auto id : entry.chunks) {
            size += m_chunks[id].size;
        }

        // Entries whose chunk sizes do not add up to their size are damaged.
        if (size != entry.size) {
            return fail();
        }
    }

    return true;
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

    // Join the entry's chunks back into the stored bytes.
    for (auto id : found->chunks) {
        const auto& chunk = m_chunks[id];
        const auto decoded = decompress_shader_blob(chunk.bytes, chunk.size);

        // A chunk that does not decompress makes the whole entry a miss.
        if (decoded.empty()) {
            return {};
        }

        out.insert(out.end(), decoded.begin(), decoded.end());
    }

    return out;
}

}  // namespace openrac::vkgl
