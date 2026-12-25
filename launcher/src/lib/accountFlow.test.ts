import { beforeEach, describe, expect, it, vi } from "vitest";

import { AccountFlow } from "./accountFlow.svelte";
import { api } from "./api";
import { mockPlayerAccount } from "./mockPlayer";

const asked = vi.spyOn(api, "playerAccount");

async function setup() {
  const flow = new AccountFlow({ kind: "profile" });

  await flow.open();
  await flow.run("create", "words");

  return flow;
}

describe("AccountFlow", () => {
  beforeEach(() => {
    mockPlayerAccount({ action: "delete" });
    asked.mockImplementation((request) => Promise.resolve().then(() => mockPlayerAccount(request)));
  });

  it("walks through making a player, and drops the words after the check", async () => {
    const flow = await setup();

    expect(flow.words).toHaveLength(24);
    flow.show("check");
    flow.form.answers = ["umbrella", "laundry", "cupboard"];
    await flow.run("answers", "passphrase");
    expect(flow.screen).toBe("passphrase");
    flow.form.passphrase = "three long words";
    await flow.confirm();
    expect(flow.screen).toBe("name");
    expect(flow.words).toEqual([]);
    expect(flow.form.passphrase).toBe("");
  });

  it("stays on the screen with what was typed when the core says no", async () => {
    const flow = await setup();

    flow.show("check");
    flow.form.answers = ["wrong", "laundry", "cupboard"];
    await flow.run("answers", "passphrase");
    expect(flow.screen).toBe("check");
    expect(flow.error).not.toBe("");
    expect(flow.form.answers[1]).toBe("laundry");
  });

  it("goes back one step at a time, and forgets the unfinished key at the first", async () => {
    const flow = await setup();

    flow.show("check");
    flow.back();
    expect(flow.screen).toBe("words");
    flow.back();
    await vi.waitFor(() => {
      expect(flow.screen).toBe("welcome");
    });
    expect(asked.mock.lastCall?.[0].action).toBe("lock");
    expect(flow.words).toEqual([]);
  });
});
