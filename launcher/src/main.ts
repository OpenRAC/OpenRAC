import "@fontsource-variable/inter";
import "./app.css";
import "./layouts/compact.css";

import { mount } from "svelte";

import App from "./App.svelte";
import { onAndroid } from "./lib/api";
import { app } from "./lib/app.svelte";
import { onIOS } from "./lib/ios";
import { startPad } from "./lib/pad";
import { applyPalette, storedPalette } from "./lib/palettes";
import { padRipple, startRipples } from "./lib/ripple";
import { applyAccent, storedAccent, storedGameColors } from "./lib/themes";
import { startTitleBar } from "./lib/titleBar.svelte";

const target = document.getElementById("app");

if (!target) throw new Error("index.html has no #app element");

// Android: its own layout and margins (app.css, Header.svelte), its panels without a blurred
// backdrop (the WebView redraws one over moving content with a visible flicker), and a ripple
// under the finger on each control.
if (onIOS) document.documentElement.dataset.platform = "ios";

if (onAndroid) {
  document.documentElement.dataset.platform = "android";
  startRipples();
}

// The theme of the last start, so the first paint has it (App.svelte follows the settings).
applyPalette(storedPalette());
// And the accent of the game it showed, put on at once (app.css) until the settings name the game
// (App.svelte), so it does not ease in from Ratchet & Clank's.
document.documentElement.dataset.starting = "";
applyAccent(storedAccent(), storedGameColors());

// A controller drives the whole launcher; B and Back return to the games from any other page. On
// Android its A sends the same ripple as a finger.
startPad(
  () => {
    if (app.page === "library") return false;
    app.page = "library";

    return true;
  },
  {
    readGamepads: !onAndroid && !onIOS,
    nativePicker: onAndroid,
    arrowKeys: onAndroid,
    shouldersOnly: onAndroid,
    press: onAndroid ? padRipple : undefined,
  },
);

// The window's title bar: the launcher's draws its buttons in the header (titleBar.svelte.ts).
void startTitleBar().catch(() => undefined);

export default mount(App, { target });
