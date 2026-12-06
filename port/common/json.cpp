// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The JSON reader (json.h): one recursive-descent pass over the whole text, which stops at the
// first error and says what it found and where.

#include "common/json.h"

#include <cstdlib>
#include <format>
#include <fstream>
#include <sstream>

namespace openrac::json {

namespace {

// Returns the one shared null, which a lookup that finds nothing returns by reference.
const Value& null_value() {
    static const Value value;

    return value;
}

}  // namespace

const std::string& Value::string() const {
    static const std::string empty;

    return m_type == Type::String ? m_string : empty;
}

const std::vector<Value>& Value::items() const {
    static const std::vector<Value> empty;

    return m_type == Type::Array ? m_items : empty;
}

const std::map<std::string, Value, std::less<>>& Value::members() const {
    static const std::map<std::string, Value, std::less<>> empty;

    return m_type == Type::Object ? m_members : empty;
}

const Value& Value::operator[](std::string_view key) const {
    // Only an object has members.
    if (m_type != Type::Object) {
        return null_value();
    }

    auto it = m_members.find(key);
    // A key the object does not hold reads as null.
    return it != m_members.end() ? it->second : null_value();
}

const Value& Value::operator[](std::size_t index) const {
    // A lookup past the end, or into what is not an array, reads as null.
    if (m_type != Type::Array || index >= m_items.size()) {
        return null_value();
    }

    return m_items[index];
}

// One pass over a document's text: reads a value at a time from `m_at` and keeps the first error.
//
// Lives for one parse() call. `m_text` points at the caller's text, which outlives it.
class Parser {
public:
    // Makes a parser over `text`; `duplicates` says what a repeated key does.
    explicit Parser(std::string_view text, DuplicateKeys duplicates)
        : m_duplicates(duplicates),
          m_text(text) {}

    // Reads the whole text as one value into `out`, with nothing but space after it. False on any
    // error: `error` then says what and at which byte offset.
    bool document(Value& out, std::string& error) {
        // The error is the first one found, kept by fail().
        if (!value(out, 0)) {
            error = m_error;
            return false;
        }

        skip_space();

        // Anything but space after the value makes the text more than one document.
        if (m_at != m_text.size()) {
            error = std::format("unexpected text at offset {}", m_at);
            return false;
        }

        return true;
    }

private:
    // How deep a value may sit inside the top one: each level is one more call of value(), so a
    // limit keeps deep nesting from running out the stack.
    static constexpr int kMaxDepth = 64;

    // Stores `what`, with the offset reached, as the error, and returns false for the caller to
    // pass up.
    bool fail(std::string_view what) {
        m_error = std::format("{} at offset {}", what, m_at);
        return false;
    }

    // Moves past white space, which in JSON is these four characters only.
    void skip_space() {
        // Stop at the end of the text or at the first character that is not white space.
        while (m_at < m_text.size()
               && (m_text[m_at] == ' ' || m_text[m_at] == '\n' || m_text[m_at] == '\r'
                   || m_text[m_at] == '\t')) {
            ++m_at;
        }
    }

    // Reads `word` (true, false or null) at the offset; false when the text there is not that word.
    bool literal(std::string_view word) {
        // The word must be there whole.
        if (m_text.substr(m_at, word.size()) != word) {
            return fail("unknown literal");
        }

        m_at += word.size();

        return true;
    }

    // Reads one value of any kind into `out`; `depth` is how far it sits inside the top value.
    bool value(Value& out, int depth) {
        // Too deep a nesting is refused before it is read.
        if (depth > kMaxDepth) {
            return fail("nesting too deep");
        }

        skip_space();

        // The text ended where a value should start.
        if (m_at >= m_text.size()) {
            return fail("unexpected end");
        }

        // The first character says which kind of value follows.
        const char c = m_text[m_at];

        // An object, its members read one level deeper.
        if (c == '{') {
            return object(out, depth);
        }

        // An array, its items read one level deeper.
        if (c == '[') {
            return array(out, depth);
        }

        // A string; its text is decoded into the value.
        if (c == '"') {
            out.m_type = Value::Type::String;
            return string(out.m_string);
        }

        // `true`, checked whole by literal().
        if (c == 't') {
            out.m_type = Value::Type::Bool;
            out.m_bool = true;
            return literal("true");
        }

        // `false`, checked whole by literal().
        if (c == 'f') {
            out.m_type = Value::Type::Bool;
            out.m_bool = false;
            return literal("false");
        }

        // `null`, checked whole by literal().
        if (c == 'n') {
            out.m_type = Value::Type::Null;
            return literal("null");
        }

        // Anything else must be a number; number() says when it is not.
        return number(out);
    }

    // Reads a number into `out`: takes every character a number may hold, then strtod must read all
    // of them.
    bool number(Value& out) {
        const std::size_t start = m_at;

        // Take the characters a number may hold; strtod checks their order below.
        while (m_at < m_text.size()) {
            const char c = m_text[m_at];

            // Digits, signs, the point and the exponent mark may be part of a number; anything else
            // ends it.
            if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e'
                || c == 'E') {
                ++m_at;
            } else {
                break;
            }
        }

        // strtod rather than from_chars: older C++ libraries (macOS's)
        // lack the floating-point from_chars. The program never changes the
        // C locale, so the decimal point is '.'.
        const std::string text(m_text.substr(start, m_at - start));
        char* end = nullptr;  // NOLINT(misc-const-correctness): strtod takes a char**
        const double v = std::strtod(text.c_str(), &end);

        // Nothing taken, or strtod stopped short: not a number, and the error points at its start.
        if (text.empty() || end != text.c_str() + text.size()) {
            m_at = start;
            return fail("invalid number");
        }

        out.m_type = Value::Type::Number;
        out.m_number = v;

        return true;
    }

    // Appends `code`, a Unicode code point, to `s` as UTF-8.
    static void append_utf8(std::string& s, std::uint32_t code) {
        // UTF-8 takes one byte below 0x80, two below 0x800, three below 0x10000 and four above. The
        // lead byte's high bits give the length; each byte after it carries six bits under 0x80.
        if (code < 0x80) {
            s += static_cast<char>(code);
        } else if (code < 0x800) {
            s += static_cast<char>(0xC0 | (code >> 6));
            s += static_cast<char>(0x80 | (code & 0x3F));
        } else if (code < 0x10000) {
            s += static_cast<char>(0xE0 | (code >> 12));
            s += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (code & 0x3F));
        } else {
            s += static_cast<char>(0xF0 | (code >> 18));
            s += static_cast<char>(0x80 | ((code >> 12) & 0x3F));
            s += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
            s += static_cast<char>(0x80 | (code & 0x3F));
        }
    }

    // Reads the four hex digits of a `\u` escape into `code`.
    bool hex4(std::uint32_t& code) {
        // The escape needs four characters after the `\u`.
        if (m_at + 4 > m_text.size()) {
            return fail("short \\u escape");
        }

        code = 0;

        // Each digit adds four bits, the first digit highest.
        for (int i = 0; i < 4; ++i) {
            const char c = m_text[m_at++];

            code <<= 4;

            // A digit is 0-9, a-f or A-F (a-f stand for 10 to 15); anything else ends the escape as
            // an error.
            if (c >= '0' && c <= '9') {
                code |= static_cast<std::uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                code |= static_cast<std::uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                code |= static_cast<std::uint32_t>(c - 'A' + 10);
            } else {
                return fail("invalid \\u escape");
            }
        }

        return true;
    }

    // Reads the `\u` escape after its `u`, with a second one when the first is a high surrogate,
    // and appends the code point to `out`. False on bad hex digits, with the error set.
    bool unicode_escape(std::string& out) {
        std::uint32_t code = 0;

        // hex4 has set the error.
        if (!hex4(code)) {
            return false;
        }

        // A high surrogate followed by another `\u` escape: the two halves make one code point
        // above 0xFFFF.
        if (code >= 0xD800 && code < 0xDC00 && m_text.substr(m_at, 2) == "\\u") {
            m_at += 2;
            std::uint32_t low = 0;

            // hex4 has set the error.
            if (!hex4(low)) {
                return false;
            }

            // Ten bits from each half, added to 0x10000.
            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
        }

        append_utf8(out, code);

        return true;
    }

    // Reads the escape after a backslash, which the caller has checked is there, and appends what
    // it stands for to `out`. False on an escape JSON does not have, with the error set.
    bool escape(std::string& out) {
        const char e = m_text[m_at++];

        // The character after the backslash says which escape it is; JSON has these eight.
        switch (e) {
            // These three stand for themselves.
            case '"':
            case '\\':
            case '/':
                out += e;
                return true;
            case 'b':  // backspace
                out += '\b';
                return true;
            case 'f':  // form feed
                out += '\f';
                return true;
            case 'n':  // line feed
                out += '\n';
                return true;
            case 'r':  // carriage return
                out += '\r';
                return true;
            case 't':  // tab
                out += '\t';
                return true;
            // Four hex digits of a UTF-16 unit.
            case 'u':
                return unicode_escape(out);
            // Any other escape is not JSON.
            default:
                return fail("invalid escape");
        }
    }

    // Reads a string, from its opening quote, into `out`, decoding its escapes.
    bool string(std::string& out) {
        ++m_at;  // the opening quote

        // The loop ends at the closing quote, or at the end of the text, which leaves the string
        // unterminated.
        while (m_at < m_text.size()) {
            const char c = m_text[m_at++];

            // The closing quote ends the string.
            if (c == '"') {
                return true;
            }

            // A plain character is kept as it is.
            if (c != '\\') {
                out += c;
                continue;
            }

            // A backslash at the end of the text has no escape after it.
            if (m_at >= m_text.size()) {
                break;
            }

            // escape() has set the error.
            if (!escape(out)) {
                return false;
            }
        }

        return fail("unterminated string");
    }

    // Takes `c` when it is the next character of the text; returns whether it was.
    bool take(char c) {
        // Anything else, or the end of the text, is left for the caller.
        if (m_at >= m_text.size() || m_text[m_at] != c) {
            return false;
        }

        ++m_at;

        return true;
    }

    // Reads an array, from its `[`, into `out`; its items sit at `depth` + 1.
    bool array(Value& out, int depth) {
        // Past the `[`, an empty array may close at once.
        ++m_at;
        out.m_type = Value::Type::Array;
        skip_space();

        // `[]` is an empty array.
        if (m_at < m_text.size() && m_text[m_at] == ']') {
            ++m_at;
            return true;
        }

        // One item each turn; the loop ends at the `]` or at the first error.
        while (true) {
            out.m_items.emplace_back();

            // value() has set the error.
            if (!value(out.m_items.back(), depth + 1)) {
                return false;
            }

            skip_space();

            // A comma means another item follows.
            if (take(',')) {
                continue;
            }

            // `]` closes the array.
            if (take(']')) {
                return true;
            }

            return fail("expected , or ]");
        }
    }

    // Reads one member of an object, its key, `:` and value, into `out`; the value sits at
    // `depth` + 1. False on any error, with the error set.
    bool member(Value& out, int depth) {
        skip_space();

        // Every member starts with its key, a string.
        if (m_at >= m_text.size() || m_text[m_at] != '"') {
            return fail("expected a key");
        }

        std::string key;

        // string() has set the error.
        if (!string(key)) {
            return false;
        }

        skip_space();

        // A colon separates the key from its value.
        if (m_at >= m_text.size() || m_text[m_at] != ':') {
            return fail("expected :");
        }

        ++m_at;
        Value item;

        // value() has set the error.
        if (!value(item, depth + 1)) {
            return false;
        }

        // Catalogs read with DuplicateKeys::Reject refuse a repeated key before it can replace
        // the first one.
        if (m_duplicates == DuplicateKeys::Reject && out.m_members.contains(key)) {
            return fail("duplicate object key");
        }

        out.m_members.insert_or_assign(std::move(key), std::move(item));

        return true;
    }

    // Reads an object, from its `{`, into `out`; its members' values sit at `depth` + 1.
    bool object(Value& out, int depth) {
        // Past the `{`, an empty object may close at once.
        ++m_at;
        out.m_type = Value::Type::Object;
        skip_space();

        // `{}` is an empty object.
        if (m_at < m_text.size() && m_text[m_at] == '}') {
            ++m_at;
            return true;
        }

        // One member each turn; the loop ends at the `}` or at the first error.
        while (true) {
            // member() has set the error.
            if (!member(out, depth)) {
                return false;
            }

            skip_space();

            // A comma means another member follows.
            if (take(',')) {
                continue;
            }

            // `}` closes the object.
            if (take('}')) {
                return true;
            }

            return fail("expected , or }");
        }
    }

    DuplicateKeys m_duplicates;  // Explicit reader policy, fixed for the whole document.
    std::string_view m_text;     // The caller's text, which it owns.
    std::size_t m_at = 0;        // The byte offset read next.
    std::string m_error;         // The first error, with its offset.
};

bool parse(std::string_view text, Value& out, std::string& error, DuplicateKeys duplicates) {
    // Start from a null, so nothing of an earlier value is left in `out`.
    out = Value{};
    return Parser(text, duplicates).document(out, error);
}

bool parse_file(const std::string& path, Value& out, std::string& error) {
    const std::ifstream file(path, std::ios::binary);

    // A file that cannot be opened has no text to parse.
    if (!file) {
        error = std::format("cannot read {}", path);
        return false;
    }

    // Read the whole file, then parse it as text.
    std::ostringstream text;

    text << file.rdbuf();

    // The parse error is given the file's name in front.
    if (!parse(text.str(), out, error)) {
        error = std::format("{}: {}", path, error);
        return false;
    }

    return true;
}

}  // namespace openrac::json
