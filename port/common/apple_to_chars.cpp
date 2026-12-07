// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// What the port takes from Apple's libc++ that macOS before 13.3 lacks: std::to_chars for float,
// double and long double, which std::format of a floating-point value calls (the log, the errors,
// every formatted number), std::__hash_memory (std::hash of a string or a number) and
// std::__libcpp_verbose_abort (a failed library check). The build turns off libc++'s availability
// markup (_LIBCPP_DISABLE_AVAILABILITY, CMakeLists.txt), which refuses only the first, and this
// file stands in for the library's: found in the program, they are used on newer systems too, so
// the output is the same everywhere. A libc++ that needs more shows it on macOS 12 as "dyld:
// missing symbol called" (tools/remote-mac.sh runs a build there).
//
// The shortest form is the fewest digits that read back as the same value, found with snprintf
// and strtod.

#include <charconv>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>

namespace {

// Returns `text` read back as a T: strtof for a float, strtod for a double, so the check of a
// candidate's digits rounds as T does.
template <class T>
T read_back(const char* text) {
    // A float read through strtod and then narrowed could round twice; strtof rounds once.
    if constexpr (sizeof(T) == sizeof(float)) {
        return std::strtof(text, nullptr);
    } else {
        return std::strtod(text, nullptr);
    }
}

// Copies `text` into [first, last) and returns where it ends, as to_chars reports a result. When
// it does not fit, writes nothing and returns `last` and value_too_large, as to_chars does.
std::to_chars_result put(char* first, char* last, const std::string& text) {
    // to_chars writes nothing it cannot write whole.
    if (static_cast<size_t>(last - first) < text.size()) {
        return {last, std::errc::value_too_large};
    }

    std::memcpy(first, text.data(), text.size());

    return {first + text.size(), std::errc{}};
}

// Spells a value that is not a finite number as to_chars does, into `out`. Returns false, with
// `out` untouched, for a finite value.
bool non_finite(double value, std::string& out) {
    // NaN and infinity keep their sign; anything else is finite and left to the caller.
    if (std::isnan(value)) {
        out = std::signbit(value) ? "-nan" : "nan";
    } else if (std::isinf(value)) {
        out = std::signbit(value) ? "-inf" : "inf";
    } else {
        return false;
    }

    return true;
}

// Returns printf's %a text without the "0x" that to_chars leaves out. `printed` is snprintf's
// output, which starts with "0x" or "-0x".
std::string hex_text(const char* printed) {
    const bool negative = printed[0] == '-';

    // Skips the "0x", and the "-" before it, which goes back on in front.
    return std::string(negative ? "-" : "") + (printed + (negative ? 3 : 2));
}

// Finds the fewest significant digits (no point) of |value| that read back as it, and the
// decimal exponent of the first, into `digits` and `exponent`. `value` is finite and not zero.
template <class T>
void shortest(T value, std::string& digits, int& exponent) {
    // 9 digits always read back as the same float and 17 as the same double (IEEE 754's round trip
    // counts). The text holds "-d.<16 digits>e+308" with room to spare.
    const int max_digits = sizeof(T) == sizeof(float) ? 9 : 17;
    char text[40];

    // Tries one digit more each time and stops at the first that reads back as the value; the last
    // try is kept in `text` either way.
    for (int count = 1; count <= max_digits; ++count) {
        std::snprintf(text, sizeof text, "%.*e", count - 1, static_cast<double>(std::fabs(value)));

        // This many digits are enough.
        if (read_back<T>(text) == std::fabs(value)) {
            break;
        }
    }

    digits.clear();
    const char* p = text;

    // The digits are everything before the 'e', less the point.
    for (; *p && *p != 'e'; ++p) {
        // The point is left out.
        if (*p != '.') {
            digits += *p;
        }
    }

    // The exponent follows the 'e'.
    exponent = std::atoi(p + 1);
}

// Returns `digits` with decimal `exponent` in to_chars' scientific form: "d.ddde+XX", the exponent
// signed and at least two digits.
std::string scientific(const std::string& digits, int exponent) {
    std::string out = digits.substr(0, 1);

    // A single digit has no point after it.
    if (digits.size() > 1) {
        out += "." + digits.substr(1);
    }

    // Room for "e", a sign and an int's digits.
    char tail[16];

    std::snprintf(tail, sizeof tail, "e%c%02d", exponent < 0 ? '-' : '+', std::abs(exponent));

    return out + tail;
}

// Returns `digits` with decimal `exponent` in to_chars' fixed form: no exponent, zeros added where
// the digits stop short of the point.
std::string fixed(const std::string& digits, int exponent) {
    const size_t count = digits.size();

    // Below 1: zeros between the point and the first digit.
    if (exponent < 0) {
        return "0." + std::string(static_cast<size_t>(-exponent - 1), '0') + digits;
    }

    // The number of digits before the point; `exponent` is not negative here.
    const size_t whole = static_cast<size_t>(exponent) + 1;

    // A whole number: zeros fill up to the point, and no point is written.
    if (whole >= count) {
        return digits + std::string(whole - count, '0');
    }

    return digits.substr(0, whole) + "." + digits.substr(whole);
}

// Writes `value` in its shortest form that reads back as the same value, as to_chars without a
// precision does: in `format`, or, when `format` is null, the shorter of fixed and scientific,
// fixed on a tie. Hex is printf's %a without the "0x".
template <class T>
std::to_chars_result shortest_to_chars(
    char* first, char* last, T value, const std::chars_format* format
) {
    std::string out;

    // NaN and infinity have their own spelling.
    if (non_finite(value, out)) {
        return put(first, last, out);
    }

    // Hex is printf's %a, which already gives every bit exactly.
    if (format && *format == std::chars_format::hex) {
        // Room for a double's %a, "-0x1.<13 hex digits>p+1023", with room to spare.
        char text[64];

        std::snprintf(text, sizeof text, "%a", static_cast<double>(value));
        return put(first, last, hex_text(text));
    }

    std::string digits = "0";
    int exponent = 0;

    // Zero is the digit "0" with exponent 0; shortest() takes only a value that is not zero.
    if (value != 0) {
        shortest(value, digits, exponent);
    }

    const std::string sci = scientific(digits, exponent);
    const std::string fix = fixed(digits, exponent);

    // No format: the shorter form. Otherwise the form asked for; general picks as %g does.
    if (!format) {
        out = fix.size() <= sci.size() ? fix : sci;
    } else if (*format == std::chars_format::scientific) {
        out = sci;
    } else if (*format == std::chars_format::fixed) {
        out = fix;
    } else {  // general: %g's rule, with as many digits as the shortest form has
        // -4 is %g's lowest exponent for the fixed form.
        out = exponent < -4 || exponent >= static_cast<int>(digits.size()) ? sci : fix;
    }

    // The digits are of |value|; the sign goes in front, -0 included.
    return put(first, last, std::string(std::signbit(value) ? "-" : "") + out);
}

// Writes `value` with `precision` digits in `format`, as to_chars with a precision does, through
// snprintf's %f, %e, %g or %a. A result longer than its 800-byte buffer is reported as
// value_too_large.
template <class T>
std::to_chars_result precise_to_chars(
    char* first, char* last, T value, std::chars_format format, int precision
) {
    std::string out;

    // NaN and infinity have their own spelling.
    if (non_finite(value, out)) {
        return put(first, last, out);
    }

    // general is %g; each other format has its own printf conversion.
    const char* spec = "%.*g";

    // The printf conversion that writes the format asked for.
    if (format == std::chars_format::fixed) {
        spec = "%.*f";
    } else if (format == std::chars_format::scientific) {
        spec = "%.*e";
    } else if (format == std::chars_format::hex) {
        spec = "%.*a";
    }

    // A double's %f is up to about 310 digits before the point; a longer result is reported as a
    // buffer too short is.
    char text[800];

    const int length =
        std::snprintf(text, sizeof text, spec, precision, static_cast<double>(value));

    // An encoding error, or a result the buffer cut short.
    if (length < 0 || length >= static_cast<int>(sizeof text)) {
        return {last, std::errc::value_too_large};
    }

    // Hex loses its "0x", as to_chars leaves it out.
    return put(
        first,
        last,
        format == std::chars_format::hex ? hex_text(text)
                                         : std::string(text, static_cast<size_t>(length))
    );
}

}  // namespace

// The library's std::to_chars overloads (<charconv> declares them); each writes as the standard
// says and reports a short buffer as value_too_large.

// Writes a float in its shortest form.
std::to_chars_result std::to_chars(char* first, char* last, float value) {
    return shortest_to_chars<float>(first, last, value, nullptr);
}

// Writes a double in its shortest form.
std::to_chars_result std::to_chars(char* first, char* last, double value) {
    return shortest_to_chars<double>(first, last, value, nullptr);
}

// Writes a float in its shortest form in `format`.
std::to_chars_result std::to_chars(char* first, char* last, float value, std::chars_format format) {
    return shortest_to_chars<float>(first, last, value, &format);
}

// Writes a double in its shortest form in `format`.
std::to_chars_result std::to_chars(
    char* first, char* last, double value, std::chars_format format
) {
    return shortest_to_chars<double>(first, last, value, &format);
}

// Writes a float in `format` with `precision` digits.
std::to_chars_result std::to_chars(
    char* first, char* last, float value, std::chars_format format, int precision
) {
    return precise_to_chars<float>(first, last, value, format, precision);
}

// Writes a double in `format` with `precision` digits.
std::to_chars_result std::to_chars(
    char* first, char* last, double value, std::chars_format format, int precision
) {
    return precise_to_chars<double>(first, last, value, format, precision);
}

// Writes a long double in its shortest form. As libc++ does: a long double is written as the
// double it rounds to.
std::to_chars_result std::to_chars(char* first, char* last, long double value) {
    return std::to_chars(first, last, static_cast<double>(value));
}

// Writes a long double in its shortest form in `format`, as the double it rounds to.
std::to_chars_result std::to_chars(
    char* first, char* last, long double value, std::chars_format format
) {
    return std::to_chars(first, last, static_cast<double>(value), format);
}

// Writes a long double in `format` with `precision` digits, as the double it rounds to.
std::to_chars_result std::to_chars(
    char* first, char* last, long double value, std::chars_format format, int precision
) {
    return std::to_chars(first, last, static_cast<double>(value), format, precision);
}

// Supply the out-of-line hash when the SDK expects it. Older headers hash inline.
#if defined(_LIBCPP_AVAILABILITY_HAS_HASH_MEMORY) && _LIBCPP_AVAILABILITY_HAS_HASH_MEMORY
// Returns the hash libc++ gives `size` bytes at `data`, with the library's own hash function.
size_t std::__hash_memory(__attribute__((noescape)) const void* data, size_t size) noexcept {
    return std::__murmur2_or_cityhash<size_t>()(data, size);
}
#endif

// Prints a failed library check's message to stderr and aborts. Its noexcept follows the SDK's
// declaration, which is noexcept from Xcode 26 on.
void std::__libcpp_verbose_abort(const char* format, ...) noexcept(
    noexcept(std::__libcpp_verbose_abort("%s", ""))
) {
    // The message is printf-style, with the arguments after `format`.
    va_list args;

    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
    std::abort();
}
