// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The JSON reader (common/json.h): every kind of value, every string escape and `\u` form, objects
// under both duplicate-key policies, and the error text with its offset for each way a document can
// be wrong, parse_file's included.
//
// Characterisation tests: they pin today's behaviour before json.cpp's string and object readers are
// split, so the refactor can be shown to change nothing. Expected values come from the JSON grammar
// and from json.cpp's code; the few that JSON leaves open (a lone or broken surrogate, a raw control
// character) are what today's code returns.

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "check.h"
#include "common/json.h"

namespace {

namespace json = openrac::json;

// Returns the string `text` (one JSON string, quotes included) decodes to, or "<fail>" when it does
// not parse.
std::string decoded(std::string_view text) {
    json::Value v;
    std::string error;

    // A string that does not parse gives a marker no test expects as text.
    if (!json::parse(text, v, error) || !v.is_string()) {
        return "<fail>";
    }

    return v.string();
}

// Returns the error parsing `text` gives under `duplicates`, or "<parsed>" when it parses.
std::string error_of(
    std::string_view text, json::DuplicateKeys duplicates = json::DuplicateKeys::LastWins
) {
    json::Value v;
    std::string error;

    // A document that parses has no error to give.
    if (json::parse(text, v, error, duplicates)) {
        return "<parsed>";
    }

    return error;
}

// Every one of JSON's six kinds parses to its type and value, with white space around it.
void test_every_kind_of_value_parses() {
    json::Value v;
    std::string error;

    CHECK(json::parse(" \t\r\nnull ", v, error) && v.is_null());
    CHECK(json::parse("true", v, error) && v.type() == json::Value::Type::Bool && v.boolean());
    CHECK(json::parse("false", v, error) && !v.boolean(true));
    CHECK(json::parse("-1.5e2", v, error) && v.is_number() && v.number() == -150.0);
    CHECK(json::parse("1E+3", v, error) && v.number() == 1'000.0);
    CHECK(json::parse("\"hi\"", v, error) && v.is_string() && v.string() == "hi");
    CHECK(json::parse("[1, \"a\", [], {}]", v, error) && v.is_array() && v.items().size() == 4);
    CHECK(v[0].number() == 1.0 && v[1].string() == "a" && v[2].is_array() && v[3].is_object());
    CHECK(json::parse("{\"a\": 1}", v, error) && v.is_object() && v["a"].number() == 1.0);
}

// A lookup of the wrong type, or of what is absent, reads as null or the fallback.
void test_wrong_type_reads_as_fallback() {
    json::Value v;
    std::string error;

    CHECK(json::parse("{\"a\": [7]}", v, error));
    CHECK(v["b"].is_null() && v[0].is_null() && v["a"][1].is_null() && v["a"]["x"].is_null());
    CHECK(v["a"][0].number() == 7.0 && v["a"].number(3.0) == 3.0 && !v["a"].boolean());
    CHECK(v.string().empty() && v.items().empty() && v["a"].members().empty());
    // A second parse starts from a null: nothing of the first value is left.
    CHECK(json::parse("2", v, error) && v.members().empty() && v.number() == 2.0);
}

// Each of JSON's eight escapes decodes to its character.
void test_string_escapes_decode() {
    CHECK(decoded(R"("\" \\ \/ \b \f \n \r \t")") == "\" \\ / \b \f \n \r \t");
    CHECK(decoded(R"("")") == "");
    CHECK(decoded(R"("a\"b")") == "a\"b");
}

// A `\u` escape becomes UTF-8 of one to three bytes, and a surrogate pair one of four.
void test_unicode_escapes_decode_to_utf8() {
    CHECK(decoded(R"("\u0041")") == "A");
    CHECK(decoded(R"("\u00e9\u00E9")") == "\xC3\xA9\xC3\xA9");
    CHECK(decoded(R"("\u07FF")") == "\xDF\xBF");
    CHECK(decoded(R"("\u20AC")") == "\xE2\x82\xAC");
    CHECK(decoded(R"("\uFFFF")") == "\xEF\xBF\xBF");
    // U+1F600: 0x10000 + (0x3D << 10) + 0x200.
    CHECK(decoded(R"("\uD83D\uDE00")") == "\xF0\x9F\x98\x80");
    CHECK(decoded(R"("\udbff\udfff")") == "\xF4\x8F\xBF\xBF");
}

// Today's handling of broken surrogates: none is refused, each is encoded as it falls.
void test_bad_surrogates_are_kept() {
    // A lone high or low surrogate is written as a three-byte sequence of its own.
    CHECK(decoded(R"("\uD83D")") == "\xED\xA0\xBD");
    CHECK(decoded(R"("\uD83Dx")") == "\xED\xA0\xBDx");
    CHECK(decoded(R"("\uDC00")") == "\xED\xB0\x80");
    // A high surrogate before a `\u` that is no low one: 0x10000 + (0x3D << 10) + 0x41 - 0xDC00
    // wraps to 0x11841, written in four bytes.
    CHECK(decoded(R"("\uD83D\u0041")") == "\xF0\x91\xA1\x81");
    // A high surrogate before a `\` that is not `\u` takes no second half.
    CHECK(decoded(R"("\uD83D\n")") == "\xED\xA0\xBD\n");
}

// Control characters and bytes above 0x7F inside a string are kept as they are.
void test_raw_bytes_are_kept() {
    CHECK(decoded("\"a\nb\tc\x01\"") == "a\nb\tc\x01");
    CHECK(decoded("\"\xC3\xA9\"") == "\xC3\xA9");
    CHECK(decoded(std::string_view("\"a\0b\"", 5)) == std::string("a\0b", 3));
}

// Each way a string can be wrong fails with its message, at the offset reached.
void test_string_errors() {
    CHECK(error_of(R"("abc)") == "unterminated string at offset 4");
    CHECK(error_of(R"(")") == "unterminated string at offset 1");
    // A backslash as the text's last byte leaves the string unterminated.
    CHECK(error_of(R"("ab\)") == "unterminated string at offset 4");
    CHECK(error_of(R"("\x")") == "invalid escape at offset 3");
    CHECK(error_of(R"("\u12")") == "short \\u escape at offset 3");
    CHECK(error_of(R"("\u12)") == "short \\u escape at offset 3");
    CHECK(error_of(R"("\u12G4")") == "invalid \\u escape at offset 6");
    // The low half of a pair is checked as the high one is.
    CHECK(error_of(R"("\uD83D\uDE")") == "short \\u escape at offset 9");
    CHECK(error_of(R"("\uD83D\uDEZ0")") == "invalid \\u escape at offset 12");
}

// Empty and nested objects parse, with white space anywhere between their tokens.
void test_objects_parse() {
    json::Value v;
    std::string error;

    CHECK(json::parse("{}", v, error) && v.is_object() && v.members().empty());
    CHECK(json::parse("{ \n }", v, error) && v.is_object() && v.members().empty());
    CHECK(json::parse(" { \"a\" : { \"b\" : [ 1 , { } ] } , \"c\" : null } ", v, error));
    CHECK(v.members().size() == 2 && v["a"]["b"][0].number() == 1.0 && v["a"]["b"][1].is_object());
    CHECK(v["c"].is_null() && v.members().contains("c"));
    // A key holds whatever its string decodes to, escapes and the empty key too.
    CHECK(json::parse(R"({"\u0041\n": 1, "": 2})", v, error));
    CHECK(v["A\n"].number() == 1.0 && v[""].number() == 2.0);
}

// Of a repeated key the last value wins by default; DuplicateKeys::Reject refuses it.
void test_duplicate_keys() {
    json::Value v;
    std::string error;

    CHECK(json::parse(R"({"a": 1, "a": 2})", v, error) && v["a"].number() == 2.0);
    CHECK(v.members().size() == 1);
    CHECK(
        json::parse(R"({"a": 1, "a": 2})", v, error, json::DuplicateKeys::LastWins)
        && v["a"].number() == 2.0
    );
    // The error points past the repeated key's value.
    CHECK(
        error_of(R"({"a": 1, "a": 2})", json::DuplicateKeys::Reject)
        == "duplicate object key at offset 15"
    );
    CHECK(
        error_of(R"({"a": {"b": 1, "b": 2}})", json::DuplicateKeys::Reject)
        == "duplicate object key at offset 21"
    );
    // The same key in different objects is no repeat.
    CHECK(
        json::parse(R"({"a": {"a": 1}, "b": {"a": 2}})", v, error, json::DuplicateKeys::Reject)
        && v["b"]["a"].number() == 2.0
    );
}

// Each way an object can be wrong fails with its message, at the offset reached.
void test_object_errors() {
    CHECK(error_of("{") == "expected a key at offset 1");
    CHECK(error_of("{1: 2}") == "expected a key at offset 1");
    CHECK(error_of(R"({"a": 1,})") == "expected a key at offset 8");
    CHECK(error_of(R"({"a" 1})") == "expected : at offset 5");
    CHECK(error_of(R"({"a")") == "expected : at offset 4");
    CHECK(error_of(R"({"a": 1 "b": 2})") == "expected , or } at offset 8");
    CHECK(error_of(R"({"a": 1)") == "expected , or } at offset 7");
    CHECK(error_of(R"({"a":)") == "unexpected end at offset 5");
    CHECK(error_of(R"({"a": tru})") == "unknown literal at offset 6");
    // A key's own error comes from the string reader.
    CHECK(error_of(R"({"a)") == "unterminated string at offset 3");
    CHECK(error_of(R"({"\q": 1})") == "invalid escape at offset 4");
}

// Arrays, literals, numbers and the document as a whole fail with their messages.
void test_other_errors() {
    CHECK(error_of("") == "unexpected end at offset 0");
    CHECK(error_of("  ") == "unexpected end at offset 2");
    CHECK(error_of("nul") == "unknown literal at offset 0");
    CHECK(error_of("fals") == "unknown literal at offset 0");
    CHECK(error_of("x") == "invalid number at offset 0");
    CHECK(error_of("[1, -]") == "invalid number at offset 4");
    CHECK(error_of("1.2.3") == "invalid number at offset 0");
    CHECK(error_of("[1 2]") == "expected , or ] at offset 3");
    CHECK(error_of("[1,]") == "invalid number at offset 3");
    CHECK(error_of("[") == "unexpected end at offset 1");
    CHECK(error_of("1 2") == "unexpected text at offset 2");
    CHECK(error_of("{} x") == "unexpected text at offset 3");
}

// A value 64 levels inside the top one is read; one 65 levels in is refused.
void test_nesting_limit() {
    const std::string ok = std::string(65, '[') + std::string(65, ']');
    const std::string deep = std::string(66, '[') + std::string(66, ']');

    CHECK(error_of(ok) == "<parsed>");
    CHECK(error_of(deep) == "nesting too deep at offset 65");
}

// parse_file names a file it cannot read, and puts the file's name before a parse error.
void test_parse_file() {
    json::Value v;
    std::string error;
    const std::filesystem::path dir = std::filesystem::temp_directory_path();
    const std::string missing = (dir / "openrac_json_test_missing.json").string();

    std::filesystem::remove(missing);
    CHECK(!json::parse_file(missing, v, error) && error == "cannot read " + missing);
    const std::string path = (dir / "openrac_json_test.json").string();

    std::ofstream(path, std::ios::binary) << "{\"a\": [1, 2]}";
    CHECK(json::parse_file(path, v, error) && v["a"][1].number() == 2.0);
    std::ofstream(path, std::ios::binary) << "{\"a\": }";
    CHECK(!json::parse_file(path, v, error) && error == path + ": invalid number at offset 6");
    std::filesystem::remove(path);
}

}  // namespace

int main() {
    test_every_kind_of_value_parses();
    test_wrong_type_reads_as_fallback();
    test_string_escapes_decode();
    test_unicode_escapes_decode_to_utf8();
    test_bad_surrogates_are_kept();
    test_raw_bytes_are_kept();
    test_string_errors();
    test_objects_parse();
    test_duplicate_keys();
    test_object_errors();
    test_other_errors();
    test_nesting_limit();
    test_parse_file();

    return openrac::test::result();
}
