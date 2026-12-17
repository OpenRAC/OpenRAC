import { describe, expect, it } from "vitest";

import {
  BULB_COLORS,
  bulbAt,
  bulbs,
  canvasScale,
  drift,
  easePace,
  fall,
  type Flake,
  flakeCount,
  glow,
  LAYERS,
  makeFlakes,
  onLight,
  push,
  refit,
  swayed,
  swingBulbs,
  tapped,
  wireY,
  withAlpha,
} from "./snow";

/** One flake, made as makeFlakes makes them. */
function one(random?: () => number): Flake {
  const [f] = makeFlakes(1, 100, 100, random);

  if (!f) throw new Error("no flake");

  return f;
}

describe("snow", () => {
  it("has no light under a press while no lights hang", () => {
    expect(onLight({ button: 0, clientX: 0, clientY: 0 } as MouseEvent)).toBe(false);
  });

  it("has more flakes on a bigger window, up to a cap", () => {
    expect(flakeCount(800, 600)).toBeLessThan(flakeCount(1920, 1080));
    expect(flakeCount(7680, 4320)).toBe(160);
    expect(flakeCount(0, 0)).toBe(0);
  });

  it("spreads flakes over the window with sizes from their layer", () => {
    const flakes = makeFlakes(200, 1000, 500);

    expect(flakes).toHaveLength(200);

    for (const f of flakes) {
      const [small, big] = LAYERS[f.layer].size;

      expect(f.x).toBeGreaterThanOrEqual(0);
      expect(f.x).toBeLessThan(1000);
      expect(f.y).toBeLessThan(500);
      expect(f.r).toBeGreaterThanOrEqual(small);
      expect(f.r).toBeLessThanOrEqual(big);
    }
  });

  it("falls slowly and comes back in at the top", () => {
    const f = one(() => 0);

    f.y = 50;
    fall([f], 1, 100, 100);
    expect(f.y).toBe(50 + LAYERS[f.layer].fall);
    fall([f], 10, 100, 100);
    expect(f.y).toBe(-f.r);
  });

  it("sways no further than its layer allows", () => {
    const f = one();

    for (let t = 0; t < 30; t += 0.5) {
      expect(Math.abs(swayed(f, t) - f.x)).toBeLessThanOrEqual(LAYERS[f.layer].sway);
    }
  });

  it("hangs the lights along the top, the colours in turn", () => {
    const row = bulbs([[0, 1000]]);

    expect(row.length).toBeGreaterThan(20);
    expect(row.map((b) => b.color).slice(0, BULB_COLORS.length)).toEqual([...BULB_COLORS]);

    for (const b of row) {
      expect(b.x).toBeLessThan(1000);
      expect(b.y).toBeGreaterThan(wireY(b.x));
      expect(b.y).toBeLessThan(30);
    }
  });

  it("hangs the lights in even loops, none behind a button", () => {
    const row = bulbs([[0, 400]], 16, 400);
    const first = row[0];
    const last = row.at(-1);

    expect(first?.x).toBeCloseTo(400 - (last?.x ?? 0));
    expect(first?.y).toBeCloseTo(last?.y ?? 0);
    expect(Math.max(...row.map((b) => b.y))).toBeGreaterThan(first?.y ?? 0);

    const shown = bulbs([[0, 400]], 16, 400, 36, [[250, 330]]);

    expect(shown.length).toBeLessThan(row.length);
    for (const b of shown) expect(b.x < 250 || b.x > 330).toBe(true);
  });

  it("slows to a stop and back smoothly", () => {
    let pace = 1;
    const seen: number[] = [];

    for (let t = 0; t < 3; t += 1 / 30) seen.push((pace = easePace(pace, 0, 1 / 30)));
    expect(pace).toBe(0);
    for (let i = 1; i < seen.length; i++) expect(seen[i]).toBeLessThanOrEqual(seen[i - 1] ?? 1);
    expect(seen[5]).toBeGreaterThan(0.3);
  });

  it("drifts the snow with the wheel, wrapping round", () => {
    const flakes = makeFlakes(50, 400, 300);
    const before = flakes.map((f) => f.x);

    drift(flakes, 30, 400);
    flakes.forEach((f, i) => {
      expect(f.x).toBeGreaterThanOrEqual(0);
      expect(f.x).toBeLessThan(400);
      expect(f.x).not.toBe(before[i]);
    });
  });

  it("twinkles the lights gently, never off", () => {
    const [b] = bulbs([[0, 100]]);

    if (!b) throw new Error("no light");

    for (let t = 0; t < 20; t += 0.25) {
      expect(glow(b, t)).toBeGreaterThanOrEqual(0.55);
      expect(glow(b, t)).toBeLessThanOrEqual(1);
    }
  });

  it("swings a clicked light, which comes to rest", () => {
    const lights = bulbs([[0, 200]]);
    const [first] = lights;

    if (!first) throw new Error("no light");
    const [x, y] = bulbAt(first);

    expect(tapped(lights, x + 3, y + 2)).toBe(first);
    expect(tapped(lights, x + 18, y + 30)).toBeUndefined();
    push(first, x - 4);
    expect(swingBulbs(lights, 0.1)).toBe(true);
    // Pushed from the left, it swings right; many clicks never fling it round.
    expect(first.angle).toBeGreaterThan(0);
    for (let i = 0; i < 50; i++) push(first, x - 4);
    for (let t = 0; t < 2; t += 0.03) swingBulbs(lights, 0.03);
    expect(Math.abs(first.angle)).toBeLessThanOrEqual(1.2);
    let moving = true;

    for (let t = 0; t < 30 && moving; t += 0.03) moving = swingBulbs(lights, 0.03);
    expect(moving).toBe(false);
    expect(first.angle).toBe(0);
  });

  it("keeps a huge window's canvas small", () => {
    expect(canvasScale(1280, 800, 2)).toBe(Math.sqrt(3_000_000 / (1280 * 800)));
    expect(canvasScale(800, 600, 2)).toBe(2);
    expect(canvasScale(800, 600, 1)).toBe(1);
    expect(canvasScale(3840, 2160, 2)).toBeLessThan(1);
    expect(canvasScale(0, 0, 0)).toBe(1);
  });

  it("keeps each flake's place as the window is resized", () => {
    const flakes = makeFlakes(10, 100, 100);
    const [x, y] = [flakes[0]?.x ?? 0, flakes[0]?.y ?? 0];
    const fitted = refit(flakes, [100, 100], [200, 50], 10);

    expect(fitted).toHaveLength(10);
    expect(fitted.some((f) => f.x === x * 2 && f.y === y / 2)).toBe(true);
    expect(refit(fitted, [200, 50], [200, 50], 4)).toHaveLength(4);
    expect(refit([], [0, 0], [200, 50], 6)).toHaveLength(6);
    // Far to near, for one run a layer.
    const more = refit(fitted, [200, 50], [200, 50], 40);

    expect(more.every((f, i) => i === 0 || (more[i - 1]?.layer ?? 0) <= f.layer)).toBe(true);
  });

  it("gives the snow's colour an alpha for the bank", () => {
    expect(withAlpha("rgb(230, 230, 235)", 0.1)).toBe("rgba(230, 230, 235, 0.1)");
    expect(withAlpha("#fff", 0.1)).toBe("#fff");
  });
});
