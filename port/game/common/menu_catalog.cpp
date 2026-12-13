// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors
//
// The in-game menu's entries (menu_catalog.h).

#include "menu_catalog.h"

#include <array>

namespace openrac::frontend::menu {

namespace {

// Short names for the screens an entry is offered on, so each row of the table fits.
constexpr std::uint8_t kD = kDesktop;
constexpr std::uint8_t kT = kTouch;
constexpr std::uint8_t kA = kEverywhere;
// Also on the game's own Video pages.
constexpr std::uint8_t kDG = kDesktop | kGamePage;
constexpr std::uint8_t kAG = kEverywhere | kGamePage;

// Short names for the kinds, for the same reason.
constexpr Kind kSwitch = Kind::Switch;
constexpr Kind kChoice = Kind::Choice;
constexpr Kind kAction = Kind::Action;
constexpr Kind kNote = Kind::Note;
constexpr Kind kPanel = Kind::Panel;

// Every entry, one row each, in Id's order (in_order checks it).
// clang-format off
constexpr Entry kEntries[] = {
    // ---- Graphics ----
    {Id::FullScreen, Tab::Graphics, "Display", kSwitch, kD, "Full screen",
     "Fills the screen with the game's window, or gives the window back. Its key is in Controls, Hotkeys."},
    {Id::DisplayMode, Tab::Graphics, "Display", kChoice, kDG, "Display mode",
     "Windowed, or borderless full screen at the display's own resolution."},
    {Id::Monitor, Tab::Graphics, "Display", kChoice, kD, "Monitor",
     "The display the game goes full screen on: the window's own, or a display by its number."},
    {Id::MenuSize, Tab::Graphics, "Display", kChoice, kA, "Menu size",
     "How large this menu and its text are. Auto sizes it to the screen; the steps make it "
     "smaller or larger from there."},
    {Id::Picture, Tab::Graphics, "Picture", kChoice, kAG, "Picture",
     "The picture's shape: the console's 4:3, a wide screen, or the whole window."},
    {Id::GameplayFov, Tab::Graphics, "Picture", Kind::Slider, kAG, "Field of View",
     "Adjusts how much of the world you see during gameplay. 100% is the original camera view."},
    {Id::Hud, Tab::Graphics, "Picture", kChoice, kAG, "HUD",
     "Where the HUD sits on a wide picture: in the 4:3 middle, as on a console, or out at the "
     "screen's edges."},
    {Id::RenderScale, Tab::Graphics, "Picture", kChoice, kAG, "Render scale",
     "How many pixels the 3D world is drawn with, against the window's. Lower it on a slow "
     "device; raise it for a sharper picture."},
    {Id::Msaa, Tab::Graphics, "Picture", kChoice, kAG, "Anti-aliasing",
     "Smooths edges in standard graphics. Enhanced Graphics always uses one sample per pixel."},
    {Id::Anisotropy, Tab::Graphics, "Picture", kChoice, kAG, "Anisotropic filtering",
     "Keeps floors and walls sharp when seen at a slant. Cheap on most graphics cards."},
    {Id::DrawDistance, Tab::Graphics, "Picture", kChoice, kAG, "Draw distance",
     "How far away things are still drawn. Original stops where the console did; the larger "
     "steps draw farther, and Unlimited draws everything in view. What the game hides from a "
     "place stays hidden."},
    {Id::ActiveDistance, Tab::Graphics, "Picture", kChoice, kA, "Active distance",
     "What far things do in the picture. The game always runs as on the console. Match animates "
     "the far things the game has not woken yet, in the picture only; Original shows them "
     "standing still."},
    {Id::FrameRate, Tab::Graphics, "Frames", kChoice, kAG, "Frame rate",
     "Original keeps the console's rate. The others draw extra frames between the game's ticks: "
     "as fast as the display, up to a cap, or without a limit. The game itself runs at its own "
     "speed either way."},
    // Desktop only: on Android the display's rate is the system's, and Frame rate's list of caps
    // is enough there.
    {Id::FrameCap, Tab::Graphics, "Frames", kChoice, kD, "Frame cap",
     "The most frames a second, in steps of 5, while Frame rate is capped."},
    {Id::VSync, Tab::Graphics, "Frames", kChoice, kAG, "VSync",
     "Waits for the display before showing a frame, which stops tearing. Off shows frames as "
     "soon as they are drawn."},
    {Id::FrameCounter, Tab::Graphics, "Frames", kChoice, kAG, "Frame counter",
     "Shows the frames a second in a corner of the picture. Its key is in Controls, Hotkeys."},
    {Id::FrameCounterPlace, Tab::Graphics, "Frames", kChoice, kA, "Frame counter place",
     "The corner of the picture the frame counter sits in."},
    {Id::Hdr, Tab::Graphics, "HDR", kChoice, kAG, "HDR",
     "High dynamic range output, whenever the screen offers it, with Vulkan or with Metal on "
     "macOS. Turned on from Off, it starts with the game's next start (at once with Metal)."},
    {Id::HdrPaperWhite, Tab::Graphics, "HDR", kChoice, kA, "HDR paper white",
     "How bright the game's white is in HDR. System takes the brightness the system gives "
     "ordinary pictures."},
    {Id::HdrPeak, Tab::Graphics, "HDR", kChoice, kA, "HDR peak",
     "The brightest that glows and explosions may go in HDR, also told to the display. Display "
     "takes what the display reports. Where the system sets the brightness (Android, macOS), "
     "it can only go lower."},
    {Id::HdrHighlights, Tab::Graphics, "HDR", Kind::Slider, kA, "HDR highlights",
     "How much brighter than white glows and explosions get. 0% is as in SDR."},
    {Id::HdrSdrHue, Tab::Graphics, "HDR", Kind::Slider, kA, "SDR hue",
     "Gives very bright colours their SDR hue. In SDR, fire looks orange; in HDR, redder. 0% "
     "keeps the HDR hue."},
    {Id::HdrSdrChroma, Tab::Graphics, "HDR", Kind::Slider, kA, "SDR chrominance",
     "Gives very bright colours their SDR saturation, which fades them towards white. 0% "
     "keeps the HDR saturation."},
    {Id::HdrBlowout, Tab::Graphics, "HDR", Kind::Slider, kA, "HDR blowout",
     "Makes very bright light fade to white. 0% is off."},
    {Id::HdrStatus, Tab::Graphics, "HDR", kNote, kA, "HDR status",
     "What the display and the system give the game for HDR now."},
    {Id::LowLatency, Tab::Graphics, "Latency", kSwitch, kA, "Low-latency frames",
     "Queues fewer frames for the display and holds none back, so a press shows sooner. Off "
     "keeps the timing players have learnt."},
    {Id::ResponsiveControls, Tab::Graphics, "Latency", kSwitch, kA, "Responsive controls",
     "Reads the controller again just before each tick, and turns the camera between ticks "
     "with the right stick as it is now. Off keeps the timing players have learnt."},

    {Id::GpuBreadcrumbs, Tab::Graphics, "Diagnostics", kSwitch, kA, "GPU breadcrumbs (restart)",
     "Records GPU progress to help diagnose graphics crashes. Restart the game to apply changes."},

    // ---- Enhanced ----
    {Id::EnhancedStatus, Tab::Enhanced, "Enhanced graphics", kNote, kA, "Enhanced graphics",
     "Why the enhanced graphics cannot be changed now, and what to do about it."},
    {Id::EnhancedGraphics, Tab::Enhanced, "Enhanced graphics", kSwitch, kAG, "Enable enhanced mode",
     "Bounced light, modern shadows and ambient occlusion over the original lighting. Off shows "
     "the game as the console drew it."},
    {Id::EnhancedLow, Tab::Enhanced, "Presets", kAction, kA, "Low",
     "75% render scale, low shadow resolution and performance upscaling."},
    {Id::EnhancedMedium, Tab::Enhanced, "Presets", kAction, kA, "Medium",
     "100% render scale, medium shadow resolution and balanced upscaling."},
    {Id::EnhancedHigh, Tab::Enhanced, "Presets", kAction, kA, "High",
     "100% render scale, high shadow resolution and quality upscaling."},
    {Id::ShadowQuality, Tab::Enhanced, "Advanced", kChoice, kA, "Shadow quality",
     "Off uses original shadows. Higher quality sharpens modern shadows at a higher GPU cost."},
    {Id::ShadowFilter, Tab::Enhanced, "Advanced", kChoice, kA, "Shadow filtering",
     "Soft blurs shadow edges with a wide filter; Fast costs less and leaves them harder."},
    {Id::OcclusionQuality, Tab::Enhanced, "Advanced", kChoice, kA, "Occlusion quality",
     "Quality traces more directions for smoother occlusion; Performance costs less."},
    {Id::TextureUpscaling, Tab::Enhanced, "Advanced", kChoice, kA, "Texture upscaling",
     "Normal draws the world's textures as they are; Edge-aware enlarges them twice with sharp "
     "edges."},
    {Id::EffectsDetail, Tab::Enhanced, "Advanced", kChoice, kA, "Effects detail",
     "Controls water geometry, foliage and blended lighting, and far shadow updates."},
    {Id::EarlyLightingQuality, Tab::Enhanced, "Advanced", kChoice, kA, "Early Lit cache quality",
     "Normal stores one lighting sample per 4x4 pixels. High stores one per 2x2 pixels."},
    {Id::Upscaling, Tab::Enhanced, "Advanced", kChoice, kA, "Upscaling",
     "Draws fewer pixels and builds the full picture from several frames. The named upscaler is "
     "the one this device uses."},
    {Id::Sharpening, Tab::Enhanced, "Advanced", kChoice, kA, "Sharpening",
     "How much the upscaler sharpens the picture it builds."},
    {Id::MotionBlur, Tab::Enhanced, "Advanced", kSwitch, kA, "Motion blur",
     "Blurs what moves fast across the picture."},
    {Id::MotionBlurQuality, Tab::Enhanced, "Advanced", kChoice, kA, "Motion blur quality",
     "Quality finds blur trails at full resolution; Performance costs less with nearly the same "
     "trails."},
    {Id::ColorCorrection, Tab::Enhanced, "Advanced", kSwitch, kA, "Color correction",
     "A filmic tone curve (AgX) for the enhanced lighting's brighter colours."},
    {Id::Brightness, Tab::Enhanced, "Advanced", kChoice, kA, "Brightness",
     "The picture's brightness under color correction."},
    {Id::EnhancedReset, Tab::Enhanced, "Advanced", kAction, kA, "Reset to defaults",
     "Restores Enhanced Graphics defaults and keeps your render scale. Press twice to confirm."},
    {Id::OcclusionHiZ, Tab::Enhanced, "Experimental", kSwitch, kA, "Hierarchical depth (Hi-Z)",
     "An experimental method that uses a depth hierarchy to improve GTAO performance."},
    {Id::EnhancedAdvanced, Tab::Enhanced, "Developer settings", kSwitch, kD,
     "Enhanced Developer Settings",
     "Open developer controls for enhanced rendering, water and diagnostics."},
    {Id::EnhancedMaterials, Tab::Enhanced, "Developer settings", kSwitch, kD, "Material Studio",
     "Open the enhanced material editor for the current level."},

    // ---- Game ----
    // hidden: Photo mode waits for a later release; the freecam is back until then.
    // {Id::PhotoMode, Tab::Game, "Photo mode", kAction, kA, "Photo mode",
    //  "Holds the game and gives you a free camera, to take pictures or film. Esc or B leaves. Its "
    //  "keys are in Controls; its shortcut is in Controls, Hotkeys."},
    // hidden end
    {Id::Volume, Tab::Game, "Sound", kChoice, kA, "Volume",
     "The game's volume, in steps of 10%. Its keys are in Controls, Hotkeys."},
    {Id::MuteInBackground, Tab::Game, "Sound", kSwitch, kD, "Mute in background",
     "Silences the game while another window has the focus."},
    {Id::SkipCutscenes, Tab::Game, "Game", kSwitch, kA, "Skip cutscenes",
     "Start skips a cutscene, as it does on the console once the scene has been seen."},
    {Id::CutsceneWidescreen, Tab::Game, "Game", kSwitch, kA, "Cutscenes in 16:9",
     "Going Commando, in a wide picture: cutscenes fill the picture, with no bars. Off keeps "
     "the 4:3 bars."},

    // ---- Controls ----
    {Id::ControlsFile, Tab::Controls, "Controller", kChoice, kA, "Change the controls of",
     "This game: only it, and what is not changed here comes from every game. Every game: what "
     "each game reads unless its own controls change it."},
    {Id::ControlsPlayer, Tab::Controls, "Controller", kChoice, kA, "For",
     "Every player, or player 1 or 2 alone: a player's own controls go over every player's."},
    {Id::ControlsPlayerReset, Tab::Controls, "Controller", kAction, kA, "Player as every player",
     "Takes the player's own controls away: they read every player's again."},
    {Id::ControlsStatus, Tab::Controls, "Controller", kPanel, kA, "Controller",
     "Changes are saved and used at once. A button held as it is bound presses its new control "
     "only once let go and pressed again."},
    {Id::ControllerBindings, Tab::Controls, "Buttons", kPanel, kA, "Controller bindings",
     "What presses each of the pad's controls on a controller. Pick one to replace it, add a "
     "button or a 2-button combo, remove one or go back to the default. A mark: another control "
     "has that button too, and both press."},
    {Id::LeftStick, Tab::Controls, "Left stick", kPanel, kA, "Left stick",
     "Dead zone, outer edge, sensitivity and inversion. The picture shows the stick as the "
     "controller gives it (grey) and as the game reads it (green). The game has its own dead "
     "zone: the port adds none unless set here."},
    {Id::RightStick, Tab::Controls, "Right stick", kPanel, kA, "Right stick",
     "Dead zone, outer edge, sensitivity and inversion. The picture shows the stick as the "
     "controller gives it (grey) and as the game reads it (green)."},
    {Id::TriggerPoint, Tab::Controls, "Triggers and buttons", kChoice, kA, "Trigger press point",
     "How far a trigger is pulled before it presses."},
    {Id::FaceButtons, Tab::Controls, "Triggers and buttons", kChoice, kA, "Face buttons",
     "By position, or by label: on a pad with A on the right (Nintendo's), the button marked A "
     "is South."},
    {Id::PadBackground, Tab::Controls, "Triggers and buttons", kSwitch, kD,
     "Controllers work in the background",
     "The controllers still play while another window is in front. Off: the game ignores them "
     "while it is alt-tabbed or minimised."},
    {Id::RumbleStrength, Tab::Controls, "Vibration", kChoice, kA, "Vibration",
     "How strong the controller vibrates. Off: never."},
    {Id::RumbleStyle, Tab::Controls, "Vibration", kChoice, kA, "Vibration style",
     "Enhanced: smoother and easier to feel on modern controllers. Classic: the game's raw "
     "values."},
    {Id::RumbleTriggers, Tab::Controls, "Vibration", kSwitch, kA, "Vibration in the triggers",
     "Also vibrate the triggers, on controllers that have trigger motors (Xbox One and later)."},
    {Id::RumblePhone, Tab::Controls, "Vibration", kSwitch, kT, "Vibrate the phone",
     "With touch controls, the phone or tablet vibrates."},
    {Id::ConnectedControllers, Tab::Controls, "Players", kPanel, kA, "Controllers connected",
     "Each controller connected, lit while a button is pressed on it, and the player it is."},
    {Id::PlayersReset, Tab::Controls, "Players", kAction, kA, "Players back to the defaults",
     "Each player takes the next free controller again. Players are the same in every game."},
    {Id::PlayerOne, Tab::Controls, "Player 1", kPanel, kA, "Player 1",
     "Player 1's controller and keyboard. Players are the same in every game."},
    {Id::PlayerTwo, Tab::Controls, "Player 2", kPanel, kA, "Player 2",
     "Player 2's controller and keyboard. Players are the same in every game."},
    {Id::MenuOpen, Tab::Controls, "Menu", kPanel, kD, "Open the menu",
     "The key and the controller button that open and close this menu. Any controller's Select "
     "and Start pressed together do too. The key is kept by its place on the keyboard; Alt "
     "counts pressed by itself, so Alt+Return still goes full screen."},
    {Id::KeyboardMouse, Tab::Controls, "Keyboard and mouse", kPanel, kD, "Keyboard and mouse",
     "The mouse's sensitivity and feel, and the key for each action. Pick a key's row to replace "
     "it (press the new key, mouse button or wheel; Esc cancels), add a second or remove one. A "
     "mark: another action has that key too."},
    {Id::Shortcuts, Tab::Controls, "Hotkeys", kPanel, kD, "Hotkeys",
     "The keys for the port's own actions: a screenshot, full screen, the volume, the texture "
     "pack and the developer's tools. Pick a row and press the new key; Ctrl, Shift or Alt may be held with "
     "it. Esc cancels, Delete leaves it with no key. A mark: another shortcut has that key too."},
    {Id::FreecamHelp, Tab::Controls, "Freecam", kNote, kA, "Freecam keys",
     "How to move the freecam (Developer tab), with the keyboard or the controller."},
    // hidden: Photo mode waits for a later release; the freecam is back until then.
    // {Id::PhotoModeKeys, Tab::Controls, "Photo mode", kNote, kA, "Photo mode keys",
    //  "How to move photo mode's camera (Game tab), with the keyboard or the controller."},
    // hidden end
    {Id::TouchActionButtons, Tab::Controls, "Touch controls", kSwitch, kT, "Action buttons",
     "Buttons that show what they do (jump, fire, the ship's boost) and change with what the game "
     "is doing. Off: the DualShock's buttons."},
    {Id::TouchButtonSize, Tab::Controls, "Touch controls", kChoice, kT, "Button size",
     "The on-screen buttons' size."},
    {Id::TouchCameraSpeed, Tab::Controls, "Touch controls", kChoice, kT, "Camera speed",
     "How fast a finger dragged over the screen turns the camera."},
    {Id::TouchMoveControls, Tab::Controls, "Touch controls", kAction, kT, "Edit the on-screen buttons",
     "Drag the on-screen buttons where your thumbs want them. The game waits meanwhile."},
    {Id::ControlsReset, Tab::Controls, "Reset", kAction, kA, "Reset these controls",
     "This game's controls go back to every game's, or every game's to the defaults. Pressed "
     "twice: the first asks."},

    // ---- Developer ----
    {Id::DebugOverlay, Tab::Developer, "Inspect", kSwitch, kA, "Debug overlay",
     "The frame's timings, the renderer's passes, memory, mobys and the game's state. Its key "
     "is in Controls, Hotkeys."},
    {Id::MobyPicker, Tab::Developer, "Inspect", kSwitch, kD, "Moby picker",
     "Click a moby in the picture to select it and see its fields."},
    {Id::ObjectViewer, Tab::Developer, "Inspect", kSwitch, kD, "Object viewer",
     "Look at a picked object on its own: its model, bones, lights and materials."},
    {Id::MeatProxyReview, Tab::Developer, "Inspect", kSwitch, kD, "Meat Proxy Review",
     "Open saved camera views and record feedback."},
    {Id::TexturePack, Tab::Developer, "Textures", kSwitch, kA, "Texture pack",
     "Shows or hides the texture pack's pictures, to compare them with the game's. Menus and the "
     "font change at once; world textures change at the next level."},
    {Id::TexturePackBackground, Tab::Developer, "Textures", kSwitch, kA,
     "Load PCSX2 pack in background",
     "Reads a PCSX2 pack's pictures on another thread. The original picture shows until the "
     "new one is ready, so the game does not wait for the disk. Counts from the next start."},
    {Id::TexturePackPrecache, Tab::Developer, "Textures", kSwitch, kA,
     "Precache PCSX2 pack",
     "Reads a PCSX2 pack's pictures at the start, smallest files first, until the cache is full. "
     "Uses more memory. Counts from the next start."},
    {Id::LevelSelect, Tab::Developer, "Level", kAction, kA, "Level select",
     "Goes to another level. Its key is in Controls, Hotkeys."},
    {Id::KeepPaused, Tab::Developer, "Time", kSwitch, kA, "Keep paused",
     "The game waits while the menu is open; this keeps it paused once the menu is closed. A "
     "key pauses and resumes in play (Controls, Hotkeys)."},
    {Id::StepTick, Tab::Developer, "Time", kAction, kA, "Step one tick",
     "Runs the game for one tick and pauses it again. Its key is in Controls, Hotkeys."},
    {Id::Speed, Tab::Developer, "Time", kChoice, kA, "Speed",
     "Slows the game down, to half, a quarter and so on. Its keys are in Controls, Hotkeys."},
    {Id::Screenshot, Tab::Developer, "Capture", kAction, kA, "Screenshot",
     "Saves the picture once the menu has closed. Its key takes one in play (Controls, Hotkeys)."},
    {Id::RecordGameplay, Tab::Developer, "Record diagnostics", kAction, kA, "Gameplay recording",
     "Records while you play, for the length below. Use it to catch stutters or a slow place or "
     "moment. It starts a moment after the menu closes; opening the menu ends it, and its "
     "report is copied and saved. A key starts and stops one too (Controls, Hotkeys). "
     "Recordings are in the Files tab."},
    {Id::RecordLength, Tab::Developer, "Record diagnostics", kChoice, kA, "Recording length",
     "How long a gameplay recording runs, or until it is stopped."},
    {Id::RecordSweep, Tab::Developer, "Record diagnostics", kAction, kA, "Graphics sweep",
     "Stand still while it runs: it changes the graphics settings every few seconds, with "
     "VSync off, and measures what each one costs. With Enhanced graphics on it times their "
     "parts; off, the base game's options."},
    {Id::SlowCpu, Tab::Developer, "Performance", kChoice, kA, "Simulate slow CPU",
     "Makes each frame's work take longer, as on a weaker device's processor, to test how the "
     "game copes."},
    {Id::Freecam, Tab::Developer, "Freecam", kSwitch, kA, "Freecam",
     "A camera of your own, flown with the keyboard and mouse or a gamepad while the game goes "
     "on."},
    {Id::FreecamMode, Tab::Developer, "Freecam", kChoice, kA, "Mode",
     "Free look flies anywhere; Culling inspection shows what the game's camera would draw."},
    {Id::FreecamInspect, Tab::Developer, "Freecam", kChoice, kA, "Inspect",
     "Whose culling is shown: the main camera's, or one of the shadow cascades' (with modern "
     "shadows on)."},
    {Id::FreecamSpeed, Tab::Developer, "Freecam", kChoice, kA, "Fly speed",
     "How fast the freecam flies, in the game's units a second."},
    {Id::FreecamReturn, Tab::Developer, "Freecam", kChoice, kA, "Return",
     "How the view goes back to the game's camera. Glide moves smoothly; Jump switches at once."},
    {Id::FreecamReturnTime, Tab::Developer, "Freecam", kChoice, kA, "Return time",
     "How long the glide back takes."},
    {Id::FreecamFace, Tab::Developer, "Freecam", kAction, kA, "Face the hero",
     "Puts the freecam in front of Ratchet, looking at him."},
    {Id::FreecamFaceDistance, Tab::Developer, "Freecam", kChoice, kA, "Face distance",
     "How far in front of Ratchet Face the hero puts the freecam."},
    {Id::FreecamFaceHeight, Tab::Developer, "Freecam", kChoice, kA, "Face height",
     "How high above Ratchet's feet Face the hero puts the freecam."},
    {Id::FreecamReset, Tab::Developer, "Freecam", kAction, kA, "Reset to game camera",
     "Puts the freecam where the game's camera is."},
    {Id::FreecamExit, Tab::Developer, "Freecam", kAction, kA, "Exit freecam",
     "Gives the view back to the game and puts the fly settings back as they came."},
    // ---- Files ----
    {Id::FilePlaces, Tab::Files, "Your files", kPanel, kA, "Your files",
     "Where OpenRAC keeps what it saves. Pick a row to open its folder; when it cannot be "
     "opened, its path is copied."},

    // ---- Program ----
    {Id::Quit, Tab::Program, "", kAction, kA, "Quit game",
     "Closes the game. Progress since the last save is lost."},
};
// clang-format on

// Each tab's name on the bar, in Tab's order.
constexpr std::array<const char*, kTabs> kTabNames =
    {"Graphics", "Enhanced", "Game", "Controls", "Developer", "Files", "Program"};

// The entries by Id, checked as the program is compiled: each Id once, in order.
constexpr bool in_order() {
    // A missing or extra row would shift every Id after it.
    if (std::size(kEntries) != static_cast<std::size_t>(kIds)) {
        return false;
    }

    // entry() indexes the table by Id, so row i must hold Id i.
    for (int i = 0; i < kIds; ++i) {
        // A row out of place would make entry() return another option.
        if (static_cast<int>(kEntries[i].id) != i) {
            return false;
        }
    }

    return true;
}

static_assert(in_order(), "menu_catalog.cpp: one entry per Id, in the Id's order");

}  // namespace

std::span<const Entry> entries() {
    return kEntries;
}

const Entry& entry(Id id) {
    return kEntries[static_cast<int>(id)];
}

// Each entry's name for the mods, in Id's order. Never rename one: mods use them.
constexpr std::array<const char*, kIds> kOptionNames = {
    "full_screen",
    "display_mode",
    "monitor",
    "menu_size",
    "picture",
    "gameplay_fov",
    "hud",
    "render_scale",
    "msaa",
    "anisotropy",
    "draw_distance",
    "active_distance",
    "frame_rate",
    "frame_cap",
    "vsync",
    "frame_counter",
    "frame_counter_place",
    "hdr",
    "hdr_paper_white",
    "hdr_peak",
    "hdr_highlights",
    "hdr_sdr_hue",
    "hdr_sdr_chroma",
    "hdr_blowout",
    "hdr_status",
    "low_latency",
    "responsive_controls",
    "gpu_breadcrumbs",
    "enhanced_status",
    "enhanced_graphics",
    "enhanced_low",
    "enhanced_medium",
    "enhanced_high",
    "shadow_quality",
    "shadow_filter",
    "occlusion_quality",
    "texture_upscaling",
    "effects_detail",
    "early_lighting_quality",
    "upscaling",
    "sharpening",
    "motion_blur",
    "motion_blur_quality",
    "color_correction",
    "brightness",
    "enhanced_reset",
    "occlusion_hi_z",
    "enhanced_advanced",
    "enhanced_materials",
    // hidden: Photo mode waits for a later release; the freecam is back until then.
    // "photo_mode",
    // hidden end
    "volume",
    "mute_in_background",
    "skip_cutscenes",
    "cutscene_widescreen",
    "controls_file",
    "controls_player",
    "controls_player_reset",
    "controls_status",
    "controller_bindings",
    "left_stick",
    "right_stick",
    "trigger_point",
    "face_buttons",
    "pad_background",
    "rumble_strength",
    "rumble_style",
    "rumble_triggers",
    "rumble_phone",
    "connected_controllers",
    "players_reset",
    "player_one",
    "player_two",
    "menu_open",
    "keyboard_mouse",
    "shortcuts",
    "freecam_help",
    // hidden: Photo mode waits for a later release; the freecam is back until then.
    // "photo_mode_keys",
    // hidden end
    "touch_action_buttons",
    "touch_button_size",
    "touch_camera_speed",
    "touch_move_controls",
    "controls_reset",
    "debug_overlay",
    "moby_picker",
    "object_viewer",
    "meat_proxy_review",
    "texture_pack",
    "texture_pack_background",
    "texture_pack_precache",
    "level_select",
    "keep_paused",
    "step_tick",
    "speed",
    "screenshot",
    "record_gameplay",
    "record_length",
    "record_sweep",
    "slow_cpu",
    "freecam",
    "freecam_mode",
    "freecam_inspect",
    "freecam_speed",
    "freecam_return",
    "freecam_return_time",
    "freecam_face",
    "freecam_face_distance",
    "freecam_face_height",
    "freecam_reset",
    "freecam_exit",
    "file_places",
    "quit",
};

const char* option_name(Id id) {
    return kOptionNames[static_cast<std::size_t>(id)];
}

std::optional<Id> option_named(std::string_view name) {
    // The names are in Id's order, so a match's index is its Id.
    for (std::size_t i = 0; i < kOptionNames.size(); ++i) {
        // A mod's name must match exactly, case and all.
        if (name == kOptionNames[i]) {
            return static_cast<Id>(i);
        }
    }

    return std::nullopt;
}

const char* tab_name(Tab tab) {
    return kTabNames[static_cast<std::size_t>(tab)];
}

}  // namespace openrac::frontend::menu
