// The Christmas theme (Snowfall.svelte): white snow falling over the pages, and behind them a
// string of lights along the top and a snow bank along the bottom. Two canvases, one fill per snow
// layer and frame, at most 30 frames a second, and nothing drawn while the window is hidden. With
// reduced motion the snow stands still and the lights do not twinkle.

/** A depth layer's index in LAYERS. */
export type Layer = 0 | 1 | 2 | 3;

/** One flake: where it is, its size and how it sways. */
export interface Flake {
  x: number;
  y: number;
  r: number;
  layer: Layer;
  phase: number;
}

/** The depth layers, far to near: far flakes are smaller, fainter and slower. The nearest are few
 *  six-armed crystals that turn slowly. */
export const LAYERS = [
  { size: [0.7, 1.2], alpha: 0.5, fall: 10, sway: 5 },
  { size: [1.1, 1.8], alpha: 0.7, fall: 16, sway: 9 },
  { size: [1.8, 2.8], alpha: 0.85, fall: 24, sway: 14 },
  { size: [3.5, 5.5], alpha: 0.75, fall: 30, sway: 18 },
] as const;

/** Window area (CSS pixels) for each flake, and the most flakes there are. */
const AREA_PER_FLAKE = 2600;
const MOST_FLAKES = 700;

/** The slowest frame step: 30 frames a second is smooth enough for slow snow and saves battery. */
const FRAME_MS = 1000 / 30;

/** The lights: muted red, pine green, gold and cream, so they glow without glare. */
export const BULB_COLORS = ["#c4453f", "#5e9e76", "#e0b25a", "#efe4cf"] as const;

/** The wire hangs in loops this wide (CSS pixels) and this deep, a bulb every BULB_STEP along it. */
const LOOP = 220;
const SAG = 16;
const BULB_STEP = 36;

/** How high the snow bank along the bottom is. */
const BANK = 34;

/** How many flakes a window of `width` by `height` CSS pixels gets. */
export function flakeCount(width: number, height: number): number {
  return Math.min(MOST_FLAKES, Math.round((width * height) / AREA_PER_FLAKE));
}

/** The layer of a flake from one random number: most far away, few crystals. */
function layerOf(n: number): Layer {
  if (n < 0.45) return 0;
  if (n < 0.75) return 1;
  if (n < 0.95) return 2;

  return 3;
}

/** `count` flakes spread over the window. */
export function makeFlakes(
  count: number,
  width: number,
  height: number,
  random: () => number = Math.random,
): Flake[] {
  return Array.from({ length: count }, () => {
    const layer = layerOf(random());
    const [small, big] = LAYERS[layer].size;

    return {
      x: random() * width,
      y: random() * height,
      r: small + random() * (big - small),
      layer,
      phase: random() * Math.PI * 2,
    };
  });
}

/** Moves every flake down by `seconds`; one that leaves the bottom comes back in at the top. */
export function fall(flakes: Flake[], seconds: number, width: number, height: number): void {
  for (const f of flakes) {
    f.y += LAYERS[f.layer].fall * seconds;

    if (f.y - f.r > height) {
      f.y = -f.r;
      f.x = Math.random() * width;
    }
  }
}

/** Where a flake is drawn across: its own x, swayed slowly to and fro. */
export function swayed(f: Flake, time: number): number {
  return f.x + Math.sin(time * 0.35 + f.phase) * LAYERS[f.layer].sway;
}

/** How low the wire hangs at `x`: a row of loops from the window's top. */
export function wireY(x: number): number {
  const t = (x % LOOP) / LOOP;

  return 3 + SAG * 4 * t * (1 - t);
}

/** One light on the wire. */
export interface Bulb {
  x: number;
  y: number;
  color: (typeof BULB_COLORS)[number];
  phase: number;
}

/** The lights along a window `width` wide, the colours in turn. */
export function bulbs(width: number): Bulb[] {
  const out: Bulb[] = [];

  for (let i = 0, x = BULB_STEP / 2; x < width; i++, x += BULB_STEP) {
    out.push({
      x,
      y: wireY(x) + 5,
      color: BULB_COLORS[i % BULB_COLORS.length] ?? BULB_COLORS[0],
      phase: (i * 2.39996) % (Math.PI * 2),
    });
  }

  return out;
}

/** How bright a light is now: each fades slowly between 55 % and 100 % on its own beat. */
export function glow(b: Bulb, time: number): number {
  return 0.775 + 0.225 * Math.sin(time * 0.9 + b.phase);
}

/** A CSS `rgb(r, g, b)` colour with `alpha`; any other form as it is. */
export function withAlpha(color: string, alpha: number): string {
  const rgb = /^rgba?\((\d+),\s*(\d+),\s*(\d+)/.exec(color);

  return rgb ? `rgba(${rgb[1]}, ${rgb[2]}, ${rgb[3]}, ${alpha})` : color;
}

/** A soft round glow of `color`, drawn once and stamped for every light. */
function glowSprite(color: string, scale: number): HTMLCanvasElement {
  const r = 11;
  const sprite = document.createElement("canvas");

  sprite.width = sprite.height = Math.ceil(r * 2 * scale);
  const g = sprite.getContext("2d");

  if (!g) return sprite;
  g.scale(scale, scale);
  const fill = g.createRadialGradient(r, r, 0, r, r, r);

  fill.addColorStop(0, color);
  fill.addColorStop(0.3, `${color}66`);
  fill.addColorStop(1, `${color}00`);
  g.fillStyle = fill;
  g.fillRect(0, 0, r * 2, r * 2);

  return sprite;
}

/** Starts the theme: the lights and the bank on `back`, the snow on `front`. The returned function
 *  stops it. */
export function startSnow(
  back: HTMLCanvasElement,
  front: HTMLCanvasElement,
  still: boolean,
): () => void {
  const ctx = front.getContext("2d");
  const behind = back.getContext("2d");

  // No 2D canvas here: no snow, and nothing to stop.
  if (!ctx || !behind) return () => undefined;
  const canvas = front;

  let width = 0;
  let height = 0;
  let snow = "rgb(255, 255, 255)";
  let flakes: Flake[] = [];
  let lights: Bulb[] = [];
  let sprites = new Map<string, HTMLCanvasElement>();
  let frame = 0;
  let last = 0;
  let time = 0;

  const drawFlakes = () => {
    ctx.fillStyle = snow;
    ctx.strokeStyle = snow;
    ctx.lineWidth = 0.8;
    ctx.lineCap = "round";

    for (const [layer, { alpha }] of LAYERS.entries()) {
      ctx.globalAlpha = alpha;
      ctx.beginPath();

      for (const f of flakes) {
        if (f.layer !== layer) continue;
        const x = swayed(f, time);

        // A crystal: three crossed lines, turning slowly.
        if (layer === 3) {
          const turn = time * 0.2 + f.phase;

          for (let arm = 0; arm < 3; arm++) {
            const a = turn + (arm * Math.PI) / 3;
            const dx = Math.cos(a) * f.r;
            const dy = Math.sin(a) * f.r;

            ctx.moveTo(x - dx, f.y - dy);
            ctx.lineTo(x + dx, f.y + dy);
          }
        } else {
          ctx.moveTo(x + f.r, f.y);
          ctx.arc(x, f.y, f.r, 0, Math.PI * 2);
        }
      }

      if (layer === 3) ctx.stroke();
      else ctx.fill();
    }
  };

  const drawLights = () => {
    // The wire: thin and dark, so the lights carry the colour.
    behind.globalAlpha = 0.5;
    behind.strokeStyle = "#0b0b0b";
    behind.lineWidth = 1.2;
    behind.beginPath();
    behind.moveTo(0, wireY(0));

    for (let x = 4; x <= width + 4; x += 4) behind.lineTo(x, wireY(x));
    behind.stroke();

    for (const b of lights) {
      const sprite = sprites.get(b.color);

      if (!sprite) continue;
      behind.globalAlpha = still ? 0.85 : glow(b, time);
      behind.drawImage(sprite, b.x - 11, b.y - 11, 22, 22);
      behind.fillStyle = b.color;
      behind.beginPath();
      behind.ellipse(b.x, b.y, 2.4, 3.4, 0, 0, Math.PI * 2);
      behind.fill();
    }
  };

  const drawBank = () => {
    // A soft bank of snow: gentle mounds that fade upwards.
    const fill = behind.createLinearGradient(0, height - BANK, 0, height);

    fill.addColorStop(0, withAlpha(snow, 0));
    fill.addColorStop(0.6, withAlpha(snow, 0.1));
    fill.addColorStop(1, withAlpha(snow, 0.18));
    behind.globalAlpha = 1;
    behind.fillStyle = fill;
    behind.beginPath();
    behind.moveTo(0, height);

    for (let x = 0; x <= width + 8; x += 8) {
      const mound = Math.sin(x / 140) * 6 + Math.sin(x / 57 + 1.3) * 3;

      behind.lineTo(x, height - BANK * 0.55 + mound);
    }

    behind.lineTo(width, height);
    behind.fill();
  };

  const draw = () => {
    behind.clearRect(0, 0, width, height);
    drawBank();
    drawLights();
    ctx.clearRect(0, 0, width, height);
    drawFlakes();
  };

  const size = () => {
    // Sharp on high-density screens, but no more than twice the CSS pixels.
    const scale = Math.min(2, window.devicePixelRatio || 1);

    width = canvas.clientWidth;
    height = canvas.clientHeight;

    for (const [c, g] of [
      [front, ctx],
      [back, behind],
    ] as const) {
      c.width = Math.round(width * scale);
      c.height = Math.round(height * scale);
      g.setTransform(scale, 0, 0, scale, 0, 0);
    }

    snow = getComputedStyle(canvas).color || snow;
    flakes = makeFlakes(flakeCount(width, height), width, height);
    lights = bulbs(width);
    sprites = new Map(BULB_COLORS.map((c) => [c, glowSprite(c, scale)]));
    draw();
  };

  const step = (now: number) => {
    frame = requestAnimationFrame(step);

    if (now - last < FRAME_MS) return;
    // A long gap (the window was hidden) does not make the snow jump.
    const seconds = last ? Math.min(0.1, (now - last) / 1000) : 0;

    last = now;
    time += seconds;
    fall(flakes, seconds, width, height);
    draw();
  };

  const run = () => {
    cancelAnimationFrame(frame);
    last = 0;

    if (!still && !document.hidden) frame = requestAnimationFrame(step);
  };

  const resized = new ResizeObserver(size);

  resized.observe(canvas);
  document.addEventListener("visibilitychange", run);
  size();
  run();

  return () => {
    cancelAnimationFrame(frame);
    resized.disconnect();
    document.removeEventListener("visibilitychange", run);
  };
}
