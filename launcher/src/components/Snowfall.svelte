<script lang="ts">
  // The Christmas theme's snow (Settings, General): gentle flakes behind the pages ($lib/snow).
  // still: the system asks for less motion, so the snow is drawn once and stands still.
  import { startSnow } from "$lib/snow";

  let { still = false }: { still?: boolean } = $props();

  let canvas: HTMLCanvasElement;

  $effect(() => startSnow(canvas, still));
</script>

<canvas bind:this={canvas} class="snow" aria-hidden="true"></canvas>

<style>
  /* Under the pages, over the window's ground and Games' wave; never takes a click. */
  .snow {
    position: absolute;
    inset: 0;
    z-index: -1;
    width: 100%;
    height: 100%;
    pointer-events: none;
    color: var(--text);
  }
</style>
