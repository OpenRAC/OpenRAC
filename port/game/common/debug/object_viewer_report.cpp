// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// Numeric viewer state for agent diagnostics; no extracted mesh or texture assets are written.
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>

#include "debug/overlay.h"

namespace openrac::frontend::debug_overlay {
namespace {
// Returns `text` as a JSON string: quotes and backslashes escaped, control bytes as \u escapes.
std::string quote(std::string_view text) {
    std::string out = "\"";
    // Hexadecimal digits for the \u escapes.
    constexpr char kHex[] = "0123456789abcdef";

    // Bytes at 0x80 and above are UTF-8 and pass through as they are.
    for (const unsigned char c : text) {
        // Quote and backslash are the two printing characters JSON escapes.
        if (c == '"' || c == '\\') {
            out += '\\';
            out += char(c);
        } else if (c < 32) {
            // Control bytes below 32 have no plain form in JSON: \u00 and two hex digits.
            out += "\\u00";
            out += kHex[c >> 4];
            out += kHex[c & 15];
        } else {
            out += char(c);
        }
    }

    return out + '"';
}

// Writes `v` to `out` as a JSON array of three numbers.
void vector(std::ostream& out, const renderer::Vec3& v) {
    out << '[' << v[0] << ',' << v[1] << ',' << v[2] << ']';
}

#ifdef OPENRAC_LIGHT_AUTHORING
// Local authored values and their current bone-resolved preview positions are both inspectable.
void light_report(std::ostream& out) {
    const auto& p = s.object_viewer;

    out << "[";

    // One object per light of the selected object, in list order.
    for (std::size_t i = 0; i < p.lights.size(); ++i) {
        const auto& attached = p.lights[i];
        const auto& light = attached.light;

        // Lights after the first are preceded by a comma.
        out << (i ? "," : "") << "{\"name\":" << quote(attached.name)
            << ",\"bone\":" << quote(attached.bone) << ",\"enabled\":" << attached.enabled
            << ",\"type\":" << quote(light.spot ? "spot" : "point") << ",\"position\":";
        vector(out, light.position);
        out << ",\"direction\":";
        vector(out, light.direction);
        out << ",\"colour\":";
        vector(out, light.colour);
        out << ",\"intensity\":" << light.intensity << ",\"range\":" << light.range;
        const int joint = enhanced::attached_light_joint(attached, p.renderer.mesh().bones);

        // A light whose bone is missing (-2), or no selection, has no preview position.
        const auto frame = !p.selected || joint == -2
                               ? std::nullopt
                               : scene::preview_attachment(p.renderer.mesh(), joint);

        // The preview position is written only when the light has a frame in the pose shown.
        if (frame) {
            out << ",\"preview_position\":";
            vector(out, renderer::transform_point(*frame, light.position));
        }

        out << '}';
    }

    out << ']';
}
#endif
// Prefer the primary authoring error, then attachment errors, then a rendering failure.
std::string_view viewer_error() {
    const auto& p = s.object_viewer;

    // The first error that is set wins.
    if (!p.error.empty()) {
        return p.error;
    }

    // A light authoring error comes after the viewer's own.
    if (!p.light_error.empty()) {
        return p.light_error;
    }

    return p.draw_error;
}
}  // namespace

// Only visible controls are exported; stale or clipped widget positions cannot be clicked accidentally.
void remember_object_control(std::string_view key) {
    // A control scrolled out of view or clipped has no place to click.
    if (!ImGui::IsItemVisible()) {
        return;
    }

    const auto low = ImGui::GetItemRectMin();
    const auto high = ImGui::GetItemRectMax();

    s.object_viewer.controls[std::string(key)] = {low.x, low.y, high.x - low.x, high.y - low.y};
}

bool object_viewer_button(const char* label, const char* key) {
    const bool pressed = ImGui::Button(label);

    remember_object_control(key);
    return pressed;
}

bool object_viewer_combo(const char* label, int* value, const char* options, const char* key) {
    const bool changed = ImGui::Combo(label, value, options);

    remember_object_control(key);
    return changed;
}

void write_object_viewer_report() {
    auto& p = s.object_viewer;
    std::ostringstream out;
#ifdef OPENRAC_LIGHT_AUTHORING
    std::size_t dirty = 0;

    // The report counts the object types with unsaved edits over all profiles.
    for (const auto& [path, catalog] : p.drafts) {
        dirty += catalog.objects.size();
    }
#endif
    out.imbue(std::locale::classic());
    // Schema 2 of the report; numbers have 9 digits, enough to read a float back exactly.
    out << std::setprecision(9) << std::boolalpha << "{\"schema\":2,\"tick\":" << s.tick
        << ",\"open\":" << p.open << ",\"selected\":" << p.selected << ",\"frozen\":" << p.frozen
        << ",\"pose_tick\":" << p.pose_tick << ",\"pose_mode\":" << p.pose_mode
        << ",\"selection\":" << scene::picker_report_json(p.selection, p.selected, s.game);
#ifdef OPENRAC_LIGHT_AUTHORING
    out << ",\"object_key\":" << quote(p.key)
        << ",\"profile\":" << quote(enhanced::object_light_path_text(p.profile_path))
        << ",\"dirty_objects\":" << dirty << ",\"selected_light\":" << p.selected_light
        << ",\"lights\":";
    light_report(out);
#endif
    out << ",\"orbit\":{\"yaw\":" << p.orbit.yaw << ",\"pitch\":" << p.orbit.pitch
        << ",\"distance\":" << p.orbit.distance << ",\"focus\":";
    vector(out, p.orbit.focus);
    out << "},\"image\":[" << p.image_low.x << ',' << p.image_low.y << ',' << p.image_size.x << ','
        << p.image_size.y << "]"
        << ",\"controls\":{";
    bool first = true;

    // The rectangle of each control drawn this frame: x, y, width and height in pixels.
    for (const auto& [key, rect] : p.controls) {
        out << (first ? "" : ",") << quote(key) << ":[" << rect[0] << ',' << rect[1] << ','
            << rect[2] << ',' << rect[3] << ']';
        first = false;
    }

    out << "},\"error\":" << quote(viewer_error()) << "}\n";
    // The report goes to object-viewer.json in the working folder, replaced each time.
    std::ofstream file("object-viewer.json", std::ios::trunc);

    file << out.str();
    file.flush();

    // The stream's state covers the write and the flush.
    if (!file) {
        p.error = "Could not write object-viewer.json in the game's working folder.";
    }

    p.report_at = ImGui::GetTime();
}
}  // namespace openrac::frontend::debug_overlay
