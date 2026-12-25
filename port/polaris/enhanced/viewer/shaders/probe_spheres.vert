#version 410 core
// SPDX-License-Identifier: GPL-3.0-or-later
layout(location = 0) in vec4 centre_radius;
layout(location = 1) in vec3 status_colour;
uniform mat4 view_projection;
out vec3 v_normal;
out vec3 v_colour;
const ivec2 corners[6] =
    ivec2[6](ivec2(0, 0), ivec2(1, 0), ivec2(1, 1), ivec2(0, 0), ivec2(1, 1), ivec2(0, 1));

void main() {
    const int longitude = 12, latitude = 8;
    int cell = gl_VertexID / 6;
    ivec2 at = ivec2(cell % longitude, cell / longitude) + corners[gl_VertexID % 6];
    float azimuth = float(at.x) * 6.28318530718 / float(longitude);
    float polar = float(at.y) * 3.14159265359 / float(latitude);
    v_normal = vec3(sin(polar) * cos(azimuth), sin(polar) * sin(azimuth), cos(polar));
    v_colour = status_colour;
    gl_Position = view_projection * vec4(centre_radius.xyz + v_normal * centre_radius.w, 1.0);
}
