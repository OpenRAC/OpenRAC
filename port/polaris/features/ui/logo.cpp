// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The logo's code (logo.h): the launcher's SVG paths, held in the file's own units, cut into
// straight loops and filled into a coverage mask at the asked height.

#include "polaris/features/ui/logo.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <span>

namespace openrac::renderer::ui::logo {
namespace {

// The paths in the file's own units: a tenth of a point, y up, under translate(0 768) and
// scale(0.1 -0.1). Only M, m, c, l and z occur.
constexpr std::array kMark = {
    "M710 5893 c0 -45 57 -267 100 -390 22 -62 37 -113 33 -113 -3 0 -50 36 -105 81 -90 73 -98 78 "
    "-92 52 16 -62 87 -248 163 -426 192 -446 376 -760 586 -1001 132 -151 348 -325 543 -437 46 -26 "
    "79 -49 75 -52 -4 -3 -42 -15 -83 -27 l-75 -23 61 -29 c33 -15 84 -34 112 -40 29 -7 52 -17 52 "
    "-23 -1 -5 -14 -26 -31 -45 l-30 -35 88 -5 87 -5 -32 -27 c-41 -34 -123 -65 -219 -81 l-77 -12 "
    "114 -59 c63 -32 116 -59 117 -60 1 0 -5 -28 -13 -61 -7 -33 -14 -103 -13 -155 l0 -95 78 162 "
    "c87 179 90 182 203 207 69 16 208 27 208 16 0 -4 -19 -13 -42 -19 -140 -42 -298 -157 -298 -216 "
    "0 -55 12 -58 64 -15 27 22 53 40 60 40 6 0 38 -22 71 -48 231 -187 531 -302 828 -319 l117 -6 0 "
    "230 c0 221 1 232 27 314 26 81 27 94 31 365 l4 282 -32 103 c-44 148 -55 274 -41 494 6 99 11 "
    "284 12 410 l2 230 -34 -3 c-69 -7 -331 -80 -325 -91 5 -7 136 -496 136 -506 0 -3 -8 -4 -17 -2 "
    "-10 3 -35 8 -55 11 l-37 7 59 -168 c32 -92 66 -188 74 -212 9 -24 15 -46 13 -48 -2 -2 -52 68 "
    "-109 154 -58 87 -142 206 -186 265 -44 60 -77 110 -74 112 4 2 33 7 65 11 31 4 57 10 57 14 0 5 "
    "-77 131 -144 234 -12 18 -60 -6 -99 -33 -32 -22 -62 -40 -67 -40 -9 0 -191 97 -261 139 l-37 22 "
    "-65 -168 c-78 -199 -96 -258 -132 -423 -34 -158 -38 -165 -60 -115 -96 228 -115 283 -140 417 "
    "-30 168 -30 302 1 480 6 33 4 38 -25 53 -17 8 -34 10 -44 9 -10 2 -104 72 -144 96 l-148 88 -42 "
    "-100 c-24 -55 -43 -111 -43 -124 0 -44 49 -232 86 -331 20 -54 60 -149 90 -210 29 -62 51 -113 "
    "48 -113 -7 0 -156 191 -228 293 -38 53 -71 95 -74 92 -3 -2 -17 -62 -32 -132 -19 -87 -30 -122 "
    "-35 -108 -4 11 -24 58 -45 105 -51 112 -104 290 -125 419 -14 81 -16 135 -12 240 4 75 10 152 "
    "15 171 l8 35 -105 70 c-141 94 -204 139 -276 195 -84 66 -85 66 -85 33z m1959 -2058 l72 -60 "
    "-36 -29 c-19 -15 -40 -36 -45 -46 -8 -15 -5 -15 31 3 46 23 90 18 140 -16 91 -61 37 -187 -81 "
    "-187 -45 0 -72 11 -107 43 l-23 20 0 -24 c0 -38 60 -130 105 -160 124 -85 317 -51 382 65 10 18 "
    "13 18 31 5 11 -8 47 -33 81 -57 34 -24 60 -49 58 -55 -6 -19 -131 -67 -214 -83 -357 -68 -603 "
    "109 -580 416 5 62 45 221 64 253 5 8 15 1 122 -88z",
    "M3440 4850 l0 -220 103 0 c152 0 259 -31 393 -115 320 -200 432 -679 237 -1015 -47 -80 -198 "
    "-233 -275 -279 -124 -72 -257 -111 -385 -111 l-73 0 0 -240 0 -240 64 0 c163 0 425 76 583 170 "
    "138 82 184 117 281 212 113 111 193 219 252 342 94 194 126 353 117 595 -9 271 -76 467 -229 "
    "673 -130 177 -366 338 -579 398 -118 33 -245 50 -371 50 l-118 0 0 -220z",
};
constexpr std::array kName = {
    "M5268 4295 l-107 -13 -156 -88 -155 -88 0 -733 c0 -403 1 -733 3 -733 2 0 75 38 162 84 l160 84 "
    "3 600 2 600 28 6 c88 18 179 28 267 29 83 1 108 -2 148 -21 40 -18 51 -29 72 -75 47 -102 56 "
    "-295 19 -425 -19 -69 -72 -128 -128 -143 -22 -6 -79 -9 -126 -7 -70 3 -95 9 -134 31 -27 15 -49 "
    "27 -50 27 -2 0 15 -130 32 -245 7 -47 10 -51 47 -64 61 -22 313 -21 386 2 158 49 263 174 305 "
    "362 26 118 24 362 -5 468 -49 185 -155 300 -316 342 -73 19 -301 19 -457 0z",
    "M6581 4294 c-90 -19 -162 -57 -229 -119 -121 -112 -173 -253 -175 -470 -1 -106 3 -145 22 -210 "
    "31 -110 73 -184 142 -250 99 -94 211 -133 409 -142 266 -12 470 39 571 143 l33 34 -80 82 c-43 "
    "46 -83 86 -88 90 -5 3 -25 -4 -45 -17 -72 -47 -160 -65 -315 -65 -194 1 -238 21 -295 140 -24 "
    "52 -26 64 -26 205 0 136 2 155 23 201 48 107 106 134 281 134 135 0 189 -18 215 -69 9 -16 16 "
    "-32 16 -35 0 -3 -99 -55 -220 -116 l-220 -110 24 -52 c39 -89 80 -168 86 -168 3 0 154 76 335 "
    "168 l330 168 -3 40 c-10 120 -63 244 -132 308 -101 95 -212 126 -439 125 -93 0 -182 -6 -220 "
    "-15z",
    "M8019 4300 c-74 -13 -112 -36 -165 -100 -27 -33 -50 -56 -52 -51 -2 5 -6 36 -10 69 l-7 61 -133 "
    "-86 -132 -86 2 -491 3 -491 160 0 160 0 5 370 c4 280 9 378 19 405 36 91 87 125 215 142 110 14 "
    "181 0 223 -45 55 -58 56 -70 61 -489 l4 -388 159 0 159 0 0 403 c0 249 -4 426 -11 463 -24 133 "
    "-99 231 -217 287 -66 31 -69 32 -232 34 -91 1 -186 -2 -211 -7z",
    "M8948 4476 l-88 -94 0 -626 0 -626 165 0 165 0 0 586 0 585 228 -3 c214 -3 230 -4 269 -26 66 "
    "-35 97 -90 101 -178 4 -61 0 -81 -21 -127 -42 -92 -114 -127 -264 -127 l-94 0 -60 -125 c-32 "
    "-69 -59 -129 -59 -135 0 -6 39 -10 98 -10 l98 0 145 -220 144 -220 183 0 184 0 -189 287 c-76 "
    "114 -139 211 -141 214 l25 12 c45 9 151 85 193 138 144 182 119 520 -49 660 -54 45 -167 97 "
    "-246 114 -53 11 -146 15 -385 15 l-315 0 -87 -94z",
    "M10960 4506 c-113 -39 -210 -74 -216 -78 -7 -4 -22 -34 -34 -65 -38 -96 -498 -1171 -515 -1203 "
    "l-16 -30 174 0 173 0 31 73 c16 39 43 105 59 144 l29 73 176 0 175 0 56 130 55 130 -101 2 c-56 "
    "2 -132 3 -171 3 -57 0 -69 3 -67 15 8 42 208 529 216 527 6 -2 58 -122 117 -268 103 -256 184 "
    "-454 287 -704 l50 -120 168 -2 184 0 -12 28 c-3 8 -50 115 -103 239 -53 124 -123 286 -155 360 "
    "-32 74 -104 241 -160 370 -57 129 -122 282 -146 339 -24 57 -45 105 -46 107 -2 1 -95 -30 -208 "
    "-70z",
    "M12390 4594 c-94 -15 -153 -29 -210 -51 -204 -81 -351 -245 -421 -473 -21 -65 -24 -96 -24 -225 "
    "1 -128 4 -161 24 -225 53 -171 152 -305 291 -395 135 -87 273 -124 467 -125 128 0 230 17 323 "
    "54 72 29 180 105 202 145 l-145 250 -61 -51 c-108 -91 -212 -124 -351 -115 -44 3 -102 13 -130 "
    "22 -113 37 -211 130 -256 244 -31 79 -39 263 -14 346 25 87 57 144 112 199 160 161 464 166 633 "
    "9 l60 -55 105 98 c58 54 105 104 105 110 0 14 -86 88 -150 131 -63 42 -171 83 -260 99 -69 12 "
    "-240 17 -300 8z",
};

struct Point {
    double x = 0.0;
    double y = 0.0;
};

using Loop = std::vector<Point>;

// The logo's units to the SVG's: y down, in points.
Point place(double x, double y) {
    return {x * 0.1, 768.0 - y * 0.1};
}

// A path being flattened: where its text is read, the pen, where its loop started and the loop.
struct Pen {
    const char* at = nullptr;  // The next character of the path's text.
    double x = 0.0;            // The pen, across.
    double y = 0.0;            // The pen, down.
    double start_x = 0.0;      // Where the loop started, across.
    double start_y = 0.0;      // Where the loop started, down.
    Loop loop;                 // The loop drawn so far.
};

// Ends the pen's loop, keeping it in `loops` when it encloses something.
void finish(Pen& pen, std::vector<Loop>& loops) {
    // A loop of two points or fewer encloses nothing, so it is dropped.
    if (pen.loop.size() > 2) {
        loops.push_back(pen.loop);
    }

    pen.loop.clear();
}

// Reads the path's next number.
double number(Pen& pen) {
    // NOLINTNEXTLINE(misc-const-correctness): std::strtod writes the end through a char**
    char* end = nullptr;
    const double v = std::strtod(pen.at, &end);

    pen.at = end;

    return v;
}

// A relative cubic curve from the pen, cut into straight pieces.
void curve(Pen& pen) {
    constexpr int kPieces = 12;
    const double x1 = pen.x + number(pen);
    const double y1 = pen.y + number(pen);
    const double x2 = pen.x + number(pen);
    const double y2 = pen.y + number(pen);
    const double x3 = pen.x + number(pen);
    const double y3 = pen.y + number(pen);
    const double x = pen.x;
    const double y = pen.y;

    // The cubic curve is cut into kPieces straight lines.
    for (int i = 1; i <= kPieces; ++i) {
        const double t = static_cast<double>(i) / kPieces;
        const double u = 1.0 - t;

        const double a = u * u * u;
        const double b = 3.0 * u * u * t;
        const double c = 3.0 * u * t * t;
        const double e = t * t * t;

        pen.loop.push_back(
            place(a * x + b * x1 + c * x2 + e * x3, a * y + b * y1 + c * y2 + e * y3)
        );
    }

    pen.x = x3;
    pen.y = y3;
}

// Draws one set of `command`'s arguments; false for a command the logo does not use.
bool draw_command(Pen& pen, char& command, std::vector<Loop>& loops) {
    // The SVG path commands the logo uses; upper case is absolute, lower case relative.
    switch (command) {
        case 'M':
        case 'm': {
            finish(pen, loops);
            const double nx = number(pen);
            const double ny = number(pen);
            pen.x = command == 'M' ? nx : pen.x + nx;
            pen.y = command == 'M' ? ny : pen.y + ny;
            pen.start_x = pen.x;
            pen.start_y = pen.y;
            pen.loop.push_back(place(pen.x, pen.y));
            command = command == 'M' ? 'L' : 'l';  // further pairs are lines
            return true;
        }
        case 'l':
            pen.x += number(pen);
            pen.y += number(pen);
            pen.loop.push_back(place(pen.x, pen.y));
            return true;
        case 'L':
            pen.x = number(pen);
            pen.y = number(pen);
            pen.loop.push_back(place(pen.x, pen.y));
            return true;
        case 'c':
            curve(pen);
            return true;
        default:
            return false;
    }
}

// A path's closed loops, its curves cut into straight pieces.
void flatten(const char* d, std::vector<Loop>& loops) {
    char command = 0;
    Pen pen;

    pen.at = d;

    // The path is read token by token until its end.
    while (*pen.at != '\0') {
        // Spaces and commas only separate numbers.
        while (*pen.at == ' ' || *pen.at == ',') {
            ++pen.at;
        }

        // Trailing separators end the path.
        if (*pen.at == '\0') {
            break;
        }

        // A letter starts a new SVG path command; the numbers after it are its arguments.
        if (std::isalpha(static_cast<unsigned char>(*pen.at))) {
            command = *pen.at++;

            // A close command ends the loop and goes back to its start.
            if (command == 'z' || command == 'Z') {
                finish(pen, loops);
                pen.x = pen.start_x;
                pen.y = pen.start_y;
            }

            continue;
        }

        // A command the logo does not use ends the path, its open loop dropped.
        if (!draw_command(pen, command, loops)) {
            return;
        }
    }

    finish(pen, loops);
}

std::vector<Loop> loops(std::span<const char* const> paths) {
    std::vector<Loop> out;

    // Every path's loops go into one list.
    for (const char* d : paths) {
        flatten(d, out);
    }

    return out;
}

struct Box {
    double left = 1e9;
    double top = 1e9;
    double right = -1e9;
    double bottom = -1e9;

    void add(const std::vector<Loop>& shapes) {
        // The box grows to hold every point of every loop.
        for (const Loop& l : shapes) {
            // Each point of the loop.
            for (const Point& p : l) {
                left = std::min(left, p.x);
                right = std::max(right, p.x);
                top = std::min(top, p.y);
                bottom = std::max(bottom, p.y);
            }
        }
    }
};

// Each pixel's row is cut into kRows lines across; on each, the spans inside the logo (non-zero
// winding, as SVG fills) add the share of each pixel they cover.
constexpr int kRows = 8;

// The loops to fill and where they land: the logo's box, its scale to pixels and the mask's width.
struct Raster {
    std::vector<Loop> shapes;  // Every loop of the logo.
    Box box;                   // Their box.
    double scale = 1.0;        // Pixels a logo unit.
    int width = 0;             // The mask's width in pixels.
};

// Lists in `crossings` where each edge of `raster`'s loops crosses the sample line `sy`, with the
// edge's winding.
void cross(const Raster& raster, double sy, std::vector<std::pair<double, int>>& crossings) {
    const Box& box = raster.box;
    const double scale = raster.scale;

    crossings.clear();

    // Every edge of every loop is tested against the sample line.
    for (const Loop& l : raster.shapes) {
        // Each edge runs from a point to the next, the last closing to the first.
        for (std::size_t i = 0; i < l.size(); ++i) {
            const Point& p = l[i];
            const Point& q = l[(i + 1) % l.size()];

            const double py = (p.y - box.top) * scale + 1.0;
            const double qy = (q.y - box.top) * scale + 1.0;

            // An edge that does not cross the sample line adds nothing.
            if ((py <= sy) == (qy <= sy)) {
                continue;
            }

            const double px = (p.x - box.left) * scale + 1.0;
            const double qx = (q.x - box.left) * scale + 1.0;

            crossings.emplace_back(px + (sy - py) / (qy - py) * (qx - px), py < qy ? 1 : -1);
        }
    }
}

// Adds to `line`, a row of the mask `width` wide, the share of each pixel the spans between
// `crossings` cover where the winding is not zero.
void cover_spans(std::vector<std::pair<double, int>>& crossings, int width, float* line) {
    std::sort(crossings.begin(), crossings.end());
    int winding = 0;

    // Between each pair of crossings, the span is inside when the winding is not zero.
    for (std::size_t i = 0; i + 1 < crossings.size(); ++i) {
        winding += crossings[i].second;

        // A span with zero winding is outside the logo.
        if (winding == 0) {
            continue;
        }

        const double a = std::clamp(crossings[i].first, 0.0, static_cast<double>(width));
        const double b = std::clamp(crossings[i + 1].first, 0.0, static_cast<double>(width));

        // Each pixel the span touches gains the part of it the span covers.
        for (int px = static_cast<int>(a); px < width && px < b; ++px) {
            line[px] +=
                static_cast<float>(std::min(b, px + 1.0) - std::max(a, static_cast<double>(px)));
        }
    }
}

// Returns each pixel's cover of `raster`'s loops, `height` rows, summed over its kRows sample lines.
std::vector<float> cover(const Raster& raster, int height) {
    std::vector<float> out(static_cast<std::size_t>(raster.width) * height, 0.0f);
    std::vector<std::pair<double, int>> crossings;

    // Each row of the mask is filled on its own.
    for (int row = 0; row < height; ++row) {
        float* line = &out[static_cast<std::size_t>(row) * raster.width];

        // Each of the row's kRows sample lines.
        for (int k = 0; k < kRows; ++k) {
            const double sy = row + (k + 0.5) / kRows;

            cross(raster, sy, crossings);
            cover_spans(crossings, raster.width, line);
        }
    }

    return out;
}

}  // namespace

Mask draw(int height, bool with_name) {
    Mask mask;

    // Under three pixels high there is no room for the one-pixel border and the logo.
    if (height < 3) {
        return mask;
    }

    Raster raster;

    raster.shapes = loops(kMark);
    Box mark;

    mark.add(raster.shapes);
    raster.box = mark;
    double name_left = mark.right;

    // The name widens the box and adds its loops to the shapes to fill.
    if (with_name) {
        const std::vector<Loop> name = loops(kName);
        Box n;

        n.add(name);
        raster.box.add(name);
        name_left = (mark.right + n.left) * 0.5;  // the gap between the "O" and the "p"
        raster.shapes.insert(raster.shapes.end(), name.begin(), name.end());
    }

    const Box& box = raster.box;
    const double scale = (height - 2) / (box.bottom - box.top);

    raster.scale = scale;
    mask.height = height;
    mask.width = static_cast<int>(std::ceil((box.right - box.left) * scale)) + 2;
    raster.width = mask.width;
    mask.name_x =
        with_name ? static_cast<int>(std::lround((name_left - box.left) * scale)) + 1 : mask.width;
    const std::vector<float> covered = cover(raster, height);

    mask.alpha.resize(covered.size());

    // Each pixel's cover is the mean of its sample lines, as an alpha byte.
    for (std::size_t i = 0; i < covered.size(); ++i) {
        mask.alpha[i] = static_cast<std::uint8_t>(
            std::lround(std::clamp(covered[i] / kRows, 0.0f, 1.0f) * 255.0f)
        );
    }

    return mask;
}

}  // namespace openrac::renderer::ui::logo
