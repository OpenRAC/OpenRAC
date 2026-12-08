// The Christmas theme (Snowfall.svelte): snow falling behind the pages and a string of lights
// along the top. On Android the lights hang on strings and swing as the discs turn, knocking softly
// (baubleSound.ts). One canvas, one fill per snow layer and frame, at most 30 frames a second. When
// the window loses focus the snow slows to a stop, and nothing is drawn until it comes back. With
// reduced motion the snow stands still and the lights do not twinkle.

import { clink } from "./baubleSound";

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

/** Window area (CSS pixels) for each flake, and the most flakes there are. */
const AREA_PER_FLAKE = 2600;
const MOST_FLAKES = 700;

/** The slowest frame step: 30 frames a second is smooth enough for slow snow and saves battery. */
const FRAME_MS = 1000 / 30;

/** The lights: three soft golds, the launcher's own, so they glow without glare. */
export const BULB_COLORS = ["#e8b54a", "#f0c870", "#d9a03a"] as const;

/** The wire hangs in loops this wide (CSS pixels) and this deep, a bulb every BULB_STEP along it. */
const LOOP = 220;
const SAG = 16;
const BULB_STEP = 36;

/** The shortest free stretch of wire that gets lights, and how far they keep from what they avoid. */
const MIN_SPAN = 80;
const CLEAR = 12;

/** The hanging lights: gravity (px/s², small, for a slow swing), air, how wide a light is and how
 *  much of their speed two lights keep when they knock. */
const GRAVITY = 600;
const DAMPING = 0.9;
const BULB_SIZE = 8;
const RESTITUTION = 0.45;
/** How the disc and the wheel push the lights' wire (px/s² per degree/s, per degree/s², per
 *  disc/s²), how much a turning disc shakes it (px/s² per degree/s), and the most they push. */
const TWIST_LEAN = 0.6;
const TWIST_SWING = 0.25;
const TWIST_SHAKE = 2;
const WHEEL_SWING = 6;
const MOST_PUSH = 700;

/** How far (CSS pixels) the nearest snow drifts for one disc of the wheel. */
const DRIFT = 90;

/** How fast the snow eases to a stop and back (seconds: about a third of the way left). */
const PACE_EASE = 0.35;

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
export function wireY(x: number, sag = SAG, loop = LOOP): number {
  const t = (x % loop) / loop;

  return 3 + sag * 4 * t * (1 - t);
}

/** One light on the wire. */
export interface Bulb {
  /** Where it hangs from the wire (a swinging light), or where it is (a still one). */
  x: number;
  y: number;
  color: (typeof BULB_COLORS)[number];
  phase: number;
  /** A swinging light: its string's length (0: still), its angle (rad, 0 straight down), how fast
   *  that turns (rad/s) and the pitch of its glass when it knocks on another (Hz). */
  hang: number;
  angle: number;
  speed: number;
  pitch: number;
}

/** The lights in the free `spans` of the wire, evenly spread, the colours in turn. */
export function bulbs(
  spans: readonly Span[],
  sag = SAG,
  loop = LOOP,
  step = BULB_STEP,
  hang = 0,
): Bulb[] {
  const out: Bulb[] = [];
  let i = 0;

  for (const [start, end] of spans) {
    // Spread evenly, about `step` apart: the same margin at both ends of the span.
    const count = Math.max(1, Math.round((end - start) / step));
    const gap = (end - start) / count;

    for (let k = 0, x = start + gap / 2; k < count; k++, i++, x += gap) {
      // Strings of a few lengths, so the lights swing out of step and knock now and then.
      const spread = (i * 0.618034) % 1;

      out.push({
        x,
        y: wireY(x, sag, loop) + (hang ? 0 : 5),
        color: BULB_COLORS[i % BULB_COLORS.length] ?? BULB_COLORS[0],
        phase: (i * 2.39996) % (Math.PI * 2),
        hang: hang ? hang * (0.6 + 0.8 * spread) : 0,
        angle: 0,
        speed: 0,
        pitch: 1900 + 900 * ((i * 0.381966) % 1),
      });
    }
  }

  return out;
}

/** The free stretches of a wire `length` long once the `taken` ones are left out; short ones are
 *  dropped, too small for a light. */
export function freeSpans(length: number, taken: readonly Span[]): Span[] {
  const out: Span[] = [];
  let at = 0;

  for (const [start, end] of [...taken].sort((a, b) => a[0] - b[0])) {
    if (start - at >= MIN_SPAN) out.push([at, start]);
    at = Math.max(at, end);
  }

  if (length - at >= MIN_SPAN) out.push([at, length]);

  return out;
}

/** Moves the flakes `dx` CSS pixels sideways, the far ones less, wrapping round the window. */
export function drift(flakes: Flake[], dx: number, width: number): void {
  if (dx === 0) return;

  for (const f of flakes) {
    f.x = (((f.x + dx * (0.4 + 0.2 * f.layer)) % width) + width) % width;
  }
}

/** Swings the hanging lights `seconds` on, their wire pushed sideways at `push` px/s² and shaken
 *  at up to `shake` px/s² (each light its own way, as a wire that trembles). Neighbours that meet
 *  knock and bounce back; `hit` hears each knock, its strength 0 to 1. */
export function swing(
  lights: Bulb[],
  push: number,
  seconds: number,
  hit: (strength: number, pitch: number) => void = () => undefined,
  shake = 0,
  random: () => number = Math.random,
): void {
  const steps = Math.max(1, Math.ceil(seconds / 0.008));
  const dt = seconds / steps;

  for (let n = 0; n < steps; n++) {
    for (const b of lights) {
      if (!b.hang) continue;
      // A pendulum: its weight back down, the push and a little air.
      const side = push + (shake ? (random() * 2 - 1) * shake : 0);
      const turn =
        (-GRAVITY * Math.sin(b.angle) - side * Math.cos(b.angle)) / b.hang - DAMPING * b.speed;

      b.speed += turn * dt;
      b.angle = Math.max(-1.2, Math.min(1.2, b.angle + b.speed * dt));
    }

    for (let i = 1; i < lights.length; i++) {
      const a = lights[i - 1];
      const b = lights[i];

      if (!a?.hang || !b?.hang) continue;
      const gap = b.x + b.hang * Math.sin(b.angle) - (a.x + a.hang * Math.sin(a.angle));
      const va = a.hang * Math.cos(a.angle) * a.speed;
      const vb = b.hang * Math.cos(b.angle) * b.speed;

      // Apart, or meeting but already moving apart.
      if (gap > BULB_SIZE || vb - va >= 0) continue;
      // Glass on glass: they trade most of their speed, the rest is lost in the knock.
      const mid = (va + vb) / 2;
      const back = (RESTITUTION * (vb - va)) / 2;

      a.speed = (mid + back) / (a.hang * Math.cos(a.angle));
      b.speed = (mid - back) / (b.hang * Math.cos(b.angle));
      const strength = Math.min(1, (va - vb) / 260);

      if (strength > 0.04) hit(strength, (a.pitch + b.pitch) / 2);
    }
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

/** Where the wire hangs: its free stretches along x, how far down it starts, how deep and how
 *  wide its loops are and how far apart the lights. */
interface Wire {
  spans: Span[];
  /** The lights' strings (px): 0, they sit on the wire; more, they swing. */
  hang: number;
  left: number;
  top: number;
  /** Light on the rail's dark ground, dark over the header's. */
  light: boolean;
  sag: number;
  loop: number;
  step: number;
}

const NO_WIRE: Wire = {
  spans: [],
  hang: 0,
  left: 0,
  top: 0,
  light: false,
  sag: SAG,
  loop: LOOP,
  step: BULB_STEP,
};

/** Along the top, the wire leaves out the header's logo, tabs and buttons, so that no light hangs
 *  behind them. On Android it runs beside the rail, its lights on strings. */
function hangWire(canvas: HTMLCanvasElement, rail: boolean): Wire {
  const box = canvas.getBoundingClientRect();
  const parts = [...document.querySelectorAll(".site-header :is(.brand, a, button, .end > *)")]
    .map((part) => part.getBoundingClientRect())
    .filter((at) => at.width > 0);

  // Android: along the top of the page beside the rail, the lights on strings, swinging as the
  // discs turn.
  if (rail) {
    const side = Math.max(
      0,
      ...parts.filter((at) => at.left - box.left < 200).map((at) => at.right),
    );

    return {
      ...NO_WIRE,
      spans: freeSpans(canvas.clientWidth, [[0, side - box.left + CLEAR]]),
      light: true,
      step: 18,
      hang: 16,
    };
  }

  const taken = parts
    .filter((at) => at.top - box.top < 80)
    .map((at): Span => [at.left - box.left - CLEAR, at.right - box.left + CLEAR]);

  return { ...NO_WIRE, spans: freeSpans(canvas.clientWidth, taken) };
}

/** How the snow runs. `still`: drawn once, no motion. `rail`: Android's rail holds the lights.
 *  `shift`: where Android's wheel of discs is. `deep`: a canvas behind the wave for some flakes. */
export interface SnowOptions {
  still?: boolean;
  rail?: boolean;
  shift?: () => number;
  /** How far the picked disc has been turned by a finger (degrees). */
  twist?: () => number;
  deep?: HTMLCanvasElement;
}

/** Starts the theme on `canvas`; the returned function stops it. `rail`: the lights hang in a short
 *  swag under Android's rail instead of along the top. `shift`: where Android's wheel of discs is
 *  (in discs); as it turns the snow drifts with it and falls faster, as the wave behind does. */
export function startSnow(
  canvas: HTMLCanvasElement,
  { still = false, rail = false, shift = () => 0, twist = () => 0, deep }: SnowOptions = {},
): () => void {
  const ctx = canvas.getContext("2d");
  const far = deep?.getContext("2d") ?? null;

  // No 2D canvas here: no snow, and nothing to stop.
  if (!ctx) return () => undefined;

  let width = 0;
  let height = 0;
  let wire = NO_WIRE;
  let wireInk = "rgb(11, 11, 11)";
  // The disc's turn (Android's Games, `twist`, degrees) as the lights feel it: smoothed, so a let-go
  // that jumps to a whole turn swings them as the disc's own easing does.
  let twistSeen = twist();
  let twistGoal = 0;
  let twistNow = 0;
  let twistSpeed = 0;
  let wheelSpeed = 0;
  // Where the snow is behind the wheel of discs: it follows `shift` as the wave does.
  let slide = shift();
  let snow = "rgb(243, 236, 224)";
  let flakes: Flake[] = [];
  let lights: Bulb[] = [];
  let sprites = new Map<string, HTMLCanvasElement>();
  // What stays the same between frames, made once a size: the bank and the wire.
  let stillLayer: HTMLCanvasElement | null = null;
  let frame = 0;
  let last = 0;
  let time = 0;
  // 1 while the window has the focus; eases to 0 when it loses it, and the drawing stops.
  let pace = 1;
  let goal = 1;
  let focused = true;

  const drawFlakes = (ctx: CanvasRenderingContext2D, deepOnes: boolean) => {
    ctx.fillStyle = snow;
    ctx.strokeStyle = snow;
    ctx.lineWidth = 0.8;
    ctx.lineCap = "round";

    for (const [layer, { alpha }] of LAYERS.entries()) {
      ctx.globalAlpha = alpha;
      ctx.beginPath();

      for (const f of flakes) {
        if (f.layer !== layer || Boolean(f.deep) !== deepOnes) continue;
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
      // A swinging light hangs at the end of its string.
      const x = b.x + b.hang * Math.sin(b.angle);
      const y = b.y + b.hang * Math.cos(b.angle);

      if (b.hang) {
        ctx.globalAlpha = 0.5;
        ctx.strokeStyle = wireInk;
        ctx.lineWidth = 0.8;
        ctx.beginPath();
        ctx.moveTo(b.x, b.y);
        ctx.lineTo(x, y);
        ctx.stroke();
      }

      ctx.globalAlpha = still ? 0.85 : glow(b, time);
      ctx.drawImage(sprite, x - 11, y - 11, 22, 22);
      ctx.fillStyle = b.color;
      ctx.beginPath();
      ctx.ellipse(x, y, 2.4, 3.4, -b.angle, 0, Math.PI * 2);
      ctx.fill();
    }

    ctx.restore();
  };

  /** The bank and the wire, drawn once a size on a canvas of their own. */
  const makeStill = (scale: number): HTMLCanvasElement | null => {
    wireInk = wire.light ? withAlpha(snow, 0.45) : "rgb(11, 11, 11)";
    const layer = document.createElement("canvas");

    layer.width = canvas.width;
    layer.height = canvas.height;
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

      const ink = wireInk;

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

  const size = () => {
    // Sharp on high-density screens, but no more than twice the CSS pixels.
    const scale = Math.min(2, window.devicePixelRatio || 1);

    width = canvas.clientWidth;
    height = canvas.clientHeight;
    canvas.width = Math.round(width * scale);
    canvas.height = Math.round(height * scale);
    ctx.setTransform(scale, 0, 0, scale, 0, 0);

    if (far && deep) {
      deep.width = canvas.width;
      deep.height = canvas.height;
      far.setTransform(scale, 0, 0, scale, 0, 0);
    }

    snow = getComputedStyle(canvas).color || snow;
    flakes = makeFlakes(flakeCount(width, height), width, height);
    // With a canvas behind the wave, about two in five flakes fall behind it.
    if (far) for (const f of flakes) f.deep = Math.random() < 0.4;
    wire = hangWire(canvas, rail);
    lights = bulbs(wire.spans, wire.sag, wire.loop, wire.step, wire.hang);
    sprites = new Map(BULB_COLORS.map((c) => [c, glowSprite(c, scale)]));
    stillLayer = makeStill(scale);
    draw();
  };

  /** The lights on strings feel the disc turn (its speed leans them, a change of speed swings them)
   *  and the wheel start and stop. Whole turns (the disc set back to 0) are no turn. */
  const swingLights = (seconds: number, wheel: number) => {
    const seen = twist();

    twistGoal += ((((seen - twistSeen) % 360) + 540) % 360) - 180;
    twistSeen = seen;
    const before = twistNow;

    twistNow += (twistGoal - twistNow) * (1 - Math.exp(-seconds / 0.12));
    const speed = (twistNow - before) / seconds;
    const push =
      TWIST_LEAN * speed +
      TWIST_SWING * ((speed - twistSpeed) / seconds) +
      WHEEL_SWING * ((wheel - wheelSpeed) / seconds);

    twistSpeed = speed;
    wheelSpeed = wheel;
    const shake = Math.min(MOST_PUSH * 2, TWIST_SHAKE * Math.abs(speed));

    swing(lights, Math.max(-MOST_PUSH, Math.min(MOST_PUSH, push)), seconds, clink, shake);
  };

  const step = (now: number) => {
    // A long gap does not make the snow jump.
    const seconds = last ? Math.min(0.1, (now - last) / 1000) : 0;

    if (last && now - last < FRAME_MS) {
      frame = requestAnimationFrame(step);

      return;
    }

    last = now;
    pace = easePace(pace, goal, seconds);
    // The wheel turning: the snow follows it at the wave's pace and falls up to three times faster.
    const before = slide;

    slide += (shift() - slide) * (1 - Math.pow(0.92, seconds * 60));
    const rush = 1 + 2 * Math.min(1, Math.abs(shift() - slide));

    time += seconds * pace;
    fall(flakes, seconds * pace * rush, width, height);
    drift(flakes, (before - slide) * DRIFT, width);
    if (wire.hang && seconds > 0) swingLights(seconds * pace, (slide - before) / seconds);
    draw();

    // Stopped: no more frames until the window has the focus again.
    if (pace === 0 && goal === 0) frame = 0;
    else frame = requestAnimationFrame(step);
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
    frame = requestAnimationFrame(step);
  };

  const halt = () => {
    cancelAnimationFrame(frame);
    frame = 0;
  };

  const resized = new ResizeObserver(size);

  resized.observe(canvas);
  document.addEventListener("visibilitychange", run);
  window.addEventListener("focus", run);
  window.addEventListener("blur", run);
  size();
  run();

  return () => {
    halt();
    resized.disconnect();
    document.removeEventListener("visibilitychange", run);
    window.removeEventListener("focus", run);
    window.removeEventListener("blur", run);
  };
}
