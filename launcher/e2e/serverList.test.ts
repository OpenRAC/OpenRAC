// The Up Your Arsenal server list in Settings, as the browser preview draws it: every control of
// the list and of a server's rules is shown whole, and the rules can be accepted. A class of the
// list that app.css styles too cut its rows of buttons to a progress bar's height once, the
// "OK" of the rules among them. `yarn test:android` runs it (vitest.e2e.config.ts).
import { type Browser, chromium, type Page } from "playwright-core";
import { createServer, type ViteDevServer } from "vite";
import { afterAll, afterEach, beforeAll, describe, expect, it } from "vitest";

let server: ViteDevServer;
let browser: Browser;
let page: Page;
let base = "";

beforeAll(async () => {
  server = await createServer({
    configFile: "vite.config.ts",
    logLevel: "error",
    server: { port: 0, strictPort: false },
  });
  await server.listen();
  base = server.resolvedUrls?.local[0] ?? "";
  const executablePath = import.meta.env.OPENRAC_E2E_CHROMIUM as string | undefined;

  browser = await chromium.launch(executablePath ? { executablePath } : {});
}, 60_000);

afterAll(async () => {
  await browser.close();
  await server.close();
});

afterEach(async () => {
  await page.close();
});

/** The buttons and fields of the list that a box around them, inside the list, cuts off. */
function cutOff() {
  const list = page.getByRole("region", { name: "Up Your Arsenal servers" });

  return list.evaluate((root) => {
    const cut: string[] = [];

    for (const control of root.querySelectorAll<HTMLElement>("button, input")) {
      const at = control.getBoundingClientRect();

      // Not drawn: in the closed part of the list.
      if (!at.height) continue;

      for (let box = control.parentElement; box && root.contains(box); box = box.parentElement) {
        const around = box.getBoundingClientRect();

        // A pixel to spare for rounding.
        if (
          getComputedStyle(box).overflow !== "visible" &&
          (at.top < around.top - 1 || at.bottom > around.bottom + 1)
        )
          cut.push(control.textContent.trim() || (control.getAttribute("aria-label") ?? "?"));
      }
    }

    return cut;
  });
}

describe("the server list", () => {
  for (const [width, height] of [
    [1200, 780],
    [420, 800],
  ] as const) {
    it(`shows its controls whole and takes the rules, at ${width} pixels`, async () => {
      page = await browser.newPage({ viewport: { width, height } });
      await page.goto(`${base}?latest&page=settings`);
      await page.getByRole("button", { name: "Browse servers" }).click();
      await page.getByRole("button", { name: "Review" }).first().click();
      const accept = page.getByRole("button", { name: "OK · Add and use" });

      await accept.waitFor();
      expect(await cutOff()).toEqual([]);

      await page.getByText("My cities and sources").click();
      expect(await cutOff()).toEqual([]);

      await accept.click();
      await page.getByText("First city", { exact: true }).waitFor();
      expect(await cutOff()).toEqual([]);
    });
  }
});
