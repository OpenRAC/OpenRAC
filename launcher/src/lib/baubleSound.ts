// SPDX-License-Identifier: GPL-3.0-or-later
// The Christmas theme's lights knocking together (snow.ts, Android's disc wheel): a small glass
// bauble's "tink", made on the spot (no files). A glass shell rings at a few inharmonic partials
// that die away fast, the high ones first. Soft on purpose: the hardest knock stays quiet, and a
// limiter keeps a flurry of knocks from adding up.

/** Each partial: its pitch over the bauble's own, its level and how long it rings (s). */
const PARTIALS = [
  [1, 1, 0.45],
  [2.32, 0.35, 0.22],
  [4.25, 0.12, 0.1],
] as const;

/** The loudest knock's level, and the fewest milliseconds between two knocks heard. */
const LOUDEST = 0.05;
const SPACING_MS = 35;

let audio: AudioContext | null = null;
let out: GainNode | null = null;
let lastAt = 0;
let waiting = false;

/** The sound's way out: a gentle limiter, then the speakers. Made on the first knock. */
function output(): { audio: AudioContext; out: GainNode } | null {
  if (typeof AudioContext === "undefined") return null;
  audio ??= new AudioContext();

  if (!out) {
    const limit = audio.createDynamicsCompressor();

    limit.threshold.value = -30;
    limit.ratio.value = 6;
    limit.connect(audio.destination);
    out = audio.createGain();
    out.connect(limit);
  }

  return { audio, out };
}

/** One knock of `strength` (0 to 1) at `pitch` Hz. */
export function clink(strength: number, pitch: number): void {
  const now = performance.now();

  if (now - lastAt < SPACING_MS) return;
  lastAt = now;
  const sound = output();

  if (!sound) return;

  // Not started yet: this one knock rings once the sound starts (a click starts it, at once),
  // never more, or knocks would pile up and all ring at once.
  if (sound.audio.state !== "running") {
    if (waiting) return;
    waiting = true;
    void sound.audio.resume().then(() => {
      waiting = false;
      // Late (the sound started long after): the knock is over, let it go.
      if (performance.now() - now < 300) ring(sound.audio, sound.out, strength, pitch);
    });

    return;
  }

  ring(sound.audio, sound.out, strength, pitch);
}

/** Rings one knock now. */
function ring(audio: AudioContext, out: GainNode, strength: number, pitch: number): void {
  const at = audio.currentTime;
  // Louder with a harder knock, but gently (a square root, not a straight line).
  const peak = LOUDEST * Math.sqrt(Math.max(0, Math.min(1, strength)));
  // A small random detune: no two knocks quite the same.
  const tune = pitch * (1 + (Math.random() - 0.5) * 0.03);

  for (const [ratio, level, rings] of PARTIALS) {
    const tone = audio.createOscillator();
    const shape = audio.createGain();
    const end = at + rings * (0.7 + 0.3 * strength);

    tone.frequency.value = tune * ratio;
    shape.gain.setValueAtTime(0, at);
    shape.gain.linearRampToValueAtTime(peak * level, at + 0.002);
    shape.gain.exponentialRampToValueAtTime(0.0001, end);
    tone.connect(shape).connect(out);
    tone.start(at);
    tone.stop(end + 0.02);
  }
}
