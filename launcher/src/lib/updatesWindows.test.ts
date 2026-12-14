import { Update } from "@tauri-apps/plugin-updater";
import { beforeEach, describe, expect, it, vi } from "vitest";

const { busy, relaunch } = vi.hoisted(() => ({ busy: vi.fn(), relaunch: vi.fn() }));

vi.mock("./api", async (actual) => ({
  ...(await actual<typeof import("./api")>()),
  inTauri: true,
  onAndroid: false,
  api: {
    launcherUpdateCheck: vi.fn().mockResolvedValue({ rid: 1, version: "1.2.1", rawJson: {} }),
    launcherPythonBusy: busy,
  },
  relaunchApp: relaunch,
}));

const { checkForUpdate, installUpdate } = await import("./updates");
const download = vi.fn<Update["download"]>().mockResolvedValue();
const install = vi.fn<Update["install"]>().mockResolvedValue();

describe("a tool using the launcher's Python", () => {
  beforeEach(async () => {
    vi.restoreAllMocks();
    vi.clearAllMocks();
    busy.mockReset().mockResolvedValue(false);
    vi.spyOn(Update.prototype, "download").mockImplementation(download);
    vi.spyOn(Update.prototype, "install").mockImplementation(install);
    await checkForUpdate("1.2.0", {
      repository: "OpenRAC/OpenRAC",
      fork: false,
      channel: null,
      manifest: "",
      page: "https://github.com/OpenRAC/OpenRAC/releases",
    });
  });

  it("stops before downloading and lets the player retry after closing the tool", async () => {
    busy.mockResolvedValueOnce(true);
    await expect(installUpdate()).rejects.toThrow("Import Looks");
    expect(download).not.toHaveBeenCalled();
    expect(install).not.toHaveBeenCalled();
    expect(relaunch).not.toHaveBeenCalled();

    await installUpdate();
    expect(download).toHaveBeenCalledOnce();
    expect(install).toHaveBeenCalledOnce();
    expect(relaunch).toHaveBeenCalledOnce();
  });

  it("stops before installation if a tool starts during the download", async () => {
    busy.mockResolvedValueOnce(false).mockResolvedValueOnce(true);
    await expect(installUpdate()).rejects.toThrow("Import Looks");
    expect(download).toHaveBeenCalledOnce();
    expect(install).not.toHaveBeenCalled();
    expect(relaunch).not.toHaveBeenCalled();
  });
});
