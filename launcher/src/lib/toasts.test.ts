import { afterEach, describe, expect, it } from "vitest";

import { app, failedKey, toast } from "./app.svelte";

afterEach(() => {
  app.toasts = [];
});

describe("toasts", () => {
  it("shows the same message once", () => {
    toast("Saved.");
    toast("Saved.");
    expect(app.toasts.map((t) => t.text)).toEqual(["Saved."]);
  });

  it("lets a message with the same key take the place of an earlier one", () => {
    const key = failedKey("port-levels-check", "rac1/ntsc");

    toast("Check the levels failed", "error", undefined, "That step did not finish.", { key });
    toast("The levels still cannot be drawn.", "error", undefined, undefined, { key });
    expect(app.toasts.map((t) => t.text)).toEqual(["The levels still cannot be drawn."]);
  });

  it("keeps different messages apart, and gives an error more time than a note", () => {
    toast("One.");
    toast("Two.", "error");
    expect(app.toasts).toHaveLength(2);
    const [note, error] = app.toasts.map((t) => t.ms);

    expect(error).toBeGreaterThan(note ?? Infinity);
  });
});
