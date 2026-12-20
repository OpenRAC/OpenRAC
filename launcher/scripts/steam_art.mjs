#!/usr/bin/env node
// The pictures Steam's library shows (core/src/steam.rs): the launcher's own entry in
// src-tauri/steam/, each game's in src-tauri/steam/games/<game>/. Steam's kinds and sizes, as on
// SteamGridDB: cover (600 x 900), wide (920 x 430), hero (1920 x 620, no name: Steam puts the
// logo on it), logo (clear ground) and a game's icon (256 x 256).
//
// They look like openrac.dev, with no game pictures: the launcher's coal with the game's light soft
// from the top (its --glow), OpenRAC's logo, the lombax faint behind, and the game's name as the
// site writes a headline (Audiowide, its first part in gold).
//
// Run from launcher/ after a game name, a colour or the logo changes. It adds the old pictures'
// hashes to core/src/steam_retired.txt, so a player's Steam gets the new ones on its next update.
// Needs Chromium (OPENRAC_E2E_CHROMIUM names one that playwright-core does not find itself).
import { createHash } from "node:crypto";
import { existsSync, mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { pathToFileURL } from "node:url";
import { chromium } from "playwright-core";

const OUT = "src-tauri/steam";
const RETIRED = "core/src/steam_retired.txt";
const FONT = pathToFileURL(
  "node_modules/@fontsource-variable/inter/files/inter-latin-wght-normal.woff2",
).href;
// openrac.dev's headline face (SIL Open Font License, fonts/OFL-Audiowide.txt). Only these
// pictures use it; the launcher itself is Inter only.
const HEADLINE = pathToFileURL("scripts/fonts/Audiowide-Regular.ttf").href;
const PALETTES = JSON.parse(readFileSync("src/lib/palettes.json", "utf8"));
const BASE = PALETTES.base;

// The logo's paths (Logo.svelte: the mark is the first letter, the rest is the name).
const LOGO_SVELTE = readFileSync("src/components/Logo.svelte", "utf8");
const paths = (name) =>
  [
    ...LOGO_SVELTE.split(`const ${name} = [`)[1]
      .split("];")[0]
      .matchAll(/"(M[^"]+)"/g),
  ].map((m) => m[1]);
const MARK = paths("MARK");
const NAME = paths("NAME");

// game | its name as openrac.dev writes a headline: the gold part, then the rest (lines split by
// "|"; "" for none).
const GAMES = [
  { id: "rac1", gold: "Ratchet &|Clank", rest: "" },
  { id: "rac2", gold: "Ratchet & Clank", rest: "Going|Commando" },
  { id: "rac3", gold: "Ratchet & Clank", rest: "Up Your|Arsenal" },
  { id: "rac4", gold: "Ratchet:", rest: "Deadlocked" },
];

const css = `
  @font-face { font-family: Inter; src: url('${FONT}') format('woff2'); font-weight: 100 900; }
  @font-face { font-family: Audiowide; src: url('${HEADLINE}') format('truetype'); }
  * { box-sizing: border-box; }
  html, body { height: 100%; }
  body { margin: 0; overflow: hidden; font-family: Inter, sans-serif; color: ${BASE["--text"]};
    -webkit-font-smoothing: antialiased; }
  .fill { position: fixed; inset: 0; }
  .title { font-family: Audiowide, sans-serif; color: ${BASE["--text"]}; line-height: 1.08; }
  .title b { font-weight: 400; color: ${BASE["--amber"]}; }
  .shadow { filter: drop-shadow(0 2px 14px rgb(0 0 0 / 0.55)); }
`;

const page = (body, background = BASE["--ink"]) =>
  `<!doctype html><html><head><style>${css}</style></head>
   <body style="background:${background}">${body}</body></html>`;

/** The OpenRAC logo, `height` px high: the name in the text colour, its first letter in gold. */
const logo = (height, text = BASE["--text"]) => {
  const [x, y, w, h] = [62, 150, 1253, 420];
  const g = (list, fill) => `<g fill="${fill}">${list.map((d) => `<path d="${d}"/>`).join("")}</g>`;
  return `<svg viewBox="${x} ${y} ${w} ${h}" height="${height}" width="${Math.round((height * w) / h)}"
    style="display:block;overflow:visible"><g transform="translate(0 768) scale(0.1 -0.1)">
    ${g(MARK, BASE["--amber"])}${g(NAME, text)}</g></svg>`;
};

/** A game's light colour (palettes.json accents; Ratchet & Clank keeps the launcher's gold). */
const glowOf = (game) => PALETTES.accents[game?.id]?.["--glow"] ?? BASE["--glow"];

/** The ground: the launcher's warm coal sinking into the page's grey, with the game's light soft
 *  from the top (as under the launcher's bar). `at` is where the light stands. */
const ground = (game, strength = 16, at = "50% 0%") =>
  `radial-gradient(ellipse 85% 60% at ${at}, color-mix(in srgb, ${glowOf(game)} ${strength}%, transparent), transparent 75%),
   linear-gradient(180deg, ${BASE["--panel-hi"]}, ${BASE["--ink"]} 60%, ${BASE["--ink-deep"]})`;

/** The logo's mark alone (the lombax head), `height` px high, in `fill`. */
const mark = (height, fill = BASE["--amber"]) => {
  const [x, y, w, h] = [62, 150, 415, 420];
  return `<svg viewBox="${x} ${y} ${w} ${h}" height="${height}" width="${Math.round((height * w) / h)}"
    style="display:block;overflow:visible"><g transform="translate(0 768) scale(0.1 -0.1)" fill="${fill}">
    ${MARK.map((d) => `<path d="${d}"/>`).join("")}</g></svg>`;
};

/** The game's name as a headline of openrac.dev: its gold part over the rest. `size` is the
 *  letters' size; `lines` keeps the line breaks, else each part is one line. */
const name = (game, size, lines = true) => {
  const text = (part) => part.split("|").join(lines ? "<br>" : " ");
  const rest = game.rest ? `<br>${text(game.rest)}` : "";
  return `<div class="title" style="font-size:${size}px"><b>${text(game.gold)}</b>${rest}</div>`;
};

/** The lombax mark large and faint, off the right edge: OpenRAC's, under everything. */
const watermark = (height, right, top) =>
  `<div style="position:fixed;right:${right}px;top:${top}px;opacity:0.06">${mark(height, BASE["--text"])}</div>`;

// The logo on top, the game's name as a headline under it, as on openrac.dev.
const gameCover = (game) =>
  page(
    `${watermark(760, -260, 250)}
    <div class="fill" style="display:flex;flex-direction:column;align-items:center;padding-top:96px;text-align:center">
      ${logo(80)}
      <div style="flex:1;display:flex;align-items:center;padding-bottom:60px">${name(game, 62)}</div>
    </div>`,
    ground(game),
  );

const gameWide = (game) =>
  page(
    `${watermark(520, -150, -40)}
    <div class="fill" style="padding:48px 56px;display:flex;flex-direction:column">
      ${logo(40)}
      <div style="flex:1;display:flex;align-items:flex-end">${name(game, 52, false)}</div>
    </div>`,
    ground(game, 14, "70% 0%"),
  );

// Steam puts the logo picture on the hero, at its bottom left.
const gameHero = (game) => page(watermark(900, 80, -40), ground(game, 12, "75% 0%"));

// OpenRAC's logo over the game's name.
const gameLogo = (game) =>
  page(
    `<div id="cut" class="shadow" style="display:inline-block;padding:24px 28px">
      <div style="margin-bottom:36px">${logo(80)}</div>${name(game, 120, false)}</div>`,
    "transparent",
  );

// The lombax in gold on the game's ground: the game shows by its light's colour.
const gameIcon = (game) =>
  page(
    `<div class="fill" style="border-radius:56px;background:${ground(game, 45)};display:flex;align-items:center;justify-content:center">
      ${mark(150)}</div>`,
    "transparent",
  );

const launcherCover = () =>
  page(
    `${watermark(760, -260, 250)}
    <div class="fill" style="display:flex;flex-direction:column;align-items:center;justify-content:center;text-align:center;gap:40px">
      ${logo(160)}
    </div>`,
    ground(null),
  );

const launcherWide = () =>
  page(
    `${watermark(520, -150, -40)}
    <div class="fill" style="padding:0 56px;display:flex;flex-direction:column;justify-content:center;gap:28px">
      ${logo(124)}
    </div>`,
    ground(null, 14, "70% 0%"),
  );

const launcherHero = () => page(watermark(900, 80, -40), ground(null, 12, "75% 0%"));

const launcherLogo = () =>
  page(
    `<div id="cut" class="shadow" style="display:inline-block;padding:28px">${logo(240)}</div>`,
    "transparent",
  );

const PICTURES = [
  { dir: OUT, file: "cover.jpg", size: [600, 900], html: launcherCover() },
  { dir: OUT, file: "wide.jpg", size: [920, 430], html: launcherWide() },
  { dir: OUT, file: "hero.jpg", size: [1920, 620], html: launcherHero() },
  { dir: OUT, file: "logo.png", size: [1600, 500], html: launcherLogo(), cut: true },
  ...GAMES.flatMap((game) => {
    const dir = join(OUT, "games", game.id);
    return [
      { dir, file: "cover.jpg", size: [600, 900], html: gameCover(game) },
      { dir, file: "wide.jpg", size: [920, 430], html: gameWide(game) },
      { dir, file: "hero.jpg", size: [1920, 620], html: gameHero(game) },
      { dir, file: "logo.png", size: [2400, 800], html: gameLogo(game), cut: true },
      { dir, file: "icon.png", size: [256, 256], html: gameIcon(game), clear: true },
    ];
  }),
];

const sha256 = (bytes) => createHash("sha256").update(bytes).digest("hex");
const retired = readFileSync(RETIRED, "utf8");
const added = [];

const executablePath = process.env.OPENRAC_E2E_CHROMIUM;
const browser = await chromium.launch(executablePath ? { executablePath } : {});
try {
  for (const pic of PICTURES) {
    mkdirSync(pic.dir, { recursive: true });
    const path = join(pic.dir, pic.file);
    const old = existsSync(path) ? readFileSync(path) : null;
    const tab = await browser.newPage({ viewport: { width: pic.size[0], height: pic.size[1] } });
    // file:// so that the page may read the font.
    const holder = join(OUT, ".page.html");
    writeFileSync(holder, pic.html);
    await tab.goto(pathToFileURL(holder).href, { waitUntil: "networkidle" });
    await tab.evaluate(() => document.fonts.ready);
    rmSync(holder);
    const png = pic.file.endsWith(".png");
    const clip = pic.cut ? await tab.locator("#cut").boundingBox() : undefined;
    const bytes = await tab.screenshot({
      type: png ? "png" : "jpeg",
      quality: png ? undefined : 90,
      omitBackground: png,
      clip,
    });
    await tab.close();
    if (old && !old.equals(bytes)) {
      const hash = sha256(old);
      if (!retired.includes(hash)) added.push(`${hash}  ${path.replace(`${OUT}/`, "")}`);
    }
    writeFileSync(path, bytes);
    console.log(path);
  }
} finally {
  await browser.close();
}
if (added.length) writeFileSync(RETIRED, `${retired.trimEnd()}\n${added.join("\n")}\n`);
