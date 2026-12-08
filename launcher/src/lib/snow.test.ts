import { describe, expect, it } from "vitest";

import { fall, type Flake, flakeCount, LAYERS, makeFlakes, swayed } from "./snow";

/** One flake, made as makeFlakes makes them. */
function one(random?: () => number): Flake {
  const [f] = makeFlakes(1, 100, 100, random);

  if (!f) throw new Error("no flake");

  return f;
}

describe("snow", () => {
  it("has more flakes on a bigger window, up to a cap", () => {
    expect(flakeCount(800, 600)).toBeLessThan(flakeCount(1920, 1080));
    expect(flakeCount(7680, 4320)).toBe(400);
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
});
