import { describe, expect, it } from "vitest";

import { garland, onScreen, settled, swing, WIRE_HEIGHT, wireV } from "./discGarland";

describe("disc garland", () => {
  it("hangs the lights evenly across the disc, inside its rim", () => {
    const row = garland(7, 16);

    expect(row).toHaveLength(7);
    for (const h of row) expect(Math.hypot(h.u, h.v)).toBeLessThan(1);
    expect(wireV(0)).toBeGreaterThan(WIRE_HEIGHT);
    expect((row[0]?.u ?? 0) + (row[6]?.u ?? 0)).toBeCloseTo(0);
  });

  it("fades the lights in as the wheel brings the disc to the middle", () => {
    expect(settled(0)).toBe(1);
    expect(settled(-1)).toBe(0);
    expect(settled(0.1)).toBeGreaterThan(settled(0.2));
    expect(settled(0.2)).toBeGreaterThan(0);
    expect(settled(-0.1)).toBe(settled(0.1));
  });

  it("turns the wire with the disc", () => {
    const [x, y] = onScreen(1, 0, 100, 100, 50, Math.PI / 2);

    expect(x).toBeCloseTo(100);
    expect(y).toBeCloseTo(150);
  });

  it("swings with a turning disc, knocks softly, and settles", () => {
    const row = garland(10, 22);
    const knocks: number[] = [];
    const r = 140;
    const at = (turn: number) => row.map((h) => onScreen(h.u, h.v, 200, 200, r, turn));
    const dt = 1 / 30;
    let turn = 0;
    let speed = 0;
    let p1 = at(0);
    let p2 = p1;

    // A finger spins the disc up to a turn a second, then lets go.
    for (let t = 0; t < 4; t += dt) {
      speed = t < 1 ? Math.min(2 * Math.PI, speed + 12 * dt) : speed * 0.8;
      turn += speed * dt;
      const tops = at(turn);
      const pull = tops.map(([x, y], i): [number, number] => {
        const [x1, y1] = p1[i] ?? [x, y];
        const [x2, y2] = p2[i] ?? [x1, y1];

        return [(x - 2 * x1 + x2) / dt ** 2, (y - 2 * y1 + y2) / dt ** 2];
      });

      swing(row, pull, tops, dt, (k) => knocks.push(k));
      p2 = p1;
      p1 = tops;
    }

    expect(knocks.length).toBeGreaterThan(0);
    for (const k of knocks) expect(k).toBeLessThanOrEqual(1);
    for (const h of row) expect(Number.isFinite(h.angle)).toBe(true);

    const still = at(turn);

    for (let t = 0; t < 15; t += dt) swing(row, [], still, dt);
    for (const h of row) expect(Math.abs(h.angle)).toBeLessThan(0.02);
  });

  it("does nothing for no time (no NaN)", () => {
    const row = garland(3, 10);

    swing(row, [[1, 1]], [], 0);
    for (const h of row) expect(h.angle).toBe(0);
  });
});
