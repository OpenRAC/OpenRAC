// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Reads and updates the review document independently of the window and travel state.
#include "debug/review_queue.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <utility>

#include "common/env.h"
#include "common/json.h"
#include "common/staged_file.h"
#include "openrac/game_host.h"

namespace openrac::frontend::debug_overlay {

const std::filesystem::path& review_queue_path() {
    // The path is worked out once, on first use, and kept for the session.
    static const auto path = [] {
        const auto configured = env::value(env::Var::MeatProxyReview);

        // OPENRAC_MEAT_PROXY_REVIEW names the file; unset or empty falls back to the temp folder.
        if (configured && !configured->empty()) {
            return std::filesystem::path(std::u8string(configured->begin(), configured->end()));
        }

        std::error_code error;
        const auto temp = std::filesystem::temp_directory_path(error);
        // With no temp folder the path is empty, and every read and write reports that.
        return error ? std::filesystem::path{} : temp / "meat-proxy-review.json";
    }();

    return path;
}

namespace {

// Reads the review file into `doc`, checks its shape and game, and returns false with `error` set
// when it is missing, too large, not JSON, or for another game.
bool read_document(json::Value& doc, std::string& error) {
    // An empty path means neither the variable nor a temp folder gave a place for the file.
    if (review_queue_path().empty()) {
        error = "Cannot locate the system temp folder.";
        return false;
    }

    std::ifstream file(review_queue_path(), std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    // The largest review file read: a queue is hand-written text, far smaller than 8 MiB.
    constexpr std::streamoff kMaxQueueBytes = 8LL * 1024 * 1024;

    // A negative size means the file could not be opened; a huge one is refused before it is read.
    if (size < 0 || size > kMaxQueueBytes) {
        error = "Cannot open the review JSON or it exceeds 8 MiB.";
        return false;
    }

    std::string contents(static_cast<std::size_t>(size), '\0');

    file.seekg(0);

    // The file can shrink or vanish between the size check and the read.
    if (!file.read(contents.data(), size)) {
        error = "Cannot read the review JSON.";
        return false;
    }

    std::string_view text(contents);

    // A UTF-8 byte order mark (three bytes) from a Windows editor is skipped.
    if (text.starts_with("\xef\xbb\xbf")) {
        text.remove_prefix(3);
    }

    // The parser has set `error` already.
    if (!json::parse(text, doc, error, json::DuplicateKeys::Reject)) {
        return false;
    }

    // The file needs a tasks array; reviews may be missing but must be an object when present.
    if (!doc["tasks"].is_array() || (!doc["reviews"].is_null() && !doc["reviews"].is_object())) {
        error = "Expected a tasks array and an optional reviews object.";
        return false;
    }

    // A file with no game field fits any game; one with a game must name this one.
    if (!doc["game"].is_null() && doc["game"].string() != openrac_game.id) {
        error = "This review queue belongs to a different game.";
        return false;
    }

    return true;
}

// Reads a three-number JSON array into `out`. False when it has another length or a number that is
// not finite or does not fit a float.
bool read_vector(const json::Value& value, renderer::Vec3& out) {
    // A vector is exactly three numbers: x, y and z.
    if (value.items().size() != 3) {
        return false;
    }

    // Each component is checked before it is narrowed to a float.
    for (std::size_t i = 0; i < 3; ++i) {
        const double component = value[i].number();

        // A string or null reads as 0, so the type is checked as well as the value.
        if (!value[i].is_number() || !std::isfinite(component)
            || std::abs(component) > std::numeric_limits<float>::max()) {
            return false;
        }

        out[i] = static_cast<float>(component);
    }

    return true;
}

// Reads a task's camera (position and forward) into `camera`; null clears it. False for a bad
// vector or a zero forward, which gives no direction to look.
bool read_camera(const json::Value& value, std::optional<ReviewPose>& camera) {
    // A task with no camera keeps the view the player has.
    if (value.is_null()) {
        camera.reset();
        return true;
    }

    ReviewPose pose;

    // A zero forward has no direction, so the pose is rejected with the bad vectors.
    if (!read_vector(value["position"], pose.position)
        || !read_vector(value["forward"], pose.forward) || pose.forward == renderer::Vec3{}) {
        return false;
    }

    camera = pose;

    return true;
}

// Reads a task's hero anchor into `anchor`; null clears it. False for a bad vector or a coordinate
// past 1e7 game units, far outside any level (assumed).
bool read_anchor(const json::Value& value, std::optional<renderer::Vec3>& anchor) {
    // A task with no anchor leaves the hero where travel puts him.
    if (value.is_null()) {
        anchor.reset();
        return true;
    }

    renderer::Vec3 position{};

    // A coordinate past 1e7 game units is outside any level (assumed), so the file is wrong.
    if (!read_vector(value, position) || std::ranges::any_of(position, [](float coordinate) {
            return std::abs(coordinate) > 1e7f;
        })) {
        return false;
    }

    anchor = position;

    return true;
}

// A missing chunk leaves the game's active geometry alone.
bool read_chunk(const json::Value& value, std::optional<int>& chunk) {
    chunk.reset();

    if (value.is_null()) {
        return true;
    }

    const double number = value.number(-1);

    if (!value.is_number() || !std::isfinite(number) || number < 0
        || number > std::numeric_limits<int>::max() || number != std::floor(number)) {
        return false;
    }

    chunk = static_cast<int>(number);

    return true;
}

}  // namespace

bool load_review_tasks(
    int level_count, std::vector<ReviewTask>& result, bool& open_first, std::string& message
) {
    json::Value doc;

    // read_document has set `message`, and the tasks loaded before stay.
    if (!read_document(doc, message)) {
        return false;
    }

    std::vector<ReviewTask> tasks;
    std::set<std::string> ids;

    // Every task is checked; one bad row rejects the whole file and keeps the tasks loaded before.
    for (const auto& item : doc["tasks"].items()) {
        ReviewTask task{};

        task.id = item["id"].string();
        task.title = item["title"].string();
        task.description = item["description"].string();
        const double level = item["level"].number(-1);

        // A task needs a unique id, a title, a whole level number in range and good vectors.
        if (task.id.empty() || task.title.empty() || !ids.insert(task.id).second
            || !std::isfinite(level) || level < 0 || level >= level_count
            || level != std::floor(level) || !read_camera(item["camera"], task.camera)
            || !read_anchor(item["hero_anchor"], task.hero_anchor)
            || !read_chunk(item["scene_chunk"], task.scene_chunk)
            || (!item["pause_after_open"].is_null()
                && item["pause_after_open"].type() != json::Value::Type::Bool)) {
            message = "Invalid or duplicate task at row " + std::to_string(tasks.size() + 1);
            return false;
        }

        task.level = static_cast<int>(level);
        task.pause_after_open = item["pause_after_open"].boolean();
        const auto& saved = doc["reviews"][task.id];

        task.verdict = saved["verdict"].string();
        task.feedback = task.saved_feedback = saved["feedback"].string();
        tasks.push_back(std::move(task));
    }

    result = std::move(tasks);
    open_first = doc["open_first"].boolean(false);

    return true;
}

namespace {

// Writes `value` as a JSON string: quotes and backslashes escaped, control bytes as \u escapes.
void quote(std::ostream& out, std::string_view value) {
    out << '"';

    // Bytes at 0x80 and above are UTF-8 and pass through as they are.
    for (unsigned char c : value) {
        // Quote and backslash are the two printing characters JSON escapes.
        if (c == '"' || c == '\\') {
            out << '\\' << static_cast<char>(c);
            // Control characters below 0x20 have no plain form in a JSON string.
        } else if (c < 0x20) {
            out << std::format("\\u{:04x}", c);
        } else {
            out << static_cast<char>(c);
        }
    }

    out << '"';
}

// Writes `value` as indented JSON at nesting `depth` (two spaces a level).
void write_json(std::ostream& out, const json::Value& value, std::size_t depth);

// Writes the members of `object` at nesting `depth`, leaving out the keys `skip` and `also_skip`
// (empty for none). Each member starts on a new line after a comma. True when any was written,
// so the caller knows whether a comma is due before what it adds.
bool write_members(
    std::ostream& out,
    const json::Value& object,
    std::size_t depth,
    std::string_view skip = {},
    std::string_view also_skip = {}
) {
    bool wrote_member = false;

    // Members keep the order the file had them in.
    for (const auto& [key, value] : object.members()) {
        // The skipped keys are the ones the caller writes again with new values.
        if ((!skip.empty() && key == skip) || (!also_skip.empty() && key == also_skip)) {
            continue;
        }

        // A comma goes between members, not after the last one.
        if (wrote_member) {
            out << ',';
        }

        wrote_member = true;
        out << '\n' << std::string(depth * 2, ' ');
        quote(out, key);
        out << ": ";
        write_json(out, value, depth);
    }

    return wrote_member;
}

// Writes the array `value` with each item on its own line one level in, at nesting `depth`.
void write_array(std::ostream& out, const json::Value& value, std::size_t depth) {
    const auto& items = value.items();

    out << '[';

    // Items keep their order; the first has no comma before it.
    for (const auto& item : items) {
        // The first item is the only one not preceded by a comma.
        if (&item != &items.front()) {
            out << ',';
        }

        out << '\n' << std::string((depth + 1) * 2, ' ');
        write_json(out, item, depth + 1);
    }

    // An empty array closes on the same line: `[]`.
    if (!items.empty()) {
        out << '\n' << std::string(depth * 2, ' ');
    }

    out << ']';
}

// Writes `value` as indented JSON at nesting `depth`, so the file stays readable after a save.
void write_json(std::ostream& out, const json::Value& value, std::size_t depth) {
    // Every JSON type is listed, so the compiler warns when one is added.
    switch (value.type()) {
        case json::Value::Type::Null:
            out << "null";
            break;
        case json::Value::Type::Bool:
            out << (value.boolean() ? "true" : "false");
            break;
        case json::Value::Type::Number:
            out << std::format("{}", value.number());
            break;
        case json::Value::Type::String:
            quote(out, value.string());
            break;
        case json::Value::Type::Array:
            write_array(out, value, depth);
            break;
        case json::Value::Type::Object: {
            out << '{';

            // The closing brace goes on its own line only when members were written.
            if (write_members(out, value, depth + 1)) {
                out << '\n' << std::string(depth * 2, ' ');
            }

            out << '}';
            break;
        }
    }
}

// Reads the review file into `doc` and finds `task` in its tasks. Returns the task's record in
// `doc`, or null with `message` set when the file cannot be read, the task is gone, or two tasks
// share its id.
const json::Value* read_for_edit(const ReviewTask& task, json::Value& doc, std::string& message) {
    // read_document has set `message`.
    if (!read_document(doc, message)) {
        return nullptr;
    }

    const json::Value* selected = nullptr;

    // The whole list is walked so a duplicate id later on is found too.
    for (const auto& item : doc["tasks"].items()) {
        // Other tasks are left as they are.
        if (item["id"].string() != task.id) {
            continue;
        }

        // A second record with this id: an edit cannot know which one is meant.
        if (selected) {
            message = "Duplicate task ID on disk. Fix the queue and reload it.";
            return nullptr;
        }

        selected = &item;
    }

    // The task was in the queue when it was loaded, but someone has removed it from the file since.
    if (!selected) {
        message = "This task was removed from the file. Reload the queue.";
    }

    return selected;
}

// True when the review on disk is the one `task` was loaded with; otherwise `message` says to
// reload, so a save never overwrites a review someone else wrote.
bool same_review(const ReviewTask& task, const json::Value& doc, std::string& message) {
    const auto& saved = doc["reviews"][task.id];

    // Another editor or window changed this review since it was loaded.
    if (saved["verdict"].string() != task.verdict
        || saved["feedback"].string() != task.saved_feedback) {
        message = "This task's review changed on disk. Reload the queue.";
        return false;
    }

    return true;
}

// True when the level, camera and anchor in `selected` are still those `task` was loaded with;
// otherwise `message` says to reload.
bool same_camera(const ReviewTask& task, const json::Value& selected, std::string& message) {
    std::optional<ReviewPose> camera;
    std::optional<renderer::Vec3> anchor;
    std::optional<int> chunk;

    // Another editor changed where this task's view is since it was loaded.
    if (selected["level"].number(-1) != task.level || !read_camera(selected["camera"], camera)
        || camera != task.camera || !read_anchor(selected["hero_anchor"], anchor)
        || anchor != task.hero_anchor || !read_chunk(selected["scene_chunk"], chunk)
        || chunk != task.scene_chunk
        || selected["pause_after_open"].boolean() != task.pause_after_open) {
        message = "This task's view or level changed on disk. Reload the queue.";
        return false;
    }

    return true;
}

// Writes `contents` over the review file through a staged file, so a failed write leaves the old
// file whole. False with `message` set on any failure.
bool publish(std::string_view contents, std::string& message) {
    auto staged = StagedFile::create(review_queue_path());

    // The staging folder beside the file could not be made.
    if (!staged) {
        message = staged.error().message;
        return false;
    }

    std::ofstream out(staged->path(), std::ios::binary);

    out << contents;
    out.close();

    // The stream's state covers the writes and the close.
    if (!out) {
        message = "Cannot write the review JSON.";
        return false;
    }

    // The staged file replaces the review file only now.
    if (const auto result = staged->publish(); !result) {
        message = result.error().message;
        return false;
    }

    return true;
}

// Writes the task `item` with its camera replaced by `position` and `forward`. The task's other
// keys come first; the camera's own keys other than the pose (`saved`) are kept.
void write_camera_task(
    std::ostream& out,
    const json::Value& item,
    const json::Value& saved,
    renderer::Vec3 position,
    renderer::Vec3 forward
) {
    out << '{';
    write_members(out, item, 3, "camera");
    out << ",\n      \"camera\": {";

    // Keys of the camera other than the position and forward are kept.
    if (write_members(out, saved, 4, "position", "forward")) {
        out << ',';
    }

    out << std::format(
        "\n        \"position\": [{}, {}, {}],\n        \"forward\": [{}, {}, {}]",
        position[0],
        position[1],
        position[2],
        forward[0],
        forward[1],
        forward[2]
    );
    out << "\n      }\n    }";
}

}  // namespace

bool save_review(ReviewTask& task, std::string_view verdict, std::string& message) {
    // Read the current file so adding feedback preserves tasks and other reviews edited externally.
    json::Value doc;

    // Nothing is written when the task is gone or its review changed on disk.
    if (!read_for_edit(task, doc, message) || !same_review(task, doc, message)) {
        return false;
    }

    std::ostringstream out;

    out << '{';

    // The document's other top-level members come first; reviews are written last.
    if (write_members(out, doc, 1, "reviews")) {
        out << ',';
    }

    out << "\n  \"reviews\": {";

    // Other tasks' reviews stay; this task's comes after them.
    if (write_members(out, doc["reviews"], 2, task.id)) {
        out << ',';
    }

    out << "\n    ";
    quote(out, task.id);
    out << ": {";

    // Keys of this review other than the verdict and feedback are kept.
    if (write_members(out, doc["reviews"][task.id], 3, "verdict", "feedback")) {
        out << ',';
    }

    out << "\n      \"verdict\": ";
    quote(out, verdict);
    out << ",\n      \"feedback\": ";
    quote(out, task.feedback);
    out << "\n    }\n  }\n}\n";

    // The task keeps its old saved review when the file was not written.
    if (!publish(out.str(), message)) {
        return false;
    }

    task.verdict = verdict;
    task.saved_feedback = task.feedback;
    message = "Review saved.";

    return true;
}

bool save_review_camera(
    ReviewTask& task, renderer::Vec3 position, renderer::Vec3 forward, std::string& message
) {
    // Checks that every component of a vector is finite.
    const auto finite = [](const auto& v) {
        return std::all_of(v.begin(), v.end(), [](float n) { return std::isfinite(n); });
    };

    // A camera that is not finite or has no direction is not saved.
    if (!finite(position) || !finite(forward) || forward == renderer::Vec3{}) {
        message = "The current camera pose is unavailable.";
        return false;
    }

    json::Value doc;
    const auto* selected = read_for_edit(task, doc, message);

    // Nothing is written when the task is gone or its view changed on disk.
    if (!selected || !same_camera(task, *selected, message)) {
        return false;
    }

    const auto& saved = (*selected)["camera"];

    std::ostringstream out;

    out << '{';

    // The document's other top-level members come first; tasks are written last.
    if (write_members(out, doc, 1, "tasks")) {
        out << ',';
    }

    out << "\n  \"tasks\": [";
    const auto& tasks = doc["tasks"].items();

    // Every task is written again in order; only the selected one gets the new camera.
    for (const auto& item : tasks) {
        // The first task has no comma before it.
        out << (&item == &tasks.front() ? "\n    " : ",\n    ");

        // Other tasks are copied as they are.
        if (&item != selected) {
            write_json(out, item, 2);
            continue;
        }

        write_camera_task(out, item, saved, position, forward);
    }

    out << "\n  ]\n}\n";

    // The task keeps its old camera when the file was not written.
    if (!publish(out.str(), message)) {
        return false;
    }

    task.camera = ReviewPose{position, forward};
    message = "Camera saved.";

    return true;
}

bool delete_review_task(const ReviewTask& task, std::string& message) {
    json::Value doc;
    const auto* selected = read_for_edit(task, doc, message);

    // Nothing is deleted when the task is gone or its view or review changed on disk.
    if (!selected || !same_camera(task, *selected, message) || !same_review(task, doc, message)) {
        return false;
    }

    std::ostringstream out;

    out << '{';

    // The document's other top-level members come first; tasks and reviews are written last.
    if (write_members(out, doc, 1, "tasks", "reviews")) {
        out << ',';
    }

    out << "\n  \"tasks\": [";
    bool first = true;

    // Every task but this one is copied in order.
    for (const auto& item : doc["tasks"].items()) {
        // This task is the one being deleted.
        if (item["id"].string() == task.id) {
            continue;
        }

        // The first task written has no comma before it.
        out << (first ? "\n    " : ",\n    ");
        first = false;
        write_json(out, item, 2);
    }

    // With no task left the array closes at once: `[],`.
    out << (first ? "]," : "\n  ],") << "\n  \"reviews\": {";

    // Other tasks' reviews stay; this task's review goes with it.
    if (write_members(out, doc["reviews"], 2, task.id)) {
        out << "\n  ";
    }

    out << "}\n}\n";

    return publish(out.str(), message);
}

}  // namespace openrac::frontend::debug_overlay
