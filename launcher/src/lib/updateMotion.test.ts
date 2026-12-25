import { describe, expect, it } from "vitest";

import { follow } from "./updateMotion";

describe("the update screen's motion", () => {
  it("follows the same way at any frame rate", () => {
    let slow = 0;
    let fast = 0;

    for (let i = 0; i < 30; i++) slow = follow(slow, 100, 1 / 30, 8);
    for (let i = 0; i < 120; i++) fast = follow(fast, 100, 1 / 120, 8);
    expect(slow).toBeCloseTo(fast, 6);
    expect(slow).toBeGreaterThan(99);
  });
});
