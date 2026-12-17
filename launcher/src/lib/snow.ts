// Christmas mode (Snowfall.svelte): snow falling behind the pages and a string of lights along the
// top (on Android they hang on the disc instead, DiscGarland.svelte). One canvas, one path per snow
// layer and frame, at most 30 frames a second, and the page wakes only for the frames it draws.
// When the window loses focus the snow slows to a stop, and nothing is drawn until it comes back.
// A device that cannot keep up gets fewer flakes. With reduced motion the snow stands still.
// A click on a light rings it softly and sets it swinging (baubleSound.ts).

import { clink } from "./baubleSound";

/** Whether a press lands on one of the lights along the top, while they hang there. */
let lightUnder: ((e: MouseEvent) => boolean) | null = null;

/** A press on a light along the top: the title bar then drags the window only once the press
 *  moves, and a double click there does not maximize it (titleBar.svelte.ts). */
export function onLight(e: MouseEvent): boolean {
  return lightUnder?.(e) ?? false;
}

/** A stretch along the wire, [start, end] in CSS pixels. */
export type Span = readonly [number, number];

/** A depth layer's index in LAYERS. */
export type Layer = 0 | 1 | 2 | 3;

/** One flake: where it is, its size and how it sways. */
export interface Flake {
  x: number;
  y: number;
  r: number;
  layer: Layer;
  phase: number;
  /** Drawn on the canvas behind Android's wave, for depth. */
  deep?: boolean;
}

/** The depth layers, far to near: far flakes are smaller, fainter and slower. The nearest are few
 *  six-armed crystals that turn slowly. */
export const LAYERS = [
  { size: [0.7, 1.2], alpha: 0.28, fall: 10, sway: 5 },
  { size: [1.1, 1.8], alpha: 0.38, fall: 16, sway: 9 },
  { size: [1.8, 2.8], alpha: 0.48, fall: 24, sway: 14 },
  { size: [3.5, 5.5], alpha: 0.38, fall: 30, sway: 18 },
] as const;

/** Window area (CSS pixels) for each flake, and the most flakes there are: a light snow, about
 *  70 flakes in the launcher's usual window (user: the snow was far too thick). */
const AREA_PER_FLAKE = 13000;
const MOST_FLAKES = 160;

/** The slowest frame step: 30 frames a second is smooth enough for slow snow and saves battery. */
const FRAME_MS = 1000 / 30;

/** The most device pixels the snow's canvas has (a 4K window at 2x would be 33 million): soft snow
 *  looks the same a little less sharp, and each frame clears and fills far less. */
const MOST_PIXELS = 3_000_000;

/** A weak device: when a frame's drawing takes longer than this (ms, on average), or frames come
 *  this late, the snow thins out by a quarter, down to FEWEST_FLAKES. */
const SLOW_DRAW_MS = 6;
const LATE_MS = 60;
const FEWEST_FLAKES = 30;

/** The lights: three soft golds, the launcher's own, so they glow without glare. */
export const BULB_COLORS = ["#e8b54a", "#f0c870", "#d9a03a"] as const;

/** The wire hangs in loops this wide (CSS pixels) and this deep, a bulb every BULB_STEP along it. */
const LOOP = 220;
const SAG = 16;
const BULB_STEP = 36;

/** How far down the header's wire starts (CSS pixels): its lights hang beside the buttons. */
const WIRE_TOP = 9;

/** The shortest free stretch of wire that gets lights, and how far they keep from what they avoid. */
const MIN_SPAN = 80;
const CLEAR = 12;

/** The glass of the lights along the top (Hz), in turn: each rings a little differently. */
const LIGHT_PITCH = [2100, 2450, 1900, 2650, 2250] as const;

/** How far (CSS pixels) the nearest snow drifts for one disc of the wheel. */
const DRIFT = 90;

/** How fast the snow eases to a stop and back (seconds: about a third of the way left). */
const PACE_EASE = 0.35;

/** How many flakes a window of `width` by `height` CSS pixels gets. */
export function flakeCount(width: number, height: number): number {
  return Math.min(MOST_FLAKES, Math.round((width * height) / AREA_PER_FLAKE));
}

/** The canvas's pixels per CSS pixel: sharp on high-density screens, at most 2, and fewer on a
 *  huge window so that it stays under MOST_PIXELS. */
export function canvasScale(width: number, height: number, ratio: number): number {
  const most = Math.sqrt(MOST_PIXELS / Math.max(1, width * height));

  return Math.max(0.5, Math.min(2, ratio || 1, most));
}

/** Fits `flakes` from a `from` window to a `to` one ([width, height]): each keeps its place in
 *  the window (no jump as it is resized), and there are `count`, the new ones spread at random. */
export function refit(
  flakes: Flake[],
  from: readonly [number, number],
  to: readonly [number, number],
  count: number,
  random: () => number = Math.random,
): Flake[] {
  const sx = from[0] > 0 ? to[0] / from[0] : 1;
  const sy = from[1] > 0 ? to[1] / from[1] : 1;
  const kept = flakes.slice(0, count);

  for (const f of kept) {
    f.x *= sx;
    f.y *= sy;
  }

  return byLayer([...kept, ...makeFlakes(count - kept.length, to[0], to[1], random)]);
}

/** Calls `step` on the first screen frame at least about `ms` from now; the returned function
 *  cancels it. A timer waits first, so that the page wakes only for the frames it draws, not for
 *  every frame the screen shows. */
export function later(step: FrameRequestCallback, ms: number): () => void {
  // Up to half a 60 Hz frame early: the screen frame after the timer is the one wanted.
  const wait = ms - 10;
  let frame = 0;
  let timer = 0;

  if (wait > 0)
    timer = window.setTimeout(() => {
      frame = requestAnimationFrame(step);
    }, wait);
  else frame = requestAnimationFrame(step);

  return () => {
    clearTimeout(timer);
    cancelAnimationFrame(frame);
  };
}

/** Flakes far to near, so a frame draws each layer in one run. */
function byLayer(flakes: Flake[]): Flake[] {
  return flakes.sort((a, b) => a.layer - b.layer);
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
  return Array.from({ length: Math.max(0, count) }, () => {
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
export function wireY(x: number, sag = SAG, loop = LOOP): number {
  const t = (x % loop) / loop;

  return 3 + sag * 4 * t * (1 - t);
}

/** One light on the wire: where it hangs (x, y: its middle at rest), its colour and beat, and
 *  how it swings on its short string once clicked (angle in rad, 0 straight down, and speed). */
export interface Bulb {
  x: number;
  y: number;
  color: (typeof BULB_COLORS)[number];
  phase: number;
  angle: number;
  speed: number;
}

/** A light's string (CSS pixels from the wire to its middle), how far a click reaches it, how it
 *  swings (gravity px/s², air) and how hard a click pushes it (rad/s). */
const STRING = 5;
const TAP_REACH = 12;
const BULB_GRAVITY = 600;
const BULB_DAMPING = 1.6;
const TAP_PUSH = 7;

/** Where a light is drawn: at the end of its string, swung `angle` from straight down. */
export function bulbAt(b: Bulb): [number, number] {
  const top = b.y - STRING;

  return [b.x + STRING * Math.sin(b.angle), top + STRING * Math.cos(b.angle)];
}

/** The light at (x, y) in the wire's own pixels, if a click there reaches one. */
export function tapped(lights: readonly Bulb[], x: number, y: number): Bulb | undefined {
  let best: Bulb | undefined;
  let near = TAP_REACH;

  for (const b of lights) {
    // Where it is now, or where it rests: a light swinging away still takes the next click.
    const [bx, by] = bulbAt(b);
    const d = Math.min(Math.hypot(bx - x, by - y), Math.hypot(b.x - x, b.y - y));

    if (d <= near) {
      near = d;
      best = b;
    }
  }

  return best;
}

/** Pushes a light away from a click `from` its middle (x): it swings out on its string. */
export function push(b: Bulb, from: number): void {
  const away = from > bulbAt(b)[0] ? -1 : 1;

  b.speed = Math.max(-2 * TAP_PUSH, Math.min(2 * TAP_PUSH, b.speed + away * TAP_PUSH));
}

/** Swings the clicked lights `seconds` on, as pendulums that slowly come to rest. True while one
 *  still moves. */
export function swingBulbs(lights: Bulb[], seconds: number): boolean {
  let moving = false;

  if (!(seconds > 0)) return lights.some((b) => b.speed !== 0 || b.angle !== 0);
  const steps = Math.max(1, Math.ceil(seconds / 0.008));
  const dt = seconds / steps;

  for (const b of lights) {
    if (b.speed === 0 && b.angle === 0) continue;

    for (let n = 0; n < steps; n++) {
      b.speed += (-(BULB_GRAVITY / STRING) * Math.sin(b.angle) - BULB_DAMPING * b.speed) * dt;
      b.angle = Math.max(-1.2, Math.min(1.2, b.angle + b.speed * dt));
    }

    // Close enough to still: it rests, and costs nothing more.
    if (Math.abs(b.speed) < 0.02 && Math.abs(b.angle) < 0.004) {
      b.speed = 0;
      b.angle = 0;
    } else moving = true;
  }

  return moving;
}

/** The lights along the `spans` of the wire, evenly spread, the colours in turn; none in the
 *  `hidden` stretches (behind a button). */
export function bulbs(
  spans: readonly Span[],
  sag = SAG,
  loop = LOOP,
  step = BULB_STEP,
  hidden: readonly Span[] = [],
): Bulb[] {
  const out: Bulb[] = [];
  let i = 0;

  for (const [start, end] of spans) {
    // Spread evenly, about `step` apart: the same margin at both ends of the span.
    const count = Math.max(1, Math.round((end - start) / step));
    const gap = (end - start) / count;

    for (let k = 0, x = start + gap / 2; k < count; k++, i++, x += gap) {
      if (hidden.some(([from, to]) => x >= from && x <= to)) continue;
      out.push({
        x,
        y: wireY(x, sag, loop) + STRING,
        color: BULB_COLORS[i % BULB_COLORS.length] ?? BULB_COLORS[0],
        phase: (i * 2.39996) % (Math.PI * 2),
        angle: 0,
        speed: 0,
      });
    }
  }

  return out;
}

/** Moves the flakes `dx` CSS pixels sideways, the far ones less, wrapping round the window. */
export function drift(flakes: Flake[], dx: number, width: number): void {
  if (dx === 0) return;

  for (const f of flakes) {
    f.x = (((f.x + dx * (0.4 + 0.2 * f.layer)) % width) + width) % width;
  }
}

/** How slow the snow is now, 0 (stopped) to 1, `seconds` later, going toward `goal`: it eases
 *  there in about a second. */
export function easePace(pace: number, goal: number, seconds: number): number {
  const next = goal + (pace - goal) * Math.exp(-seconds / PACE_EASE);

  return Math.abs(next - goal) < 0.01 ? goal : next;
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
export function glowSprite(color: string, scale: number): HTMLCanvasElement {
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

/** Where the wire hangs: its stretches along x, how far right and down it starts, how deep and how
 *  wide its loops are, how far apart the lights, and where no light hangs (behind a button). */
interface Wire {
  spans: Span[];
  left: number;
  top: number;
  sag: number;
  loop: number;
  step: number;
  hidden: Span[];
}

const NO_WIRE: Wire = {
  spans: [],
  left: 0,
  top: 0,
  sag: SAG,
  loop: LOOP,
  step: BULB_STEP,
  hidden: [],
};

/** The header's logo, tabs and buttons, which no light may hang behind. */
function headerParts(): Element[] {
  return [...document.querySelectorAll(".site-header :is(.brand, a, button, .end > *)")];
}

/** Along the top, the wire hangs in even loops from the tabs to the site's links (openrac.dev
 *  and Discord). What sits between them (a job, an update) hides the lights behind it; the wire
 *  runs on under it. None on Android, where the lights hang on the disc. */
function hangWire(canvas: HTMLCanvasElement, rail: boolean): Wire {
  // Android: the lights hang on the picked disc instead (DiscGarland.svelte).
  if (rail) return NO_WIRE;
  const box = canvas.getBoundingClientRect();
  const from =
    document.querySelector(".site-header nav") ?? document.querySelector(".site-header .brand");
  const to = document.querySelector(".site-header .links");

  if (!from) return NO_WIRE;
  const start = from.getBoundingClientRect().right - box.left + CLEAR;
  const end = (to ? to.getBoundingClientRect().left - box.left : canvas.clientWidth) - CLEAR;
  const length = end - start;

  if (length < MIN_SPAN) return NO_WIRE;
  const hidden = [
    ...document.querySelectorAll(
      ".site-header .strip-row > :not(nav, .end), .site-header .end > :not(.links)",
    ),
  ]
    .map((part) => part.getBoundingClientRect())
    .filter((at) => at.width > 0)
    .map((at): Span => [at.left - box.left - start - CLEAR, at.right - box.left - start + CLEAR]);

  // Whole loops from end to end, so they hang evenly and both ends sit at the same height.
  const loop = length / Math.max(1, Math.round(length / LOOP));

  // Lower by WIRE_TOP: the lights then sit level with the header's buttons, not above them.
  return { ...NO_WIRE, spans: [[0, length]], left: start, top: WIRE_TOP, loop, hidden };
}

/** How the snow runs. `still`: drawn once, no motion. `rail`: Android (no lights along the top).
 *  `shift`: where Android's wheel of discs is. `deep`: a canvas behind the wave for some flakes. */
export interface SnowOptions {
  still?: boolean;
  rail?: boolean;
  shift?: () => number;
  deep?: HTMLCanvasElement;
}

/** Starts the theme on `canvas`; the returned function stops it. `rail`: Android, where the lights
 *  hang on the disc (DiscGarland.svelte) instead of along the top. `shift`: where Android's wheel of discs is
 *  (in discs); as it turns the snow drifts with it and falls faster, as the wave behind does. */
export function startSnow(
  canvas: HTMLCanvasElement,
  { still = false, rail = false, shift = () => 0, deep }: SnowOptions = {},
): () => void {
  const ctx = canvas.getContext("2d");
  const far = deep?.getContext("2d") ?? null;

  // No 2D canvas here: no snow, and nothing to stop.
  if (!ctx) return () => undefined;

  let width = 0;
  let height = 0;
  let wire = NO_WIRE;
  // Where the snow is behind the wheel of discs: it follows `shift` as the wave does.
  let slide = shift();
  let snow = "rgb(243, 236, 224)";
  let flakes: Flake[] = [];
  let lights: Bulb[] = [];
  let sprites = new Map<string, HTMLCanvasElement>();
  // What stays the same between frames, made once a size: the wire.
  let stillLayer: HTMLCanvasElement | null = null;
  // The next frame asked for, to cancel it; null when none is.
  let frame: (() => void) | null = null;
  let last = 0;
  let time = 0;
  // 1 while the window has the focus; eases to 0 when it loses it, and the drawing stops.
  let pace = 1;
  let goal = 1;
  let focused = true;
  let scale = 1;
  // How long a frame's drawing takes and how far apart frames come (ms, on average), and the most
  // flakes this device keeps up with.
  let cost = 0;
  let late = FRAME_MS;
  let frames = 0;
  let most = MOST_FLAKES;

  const drawFlakes = (ctx: CanvasRenderingContext2D, deepOnes: boolean) => {
    ctx.fillStyle = snow;
    ctx.strokeStyle = snow;
    ctx.lineWidth = 0.8;
    ctx.lineCap = "round";

    // The flakes are far to near (byLayer): one path a layer, in one run through them.
    let n = 0;

    for (const [layer, { alpha }] of LAYERS.entries()) {
      ctx.globalAlpha = alpha;
      ctx.beginPath();

      for (; n < flakes.length; n++) {
        const f = flakes[n];

        if (f?.layer !== layer) break;
        if (Boolean(f.deep) !== deepOnes) continue;
        const x = swayed(f, time);

        if (layer === 3) {
          // A crystal: three crossed lines, turning slowly.
          const turn = time * 0.2 + f.phase;

          for (let arm = 0; arm < 3; arm++) {
            const a = turn + (arm * Math.PI) / 3;
            const dx = Math.cos(a) * f.r;
            const dy = Math.sin(a) * f.r;

            ctx.moveTo(x - dx, f.y - dy);
            ctx.lineTo(x + dx, f.y + dy);
          }
        } else if (layer < 2) {
          // Far flakes are a pixel or two: a square looks the same and costs less than a circle.
          ctx.rect(x - f.r, f.y - f.r, f.r * 2, f.r * 2);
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
    ctx.save();
    ctx.translate(wire.left, wire.top);

    for (const b of lights) {
      const sprite = sprites.get(b.color);

      if (!sprite) continue;
      const [x, y] = bulbAt(b);

      ctx.globalAlpha = still ? 0.85 : glow(b, time);
      ctx.drawImage(sprite, x - 11, y - 11, 22, 22);
      ctx.fillStyle = b.color;
      ctx.beginPath();
      ctx.ellipse(x, y, 2.4, 3.4, -b.angle, 0, Math.PI * 2);
      ctx.fill();
    }

    ctx.restore();
  };

  /** The wire, drawn once a size on a canvas of their own. */
  const makeStill = (scale: number): HTMLCanvasElement | null => {
    // A window with no room (hidden, or a 0 px side): nothing to keep, and a canvas with a 0 px
    // side cannot be drawn from.
    if (!wire.spans.length || canvas.width === 0 || canvas.height === 0) return null;
    const layer = document.createElement("canvas");

    layer.width = canvas.width;
    // Only the wire's band (its lowest point plus the line): each frame copies this layer, and a
    // whole-window copy was most of the frame's work.
    layer.height = Math.min(canvas.height, Math.ceil((wire.top + 3 + wire.sag + 2) * scale));
    const g = layer.getContext("2d");

    if (!g) return null;
    g.scale(scale, scale);

    // The wire: thin and dark, so the lights carry the colour; it fades in and out at each end.
    g.translate(wire.left, wire.top);
    g.globalAlpha = 0.5;
    g.lineWidth = 1.2;

    for (const [start, end] of wire.spans) {
      const fade = g.createLinearGradient(start, 0, end, 0);
      const edge = Math.min(0.45, 40 / (end - start));

      const ink = "rgb(11, 11, 11)";

      fade.addColorStop(0, withAlpha(ink, 0));
      fade.addColorStop(edge, ink);
      fade.addColorStop(1 - edge, ink);
      fade.addColorStop(1, withAlpha(ink, 0));
      g.strokeStyle = fade;
      g.beginPath();
      g.moveTo(start, wireY(start, wire.sag, wire.loop));

      for (let x = start + 4; x <= end; x += 4) g.lineTo(x, wireY(x, wire.sag, wire.loop));
      g.stroke();
    }

    return layer;
  };

  const draw = () => {
    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.clearRect(0, 0, canvas.width, canvas.height);
    if (stillLayer) ctx.drawImage(stillLayer, 0, 0);
    ctx.restore();
    drawFlakes(ctx, false);
    drawLights();

    if (far && deep) {
      far.save();
      far.setTransform(1, 0, 0, 1, 0, 0);
      far.clearRect(0, 0, deep.width, deep.height);
      far.restore();
      drawFlakes(far, true);
    }
  };

  /** Hangs the wire again where the header's parts are now. */
  const hang = () => {
    wire = hangWire(canvas, rail);
    lights = bulbs(wire.spans, wire.sag, wire.loop, wire.step, wire.hidden);
    stillLayer = makeStill(scale);
    if (still || !frame) draw();
  };

  /** Fits the snow to the canvas's size. The flakes keep their places (no jump while the window is
   *  resized). */
  const size = () => {
    const was: [number, number] = [width, height];

    width = canvas.clientWidth;
    height = canvas.clientHeight;
    scale = canvasScale(width, height, window.devicePixelRatio);
    canvas.width = Math.round(width * scale);
    canvas.height = Math.round(height * scale);
    ctx.setTransform(scale, 0, 0, scale, 0, 0);

    if (far && deep) {
      deep.width = canvas.width;
      deep.height = canvas.height;
      far.setTransform(scale, 0, 0, scale, 0, 0);
    }

    snow = getComputedStyle(canvas).color || snow;
    watchHeader();
    flakes = refit(flakes, was, [width, height], Math.min(most, flakeCount(width, height)));
    // With a canvas behind the wave, about two in five flakes fall behind it.
    if (far) for (const f of flakes) f.deep ??= Math.random() < 0.4;
    sprites = new Map(BULB_COLORS.map((c) => [c, glowSprite(c, scale)]));
    hang();
    draw();
  };

  const step = (now: number) => {
    // A long gap does not make the snow jump.
    const seconds = last ? Math.min(0.1, (now - last) / 1000) : 0;

    if (last) late = late * 0.9 + (now - last) * 0.1;
    last = now;
    pace = easePace(pace, goal, seconds);
    // The wheel turning: the snow follows it at the wave's pace and falls up to three times faster.
    const before = slide;

    slide += (shift() - slide) * (1 - Math.pow(0.92, seconds * 60));
    const rush = 1 + 2 * Math.min(1, Math.abs(shift() - slide));

    time += seconds * pace;
    swingBulbs(lights, seconds * pace);
    fall(flakes, seconds * pace * rush, width, height);
    drift(flakes, (before - slide) * DRIFT, width);
    const start = performance.now();

    draw();
    cost = cost * 0.9 + (performance.now() - start) * 0.1;
    frames++;

    // Now and then: the text's colour (a theme may change it), and whether the device keeps up.
    if (frames % 60 === 0) {
      snow = getComputedStyle(canvas).color || snow;

      if ((cost > SLOW_DRAW_MS || late > LATE_MS) && flakes.length > FEWEST_FLAKES) {
        most = Math.max(FEWEST_FLAKES, Math.round(flakes.length * 0.75));
        flakes = byLayer(flakes.slice(0, most));
        cost = 0;
        late = FRAME_MS;
      }
    }

    // Stopped: no more frames until the window has the focus again.
    if (pace === 0 && goal === 0) frame = null;
    else frame = later(step, FRAME_MS);
  };

  const run = (event?: Event) => {
    const shown = !document.hidden;

    if (event?.type === "blur") focused = false;
    if (event?.type === "focus") focused = true;
    goal = shown && focused ? 1 : 0;

    // Hidden: nothing to see, stop at once (it starts slow when it comes back).
    if (!shown) pace = 0;
    if (still || !shown || frame || (pace === 0 && goal === 0)) return;
    last = 0;
    frame = later(step, 0);
  };

  const halt = () => {
    frame?.();
    frame = null;
  };

  // The light a press lands on, and where along the wire (not one on a button or link).
  const hit = (e: MouseEvent): { b: Bulb; x: number } | undefined => {
    if (!lights.length || e.button !== 0) return undefined;
    if ((e.target as Element | null)?.closest("a, button, input, select, textarea, [role]"))
      return undefined;
    const box = canvas.getBoundingClientRect();
    const x = e.clientX - box.left - wire.left;
    const b = tapped(lights, x, e.clientY - box.top - wire.top);

    return b && { b, x };
  };

  // A click on a light along the top: it rings softly and swings.
  const tap = (e: PointerEvent) => {
    const found = hit(e);

    if (!found) return;
    const { b, x } = found;

    clink(0.6, LIGHT_PITCH[lights.indexOf(b) % LIGHT_PITCH.length] ?? 2200);
    if (still) return;
    push(b, x);
    // Stopped (the window was away): a click means it has the focus again, and the frames with it.
    focused = true;
    run();
  };

  const resized = new ResizeObserver(size);
  // The header's parts change size as fonts load or the page changes them: the wire moves with them.
  const header = new ResizeObserver(() => {
    if (width) hang();
  });
  const watchHeader = () => {
    header.disconnect();
    if (rail) return;
    const bar = document.querySelector(".site-header");

    if (bar) header.observe(bar);
    for (const part of headerParts()) header.observe(part);
  };

  resized.observe(canvas);
  // Late fonts change the header's widths after the first look.
  void document.fonts.ready.then(() => {
    if (width) hang();
  });
  document.addEventListener("visibilitychange", run);
  window.addEventListener("focus", run);
  window.addEventListener("blur", run);

  if (!rail) {
    window.addEventListener("pointerdown", tap);
    lightUnder = (e) => !!hit(e);
  }

  size();
  run();

  return () => {
    halt();
    resized.disconnect();
    header.disconnect();
    document.removeEventListener("visibilitychange", run);
    window.removeEventListener("focus", run);
    window.removeEventListener("blur", run);
    window.removeEventListener("pointerdown", tap);
    if (!rail) lightUnder = null;
  };
}
