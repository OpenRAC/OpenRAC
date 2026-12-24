// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The Meat Proxy Review window: a developer walks a queue of review tasks (review_queue.h), travels
// to each task's level and view, and saves a verdict, feedback and camera back into the queue file.

#include <algorithm>
#include <iterator>

#include "common/log.h"
#include "debug/overlay.h"
#include "debug/review_queue.h"
#include "frontend/tick_picture.h"
#include "openrac/game_host.h"

namespace openrac::frontend::debug_overlay {
namespace {

// The window's state: the loaded tasks and the trip to a task's view under way.
// Only the window thread touches it.
struct Review {
    // The tasks from the queue file, in file order.
    std::vector<ReviewTask> tasks;
    // The id of the task shown in the window.
    std::string selected;
    // The last status or error line shown under the path.
    std::string message;
    // The task whose view is being opened; none when no trip is under way.
    std::optional<ReviewTask> destination;
    // SDL tick in milliseconds after which the trip is given up.
    std::uint64_t deadline = 0;
    // True once the game accepted the start or travel to the destination.
    bool travel_started = false;
    // True once the queue file was read the first time.
    bool loaded = false;
    // True while the file's open_first asks to open the first task once the game is playing.
    bool open_when_playable = false;
    // Allow the new geometry and pose to be captured before holding the game.
    int frames_until_pause = 0;
};

// The review window's state for the session; only the window thread touches it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): the functions take no state
Review g_review;

// Puts the hero at the task's anchor and the camera at its saved view, once its level plays.
void finish_view(const ReviewTask& task) {
    // The tools host can be missing, or have no teleport, in some games.
    const auto* tools = openrac_game_tools_host;

    // Streamed levels need their collision and terrain loaded before the hero is moved.
    if (task.scene_chunk
        && (!tools || !tools->load_scene_chunk || !tools->load_scene_chunk(*task.scene_chunk))) {
        g_review.message = "Could not load this stop's scene chunk.";
        return;
    }

    // A task with an anchor needs the teleport; without it the view is not opened.
    if (task.hero_anchor
        && (!tools || !tools->teleport || !tools->teleport(task.hero_anchor->data()))) {
        g_review.message = "Could not place the hero at this stop.";
        return;
    }

    // A saved view places the freecam; a task without one gives the camera back to the game.
    if (task.camera) {
        place_review_camera(task.level, task.camera->position, task.camera->forward);
    } else {
        release_review_camera();
    }

    log::info("meat proxy review: opened {} in level {}", task.id, task.level);
    // The status says which camera the reviewer is looking through.
    g_review.message = task.camera ? "Freecam placed." : "Gameplay camera active.";
    g_review.frames_until_pause = task.pause_after_open ? 3 : 0;
}

// Starts the trip to `task`'s level; meat_proxy_review_update finishes it at the game's loop.
void open_view(const ReviewTask& task) {
    g_review.open_when_playable = false;
    g_review.frames_until_pause = 0;
    g_review.destination = task;
    // The trip is given up after 60 seconds (60000 ms of SDL ticks).
    g_review.deadline = SDL_GetTicks() + 60000;
    g_review.travel_started = false;
    g_review.message = "Opening level " + std::to_string(task.level) + "...";
    // The old view is let go and the game unpaused so the level can load.
    release_review_camera();
    s.paused = false;
}

// Grows the feedback string when ImGui's text box needs more room; the box's resize callback.
// Returns 0, which ImGui ignores.
int resize_feedback(ImGuiInputTextCallbackData* data) {
    auto& feedback = *static_cast<std::string*>(data->UserData);

    feedback.resize(static_cast<std::size_t>(data->BufTextLen));
    data->Buf = feedback.data();
    return 0;
}

// Asks the game to start a new game in the task's level from the front end, or to travel there
// from a level, given the game's `phase`; a refusal ends the trip with a message.
void start_trip(const openrac_game_play& play, int phase, const ReviewTask& task) {
    // From the front end a new game starts in the level; in a level the game travels there.
    const bool started = phase == OPENRAC_GAME_PHASE_FRONT_END
                             ? play.start(task.level, nullptr, 0) != 0
                             : play.travel(task.level) != 0;

    // The game took the request; the next calls wait for the level.
    if (started) {
        g_review.travel_started = true;
    } else {
        // The game refused the request.
        g_review.message = "The game refused to open this level.";
        g_review.destination.reset();
    }
}

}  // namespace

bool meat_proxy_review_skips_scenes() {
    return s.meat_proxy_review || g_review.destination.has_value();
}

void meat_proxy_review_update() {
    // Some games have a separate native skip for their arrival scene.
    const auto* tools = openrac_game_tools_host;

    if (meat_proxy_review_skips_scenes() && tools && tools->end_scene) {
        tools->end_scene();
    }

    if (g_review.frames_until_pause > 0 && --g_review.frames_until_pause == 0
        && s.meat_proxy_review) {
        s.paused = true;
        g_review.message = "View ready. Gameplay paused.";
        log::info("meat proxy review: paused at review stop");
    }

    const bool pending_first_view = g_review.open_when_playable && !g_review.tasks.empty();

    // Nothing to do without a first view to open or a trip under way.
    if (!pending_first_view && !g_review.destination) {
        return;
    }

    const auto* play = openrac_game_play_host;
    std::int32_t level = -1;
    const int phase = play->phase(&level);

    // The file's open_first opens the first task once the game is playing.
    if (pending_first_view && phase == OPENRAC_GAME_PHASE_PLAYING) {
        open_view(g_review.tasks.front());
    }

    // No trip under way.
    if (!g_review.destination) {
        return;
    }

    const auto& task = *g_review.destination;

    const bool playing_destination = level == task.level && phase == OPENRAC_GAME_PHASE_PLAYING;
    // The game can report the new level before the camera overlay has seen its first world tick.
    // Applying a saved pose earlier lets the overlay discard it as a pose for another level.
    const bool camera_ready = s.level == task.level && (s.draws & kLevelLayers) != 0;

    if (playing_destination && (!task.camera || camera_ready)) {
        // The guest chunk loader may pump frames during its disc read.
        const auto destination = std::move(*g_review.destination);

        g_review.destination.reset();
        finish_view(destination);
        return;
    }

    // The level did not become playable in time.
    if (SDL_GetTicks() >= g_review.deadline) {
        g_review.message = "Timed out waiting for the level to be playable.";
        g_review.destination.reset();
        return;
    }

    // Freecam suppresses the game's pad input, including the landing skip. Re-enable it
    // at the saved pose once the destination is playable.
    set_freecam_enabled(false);

    // Wait while the trip is on its way, a level loads, or the destination plays a scene.
    if (playing_destination || g_review.travel_started || phase == OPENRAC_GAME_PHASE_LOADING
        || phase == OPENRAC_GAME_PHASE_NONE
        || (level == task.level && phase == OPENRAC_GAME_PHASE_SCENE)) {
        return;
    }

    start_trip(*play, phase, task);
}

namespace {
// Reads the queue file when the window first draws, or again when Reload JSON is pressed.
// `level_count` is the game's number of levels, the limit of a task's level.
void read_queue_file(int level_count) {
    const bool first_load = !g_review.loaded;

    // The file is read once when the window first draws, and again on Reload JSON.
    if (!g_review.loaded || ImGui::Button("Reload JSON")) {
        g_review.loaded = true;
        bool open_first = false;

        // A failed read keeps the tasks loaded before; the message says why.
        if (load_review_tasks(level_count, g_review.tasks, open_first, g_review.message)) {
            g_review.message.clear();

            // open_first counts on the first read, or while a first view is still waiting.
            if (first_load || g_review.open_when_playable) {
                g_review.open_when_playable = open_first && !g_review.tasks.empty();
            }
        }
    }
}

// Draws the task combo, every task with its verdict, and moves `selected` to a task clicked.
void draw_task_combo(std::vector<ReviewTask>::iterator& selected) {
    // The combo lists every task with its verdict.
    if (ImGui::BeginCombo("Task", selected->title.c_str())) {
        const bool opening = ImGui::IsWindowAppearing();

        // Each task is a row; the selected one is scrolled to when the list opens.
        for (auto item = g_review.tasks.begin(); item != g_review.tasks.end(); ++item) {
            const auto& task = *item;

            ImGui::PushID(task.id.c_str());
            // A task with no verdict yet shows as Pending.
            const std::string label =
                task.title + " [" + (task.verdict.empty() ? "Pending" : task.verdict) + "]";
            const bool is_selected = task.id == g_review.selected;

            // Clicking a row selects that task.
            if (ImGui::Selectable(label.c_str(), is_selected)) {
                selected = item;
                g_review.selected = task.id;
            }

            // The selected row is scrolled into view when the list opens.
            if (opening && is_selected) {
                ImGui::SetScrollHereY();
            }

            ImGui::PopID();
        }

        ImGui::EndCombo();
    }
}

// Reads the queue file the first time or on Reload, draws the path, the status and the task combo,
// and returns the selected task, or the end of the list when there is none.
auto draw_task_list(int level_count) {
    read_queue_file(level_count);

    // The path is UTF-8; ImGui takes it as char text.
    const auto path = review_queue_path().u8string();

    ImGui::TextWrapped("%s", reinterpret_cast<const char*>(path.c_str()));

    // The status line is shown only when there is one.
    if (!g_review.message.empty()) {
        ImGui::TextWrapped("%s", g_review.message.c_str());
    }

    auto selected =
        std::find_if(g_review.tasks.begin(), g_review.tasks.end(), [](const ReviewTask& task) {
            return task.id == g_review.selected;
        });

    // The selected id is not in the list, as at the start or after a reload.
    if (selected == g_review.tasks.end()) {
        // An empty queue has no task to select.
        if (g_review.tasks.empty()) {
            // Without an error, say the queue is empty.
            if (g_review.message.empty()) {
                ImGui::TextUnformatted("No review tasks.");
            }

            return selected;
        }

        // The first task is selected by default.
        selected = g_review.tasks.begin();
        g_review.selected = selected->id;
    }

    draw_task_combo(selected);

    return selected;
}

// Draws the buttons that open the task's view, give the camera back, and save the current camera.
void draw_camera_controls(const Shown& shown, const openrac_game_play& play, ReviewTask& task) {
    // The view buttons are greyed out while a trip is under way.
    ImGui::BeginDisabled(g_review.destination.has_value());

    // Starts the trip to the task's level and view.
    if (ImGui::Button("Open view")) {
        open_view(task);
    }

    ImGui::SameLine();

    // Gives the camera back to the game.
    if (ImGui::Button("Return to gameplay")) {
        release_review_camera();
    }

    ImGui::EndDisabled();
    std::int32_t playing_level = -1;

    // The camera can be saved only when no trip runs and the task's level is playing with a camera.
    const bool can_save_camera =
        !g_review.destination && shown.camera != nullptr && shown.camera_level == task.level
        && play.phase(&playing_level) == OPENRAC_GAME_PHASE_PLAYING && playing_level == task.level;
    ImGui::BeginDisabled(!can_save_camera);

    // Saves the camera now shown as the task's view.
    if (ImGui::Button("Save current camera")) {
        save_review_camera(
            task, shown.camera->position, camera_forward(*shown.camera), g_review.message
        );
    }

    ImGui::EndDisabled();

    // A greyed-out save button says why when hovered.
    if (!can_save_camera && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("Open the task's level before saving its camera.");
    }
}

// Draws the feedback box and the buttons that save the verdict and feedback.
void draw_feedback(ReviewTask& task) {
    ImGui::TextUnformatted("Feedback");
    // The box writes into the string's own storage, grown by resize_feedback; +1 is the terminator.
    ImGui::InputTextMultiline(
        "##feedback",
        task.feedback.data(),
        task.feedback.capacity() + 1,
        ImVec2(-1, dp(65.0f)),
        ImGuiInputTextFlags_CallbackResize,
        resize_feedback,
        &task.feedback
    );

    // Yay saves a positive verdict with the feedback.
    if (ImGui::Button("Yay")) {
        save_review(task, "yay", g_review.message);
    }

    ImGui::SameLine();

    // Nay saves a negative verdict with the feedback.
    if (ImGui::Button("Nay")) {
        save_review(task, "nay", g_review.message);
    }

    ImGui::SameLine();

    // Save feedback keeps the verdict and saves the text.
    if (ImGui::Button("Save feedback")) {
        save_review(task, task.verdict, g_review.message);
    }
}

// Draws Delete task and its confirm dialog. True when the task was deleted from the file.
bool draw_delete_task(const ReviewTask& task) {
    // Deleting is greyed out while a trip is under way.
    ImGui::BeginDisabled(g_review.destination.has_value());

    // The delete asks for a confirmation first.
    if (ImGui::Button("Delete task")) {
        ImGui::OpenPopup("Delete review task?");
    }

    ImGui::EndDisabled();
    bool deleted = false;

    // The confirmation dialog, open after Delete task was clicked.
    if (ImGui::BeginPopupModal("Delete review task?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("Delete this task and its saved feedback?");
        ImGui::TextUnformatted(task.title.c_str());

        // Cancel closes the dialog and keeps the task.
        if (ImGui::Button("Cancel")) {
            ImGui::CloseCurrentPopup();
        }

        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();

        // Delete removes the task from the file and closes the dialog.
        if (ImGui::Button("Delete")) {
            deleted = delete_review_task(task, g_review.message);
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
    }

    return deleted;
}

// Draws the Previous view and Next view buttons, which step `selected` and open its view, and the
// task's place in the queue.
void draw_task_steps(std::vector<ReviewTask>::iterator& selected) {
    // Previous view is greyed out during a trip or on the first task.
    ImGui::BeginDisabled(g_review.destination.has_value() || selected == g_review.tasks.begin());

    // Steps to the task before and opens its view.
    if (ImGui::Button("Previous view")) {
        --selected;
        g_review.selected = selected->id;
        open_view(*selected);
    }

    ImGui::EndDisabled();
    ImGui::SameLine();
    // Next view is greyed out during a trip or on the last task.
    ImGui::BeginDisabled(
        g_review.destination.has_value() || std::next(selected) == g_review.tasks.end()
    );

    // Steps to the task after and opens its view.
    if (ImGui::Button("Next view")) {
        ++selected;
        g_review.selected = selected->id;
        open_view(*selected);
    }

    ImGui::EndDisabled();
    ImGui::SameLine();
    // The task's place in the queue, counted from 1.
    ImGui::Text(
        "%zu / %zu",
        static_cast<std::size_t>(selected - g_review.tasks.begin()) + 1,
        g_review.tasks.size()
    );
}

// Takes the deleted task `selected` out of the list and selects the task after it, or the one
// before when it was the last.
void forget_task(std::vector<ReviewTask>::iterator selected) {
    const auto next = g_review.tasks.erase(selected);

    // The task after the deleted one becomes selected.
    if (next != g_review.tasks.end()) {
        g_review.selected = next->id;
    } else {
        // The last task was deleted: the one before it, or none, becomes selected.
        g_review.selected = g_review.tasks.empty() ? "" : g_review.tasks.back().id;
    }

    g_review.message = "Task deleted.";
}

// Draws the whole window: the task list, the step buttons, the task's details and its controls.
void draw_review(const Shown& shown) {
    const auto* play = openrac_game_play_host;

    // Review trips need the game's phase, start and travel.
    if (!play || !play->phase || !play->start || !play->travel) {
        ImGui::TextUnformatted("Level travel is unavailable in this game.");
        return;
    }

    auto selected = draw_task_list(play->levels);

    // draw_task_list has shown why there is no task.
    if (selected == g_review.tasks.end()) {
        return;
    }

    draw_task_steps(selected);
    auto& task = *selected;

    ImGui::PushID(task.id.c_str());
    // A task with no verdict yet shows as Pending.
    ImGui::Text(
        "Level %d | %s", task.level, task.verdict.empty() ? "Pending" : task.verdict.c_str()
    );
    ImGui::TextWrapped("%s", task.description.c_str());
    draw_camera_controls(shown, *play, task);
    draw_feedback(task);
    ImGui::SameLine();
    const bool deleted = draw_delete_task(task);

    ImGui::PopID();

    // A deleted task leaves the list; the selection moves to the task after it.
    if (deleted) {
        forget_task(selected);
    }
}
}  // namespace

void meat_proxy_review_window(const Shown& shown) {
    // The window shows only while the developer switch is on.
    if (!s.meat_proxy_review) {
        return;
    }

    // The window first opens at 410 by 360 dp.
    ImGui::SetNextWindowSize(ImVec2(dp(410), dp(360)), ImGuiCond_FirstUseEver);

    // A collapsed window draws nothing.
    if (ImGui::Begin("Meat Proxy Review", &s.meat_proxy_review)) {
        draw_review(shown);
    }

    ImGui::End();
}

}  // namespace openrac::frontend::debug_overlay
