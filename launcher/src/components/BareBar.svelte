<script lang="ts">
  // The launcher's title bar alone, where its header does not show (while it starts, over the update
  // screen): the window still moves and closes.
  import { barContextMenu, barPointerDown } from "$lib/titleBar.svelte";

  import WindowControls from "./WindowControls.svelte";
</script>

<div
  class="bare-bar"
  role="presentation"
  onpointerdown={barPointerDown}
  oncontextmenu={barContextMenu}
>
  <WindowControls side="start" /><span class="fill"></span><WindowControls side="end" />
</div>

<style>
  .bare-bar {
    position: absolute;
    top: 0;
    left: 0;
    right: 0;
    z-index: 20;
    display: flex;
    align-items: center;
    height: var(--nav-top);
    padding: 0 18px;
  }

  .fill {
    flex: 1;
    align-self: stretch;
  }
</style>
