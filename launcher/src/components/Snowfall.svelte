<script lang="ts">
  // The Christmas theme (Settings, General): white snow over the pages, and lights and a snow bank
  // behind them ($lib/snow). still: the system asks for less motion, so it is drawn once and stands
  // still.
  import { startSnow } from "$lib/snow";

  let { still = false }: { still?: boolean } = $props();

  let back: HTMLCanvasElement;
  let front: HTMLCanvasElement;

  $effect(() => startSnow(back, front, still));
</script>

<canvas bind:this={back} class="back" aria-hidden="true"></canvas>
<canvas bind:this={front} class="front" aria-hidden="true"></canvas>

<style>
  /* Both fill the window and never take a click. */
  canvas {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    pointer-events: none;
    color: var(--xmas-snow);
  }

  /* The lights and the bank: under the pages, over the window's ground and Games' wave. */
  .back {
    z-index: -1;
  }

  /* The snow: over the pages and the header, under dialogs, toasts and the game's screens. */
  .front {
    z-index: 30;
  }
</style>
