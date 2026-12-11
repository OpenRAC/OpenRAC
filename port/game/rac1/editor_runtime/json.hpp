// SPDX-License-Identifier: MIT
// Copyright (c) 2026 the OpenRAC contributors
//
// A small JSON reader for .cutscene files: enough for what the editor writes, no dependencies.
#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <locale>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#include <version>

namespace cutscene::json {

// A number already checked against JSON's grammar, as std::from_chars reads it. libc++ (macOS,
// Linux, Android) has no from_chars for double, so there a stream in the "C" locale reads it;
// one too big or too small for a double fails there and is out of range.
inline std::from_chars_result to_double(const char* first, const char* last, double& d) {
#if !defined(__cpp_lib_to_chars)
    std::istringstream in(std::string(first, last));

    in.imbue(std::locale::classic());
    in >> d;

    // A number past a double's range fails the stream; it is reported as from_chars reports it.
    if (in.fail()) {
        return {last, std::errc::result_out_of_range};
    }

    return {in.eof() ? last : first + static_cast<std::ptrdiff_t>(in.tellg()), std::errc()};
#else
    return std::from_chars(first, last, d);
#endif
}

// One JSON value. A missing key reads as null, so lookups chain without checks.
class Value {
public:
    // What a value holds.
    enum class Kind {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object
    };

    // Returns what the value holds.
    [[nodiscard]] Kind kind() const { return m_kind; }

    // True for null, which is also what a missing key or index reads as.
    [[nodiscard]] bool is_null() const { return m_kind == Kind::Null; }

    // True for a number.
    [[nodiscard]] bool is_number() const { return m_kind == Kind::Number; }

    // True for a string.
    [[nodiscard]] bool is_string() const { return m_kind == Kind::String; }

    // True for an array.
    [[nodiscard]] bool is_array() const { return m_kind == Kind::Array; }

    // True for an object.
    [[nodiscard]] bool is_object() const { return m_kind == Kind::Object; }

    // True for true or false.
    [[nodiscard]] bool is_bool() const { return m_kind == Kind::Bool; }

    // Returns the number, or `fallback` when the value is not one.
    [[nodiscard]] double number(double fallback = 0.0) const {
        return m_kind == Kind::Number ? m_number : fallback;
    }

    // The number towards zero, held to int's range (a non-number, or NaN, is the fallback).
    [[nodiscard]] int integer(int fallback = 0) const {
        // A value that is not a number, or is NaN, has no integer to give.
        if (m_kind != Kind::Number || std::isnan(m_number)) {
            return fallback;
        }

        // Past int's top (2^31 - 1) the cast is undefined, so the value is held there.
        if (m_number >= 2147483647.0) {
            return 2147483647;
        }

        // Past int's bottom (-2^31) it is held there too.
        if (m_number <= -2147483648.0) {
            return -2147483647 - 1;
        }

        return static_cast<int>(m_number);
    }

    // A time or a length in ticks: integer() held to about three days of ticks either way, so
    // sums and differences of two of them never overflow.
    static constexpr int kMaxTick = 1 << 24;

    // Returns integer() held to kMaxTick either way, so tick sums stay inside int.
    [[nodiscard]] int tick(int fallback = 0) const {
        const int v = integer(fallback);

        return std::clamp(v, -kMaxTick, kMaxTick);
    }

    // Returns the bool, or `fallback` when the value is not one.
    [[nodiscard]] bool boolean(bool fallback = false) const {
        return m_kind == Kind::Bool ? m_bool : fallback;
    }

    // Returns the string; empty when the value is not a string.
    [[nodiscard]] const std::string& string() const { return m_string; }

    // Returns the string, or `fallback` when the value is not one.
    [[nodiscard]] std::string string_or(const std::string& fallback) const {
        return m_kind == Kind::String ? m_string : fallback;
    }

    // Returns an array's items; empty for any other kind.
    [[nodiscard]] const std::vector<Value>& items() const { return m_items; }

    // Returns an array's item count; 0 for any other kind.
    [[nodiscard]] std::size_t size() const { return m_items.size(); }

    // Returns item `i`, or null past the end.
    const Value& operator[](std::size_t i) const {
        return i < m_items.size() ? m_items[i] : null();
    }

    // Returns item `i`, or null for a negative index or one past the end.
    const Value& operator[](int i) const {
        return i >= 0 ? (*this)[static_cast<std::size_t>(i)] : null();
    }

    // Returns an object's members; empty for any other kind.
    [[nodiscard]] const std::map<std::string, Value>& members() const { return m_members; }

    // True when an object has the member `key`.
    [[nodiscard]] bool has(const std::string& key) const { return m_members.count(key) != 0; }

    // Returns the member `key`, or null when it is missing.
    const Value& operator[](const std::string& key) const {
        auto it = m_members.find(key);
        return it == m_members.end() ? null() : it->second;
    }

    // The same, for a literal key.
    const Value& operator[](const char* key) const { return (*this)[std::string(key)]; }

    // Returns the one null value that missing items and members refer to.
    const static Value& null() {
        const static Value v;

        return v;
    }

    // Reads `text`; on a mistake returns null and sets `error`.
    static Value parse(std::string_view text, std::string& error) {
        Reader r{text, 0, error};
        const Value v = r.value(0);

        r.space();

        // Anything but space after the value makes the whole text a mistake.
        if (error.empty() && r.pos != text.size()) {
            r.fail("text after the value");
        }

        return error.empty() ? v : Value();
    }

private:
    // The parser's cursor over the text: the first mistake it meets goes into `error`.
    struct Reader {
        std::string_view text;  // The whole text being read.
        std::size_t pos;        // The byte read next.
        std::string& error;     // The first mistake; empty while there is none.

        // Records `what` and the byte it happened at, keeping only the first mistake.
        void fail(const char* what) {
            // The first mistake is the one that explains the rest.
            if (error.empty()) {
                error = std::string(what) + " at byte " + std::to_string(pos);
            }
        }

        // Skips white space and `//` comments up to the next token.
        void space() {
            // Stops at the first byte that is neither space nor a comment.
            while (pos < text.size()) {
                const char c = text[pos];

                // JSON's four white space bytes.
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                    ++pos;
                } else if (c == '/' && pos + 1 < text.size() && text[pos + 1] == '/') {
                    // Comments are not JSON, but the format's examples use them: skip them.
                    while (pos < text.size() && text[pos] != '\n') {
                        ++pos;
                    }
                } else {
                    break;
                }
            }
        }

        // Skips space, then takes `c` when it is next. False, with nothing taken, when it is not.
        bool take(char c) {
            space();

            // Only the expected byte is taken; anything else stays for the caller's error.
            if (pos < text.size() && text[pos] == c) {
                ++pos;
                return true;
            }

            return false;
        }

        // Appends code point `cp` to `out` in UTF-8: one to four bytes, by its size.
        static void utf8(std::string& out, std::uint32_t cp) {
            // UTF-8 needs one byte below 0x80, two below 0x800, three below 0x10000, else four.
            if (cp < 0x80) {
                out += static_cast<char>(cp);
            } else if (cp < 0x800) {
                out += static_cast<char>(0xC0 | (cp >> 6));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                out += static_cast<char>(0xE0 | (cp >> 12));
                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            } else {
                out += static_cast<char>(0xF0 | (cp >> 18));
                out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
                out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                out += static_cast<char>(0x80 | (cp & 0x3F));
            }
        }

        // Returns the value of the hex digit `c`, or -1 when it is not one.
        static int hex_digit(char c) {
            // A decimal digit.
            if (c >= '0' && c <= '9') {
                return c - '0';
            }

            // A lower-case letter digit.
            if (c >= 'a' && c <= 'f') {
                return c - 'a' + 10;
            }

            // An upper-case letter digit.
            if (c >= 'A' && c <= 'F') {
                return c - 'A' + 10;
            }

            return -1;
        }

        // Reads the four hex digits of a `\u` escape. A bad digit fails and gives U+FFFD, the
        // replacement character.
        std::uint32_t hex4() {
            std::uint32_t cp = 0;

            // Exactly four digits follow `\u`.
            for (int i = 0; i < 4; ++i, ++pos) {
                const char c = pos < text.size() ? text[pos] : '\0';

                const int d = hex_digit(c);

                // Anything but a hex digit ends the escape as a mistake.
                if (d < 0) {
                    fail("a bad \\u escape");
                    return 0xFFFD;
                }

                cp = cp * 16 + static_cast<std::uint32_t>(d);
            }

            return cp;
        }

        // Appends what the escaped byte `c` (the one after a backslash) stands for to `out`.
        void escape(char c, std::string& out) {
            // The escapes JSON names; any other escaped byte (`"`, `\\`, `/`) is itself.
            switch (c) {
                case 'n':
                    out += '\n';
                    break;
                case 't':
                    out += '\t';
                    break;
                case 'r':
                    out += '\r';
                    break;
                case 'b':
                    out += '\b';
                    break;
                case 'f':
                    out += '\f';
                    break;
                case 'u':
                    unicode_escape(out);
                    break;
                default:
                    out += c;
                    break;
            }
        }

        // Reads the digits of a `\u` escape (and of a second one that completes a surrogate pair)
        // and appends their code point to `out`; half a pair becomes U+FFFD.
        void unicode_escape(std::string& out) {
            std::uint32_t cp = hex4();

            // A high surrogate followed by another `\u` may be half of a pair.
            if (cp >= 0xD800 && cp < 0xDC00 && pos + 1 < text.size() && text[pos] == '\\'
                && text[pos + 1] == 'u') {
                pos += 2;
                const std::uint32_t low = hex4();

                // A low surrogate completes the pair into one code point above 0xFFFF.
                if (low >= 0xDC00 && low < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                } else {
                    // Not the second half: the first is lost, the second kept.
                    utf8(out, 0xFFFD);
                    cp = low >= 0xD800 && low < 0xE000 ? 0xFFFD : low;
                }
            } else if (cp >= 0xD800 && cp < 0xE000) {
                cp = 0xFFFD;  // half of a pair
            }

            utf8(out, cp);
        }

        // Reads a string from its opening quote to its closing one, escapes decoded. A string with
        // no end fails.
        std::string str() {
            std::string out;

            ++pos;  // the opening quote

            // The string ends at the first unescaped quote or at the end of the text.
            while (pos < text.size() && text[pos] != '"') {
                char c = text[pos++];

                // A plain byte is copied as it is.
                if (c != '\\') {
                    out += c;
                    continue;
                }

                // A backslash at the end of the text escapes nothing; the missing end is reported.
                if (pos >= text.size()) {
                    break;
                }

                c = text[pos++];
                escape(c, out);
            }

            // Running out of text before the closing quote is a mistake.
            if (pos >= text.size()) {
                fail("a string without its end");
            } else {
                ++pos;
            }

            return out;
        }

        // Reads an object, from its opening brace, into `v`; a mistake inside sets `error`.
        void object(Value& v, int depth) {
            ++pos;
            v.m_kind = Kind::Object;

            // An empty object.
            if (take('}')) {
                return;
            }

            // Members follow until no comma separates them.
            do {
                space();

                // A member starts with its quoted key.
                if (pos >= text.size() || text[pos] != '"') {
                    fail("a key");
                    return;
                }

                const std::string key = str();

                // A colon separates the key from its value.
                if (!take(':')) {
                    fail("':'");
                    return;
                }

                v.m_members[key] = value(depth + 1);

                // A mistake inside the member's value ends the object here.
                if (!error.empty()) {
                    return;
                }
            } while (take(','));

            // The members end with the closing brace.
            if (!take('}')) {
                fail("'}'");
            }
        }

        // Reads an array, from its opening bracket, into `v`; a mistake inside sets `error`.
        void array(Value& v, int depth) {
            ++pos;
            v.m_kind = Kind::Array;

            // An empty array.
            if (take(']')) {
                return;
            }

            // Items follow until no comma separates them.
            do {
                v.m_items.push_back(value(depth + 1));

                // A mistake inside an item ends the array here.
                if (!error.empty()) {
                    return;
                }
            } while (take(','));

            // The items end with the closing bracket.
            if (!take(']')) {
                fail("']'");
            }
        }

        // Takes a run of decimal digits; true when there was at least one.
        bool digits() {
            const std::size_t from = pos;

            // Stops at the first byte that is not a digit.
            while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
                ++pos;
            }

            return pos > from;
        }

        // Reads the text of a number from `begin` (sign, integer part, fraction, exponent) and sets
        // `int_start` to its integer part. False, with the mistake set, when it is not a number.
        bool number_syntax(std::size_t begin, std::size_t& int_start) {
            // A number may start with a minus sign, never a plus.
            if (pos < text.size() && text[pos] == '-') {
                ++pos;
            }

            int_start = pos;

            // The integer part needs a digit, and a leading zero only stands alone.
            if (!digits() || (text[int_start] == '0' && pos - int_start > 1)) {
                pos = begin;
                fail("a value");
                return false;
            }

            // A fraction is a dot and at least one digit.
            if (pos < text.size() && text[pos] == '.') {
                ++pos;

                // A dot with no digit after it is not a number.
                if (!digits()) {
                    fail("digits after '.'");
                    return false;
                }
            }

            // An exponent is `e` or `E`, an optional sign, and at least one digit.
            if (pos < text.size() && (text[pos] == 'e' || text[pos] == 'E')) {
                ++pos;

                // The exponent's sign is optional.
                if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) {
                    ++pos;
                }

                // An exponent with no digit is not a number.
                if (!digits()) {
                    fail("digits after 'e'");
                    return false;
                }
            }

            return true;
        }

        // Reads a number into `v`; a text that is not a number as JSON has it sets `error`.
        void number(Value& v) {
            // A number as JSON has it (no "+", "nan", hex or leading zeros), read the same in
            // every locale.
            const std::size_t begin = pos;

            std::size_t int_start = 0;

            // The text must be a number as JSON writes one before it is converted.
            if (!number_syntax(begin, int_start)) {
                return;
            }

            double d = 0;

            const auto [end, ec] = to_double(text.data() + begin, text.data() + pos, d);

            // Out of range is not a mistake in JSON: the value becomes zero or infinity.
            if (ec == std::errc::result_out_of_range) {
                // Past what a double holds: a tiny one is zero, a huge one infinite.
                const std::string_view num = text.substr(begin, pos - begin);
                const std::size_t e = num.find_first_of("eE");

                // A negative exponent means the number is too small; without one, too big.
                const bool tiny =
                    e != std::string_view::npos ? num[e + 1] == '-' : text[int_start] == '0';
                // A huge one keeps the number's sign.
                const double huge = num[0] == '-' ? -HUGE_VAL : HUGE_VAL;

                d = tiny ? 0.0 : huge;
            } else if (ec != std::errc() || end != text.data() + pos) {
                fail("a value");
                return;
            }

            v.m_kind = Kind::Number;
            v.m_number = d;
        }

        // Reads one value at nesting depth `depth`. On a mistake it sets `error` and returns what
        // it has read so far.
        Value value(int depth) {
            Value v;

            // Deeper than 64 levels is refused, so a hostile file cannot exhaust the stack.
            if (depth > 64) {
                fail("too deep");
                return v;
            }

            space();

            // Only space left where a value should start.
            if (pos >= text.size()) {
                fail("no value");
                return v;
            }

            const char c = text[pos];

            // The first byte decides the kind: object, array, string, literal or number.
            if (c == '{') {
                object(v, depth);
            } else if (c == '[') {
                array(v, depth);
            } else if (c == '"') {
                v.m_kind = Kind::String;
                v.m_string = str();
            } else if (text.substr(pos, 4) == "true") {
                pos += 4;
                v.m_kind = Kind::Bool;
                v.m_bool = true;
            } else if (text.substr(pos, 5) == "false") {
                pos += 5;
                v.m_kind = Kind::Bool;
            } else if (text.substr(pos, 4) == "null") {
                pos += 4;
            } else {
                number(v);
            }

            return v;
        }
    };

    Kind m_kind = Kind::Null;                // What the value holds.
    bool m_bool = false;                     // The value of a Bool.
    double m_number = 0.0;                   // The value of a Number.
    std::string m_string;                    // The value of a String.
    std::vector<Value> m_items;              // The items of an Array.
    std::map<std::string, Value> m_members;  // The members of an Object, by key.
};

}  // namespace cutscene::json
