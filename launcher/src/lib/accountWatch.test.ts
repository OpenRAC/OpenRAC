import { afterEach, expect, it, vi } from "vitest";

import { accountWatch, recoveryNotice } from "./accountWatch";
import type { PlayerView } from "./api";

afterEach(() => {
  vi.useRealTimers();
});

it("backs off after an outage without overlapping requests and reports a completed claim", async () => {
  vi.useFakeTimers();
  const read = vi.fn<() => Promise<PlayerView>>().mockRejectedValue(new Error("offline"));
  const update = vi.fn();
  const stop = accountWatch(true, read, update);

  for (const [i, seconds] of [5, 10, 20, 40, 60, 60].entries()) {
    await vi.advanceTimersByTimeAsync(seconds * 1000 - 1);
    expect(read).toHaveBeenCalledTimes(i);
    await vi.advanceTimersByTimeAsync(1);
    expect(read).toHaveBeenCalledTimes(i + 1);
  }

  let finish: (view: PlayerView) => void = () => undefined;

  read.mockReturnValueOnce(new Promise((resolve) => (finish = resolve)));
  await vi.advanceTimersByTimeAsync(180000);
  expect(read).toHaveBeenCalledTimes(7);
  finish({ name: "Nick", claimResult: "Your name is now Nick." } as PlayerView);
  await vi.advanceTimersByTimeAsync(0);
  expect(update).toHaveBeenCalledWith(expect.objectContaining({ name: "Nick" }));
  stop();
  await vi.advanceTimersByTimeAsync(180000);
  expect(read).toHaveBeenCalledTimes(7);
});

it("explains a pending request, paper use and each sign-out reason without opening Profile", () => {
  const pending = { state: "locked", ready: 259300 } as PlayerView;

  expect(recoveryNotice(pending)).toContain("cancel");
  const recovered = { state: "active", reason: "words", recovered: 500 } as PlayerView;

  expect(recoveryNotice(recovered)).toContain("words");

  for (const reason of ["removed", "deleted", "words", "delayed", "recovery"] as const) {
    const message = recoveryNotice({ ...recovered, state: "revoked", reason });

    expect(message).toContain("signed out");
    expect(message.includes("words")).toBe(reason === "words");
  }
});
