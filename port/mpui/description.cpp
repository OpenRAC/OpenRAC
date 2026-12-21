// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The description's reader: description.h. Every object is read against the keys its schema
// allows, every string and count against its limit, and the first fault refuses the whole
// description, so a client never shows half of a server's screens.

#include "mpui/description.h"

#include <algorithm>
#include <format>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <utility>

#include "common/json.h"

namespace openrac::mpui {
namespace {

// The longest texts a description may carry, in bytes: a title fits the title line, a label a
// row, a text a short paragraph.
constexpr std::size_t MAX_TITLE = 40;
constexpr std::size_t MAX_LABEL = 32;
constexpr std::size_t MAX_TEXT = 512;
constexpr std::size_t MAX_NAME = 24;

// The most of each list a description may hold.
constexpr std::size_t MAX_SCREENS = 16;
constexpr std::size_t MAX_COLUMNS = 8;
constexpr std::size_t MAX_ITEMS = 24;
constexpr std::size_t MAX_CHOICES = 16;
constexpr std::size_t MAX_ANNOUNCEMENTS = 8;

// The most players a room may claim, and the most rows a table may show at once.
constexpr int MAX_PLAYERS = 24;
constexpr int MAX_ROWS = 32;

// The share of a table's width, in percent, that all its columns may take.
constexpr int FULL_WIDTH = 100;

// Why a description was refused, carried out of the readers below.
class Refused : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// Throws Refused with a message in the form of the log's (section 17.3).
[[noreturn]] void refuse(std::string message) {
    throw Refused(message);
}

// Refuses `object` (at `where`) when it is not an object or has a key outside `allowed`.
void check_keys(
    const json::Value& object,
    std::string_view where,
    std::initializer_list<std::string_view> allowed
) {
    // Every part of a description that has keys is an object.
    if (!object.is_object()) {
        refuse(std::format("{} is not an object", where));
    }

    // Every key is checked, so a typo is refused as well as a newer schema's key.
    for (const auto& [key, value] : object.members()) {
        // A key this schema does not know is a newer schema's, which this client cannot show.
        if (value.is_null() || std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
            refuse(std::format("{} has an unknown key {}", where, key));
        }
    }
}

// A C string must survive transport without a hidden tail or a font control.
bool valid_text(const json::Value& value, std::size_t limit) {
    if (!value.is_string() || value.string().size() > limit) {
        return false;
    }
    return std::none_of(value.string().begin(), value.string().end(), [](unsigned char c) {
        return c < 0x20 || c == 0x7F;
    });
}

// Returns the string `key` of `object`, refused when it is not a string or longer than `limit`.
// An absent key reads as empty unless it is `required`.
std::string read_text(
    const json::Value& object, std::string_view key, std::size_t limit, bool required = false
) {
    const json::Value& value = object[key];

    // An absent optional text is empty.
    if (value.is_null() && !required) {
        return {};
    }

    // A present text must be a string the screen can hold.
    if (!valid_text(value, limit)) {
        refuse(std::format("{} is not a string of at most {} bytes", key, limit));
    }

    return value.string();
}

// Returns the whole number `key` of `object` in [low, high]; absent reads as `fallback`.
int read_int(const json::Value& object, std::string_view key, int low, int high, int fallback) {
    const json::Value& value = object[key];

    // An absent number takes the documented fallback.
    if (value.is_null()) {
        return fallback;
    }

    const double number = value.number(static_cast<double>(low) - 1.0);

    // Out of range, not a number or not whole: all the same fault.
    if (!value.is_number() || number < low || number > high
        || number != static_cast<double>(static_cast<int>(number))) {
        refuse(std::format("{} is not a whole number from {} to {}", key, low, high));
    }

    return static_cast<int>(number);
}

// Returns whether `name` is an identifier: 1 to MAX_NAME of a-z, 0-9 and underscores.
bool is_identifier(std::string_view name) {
    const auto allowed = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
    };
    return !name.empty() && name.size() <= MAX_NAME
           && std::all_of(name.begin(), name.end(), allowed);
}

// Returns the identifier `key` of `object`, refused when it is missing or malformed.
std::string read_identifier(const json::Value& object, std::string_view key) {
    std::string name = read_text(object, key, MAX_NAME, true);

    // Identifiers name screens, fields and options on the wire and in the binding.
    if (!is_identifier(name)) {
        refuse(std::format("{} '{}' is not an identifier of a-z, 0-9 and _", key, name));
    }

    return name;
}

// Returns the array `key` of `object` (empty when absent), refused past `limit` items.
const std::vector<json::Value>& read_list(
    const json::Value& object, std::string_view key, std::size_t limit
) {
    const json::Value& value = object[key];

    // An absent list is empty.
    if (value.is_null()) {
        return value.items();
    }

    // A present list must be an array of bounded length.
    if (!value.is_array() || value.items().size() > limit) {
        refuse(std::format("{} is not a list of at most {} items", key, limit));
    }

    return value.items();
}

// Returns the strings of the list `key`, each at most `limit` bytes.
std::vector<std::string> read_texts(
    const json::Value& object, std::string_view key, std::size_t count, std::size_t limit
) {
    std::vector<std::string> texts;

    // Every text of the list, in order.
    for (const json::Value& item : read_list(object, key, count)) {
        // Every entry of a list of texts is a bounded string.
        if (!valid_text(item, limit)) {
            refuse(
                std::format("{} holds an item that is not a string of at most {} bytes", key, limit)
            );
        }

        texts.push_back(item.string());
    }

    return texts;
}

// Reads `object`'s action text at `key`; absent is no action.
Action read_action(const json::Value& object, std::string_view key) {
    const std::string text = read_text(object, key, MAX_NAME + MAX_NAME);

    // No action: the component is shown only.
    if (text.empty()) {
        return {};
    }

    std::optional<Action> action = parse_action(text);

    // A server may only ask for the closed set of actions.
    if (!action) {
        refuse(std::format("action '{}' is not back, open:, game: or server:", text));
    }

    return *action;
}

// Reads one column of a table.
Column read_column(const json::Value& object) {
    check_keys(object, "a column", {"field", "label", "width"});
    return Column{
        read_identifier(object, "field"),
        read_text(object, "label", MAX_LABEL),
        read_int(object, "width", 1, FULL_WIDTH, 0)
    };
}

// Reads one item of a screen.
Item read_item(const json::Value& object) {
    const std::string kind = read_text(object, "kind", MAX_NAME, true);
    Item item;
    item.label = read_text(object, "label", kind == "text" ? MAX_TEXT : MAX_LABEL);
    item.action = read_action(object, "action");

    // The kind decides which of the other keys mean something.
    if (kind == "text") {
        check_keys(object, "text", {"kind", "label", "key"});
        item.kind = ItemKind::TEXT;

        // A text with a key is one the binding writes (a count, a countdown).
        if (!read_text(object, "key", MAX_NAME).empty()) {
            item.key = read_identifier(object, "key");
        }
    } else if (kind == "button") {
        check_keys(object, "a button", {"kind", "label", "action"});
        item.kind = ItemKind::BUTTON;
    } else if (kind == "choice") {
        check_keys(object, "a choice", {"kind", "label", "action", "key", "choices", "value"});
        item.choices = read_texts(object, "choices", MAX_CHOICES, MAX_LABEL);
        item.kind = ItemKind::CHOICE;
        item.key = read_identifier(object, "key");

        // A choice with nothing to choose cannot be stepped.
        if (item.choices.empty()) {
            refuse(std::format("choice {} has no choices", item.key));
        }

        item.value = read_int(object, "value", 0, static_cast<int>(item.choices.size()) - 1, 0);
    } else if (kind == "table") {
        check_keys(object, "a table", {"kind", "action", "key"});
        item.kind = ItemKind::TABLE;
        item.key = read_identifier(object, "key");
    } else {
        refuse(std::format("item kind '{}' is not text, button, choice or table", kind));
    }

    return item;
}

// Reads one screen, its columns and items.
ScreenSpec read_screen(const json::Value& object) {
    check_keys(object, "a screen", {"id", "title", "rows", "columns", "items"});
    ScreenSpec screen;
    screen.id = read_identifier(object, "id");
    screen.title = read_text(object, "title", MAX_TITLE);
    screen.rows = read_int(object, "rows", 0, MAX_ROWS, 0);
    int width = 0;

    // The columns' widths add up across the table.
    for (const json::Value& column : read_list(object, "columns", MAX_COLUMNS)) {
        Column next = read_column(column);
        if (std::any_of(screen.columns.begin(), screen.columns.end(), [&](const Column& existing) {
                return existing.field == next.field;
            })) {
            refuse(std::format("duplicate column {} on {}", next.field, screen.id));
        }
        width += next.width;
        screen.columns.push_back(std::move(next));
    }

    // Columns past the table's width would draw over its edge.
    if (width > FULL_WIDTH) {
        refuse(std::format("screen {} has columns {}% wide", screen.id, width));
    }

    // Each item in the order the screen stacks them.
    for (const json::Value& item : read_list(object, "items", MAX_ITEMS)) {
        screen.items.push_back(read_item(item));
    }

    const auto tables =
        std::count_if(screen.items.begin(), screen.items.end(), [](const Item& item) {
            return item.kind == ItemKind::TABLE;
        });

    // The columns belong to the screen's one table.
    if (tables > 1) {
        refuse(std::format("screen {} has {} tables", screen.id, tables));
    }

    return screen;
}

// Game actions belong to specific controls. An untrusted screen can never
// address a private dialog action or turn a button into a row selection.
void validate_binding(const ScreenSpec& screen, const Description& description) {
    const bool games = screen.id == "game_list";
    const bool staging = screen.id == "staging";
    const bool scores = screen.id == "scoreboard";
    const bool bound = games || staging || scores;
    bool table = false;
    const auto has_column = [&](std::string_view field) {
        return std::any_of(screen.columns.begin(), screen.columns.end(), [&](const Column& column) {
            return column.field == field;
        });
    };
    // One results layout serves every mode. Never hide the values that determine
    // rank or the contributions whose headings the binding replaces.
    if (scores
        && (!has_column("score") || !has_column("deaths") || !has_column("objective")
            || !has_column("detail"))) {
        refuse("scoreboard requires score, deaths, objective and detail");
    }
    for (const Column& column : screen.columns) {
        const auto& field = column.field;
        const bool valid =
            field == "name" || (games && field == "players")
            || (staging
                && (field == "clan" || field == "team" || field == "skin" || field == "ready"))
            || (scores
                && (field == "score" || field == "kills" || field == "deaths" || field == "suicides"
                    || field == "team" || field == "objective" || field == "detail"));
        if (!valid || column.width <= 0) {
            refuse(std::format("invalid column {} on {}", field, screen.id));
        }
    }
    for (const Item& item : screen.items) {
        const auto kind = item.action.kind;
        const auto& target = item.action.target;
        if (item.kind == ItemKind::TABLE) {
            table = true;
            if ((games && item.key == "games" && kind == ActionKind::GAME && target == "join")
                || (staging && item.key == "players" && kind == ActionKind::GAME
                    && target == "select")
                || (scores && item.key == "scores" && kind == ActionKind::NONE)) {
                continue;
            }
            refuse(std::format("invalid table on {}", screen.id));
        }
        if (item.kind == ItemKind::TEXT) {
            if (kind != ActionKind::NONE
                || (!item.key.empty() && !(staging && item.key == "status"))) {
                refuse("invalid text binding");
            }
            continue;
        }
        if (item.label.empty() || (item.kind == ItemKind::CHOICE && kind != ActionKind::SERVER)) {
            refuse("a choice needs a server action and controls need labels");
        }
        if (kind == ActionKind::SERVER || (!bound && kind == ActionKind::BACK)) {
            continue;
        }
        if (kind == ActionKind::OPEN && description.screen(target) && target != "game_list"
            && target != "staging" && target != "scoreboard") {
            continue;
        }
        if (kind == ActionKind::GAME
            && ((games && target == "create")
                || (staging && (target == "start" || target == "leave" || target == "ready")))) {
            continue;
        }
        refuse(std::format("invalid action {} on {}", target, screen.id));
    }
    if (table != bound || (bound && !has_column("name"))
        || (!bound && (!screen.columns.empty() || screen.rows || screen.items.empty()))) {
        refuse(std::format("invalid table or missing names on {}", screen.id));
    }
}

// Controls are references to local widgets. No event code, action, arbitrary
// widget index or edit contents can come from the server.
void read_navigation(const json::Value& navigation, Description& description) {
    static constexpr std::string_view controls[] =
        {"online_play:button:connect", "online_play:button:create",
         "online_play:button:find",    "online_play:button:city",
         "online_play:button:stats",   "online_play:button:tips",
         "online_play:list:players",   "city_select:list:cities",
         "lobby:button:city",          "lobby:edit:chat",
         "lobby:button:find",          "lobby:button:create",
         "lobby:button:games",         "lobby:button:players",
         "create_game:edit:name",      "create_game:choice:map",
         "create_game:choice:mode",    "create_game:choice:players",
         "create_game:choice:friends", "create_game:choice:clan",
         "create_game:choice:local",   "create_game:choice:time",
         "create_game:button:options", "create_game:button:create",
         "player:button:join",         "player:button:actions",
         "staging:button:start",       "staging:button:details",
         "staging:list:players",       "picker:choice:team",
         "picker:choice:skin",         "chat:button:shift",
         "chat:button:caps",           "chat:button:space",
         "chat:button:done",           "chat:button:delete"};
    if (!navigation.is_object() || navigation.members().empty()) {
        refuse("schema 2 requires a nonempty navigation object");
    }
    for (const auto& [surface, items] : navigation.members()) {
        if (!is_identifier(surface) || !items.is_array() || items.items().empty()
            || items.items().size() > MAX_ITEMS) {
            refuse("invalid navigation list");
        }
        auto& keys = description.navigation[surface];
        for (const auto& item : items.items()) {
            check_keys(item, "a native control", {"kind", "key"});
            const auto kind = read_identifier(item, "kind");
            const auto key = read_identifier(item, "key");
            const auto reference = std::format("{}:{}:{}", surface, kind, key);
            if (std::find(std::begin(controls), std::end(controls), reference) == std::end(controls)
                || std::find(keys.begin(), keys.end(), key) != keys.end()) {
                refuse(std::format("invalid or repeated native control {}", reference));
            }
            keys.push_back(key);
        }
    }
}

// Reads the whole description from its parsed top value.
Description read_description(const json::Value& top) {
    Description description;
    const int schema = read_int(top, "schema", 1, SCHEMA_VERSION, 0);
    if (schema == 1) {
        check_keys(
            top, "the description", {"schema", "name", "revision", "limits", "text", "screens"}
        );
    } else if (schema == SCHEMA_VERSION) {
        check_keys(
            top,
            "the description",
            {"schema", "name", "revision", "limits", "text", "screens", "navigation"}
        );
        read_navigation(top["navigation"], description);
    } else {
        refuse("missing schema");
    }

    description.name = read_text(top, "name", MAX_TITLE);
    description.revision = read_int(top, "revision", 0, 0x7FFFFFFF, 0);

    // Limits and text are optional blocks of their own.
    if (!top["limits"].is_null()) {
        check_keys(top["limits"], "limits", {"max_players"});
        description.max_players = read_int(top["limits"], "max_players", 2, MAX_PLAYERS, 0);
    }

    // The lobby's text block.
    if (!top["text"].is_null()) {
        check_keys(top["text"], "text", {"motd", "announcements"});
        description.motd = read_text(top["text"], "motd", MAX_TEXT);
        description.announcements =
            read_texts(top["text"], "announcements", MAX_ANNOUNCEMENTS, MAX_TEXT);
    }

    // The screens, each checked whole before it is kept.
    for (const json::Value& screen : read_list(top, "screens", MAX_SCREENS)) {
        ScreenSpec spec = read_screen(screen);

        // Screens are found by id, so two with one id would hide one.
        if (description.screen(spec.id) != nullptr) {
            refuse(std::format("screen {} is described twice", spec.id));
        }

        description.screens.push_back(std::move(spec));
    }

    for (const auto& screen : description.screens) {
        validate_binding(screen, description);
    }
    return description;
}

}  // namespace

const ScreenSpec* Description::screen(std::string_view id) const {
    auto it = std::find_if(screens.begin(), screens.end(), [id](const ScreenSpec& spec) {
        return spec.id == id;
    });
    return it == screens.end() ? nullptr : &*it;
}

std::optional<Action> parse_action(std::string_view text) {
    // Back takes no target.
    if (text == "back") {
        return Action{ActionKind::BACK, {}};
    }

    const std::size_t colon = text.find(':');

    // Every other action is `kind:target`.
    if (colon == std::string_view::npos || !is_identifier(text.substr(colon + 1))) {
        return std::nullopt;
    }

    const std::string_view kind = text.substr(0, colon);
    const std::string target(text.substr(colon + 1));

    // The three kinds that carry a target.
    if (kind == "open") {
        return Action{ActionKind::OPEN, target};
    }

    // The game binding's own actions.
    if (kind == "game"
        && (target == "join" || target == "select" || target == "ready" || target == "start"
            || target == "leave" || target == "create")) {
        return Action{ActionKind::GAME, target};
    }

    // Requests that go to the server.
    if (kind == "server") {
        return Action{ActionKind::SERVER, target};
    }

    return std::nullopt;
}

Result<Description> parse_description(std::string_view json) {
    // A description larger than this is refused before it is parsed.
    if (json.size() > MAX_DESCRIPTION_BYTES) {
        return unexpected(
            Error{std::format(
                "description is {} bytes, at most {}", json.size(), MAX_DESCRIPTION_BYTES
            )}
        );
    }

    json::Value top;
    std::string error;

    // A server's text that is not JSON at all.
    if (!json::parse(json, top, error, json::DuplicateKeys::Reject)) {
        return unexpected(Error{std::format("description is not JSON: {}", error)});
    }

    // The readers throw Refused at the first fault; the whole description goes with it.
    try {
        return read_description(top);
    } catch (const Refused& refused) {
        return unexpected(Error{std::format("description refused: {}", refused.what())});
    }
}

}  // namespace openrac::mpui
