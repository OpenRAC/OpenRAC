// The Mods switch rendered (svelte/server, no window): one button that is the switch, lit while
// Play brings the mods, with no number until one is read.
import { render } from "svelte/server";
import { afterEach, describe, expect, it } from "vitest";

import ModsSwitch from "../components/ModsSwitch.svelte";
import type { Config, VersionView } from "./api";
import { app } from "./app.svelte";

const version = { key: "rac1/pal", game: "rac1", name: "pal" } as unknown as VersionView;
const draw = () => render(ModsSwitch, { props: { version, setUp: false } }).body;

afterEach(() => {
  app.config = null;
  app.info = null;
});

describe("ModsSwitch", () => {
  it("is one switch button, off by default", () => {
    const html = draw();

    expect(html).toContain('role="switch"');
    expect(html).toContain('aria-checked="false"');
    expect(html).not.toContain("<input");
  });

  it("is lit while Play brings the mods", () => {
    app.config = { playWithMods: true } as Config;
    const html = draw();

    expect(html).toContain('aria-checked="true"');
    expect(html).toMatch(/class="with-mods[^"]*\bon\b/);
  });

  it("shows no number before one is read, and hides its room", () => {
    app.config = { playWithMods: true } as Config;
    const html = draw();

    expect(html).not.toMatch(/class="room[^"]*shown/);
    expect(html).toContain('aria-hidden="true"');
  });

  it("is disabled where mods cannot run", () => {
    app.info = { capabilities: { mods: false } } as unknown as typeof app.info;

    expect(draw()).toContain("disabled");
  });
});
