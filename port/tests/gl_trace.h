// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// A recorder of the GL calls a test makes, for characterisation tests of GPU code. While a GlTrace
// lives, every function of renderer/gl/gl.h's and renderer/world/gl_world.h's tables goes through a
// hook that hashes the function's name, its arguments and the data it uploads, then calls the real
// function. The hash pins the order of GPU state and every value the CPU sends, without reading
// anything back from the device.
//
// Floats are written with four significant digits before they are hashed, so the C library's maths
// cannot move them. Data that may hold floats is hashed one 32-bit word at a time: a normal float
// word by its value at four digits, any other word by its bits. Only the thread that made the trace
// is recorded. A test can leave out the values of a uniform that the wall clock sets.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "renderer/gl/gl.h"
#include "renderer/world/gl_world.h"
#include "tests/check.h"

namespace openrac::test {

// The hash of the GL calls recorded so far; GlTrace puts the hooks that feed it in place.
class GlCallHash {
public:
    // Returns the hash of the calls so far as 16 hex digits.
    [[nodiscard]] std::string hash() const { return std::format("{:016x}", m_hash); }

    // Returns the number of calls so far.
    [[nodiscard]] std::uint64_t calls() const { return m_calls; }

    // Leaves the values set to the uniform called `uniform` out of the hash, for a value the wall
    // clock gives; the calls that set it are still counted. Holds for locations looked up after it.
    void ignore_uniform(std::string uniform) { m_ignored.push_back(std::move(uniform)); }

    // Records one call of the function `name` with `args`.
    template <typename... A>
    void record(std::string_view name, const A&... args) {
        // Calls from other threads are not recorded.
        if (std::this_thread::get_id() != m_thread) {
            return;
        }

        ++m_calls;
        mix(name);

        // The value of an ignored uniform is left out.
        if (ignored_value(name, args...)) {
            return;
        }

        (add(args), ...);
        const auto [data, bytes] = upload(name, std::tuple<const A&...>(args...));

        // Only data with a known size is added.
        if (data != nullptr && bytes != 0) {
            mix_words(data, bytes);
        }
    }

    // Notes the `result` of the call `name` with `args`, made after the call was recorded: the
    // location of an ignored uniform.
    template <typename R, typename... A>
    void returned(std::string_view name, const R& result, const A&... args) {
        // Only glGetUniformLocation(program, name) on the recorded thread is noted.
        if constexpr (sizeof...(A) == 2 && std::is_integral_v<R>) {
            const std::tuple<const A&...> list(args...);

            using Program = std::remove_cvref_t<std::tuple_element_t<0, std::tuple<A...>>>;
            using Name = std::remove_cvref_t<std::tuple_element_t<1, std::tuple<A...>>>;

            // Other functions with two arguments are not.
            if constexpr (std::is_integral_v<Program> && std::is_same_v<Name, const char*>) {
                const char* uniform = std::get<1>(list);

                // Another thread, another function or another uniform is not noted.
                if (std::this_thread::get_id() != m_thread || name != "glGetUniformLocation"
                    || uniform == nullptr
                    || std::find(m_ignored.begin(), m_ignored.end(), uniform) == m_ignored.end()) {
                    return;
                }

                m_ignored_locations.emplace(
                    static_cast<std::int64_t>(std::get<0>(list)), static_cast<std::int64_t>(result)
                );
            }
        }
    }

private:
    static constexpr std::uint64_t kFnvOffset = 0xCBF29CE484222325ull;
    static constexpr std::uint64_t kFnvPrime = 0x100000001B3ull;
    static constexpr unsigned kSeparator = 0xFF;  // Not a byte of any text the trace adds.

    // The data a call uploads and its size in bytes.
    struct Upload {
        const void* data = nullptr;
        std::size_t bytes = 0;
    };

    // Returns whether the call `name` with `args` sets an ignored uniform of the program in use;
    // notes the program glUseProgram puts in use.
    template <typename... A>
    bool ignored_value(std::string_view name, const A&... args) {
        // Only calls whose first argument is a number name a program or a location. The second
        // test may only be made once the first has passed, so the two cannot be one condition.
        // NOLINTNEXTLINE(bugprone-branch-clone): the type test needs a first argument to exist.
        if constexpr (sizeof...(A) == 0) {
            return false;
        } else if constexpr (!std::is_integral_v<
                                 std::remove_cvref_t<std::tuple_element_t<0, std::tuple<A...>>>>) {
            return false;
        } else {
            const auto first = static_cast<std::int64_t>(std::get<0>(std::tie(args...)));

            // glUseProgram changes the program the locations belong to.
            if (name == "glUseProgram") {
                m_program = first;
                return false;
            }

            return name.starts_with("glUniform")
                   && m_ignored_locations.contains({m_program, first});
        }
    }

    // Adds `text` and a separator to the hash.
    void mix(std::string_view text) {
        // One byte at a time.
        for (const char c : text) {
            m_hash = (m_hash ^ static_cast<unsigned char>(c)) * kFnvPrime;
        }

        m_hash = (m_hash ^ kSeparator) * kFnvPrime;
    }

    // Adds `bytes` bytes at `data`, a 32-bit word at a time; see the file comment.
    void mix_words(const void* data, std::size_t bytes) {
        const auto* at = static_cast<const unsigned char*>(data);

        // Whole words first.
        for (std::size_t offset = 0; offset + 4 <= bytes; offset += 4) {
            float value = 0;
            std::uint32_t bits = 0;

            std::memcpy(&value, at + offset, 4);
            std::memcpy(&bits, at + offset, 4);
            mix(std::isnormal(value) ? std::format("{:.4g}", value) : std::format("#{:x}", bits));
        }

        // Then the bytes left over.
        for (std::size_t offset = bytes / 4 * 4; offset < bytes; ++offset) {
            mix(std::format("{}", at[offset]));
        }
    }

    // Adds one argument: a number by its value, a string by its text, any other pointer as `*`.
    template <typename T>
    void add(const T& value) {
        // By kind.
        if constexpr (std::is_same_v<T, const char*>) {
            mix(value != nullptr ? std::string_view(value) : std::string_view("(null)"));
        } else if constexpr (std::is_pointer_v<T>) {
            mix("*");
        } else if constexpr (std::is_floating_point_v<T>) {
            mix(std::format("{:.4g}", value));
        } else {
            mix(std::format("{}", value));
        }
    }

    // Returns argument `I` of `list` as a data pointer; null when it is not one.
    template <std::size_t I, typename List>
    static const void* data_at(const List& list) {
        using T = std::remove_cvref_t<std::tuple_element_t<I, List>>;

        // Only object pointers carry data.
        if constexpr (std::is_pointer_v<T> && std::is_object_v<std::remove_pointer_t<T>>) {
            return static_cast<const void*>(std::get<I>(list));
        } else {
            return nullptr;
        }
    }

    // Returns argument `I` of `list` as a count; 0 when it is not a positive integer.
    template <std::size_t I, typename List>
    static std::size_t count_at(const List& list) {
        using T = std::remove_cvref_t<std::tuple_element_t<I, List>>;

        // Only integers are counts.
        if constexpr (std::is_integral_v<T>) {
            return std::get<I>(list) > 0 ? static_cast<std::size_t>(std::get<I>(list)) : 0;
        } else {
            return 0;
        }
    }

    // Returns the channels of a pixel of `format`; 0 when not known.
    static std::size_t channels(std::size_t format) {
        // By format.
        switch (format) {
            case 0x1902:  // GL_DEPTH_COMPONENT
            case 0x1903:  // GL_RED
            case 0x8D94:  // GL_RED_INTEGER
                return 1;
            case 0x8227:  // GL_RG
            case 0x8228:  // GL_RG_INTEGER
                return 2;
            case 0x1907:  // GL_RGB
                return 3;
            case 0x1908:  // GL_RGBA
            case 0x80E1:  // GL_BGRA
            case 0x8D99:  // GL_RGBA_INTEGER
                return 4;
            default:
                return 0;
        }
    }

    // Returns the bytes of one pixel of `format` and `type`; 0 when not known.
    static std::size_t pixel_bytes(std::size_t format, std::size_t type) {
        // By type.
        switch (type) {
            case 0x1400:  // GL_BYTE
            case 0x1401:  // GL_UNSIGNED_BYTE
                return channels(format);
            case 0x1402:  // GL_SHORT
            case 0x1403:  // GL_UNSIGNED_SHORT
            case 0x140B:  // GL_HALF_FLOAT
                return channels(format) * 2;
            case 0x1404:  // GL_INT
            case 0x1405:  // GL_UNSIGNED_INT
            case 0x1406:  // GL_FLOAT
                return channels(format) * 4;
            default:
                return 0;
        }
    }

    // Returns what a buffer or uniform-array call uploads: glBufferData(target, size, data, usage),
    // glBufferSubData(target, offset, size, data), glUniform4fv(location, count, value) and
    // glUniformMatrix4fv(location, count, transpose, value).
    template <typename List>
    static Upload buffer_upload(std::string_view name, const List& list) {
        constexpr std::size_t kArity = std::tuple_size_v<List>;

        // Four arguments.
        if constexpr (kArity == 4) {
            // By name.
            if (name == "glBufferData") {
                return {data_at<2>(list), count_at<1>(list)};
            }

            // By name.
            if (name == "glBufferSubData") {
                return {data_at<3>(list), count_at<2>(list)};
            }

            // By name.
            if (name == "glUniformMatrix4fv") {
                return {data_at<3>(list), count_at<1>(list) * 16 * sizeof(float)};
            }
        } else if constexpr (kArity == 3) {
            // By name.
            if (name == "glUniform4fv") {
                return {data_at<2>(list), count_at<1>(list) * 4 * sizeof(float)};
            }
        }

        return {};
    }

    // Returns what a texture call uploads: glTexImage2D(target, level, internal, w, h, border,
    // format, type, pixels), glTexSubImage2D(target, level, x, y, w, h, format, type, pixels),
    // glTexImage3D(target, level, internal, w, h, d, border, format, type, pixels) and
    // glCompressedTexImage2D(target, level, format, w, h, border, size, pixels).
    template <typename List>
    static Upload texture_upload(std::string_view name, const List& list) {
        constexpr std::size_t kArity = std::tuple_size_v<List>;

        // Nine arguments.
        if constexpr (kArity == 9) {
            const std::size_t pixel = pixel_bytes(count_at<6>(list), count_at<7>(list));

            // By name.
            if (name == "glTexImage2D") {
                return {data_at<8>(list), count_at<3>(list) * count_at<4>(list) * pixel};
            }

            // By name.
            if (name == "glTexSubImage2D") {
                return {data_at<8>(list), count_at<4>(list) * count_at<5>(list) * pixel};
            }
        } else if constexpr (kArity == 10) {
            // By name.
            if (name == "glTexImage3D") {
                const std::size_t pixel = pixel_bytes(count_at<7>(list), count_at<8>(list));

                return {
                    data_at<9>(list),
                    count_at<3>(list) * count_at<4>(list) * count_at<5>(list) * pixel
                };
            }
        } else if constexpr (kArity == 8) {
            // By name.
            if (name == "glCompressedTexImage2D") {
                return {data_at<7>(list), count_at<6>(list)};
            }
        }

        return {};
    }

    // Returns the data the call `name` with the arguments `list` uploads, for the functions whose
    // data size the arguments give; none for the others.
    template <typename List>
    static Upload upload(std::string_view name, const List& list) {
        const auto buffer = buffer_upload(name, list);

        return buffer.data != nullptr ? buffer : texture_upload(name, list);
    }

    std::uint64_t m_hash = kFnvOffset;                      // FNV-1a hash of the calls so far.
    std::uint64_t m_calls = 0;                              // Calls recorded so far.
    std::thread::id m_thread = std::this_thread::get_id();  // The thread that is recorded.
    std::vector<std::string> m_ignored;                     // Uniforms whose values are left out.
    std::set<std::pair<std::int64_t, std::int64_t>>
        m_ignored_locations;     // Their programs and locations.
    std::int64_t m_program = 0;  // The program in use.
};

// Records the GL calls made while it lives, into a hash. One at a time.
class GlTrace {
public:
    // Puts the hooks in front of every loaded GL function.
    GlTrace();
    // Takes the hooks out again.
    ~GlTrace();
    GlTrace(const GlTrace&) = delete;
    GlTrace& operator=(const GlTrace&) = delete;
    GlTrace(GlTrace&&) = delete;
    GlTrace& operator=(GlTrace&&) = delete;

    // Returns the hash of the calls so far as 16 hex digits.
    [[nodiscard]] std::string hash() const { return m_calls->hash(); }

    // Returns the number of calls so far.
    [[nodiscard]] std::uint64_t calls() const { return m_calls->calls(); }

    // Leaves the values set to the uniform called `uniform` out of the hash; see GlCallHash.
    void ignore_uniform(std::string uniform) { m_calls->ignore_uniform(std::move(uniform)); }

private:
    // The hash the hooks record into; apart from the trace, so a const trace can be recorded into.
    std::unique_ptr<GlCallHash> m_calls = std::make_unique<GlCallHash>();
};

namespace gl_trace_detail {
// The trace the hooks record into; the hooks are C callbacks with no user pointer. Set and cleared
// by GlTrace.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): a C callback's one pointer (11.4)
inline GlCallHash* g_trace = nullptr;

// The hook of the table entry `Slot`, a pointer to one of the tables' function pointers.
template <auto* Slot, typename Pfn = std::remove_pointer_t<decltype(Slot)>>
struct Hook;

// The hook of a function returning `R` with the arguments `A`.
template <auto* Slot, typename R, typename... A>
struct Hook<Slot, R(OPENRAC_GLAPI*)(A...)> {
    // NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the hook is a C callback with no user pointer (11.4)
    static inline R(OPENRAC_GLAPI* g_real)(A...) = nullptr;  // The function the hook calls.
    static inline const char* g_name = "";                   // The function's name.

    // NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

    // Records the call, then makes it.
    static R OPENRAC_GLAPI call(A... args) {
        // Only while a trace lives.
        if (g_trace != nullptr) {
            g_trace->record(g_name, args...);
        }

        // A function without a result is only called.
        if constexpr (std::is_void_v<R>) {
            g_real(args...);
        } else {
            R result = g_real(args...);

            // The result is noted while a trace lives.
            if (g_trace != nullptr) {
                g_trace->returned(g_name, result, args...);
            }

            return result;
        }
    }

    // Puts the hook in front of a loaded function called `name`.
    static void install(const char* name) {
        // An absent function or one already hooked stays as it is.
        if (*Slot == nullptr || *Slot == &call) {
            return;
        }

        g_real = *Slot;
        g_name = name;
        *Slot = &call;
    }

    // Takes the hook out, unless something replaced it since.
    static void remove() {
        // Only the hook itself is replaced.
        if (*Slot == &call) {
            *Slot = g_real;
        }
    }
};
}  // namespace gl_trace_detail

// NOLINTBEGIN(bugprone-macro-parentheses): `params` is a parameter list, not an expression
// The X-macro bodies that hook and unhook each function of the GL tables and the world's table.
#define OPENRAC_GL_TRACE_INSTALL(ret, name, params)                                                \
    gl_trace_detail::Hook<&::openrac::gl::name>::install(#name);
#define OPENRAC_GL_TRACE_REMOVE(ret, name, params)                                                 \
    gl_trace_detail::Hook<&::openrac::gl::name>::remove();
#define OPENRAC_GL_TRACE_WORLD_INSTALL(ret, name, params)                                          \
    gl_trace_detail::Hook<&::openrac::renderer::world::gl::name>::install(#name);
#define OPENRAC_GL_TRACE_WORLD_REMOVE(ret, name, params)                                           \
    gl_trace_detail::Hook<&::openrac::renderer::world::gl::name>::remove();

// NOLINTEND(bugprone-macro-parentheses)

inline GlTrace::GlTrace() {
    OPENRAC_GL_FUNCTIONS(OPENRAC_GL_TRACE_INSTALL)
    OPENRAC_GL_DESKTOP_FUNCTIONS(OPENRAC_GL_TRACE_INSTALL)
    OPENRAC_GL_ES_OPTIONAL_FUNCTIONS(OPENRAC_GL_TRACE_INSTALL)
    OPENRAC_GL_COMPUTE_FUNCTIONS(OPENRAC_GL_TRACE_INSTALL)
    OPENRAC_GL_PROGRAM_BINARY_FUNCTIONS(OPENRAC_GL_TRACE_INSTALL)
    OPENRAC_WORLD_GL_FUNCTIONS(OPENRAC_GL_TRACE_WORLD_INSTALL)
    gl_trace_detail::g_trace = m_calls.get();
}

inline GlTrace::~GlTrace() {
    gl_trace_detail::g_trace = nullptr;
    OPENRAC_GL_FUNCTIONS(OPENRAC_GL_TRACE_REMOVE)
    OPENRAC_GL_DESKTOP_FUNCTIONS(OPENRAC_GL_TRACE_REMOVE)
    OPENRAC_GL_ES_OPTIONAL_FUNCTIONS(OPENRAC_GL_TRACE_REMOVE)
    OPENRAC_GL_COMPUTE_FUNCTIONS(OPENRAC_GL_TRACE_REMOVE)
    OPENRAC_GL_PROGRAM_BINARY_FUNCTIONS(OPENRAC_GL_TRACE_REMOVE)
    OPENRAC_WORLD_GL_FUNCTIONS(OPENRAC_GL_TRACE_WORLD_REMOVE)
}

// Reports the GL call sequence for a test whose rendering path has intentionally changed.
inline void report_trace(const GlTrace& trace, std::string_view label) {
    const auto hash = trace.hash();
    const auto calls = trace.calls();

    std::printf(
        "gl trace %.*s: %llu calls, %s\n",
        static_cast<int>(label.size()),
        label.data(),
        static_cast<unsigned long long>(calls),
        hash.c_str()
    );
}

// Checks a preserved call sequence against its software Vulkan reference.
inline void check_trace(const GlTrace& trace, std::string_view label, std::string_view expected) {
    // Snapshot the trace before querying the device, which is itself a traced GL call.
    const auto hash = trace.hash();
    report_trace(trace, label);
    constexpr gl::GLenum kRenderer = 0x1F01;  // GL_RENDERER
    const auto* name = reinterpret_cast<const char*>(gl::glGetString(kRenderer));
    const std::string_view device = name != nullptr ? name : "";

    // Only the device the hashes were taken on is checked.
    if (device.find("llvmpipe") == std::string_view::npos) {
        std::printf(
            "gl trace not checked on %.*s\n", static_cast<int>(device.size()), device.data()
        );
        return;
    }

    CHECK(hash == expected);
}

#undef OPENRAC_GL_TRACE_INSTALL
#undef OPENRAC_GL_TRACE_REMOVE
#undef OPENRAC_GL_TRACE_WORLD_INSTALL
#undef OPENRAC_GL_TRACE_WORLD_REMOVE
}  // namespace openrac::test
