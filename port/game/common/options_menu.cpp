// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The port's settings in the game's own options (options_menu.h): the rows' names and values, the
// translations, the Video pages built from the game's widgets, and the pause menu's mod pages.

#include "options_menu.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/log.h"
#include "debug_overlay.h"
#include "menu_catalog.h"
#include "mod_menu_rows.h"
#include "mod_ui.h"
#include "mods.h"
#include "openrac/game_host.h"
#include "openrac/guest.h"
#include "pause_options.h"
#include "platform/window.h"
#include "polaris/assets/textures/texture_pool.h"
#include "polaris/core/framebuffer.h"
#include "settings.h"

namespace openrac::frontend::options_menu {

namespace {

// Each row's name in English, in Row's order.
constexpr const char* kLabels[kRows] = {
    "Display mode",
    "Monitor",
    "Picture",
    "HUD",
    "Borders",
    "Render scale",
    "Anti-aliasing",
    "Anisotropic filtering",
    "Draw distance",
    "Active distance",
    "VSync",
    "HDR",
    "Frame rate",
    "Low-latency frames",
    "Frame counter",
    "Mute in background",
    "Skip cutscenes",
    "Expanded cutscenes",
    "Responsive controls",

};

// The page's texts in the game's other languages: English, then French, German, Spanish and
// Italian, the PAL disc's five. Draft translations, to be checked by native speakers.
struct Words {
    // The text in each language, in the order above.
    const char* text[5];
};

// Every whole text of the page, its English first.
constexpr Words kWords[] = {
    {{"Display mode", "Mode d'affichage", "Anzeigemodus", "Modo de pantalla", "Modalità schermo"}},
    {{"Monitor", "Écran", "Monitor", "Monitor", "Monitor"}},
    {{"Picture", "Format d'image", "Bildformat", "Formato de imagen", "Formato immagine"}},
    {{"Field of View", "Champ de vision", "Sichtfeld", "Campo de visión", "Campo visivo"}},
    {{"Enhanced graphics",
      "Graphismes améliorés",
      "Verbesserte Grafik",
      "Gráficos mejorados",
      "Grafica migliorata"}},
    {{"Fill screen", "Plein écran", "Bildschirm füllen", "Llenar pantalla", "Riempi schermo"}},
    {{"HUD", "Interface", "HUD", "HUD", "HUD"}},
    {{"Render scale",
      "Échelle de rendu",
      "Renderskalierung",
      "Escala de render",
      "Scala di rendering"}},
    {{"Anti-aliasing", "Anticrénelage", "Kantenglättung", "Antialiasing", "Antialiasing"}},
    {{"Anisotropic filtering",
      "Filtrage anisotrope",
      "Anisotrope Filterung",
      "Filtrado anisotrópico",
      "Filtro anisotropico"}},
    {{"Draw distance",
      "Distance d'affichage",
      "Sichtweite",
      "Distancia de dibujado",
      "Distanza di visualizzazione"}},
    {{"Active distance",
      "Distance d'activité",
      "Aktivreichweite",
      "Distancia de actividad",
      "Distanza di attività"}},
    {{"VSync", "Synchro verticale", "VSync", "Sincronía vertical", "Sincronia verticale"}},
    {{"HDR", "HDR", "HDR", "HDR", "HDR"}},
    {{"Frame rate", "Fréquence d'images", "Bildrate", "Fotogramas", "Frequenza fotogrammi"}},
    {{"Low-latency frames",
      "Images à faible latence",
      "Bilder mit niedriger Latenz",
      "Fotogramas de baja latencia",
      "Fotogrammi a bassa latenza"}},
    {{"Frame counter",
      "Compteur d'images",
      "Bildzähler",
      "Contador de fotogramas",
      "Contatore fotogrammi"}},
    {{"Mute in background",
      "Muet en arrière-plan",
      "Im Hintergrund stumm",
      "Silencio en segundo plano",
      "Muto in background"}},
    {{"Skip cutscenes",
      "Passer les cinématiques",
      "Videos überspringen",
      "Saltar cinemáticas",
      "Salta filmati"}},
    {{"Responsive controls",
      "Commandes réactives",
      "Reaktive Steuerung",
      "Controles reactivos",
      "Controlli reattivi"}},
    {{"On", "Activé", "An", "Sí", "Sì"}},
    {{"Off", "Désactivé", "Aus", "No", "No"}},
    {{"Original", "Original", "Original", "Original", "Originale"}},
    {{"Full", "Complet", "Voll", "Completo", "Completo"}},
    {{"Desktop", "Bureau", "Desktop", "Escritorio", "Desktop"}},
    {{"Window's own",
      "Celui de la fenêtre",
      "Wie das Fenster",
      "El de la ventana",
      "Quello della finestra"}},
    {{"Trilinear", "Trilinéaire", "Trilinear", "Trilineal", "Trilineare"}},
    {{"Window", "Fenêtre", "Fenster", "Ventana", "Finestra"}},
    {{"Borderless", "Sans bordure", "Rahmenlos", "Sin bordes", "Senza bordi"}},
    {{"Fullscreen", "Plein écran", "Vollbild", "Pantalla completa", "Schermo intero"}},
    {{"Centre", "Centre", "Mitte", "Centro", "Centro"}},
    {{"Edges", "Bords", "Ränder", "Bordes", "Bordi"}},
    {{"Adaptive", "Adaptative", "Adaptiv", "Adaptativa", "Adattiva"}},
    {{"Auto", "Auto", "Auto", "Auto", "Auto"}},
    {{"Match", "Identique", "Gleich", "Igual", "Uguale"}},
    {{"Unlimited", "Illimitée", "Unbegrenzt", "Ilimitada", "Illimitata"}},
    {{"Display", "Écran", "Bildschirm", "Pantalla", "Schermo"}},
    {{"Video", "Vidéo", "Video", "Vídeo", "Video"}},
    {{"Controller", "Manette", "Controller", "Mando", "Controller"}},
    {{"Video Options", "Options vidéo", "Videooptionen", "Opciones de vídeo", "Opzioni video"}},
    {{"Change the display, picture and frame rate",
      "Changer l'affichage, l'image et la fréquence",
      "Anzeige, Bild und Bildrate ändern",
      "Cambiar pantalla, imagen y fotogramas",
      "Cambia schermo, immagine e fotogrammi"}},
};
// Texts with a number in them: the words around it.
constexpr Words kCustom = {
    {"Custom ", "Personnalisé ", "Eigenes ", "Personalizado ", "Personalizzato "}
};
constexpr Words kAnisotropic = {
    {"Anisotropic ", "Anisotrope ", "Anisotrop ", "Anisotrópico ", "Anisotropico "}
};
constexpr Words kNotConnected = {
    {" (not connected)",
     " (non connecté)",
     " (nicht verbunden)",
     " (no conectado)",
     " (non collegato)"}
};

}  // namespace

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// The game's language as an index into Words (its word: 0 or 1 English, 2 French, 3 German,
// 4 Spanish, 5 Italian); English for a game without one.
int language() {
    const openrac_front_end* fe = openrac_game_front_end;

    // A game with no front end, or one that names no language word, is shown in English.
    if (fe == nullptr || fe->language == 0) {
        return 0;
    }

    // The game's word counts from 2 for French; Words counts from 1.
    switch (GREF(std::int32_t, fe->language)) {
        // French.
        case 2:
            return 1;
        // German.
        case 3:
            return 2;
        // Spanish.
        case 4:
            return 3;
        // Italian.
        case 5:
            return 4;
        // English, 0 or 1.
        default:
            return 0;
    }
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

namespace {

// An English text of the page in the game's language.
std::string translated(const std::string& text, int lang) {
    // The texts are written in English already.
    if (lang == 0) {
        return text;
    }

    // A whole text the table knows.
    for (const Words& w : kWords) {
        // Matched on the English, which every row of the table starts with.
        if (text == w.text[0]) {
            return w.text[lang];
        }
    }

    // A text that starts with words and ends with a number: only the words are translated.
    for (const Words* w : {&kCustom, &kAnisotropic}) {
        // The number after the words is kept as it is.
        if (text.starts_with(w->text[0])) {
            return w->text[lang] + text.substr(std::strlen(w->text[0]));
        }
    }

    // A monitor's number followed by the words saying it is gone.
    if (text.ends_with(kNotConnected.text[0])) {
        return text.substr(0, text.size() - std::strlen(kNotConnected.text[0]))
               + kNotConnected.text[lang];
    }

    return text;
}

}  // namespace

std::string in_language(const std::string& english) {
    return translated(english, language());
}

std::string shown(const std::string& english) {
    return game_text(translated(english, language()));
}

// UTF-8 in the game's text: ASCII as it is, and the accented letters at the game's own codes
// (each vowel's acute, grave, circumflex and diaeresis in turn from 0x84 for a, 0x8C e, 0x94 i,
// 0x9C o and 0xA4 u, the capitals 4 below; then ñ 0xA9, ç 0xAB, ß 0xAC, ¡ 0xAE, ¿ 0xAF).
std::string game_text(const std::string& utf8) {
    // Each accented letter the game's font has, and its code there (the comment above).
    static constexpr struct {
        // The letter in Unicode.
        char32_t letter;
        // Its code in the game's font.
        unsigned char code;
    } kCodes[] = {
        {U'á', 0x84}, {U'à', 0x85}, {U'â', 0x86}, {U'ä', 0x87}, {U'é', 0x8C}, {U'è', 0x8D},
        {U'ê', 0x8E}, {U'ë', 0x8F}, {U'í', 0x94}, {U'ì', 0x95}, {U'î', 0x96}, {U'ï', 0x97},
        {U'ó', 0x9C}, {U'ò', 0x9D}, {U'ô', 0x9E}, {U'ö', 0x9F}, {U'ú', 0xA4}, {U'ù', 0xA5},
        {U'û', 0xA6}, {U'ü', 0xA7}, {U'Á', 0x80}, {U'À', 0x81}, {U'Â', 0x82}, {U'Ä', 0x83},
        {U'É', 0x88}, {U'È', 0x89}, {U'Ê', 0x8A}, {U'Ë', 0x8B}, {U'Í', 0x90}, {U'Ì', 0x91},
        {U'Î', 0x92}, {U'Ï', 0x93}, {U'Ó', 0x98}, {U'Ò', 0x99}, {U'Ô', 0x9A}, {U'Ö', 0x9B},
        {U'Ú', 0xA0}, {U'Ù', 0xA1}, {U'Û', 0xA2}, {U'Ü', 0xA3}, {U'Ñ', 0xA8}, {U'ñ', 0xA9},
        {U'Ç', 0xAA}, {U'ç', 0xAB}, {U'ß', 0xAC}, {U'¡', 0xAE}, {U'¿', 0xAF},
    };

    std::string out;

    // Each pass reads one character of one or two bytes; the step is in the body.
    for (std::size_t i = 0; i < utf8.size();) {
        const auto c = static_cast<unsigned char>(utf8[i]);

        // Only two-byte UTF-8 (lead byte 110xxxxx) holds the accented letters; other bytes pass.
        if (c < 0x80 || (c & 0xE0) != 0xC0 || i + 1 >= utf8.size()) {
            out += static_cast<char>(c);
            ++i;
            continue;
        }

        // The lead byte's five low bits, then the next byte's six.
        const char32_t letter =
            ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(utf8[i + 1]) & 0x3Fu);
        i += 2;

        // A letter the font lacks is left out.
        for (const auto& k : kCodes) {
            // Each letter is in the table once, so the first match is the code.
            if (k.letter == letter) {
                out += static_cast<char>(k.code);
                break;
            }
        }
    }

    return out;
}

namespace {

// The value after `current` in a list (before it, for by = -1), around the ends; the first when
// `current` is not one of them.
template <typename T, std::size_t N>
T stepped(const T (&list)[N], T current, int by, std::size_t count = N) {
    count = std::min(count, N);

    // Find `current` among the values offered.
    for (std::size_t i = 0; i < count; ++i) {
        // Adding `count` twice keeps the index positive when `by` is -1.
        if (list[i] == current) {
            return list
                [(i + count + static_cast<std::size_t>(by + static_cast<int>(count))) % count];
        }
    }

    return list[0];
}

// Returns the enumerator after `current` (before it, for by = -1), around the ends; `E` ends with
// Count.
template <typename E>
E stepped_enum(E current, int by) {
    const int count = static_cast<int>(E::Count);

    return static_cast<E>((static_cast<int>(current) + by + count) % count);
}

// How many of a list's values the graphics card offers (those up to `most`).
template <std::size_t N>
std::size_t offered(const int (&list)[N], int most) {
    std::size_t count = 1;

    // The first value is always offered; the list is sorted, so counting stops at the first above.
    while (count < N && list[count] <= most) {
        ++count;
    }

    return count;
}

// Returns the Monitor row's value: the display the setting names, or the window's own.
std::string monitor_value(const settings::Settings& s) {
    // 0 means the display the window is on.
    if (s.monitor == 0) {
        return "Window's own";
    }

    const auto all = platform::displays();

    // The setting names a display that is unplugged now.
    if (static_cast<std::size_t>(s.monitor) > all.size()) {
        return std::format("{} (not connected)", s.monitor);
    }

    const platform::DisplayInfo& d = all[static_cast<std::size_t>(s.monitor - 1)];

    return std::format("{}: {}x{} {:.0f} Hz", s.monitor, d.width, d.height, d.refresh_rate);
}

// Returns the Aspect row's value: a custom aspect shows its numbers; the others have names.
std::string aspect_value(const settings::Settings& s) {
    // A custom aspect shows its numbers; the others have names.
    return s.aspect == settings::Aspect::Custom
               ? std::format("Custom {}:{}", s.aspect_custom_x, s.aspect_custom_y)
               : std::string(settings::name(s.aspect));
}

// Returns the Render scale row's value as a factor: the game's font draws a pad button for the
// percent sign.
std::string render_scale_value(const settings::Settings& s) {
    // The setting is a percent; whole factors drop the decimals.
    return s.render_scale % 100 == 0
               ? std::format("{}x", s.render_scale / 100)
               : std::format("{:.2f}x", static_cast<float>(s.render_scale) / 100.0f);
}

// Returns the Anisotropic filtering row's value: Auto, Trilinear or the anisotropic level.
std::string anisotropy_value(const settings::Settings& s) {
    // 0 lets the port pick.
    if (s.anisotropy == 0) {
        return "Auto";
    }

    // 1 is plain trilinear filtering; more is anisotropic.
    return s.anisotropy > 1 ? std::format("Anisotropic {}x", s.anisotropy)
                            : std::string("Trilinear");
}

// Returns the Draw distance row's value: a percent of the game's distance, 100 the game's, 0 no
// limit.
std::string draw_distance_value(const settings::Settings& s) {
    // The game's own distance.
    if (s.draw_distance == 100) {
        return "Original";
    }

    // No limit.
    if (s.draw_distance == 0) {
        return "Unlimited";
    }

    return std::format("{:g}x", static_cast<float>(s.draw_distance) / 100.0f);
}

// Returns row `row`'s value as the player reads it, in English; empty for a row out of range.
std::string value_of(int row) {
    const settings::Settings& s = settings::get();

    // One case per row, each named after it.
    switch (row) {
        case kDisplayMode:
            return settings::name(s.display_mode);
        case kMonitor:
            return monitor_value(s);
        case kAspect:
            return aspect_value(s);
        case kHud:
            return settings::name(s.hud);
        case kPictureBars:
            return s.picture_bars == settings::PictureBars::Blurred ? "Blurred" : "Black";
        case kRenderScale:
            return render_scale_value(s);
        case kMsaa:
            // One sample is no anti-aliasing.
            return s.msaa > 1 ? std::format("{}x", s.msaa) : std::string("Off");
        case kAnisotropy:
            return anisotropy_value(s);
        case kDrawDistance:
            return draw_distance_value(s);
        case kActiveDistance:
            // Original leaves the far sleeping mobys in their spawn pose; Match animates them.
            return s.original_active_distance ? "Original" : "Match";
        case kVSync:
            return settings::name(s.vsync);
        case kHdr:
            return hdr::kModeNames[static_cast<int>(s.hdr)];
        case kFrameRate:
            return settings::frame_rate_name(s);
        case kLowLatency:
            // The switches below read On or Off.
            return s.low_latency_frames ? "On" : "Off";
        case kShowFps:
            return settings::name(s.show_fps);
        case kMuteUnfocused:
            return s.mute_unfocused ? "On" : "Off";
        case kSkipCutscenes:
            // When on, the value names Start, the button that skips a cutscene.
            return s.skip_cutscenes ? "Start" : "Off";
        case kExpandedCutscenes:
            return s.expanded_cutscenes ? "On" : "Off";
        case kResponsiveControls:
            return s.responsive_controls ? "On" : "Off";
        // Not a row.
        default:
            return {};
    }
}

// Steps the Monitor row: 0 (the display the window is on), then each display connected.
void step_monitor(settings::Settings& s, int by) {
    // 0 (the display the window is on), then each display connected.
    const int count = static_cast<int>(platform::displays().size()) + 1;

    // A display unplugged since counts as 0.
    s.monitor = ((s.monitor < count ? s.monitor : 0) + by + count) % count;
}

// Steps the Anti-aliasing row among the sample counts the graphics card can render.
void step_msaa(settings::Settings& s, int by) {
    // Only the sample counts the graphics card can render.
    s.msaa = stepped(
        settings::kSampleCounts,
        s.msaa,
        by,
        offered(settings::kSampleCounts, renderer::FrameBuffer::max_samples())
    );
}

// Steps the Anisotropic filtering row: Auto (0) first, then what the graphics card offers.
void step_anisotropy(settings::Settings& s, int by) {
    // Auto (0) first, then what the graphics card offers.
    constexpr int kChoices[] = {0, 1, 2, 4, 8, 16};

    // Auto plus the levels up to the card's most.
    s.anisotropy = stepped(
        kChoices,
        s.anisotropy,
        by,
        1
            + offered(
                settings::kAnisotropies, static_cast<int>(renderer::TexturePool::max_anisotropy())
            )
    );
}

// Steps the Frame rate row: Original, Display, the caps, Unlimited, one list, the cap's number its
// place in it.
void step_frame_rate(settings::Settings& s, int by) {
    // Original, Display, the caps, Unlimited: one list, the cap's number its place in it.
    constexpr int kCaps = static_cast<int>(std::size(settings::kFrameCaps));
    // The caps plus Original, Display and Unlimited.
    const int count = kCaps + 3;
    int at = 1;

    // Find the current choice's place: Display (1) unless one of these matches.
    if (s.frame_rate == settings::FrameRate::Original) {
        at = 0;
    } else if (s.frame_rate == settings::FrameRate::Unlimited) {
        // Unlimited is last.
        at = count - 1;
    } else if (s.frame_rate == settings::FrameRate::Capped) {
        // A cap of the player's own between two of the list's: from the one below it.
        // The caps start at place 2, after Original and Display.
        at = 2;

        // Moves up while the next listed cap is still no more than the player's.
        while (at - 2 + 1 < kCaps && settings::kFrameCaps[at - 2 + 1] <= s.frame_cap) {
            ++at;
        }

        // Stepping down from a cap between two must land on the lower one.
        if (by < 0 && settings::kFrameCaps[at - 2] != s.frame_cap
            && s.frame_cap > settings::kFrameCaps[0]) {
            ++at;  // going down from between two: to the one below, not past it
        }
    }

    at = (at + by + count) % count;

    // The new place back to a choice, in the same order as above.
    if (at == 0) {
        s.frame_rate = settings::FrameRate::Original;
    } else if (at == 1) {
        s.frame_rate = settings::FrameRate::Display;
    } else if (at == count - 1) {
        s.frame_rate = settings::FrameRate::Unlimited;
    } else {
        // Every place between is one of the listed caps.
        s.frame_rate = settings::FrameRate::Capped;
        s.frame_cap = settings::kFrameCaps[at - 2];
    }
}

// A row moved to its next value (by = 1: Cross or Right) or its last one (by = -1: Left).
// NOLINTNEXTLINE(readability-function-size): a flat switch over the rows enum, a case per row
void step_value(int row, int by) {
    settings::Settings& s = settings::get();

    // One case per row, each named after it.
    switch (row) {
        case kDisplayMode:
            s.display_mode = stepped_enum(s.display_mode, by);
            break;
        case kMonitor:
            step_monitor(s, by);
            break;
        case kAspect:
            s.aspect = stepped_enum(s.aspect, by);
            break;
        case kHud:
            s.hud = stepped_enum(s.hud, by);
            break;
        case kPictureBars:
            s.picture_bars = stepped_enum(s.picture_bars, by);
            break;
        case kRenderScale:
            s.render_scale = stepped(settings::kRenderScales, s.render_scale, by);
            break;
        case kMsaa:
            step_msaa(s, by);
            break;
        case kAnisotropy:
            step_anisotropy(s, by);
            break;
        case kDrawDistance:
            s.draw_distance = stepped(settings::kDrawDistances, s.draw_distance, by);
            break;
        case kActiveDistance:
            s.original_active_distance = !s.original_active_distance;
            break;
        case kVSync:
            s.vsync = stepped_enum(s.vsync, by);
            break;
        case kHdr:
            // From Off, it counts from the next start (frontend/window.cpp, apply_hdr).
            s.hdr = stepped_enum(s.hdr, by);
            break;
        case kFrameRate:
            step_frame_rate(s, by);
            break;
        case kLowLatency:
            s.low_latency_frames = !s.low_latency_frames;
            break;
        case kShowFps:
            settings::step_frame_counter(by);
            break;
        case kMuteUnfocused:
            s.mute_unfocused = !s.mute_unfocused;
            break;
        case kSkipCutscenes:
            s.skip_cutscenes = !s.skip_cutscenes;
            break;
        case kExpandedCutscenes:
            s.expanded_cutscenes = !s.expanded_cutscenes;
            break;
        case kResponsiveControls:
            s.responsive_controls = !s.responsive_controls;
            break;
        // Not a row.
        default:
            break;
    }
}

// Ratchet & Clank: the front end's Video options page.
//
// A page is data in the boot program (debug_menu.cpp describes it: seq[14], the frame objects'
// animations; parent; kind; focus; widget[14]). The Video page's list is the game's row list
// (update func_00221E60, draw func_00222070): rows of 0x14 bytes {label text, a byte's address,
// the text shown while the byte is set, the text shown while it is clear, flags}, ended by a row
// without a label. Cross on a row flips its byte (a row with flag 1 is the game's own video mode,
// which it handles itself).
//
// The port's rows take that list's place, with texts of the port's own (ids the game's table
// does not have: the text lookup is wrapped, host/options.c) and a byte each, which update() reads
// as "Cross was pressed here": the setting moves to its next value and the byte is cleared. Both
// of a row's value texts are the same id, whose string is the setting's value now. Left and Right
// are read from the pad as the game's menus read it, and move the row under the cursor back and on.
//
// The game's own rows are not among them. On the PAL disc it was "Video mode", 50 Hz or 60 Hz: the
// game's choice of the television's field rate (it sets D_0016044C, which the title loop
// func_001EBB48 makes the video mode, sceGsResetGraph's 3 or 2, and the next level's time base,
// func_002157C0). The port's window shows the game at the display's own rate whatever the game's
// tick is, so the choice means nothing here, and the port keeps the game in its 60 Hz mode
// (update(); main.cpp's tick rate is 60 for every version).
//
// The addresses are the disc's own, from the game's program (openrac_front_end).
//
// The page's frame is too low for all the rows, so the list the game is given is a window of
// kShown rows onto them, which moves with the cursor: at the window's last row with more below, the
// rows move up one and the cursor stays on the row it reached, and the same at the top.
//
// The page's frame for one row is too low for kShown, so the page borrows the Sound options page's
// frame animations for its list and its hint (seq 0xD2 and 0xD7: three sliders' worth) and that
// page's hint widget ("Toggle", "Exit").
namespace page {

// A row of the game's row list (the comment above).
constexpr gaddr kRowBytes = 0x14;

// The port's text ids: past the game's last (its table's ids are under 0x7000).
constexpr int kTextFirst = 0x7E00;
constexpr int kShown = 4;  // the rows the page's frame holds
// A text's room, its end byte included.
constexpr gaddr kTextBytes = 48;

constexpr gaddr kItemBytes = 12;  // an Options list item: label, action, page, sublabel, timer
// The most items the Options list is given room for.
constexpr int kMaxItems = 8;

// What the Video page made in game memory, and where its window onto the rows is.
struct Native {
    gaddr items =
        0;  // the Options list's items with the Video page's added, when the game's lack it
    gaddr items_for = 0;  // the game's items those were made from (each program has its own copy)
    gaddr rows = 0;       // the kShown rows the game is given, and the end
    gaddr flags = 0;      // a byte per row shown
    gaddr labels = 0;     // kShown strings of kTextBytes
    gaddr values = 0;     // kShown strings of kTextBytes
    int top = 0;          // the first row shown
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the Video page's free functions carry no state pointer (11.4)

// The Video page's state; only the game thread touches it.
Native g_native;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

// Writes `text`, in the game's language and font codes, as a string at `at` of kTextBytes.
void put_text(gaddr at, const std::string& text) {
    char* p = static_cast<char*>(G(at));

    std::snprintf(p, kTextBytes, "%s", game_text(translated(text, language())).c_str());
}

// Makes the rows, their flags and their texts' room in game memory, once.
void build() {
    // Made once: the room stays the page's for the whole run.
    if (g_native.rows != 0) {
        return;
    }

    // kShown rows and the zeroed one that ends the list; 8 flag bytes cover the kShown rows.
    g_native.rows = openrac_guest_static(kRowBytes * (kShown + 1));
    g_native.flags = openrac_guest_static(8);
    g_native.labels = openrac_guest_static(kTextBytes * kShown);
    g_native.values = openrac_guest_static(kTextBytes * kShown);
    std::memset(G(g_native.rows), 0, std::size_t{kRowBytes} * (kShown + 1));
    std::memset(G(g_native.flags), 0, 8);

    // Each row: its label's text id, its flag byte, and the same value text id while set or clear.
    for (int i = 0; i < kShown; ++i) {
        const gaddr row = g_native.rows + kRowBytes * static_cast<gaddr>(i);

        GREF(std::int32_t, row + 0x00) = kTextFirst + i;
        GREF(std::uint32_t, row + 0x04) = g_native.flags + static_cast<gaddr>(i);
        GREF(std::int32_t, row + 0x08) = kTextFirst + kShown + i;
        GREF(std::int32_t, row + 0x0C) = kTextFirst + kShown + i;
    }
}

// The Options list's items: the game's, and the Video page's item where the game's list has none
// (the US disc's list is Language and Sound; its Video page, the 50/60 Hz row's, is still in its
// data). Put in the list each time the game gives it its own items, as it does on entering it.
void list_video_page(const openrac_front_end& fe) {
    // A text list's items are at +0x34 (pause_options.h); act only when the game put its own.
    if (fe.video_item == 0 || GREF(std::uint32_t, fe.options_list + 0x34) != fe.options_items) {
        return;
    }

    // Items made for another program's list point at that program's memory.
    if (g_native.items != 0 && g_native.items_for != fe.options_items) {
        g_native.items = 0;  // another program's list: the boot program's, or another level's
    }

    // Made once per program's list, then reused each time the game resets its items.
    if (g_native.items == 0) {
        g_native.items_for = fe.options_items;
        int count = 0;
        bool has_video = false;

        // Counts the game's items up to the one with no label, looking for a Video page item.
        // An item's page is its word at +4.
        while (count < kMaxItems
               && GREF(std::int16_t, fe.options_items + kItemBytes * static_cast<gaddr>(count))
                      != 0) {
            has_video |=
                GREF(std::uint32_t, fe.options_items + kItemBytes * static_cast<gaddr>(count) + 4)
                == fe.video_page;
            ++count;
        }

        // A list that has the Video page already (PAL's) is left as the game made it.
        if (has_video) {
            g_native.items = fe.options_items;
            return;
        }

        // Language, Video, Sound: the Video page's item second, where PAL's list has it.
        // The game's items, Video's, and the zeroed item that ends the list.
        g_native.items = openrac_guest_static(kItemBytes * static_cast<gaddr>(count + 2));
        const gaddr own = fe.options_items;
        // An empty list gets Video first; otherwise it goes after the first item.
        const int before = count > 0 ? 1 : 0;

        std::memcpy(
            G(g_native.items), G(own), std::size_t{kItemBytes} * static_cast<gaddr>(before)
        );
        std::memcpy(
            G(g_native.items + kItemBytes * static_cast<gaddr>(before)),
            G(fe.video_item),
            kItemBytes
        );
        std::memcpy(
            G(g_native.items + kItemBytes * static_cast<gaddr>(before + 1)),
            G(own + kItemBytes * static_cast<gaddr>(before)),
            std::size_t{kItemBytes} * static_cast<gaddr>(count - before)
        );
    }

    GREF(std::uint32_t, fe.options_list + 0x34) = g_native.items;
}

// Does update() for a game with a front end: the rows, the cursor's window, Cross, Left and Right.
// True when a setting changed.
// NOLINTNEXTLINE(readability-function-size): update holds the games' menu offsets in game memory; that logic is P3-02's
bool update(const openrac_front_end& fe) {
    build();
    list_video_page(fe);

    // The game put its own rows in the list (it does on entering the page): swap in the port's,
    // the cursor at the top, and the Sound page's frame seqs (3, 4) and hint widget (screen 4).
    if (GREF(std::uint32_t, fe.video_list + 0x34) == fe.video_rows) {
        GREF(std::uint32_t, fe.video_list + 0x34) = g_native.rows;
        GREF(std::int32_t, fe.video_list + 0x38) = 0;
        g_native.top = 0;
        GREF(std::int32_t, fe.video_page + 4 * 3) = fe.sound_list_seq;
        GREF(std::int32_t, fe.video_page + 4 * 4) = fe.sound_hint_seq;
        GREF(std::uint32_t, fe.video_page + 0x44 + 4 * 4) = fe.sound_hint;
    }

    // The cursor, as the game moved it this tick.
    std::int32_t& cursor = GREF(std::int32_t, fe.video_list + 0x38);

    cursor = std::clamp(cursor, 0, kShown - 1);
    bool changed = false;

    // The game sets a row's byte when Cross is pressed on it.
    for (int i = 0; i < kShown; ++i) {
        std::uint8_t& pressed = GREF(std::uint8_t, g_native.flags + static_cast<gaddr>(i));

        // Cross steps the row on and the byte is cleared for the next press.
        if (pressed != 0) {
            pressed = 0;
            page_step(g_native.top + i, 1);
            changed = true;
        }
    }

    // Left and Right, while the page is open with its list in hand.
    // The page menu's current page (+4) and that page's focus (+0x40).
    const gaddr page = GREF(std::uint32_t, fe.page_menu + 4);

    // The list's word at +0x3C is 0 while it is at rest (assumed).
    if (page == fe.video_page && GREF(std::uint32_t, page + 0x40) == fe.video_list
        && GREF(std::int32_t, fe.video_list + 0x3C) == 0) {
        // Not the stick pushed up or down onto a row, which the game also makes Left or Right.
        const RowPress press = row_press(fe.pad);

        // Cross was handled through the row's byte above.
        if (press == RowPress::Left || press == RowPress::Right) {
            page_step(g_native.top + cursor, press == RowPress::Right ? 1 : -1);
            changed = true;
        }
    }

    // Fewer rows than before (a row that does nothing now is left out): the window back in them.
    g_native.top = std::max(0, std::min(g_native.top, page_rows() - kShown));

    // The window follows the cursor: a row short of each end while there are more that way.
    if (cursor == kShown - 1 && g_native.top + kShown < page_rows()) {
        ++g_native.top;
        --cursor;
    } else if (cursor == 0 && g_native.top > 0) {
        --g_native.top;
        ++cursor;
    }

    // What the mods read of the page, while it is the one on the screen; one of them may draw the
    // rows in the game's place, whose texts are then empty.
    const bool drawn_by_mod =
        page == fe.video_page
            ? mods::menu_rows::publish(
                  OPENRAC_MENU_PAGES,
                  shown_rows(g_native.top, kShown, page_rows(), g_native.top + cursor)
              )
            : mods::menu_rows::taken(OPENRAC_MENU_PAGES);

    // The rows' texts are rewritten each tick: values change, and the window may have moved.
    for (int i = 0; i < kShown; ++i) {
        const int row = g_native.top + i;

        put_text(
            g_native.labels + kTextBytes * static_cast<gaddr>(i),
            drawn_by_mod ? std::string() : page_label(row)
        );
        put_text(
            g_native.values + kTextBytes * static_cast<gaddr>(i),
            drawn_by_mod ? std::string() : page_value(row)
        );
    }

    // A step is saved at once, as the page's comment in the header promises.
    if (changed) {
        settings::save();
    }

    return changed;
}

// The pause menu's Video item, its page's title and its hint (pause_page below).
constexpr int kTextVideo = kTextFirst + 2 * kShown;
constexpr int kPauseTexts = 3;
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the Video page's free functions carry no state pointer (11.4)

// Room for the kPauseTexts texts in game memory, made with the pause page; game thread only.
gaddr g_pause_texts = 0;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// The pause menu's Video page's rows: kPauseRows labels, then as many values.
constexpr int kPauseRows = 5;
constexpr int kPauseRowText = kTextVideo + kPauseTexts;
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the Video page's free functions carry no state pointer (11.4)

// Room for the pause rows' labels and values in game memory; game thread only.
gaddr g_pause_rows_text = 0;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// Returns the address of the port's text `id` in game memory, or 0 for an id that is not one of
// this page's.
std::uint32_t text(int id) {
    // The pause page's Video item, title and hint.
    if (id >= kTextVideo && id < kTextVideo + kPauseTexts && g_pause_texts != 0) {
        return g_pause_texts + kTextBytes * static_cast<gaddr>(id - kTextVideo);
    }

    // The pause page's row labels and values, two texts per row.
    if (id >= kPauseRowText && id < kPauseRowText + 2 * kPauseRows && g_pause_rows_text != 0) {
        return g_pause_rows_text + kTextBytes * static_cast<gaddr>(id - kPauseRowText);
    }

    // The Video page's labels and values, two texts per row shown.
    if (g_native.rows == 0 || id < kTextFirst || id >= kTextFirst + 2 * kShown) {
        return 0;
    }

    const int i = id - kTextFirst;

    // The first kShown ids are the labels, the next kShown the values.
    return i < kShown ? g_native.labels + kTextBytes * static_cast<gaddr>(i)
                      : g_native.values + kTextBytes * static_cast<gaddr>(i - kShown);
}

}  // namespace page

// In a level, the pause menu's Options page (HelpDesk, Save, Load, Sound, Camera, Subtitles, Quit
// Game) is level code with no Video page, so one is made: a copy of the Camera page (with the Sound
// page's frames, which are taller), whose list widget shows rows of a label and one of up to four
// value names chosen by an int (each row 0x18: label, the int's address, the names, 0). The port's
// rows are given to it kShownHere at a time, each with its value as all three names and its int at
// 1: Right makes it 2 and Left 0 (whether the widget wraps or stops), which steps the setting, and
// the int goes back to 1. "Video" goes into a copy of the Options list's items after Sound, put in
// the list each time the game gives it its own, as on the title's Options page, and the hint box's
// texts and the picture box's entries get one for Video too (both are read by the list's index).
// The mods' items (openrac_api.ui_pause_item) follow Video, each opening a page made as Video's,
// whose rows mod_ui.cpp fills. Made again for each level program (each has its own menu data).
namespace pause_page {

constexpr std::int16_t kSoundText = 20258;  // the Options items' "Sound" and "Camera"
constexpr std::int16_t kCameraText = 20259;
constexpr gaddr kPageBytes = 0x88;    // MenuPage
constexpr gaddr kScreenBytes = 0x80;  // what of the Camera list widget is copied
// A row of the Camera list: label, the int's address, three value names, 0.
constexpr gaddr kChoiceBytes = 0x18;
constexpr gaddr kTitleBytes = 0x58;           // the Camera page's title box: +0x34 its text
constexpr int kShownHere = page::kPauseRows;  // the rows shown at once
static_assert(kShownHere == kPauseRowsShown);

// A page of rows made from the Camera page: the page, its list widget, its rows and their ints, its
// title box.
struct Rows {
    // The addresses in game memory the comment above lists, in its order; 0 until made.
    gaddr page = 0, list = 0, rows = 0, values = 0, title = 0;
};

// What the pause Video page and the mods' pages made in the current level program's memory.
struct Made {
    gaddr items_for = 0;  // the game's Options items these were made from
    gaddr items = 0, page = 0, list = 0, rows = 0, values = 0;  // Video's items, page and rows
    std::vector<Rows> mods;  // the mods' items' pages, in their order
    int extra = 1;           // the items after Sound: Video's and the mods'

    gaddr hints_for = 0, hints = 0;  // the Options hint box's texts by item, with Video's
    gaddr pictures_for = 0,
          pictures = 0;  // the Options picture stream's entries by item, with Video's
    int top = 0;         // the first row shown
};

// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables): the pause pages' free functions carry no state pointer (11.4)

// The pause pages' state; only the game thread touches it.
Made g_made;

// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

// ---- Menu item mapping ----

// Counts the Options items at `items` up to the one with no label, and points `camera` and `sound`
// at the Camera and Sound items when it sees them (each left as it was when absent).
int count_items(gaddr items, gaddr* camera, gaddr* sound) {
    int count = 0;

    // At most 16 items are read, in case the list has no end item (assumed bound).
    while (count < 16
           && GREF(std::int16_t, items + page::kItemBytes * static_cast<gaddr>(count)) != 0) {
        const gaddr it = items + page::kItemBytes * static_cast<gaddr>(count);

        // Items are told by their label's text id.
        if (GREF(std::int16_t, it) == kCameraText) {
            *camera = it;
        }

        // The same for Sound.
        if (GREF(std::int16_t, it) == kSoundText) {
            *sound = it;
        }

        ++count;
    }

    return count;
}

// The hint box's texts: a screen of the Options page whose +0x34 is a list of `count` text ids
// ended by 0, one per item. 0 when there is none.
gaddr hint_screen(gaddr options_page, int count) {
    // The page's screens[14]: 4-byte pointers from +0x44 to +0x7C (pause_options.h).
    for (gaddr at = 0x44; at < 0x7C; at += 4) {
        const gaddr screen = GREF(std::uint32_t, options_page + at);

        // An empty slot.
        if (screen == 0) {
            continue;
        }

        const gaddr list = GREF(std::uint32_t, screen + 0x34);

        // Not a word-aligned address in game memory (1 MiB to 32 MiB): not a list of ids.
        if (list < 0x100000u || list >= 0x2000000u || (list & 3) != 0) {
            continue;
        }

        int n = 0;

        // Counts the words that look like the game's text ids (under 0x7000), at most count + 1.
        while (n <= count && GREF(std::int32_t, list + 4 * static_cast<gaddr>(n)) > 0
               && GREF(std::int32_t, list + 4 * static_cast<gaddr>(n)) < 0x7000) {
            ++n;
        }

        // Exactly one id per item, then the 0 that ends it.
        if (n == count && GREF(std::int32_t, list + 4 * static_cast<gaddr>(n)) == 0) {
            return screen;
        }
    }

    return 0;
}

// ---- Menu construction ----

// A page of rows as the Camera page (with the Sound page's frames when there is one), titled
// `title_text`, its rows' labels `row_text` + i and their values `row_text` + kShownHere + i.
// NOLINTNEXTLINE(readability-function-size): make_rows holds the games' menu offsets in game memory; that logic is P3-02's
Rows make_rows(gaddr camera, gaddr sound, int title_text, int row_text) {
    // An item's page is its word at +4; a page's focus, here its list, is at +0x40.
    const gaddr camera_page = GREF(std::uint32_t, camera + 4);
    const gaddr camera_list = GREF(std::uint32_t, camera_page + 0x40);
    Rows r;

    r.page = openrac_guest_static(kPageBytes);
    r.list = openrac_guest_static(kScreenBytes);
    // The rows and the zeroed one that ends them; one 4-byte int per row.
    r.rows = openrac_guest_static(kChoiceBytes * (kShownHere + 1));
    r.values = openrac_guest_static(4 * kShownHere);
    std::memcpy(G(r.page), G(camera_page), kPageBytes);
    std::memcpy(G(r.list), G(camera_list), kScreenBytes);

    // A level without a Sound item keeps the Camera page's frames.
    if (sound != 0) {
        // The Sound page's frames for the list and the boxes around it: tall enough for five rows
        // (the Camera page's hold three). The title's stays the Camera page's.
        const gaddr sound_page = GREF(std::uint32_t, sound + 4);

        // seq[1] to seq[4], four words from +4.
        std::memcpy(G(r.page + 4), G(sound_page + 4), std::size_t{4} * 4);
    }

    // The title box, the screen after the page in the level's data, with the page's title.
    const gaddr camera_title = camera_page + kPageBytes;

    r.title = openrac_guest_static(kTitleBytes);
    std::memcpy(G(r.title), G(camera_title), kTitleBytes);
    GREF(std::int32_t, r.title + 0x34) = title_text;

    // The focus and the screens: the copy's title box for Camera's.
    for (gaddr at = 0x40; at < 0x7C; at += 4) {
        // Only the slot that pointed at Camera's title box.
        if (GREF(std::uint32_t, r.page + at) == camera_title) {
            GREF(std::uint32_t, r.page + at) = r.title;
        }
    }

    // The focus and the screens: the rows for Camera's.
    for (gaddr at = 0x40; at < 0x7C; at += 4) {
        // Only the slots that pointed at Camera's list.
        if (GREF(std::uint32_t, r.page + at) == camera_list) {
            GREF(std::uint32_t, r.page + at) = r.list;
        }
    }

    std::memset(G(r.rows), 0, std::size_t{kChoiceBytes} * (kShownHere + 1));

    // Each row: its label, its int, and its value as all three names (the file's comment above).
    for (int i = 0; i < kShownHere; ++i) {
        const gaddr row = r.rows + kChoiceBytes * static_cast<gaddr>(i);

        GREF(std::int32_t, row + 0x00) = row_text + i;
        GREF(std::uint32_t, row + 0x04) = r.values + 4 * static_cast<gaddr>(i);

        // The three value names at +0x08, +0x0C and +0x10.
        for (gaddr k = 0; k < 3; ++k) {
            GREF(std::int32_t, row + 0x08 + 4 * k) = row_text + kShownHere + i;
        }

        // At 1, Left makes it 0 and Right 2, which the port reads as a step.
        GREF(std::int32_t, r.values + 4 * static_cast<gaddr>(i)) = 1;
    }

    // The list's rows at +0x34 and its cursor at +0x38, on the first row.
    GREF(std::uint32_t, r.list + 0x34) = r.rows;
    GREF(std::int32_t, r.list + 0x38) = 0;

    return r;
}

// Makes the pause Video page, the mods' pages and the Options items that open them, from the
// game's Options items `items` of this level program.
// NOLINTNEXTLINE(readability-function-size): make holds the games' menu offsets in game memory; that logic is P3-02's
void make(gaddr items) {
    gaddr camera = 0;
    gaddr sound = 0;
    const int count = count_items(items, &camera, &sound);

    g_made = Made{};
    g_made.items_for = items;

    // The texts' room is made once and kept across levels: a label and a value per row.
    if (page::g_pause_rows_text == 0) {
        page::g_pause_rows_text = openrac_guest_static(page::kTextBytes * 2 * kShownHere);
    }

    // The same for the item's, title's and hint's texts.
    if (page::g_pause_texts == 0) {
        page::g_pause_texts = openrac_guest_static(page::kTextBytes * page::kPauseTexts);
    }

    // Each time: in the language the game has now.
    page::put_text(page::g_pause_texts, "Video");
    // The item's text, then the title's, then the hint's.
    page::put_text(page::g_pause_texts + page::kTextBytes, "Video Options");
    page::put_text(
        page::g_pause_texts + 2 * page::kTextBytes, "Change the display, picture and frame rate"
    );
    const Rows video = make_rows(camera, sound, page::kTextVideo + 1, page::kPauseRowText);

    g_made.page = video.page;
    g_made.list = video.list;
    g_made.rows = video.rows;
    g_made.values = video.values;
    // The mods' items' pages: their texts are mod_ui's.
    const int mods_count = std::min(mods::ui_pause_item_count(), OPENRAC_UI_PAUSE_ITEMS_MAX);

    // One page per mod item, all sharing mod_ui's title and row texts.
    for (int i = 0; i < mods_count; ++i) {
        g_made.mods.push_back(
            make_rows(camera, sound, mod_ui::pause_title_text(), mod_ui::pause_row_text())
        );
    }

    // Video's item and one per mod.
    g_made.extra = 1 + mods_count;
    // The items: the game's, and Video after Sound (before Camera when there is no Sound), then the
    // mods'.
    const gaddr after = sound != 0 ? sound : camera - page::kItemBytes;
    const int before = static_cast<int>((after - items) / page::kItemBytes) + 1;

    // The game's items, the extra ones, and the end item.
    g_made.items =
        openrac_guest_static(page::kItemBytes * static_cast<gaddr>(count + 1 + g_made.extra));
    std::memcpy(
        G(g_made.items), G(items), std::size_t{page::kItemBytes} * static_cast<gaddr>(before)
    );

    // Each extra item is a copy of Camera's with its own label (+0) and page (+4).
    for (int e = 0; e < g_made.extra; ++e) {
        const gaddr item = g_made.items + page::kItemBytes * static_cast<gaddr>(before + e);

        std::memcpy(G(item), G(camera), page::kItemBytes);
        // The first extra is Video; the rest are the mods', in order.
        GREF(std::int16_t, item) =
            static_cast<std::int16_t>(e == 0 ? page::kTextVideo : mod_ui::pause_item_text(e - 1));
        // Video's page, or the mod's.
        GREF(std::uint32_t, item + 4) =
            e == 0 ? g_made.page : g_made.mods[static_cast<std::size_t>(e - 1)].page;
    }

    std::memcpy(
        G(g_made.items + page::kItemBytes * static_cast<gaddr>(before + g_made.extra)),
        G(items + page::kItemBytes * static_cast<gaddr>(before)),
        std::size_t{page::kItemBytes} * static_cast<gaddr>(count - before + 1)
    );  // with the end item
    g_made.top = 0;
}

// ---- Menu navigation ----

// The hint box's list with Video's hint at Video's place (and the mods' items' after it), in place
// of the game's while the port's is shown.
void hints(gaddr options_page, gaddr game_items) {
    gaddr camera = 0;
    gaddr sound = 0;
    const int count = count_items(game_items, &camera, &sound);
    const gaddr screen = hint_screen(options_page, count);

    // A page with no hint box has nothing to extend.
    if (screen == 0) {
        return;
    }

    const gaddr list = GREF(std::uint32_t, screen + 0x34);

    // Made again only when the game's list is another one (a new level program).
    if (g_made.hints_for != list) {
        const gaddr after = sound != 0 ? sound : camera - page::kItemBytes;
        const int before = static_cast<int>((after - game_items) / page::kItemBytes) + 1;

        g_made.hints_for = list;
        // One 4-byte text id per item and the 0 that ends them; Video's hint is the third text.
        g_made.hints = openrac_guest_static(4 * static_cast<gaddr>(count + 1 + g_made.extra));
        std::memcpy(G(g_made.hints), G(list), std::size_t{4} * static_cast<gaddr>(before));
        GREF(std::int32_t, g_made.hints + 4 * static_cast<gaddr>(before)) = page::kTextVideo + 2;

        // A mod's item: its label.
        for (int e = 1; e < g_made.extra; ++e) {
            GREF(std::int32_t, g_made.hints + 4 * static_cast<gaddr>(before + e)) =
                mod_ui::pause_item_text(e - 1);
        }

        std::memcpy(
            G(g_made.hints + 4 * static_cast<gaddr>(before + g_made.extra)),
            G(list + 4 * static_cast<gaddr>(before)),
            std::size_t{4} * static_cast<gaddr>(count - before + 1)
        );
    }

    GREF(std::uint32_t, screen + 0x34) = g_made.hints;
}

// The picture box's entries with an empty one at Video's place (and the mods' items'), in place of
// the game's while the port's is shown: the stream reads entries[selected] of the list
// (pause_options.h, options_stream).
void pictures(gaddr options_page, gaddr list, gaddr game_items) {
    gaddr camera = 0;
    gaddr sound = 0;
    const int count = count_items(game_items, &camera, &sound);

    // The reader is called at once, on this thread, for each word options_stream looks at.
    const gaddr screen = pause_options::options_stream(
        [](gaddr at) { return GREF(std::uint32_t, at); }, options_page, list, count
    );

    // A page with no picture box has nothing to extend.
    if (screen == 0) {
        return;
    }

    const gaddr entries = GREF(std::uint32_t, screen + pause_options::kStreamEntries);

    // Made again only when the game's table is another one (a new level program).
    if (g_made.pictures_for != entries) {
        const gaddr after = sound != 0 ? sound : camera - page::kItemBytes;
        const int before = static_cast<int>((after - game_items) / page::kItemBytes) + 1;

        g_made.pictures_for = entries;
        g_made.pictures = openrac_guest_static(
            pause_options::kStreamEntryBytes * static_cast<gaddr>(count + g_made.extra)
        );
        pause_options::entries_with_extra(
            static_cast<const std::uint32_t*>(G(entries)),
            count,
            before,
            g_made.extra,
            static_cast<std::uint32_t*>(G(g_made.pictures))
        );
    }

    GREF(std::uint32_t, screen + pause_options::kStreamEntries) = g_made.pictures;
}

// The Options page (pause_options.h): its list's items are the game's with Camera in them; they
// become the port's, with the hints and pictures to match. Another page's focus may be no list at
// all: the item grids keep floats where a list keeps its items.
void options_items(gaddr page) {
    // The reader is called at once, on this thread.
    const gaddr list =
        pause_options::options_list([](gaddr at) { return GREF(std::uint32_t, at); }, page);

    // Not the Options page, or its focus is not set yet.
    if (list == 0) {
        return;
    }

    const gaddr items = GREF(std::uint32_t, list + 0x34);
    gaddr camera = 0;
    gaddr sound = 0;

    // The list already holds the port's items.
    if (items != 0 && items == g_made.items) {
        // Ours already, given before the game entered the page: the picture box gets its buffer
        // only then, so its entries are taken now.
        hints(page, g_made.items_for);
        pictures(page, list, g_made.items_for);
        return;
    }

    // The game's own items, which have a Camera item to copy: give the list the port's.
    if (items != 0 && count_items(items, &camera, &sound) > 0 && camera != 0) {
        // A new level program's items: make the pages again for them.
        if (g_made.items_for != items) {
            make(items);
            g_made.hints_for = 0;
        }

        hints(page, items);
        pictures(page, list, items);
        GREF(std::uint32_t, list + 0x34) = g_made.items;
    }
}

// Does update() for a level's pause menu: the Options items, then the Video page's rows. True when
// a setting changed.
// NOLINTNEXTLINE(readability-function-size): update holds the games' menu offsets in game memory; that logic is P3-02's
bool update(gaddr page_menu, gaddr pad) {
    // menu_system.current at +4, .next at +8 (file comment of pause_options.h).
    const gaddr shown = GREF(std::uint32_t, page_menu + 4);

    // No page is current while the menu switches pages.
    if (shown == 0) {
        // Between pages (menu_system.current 0, .next the page coming): the Options page gets its
        // items before the game enters it, or its rows first show without Video and move on the
        // next frame.
        const gaddr next = GREF(std::uint32_t, page_menu + 8);

        // The Video page coming needs no items; any other may be the Options page.
        if (next != 0 && next != g_made.page) {
            options_items(next);
        }

        return false;
    }

    // The mods' pages are mod_ui.cpp's to run.
    if (std::any_of(g_made.mods.begin(), g_made.mods.end(), [&](const Rows& r) {
            return r.page == shown;
        })) {
        return false;  // a mod's page: mod_ui.cpp's
    }

    // Any other page may be the Options page, whose items the port extends.
    if (shown != g_made.page || g_made.page == 0) {
        options_items(shown);
        return false;
    }

    // The port's Video page.
    page::build();
    bool changed = false;
    // The widget steps its int on Cross and on the game's Left and Right, the stick's too: only
    // what the player pressed counts, not the stick pushed up or down onto a row (row_press).
    const RowPress press = row_press(pad);
    bool stepped = false;

    // A row's int left 1 means the widget did not step it this tick.
    for (int i = 0; i < kShownHere; ++i) {
        std::int32_t& v = GREF(std::int32_t, g_made.values + 4 * static_cast<gaddr>(i));

        // The widget moved this row's int; it goes back to 1 in either case.
        if (v != 1) {
            // Only a press the player made steps the setting (the comment above).
            if (press != RowPress::None) {
                // Left and Right say the way; Cross follows the int (2 forward, 0 back).
                // NOLINTBEGIN(readability-avoid-nested-conditional-operator): update holds the games' menu offsets in game memory; that logic is P3-02's
                const int by = press == RowPress::Left    ? -1
                               : press == RowPress::Right ? 1
                                                          : (v > 1 ? 1 : -1);
                // NOLINTEND(readability-avoid-nested-conditional-operator)
                page_step(g_made.top + i, by);
                changed = true;
                stepped = true;
            }

            v = 1;
        }
    }

    std::int32_t& cursor = GREF(std::int32_t, g_made.list + 0x38);

    cursor = std::clamp(cursor, 0, kShownHere - 1);

    // Left and Right step the setting too, when the widget did not.
    if (!stepped && (press == RowPress::Left || press == RowPress::Right)) {
        page_step(g_made.top + cursor, press == RowPress::Right ? 1 : -1);
        changed = true;
    }

    // Fewer rows than before: the window back in them.
    g_made.top = std::max(0, std::min(g_made.top, page_rows() - kShownHere));

    // The window follows the cursor: a row short of each end while there are more that way.
    if (cursor == kShownHere - 1 && g_made.top + kShownHere < page_rows()) {
        ++g_made.top;
        --cursor;
    } else if (cursor == 0 && g_made.top > 0) {
        --g_made.top;
        ++cursor;
    }

    // What the mods read of the page; one of them may draw the rows in the game's place, whose
    // texts are then empty.
    const bool drawn_by_mod = mods::menu_rows::publish(
        OPENRAC_MENU_PAGES, shown_rows(g_made.top, kShownHere, page_rows(), g_made.top + cursor)
    );

    // The rows' texts each tick: the labels first, then the values.
    for (int i = 0; i < kShownHere; ++i) {
        const int row = g_made.top + i;

        page::put_text(
            page::g_pause_rows_text + page::kTextBytes * static_cast<gaddr>(i),
            drawn_by_mod ? std::string() : page_label(row)
        );
        page::put_text(
            page::g_pause_rows_text + page::kTextBytes * static_cast<gaddr>(kShownHere + i),
            drawn_by_mod ? std::string() : page_value(row)
        );
    }

    // A step is saved at once.
    if (changed) {
        settings::save();
    }

    return changed;
}

}  // namespace pause_page

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

// The game's front end, when its program describes one with a Video options page.
const openrac_front_end* front_end() {
    const openrac_front_end* fe = openrac_game_front_end;

    // A front end without a Video list has no page for the port's rows.
    return fe != nullptr && fe->video_list != 0 ? fe : nullptr;
}

}  // namespace

void savestate_restored() {
    // These are port-side caches of guest addresses. The restored RAM and overlay can come from
    // another process, so none of them may be reused by the next menu update.
    page::g_native = {};
    page::g_pause_texts = 0;
    page::g_pause_rows_text = 0;
    pause_page::g_made = {};
}

const char* label(int row) {
    // A row out of range has no name.
    return row >= 0 && row < kRows ? kLabels[row] : "";
}

std::string value(int row) {
    return value_of(row);
}

void step(int row, int by) {
    step_value(row, by);
}

namespace {

// The game pages' rows: the in-game menu's entries marked for them.
std::optional<menu::Id> page_row(int row) {
    const std::vector<menu::Id> rows = debug_overlay::game_page_entries();

    // The list changes with what does something now, so a row may be past it.
    if (row < 0 || row >= static_cast<int>(rows.size())) {
        return std::nullopt;
    }

    return rows[static_cast<std::size_t>(row)];
}

}  // namespace

int page_rows() {
    return static_cast<int>(debug_overlay::game_page_entries().size());
}

std::string page_label(int row) {
    const auto id = page_row(row);

    // A row past the list is shown empty.
    return id ? debug_overlay::game_page_label(*id) : std::string();
}

std::string page_value(int row) {
    const auto id = page_row(row);

    // The same for its value.
    return id ? debug_overlay::game_page_value(*id) : std::string();
}

mods::menu_rows::Shown shown_rows(int first, int count, int total, int cursor) {
    mods::menu_rows::Shown out;

    out.title = in_language("Video");
    out.first = first;
    out.total = total;

    // Each row on the screen: every one of the port's steps with Left and Right.
    for (int at = first; at < std::min(first + count, total); ++at) {
        mods::menu_rows::Row row;
        const auto id = page_row(at);

        row.item = at;
        row.flags = at == cursor ? OPENRAC_MENU_ROW_SELECTED : 0u;

        // The rows after the port's are the mods' items, which open their pages.
        if (id) {
            row.kind = OPENRAC_MENU_ROW_CHOICE;
            row.label = in_language(debug_overlay::game_page_label(*id));
            row.value = in_language(debug_overlay::game_page_value(*id));
            row.flags |= debug_overlay::game_page_enabled(*id) ? 0u : OPENRAC_MENU_ROW_DISABLED;
        } else if (const mods::UiMainItem* item = mods::ui_main_item(at - page_rows())) {
            row.kind = OPENRAC_MENU_ROW_BUTTON;
            row.label = item->label;
        }

        out.rows.push_back(std::move(row));
    }

    return out;
}

void page_step(int row, int by) {
    // A row past the list steps nothing.
    if (const auto id = page_row(row)) {
        debug_overlay::game_page_step(*id, by);
    }
}

// NOLINTBEGIN(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast): GREF and G, guest.h's C macros, cast through void*

bool update(int loaded_overlay) {
    const openrac_front_end* fe = front_end();

    // A game with no Video page in its front end has nothing to update.
    if (fe == nullptr) {
        return false;
    }

    // Only a game that names its video mode byte has one to hold.
    if (fe->video_mode != 0) {
        // The port runs every version at 60 Hz: the game is kept in its own 60 Hz mode (the byte
        // 0; nonzero is PAL's 50 Hz), which its title loop makes the video mode and the next
        // level's time base, as choosing 60 Hz in its menu would.
        GREF(std::uint8_t, fe->video_mode) = 0;
    }

    // The title's pages live in the boot program; every other overlay is a level.
    if (loaded_overlay != OPENRAC_OVERLAY_EXE) {
        // In a level: the pause menu's own Options page, on the level program's menu data.
        return loaded_overlay >= 0 && fe->page_menu != 0
               && pause_page::update(OPENRAC_DATA(fe->page_menu), fe->pad);
    }

    // A game that describes no Video page here (Going Commando's is its host C) has none of these
    // widgets: their words would be read and written at the bottom of game memory.
    return fe->video_page != 0 && page::update(*fe);
}

std::uint32_t text(int id) {
    // A game with no front end has none of the port's texts.
    return front_end() != nullptr ? page::text(id) : 0;
}

RowPress row_press(std::uint32_t pad) {
    // PadState's words and stick, at the offsets options_menu.h gives.
    return row_press(
        GREF(std::uint32_t, pad + 0x1B4),
        GREF(std::uint32_t, pad + 0x1C4),
        GREF(float, pad + 0x108),
        GREF(float, pad + 0x10C)
    );
}

// NOLINTEND(bugprone-casting-through-void, cppcoreguidelines-pro-type-cstyle-cast)

PauseRows pause_rows(int index) {
    // An index past the mods' pages made, or any before the Options page was seen.
    if (index < 0 || index >= static_cast<int>(pause_page::g_made.mods.size())) {
        return {};
    }

    const pause_page::Rows& r = pause_page::g_made.mods[static_cast<std::size_t>(index)];

    return {r.page, r.list, r.rows, r.values, r.title};
}

std::uint32_t options_items() {
    const openrac_front_end* fe = front_end();

    // A list that already had Video keeps the game's own items, which count as none.
    return fe != nullptr && page::g_native.items != fe->options_items ? page::g_native.items : 0;
}

}  // namespace openrac::frontend::options_menu
