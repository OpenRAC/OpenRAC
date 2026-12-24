// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The review queue's camera save (game/common/debug/review_queue.h, save_review_camera): the file
// it writes, and the cases it refuses. Characterisation tests: they pin what the code does today,
// before the conventions pass splits the function. The expected file texts are copied from a run
// of the code before the split (24.2); the refusals follow from the function's doc comment.

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

#include "check.h"
#include "game/common/debug/review_queue.h"
#include "openrac/game_host.h"

// The game the queue's "game" field is checked against; the test stands in for the program.
extern "C" const openrac_game_info openrac_game =
    {"rac1-pal", "Test", "rac1", "TEST", 50, nullptr, 60};

namespace {

using namespace openrac::frontend::debug_overlay;
using openrac::renderer::Vec3;

// The queue file every test writes and reads, set through OPENRAC_MEAT_PROXY_REVIEW.
const std::filesystem::path& queue_file() {
    static const std::filesystem::path path =
        std::filesystem::temp_directory_path() / "openrac_review_queue_test.json";
    return path;
}

// Points OPENRAC_MEAT_PROXY_REVIEW at the test's file, before review_queue_path first reads it.
void use_test_file() {
    const std::string value = queue_file().string();

#if defined(_WIN32)
    CHECK(_putenv_s("OPENRAC_MEAT_PROXY_REVIEW", value.c_str()) == 0);
#else
    CHECK(setenv("OPENRAC_MEAT_PROXY_REVIEW", value.c_str(), 1) == 0);
#endif
}

// Writes `text` as the queue file.
void write_queue(const std::string& text) {
    std::ofstream out(queue_file(), std::ios::binary | std::ios::trunc);

    out << text;
}

// Returns the queue file's text.
std::string read_queue() {
    std::ifstream in(queue_file(), std::ios::binary);

    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A queue of two tasks; the second has a camera with an extra key, and a review of its own.
const char* const kQueue = R"({
  "game": "rac1-pal",
  "open_first": true,
  "tasks": [
    {"id": "a", "title": "First", "level": 1},
    {"id": "b", "title": "Second", "level": 2, "note": "x",
     "camera": {"fov": 60, "position": [1, 2, 3], "forward": [0, 0, 1]}}
  ],
  "reviews": {"b": {"verdict": "pass", "feedback": "ok"}}
})";

// Loads kQueue into `tasks`; false when it does not load.
bool load_queue(std::vector<ReviewTask>& tasks) {
    write_queue(kQueue);
    bool open_first = false;
    std::string message;

    return load_review_tasks(4, tasks, open_first, message);
}

// The first load reads both tasks, their camera and review, and the open_first flag.
void test_the_queue_loads_its_tasks() {
    write_queue(kQueue);
    std::vector<ReviewTask> tasks;
    bool open_first = false;
    std::string message;

    CHECK(load_review_tasks(4, tasks, open_first, message));
    CHECK(open_first);
    CHECK(tasks.size() == 2);
    CHECK(tasks[0].id == "a" && tasks[0].level == 1 && !tasks[0].camera);
    CHECK(tasks[1].camera == (ReviewPose{Vec3{1, 2, 3}, Vec3{0, 0, 1}}));
    CHECK(tasks[1].verdict == "pass" && tasks[1].saved_feedback == "ok");
}

void test_scene_chunk() {
    write_queue(R"({"tasks":[{"id":"a","title":"Arena","level":1,"scene_chunk":1}]})");
    std::vector<ReviewTask> tasks;
    bool open_first = false;
    std::string message;

    CHECK(load_review_tasks(4, tasks, open_first, message));
    CHECK(tasks.size() == 1 && tasks[0].scene_chunk == 1);

    write_queue(R"({"tasks":[{"id":"a","title":"Arena","level":1,"scene_chunk":0}]})");
    CHECK(!save_review_camera(tasks[0], Vec3{1, 2, 3}, Vec3{0, 0, 1}, message));

    write_queue(R"({"tasks":[{"id":"a","title":"Arena","level":1,"scene_chunk":-1}]})");
    CHECK(!load_review_tasks(4, tasks, open_first, message));
}

// A camera saved on a task with no camera adds one. The other task is copied with its keys sorted
// and its arrays one number to a line, unlike the new camera.
void test_a_camera_is_added_to_a_task_without_one() {
    std::vector<ReviewTask> tasks;

    CHECK(load_queue(tasks));

    std::string message;

    CHECK(save_review_camera(tasks[0], Vec3{1.5f, -2, 0}, Vec3{0, 1, 0}, message));
    CHECK(message == "Camera saved.");
    CHECK(tasks[0].camera == (ReviewPose{Vec3{1.5f, -2, 0}, Vec3{0, 1, 0}}));

    const std::string expected = R"({
  "game": "rac1-pal",
  "open_first": true,
  "reviews": {
    "b": {
      "feedback": "ok",
      "verdict": "pass"
    }
  },
  "tasks": [
    {
      "id": "a",
      "level": 1,
      "title": "First",
      "camera": {
        "position": [1.5, -2, 0],
        "forward": [0, 1, 0]
      }
    },
    {
      "camera": {
        "forward": [
          0,
          0,
          1
        ],
        "fov": 60,
        "position": [
          1,
          2,
          3
        ]
      },
      "id": "b",
      "level": 2,
      "note": "x",
      "title": "Second"
    }
  ]
}
)";
    CHECK(read_queue() == expected);
}

// A camera saved on a task that has one keeps the camera's other keys and replaces the pose.
void test_a_camera_replaces_the_pose_and_keeps_other_keys() {
    std::vector<ReviewTask> tasks;

    CHECK(load_queue(tasks));

    std::string message;

    CHECK(save_review_camera(tasks[1], Vec3{4, 5, 6}, Vec3{1, 0, 0}, message));

    const std::string expected = R"({
  "game": "rac1-pal",
  "open_first": true,
  "reviews": {
    "b": {
      "feedback": "ok",
      "verdict": "pass"
    }
  },
  "tasks": [
    {
      "id": "a",
      "level": 1,
      "title": "First"
    },
    {
      "id": "b",
      "level": 2,
      "note": "x",
      "title": "Second",
      "camera": {
        "fov": 60,
        "position": [4, 5, 6],
        "forward": [1, 0, 0]
      }
    }
  ]
}
)";
    CHECK(read_queue() == expected);
}

// A pose that is not finite, or looks nowhere, is refused and the file is left as it is.
void test_a_bad_pose_is_refused() {
    std::vector<ReviewTask> tasks;

    CHECK(load_queue(tasks));

    std::string message;
    const float nan = std::numeric_limits<float>::quiet_NaN();

    CHECK(!save_review_camera(tasks[0], Vec3{nan, 0, 0}, Vec3{0, 1, 0}, message));
    CHECK(message == "The current camera pose is unavailable.");
    CHECK(!save_review_camera(tasks[0], Vec3{0, 0, 0}, Vec3{0, 0, 0}, message));
    CHECK(message == "The current camera pose is unavailable.");
    CHECK(!tasks[0].camera);
    CHECK(read_queue() == kQueue);
}

// A task whose camera changed on disk since the load is not written over.
void test_a_view_changed_on_disk_is_refused() {
    std::vector<ReviewTask> tasks;

    CHECK(load_queue(tasks));

    std::string changed = kQueue;

    changed.replace(changed.find("[1, 2, 3]"), 9, "[7, 8, 9]");
    write_queue(changed);

    std::string message;

    CHECK(!save_review_camera(tasks[1], Vec3{4, 5, 6}, Vec3{1, 0, 0}, message));
    CHECK(message == "This task's view or level changed on disk. Reload the queue.");
    CHECK(read_queue() == changed);
}

// A task removed from the file since the load is not written back.
void test_a_removed_task_is_refused() {
    std::vector<ReviewTask> tasks;

    CHECK(load_queue(tasks));
    write_queue(R"({"tasks": [{"id": "b", "title": "Second", "level": 2}]})");

    std::string message;

    CHECK(!save_review_camera(tasks[0], Vec3{4, 5, 6}, Vec3{1, 0, 0}, message));
    CHECK(message == "This task was removed from the file. Reload the queue.");
}

}  // namespace

int main() {
    use_test_file();
    test_the_queue_loads_its_tasks();
    test_scene_chunk();
    test_a_camera_is_added_to_a_task_without_one();
    test_a_camera_replaces_the_pose_and_keeps_other_keys();
    test_a_bad_pose_is_refused();
    test_a_view_changed_on_disk_is_refused();
    test_a_removed_task_is_refused();

    std::error_code error;

    std::filesystem::remove(queue_file(), error);

    return openrac::test::result();
}
