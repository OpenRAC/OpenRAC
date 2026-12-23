/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 the OpenRAC contributors
 *
 * Flights through the multiplayer maps. The eye and its aim travel along separate splines
 * on one clock. Measuring distance along the eye's path keeps long spans from speeding up. */
#include "mp_backdrop.h"

#include <math.h>

/* Four spans, each measured in 32 steps. */
enum {
    SPANS = 4,
    STEPS = 32,
    SAMPLES = SPANS * STEPS
};

/* Eye, then point of interest. Positions are in the exported terrain's coordinates.
 * Hold the horizon level and leave space for the menu in the middle of the picture. */
// clang-format off
static const float FLIGHTS[][SPANS + 1][6] = {
    /* Bakisi Isles. Rise over the lookout toward the two bridges. */
    {{323, 369, 224, 452, 404, 208},
     {331, 362, 227, 459, 410, 208},
     {340, 359, 230, 465, 418, 206},
     {350, 360, 232, 469, 427, 205},
     {361, 364, 233, 470, 436, 205}},
    /* Hoven Gorge. Follow the crossing between the ice walls. */
    {{321, 251, 106, 224, 230, 82},
     {320, 261, 110, 224, 234, 82},
     {315, 270, 113, 224, 238, 81},
     {307, 278, 114, 222, 240, 80},
     {297, 284, 113, 220, 244, 79}},
    /* Outpost X12. Cross the rim with the blue towers above the canyon. */
    {{300, 297, 137, 508, 174, 120},
     {311, 303, 133, 507, 179, 121},
     {324, 306, 130, 505, 184, 121},
     {338, 306, 129, 500, 189, 120},
     {351, 303, 130, 495, 194, 119}},
    /* Korgon Outpost. Follow the hillside toward the domes. */
    {{287, 411, 135, 409, 375, 117},
     {294, 418, 130, 411, 372, 116},
     {303, 422, 126, 414, 369, 114},
     {314, 423, 123, 417, 366, 112},
     {325, 421, 121, 422, 363, 110}},
    /* Metropolis. Look down the causeway, then up to the skyline. */
    {{694, 299, 380, 782, 378, 351},
     {703, 289, 376, 782, 385, 352},
     {714, 283, 374, 781, 391, 353},
     {726, 281, 373, 778, 397, 354},
     {739, 283, 373, 775, 400, 356}},
    /* Blackwater City. Descend over the green lights of the central bridge. */
    {{210, 378, 105, 228, 276, 85},
     {216, 369, 102, 225, 271, 86},
     {221, 359, 99, 221, 265, 88},
     {224, 348, 97, 217, 259, 90},
     {225, 337, 96, 214, 254, 92}},
    /* Command Center. A shallow arc inside the circular control room. */
    {{346, 360, 39, 319, 368, 38},
     {343, 362, 39, 318, 367, 38},
     {340, 365, 38, 317, 365, 38},
     {337, 368, 38, 316, 364, 38},
     {334, 370, 39, 315, 363, 38}},
    /* Blackwater Docks. Round the illuminated pier and its pipework. */
    {{184, 224, 118, 249, 208, 108},
     {187, 229, 119, 253, 206, 107},
     {191, 234, 120, 257, 204, 106},
     {196, 238, 121, 261, 202, 105},
     {202, 241, 122, 265, 200, 104}},
    /* Aquatos Sewers. Stay inside the pipe through its blue light rings. */
    {{400.5f, 311, 943.5f, 402, 365, 944},
     {400.7f, 315, 943.2f, 402, 369, 944},
     {401, 320, 943, 402, 373, 944},
     {401.4f, 325, 943.1f, 401, 377, 944},
     {401.6f, 330, 943.5f, 401, 381, 944}},
    /* Marcadia Palace. Sweep past the courtyard fountain under the stars. */
    {{466, 876, 121, 489, 906, 120},
     {472, 873, 122, 483, 906, 121},
     {480, 872, 123, 477, 905, 122},
     {488, 873, 123, 471, 903, 122},
     {494, 876, 122, 465, 900, 121}}
};
// clang-format on

/* Evaluate the three coordinates of one uniform Catmull-Rom spline. Continue the first and
 * last tangents in a straight line so speed stays well defined at the ends. */
static void spline(int map, float u, int offset, float out[3]) {
    /* At the last key use the end of the last span. */
    const int i = u < SPANS ? (int)u : SPANS - 1;
    const float t = u - (float)i;

    const float (*keys)[6] = FLIGHTS[map];

    for (int axis = 0; axis < 3; ++axis) {
        const int k = offset + axis;
        const float b = keys[i][k];
        const float c = keys[i + 1][k];
        /* Use half the difference between neighbours for the inner tangents. */
        const float m = i == 0 ? c - b : (c - keys[i - 1][k]) * 0.5f;
        const float n = i == SPANS - 1 ? c - b : (keys[i + 2][k] - b) * 0.5f;

        /* Cubic Hermite form of the segment. */
        out[axis] = b + t * (m + t * (3 * (c - b) - 2 * m - n + t * (2 * (b - c) + m + n)));
    }
}

/* Build just the current path's arc length table, once on each change of map. */
static void measure(int map, float distance[SAMPLES + 1]) {
    float points[2][3];

    spline(map, 0, 0, points[0]);
    distance[0] = 0;

    for (int i = 1; i <= SAMPLES; ++i) {
        spline(map, (float)i / STEPS, 0, points[i % 2]);
        float squared = 0;

        for (int axis = 0; axis < 3; ++axis) {
            const float d = points[1][axis] - points[0][axis];

            squared += d * d;
        }

        distance[i] = distance[i - 1] + sqrtf(squared);
    }
}

void rac3_backdrop_camera(int level, float progress, float eye[3], float target[3]) {
    static int measured = -1;
    static float distance[SAMPLES + 1];

    /* A bad test selection cannot index outside the table. */
    const int map = level >= RAC3_BACKDROP_FIRST && level <= RAC3_BACKDROP_LAST
                        ? level - RAC3_BACKDROP_FIRST
                        : 0;

    /* The window displays one flight at a time. */
    if (measured != map) {
        measure(map, distance);
        measured = map;
    }

    const float at = distance[SAMPLES] * fminf(1, fmaxf(0, progress));
    int lo = 0;
    int hi = SAMPLES;

    while (lo + 1 < hi) {
        const int mid = (lo + hi) / 2;

        /* Keep the two samples enclosing the wanted distance. */
        if (distance[mid] <= at) {
            lo = mid;
        } else {
            hi = mid;
        }
    }

    const float u = ((float)lo + (at - distance[lo]) / (distance[hi] - distance[lo])) / STEPS;

    spline(map, u, 0, eye);
    spline(map, u, 3, target);
}
