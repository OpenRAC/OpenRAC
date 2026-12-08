import { describe, expect, it } from "vitest";

import {
  BULB_COLORS,
  bulbs,
  drift,
  easePace,
  fall,
  type Flake,
  flakeCount,
  freeSpans,
  glow,
  LAYERS,
  makeFlakes,
  swing,
  swayed,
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
  it("has more flakes on a bigger window, up to a cap", () => {
    expect(flakeCount(800, 600)).toBeLessThan(flakeCount(1920, 1080));
    expect(flakeCount(7680, 4320)).toBe(700);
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

  it("keeps the lights off the header's controls", () => {
    const spans = freeSpans(1000, [
      [0, 300],
      [700, 760],
      [790, 1000],
    ]);

    expect(spans).toEqual([[300, 700]]);
    const row = bulbs(spans);
    const first = row[0]?.x ?? 0;
    const last = row.at(-1)?.x ?? 0;

    expect(first - 300).toBeCloseTo(700 - last);
    for (const b of bulbs(spans)) expect(b.x > 300 && b.x < 700).toBe(true);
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

  it("swings hanging lights that knock softly, and settles them", () => {
    const row = bulbs([[0, 200]], 16, 220, 18, 16);
    const knocks: number[] = [];

    // Still air, no knocks.
    swing(row, 0, 1, (k) => knocks.push(k));
    expect(knocks).toEqual([]);

    // A push one way, then the other: they swing out of step and knock.
    for (let t = 0; t < 3; t += 1 / 30)
      swing(row, t < 0.4 ? 600 : -600, 1 / 30, (k) => knocks.push(k));
    expect(knocks.length).toBeGreaterThan(0);
    for (const k of knocks) expect(k).toBeLessThanOrEqual(1);

    // Left alone, they come to rest.
    for (let t = 0; t < 12; t += 1 / 30) swing(row, 0, 1 / 30);
    for (const b of row) expect(Math.abs(b.angle)).toBeLessThan(0.02);
  });

  it("twinkles the lights gently, never off", () => {
    const [b] = bulbs([[0, 100]]);

    if (!b) throw new Error("no light");

    for (let t = 0; t < 20; t += 0.25) {
      expect(glow(b, t)).toBeGreaterThanOrEqual(0.55);
      expect(glow(b, t)).toBeLessThanOrEqual(1);
    }
  });

  it("gives the snow's colour an alpha for the bank", () => {
    expect(withAlpha("rgb(230, 230, 235)", 0.1)).toBe("rgba(230, 230, 235, 0.1)");
    expect(withAlpha("#fff", 0.1)).toBe("#fff");
  });
});
