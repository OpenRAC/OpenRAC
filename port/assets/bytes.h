// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Bounds-checked reads of the console's little-endian data. Every reader in
// openrac_assets takes its input as a ByteView and throws AssetError when a
// record runs past the end, so a damaged or unexpected file is reported with
// what was being read and where, never read out of bounds.

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace openrac::assets {

static_assert(
    std::endian::native == std::endian::little, "the readers assume a little-endian host"
);

// The short names every reader uses for the console's fixed-size integers and its 32-bit float.
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;
using f32 = float;

// A file that is not what its reader expects.
class AssetError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Throws an AssetError with the message `fmt` formats from `args`.
template <typename... Args>
[[noreturn]] void fail(std::format_string<Args...> fmt, Args&&... args) {
    throw AssetError(std::format(fmt, std::forward<Args>(args)...));
}

// A borrowed run of bytes with checked little-endian accessors. Copying a
// view copies the pointer, never the bytes.
class ByteView {
public:
    // Makes an empty view.
    constexpr ByteView() = default;

    // Views `size` bytes at `data`, which must outlive the view.
    constexpr ByteView(const u8* data, std::size_t size) : m_data(data), m_size(size) {}

    // Views the bytes of `bytes`, which must outlive the view.
    // NOLINTNEXTLINE(google-explicit-constructor): a view converts implicitly, as std::span does
    constexpr ByteView(std::span<const u8> bytes) : m_data(bytes.data()), m_size(bytes.size()) {}

    // Views the bytes of `bytes`; the vector must outlive the view and not grow while it lives.
    // NOLINTNEXTLINE(google-explicit-constructor): a view converts implicitly, as std::span does
    ByteView(const std::vector<u8>& bytes) : m_data(bytes.data()), m_size(bytes.size()) {}

    // Returns the first byte's address.
    [[nodiscard]] constexpr const u8* data() const { return m_data; }

    // Returns the number of bytes in view.
    [[nodiscard]] constexpr std::size_t size() const { return m_size; }

    // Returns whether the view has no bytes.
    [[nodiscard]] constexpr bool empty() const { return m_size == 0; }

    // Returns the bytes as a span.
    [[nodiscard]] constexpr std::span<const u8> span() const { return {m_data, m_size}; }

    // Returns a copy of the bytes.
    [[nodiscard]] std::vector<u8> to_vector() const { return {m_data, m_data + m_size}; }

    // Throws unless [offset, offset + length) lies inside the view.
    void check(std::size_t offset, std::size_t length, std::string_view what) const {
        // The range is checked as length > size - offset so the sum cannot overflow.
        if (offset > m_size || length > m_size - offset) {
            fail(
                "{}: {:#x} bytes at {:#x} run past the end of a {:#x}-byte buffer",
                what,
                length,
                offset,
                m_size
            );
        }
    }

    // Returns the `length` bytes at `offset`; throws, naming `what`, when they run past the end.
    [[nodiscard]] ByteView sub(
        std::size_t offset, std::size_t length, std::string_view what = "range"
    ) const {
        check(offset, length, what);
        return {m_data + offset, length};
    }

    // Returns the bytes from `offset` to the end; throws, naming `what`, when `offset` is past it.
    [[nodiscard]] ByteView tail(std::size_t offset, std::string_view what = "range") const {
        check(offset, 0, what);
        return {m_data + offset, m_size - offset};
    }

    // Returns the trivially copyable record at `offset`, read unaligned; throws, naming `what`,
    // when it runs past the end.
    template <typename T>
    [[nodiscard]] T read(std::size_t offset, std::string_view what = "value") const {
        static_assert(std::is_trivially_copyable_v<T>);
        check(offset, sizeof(T), what);
        T value;

        std::memcpy(&value, m_data + offset, sizeof(T));

        return value;
    }

    // Returns the `count` records of T at `offset`, one after the other; throws, naming `what`,
    // when they run past the end.
    template <typename T>
    [[nodiscard]] std::vector<T> read_array(
        std::size_t offset, std::size_t count, std::string_view what = "array"
    ) const {
        static_assert(std::is_trivially_copyable_v<T>);

        // Reject a count whose records cannot fit in the buffer before multiplying count by size.
        if (count != 0 && sizeof(T) > (m_size + 1) / count + 1) {
            fail("{}: {} records of {:#x} bytes cannot fit", what, count, sizeof(T));
        }

        check(offset, count * sizeof(T), what);
        std::vector<T> values(count);

        // memcpy from a null data pointer is undefined, so an empty array copies nothing.
        if (count != 0) {
            std::memcpy(values.data(), m_data + offset, count * sizeof(T));
        }

        return values;
    }

    // Each returns the value of its type at offset `o`, and throws when it runs past the end.
    [[nodiscard]] u8 u8_at(std::size_t o) const { return read<u8>(o, "u8"); }

    [[nodiscard]] s8 s8_at(std::size_t o) const { return read<s8>(o, "s8"); }

    [[nodiscard]] u16 u16_at(std::size_t o) const { return read<u16>(o, "u16"); }

    [[nodiscard]] s16 s16_at(std::size_t o) const { return read<s16>(o, "s16"); }

    [[nodiscard]] u32 u32_at(std::size_t o) const { return read<u32>(o, "u32"); }

    [[nodiscard]] s32 s32_at(std::size_t o) const { return read<s32>(o, "s32"); }

    [[nodiscard]] u64 u64_at(std::size_t o) const { return read<u64>(o, "u64"); }

    [[nodiscard]] f32 f32_at(std::size_t o) const { return read<f32>(o, "f32"); }

    // Returns the NUL-terminated string at `offset` of at most `max` bytes (the whole field when it
    // has no NUL). It stops at the view's end; it throws only when `offset` is past it.
    [[nodiscard]] std::string string_at(std::size_t offset, std::size_t max) const {
        check(offset, 0, "string");
        const std::size_t limit = std::min(max, m_size - offset);
        const u8* begin = m_data + offset;
        const void* nul = std::memchr(begin, 0, limit);
        const std::size_t length = nul ? static_cast<const u8*>(nul) - begin : limit;

        return std::string(begin, begin + length);
    }

private:
    const u8* m_data = nullptr;  // The first byte, owned by whoever made the view.
    std::size_t m_size = 0;      // The number of bytes in view.
};

// Little-endian appends, for writers and for tests that build synthetic data.
class ByteWriter {
public:
    // Returns the bytes written so far.
    std::vector<u8>& bytes() { return m_bytes; }

    // Returns the bytes written so far.
    [[nodiscard]] const std::vector<u8>& bytes() const { return m_bytes; }

    // Returns the number of bytes written so far.
    [[nodiscard]] std::size_t size() const { return m_bytes.size(); }

    // Appends the bytes of `value`, a trivially copyable record.
    template <typename T>
    void put(const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);
        const auto bytes = std::bit_cast<std::array<u8, sizeof(T)>>(value);

        m_bytes.insert(m_bytes.end(), bytes.begin(), bytes.end());
    }

    // Writes the bytes of `value` at `offset`, growing the buffer with zeros when it ends sooner.
    template <typename T>
    void put_at(std::size_t offset, const T& value) {
        static_assert(std::is_trivially_copyable_v<T>);

        // Grow the buffer to hold the value; a write may land past the current end.
        if (m_bytes.size() < offset + sizeof(T)) {
            m_bytes.resize(offset + sizeof(T));
        }

        std::memcpy(m_bytes.data() + offset, &value, sizeof(T));
    }

    // Appends `data`.
    void put_bytes(std::span<const u8> data) {
        m_bytes.insert(m_bytes.end(), data.begin(), data.end());
    }

    // Appends `fill` bytes until the size is a multiple of `alignment`.
    void pad_to(std::size_t alignment, u8 fill = 0) {
        // Pad up to the next multiple of the alignment.
        while (m_bytes.size() % alignment != 0) {
            m_bytes.push_back(fill);
        }
    }

    // Grows the buffer with zeros, or cuts it, to `size` bytes.
    void resize(std::size_t size) { m_bytes.resize(size); }

private:
    // The bytes written, in order.
    std::vector<u8> m_bytes;
};

}  // namespace openrac::assets
