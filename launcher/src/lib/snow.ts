// The Christmas theme's snow (Snowfall.svelte): many small, faint flakes that fall slowly behind
// the pages. One canvas, three depth layers, one fill per layer and frame, at most 30 frames a
// second, and nothing drawn while the window is hidden. With reduced motion the snow stands still.

/** A depth layer's index in LAYERS. */
export type Layer = 0 | 1 | 2;

/** One flake: where it is, its size and how it sways. */
export interface Flake {
  x: number;
  y: number;
  r: number;
  layer: Layer;
  phase: number;
}

/** The depth layers, far to near: far flakes are smaller, fainter and slower. */
export const LAYERS = [
  { size: [0.6, 1.1], alpha: 0.3, fall: 9, sway: 5 },
  { size: [1.0, 1.6], alpha: 0.45, fall: 15, sway: 9 },
  { size: [1.5, 2.2], alpha: 0.6, fall: 22, sway: 14 },
] as const;

/** Window area (CSS pixels) for each flake, and the most flakes there are. */
const AREA_PER_FLAKE = 4500;
const MOST_FLAKES = 400;

/** The slowest frame step: 30 frames a second is smooth enough for slow snow and saves battery. */
const FRAME_MS = 1000 / 30;

/** How many flakes a window of `width` by `height` CSS pixels gets. */
export function flakeCount(width: number, height: number): number {
  return Math.min(MOST_FLAKES, Math.round((width * height) / AREA_PER_FLAKE));
}

/** `count` flakes spread over the window, more of them far away. */
export function makeFlakes(
  count: number,
  width: number,
  height: number,
  random: () => number = Math.random,
): Flake[] {
  return Array.from({ length: count }, () => {
    const layer: Layer = random() < 0.5 ? 0 : random() < 0.65 ? 1 : 2;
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

/** Starts the snow on `canvas`; the returned function stops it. */
export function startSnow(canvas: HTMLCanvasElement, still: boolean): () => void {
  const ctx = canvas.getContext("2d");

  // No 2D canvas here: no snow, and nothing to stop.
  if (!ctx) return () => undefined;

  let width = 0;
  let height = 0;
  let flakes: Flake[] = [];
  let frame = 0;
  let last = 0;
  let time = 0;

  const draw = () => {
    ctx.clearRect(0, 0, width, height);

    for (const [layer, { alpha }] of LAYERS.entries()) {
      ctx.globalAlpha = alpha;
      ctx.beginPath();

      for (const f of flakes) {
        if (f.layer !== layer) continue;
        const x = swayed(f, time);

        ctx.moveTo(x + f.r, f.y);
        ctx.arc(x, f.y, f.r, 0, Math.PI * 2);
      }

      ctx.fill();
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
    ctx.fillStyle = getComputedStyle(canvas).color;
    flakes = makeFlakes(flakeCount(width, height), width, height);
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
