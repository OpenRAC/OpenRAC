//! The window's title bar: the system's own, or the launcher's, drawn in the header as each
//! system draws its own (src/components/WindowControls.svelte).
//!
//! The launcher's bar is the header with the window buttons in it: on macOS the system's own
//! buttons, moved into the header; on Windows and Linux buttons drawn as Windows 11 and GNOME
//! draw theirs. This file decides which bar a window gets and where its buttons go. The window
//! itself is set up in src-tauri/src/title_bar.rs.

use serde::{Deserialize, Serialize};

use crate::actions::Platform;

/// The player's choice in Settings, General.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub enum TitleBar {
    /// The launcher's bar where it looks like the system's (macOS, Windows, GNOME), else the
    /// system's.
    #[default]
    Auto,
    /// Always the launcher's bar.
    Custom,
    /// Always the system's bar.
    System,
}

/// A window button.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub enum WindowButton {
    Minimize,
    Maximize,
    Close,
}

/// Which buttons the bar shows, and on which side. `start` is the left in a left to right
/// language.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct ButtonLayout {
    pub start: Vec<WindowButton>,
    pub end: Vec<WindowButton>,
}

impl ButtonLayout {
    /// Windows' buttons: all three, on the right.
    pub fn windows() -> Self {
        Self { start: Vec::new(), end: vec![WindowButton::Minimize, WindowButton::Maximize, WindowButton::Close] }
    }

    /// macOS' buttons: all three, on the left (the system draws them).
    pub fn macos() -> Self {
        Self { start: vec![WindowButton::Close, WindowButton::Minimize, WindowButton::Maximize], end: Vec::new() }
    }

    /// GNOME's default (`appmenu:close`): only Close, on the right.
    pub fn gnome() -> Self {
        Self { start: Vec::new(), end: vec![WindowButton::Close] }
    }
}

/// What the page draws: sent by `title_bar_view` (src-tauri/src/title_bar.rs).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, ts_rs::TS)]
#[serde(rename_all = "camelCase")]
pub struct TitleBarView {
    /// The window has the launcher's bar: the page draws the buttons and the drag area.
    pub custom: bool,
    pub platform: Platform,
    pub layout: ButtonLayout,
    /// Windows 11 or newer; Windows 10 gets its square glyphs.
    pub windows11: bool,
    /// The settings ask for another bar than the window has, and only a restart changes it
    /// (macOS sets its bar up when the window opens).
    pub restart: bool,
}

/// Whether the window gets the launcher's bar. `desktop` is `XDG_CURRENT_DESKTOP` on Linux.
///
/// Auto picks it where the drawn buttons match the system's: macOS, Windows, and Linux desktops
/// built on GNOME. Other Linux desktops (KDE, tiling window managers, a Steam Deck's game mode)
/// draw their own frames, or none, and keep them.
pub fn custom(choice: TitleBar, platform: Platform, desktop: &str) -> bool {
    match choice {
        TitleBar::System => false,
        TitleBar::Custom => matches!(platform, Platform::Linux | Platform::Macos | Platform::Windows),
        TitleBar::Auto => match platform {
            Platform::Macos | Platform::Windows => true,
            Platform::Linux => gnome_like(desktop),
            Platform::Android | Platform::Ios => false,
        },
    }
}

/// Whether a Linux desktop draws GNOME's window buttons: GNOME itself and the desktops that use
/// its window manager and headerbars (Ubuntu's, Pop!_OS').
fn gnome_like(desktop: &str) -> bool {
    desktop.split(':').any(|name| {
        let name = name.trim().to_ascii_lowercase();
        name == "gnome" || name == "gnome-classic" || name == "ubuntu" || name == "pop"
    })
}

/// The buttons of a GTK decoration layout (GtkSettings `gtk-decoration-layout`, GNOME's
/// `button-layout`): `start:end`, each a comma list. Names other than the three buttons (appmenu,
/// icon, spacer) are left out; an empty or broken value gives GNOME's default.
pub fn parse_layout(layout: &str) -> ButtonLayout {
    let Some((start, end)) = layout.split_once(':') else { return ButtonLayout::gnome() };
    let side = |part: &str| {
        let mut buttons = Vec::new();
        for name in part.split(',') {
            let button = match name.trim() {
                "minimize" => WindowButton::Minimize,
                "maximize" => WindowButton::Maximize,
                "close" => WindowButton::Close,
                _ => continue,
            };
            if !buttons.contains(&button) {
                buttons.push(button);
            }
        }
        buttons
    };
    ButtonLayout { start: side(start), end: side(end) }
}

/// What a double click on the bar does on macOS, from the global default
/// `AppleActionOnDoubleClick` (System Settings, Desktop & Dock): "Minimize", "None", or zoom
/// ("Maximize", and the default when it is not set).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum DoubleClick {
    Zoom,
    Minimize,
    Nothing,
}

pub fn macos_double_click(value: &str) -> DoubleClick {
    match value.trim() {
        "Minimize" => DoubleClick::Minimize,
        "None" => DoubleClick::Nothing,
        _ => DoubleClick::Zoom,
    }
}

/// Whether a Windows build number is Windows 11 or newer (build 22000).
pub fn windows_11(build: &str) -> bool {
    build.trim().parse::<u32>().is_ok_and(|b| b >= 22000)
}

#[cfg(test)]
mod tests {
    use super::*;
    use WindowButton::{Close, Maximize, Minimize};

    #[test]
    fn auto_picks_the_drawn_bar_where_it_matches_the_system() {
        assert!(custom(TitleBar::Auto, Platform::Windows, ""));
        assert!(custom(TitleBar::Auto, Platform::Macos, ""));
        assert!(custom(TitleBar::Auto, Platform::Linux, "GNOME"));
        assert!(custom(TitleBar::Auto, Platform::Linux, "ubuntu:GNOME"));
        assert!(!custom(TitleBar::Auto, Platform::Linux, "KDE"));
        assert!(!custom(TitleBar::Auto, Platform::Linux, "sway"));
        assert!(!custom(TitleBar::Auto, Platform::Linux, "gamescope"));
        assert!(!custom(TitleBar::Auto, Platform::Linux, ""));
        assert!(!custom(TitleBar::Auto, Platform::Android, "GNOME"));
    }

    #[test]
    fn the_choice_wins_over_auto() {
        assert!(custom(TitleBar::Custom, Platform::Linux, "KDE"));
        assert!(!custom(TitleBar::System, Platform::Windows, ""));
        assert!(!custom(TitleBar::Custom, Platform::Android, ""));
    }

    #[test]
    fn a_gtk_layout_gives_its_buttons_in_order() {
        assert_eq!(parse_layout("appmenu:close"), ButtonLayout { start: vec![], end: vec![Close] });
        assert_eq!(
            parse_layout("appmenu:minimize,maximize,close"),
            ButtonLayout { start: vec![], end: vec![Minimize, Maximize, Close] }
        );
        assert_eq!(
            parse_layout("close,minimize,maximize:icon"),
            ButtonLayout { start: vec![Close, Minimize, Maximize], end: vec![] }
        );
        assert_eq!(parse_layout(" close , close :"), ButtonLayout { start: vec![Close], end: vec![] });
    }

    #[test]
    fn a_broken_layout_gives_gnomes_default() {
        assert_eq!(parse_layout(""), ButtonLayout::gnome());
        assert_eq!(parse_layout("close"), ButtonLayout::gnome());
    }

    #[test]
    fn macos_double_click_follows_the_setting() {
        assert_eq!(macos_double_click("Maximize\n"), DoubleClick::Zoom);
        assert_eq!(macos_double_click(""), DoubleClick::Zoom);
        assert_eq!(macos_double_click("Minimize"), DoubleClick::Minimize);
        assert_eq!(macos_double_click("None"), DoubleClick::Nothing);
    }

    #[test]
    fn windows_11_starts_at_build_22000() {
        assert!(windows_11("22000"));
        assert!(windows_11("26100\n"));
        assert!(!windows_11("19045"));
        assert!(!windows_11("x"));
    }
}
