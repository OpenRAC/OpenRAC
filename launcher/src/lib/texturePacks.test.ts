import { describe, expect, it } from "vitest";

import type { TexturePackView } from "./api";
import {
  packsOn,
  packSummary,
  pcsx2Summary,
  refusesPack,
  replaceSummary,
  textureCount,
} from "./texturePacks";

const view = (over: Partial<TexturePackView>): TexturePackView => ({
  id: "rac2-ntsc",
  enabled: true,
  ownEnabled: true,
  pcsx2: null,
  pcsx2Check: null,
  dumping: false,
  packCount: 0,
  packAnimated: 0,
  pack: [],
  dumpCount: 0,
  dump: [],
  ...over,
});

describe("textureCount", () => {
  it("counts in words", () => {
    expect(textureCount(1)).toBe("1 texture");
    expect(textureCount(1342)).toBe("1\u202f342 textures");
  });
});

describe("packSummary", () => {
  it("says what the pack holds and whether it is on", () => {
    expect(packSummary(view({}))).toMatch(/^Empty for now/);
    expect(packSummary(view({ packCount: 38, packAnimated: 2 }))).toBe(
      "38 textures, 2 of them animated.",
    );
    expect(packSummary(view({ packCount: 1, ownEnabled: false }))).toBe(
      "1 texture. Off: the game shows its own pictures.",
    );
    expect(packSummary(view({ packCount: 1, enabled: false }))).toBe(
      "1 texture. Textures are off.",
    );
  });
});

const pcsx2 = {
  name: "HD Ratchet",
  path: "/p/SCUS-97199/replacements",
  enabled: true,
  textures: 1840,
  warning: null,
  broken: false,
};

describe("pcsx2Summary and packsOn", () => {
  it("counts the packs the game would use", () => {
    expect(packsOn(view({}))).toBe(0);
    expect(packsOn(view({ packCount: 3 }))).toBe(1);
    expect(packsOn(view({ packCount: 3, pcsx2 }))).toBe(2);
    expect(packsOn(view({ packCount: 3, ownEnabled: false, pcsx2 }))).toBe(1);
    expect(packsOn(view({ pcsx2: { ...pcsx2, broken: true } }))).toBe(0);
    expect(packsOn(view({ pcsx2: { ...pcsx2, enabled: false } }))).toBe(0);
  });
  it("says how many textures, or why the pack is left out", () => {
    expect(pcsx2Summary(view({}))).toBe("");
    expect(pcsx2Summary(view({ pcsx2 }))).toBe("1\u202f840 textures.");
    expect(pcsx2Summary(view({ pcsx2: { ...pcsx2, enabled: false } }))).toBe(
      "1\u202f840 textures. Off.",
    );
    expect(pcsx2Summary(view({ pcsx2, enabled: false }))).toBe(
      "1\u202f840 textures. Textures are off.",
    );
    const gone = { ...pcsx2, broken: true, warning: "Pack folder not found. Add the pack again." };

    expect(pcsx2Summary(view({ pcsx2: gone }))).toBe(gone.warning);
  });
});

describe("replaceSummary", () => {
  const preview = {
    textures: 120,
    animated: 1,
    folders: [{ path: "Interface", label: "Interface", count: 120 }],
    name: "Crisp HUD",
    current: 0,
    replacing: 0,
    skipped: 0,
  };

  it("names the pack and says the old one is kept", () => {
    expect(replaceSummary(preview)).toBe(
      "“Crisp HUD” has 120 textures (1 animated). It becomes your texture pack.",
    );
    expect(replaceSummary({ ...preview, name: null, animated: 0, current: 38 })).toBe(
      "This pack has 120 textures. It becomes your texture pack. Your pack (38 textures) is kept beside it.",
    );
  });
});

describe("refusesPack", () => {
  it("tells a texture pack that cannot be added from another kind of file", () => {
    expect(
      refusesPack("This pack is for Ratchet & Clank (PAL), not Going Commando (NTSC-U). Add it…"),
    ).toBe(true);
    expect(refusesPack("The pack has two pictures for the same texture (a.png and b.png).")).toBe(
      true,
    );
    expect(refusesPack("The animation folder Shared/5d0c has no frames.")).toBe(true);
    expect(refusesPack("The pack's manifest cannot be read.")).toBe(true);
    expect(refusesPack("This .zip holds no texture pictures.")).toBe(false);
    expect(
      refusesPack(
        "3 picture(s) in the pack are not named after a texture (for example tie_0004.png).",
      ),
    ).toBe(false);
  });
});
