// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// HDR output: the game's SDR picture shown on an HDR screen at the player's paper white, so that it
// looks as it does in SDR (docs/port/HDR.md). This file is the arithmetic and the choices only,
// with no GPU or SDL in it, so that tests/hdr_test.cpp can pin them; the Vulkan backend's encode
// pass (polaris/backends/vulkan/shaders/hdr_encode.comp) is checked against this arithmetic.
//
// With HDR off nothing here runs and the picture goes to the screen as it always did.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace openrac::hdr {

// The player's setting (`hdr` in the settings file).
enum class Mode {
    Off,  // SDR, as always (the default)
    On,   // HDR whenever the screen offers it, whatever the system says (Android: when the
          // system says the display shows HDR, since its Vulkan offers HDR10 everywhere)
    Count,
};

// What the screen is sent.
enum class Output {
    Sdr,    // the picture's bytes as they are
    Hdr10,  // PQ (SMPTE ST 2084) in BT.2020 primaries, 10 bits a channel
    ScRgb,  // linear BT.709 in half floats, 1.0 = 80 nits (Windows' scRGB, macOS's EDR)
    Count,
};

// What the system says of the window's display (SDL's window properties; Android's activity).
// `known` is false where nothing can tell (X11). It feeds the levels and the status line; only
// where `system_decides` does it also decide whether Mode::On sends HDR.
struct Display {
    // True when the system could tell anything of the display.
    bool known = false;
    // True when the system says the display shows HDR.
    bool hdr_enabled = false;
    // The system's SDR content brightness, in nits; 0 when unknown.
    float sdr_white_nits = 0.0f;
    // The brightest the display shows, in nits; 0 when unknown.
    float peak_nits = 0.0f;
    // HDR is relative to the system's SDR white (Android's HDR/SDR headroom; macOS's EDR): white
    // is scRGB's 1.0 (sdr_white_nits 80) and follows the system's brightness, so the player's
    // paper white does not apply. Linear extended sRGB is the format then.
    bool relative = false;
    // For the settings' status line: the most headroom the display gives over SDR white (0
    // unknown).
    float headroom = 0.0f;
    // The system's word decides, because the screen's formats can't (Android lists HDR10 on
    // every display). Elsewhere a compositor can say "no HDR" wrongly (Steam Deck's gamescope),
    // so On tries HDR anyway.
    bool system_decides = false;
};

// Nits of the SDR white an HDR picture of SDR content is usually given (ITU-R BT.2408), and of
// scRGB's 1.0.
inline constexpr float kReferenceWhiteNits = 203.0f;
inline constexpr float kScRgbUnitNits = 80.0f;
// A peak brightness for the metadata where the display does not say.
inline constexpr float kDefaultPeakNits = 1000.0f;
// PQ's range.
inline constexpr float kPqMaxNits = 10000.0f;
// The settings' ranges (0 in the file: the system's, or the default). The peak goes to PQ's top:
// today's brightest TVs and phones are sold (and some measured) at 10000 nits in a small window.
// Paper white is the whole picture (BT.2408: 203); above 1000 it reaches the peak and the
// highlights stop standing out.
inline constexpr int kPaperWhiteMin = 80;
inline constexpr int kPaperWhiteMax = 1000;
inline constexpr int kPeakMin = 400;
inline constexpr int kPeakMax = static_cast<int>(kPqMaxNits);
// The picture's bytes are display-referred: a monitor shows them with a 2.2 gamma (an sRGB
// monitor's real response; the piecewise sRGB curve would lift the game's dark scenes).
inline constexpr float kSdrGamma = 2.2f;

// How light above white looks (the HDR menu's sliders, 0..1 each). SDR clips each channel at
// white, so bright colours shift to yellow and white (fire looks orange). HDR keeps the mix (fire
// looks red). These bring back as much of the SDR look as the player wants. Pixels at or below
// white never change. The defaults are the plain HDR look.
struct Look {
    float highlights = 1.0f;  // Light above white: 0 as in SDR, 1 all of it.
    float sdr_hue = 0.0f;     // How much of the SDR hue to take.
    float sdr_chroma = 0.0f;  // How much of the SDR saturation to take.
    float blowout = 0.0f;     // How much the brightest light fades to white.

    bool operator==(const Look&) const = default;

    // Returns true for the defaults: the encode pass then skips the look.
    bool plain() const {
        return highlights >= 1.0f && sdr_hue <= 0.0f && sdr_chroma <= 0.0f && blowout <= 0.0f;
    }
};

// Returns the settings' percents as a Look, each clamped to 0..100.
inline Look look_from_percent(int highlights, int sdr_hue, int sdr_chroma, int blowout) {
    // Turns one percent into 0..1; called on this thread by the return below.
    const auto unit = [](int percent) {
        return static_cast<float>(std::clamp(percent, 0, 100)) / 100.0f;
    };

    return {unit(highlights), unit(sdr_hue), unit(sdr_chroma), unit(blowout)};
}

// The HDR picture's brightness: the game's white at `paper_white` nits; what the frame holds above
// white (blending's sums in the HDR frame, vk.h hdr_frame) rolls off towards `peak`, which also
// goes into the screen's metadata. `look` shapes that light above white.
struct Levels {
    // The game's white, in nits.
    float paper_white = kReferenceWhiteNits;
    // The brightest the picture goes, in nits.
    float peak = kDefaultPeakNits;
    // How the light above white looks.
    Look look;

    bool operator==(const Levels&) const = default;
};

// Returns how far above paper white the peak is, in paper whites (peak / paper white - 1, at least
// 0).
inline float headroom(const Levels& levels) {
    return std::max(levels.peak / levels.paper_white - 1.0f, 0.0f);
}

// Returns the levels for the player's settings (`paper_white`, `peak`: nits, 0 for the system's) on
// `display`. The system's SDR white is what the player set for SDR content in the system's own
// settings (Windows' "SDR content brightness"), so the game looks like the desktop around it.
inline Levels resolve_levels(int paper_white, int peak, const Display& display) {
    Levels levels;

    // A relative display that gives its SDR white sets white itself.
    if (display.relative && display.sdr_white_nits > 0.0f) {
        // White is the system's; the player's peak may only ask for less headroom.
        levels.paper_white = display.sdr_white_nits;
        // A display that gives no peak gets no headroom.
        levels.peak = display.peak_nits > 0.0f ? display.peak_nits : levels.paper_white;

        // A peak of 0 in the settings means the system's.
        if (peak > 0) {
            levels.peak =
                std::min(levels.peak, static_cast<float>(std::clamp(peak, kPeakMin, kPeakMax)));
        }

        levels.peak = std::max(levels.peak, levels.paper_white);
        return levels;
    }

    // A display that says it shows no HDR has no HDR white or peak to give (Mode::On may still
    // send HDR): the defaults then.
    const bool says_hdr = display.known && display.hdr_enabled;

    // The player's paper white comes first, then the system's SDR white on an HDR display, then
    // the default.
    if (paper_white > 0) {
        levels.paper_white =
            static_cast<float>(std::clamp(paper_white, kPaperWhiteMin, kPaperWhiteMax));
    } else if (says_hdr && display.sdr_white_nits > 0.0f) {
        levels.paper_white = std::clamp(
            display.sdr_white_nits,
            static_cast<float>(kPaperWhiteMin),
            static_cast<float>(kPaperWhiteMax)
        );
    }

    // The player's peak comes first, then the display's on an HDR display, then the default.
    if (peak > 0) {
        levels.peak = static_cast<float>(std::clamp(peak, kPeakMin, kPeakMax));
    } else if (says_hdr && display.peak_nits > 0.0f) {
        levels.peak = std::min(display.peak_nits, kPqMaxNits);
    }

    // A peak below paper white would tell the screen the picture is dimmer than it is.
    levels.peak = std::max(levels.peak, levels.paper_white);

    return levels;
}

// Returns the output the player's mode asks for on `display`: SDR, or the HDR kind this platform
// prefers (`prefer_scrgb`: macOS, whose EDR is linear). Whether the screen offers it is the
// swapchain's to find out (polaris/backends/vulkan/presentation/surface_format.h), which falls back to the
// other kind or to SDR.
inline Output wanted_output(Mode mode, const Display& display, bool prefer_scrgb) {
    // Mode::On sends HDR unless the system decides and says the display shows none.
    const bool hdr = mode == Mode::On && (!display.system_decides || display.hdr_enabled);

    // Off, or the system says no: the picture goes as it is.
    if (!hdr) {
        return Output::Sdr;
    }

    // A relative display takes linear extended sRGB, which is scRGB.
    return prefer_scrgb || display.relative ? Output::ScRgb : Output::Hdr10;
}

// ---- The arithmetic, as the encode pass does it per pixel ----

// Applies SMPTE ST 2084's inverse EOTF: `nits` (0..10000) to the PQ signal (0..1).
inline float pq_encode(float nits) {
    // ST 2084's constants, written as the standard gives them.
    constexpr float m1 = 2610.0f / 16384.0f;
    constexpr float m2 = 2523.0f / 4096.0f * 128.0f;
    constexpr float c1 = 3424.0f / 4096.0f;
    constexpr float c2 = 2413.0f / 4096.0f * 32.0f;
    constexpr float c3 = 2392.0f / 4096.0f * 32.0f;
    const float y = std::pow(std::clamp(nits / kPqMaxNits, 0.0f, 1.0f), m1);

    return std::pow((c1 + c2 * y) / (1.0f + c3 * y), m2);
}

// Applies ST 2084's EOTF: the PQ signal to nits.
inline float pq_decode(float signal) {
    // ST 2084's constants, written as the standard gives them.
    constexpr float m1 = 2610.0f / 16384.0f;
    constexpr float m2 = 2523.0f / 4096.0f * 128.0f;
    constexpr float c1 = 3424.0f / 4096.0f;
    constexpr float c2 = 2413.0f / 4096.0f * 32.0f;
    constexpr float c3 = 2392.0f / 4096.0f * 32.0f;
    const float e = std::pow(std::clamp(signal, 0.0f, 1.0f), 1.0f / m2);

    return kPqMaxNits * std::pow(std::max(e - c1, 0.0f) / (c2 - c3 * e), 1.0f / m1);
}

// A colour's red, green and blue channels.
using Rgb = std::array<float, 3>;

// Linear BT.709 to linear BT.2020, both D65 (ITU-R BT.2087). Rows sum to 1, so white stays white.
inline constexpr std::array<Rgb, 3> kBt709ToBt2020 = {{
    {0.627403896f, 0.329283038f, 0.043313066f},
    {0.069097289f, 0.919540395f, 0.011362316f},
    {0.016391439f, 0.088013308f, 0.895595253f},
}};

// Converts a channel of the picture (0..1 as in SDR; above 1 where the HDR frame's blending added
// up past white) to linear light, 1.0 being the game's white. The 2.2 curve goes on above 1, as
// RenoDX's gamma correction does; below 0 (a subtraction in a float frame) is black.
inline float sdr_to_linear(float value) {
    return std::pow(std::max(value, 0.0f), kSdrGamma);
}

// Returns light above the game's white (linear, 1.0 = paper white) rolled off towards the peak: a
// pixel whose brightest channel is at or below 1 is left as it is (the SDR picture is unchanged);
// above, that channel goes along 1 + h (1 - e^(-(m - 1) / h)), h being the headroom over paper
// white, which leaves 1 with a slope of 1 and never passes the peak. All three channels are scaled
// alike, so the colour's hue stays.
inline Rgb roll_off_above_white(const Rgb& linear, const Levels& levels) {
    const float m = std::max({linear[0], linear[1], linear[2]});

    // A pixel at or below white is the SDR picture and stays as it is.
    if (m <= 1.0f) {
        return linear;
    }

    // With no headroom, light above white goes to white.
    const float h = headroom(levels);
    const float to = h > 0.0f ? 1.0f + h * (1.0f - std::exp(-(m - 1.0f) / h)) : 1.0f;
    const float scale = to / m;

    return {linear[0] * scale, linear[1] * scale, linear[2] * scale};
}

// Converts linear BT.709 to OKLab (Björn Ottosson's): L is lightness, (a, b) points to the hue and
// its length is the chroma.
inline Rgb linear_to_oklab(const Rgb& c) {
    // Ottosson's published matrices: to cone responses, cube-rooted, then to L, a and b.
    const float l = std::cbrt(0.4122214708f * c[0] + 0.5363325363f * c[1] + 0.0514459929f * c[2]);
    const float m = std::cbrt(0.2119034982f * c[0] + 0.6806995451f * c[1] + 0.1073969566f * c[2]);
    const float s = std::cbrt(0.0883024619f * c[0] + 0.2817188376f * c[1] + 0.6299787005f * c[2]);

    return {
        0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s,
        1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
        0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s,
    };
}

// Converts OKLab back to linear BT.709, the inverse of linear_to_oklab().
inline Rgb oklab_to_linear(const Rgb& lab) {
    // Ottosson's published inverse matrices: to cube-rooted cone responses, cubed, then to BT.709.
    const float l = lab[0] + 0.3963377774f * lab[1] + 0.2158037573f * lab[2];
    const float m = lab[0] - 0.1055613458f * lab[1] - 0.0638541728f * lab[2];
    const float s = lab[0] - 0.0894841775f * lab[1] - 1.2914855480f * lab[2];
    const float l3 = l * l * l;
    const float m3 = m * m * m;
    const float s3 = s * s * s;

    return {
        4.0767416621f * l3 - 3.3077115913f * m3 + 0.2309699292f * s3,
        -1.2684380046f * l3 + 2.6097574011f * m3 - 0.3413193965f * s3,
        -0.0041960863f * l3 - 0.7034186147f * m3 + 1.7076127119f * s3,
    };
}

// An OKLab chroma below this is grey: it has no hue.
inline constexpr float kGreyChroma = 1e-4f;
// SDR's hue counts fully from this OKLab chroma up and fades to nothing at grey.
inline constexpr float kSureHueChroma = 0.02f;
// ...and from this share of the HDR colour's chroma up.
inline constexpr float kSureHueShare = 0.25f;
// sdr_hue_of: the lowest channel's place below white in the hue it takes.
inline constexpr float kHueFloor = 0.4f;

// Returns the hue SDR gives `linear` (above white): its clip at white, or where SDR shows it white
// (all channels past 1, a flame's core), the hue it had before, from the pixel scaled down
// until its lowest channel is at kHueFloor. So SDR hue has no cut-off where SDR turns white.
inline Rgb sdr_hue_of(const Rgb& linear) {
    // A pixel whose lowest channel is above kHueFloor is scaled down until it sits there.
    const float scale = std::max(std::min({linear[0], linear[1], linear[2]}) / kHueFloor, 1.0f);

    return {
        std::min(linear[0] / scale, 1.0f),
        std::min(linear[1] / scale, 1.0f),
        std::min(linear[2] / scale, 1.0f),
    };
}

// Applies the look's SDR hue, SDR chroma and blowout to light above white. `hdr` is the rolled-off
// pixel, `sdr` the same pixel clipped at white as SDR shows it, `sdr_hue` sdr_hue_of it. Lightness
// stays HDR's. The result stays inside BT.709 and under the peak.
inline Rgb apply_look(const Rgb& hdr, const Rgb& sdr, const Rgb& sdr_hue, const Levels& levels) {
    const Look& look = levels.look;
    const Rgb lab = linear_to_oklab(hdr);
    const Rgb ref = linear_to_oklab(sdr_hue);
    const Rgb sdr_lab = linear_to_oklab(sdr);
    const float chroma = std::hypot(lab[1], lab[2]);
    const float ref_chroma = std::hypot(ref[1], ref[2]);
    // The hue: HDR's, turned towards SDR's.
    float da = 0.0f;
    float db = 0.0f;

    // A grey pixel has no hue of its own, so its direction stays 0.
    if (chroma > kGreyChroma) {
        da = lab[1] / chroma;
        db = lab[2] / chroma;
    }

    // SDR's hue counts only where SDR's colour is not grey.
    if (ref_chroma > kGreyChroma) {
        const float ra = ref[1] / ref_chroma;
        const float rb = ref[2] / ref_chroma;

        // A grey HDR pixel takes SDR's hue whole; otherwise the look's share turns it.
        if (chroma <= kGreyChroma) {
            da = ra;
            db = rb;
        } else if (look.sdr_hue > 0.0f) {
            // A pale SDR colour's hue moves a lot with each step of the picture: it turns a much
            // stronger HDR colour only in part, else smooth gradients show bands.
            const float sure = std::max(kSureHueChroma, kSureHueShare * chroma);
            const float amount = look.sdr_hue * std::min(ref_chroma / sure, 1.0f);
            const float ta = da + (ra - da) * amount;
            const float tb = db + (rb - db) * amount;
            const float length = std::hypot(ta, tb);

            // Opposite hues at 50% cancel out: keep HDR's.
            if (length > kGreyChroma) {
                da = ta / length;
                db = tb / length;
            }
        }
    }

    const float sdr_chroma = std::hypot(sdr_lab[1], sdr_lab[2]);
    float c = chroma + (sdr_chroma - chroma) * look.sdr_chroma;
    // Blowout: less chroma the brighter above white (BT.709 luminance, 1 = paper white).
    const float y = 0.2126f * hdr[0] + 0.7152f * hdr[1] + 0.0722f * hdr[2];

    // Only light above white loses chroma.
    if (y > 1.0f) {
        c *= 1.0f + (1.0f / y - 1.0f) * look.blowout;
    }

    Rgb out = oklab_to_linear({lab[0], da * c, db * c});
    // A turned hue can leave BT.709 (a channel below 0): move towards grey of the same lightness
    // until it fits. The game's colours are all BT.709, so this keeps both outputs alike.
    const float grey = lab[0] * lab[0] * lab[0];
    float keep = 1.0f;

    // Each channel below 0 sets how far towards grey the colour has to move.
    for (const float v : out) {
        // Channels at or above 0 fit already.
        if (v < 0.0f) {
            keep = std::min(keep, grey / (grey - v));
        }
    }

    // Every channel moves the same share towards grey, so the hue stays.
    for (float& v : out) {
        v = std::max(grey + (v - grey) * keep, 0.0f);  // max: float rounding only
    }

    // Never past the peak.
    // With no headroom the top is white.
    const float h = headroom(levels);
    const float top = h > 0.0f ? 1.0f + h : 1.0f;
    const float m = std::max({out[0], out[1], out[2]});

    // A pixel past the peak is scaled down whole, all channels alike.
    if (m > top) {
        // Every channel takes the same factor.
        for (float& v : out) {
            v *= top / m;
        }
    }

    return out;
}

// Returns one pixel of the picture (0..1, above 1 where blending added up past white) as linear
// light, 1.0 = paper white. The SDR range is kept as it is; light above white is rolled off and
// given the look.
inline Rgb to_light(const Rgb& rgb, const Levels& levels) {
    Rgb linear{sdr_to_linear(rgb[0]), sdr_to_linear(rgb[1]), sdr_to_linear(rgb[2])};

    // A pixel at or below white is the SDR picture, unchanged.
    if (std::max({linear[0], linear[1], linear[2]}) <= 1.0f) {
        return linear;
    }

    // With the default look only the roll-off applies.
    if (levels.look.plain()) {
        return roll_off_above_white(linear, levels);
    }

    // The pixel as SDR shows it: each channel clipped at white.
    const Rgb sdr{
        sdr_to_linear(std::min(rgb[0], 1.0f)),
        sdr_to_linear(std::min(rgb[1], 1.0f)),
        sdr_to_linear(std::min(rgb[2], 1.0f)),
    };

    // Highlights below 1 move each channel's light above white back towards SDR's clip.
    if (levels.look.highlights < 1.0f) {
        // The same blend for each of the three channels.
        for (int c = 0; c < 3; ++c) {
            linear[c] = sdr[c] + (linear[c] - sdr[c]) * levels.look.highlights;
        }
    }

    // After highlights: at 0 the pixel is SDR's, and so is its hue.
    return apply_look(roll_off_above_white(linear, levels), sdr, sdr_hue_of(linear), levels);
}

// Returns the value the screen is sent for one pixel of the picture (`rgb`, 0..1 as stored): PQ
// signals for Output::Hdr10, scRGB values for Output::ScRgb, the input itself for Output::Sdr.
inline Rgb encode(const Rgb& rgb, Output output, const Levels& levels) {
    // SDR is sent as stored.
    if (output == Output::Sdr) {
        return rgb;
    }

    const Rgb linear = to_light(rgb, levels);
    Rgb out{};

    // scRGB is linear BT.709 with 1.0 at kScRgbUnitNits, so paper white scales into it.
    if (output == Output::ScRgb) {
        const float scale = levels.paper_white / kScRgbUnitNits;

        // The same scale for each of the three channels.
        for (int c = 0; c < 3; ++c) {
            out[c] = linear[c] * scale;
        }

        return out;
    }

    // HDR10: each channel into BT.2020 primaries, then to PQ at paper white's nits.
    for (int c = 0; c < 3; ++c) {
        const Rgb& row = kBt709ToBt2020[c];
        const float wide = row[0] * linear[0] + row[1] * linear[1] + row[2] * linear[2];

        out[c] = pq_encode(wide * levels.paper_white);
    }

    return out;
}

// The settings file's and the menus' names.
inline constexpr const char* kModeKeys[] = {"off", "on"};
inline constexpr const char* kModeNames[] = {"Off", "On"};
inline constexpr const char* kOutputNames[] = {"SDR", "HDR10", "scRGB"};

// Returns the menus' name of `output`; a value past the last (Count) reads as the last name.
inline const char* name(Output output) {
    // 2 is the index of the last name in kOutputNames.
    return kOutputNames[std::clamp(static_cast<int>(output), 0, 2)];
}

}  // namespace openrac::hdr
