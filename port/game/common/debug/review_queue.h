// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Review tasks and their JSON persistence. The window thread owns the loaded tasks.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "polaris/core/math.h"

namespace openrac::frontend::debug_overlay {

// A camera view saved with a review task: where the camera stands and the way it looks.
struct ReviewPose {
    renderer::Vec3 position{}, forward{};  // Game units, and a direction that is never zero.
    // Compares both vectors exactly, to see whether the file changed under the window.
    bool operator==(const ReviewPose&) const = default;
};

// One place a reviewer is sent to look at, read from the review file, with its review so far.
struct ReviewTask {
    std::string id, title, description;  // Unique id, the row's name, and what to check.
    int level = -1;                      // The level to travel to; -1 until it is read.
    std::optional<ReviewPose> camera;    // The view to show; none keeps the player's.
    bool pause_after_open = false;       // Hold the game for inspecting hazardous areas.
    std::optional<int> scene_chunk;      // Streamed geometry to load before placing the hero.
    std::optional<renderer::Vec3> hero_anchor;  // Where to put the hero; none leaves him be.
    // The verdict on disk, the feedback being typed, and the feedback on disk.
    std::string verdict, feedback, saved_feedback;
};

// Uses the configured path or the system temporary directory.
const std::filesystem::path& review_queue_path();

// Replaces the task list only after validating the entire document.
bool load_review_tasks(
    int level_count, std::vector<ReviewTask>& tasks, bool& open_first, std::string& message
);

// Edits read the current document so other tasks and their metadata survive.
bool save_review(ReviewTask& task, std::string_view verdict, std::string& message);
// Saves the camera `position` and `forward` as the task's view. False with `message` set when the
// pose is not finite, or the task or its view changed on disk.
bool save_review_camera(
    ReviewTask& task, renderer::Vec3 position, renderer::Vec3 forward, std::string& message
);
// Removes the task and its review from the file. False with `message` set when the task, its view
// or its review changed on disk; the file is then left as it is.
bool delete_review_task(const ReviewTask& task, std::string& message);

}  // namespace openrac::frontend::debug_overlay
