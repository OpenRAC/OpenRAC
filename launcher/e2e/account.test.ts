// The online sign-in and profile (PlayerAccount.svelte) at every window size: nothing leaves the
// dialog or the window, the foot stays in view and no button's words are cut. The preview's player
// (src/lib/mockPlayer.ts, ?account=) stands in for the core.
import { type Browser, chromium, type Page } from "playwright-core";
import { createServer, type ViteDevServer } from "vite";
import { afterAll, beforeAll, describe, expect, it } from "vitest";

let server: ViteDevServer;
let browser: Browser;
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

/** Phones both ways, a phone with its keyboard open, the desktop's smallest window, a big one. */
const SIZES = [
  [320, 568],
  [360, 740],
  [640, 360],
  [844, 390],
  [844, 170],
  [960, 560],
  [1200, 780],
  [2560, 1440],
] as const;

/** What sticks out of the open dialog, or is cut. */
function problems() {
  const dialog = document.querySelector<HTMLElement>("[role=dialog][aria-modal=true]");

  if (!dialog) return ["no dialog"];
  const found: string[] = [];
  const box = dialog.getBoundingClientRect();
  const slack = 0.6;
  const words = (node: Element) =>
    `${node.tagName} "${(node.textContent || "").trim().slice(0, 30)}"`;

  if (
    box.left < -slack ||
    box.top < -slack ||
    box.right > innerWidth + slack ||
    box.bottom > innerHeight + slack
  )
    found.push("the dialog leaves the window");
  const foot = dialog.querySelector("footer")?.getBoundingClientRect();

  // Under 300 px the whole screen scrolls, foot and all.
  if (innerHeight > 300 && (!foot || foot.bottom > box.bottom + slack))
    found.push("the foot is out of view");

  for (const node of dialog.querySelectorAll("form, header, footer, [data-scroll]"))
    if (node.scrollWidth > node.clientWidth + 1) found.push(`${node.tagName} scrolls sideways`);

  for (const node of dialog.querySelectorAll(
    "button, input, label, p, small, strong, h2, h3, summary, textarea, select, li, img, .mono",
  )) {
    // The tabs are swiped sideways.
    if (node.closest("[role=tablist]") || !node.checkVisibility()) continue;
    const { left, right, width } = node.getBoundingClientRect();

    if (width && (left < box.left - slack || right > box.right + slack))
      found.push(`${words(node)} sticks out`);
    if (
      node.tagName === "BUTTON" &&
      (node.scrollWidth > node.clientWidth + 1 || node.scrollHeight > node.clientHeight + 1)
    )
      found.push(`${words(node)} is cut`);
  }

  return found;
}

const press = (name: string) => (page: Page) =>
  page.getByRole("dialog").getByRole("button", { name }).first().click();
const tab = (name: string) => (page: Page) =>
  page.getByRole("dialog").getByRole("tab", { name }).click();
const type = (label: string, text: string) => (page: Page) =>
  page.getByRole("dialog").getByLabel(label, { exact: true }).fill(text);
const unfold = (page: Page) => page.getByRole("dialog").locator("summary").first().click();

type Step = (page: Page) => Promise<void>;

/** Ways through the dialog: the account it starts from, then what each screen asks for. */
const WALKS: Record<string, { account: string; steps: [title: string, ...Step[]][] }> = {
  "making a player": {
    account: "guest",
    steps: [
      ["Your online player"],
      ["Write down your 24 words", press("Make a player")],
      ["Check your paper", press("I wrote them down")],
      [
        "Choose a passphrase",
        type("Word 3", "umbrella"),
        type("Word 11", "laundry"),
        type("Word 20", "cupboard"),
        press("Next"),
        unfold,
        type("Extra passphrase for the words", "a"),
      ],
      [
        "Choose a name",
        type("Extra passphrase for the words", ""),
        type("Passphrase for this device", "three long words"),
        press("Save my player"),
      ],
      ["Link your website name", press("I have a name")],
    ],
  },
  "coming back": {
    account: "guest",
    steps: [
      ["Bring your player here", press("I have a player")],
      ["Link this device", press("Another device")],
      ["Use your 24 words", press("Back"), press("24 recovery words"), unfold],
      ["Backup password or friends", press("Back"), press("Backup password or friends")],
    ],
  },
  unlocking: { account: "locked", steps: [["Unlock your player"]] },
  "a removed device": { account: "removed", steps: [["Signed out"]] },
  profile: {
    account: "warned",
    steps: [
      ["Profile"],
      ["Profile", tab("Friends"), (page) => page.getByText("friends online").waitFor(), unfold],
      ["Profile", tab("Players"), unfold],
      ["Profile", tab("Clan")],
      ["Profile", tab("Servers"), unfold],
      ["Profile", tab("Recovery")],
      ["Change your name", tab("Profile"), press("Change name")],
      ["Linked devices", press("Back"), press("Manage")],
      ["Sign in on the website", press("Back"), press("Sign in")],
      ["Is this you?", type("Code shown on the website", "ABCD2345"), press("Next")],
    ],
  },
  "deleting the account": {
    account: "active",
    steps: [["Delete your account?", press("Delete…")]],
  },
};

async function profile(account: string, android: boolean) {
  const page = await browser.newPage({ viewport: { width: 1200, height: 780 } });

  await page.emulateMedia({ reducedMotion: "reduce" });
  await page.goto(
    `${base}?latest&built&version=rac3/pal&page=game&account=${account}${android ? "&android" : ""}`,
  );
  await page
    .getByRole("main")
    .getByRole("button", { name: /^(?:Profile|Unlock|Set up)$/ })
    .last()
    .click();
  await page.getByRole("dialog").waitFor();

  return page;
}

describe.each([
  ["desktop", false],
  ["Android", true],
] as const)("the player's dialog on %s", (_, android) => {
  it.each(Object.entries(WALKS))("fits every window: %s", async (_name, { account, steps }) => {
    const page = await profile(account, android);
    const errors: string[] = [];

    page.on("pageerror", (e) => errors.push(e.message));

    for (const [title, ...actions] of steps) {
      await page.setViewportSize({ width: 1200, height: 780 });
      for (const act of actions) await act(page);
      await page.locator("#account-title", { hasText: title }).waitFor();

      for (const [width, height] of SIZES) {
        await page.setViewportSize({ width, height });
        expect(
          await page.evaluate(problems),
          `${title} at ${String(width)}x${String(height)}`,
        ).toEqual([]);
      }
    }

    expect(errors).toEqual([]);
    await page.close();
  });
});

describe("the player's dialog", () => {
  it("keeps the words when Back is pressed, and says which are wrong", async () => {
    const page = await profile("guest", false);
    const dialog = page.getByRole("dialog");

    await press("Make a player")(page);
    await dialog.getByText("umbrella").waitFor();
    await press("I wrote them down")(page);
    await type("Word 3", "wrong")(page);
    await type("Word 11", "laundry")(page);
    await type("Word 20", "cupboard")(page);
    await press("Next")(page);
    await dialog.getByRole("alert").waitFor();
    await press("Back")(page);
    await dialog.getByText("umbrella").waitFor();
    await page.close();
  });

  it("plays online from the disc on Android", async () => {
    const page = await browser.newPage({ viewport: { width: 640, height: 360 } });

    await page.emulateMedia({ reducedMotion: "reduce" });
    await page.goto(`${base}?latest&built&version=rac3/pal&page=game&account=guest&android`);
    await page.getByRole("main").getByRole("button", { name: "Games" }).click();
    const button = page.getByRole("button", { name: "Play online" });

    await button.waitFor();
    const more = await page.getByRole("button", { name: "Game page" }).boundingBox();

    expect(more && more.y + more.height).toBeLessThanOrEqual(360);
    await button.click();
    await page.getByRole("dialog").getByRole("button", { name: "Play as a guest" }).click();
    await page.getByRole("dialog").waitFor({ state: "detached" });
    await page.close();
  });
});
