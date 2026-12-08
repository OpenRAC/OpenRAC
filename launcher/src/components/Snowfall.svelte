<script lang="ts">
  // The Christmas theme (Settings, General): snow, lights and a snow bank behind the pages
  // ($lib/snow). still: the system asks for less motion, so it is drawn once and stands still.
  import { untrack } from "svelte";

  import { onAndroid } from "$lib/api";
  import { startSnow } from "$lib/snow";

  let {
    still = false,
    shift = 0,
    twist = 0,
  }: { still?: boolean; shift?: number; twist?: number } = $props();

  let canvas: HTMLCanvasElement;
  let deep: HTMLCanvasElement | undefined = $state();

  // On Android the lights hang on strings beside the rail and swing (and knock) as the disc and
  // the wheel turn, and some snow falls behind the wave, for depth (user decisions). `shift` and
  // `twist` are read each frame, so a turn does not restart it.
  $effect(() =>
    startSnow(canvas, {
      still,
      rail: onAndroid,
      shift: () => untrack(() => shift),
      twist: () => untrack(() => twist),
      deep,
    }),
  );
</script>

{#if onAndroid}<canvas bind:this={deep} class="snow deep" aria-hidden="true"></canvas>{/if}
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
    /* The snow is the text's off-white. */
    color: var(--text);
  }

  /* Under Android's wave (z-index -1 too, earlier in the shell). */
  .deep {
    z-index: -2;
  }
</style>
