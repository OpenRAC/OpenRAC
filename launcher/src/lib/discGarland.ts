// SPDX-License-Identifier: GPL-3.0-or-later
// The Christmas theme's lights on Android's picked disc (DiscGarland.svelte): a short string across
// the disc that turns with it, its lights on strings that hang down and swing. Each string's top
// moves with the disc (its turn, the wheel), and the light feels that as a pendulum would; lights
// that meet knock and bounce back, with a soft glass sound (baubleSound.ts).

import { clink } from "./baubleSound";
import { BULB_COLORS, glowSprite, later } from "./snow";

/** One light: where its string is tied on the disc (u, v: the disc's own frame, in radii, v down),
 *  how long the string is (px), its angle (rad, 0 straight down) and how fast that turns, and the
 *  pitch of its glass (Hz). */
export interface Hanger {
  u: number;
  v: number;
  hang: number;
  angle: number;
  speed: number;
  pitch: number;
  color: (typeof BULB_COLORS)[number];
  phase: number;
}

/** Where the wire crosses the disc (in radii above its middle) and how much it sags there. */
export const WIRE_HEIGHT = -0.42;

export const WIRE_SAG = 0.12;

/** Gravity (px/s², small, for a slow swing), air, how wide a light is and how much speed two lights
 *  keep when they knock. */
const GRAVITY = 600;
const DAMPING = 1.1;
const BULB_SIZE = 9;
const RESTITUTION = 0.45;

/** How much of the strings' real pull the lights feel (a turning disc pulls far harder than
 *  gravity), and the most. */
const FEEL = 0.3;
const MOST_PULL = 1400;

/** Where the wire is, `u` across the disc: a sag between its two ends on the rim. */
export function wireV(u: number): number {
  const end = Math.sqrt(1 - WIRE_HEIGHT * WIRE_HEIGHT);

  return WIRE_HEIGHT + WIRE_SAG * (1 - (u / end) ** 2);
}

/** `count` lights across the disc, spread evenly between the wire's ends, their strings `hang` px
 *  long give or take, so they swing out of step. */
export function garland(count: number, hang: number): Hanger[] {
  const end = Math.sqrt(1 - WIRE_HEIGHT * WIRE_HEIGHT);

  return Array.from({ length: count }, (_, i) => {
    const u = -end + (2 * end * (i + 1)) / (count + 1);
    const spread = (i * 0.618034) % 1;

    return {
      u,
      v: wireV(u),
      hang: hang * (0.7 + 0.6 * spread),
      angle: 0,
      speed: 0,
      pitch: 1900 + 900 * ((i * 0.381966) % 1),
      color: BULB_COLORS[i % BULB_COLORS.length] ?? BULB_COLORS[0],
      phase: (i * 2.39996) % (Math.PI * 2),
    };
  });
}

/** Where the point (u, v) of the disc's own frame is on screen, for a disc at (cx, cy), `r` px
 *  from its middle to its rim, turned `turn` radians. */
export function onScreen(
  u: number,
  v: number,
  cx: number,
  cy: number,
  r: number,
  turn: number,
): [number, number] {
  const c = Math.cos(turn);
  const s = Math.sin(turn);

  return [cx + r * (u * c - v * s), cy + r * (u * s + v * c)];
}

/** Swings the lights `seconds` on. `pull[i]` is how the top of light i's string speeds up (px/s²,
 *  x and y). Neighbours that meet knock; `hit` hears each knock, its strength 0 to 1. `tops` are
 *  the strings' tops now, to find which lights meet. */
export function swing(
  lights: Hanger[],
  pull: readonly (readonly [number, number])[],
  tops: readonly (readonly [number, number])[],
  seconds: number,
  hit: (strength: number, pitch: number) => void = () => undefined,
): void {
  if (!(seconds > 0)) return;
  const steps = Math.max(1, Math.ceil(seconds / 0.008));
  const dt = seconds / steps;

  for (let n = 0; n < steps; n++) {
    lights.forEach((h, i) => {
      const [ax, ay] = pull[i] ?? [0, 0];
      const px = clamp(ax * FEEL, MOST_PULL);
      const py = clamp(ay * FEEL, MOST_PULL);
      // A pendulum whose top speeds up: down is gravity less the top's rise, sideways the top's push.
      const turn =
        (-(GRAVITY + py) * Math.sin(h.angle) - px * Math.cos(h.angle)) / h.hang - DAMPING * h.speed;

      h.speed += turn * dt;
      h.angle = Math.max(-1.3, Math.min(1.3, h.angle + h.speed * dt));
    });

    for (let i = 1; i < lights.length; i++) {
      const a = lights[i - 1];
      const b = lights[i];
      const ta = tops[i - 1];
      const tb = tops[i];

      if (!a || !b || !ta || !tb) continue;
      const dx = tb[0] + b.hang * Math.sin(b.angle) - (ta[0] + a.hang * Math.sin(a.angle));
      const dy = tb[1] + b.hang * Math.cos(b.angle) - (ta[1] + a.hang * Math.cos(a.angle));
      const va = a.hang * Math.cos(a.angle) * a.speed;
      const vb = b.hang * Math.cos(b.angle) * b.speed;

      // Apart, or meeting but already moving apart.
      if (Math.hypot(dx, dy) > BULB_SIZE || (vb - va) * Math.sign(dx || 1) >= 0) continue;
      // Glass on glass: they trade most of their speed, the rest is lost in the knock.
      const mid = (va + vb) / 2;
      const back = (RESTITUTION * (vb - va)) / 2;

      a.speed = (mid + back) / (a.hang * Math.cos(a.angle));
      b.speed = (mid - back) / (b.hang * Math.cos(b.angle));
      const strength = Math.min(1, Math.abs(va - vb) / 260);

      if (strength > 0.04) hit(strength, (a.pitch + b.pitch) / 2);
    }
  }
}

function clamp(x: number, most: number): number {
  return Math.max(-most, Math.min(most, x));
}

/** How many lights hang on the disc, their strings' length (in radii) and the slowest frame step
 *  when nothing moves. */
const LIGHTS = 10;
const HANG = 0.16;
const IDLE_MS = 1000 / 30;

/** What may start the disc moving. */
const WAKERS = ["pointerdown", "pointermove", "keydown", "wheel", "gamepadconnected"] as const;

/** How far the wheel turns a disc's slot (rad) before its lights are gone: two thirds of the way
 *  to the next disc's place (30° a disc). */
const FADE_TURN = (20 * Math.PI) / 180;

/** How much of the lights shows on a disc the wheel turns `wheel` rad from the middle: all of them
 *  there, none from FADE_TURN on, eased between. */
export function settled(wheel: number): number {
  const t = Math.max(0, 1 - Math.abs(wheel) / FADE_TURN);

  return t * t * (3 - 2 * t);
}

/** An angle CSS gives in degrees ("12deg", "none"), in radians. */
function radians(css: string): number {
  const deg = Number.parseFloat(css);

  return Number.isFinite(deg) ? (deg * Math.PI) / 180 : 0;
}

/** A CSS `scale` ("0.97", "0.97 0.97", "none") as one number. */
function scaleOf(css: string): number {
  const k = Number.parseFloat(css);

  return Number.isFinite(k) && k > 0 ? k : 1;
}

/** How the disc sits on screen: its twist (the finger's turn, rad), and the turn and scale the
 *  wheel and the press give its slot and roll on top of that. */
function pose(slot: Element | null, roll: Element, twist: Element | null) {
  let turn = 0;
  let k = 1;

  if (slot) {
    const m = new DOMMatrixReadOnly(getComputedStyle(slot).transform);

    turn = Math.atan2(m.b, m.a);
    k = Math.hypot(m.a, m.b) || 1;
  }

  const style = getComputedStyle(roll);

  return {
    twist: twist ? radians(getComputedStyle(twist).rotate) : 0,
    turn: turn + radians(style.rotate),
    k: k * scaleOf(style.scale),
    wheel: turn,
  };
}

/** Starts the lights on `canvas`, which lies in the picked disc's `.roll`, so it moves with the disc
 *  exactly (the wheel's motion included); the returned function stops them. `still`: they hang
 *  straight and do not swing. */
export function startGarland(canvas: HTMLCanvasElement, still: boolean): () => void {
  const ctx = canvas.getContext("2d");
  const roll = canvas.parentElement;

  if (!ctx || !roll) return () => undefined;
  const twist = roll.querySelector(".twist");
  const slot = roll.parentElement;
  let lights: Hanger[] = [];
  let sprites = new Map<string, HTMLCanvasElement>();
  // The strings' tops on screen one and two frames ago, to tell how they speed up.
  let before: [number, number][] = [];
  let earlier: [number, number][] = [];
  let shown = 0;
  let frame: (() => void) | null = null;
  let last = 0;
  let time = 0;
  let focused = true;
  let moved = "";
  let near = 1;
  // Whether to go on after this frame: not while the window is away.
  const awake = () => focused && !document.hidden;

  const size = () => {
    const scale = Math.min(2, window.devicePixelRatio || 1);

    canvas.width = Math.round(canvas.clientWidth * scale);
    canvas.height = Math.round(canvas.clientHeight * scale);
    ctx.setTransform(scale, 0, 0, scale, 0, 0);
    sprites = new Map(BULB_COLORS.map((c) => [c, glowSprite(c, scale)]));
    lights = garland(LIGHTS, HANG * (roll.offsetWidth / 2));
  };

  /** Draws in the canvas's own frame, which the wheel turns by `turn`: the wire turns with the
   *  disc, the strings hang down on screen. */
  const draw = (c: number, r: number, spin: number, turn: number, tops: [number, number][]) => {
    ctx.clearRect(0, 0, canvas.clientWidth, canvas.clientHeight);
    const seen = shown * near;

    if (!(r > 0) || !(seen > 0)) return;
    ctx.save();
    ctx.globalAlpha = 0.75 * seen;
    // The wire: from rim to rim, sagging a little, turning with the disc.
    const end = Math.sqrt(1 - WIRE_HEIGHT * WIRE_HEIGHT);

    ctx.strokeStyle = "rgba(38, 28, 10, 0.9)";
    ctx.lineWidth = 1.4;
    ctx.beginPath();

    for (let n = 0; n <= 24; n++) {
      const u = -end + (2 * end * n) / 24;
      const [x, y] = onScreen(u, wireV(u), c, c, r, spin);

      if (n === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }

    ctx.stroke();
    // The strings in one path, then the lights.
    ctx.globalAlpha = 0.8 * seen;
    ctx.lineWidth = 0.9;
    ctx.beginPath();
    const ends = lights.map((h, i): [number, number] => {
      const [tx, ty] = tops[i] ?? [c, c];
      const a = h.angle - turn;
      const x = tx + h.hang * Math.sin(a);
      const y = ty + h.hang * Math.cos(a);

      ctx.moveTo(tx, ty);
      ctx.lineTo(x, y);

      return [x, y];
    });

    ctx.stroke();

    lights.forEach((h, i) => {
      const [x, y] = ends[i] ?? [c, c];
      const sprite = sprites.get(h.color);

      ctx.globalAlpha = (still ? 0.9 : 0.775 + 0.225 * Math.sin(time * 0.9 + h.phase)) * seen;
      if (sprite) ctx.drawImage(sprite, x - 11, y - 11, 22, 22);
      ctx.fillStyle = h.color;
      ctx.beginPath();
      ctx.ellipse(x, y, 2.6, 3.6, turn - h.angle, 0, Math.PI * 2);
      ctx.fill();
    });

    ctx.restore();
  };

  const step = (now: number) => {
    const seconds = last ? Math.min(0.1, (now - last) / 1000) : 0;
    const at = roll.getBoundingClientRect();
    const { twist: spin, turn, k, wheel } = pose(slot, roll, twist);
    const where = `${at.left},${at.top},${spin},${turn},${k}`;

    moved = where === moved ? "" : where;
    last = now;
    time += seconds;
    shown = Math.min(1, shown + seconds / 0.6);
    // As the wheel brings the disc to the middle the lights come up with it, and go as it leaves:
    // no pop when the picked disc changes.
    near = settled(wheel);
    // In the disc's own (unscaled, unturned) pixels: its middle is the canvas's.
    const r = roll.offsetWidth / 2;
    const c = canvas.clientWidth / 2;
    const tops = lights.map((h) => onScreen(h.u, h.v, c, c, r, spin));

    if (!still && seconds > 0 && r > 0) {
      // The tops as the screen sees them, turned by the wheel, in the disc's pixels about its middle.
      const cos = Math.cos(turn);
      const sin = Math.sin(turn);
      const mx = (at.left + at.width / 2) / k;
      const my = (at.top + at.height / 2) / k;
      const seen = tops.map(([x, y]): [number, number] => [
        mx + (x - c) * cos - (y - c) * sin,
        my + (x - c) * sin + (y - c) * cos,
      ]);

      if (before.length === seen.length && earlier.length === seen.length) {
        const pull = seen.map(([x, y], i): [number, number] => {
          const [x1, y1] = before[i] ?? [x, y];
          const [x2, y2] = earlier[i] ?? [x1, y1];

          return [(x - 2 * x1 + x2) / (seconds * seconds), (y - 2 * y1 + y2) / (seconds * seconds)];
        });

        swing(lights, pull, seen, seconds, clink);
      }

      earlier = before;
      before = seen;
    }

    draw(c, r, spin, turn, tops);
    // Every screen frame while the disc moves or a light swings (so they keep up with the disc);
    // else a slow beat for the twinkle, and the page sleeps between.
    const swinging = lights.some((h) => Math.abs(h.speed) > 0.01);

    frame = awake() ? later(step, moved || swinging || shown < 1 ? 0 : IDLE_MS) : null;
  };

  const run = (event?: Event) => {
    if (event?.type === "blur") focused = false;
    if (event?.type === "focus") focused = true;
    frame?.();
    last = 0;
    before = [];
    earlier = [];
    // One frame even when the window is away, so the lights are there.
    frame = later(step, 0);
  };

  // A touch, key or wheel may start the disc moving: the next screen frame then, not the slow beat.
  const wake = () => {
    if (!awake()) return;
    frame?.();
    frame = later(step, 0);
  };
  const resized = new ResizeObserver(size);

  resized.observe(canvas);
  document.addEventListener("visibilitychange", run);
  window.addEventListener("focus", run);
  window.addEventListener("blur", run);
  for (const kind of WAKERS) window.addEventListener(kind, wake, { passive: true });
  size();
  run();

  return () => {
    frame?.();
    resized.disconnect();
    document.removeEventListener("visibilitychange", run);
    window.removeEventListener("focus", run);
    window.removeEventListener("blur", run);
    for (const kind of WAKERS) window.removeEventListener(kind, wake);
  };
}
