// The motion of the update screen (UpdateScreen.svelte): its bar follows the download. Kept free of
// the page, so it can be tested.

/** VALUE moved towards GOAL over DT seconds: fast at first, then slower. RATE is how fast. The
 *  same way whatever the frame rate. */
export function follow(value: number, goal: number, dt: number, rate: number): number {
  return value + (goal - value) * (1 - Math.exp(-dt * rate));
}
