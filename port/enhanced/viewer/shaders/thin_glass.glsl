// SPDX-License-Identifier: GPL-3.0-or-later
uniform vec4 object_glass_transmission; // Linear tint and clear transmission fraction.
uniform vec2 object_glass_texture; // Base colour strength and texture alpha enable.
vec4 thin_glass_surface() {
    vec4 texel = vec4(1.);
    if (cutout != 0 || any(greaterThan(object_glass_texture, vec2(0.)))) {
        texel = sample_upscaled_texture_colours(v_uv);
    }
    float coverage = v_colour.a * material_colour.a;
    if (cutout != 0 || object_glass_texture.y > 0.) {
        coverage *= texel.a;
    }
    if (cutout != 0 && coverage < .02) discard;
    vec3 eye_view = -(view * vec4(v_world_position, 1.)).xyz;
    vec3 eye = probe_unit(transpose(mat3(view)) * eye_view);
    vec3 n = probe_unit(v_normal);
    if (dot(n, eye) < 0.) n = -n;
    float f0 = object_reflection_material.y;
    float fresnel = dielectric_fresnel(dot(n, eye), f0);
    float roughness = object_reflection_material.x;
    float strength = object_reflection_material.z;
    float reflection_opacity = object_reflection_tint.a;
    vec2 weights = glass_weights(fresnel, object_glass_transmission.a, strength, reflection_opacity);
    // Without a capture, use a broad sky reflection that softens as the glass gets rougher.
    float sky = reflect(-eye, n).z;
    vec3 fallback = vec3(.11,.19,.25) * fresnel * (1. + .35 * sky * (1. - roughness));
    vec3 reflection = environment_specular(v_world_position,n,eye,roughness,f0,fallback);
    reflection *= strength * object_reflection_tint.rgb * reflection_opacity;
    vec3 tint = object_glass_transmission.rgb;
    if (object_glass_texture.x > 0.) {
        tint *= mix(vec3(1.), probe_linear(texel.rgb), object_glass_texture.x);
    }
    // Keep bright reflections through fog and premultiplication, before framebuffer clamping.
    vec4 glass = glass_composite(reflection, tint, weights, coverage);
    return vec4(probe_display_unclamped(glass.rgb), glass.a);
}
