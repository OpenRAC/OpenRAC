// SPDX-License-Identifier: GPL-3.0-or-later
// The Christmas theme's lights on Android's picked disc (DiscGarland.svelte): a short string across
// the disc that turns with it, its lights on strings that hang down and swing. Each string's top
// moves with the disc (its turn, the wheel), and the light feels that as a pendulum would; lights
// that meet knock and bounce back, with a soft glass sound (baubleSound.ts).

import { clink } from "./baubleSound";
import { BULB_COLORS, glowSprite } from "./snow";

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

/** How many lights hang on the disc, their strings' length (in radii) and the slowest frame step. */
const LIGHTS = 10;
const HANG = 0.16;
const FRAME_MS = 1000 / 30;

/** The disc's turn now (rad), as its twist shows it on screen (its easing included). */
function turnOf(twist: Element | null): number {
  const rotate = twist ? getComputedStyle(twist).rotate : "none";
  const deg = Number.parseFloat(rotate);

  return Number.isFinite(deg) ? (deg * Math.PI) / 180 : 0;
}

/** Starts the lights on `canvas`, over the wheel of discs in `stage`; the returned function stops
 *  them. `still`: they hang straight and do not swing. */
export function startGarland(
  canvas: HTMLCanvasElement,
  stage: HTMLElement,
  still: boolean,
): () => void {
  const ctx = canvas.getContext("2d");

  if (!ctx) return () => undefined;
  let lights: Hanger[] = [];
  let sprites = new Map<string, HTMLCanvasElement>();
  let disc: Element | null = null;
  // The strings' tops one and two frames ago, to tell how they speed up.
  let before: [number, number][] = [];
  let earlier: [number, number][] = [];
  let shown = 0;
  let frame = 0;
  let last = 0;
  let time = 0;
  let focused = true;

  const size = () => {
    const scale = Math.min(2, window.devicePixelRatio || 1);

    canvas.width = Math.round(canvas.clientWidth * scale);
    canvas.height = Math.round(canvas.clientHeight * scale);
    ctx.setTransform(scale, 0, 0, scale, 0, 0);
    sprites = new Map(BULB_COLORS.map((c) => [c, glowSprite(c, scale)]));
  };

  const draw = (cx: number, cy: number, r: number, turn: number, tops: [number, number][]) => {
    ctx.clearRect(0, 0, canvas.clientWidth, canvas.clientHeight);
    ctx.save();
    ctx.globalAlpha = 0.75 * shown;
    // The wire: from rim to rim, sagging a little, turning with the disc.
    const end = Math.sqrt(1 - WIRE_HEIGHT * WIRE_HEIGHT);

    ctx.strokeStyle = "rgba(38, 28, 10, 0.9)";
    ctx.lineWidth = 1.4;
    ctx.beginPath();

    for (let k = 0; k <= 24; k++) {
      const u = -end + (2 * end * k) / 24;
      const [x, y] = onScreen(u, wireV(u), cx, cy, r, turn);

      if (k === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }

    ctx.stroke();

    lights.forEach((h, i) => {
      const [tx, ty] = tops[i] ?? [0, 0];
      const x = tx + h.hang * Math.sin(h.angle);
      const y = ty + h.hang * Math.cos(h.angle);
      const sprite = sprites.get(h.color);

      ctx.globalAlpha = 0.8 * shown;
      ctx.lineWidth = 0.9;
      ctx.beginPath();
      ctx.moveTo(tx, ty);
      ctx.lineTo(x, y);
      ctx.stroke();
      ctx.globalAlpha = (still ? 0.9 : 0.775 + 0.225 * Math.sin(time * 0.9 + h.phase)) * shown;
      if (sprite) ctx.drawImage(sprite, x - 11, y - 11, 22, 22);
      ctx.fillStyle = h.color;
      ctx.beginPath();
      ctx.ellipse(x, y, 2.6, 3.6, -h.angle, 0, Math.PI * 2);
      ctx.fill();
    });

    ctx.restore();
  };

  const step = (now: number) => {
    frame = requestAnimationFrame(step);

    if (last && now - last < FRAME_MS) return;
    const seconds = last ? Math.min(0.1, (now - last) / 1000) : 0;

    last = now;
    time += seconds;
    const slot = stage.querySelector(".slot.on:not(.away)");
    const roll = slot?.querySelector(".roll");

    if (!slot || !roll) {
      ctx.clearRect(0, 0, canvas.clientWidth, canvas.clientHeight);
      disc = null;

      return;
    }

    const box = canvas.getBoundingClientRect();
    const at = roll.getBoundingClientRect();
    const r = at.width / 2;
    const cx = at.left - box.left + r;
    const cy = at.top - box.top + at.height / 2;
    const turn = turnOf(slot.querySelector(".twist"));

    // Another disc: new lights on it, faded in, with nothing to swing them yet.
    if (slot !== disc || lights.length === 0) {
      disc = slot;
      lights = garland(LIGHTS, HANG * r);
      before = [];
      earlier = [];
      shown = 0;
    }

    shown = Math.min(1, shown + seconds / 0.3);
    const tops = lights.map((h) => onScreen(h.u, h.v, cx, cy, r, turn));

    if (!still && seconds > 0 && before.length && earlier.length) {
      const pull = tops.map(([x, y], i): [number, number] => {
        const [x1, y1] = before[i] ?? [x, y];
        const [x2, y2] = earlier[i] ?? [x1, y1];

        return [(x - 2 * x1 + x2) / (seconds * seconds), (y - 2 * y1 + y2) / (seconds * seconds)];
      });

      swing(lights, pull, tops, seconds, clink);
    }

    earlier = before;
    before = tops;
    draw(cx, cy, r, turn, tops);
  };

  const run = (event?: Event) => {
    if (event?.type === "blur") focused = false;
    if (event?.type === "focus") focused = true;
    cancelAnimationFrame(frame);
    last = 0;
    before = [];
    earlier = [];
    // One frame even when not running, so the lights are there.
    frame = requestAnimationFrame((now) => {
      step(now);
      if (!focused || document.hidden) cancelAnimationFrame(frame);
    });
  };

  const resized = new ResizeObserver(size);

  resized.observe(canvas);
  document.addEventListener("visibilitychange", run);
  window.addEventListener("focus", run);
  window.addEventListener("blur", run);
  size();
  run();

  return () => {
    cancelAnimationFrame(frame);
    resized.disconnect();
    document.removeEventListener("visibilitychange", run);
    window.removeEventListener("focus", run);
    window.removeEventListener("blur", run);
  };
}
