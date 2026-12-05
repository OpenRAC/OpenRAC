#version 410 core
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
vec3 preview_neutral(vec3 albedo,vec3 n) {return albedo*(.35+.65*abs(dot(n,normalize(vec3(.4,-.5,.8)))));}
// PREVIEW_LIGHTING
in vec3 v_position,v_normal;
in vec2 v_uv;
in vec4 v_colour;
uniform sampler2D tex_T0,tex_T1;
uniform vec4 material_colour;
uniform vec3 material_emission,eye;
uniform float material_diffuse_scale,material_emission_contrast;
uniform int preview_depth_only;
uniform int material_cutout,material_emission_vertex_colour,material_transparent;
uniform int studio_material,studio_glass;
uniform vec3 studio_optics;
uniform vec4 studio_reflection,studio_transmission;
uniform vec3 studio_glass_parameters; // Reflection opacity, texture colour and texture alpha.
out vec4 out_colour;
// The studio decodes the original artwork, shades in linear space, then displays SDR sRGB.
vec3 linear_colour(vec3 c) {return mix(c/12.92,pow((c+.055)/1.055,vec3(2.4)),step(vec3(.04045),c));}
vec3 display_colour(vec3 c) {c=max(c,vec3(0));return mix(c*12.92,1.055*pow(c,vec3(1./2.4))-.055,step(vec3(.0031308),c));}
vec3 studio_illumination(vec3 albedo,vec3 n,vec3 v) {
    vec3 light=normalize(vec3(.4,-.5,.8));
    float roughness=max(studio_optics.x,.08);
    float metallic=studio_optics.z;
    vec3 f0=studio_optics.y*mix(vec3(1.),albedo,metallic);
    float fresnel=pow(1.-max(dot(n,v),0.),5.);
    vec3 reflection=mix(f0,vec3(1.),fresnel);
    float highlight=pow(max(dot(n,normalize(light+v)),0.),2./(roughness*roughness));
    float grazing_tint=.5*fresnel*smoothstep(.35,.65,roughness)*(1.-metallic);
    vec3 specular=studio_reflection.rgb*studio_reflection.a*(.25*reflection+1.8*f0*highlight)
        *mix(vec3(1.),albedo,grazing_tint);
    float diffuse=(.18+.82*max(dot(n,light),0.))*material_diffuse_scale;
    return specular+albedo*(1.-metallic)*(vec3(1.)-reflection)*diffuse;
}
void main() {
    vec4 sample_colour=texture(tex_T0,v_uv);
    vec3 n=normalize(v_normal),view_direction=normalize(eye-v_position);
    if(studio_glass!=0) {
        float coverage=v_colour.a*material_colour.a;
        if(material_cutout!=0 || studio_glass_parameters.z>0.) coverage*=sample_colour.a;
        if(material_cutout!=0 && coverage<.02) discard;
        if(dot(n,view_direction)<0.) n=-n;
        float fresnel=mix(studio_optics.y,1.,pow(1.-clamp(dot(n,view_direction),0.,1.),5.));
        float strength=studio_reflection.a,reflection_opacity=studio_glass_parameters.x;
        vec2 weights=glass_weights(fresnel,studio_transmission.a,strength,reflection_opacity);
        // A studio light card shows the change in highlight width as roughness is adjusted.
        vec3 card=normalize(vec3(.4,-.5,.8));
        float alignment=max(dot(reflect(-view_direction,n),card),0.);
        float roughness=studio_optics.x;
        float highlight=pow(alignment,2./(roughness*roughness));
        vec3 reflection=studio_reflection.rgb*(.18+1.8*highlight)*fresnel*strength*reflection_opacity;
        vec3 tint=studio_transmission.rgb*mix(vec3(1.),linear_colour(sample_colour.rgb),
                                             studio_glass_parameters.y);
        vec4 glass=glass_composite(reflection,tint,weights,coverage);
        out_colour=vec4(display_colour(glass.rgb),glass.a);
        return;
    }
    vec4 texel=sample_colour*material_colour;
    float alpha=texel.a*v_colour.a;
    // Match the world shader's opaque/partial-alpha split without changing texture alpha.
    if(material_cutout!=0 && material_transparent==0 && alpha<.99) discard;
    if(material_cutout!=0 && material_transparent!=0 && (alpha>=.99 || alpha<.02)) discard;
    if(preview_depth_only!=0) {out_colour=vec4(0);return;}
    vec3 albedo=linear_colour(clamp(texel.rgb*v_colour.rgb,vec3(0),vec3(1)));
    if(!gl_FrontFacing) n=-n;
    vec3 lit=studio_material!=0 ? studio_illumination(albedo,n,view_direction)
        : preview_illumination(albedo,n,v_position,view_direction,material_diffuse_scale);
    vec3 emission_texel=texture(tex_T1,v_uv).rgb;
    if(material_emission_vertex_colour!=0) emission_texel=clamp(emission_texel*v_colour.rgb,vec3(0),vec3(1));
    vec3 emission=linear_colour(emission_texel);
    float luminance=dot(emission,vec3(.2126,.7152,.0722));
    if(material_emission_contrast>1.) emission*=pow(max(luminance,0.)/.18,material_emission_contrast-1.);
    lit+=emission*material_emission;
    out_colour=vec4(display_colour(lit),material_transparent!=0?alpha:1.);
}
