import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";

const { check, releases, commits } = vi.hoisted(() => ({
  check: vi.fn(),
  releases: vi.fn(),
  commits: vi.fn(),
}));

// A desktop launcher whose releases are on Forgejo.
vi.mock("./api", async (actual) => ({
  ...(await actual<typeof import("./api")>()),
  inTauri: true,
  onAndroid: false,
  api: { launcherUpdateCheck: check, forgeReleases: releases, forgeCommits: commits },
}));

const { checkForUpdate, devBranches, updateChanges } = await import("./updates");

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

describe("what an update changes", () => {
  const info = {
    version: "1.2.1-dev.10",
    commit: "136cfa544",
    updates: { repository: "OpenRAC/OpenRAC", page: "https://git.openrac.dev/x", manifest: "" },
  } as import("./api").AppInfo;
  const update = {
    version: "1.2.1-dev.20",
    commit: "1555c093f",
    switchTo: null,
  } as import("./updates").UpdateInfo;
  const one = { hash: "c94e60ba6", subject: "fix(rac3): the carrier no longer crashes (#1481)" };

  beforeEach(() => {
    const kept = new Map<string, string>();

    commits.mockReset();
    vi.stubGlobal("localStorage", {
      getItem: (key: string) => kept.get(key) ?? null,
      setItem: (key: string, value: string) => kept.set(key, value),
    });
  });
  afterEach(() => vi.unstubAllGlobals());

  it("is the commits between the two builds, in plain words", async () => {
    commits.mockResolvedValue([
      { hash: "1555c093f", subject: "chore(release): develop for master" },
      one,
      { hash: "1e27c1f55", subject: "feat: nicer button editing (#1440)" },
      { hash: "0f0f0f0f0", subject: "An old commit: as it is" },
    ]);
    expect(await updateChanges(update, info)).toEqual({
      all: true,
      list: [
        {
          hash: "c94e60ba6",
          about: "Fix · Up Your Arsenal",
          text: "The carrier no longer crashes",
        },
        { hash: "1e27c1f55", about: "New", text: "Nicer button editing" },
        { hash: "0f0f0f0f0", about: "", text: "An old commit: as it is" },
      ],
    });
    expect(commits).toHaveBeenCalledWith("OpenRAC/OpenRAC", "136cfa544", "1555c093f");
  });

  it("asks the server once for an update", async () => {
    commits.mockResolvedValue([one]);
    const first = await updateChanges(update, info);

    expect(await updateChanges(update, info)).toEqual(first);
    expect(commits).toHaveBeenCalledTimes(1);
    // A newer update is another list. A release goes by its tag.
    await updateChanges({ ...update, version: "1.3.0", commit: "" }, info);
    expect(commits).toHaveBeenLastCalledWith("OpenRAC/OpenRAC", "136cfa544", "launcher-v1.3.0");
  });

  it("is only the newest when there are too many, and asks again after a failure", async () => {
    commits.mockRejectedValueOnce("HTTP 502");
    expect((await updateChanges(update, info)).list).toEqual([]);
    commits.mockResolvedValueOnce(Array.from({ length: 100 }, () => one));
    expect((await updateChanges(update, info)).all).toBe(false);
  });

  it("is not told for the other channel's build", async () => {
    expect((await updateChanges({ ...update, switchTo: "stable" }, info)).list).toEqual([]);
    expect(commits).not.toHaveBeenCalled();
  });
});
