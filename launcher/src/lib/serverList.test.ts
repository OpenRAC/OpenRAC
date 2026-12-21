import { render } from "svelte/server";
import { describe, expect, it } from "vitest";

import ServerList from "../components/ServerList.svelte";
import { canAccept, mockDiscovery } from "./serverList";

describe("Up Your Arsenal discovery", () => {
  it("leaves discovery closed until the player chooses to browse", () => {
    const { body } = render(ServerList);

    expect(body).toContain("Browse servers");
    expect(body).toContain('aria-expanded="false"');
    expect(body).not.toContain("Add address");
  });

  it("requires a status, rejects conflicts and reviews locked servers", () => {
    const [server, locked] = mockDiscovery({ action: "open" }).rows;

    if (!server || !locked) throw new Error("Missing server fixtures");

    expect(canAccept(server)).toBe(true);
    expect(canAccept(locked)).toBe(true);
    expect(canAccept({ ...server, live: null })).toBe(false);
    expect(canAccept({ ...server, error: "Key changed" })).toBe(false);
  });

  it("returning to the hub keeps approved cities", () => {
    const server = mockDiscovery({ action: "open" }).rows[0];

    if (!server?.live) throw new Error("Missing status");

    expect(
      mockDiscovery({
        action: "accept",
        address: server.address,
        key: server.live.key,
        policy: server.live.policy,
      }).selected,
    ).toBe(0);
    const hub = mockDiscovery({ action: "hub" });

    expect(hub.selected).toBeNull();
    expect(hub.rows[0]?.accepted).toBe(true);
    expect(mockDiscovery({ action: "forget", slot: 0 }).cities).toEqual([]);
  });
});
