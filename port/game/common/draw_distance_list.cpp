// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The draw distance list's reader: splits the TSV into rows and fields and checks each row.

#include "game/common/draw_distance_list.h"

#include <algorithm>
#include <charconv>
#include <format>

namespace openrac::host {

namespace {

// Returns the pieces of `line` between each `by`, empty pieces kept, so a row's field count shows.
std::vector<std::string_view> split(std::string_view line, char by) {
    std::vector<std::string_view> parts;

    // Ends after the piece with no `by` after it.
    for (;;) {
        const auto at = line.find(by);

        parts.push_back(line.substr(0, at));

        // The last piece has no separator after it.
        if (at == std::string_view::npos) {
            return parts;
        }

        line.remove_prefix(at + 1);
    }
}

}  // namespace

DrawDistanceList::DrawDistanceList(std::string_view tsv) {
    int number = 0;

    // Each line is one row; its number is counted for the error messages.
    for (std::string_view line : split(tsv, '\n')) {
        ++number;

        // A file saved with Windows line ends still reads the same.
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }

        // Blank lines and # comments are not rows.
        if (line.empty() || line.front() == '#') {
            continue;
        }

        const auto fields = split(line, '\t');
        int class_id = 0;

        const auto [end, error] =
            std::from_chars(fields[0].data(), fields[0].data() + fields[0].size(), class_id);

        // A row needs four fields and a whole, non-negative class number in the first.
        if (fields.size() != 4 || error != std::errc{} || end != fields[0].data() + fields[0].size()
            || class_id < 0) {
            m_errors.push_back(std::format("line {}: needs class, levels, name, reason", number));
            continue;
        }

        // Levels, name and reason must each say something.
        if (std::any_of(fields.begin() + 1, fields.end(), [](auto f) { return f.empty(); })) {
            m_errors.push_back(std::format("line {}: an empty field", number));
            continue;
        }

        // Each class may be listed once; a second row for it is reported and left out.
        if (has(class_id)) {
            m_errors.push_back(std::format("line {}: class {} is listed twice", number, class_id));
            continue;
        }

        // Inserted in order so has() can binary search.
        m_classes.insert(std::upper_bound(m_classes.begin(), m_classes.end(), class_id), class_id);
    }
}

bool DrawDistanceList::has(int class_id) const {
    return std::binary_search(m_classes.begin(), m_classes.end(), class_id);
}

}  // namespace openrac::host
