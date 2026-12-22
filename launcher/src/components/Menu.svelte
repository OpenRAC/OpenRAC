<script lang="ts" module>
  export interface MenuItem {
    label: string;
    icon: IconName;
    run: () => void;
    /** Removes or deletes something: set apart, in the error colour. */
    danger?: boolean;
    /** One of a set of choices (the region chip): ticked when it is the one in use. */
    checked?: boolean;
    /** Starts a group of its own under this small heading (the renderer chip's GPU driver). */
    heading?: string;
  }
</script>

<script lang="ts">
  // A button that opens a short list of secondary actions, below it and aligned
  // to its right edge (above it when there is no room below). The list is a
  // popover, in the browser's top layer, so no box it sits in can cut it off.
  // Closes on a choice, a click elsewhere, Escape, or when the page moves. From the keyboard, as
  // a menu is: its first item takes the focus, the arrows, Home and End move in it, and Escape or
  // Tab goes back to the button.
  import Icon, { type IconName } from "./Icon.svelte";

  let {
    items,
    label = "More actions",
    text,
    icon,
    compact = false,
    chip = false,
    disabled = false,
    align = "end",
    dense = false,
  }: {
    items: MenuItem[];
    label?: string;
    /** A button with words (and an icon) in place of the three dots: Import, say. */
    text?: string;
    icon?: IconName;
    /** The words button as tall as the small buttons beside it (the Saves panel's), not the dots. */
    compact?: boolean;
    /** The words as a small chip with a caret (the region chip over a game's name). */
    chip?: boolean;
    disabled?: boolean;
    /** The list's edge lined up with the button's: its right (end) or its left (start). */
    align?: "start" | "end";
    /** Lower rows, for a longer list of choices (the renderer chip's, with its GPU drivers). */
    dense?: boolean;
  } = $props();

  let open = $state(false);
  let root = $state<HTMLElement | null>(null);
  let list = $state<HTMLElement | null>(null);
  let trigger = $state<HTMLElement | null>(null);
  let anchorLeft = 0;
  let anchorTop = 0;

  /** Puts the list by the button, inside the window. */
  function place() {
    if (!root || !list) return;
    const at = root.getBoundingClientRect();

    anchorLeft = at.left;
    anchorTop = at.top;
    const gap = 8;
    const below = at.bottom + gap + list.offsetHeight <= window.innerHeight - gap;
    const top = below ? at.bottom + gap : Math.max(gap, at.top - gap - list.offsetHeight);
    const left = Math.min(
      Math.max(gap, align === "start" ? at.left : at.right - list.offsetWidth),
      window.innerWidth - list.offsetWidth - gap,
    );

    list.style.top = `${top}px`;
    list.style.left = `${left}px`;
  }

  $effect(() => {
    if (!list) return;
    list.showPopover();
    place();
    // Focusing the popover must not scroll the page and trigger moved() below.
    list.querySelector<HTMLElement>('[role^="menuitem"]')?.focus({ preventScroll: true });
  });
  const plain = $derived(items.filter((i) => !i.danger));
  const danger = $derived(items.filter((i) => i.danger));

  $effect(() => {
    if (!open) return;

    const outside = (e: MouseEvent) => {
      if (root && !root.contains(e.target as Node)) open = false;
    };
    const key = (e: KeyboardEvent) => {
      if (e.key === "Escape" || e.key === "Tab") {
        if (e.key === "Escape") e.preventDefault();
        open = false;
        trigger?.focus();
      }
    };
    const resized = () => (open = false);
    const moved = () => {
      // A scroll queued before opening can arrive after this listener is attached.
      // Dismiss only if the trigger actually moved since the menu was placed.
      const at = root?.getBoundingClientRect();

      if (at?.left !== anchorLeft || at.top !== anchorTop) open = false;
    };

    window.addEventListener("mousedown", outside);
    window.addEventListener("keydown", key);
    window.addEventListener("resize", resized);
    // Capturing: the page scrolls inside <main> or SideFrame's column, and scroll does not bubble.
    window.addEventListener("scroll", moved, true);

    return () => {
      window.removeEventListener("mousedown", outside);
      window.removeEventListener("keydown", key);
      window.removeEventListener("resize", resized);
      window.removeEventListener("scroll", moved, true);
    };
  });

  /** Up, Down, Home and End in the list, round from one end to the other. */
  function move(e: KeyboardEvent) {
    const all = [...(list?.querySelectorAll<HTMLElement>('[role^="menuitem"]') ?? [])];
    const at = all.indexOf(document.activeElement as HTMLElement);
    const to =
      e.key === "ArrowDown"
        ? (at + 1) % all.length
        : e.key === "ArrowUp"
          ? (at - 1 + all.length) % all.length
          : e.key === "Home"
            ? 0
            : e.key === "End"
              ? all.length - 1
              : null;

    if (to === null) return;
    e.preventDefault();
    all[to]?.focus();
  }

  function choose(item: MenuItem) {
    open = false;
    // The list goes away with the focus in it: back to its button, before the item moves it on.
    trigger?.focus();
    item.run();
  }
</script>

<div class="menu" bind:this={root}>
  {#if text}
    <button
      class={["small words", { compact, chip }]}
      bind:this={trigger}
      aria-haspopup="menu"
      aria-expanded={open}
      aria-label={chip ? label : undefined}
      {disabled}
      onclick={() => (open = !open)}
    >
      {#if icon}<Icon name={icon} size={14} />{/if}<span class="label">{text}</span>{#if chip}<Icon
          name="down"
          size={14}
        />{/if}
    </button>
  {:else}
    <button
      class="trigger"
      bind:this={trigger}
      aria-label={label}
      title={label}
      aria-haspopup="menu"
      aria-expanded={open}
      onclick={() => (open = !open)}
    >
      <Icon name="more" size={20} />
    </button>
  {/if}
  {#if open}
    <div
      class={["list", { dense }]}
      role="menu"
      popover="manual"
      tabindex="-1"
      bind:this={list}
      onkeydown={move}
    >
      {#each plain as item, i (item.label)}
        {#if item.heading}{#if i > 0}<hr />{/if}
          <p class="heading">{item.heading}</p>{/if}
        <button
          role={item.checked === undefined ? "menuitem" : "menuitemradio"}
          aria-checked={item.checked}
          class={{ checked: item.checked }}
          tabindex="-1"
          onclick={() => {
            choose(item);
          }}
        >
          <Icon name={item.checked ? "check" : item.icon} size={16} />{item.label}
        </button>
      {/each}
      {#if danger.length && plain.length}<hr />{/if}
      {#each danger as item (item.label)}
        <button
          role="menuitem"
          tabindex="-1"
          class="danger"
          onclick={() => {
            choose(item);
          }}
        >
          <Icon name={item.icon} size={16} />{item.label}
        </button>
      {/each}
    </div>
  {/if}
</div>

<style>
  .menu {
    position: relative;
    display: inline-flex;
  }

  /* As tall as every other button (40 px; 44 on Android, app.css). */
  .trigger {
    width: 40px;
    height: 40px;
    padding: 0;
    justify-content: center;
    background: var(--control);
  }

  /* As tall as the three dots beside it, the words centred on the icon. */
  .words {
    height: 40px;
    line-height: 1;
  }

  :global(html[data-platform="android"]) .trigger {
    width: 44px;
    height: 44px;
  }

  :global(html[data-platform="android"]) .words {
    height: 44px;
  }

  .words.compact {
    height: auto;
  }

  /* The region chip: small words over a game's picture, a caret after them. */
  .words.chip {
    height: auto;
    min-height: 26px;
    padding: 2px 8px 2px 10px;
    gap: 6px;
    font-size: inherit;
    font-weight: inherit;
    letter-spacing: inherit;
    color: var(--text);
    /* The same fill as the buttons beside it (Mods, the menu, Game page). */
    background: var(--control-card);
  }

  :global(html[data-platform="android"]) .words.chip {
    height: auto;
    min-height: 30px;
  }

  .list .checked {
    color: var(--amber);
  }

  .list {
    position: fixed;
    inset: auto;
    margin: 0;
    min-width: 230px;
    color: inherit;
    flex-direction: column;
    padding: 6px;
    /* No frame (STYLE.md): the browser draws a popover with a border of the text's colour. */
    border: 0;
    background: var(--card-hi);
    --control: var(--control-card);
    --control-hi: var(--control-card-hi);
    border-radius: var(--radius-sm);
    box-shadow: var(--shadow-sm);
  }

  /* Not on .list itself: a popover that is not showing must stay display: none. */
  .list:popover-open {
    display: flex;
  }

  .list button {
    justify-content: flex-start;
    border: 0;
    border-radius: 7px;
    background: none;
    box-shadow: none;
    padding: 9px 12px;
    font-weight: 500;
    white-space: nowrap;
  }

  .list button:focus-visible {
    background: var(--control);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .list button:hover {
      background: var(--control);
    }
  }

  /* A group's name, as small as the note and lined up with the items' icons. */
  .heading {
    margin: 4px 10px 2px;
    font-size: 0.75rem;
    font-weight: 600;
    letter-spacing: 0.04em;
    text-transform: none;
    color: var(--soft);
  }

  /* Dense: rows as low as a chip, still easy to hit (32 px). */
  .list.dense button {
    min-height: 32px;
    height: auto;
    padding: 6px 10px;
  }

  .list.dense hr {
    margin: 4px 0;
  }

  .list .danger {
    color: var(--err);
  }

  hr {
    width: 100%;
    margin: 6px 0;
    border: 0;
    border-top: 1px solid var(--line);
  }
</style>
