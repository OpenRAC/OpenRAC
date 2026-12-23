import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const { check, releases } = vi.hoisted(() => ({ check: vi.fn(), releases: vi.fn() }));

// A desktop launcher whose releases are on Forgejo.
vi.mock("./api", async (actual) => ({
  ...(await actual<typeof import("./api")>()),
  inTauri: true,
  onAndroid: false,
  api: { launcherUpdateCheck: check, forgeReleases: releases },
}));

const { checkForUpdate, devBranches } = await import("./updates");

describe("an update check on Forgejo", () => {
  const source = {
    repository: "OpenRAC/OpenRAC",
    fork: false,
    channel: "launcher-dev-develop",
    manifest:
      "https://git.openrac.dev/OpenRAC/OpenRAC/releases/download/launcher-dev-develop/latest.json",
    page: "https://git.openrac.dev/OpenRAC/OpenRAC/releases",
  };
  const release = { tag_name: "launcher-dev-develop", name: "v1.2.1-dev.20 (develop)" };

  beforeEach(() => {
    check.mockReset();
    releases.mockReset();
    // Forgejo sends no CORS header: the web view blocks every request to it.
    vi.stubGlobal("fetch", vi.fn().mockRejectedValue(new TypeError("Load failed")));
  });
  afterEach(() => vi.unstubAllGlobals());

  it("takes the updater's word that this launcher is the newest", async () => {
    check.mockResolvedValue(null);
    expect(await checkForUpdate("1.2.1-dev.20", source)).toBeNull();
    expect(releases).not.toHaveBeenCalled();
  });

  it("asks for the release outside the web view when the updater fails", async () => {
    check.mockRejectedValue("error sending request");
    releases.mockResolvedValue(release);
    expect((await checkForUpdate("1.2.1-dev.10", source))?.version).toBe("1.2.1-dev.20");
    expect(releases).toHaveBeenCalledWith("OpenRAC/OpenRAC", "launcher-dev-develop");
  });

  it("announces a release without a build for this system", async () => {
    check.mockRejectedValue("no build for this platform");
    releases.mockResolvedValue(release);
    expect((await checkForUpdate("1.2.1-dev.10", source))?.missingBuild).toBe(true);
  });

  it("says why the release could not be read", async () => {
    check.mockRejectedValue("error sending request");
    releases.mockRejectedValueOnce("the release could not be fetched (HTTP 502)");
    await expect(checkForUpdate("1.2.1-dev.10", source)).rejects.toThrow(/HTTP 502/);
    releases.mockResolvedValueOnce(null);
    await expect(checkForUpdate("1.2.1-dev.10", source)).rejects.toThrow(/no release/);
  });

  it("lists a fork's development branches", async () => {
    releases.mockResolvedValue([release, { tag_name: "launcher-dev-1.2.1-dev.20" }]);
    expect(await devBranches(source)).toEqual(["develop"]);
    expect(releases).toHaveBeenCalledWith("OpenRAC/OpenRAC", null);
  });
});
