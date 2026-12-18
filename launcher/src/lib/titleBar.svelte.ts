// The launcher's title bar on a desktop (src-tauri/src/title_bar.rs): which bar the window has,
// and the window's state the buttons show (in front or not, maximized, full screen). The header
// draws it (Header.svelte, WindowControls.svelte).
//
// In the browser preview, ?windows, ?macos or neither (Linux) picks the system, ?systembar the
// system's bar; ?inactive, ?maximized, ?fullscreen and ?hover=<button> set what the buttons show,
// for pictures.
import { api, inTauri, onAndroid, type TitleBarView } from "./api";
import { onLight } from "./snow";

interface TitleBarState {
  /** What the launcher says; null until it has, and on Android. */
  view: TitleBarView | null;
  /** The window is in front: the buttons are dimmed when it is not. */
  focused: boolean;
  maximized: boolean;
  /** Full screen: no buttons and no room for them (macOS hides its own). On macOS it turns as
   *  the window starts to go in or out, so the room for the buttons opens or folds with it. */
  fullscreen: boolean;
}

/** macOS is moving the window in or out of full screen: a resize then still says the old state. */
let moving = false;

export const titleBar = $state<TitleBarState>({
  view: null,
  focused: true,
  maximized: false,
  fullscreen: false,
});

/** The launcher draws the bar now. */
export function customBar(): boolean {
  return !!titleBar.view?.custom && !titleBar.fullscreen;
}

/** Marks the page with the bar it has (app.css, Header.svelte): `data-titlebar` is macos,
 *  windows or linux while the launcher's bar is on. */
function mark() {
  const root = document.documentElement;

  if (customBar() && titleBar.view) root.dataset.titlebar = titleBar.view.platform;
  else delete root.dataset.titlebar;
  root.toggleAttribute("data-window-inactive", !titleBar.focused);
}

/** Reads the bar and follows the window. Called once at start. */
export async function startTitleBar(): Promise<void> {
  if (onAndroid) return;
  titleBar.view = await api.titleBarView();
  mark();

  if (!inTauri) {
    const asked = (name: string) => new RegExp(`[?&]${name}(=|&|$)`).test(location.search);

    titleBar.focused = !asked("inactive");
    titleBar.maximized = asked("maximized");
    titleBar.fullscreen = asked("fullscreen");
    mark();

    return;
  }

  const { getCurrentWindow } = await import("@tauri-apps/api/window");
  const window = getCurrentWindow();
  const look = async () => {
    const [maximized, fullscreen] = await Promise.all([
      window.isMaximized(),
      window.isFullscreen(),
    ]);

    titleBar.maximized = maximized;
    if (!moving) titleBar.fullscreen = fullscreen;
    mark();
  };

  titleBar.focused = await window.isFocused();
  await look();
  await window.onFocusChanged(({ payload }) => {
    titleBar.focused = payload;
    mark();
  });
  await window.onResized(() => void look());
  // macOS says when the move starts (title_bar.rs), long before the first resize after it.
  await window.listen<{ fullscreen: boolean; done: boolean }>("full-screen", ({ payload }) => {
    moving = !payload.done;
    titleBar.fullscreen = payload.fullscreen;
    mark();
  });
}

/** Puts the saved setting's bar on the window. True when only a restart changes it (macOS). */
export async function applyTitleBar(): Promise<boolean> {
  if (onAndroid) return false;
  titleBar.view = await api.titleBarApply();
  mark();

  return titleBar.view.restart;
}

/** Whether a press landed on the bar itself, not on something in it to press or type in. */
function onBar(e: MouseEvent): boolean {
  return (
    customBar() &&
    e.target instanceof Element &&
    !e.target.closest("button, a, input, select, textarea, [role='button'], [data-no-drag]")
  );
}

/** How far (CSS pixels) a press must move before it drags the window, where a press alone does
 *  something else (a Christmas light rings, a tab opens). */
const PRESS_DRAG = 4;

/** Whether a press on the bar's own buttons (the tabs, the logo and its version) may drag the
 *  window: those marked `data-drag` in Header.svelte. */
function onDragButton(e: MouseEvent): boolean {
  return customBar() && e.target instanceof Element && !!e.target.closest("[data-drag]");
}

/** A click that ended a drag is not a press of the button it started on. */
function swallowClick(): void {
  const swallow = (e: MouseEvent) => {
    e.preventDefault();
    e.stopPropagation();
    stop();
  };
  const stop = () => {
    window.removeEventListener("click", swallow, true);
    window.removeEventListener("pointerdown", stop, true);
  };

  window.addEventListener("click", swallow, true);
  window.addEventListener("pointerdown", stop, true);
}

/** A press that only drags the window once it moves: a click keeps its own job (a light rings,
 *  a tab opens) and a double click does not maximize. */
function dragOnMove(down: PointerEvent): void {
  const move = (e: PointerEvent) => {
    if (!(e.buttons & 1)) {
      stop();

      return;
    }

    if (Math.hypot(e.clientX - down.clientX, e.clientY - down.clientY) < PRESS_DRAG) return;
    stop();
    swallowClick();
    void api.windowControl("drag");
  };
  const stop = () => {
    window.removeEventListener("pointermove", move);
    window.removeEventListener("pointerup", stop);
  };

  window.addEventListener("pointermove", move);
  window.addEventListener("pointerup", stop);
}

/** A press on the bar: drags the window, or a double click does what the system does (maximize,
 *  or on macOS what Desktop & Dock says). A press on a tab or the logo drags once it moves. */
export function barPointerDown(e: PointerEvent): void {
  if (e.button !== 0) return;

  if (onDragButton(e)) {
    dragOnMove(e);

    return;
  }

  if (!onBar(e)) return;
  e.preventDefault();

  if (onLight(e)) {
    if (e.detail === 1) dragOnMove(e);

    return;
  }

  void api.windowControl(e.detail === 2 ? "doubleClick" : "drag");
}

/** A right click on the bar opens the window menu, as on Windows and GNOME (macOS has none). */
export function barContextMenu(e: MouseEvent): void {
  if (!onBar(e) || titleBar.view?.platform === "macos") return;
  e.preventDefault();
  void api.windowControl("menu", { x: e.clientX, y: e.clientY });
}

/** Windows: Alt+Space opens the window menu under the bar's left end, as with a system frame. */
export function barKeyDown(e: KeyboardEvent): void {
  if (!customBar() || titleBar.view?.platform !== "windows") return;
  if (!e.altKey || e.ctrlKey || e.metaKey || e.code !== "Space") return;
  e.preventDefault();
  const bar = parseFloat(getComputedStyle(document.documentElement).getPropertyValue("--nav-top"));

  void api.windowControl("menu", { x: 0, y: bar || 56 });
}
