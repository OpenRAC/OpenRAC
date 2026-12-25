import { afterEach, describe, expect, it, vi } from "vitest";

import { type AppInfo, type Config, devTag, updateSourceOf } from "./api";
import {
  buildTime,
  checkRelease,
  gitHubRefusal,
  isNewerVersion,
  offeredVersion,
  offerUpdate,
  PUT_OFF_MS,
  releaseNumber,
  switchingChannel,
  type UpdateInfo,
  updateLabel,
  versionLabel,
} from "./updates";

describe("a development build", () => {
  it("is as old as its commit", () => {
    expect(new Date(buildTime("1.2.1-dev.1040688") ?? 0).toISOString()).toBe(
      "2026-12-24T16:48:00.000Z",
    );
    // A release, and a build from when the number was only a count.
    expect(buildTime("1.2.1")).toBeNull();
    expect(buildTime("0.8.0-dev.1341")).toBeNull();
  });

  it("belongs to a release", () => {
    expect(releaseNumber("1.2.1-dev.1040688")).toBe("1.2.1");
    expect(releaseNumber("1.2.1")).toBe("1.2.1");
  });
});

describe("isNewerVersion", () => {
  it("detects major updates", () => {
    expect(isNewerVersion("0.4.4", "1.0.0")).toBe(true);
    expect(isNewerVersion("1.0.0", "0.4.4")).toBe(false);
  });

  it("detects minor updates", () => {
    expect(isNewerVersion("0.4.4", "0.5.0")).toBe(true);
    expect(isNewerVersion("0.5.0", "0.4.4")).toBe(false);
  });

  it("detects patch updates", () => {
    expect(isNewerVersion("0.4.4", "0.4.5")).toBe(true);
    expect(isNewerVersion("0.4.4", "0.4.4")).toBe(false);
  });

  it("handles prefixes such as v or launcher-v", () => {
    expect(isNewerVersion("0.4.4", "v0.4.5")).toBe(true);
    expect(isNewerVersion("0.4.4", "launcher-v0.4.5")).toBe(true);
    expect(isNewerVersion("launcher-v0.4.4", "launcher-v0.4.4")).toBe(false);
  });

  it("orders the builds of a branch after one another and before their release", () => {
    expect(isNewerVersion("0.8.0-dev.9", "0.8.0-dev.10")).toBe(true);
    expect(isNewerVersion("0.8.0-dev.10", "0.8.0-dev.10")).toBe(false);
    expect(isNewerVersion("0.8.0-dev.10", "0.8.0-dev.9")).toBe(false);
    expect(isNewerVersion("0.8.0-dev.10", "0.8.0")).toBe(true);
    expect(isNewerVersion("0.8.0", "0.8.0-dev.10")).toBe(false);
  });
});

describe("switching channel", () => {
  const stable = {
    repository: "OpenRAC/OpenRAC",
    fork: false,
    channel: null,
    manifest: "https://github.com/OpenRAC/OpenRAC/releases/latest/download/latest.json",
    page: "https://github.com/OpenRAC/OpenRAC/releases",
  };
  const dev = {
    ...stable,
    channel: "launcher-dev-develop",
    manifest:
      "https://github.com/OpenRAC/OpenRAC/releases/download/launcher-dev-develop/latest.json",
  };

  it("offers the other channel's older build, and only newer ones on the launcher's own", () => {
    expect(offeredVersion("0.10.1-dev.40", "0.10.0", false)).toBe(false);
    expect(offeredVersion("0.10.1-dev.40", "0.10.0", true)).toBe(true);
    expect(offeredVersion("0.10.0", "0.10.0", true)).toBe(false);
    expect(offeredVersion("0.10.0", "0.10.1-dev.3", false)).toBe(true);
  });

  it("knows a switch by the channel, not the branch", () => {
    expect(switchingChannel(dev, stable)).toBe(true);
    expect(switchingChannel(stable, dev)).toBe(true);
    expect(switchingChannel(dev, { ...dev, channel: "launcher-dev-feature-x" })).toBe(false);
    expect(switchingChannel(stable, stable)).toBe(false);
  });

  it("names the switch on the button", () => {
    const update = { version: "0.10.0", switchTo: "stable" } as UpdateInfo;

    expect(updateLabel(update)).toBe("Switch to Stable 0.10.0");
    expect(updateLabel({ ...update, switchTo: null })).toBe("Update 0.10.0");
  });

  it("shows a branch build's commit, not its number", () => {
    expect(versionLabel("0.10.1-dev.1034567", "ab12cd3")).toBe("0.10.1-dev · ab12cd3");
    expect(versionLabel("0.10.1-dev.1034567", "")).toBe("0.10.1-dev");
    expect(versionLabel("0.10.1-dev.1034567", null)).toBe("0.10.1-dev");
    expect(versionLabel("0.10.0", "ab12cd3")).toBe("0.10.0");
    expect(
      updateLabel({ version: "0.10.1-dev.9", commit: "ab12cd3", switchTo: null } as UpdateInfo),
    ).toBe("Update 0.10.1-dev · ab12cd3");
  });
});

describe("checkRelease", () => {
  const source = {
    repository: "someone/OpenRAC",
    fork: true,
    channel: "launcher-dev-main",
    manifest: "",
    page: "",
  };

  afterEach(() => vi.unstubAllGlobals());

  it("says so when nothing is published where the launcher looks", async () => {
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue(new Response("", { status: 404 })));
    await expect(checkRelease("0.8.0-dev.3", source)).rejects.toThrow(/no release/);
  });

  it("says when GitHub's hourly limit lets it look again", async () => {
    const headers = {
      "x-ratelimit-limit": "60",
      "x-ratelimit-remaining": "0",
      "x-ratelimit-reset": "10000",
    };
    const spent = new Response("", { status: 403, headers });

    expect(gitHubRefusal(spent, "here", (10_000 - 23 * 60 + 5) * 1000)).toBe(
      "GitHub's limit of 60 requests an hour from this network is used up; try again in 23 minutes (here)",
    );
    expect(gitHubRefusal(new Response("", { status: 403 }), "here")).toBe(
      "GitHub answered 403 (here)",
    );
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue(new Response("", { status: 403, headers })));
    await expect(checkRelease("0.8.0-dev.3", source)).rejects.toThrow(
      /limit of 60 requests an hour/,
    );
  });

  it("reads a branch's version from the release's title", async () => {
    const body = JSON.stringify({
      tag_name: "launcher-dev-main",
      name: "OpenRAC Launcher 0.8.0-dev.4 (main)",
    });

    vi.stubGlobal(
      "fetch",
      vi.fn(() => Promise.resolve(new Response(body, { status: 200 }))),
    );
    expect((await checkRelease("0.8.0-dev.3", source))?.version).toBe("0.8.0-dev.4");
    expect(await checkRelease("0.8.0-dev.4", source)).toBeNull();
  });

  it("reads Forgejo's Stable channel from its release's title", async () => {
    const stable = {
      repository: "OpenRAC/OpenRAC",
      fork: false,
      channel: null,
      manifest:
        "https://git.openrac.dev/OpenRAC/OpenRAC/releases/download/launcher-stable/latest.json",
      page: "https://git.openrac.dev/OpenRAC/OpenRAC/releases",
    };
    const body = JSON.stringify({ tag_name: "launcher-stable", name: "v0.9.0" });
    const fetched = vi.fn<(url: string) => Promise<Response>>(() =>
      Promise.resolve(new Response(body, { status: 200 })),
    );

    vi.stubGlobal("fetch", fetched);
    const update = await checkRelease("0.8.0", stable);

    expect(update?.version).toBe("0.9.0");
    expect(update?.url).toBe(stable.page);
    expect(fetched.mock.calls[0]?.[0]).toBe(
      "https://git.openrac.dev/api/v1/repos/OpenRAC/OpenRAC/releases/tags/launcher-stable",
    );
    vi.stubGlobal("fetch", vi.fn().mockResolvedValue(new Response("", { status: 502 })));
    await expect(checkRelease("0.8.0", stable)).rejects.toThrow(/git.openrac.dev answered 502/);
  });

  it("passes over a latest release that is not the launcher's", async () => {
    const stable = {
      repository: "someone/OpenRAC",
      fork: true,
      channel: null,
      manifest: "",
      page: "",
    };
    const sdk = JSON.stringify({ tag_name: "sdk-v1.0.1", name: "Mod SDK 1.0.1" });
    const list = JSON.stringify([
      { tag_name: "sdk-v1.0.1", name: "Mod SDK 1.0.1" },
      { tag_name: "launcher-v0.9.0", name: "draft", draft: true },
      { tag_name: "launcher-v0.8.4", name: "OpenRAC Launcher v0.8.4" },
    ]);

    vi.stubGlobal(
      "fetch",
      vi.fn((url: string) =>
        Promise.resolve(new Response(url.endsWith("/latest") ? sdk : list, { status: 200 })),
      ),
    );
    expect((await checkRelease("0.8.3", stable))?.version).toBe("0.8.4");
    expect(await checkRelease("0.8.4", stable)).toBeNull();
  });
});

describe("updateSourceOf", () => {
  const sources = (repository: string) => {
    const releases = `https://github.com/${repository}/releases`;
    const stable = {
      repository,
      fork: repository !== "OpenRAC/OpenRAC",
      channel: null,
      manifest: "",
      page: releases,
    };
    const dev = {
      ...stable,
      channel: "launcher-dev-develop",
      page: `${releases}/tag/launcher-dev-develop`,
    };

    return { updates: stable, updateChannels: { stable, dev } } as unknown as AppInfo;
  };
  const config = (updateChannel: "stable" | "dev", updateBranch: string | null) =>
    ({ updateChannel, updateBranch }) as Config;

  it("names a branch's tag as CI does", () => {
    expect(devTag("feature/x y")).toBe("launcher-dev-feature-x-y");
    expect(devTag("fix-1.2_a")).toBe("launcher-dev-fix-1.2_a");
  });

  it("follows the branch a fork's player named", () => {
    const fork = sources("someone/OpenRAC");
    const branch = updateSourceOf(fork, config("dev", " feature/x "));

    expect(branch.channel).toBe("launcher-dev-feature-x");
    expect(branch.manifest).toBe(
      "https://github.com/someone/OpenRAC/releases/download/launcher-dev-feature-x/latest.json",
    );
    expect(updateSourceOf(fork, config("dev", ""))).toBe(fork.updateChannels.dev);
    expect(updateSourceOf(fork, config("stable", "feature/x"))).toBe(fork.updateChannels.stable);
  });

  it("follows a branch on Forgejo", () => {
    const fork = sources("someone/OpenRAC");
    const forge = "https://git.openrac.dev/someone/OpenRAC/releases";

    fork.updateChannels.dev = { ...fork.updateChannels.dev, page: forge };
    const branch = updateSourceOf(fork, config("dev", "feature/x"));

    expect(branch.manifest).toBe(`${forge}/download/launcher-dev-feature-x/latest.json`);
    expect(branch.page).toBe(forge);
  });

  it("keeps OpenRAC's own launcher on its own branch", () => {
    const upstream = sources("OpenRAC/OpenRAC");

    expect(updateSourceOf(upstream, config("dev", "feature/x"))).toBe(upstream.updateChannels.dev);
  });
});

describe("offerUpdate", () => {
  const now = 1_800_000_000_000;

  it("opens the window for a version not put off", () => {
    expect(offerUpdate("0.9.0", null, now)).toBe(true);
    expect(offerUpdate("0.9.1", { version: "0.9.0", at: now }, now)).toBe(true);
  });

  it("waits after Later, then asks again", () => {
    expect(offerUpdate("0.9.0", { version: "0.9.0", at: now - 1000 }, now)).toBe(false);
    expect(offerUpdate("0.9.0", { version: "0.9.0", at: now - PUT_OFF_MS }, now)).toBe(true);
  });
});
