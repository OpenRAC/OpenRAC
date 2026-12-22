<script lang="ts">
  // One setting on a mod's page (ModPage.svelte), as a row: its name and one line about it on the
  // left (the rest of the line unfolds with the info button), its control on the right, and Reset
  // when it is not at its default. Every control applies as it changes, with no Enter: a slider and
  // a typed number or word after a moment (the page's saver, lib/autosave.ts, waits for it to
  // settle), a switch, a choice or a key at once. A number with both ends is a slider with its
  // value in a field beside it, on the manifest's steps (lib/settingValues.ts), and a mark where its
  // default is; text is a field the row's width.
  import { untrack } from "svelte";

  import type { PluginSetting } from "$lib/api";
  import { bindLabel, parseBinds } from "$lib/keybinds";
  import * as T from "$lib/modsText";
  import { settingControl } from "$lib/plugins";
  import {
    buttonStep,
    formatValue,
    parseTyped,
    percentOf,
    snapValue,
    stepOf,
  } from "$lib/settingValues";

  import Icon from "./Icon.svelte";
  import KeyBindSetting from "./KeyBindSetting.svelte";

  let {
    setting: s,
    id,
    saved = 0,
    disabled = false,
    childOf,
    conflicts = [],
    clashing = [],
    onchange,
  }: {
    /** The setting, with the value its control shows (the one not saved yet, else the core's). */
    setting: PluginSetting;
    /** A page-unique id for the row's label. */
    id: string;
    /** How many times it was saved: each time, the row says so for a moment. */
    saved?: number;
    /** The setting is unavailable until its parent option is enabled. */
    disabled?: boolean;
    /** Label id of the parent setting, for a visually subordinate row. */
    childOf?: string;
    /** A keybind's: the other keybinds of its group with one of its inputs. */
    conflicts?: string[];
    /** A keybind's: its binds one of those has too. */
    clashing?: string[];
    /** A new value, saved after DELAY ms of no further change. */
    onchange: (value: unknown, delay: number) => void;
  } = $props();

  /** How long a value that moves (a slider, a field being typed in) waits before it is saved. */
  const SETTLE = 350;
  const TYPED = 600;

  const control = $derived(settingControl(s));
  const atDefault = $derived(
    s.type === "keybind"
      ? parseBinds(s.value).join(",") === parseBinds(s.default).join(",")
      : s.value === s.default,
  );

  /** The default as the reset button names it. */
  const defaultText = $derived.by(() => {
    switch (s.type) {
      case "bool":
        return s.default === true ? T.SETTING.yes : T.SETTING.no;
      case "choice":
        return s.choices?.find((c) => c.value === s.default)?.name ?? String(s.default);
      case "int":
      case "float":
        return formatValue(s, s.default);

      case "keybind": {
        const binds = parseBinds(s.default);

        return binds.length ? binds.map(bindLabel).join(", ") : T.KEYBIND.none;
      }

      default:
        return typeof s.default === "string" && s.default !== ""
          ? `"${s.default}"`
          : T.SETTING.empty;
    }
  });

  // The line about it: one line, the rest unfolded on request.
  let unfolded = $state(false);
  let clamps = $state(false);
  function measure(node: HTMLElement) {
    const check = () => {
      clamps = unfolded || node.scrollHeight > node.clientHeight + 1;
    };
    const watch = new ResizeObserver(check);

    watch.observe(node);
    untrack(check);

    return () => {
      watch.disconnect();
    };
  }

  // A number being typed: the field keeps what was typed until it is left, then writes the value.
  let typing = $state<string | null>(null);
  const fieldText = $derived(typing ?? formatValue(s, s.value));
  const invalid = $derived(typing !== null && parseTyped(s, typing) === null);

  function typed(text: string) {
    typing = text;
    const n = parseTyped(s, text);

    if (n !== null && n !== s.value) onchange(n, TYPED);
  }

  function nudge(e: KeyboardEvent) {
    if (e.key === "ArrowUp" || e.key === "ArrowDown") {
      e.preventDefault();
      const by = stepOf(s) * (e.shiftKey ? 10 : 1) * (e.key === "ArrowUp" ? 1 : -1);
      const n = snapValue(s, (typeof s.value === "number" ? s.value : 0) + by);

      typing = null;
      if (n !== s.value) onchange(n, SETTLE);
    } else if (e.key === "Enter") {
      typing = null;
    }
  }

  /** The small up and down buttons: one step up or down (settingValues.ts, buttonStep). */
  function step(way: 1 | -1) {
    const n = snapValue(s, (typeof s.value === "number" ? s.value : 0) + buttonStep(s) * way);

    typing = null;
    if (n !== s.value) onchange(n, SETTLE);
  }

  const atMin = $derived(typeof s.value === "number" && s.min !== undefined && s.value <= s.min);
  const atMax = $derived(typeof s.value === "number" && s.max !== undefined && s.value >= s.max);

  // What a keybind's last change did besides binding, for the row's line.
  let note = $state<string | null>(null);

  // Text: what is typed shows at once, saved when it settles.
  const textValue = $derived(typeof s.value === "string" ? s.value : "");
</script>

<!-- A number's field with its small up and down buttons, one control: beside a slider, or alone. -->
{#snippet numberBox(label: string | undefined, labelledby: string | undefined)}
  <span class={["num-box", { invalid }]}>
    <input
      class="num"
      type="text"
      inputmode="decimal"
      spellcheck="false"
      autocomplete="off"
      aria-label={label}
      aria-labelledby={labelledby}
      aria-invalid={invalid}
      value={fieldText}
      oninput={(e) => {
        typed(e.currentTarget.value);
      }}
      onkeydown={nudge}
      onblur={() => (typing = null)}
    />
    <span class="steps">
      <button
        tabindex="-1"
        disabled={atMax}
        aria-label={T.SETTING.stepUp(s.name)}
        onclick={() => {
          step(1);
        }}
      >
        <Icon name="up" size={12} />
      </button>
      <button
        tabindex="-1"
        disabled={atMin}
        aria-label={T.SETTING.stepDown(s.name)}
        onclick={() => {
          step(-1);
        }}
      >
        <Icon name="down" size={12} />
      </button>
    </span>
  </span>
{/snippet}

<div
  class={["setting-row", { child: childOf !== undefined, binds: control === "keybind" }]}
  role="group"
  aria-labelledby={`${id}-name`}
  aria-describedby={childOf}
>
  <div class="text">
    <div class="name-line">
      <span class="name" id={`${id}-name`}>{s.name}</span>
      {#if saved}{#key saved}<span class="tick" aria-hidden="true">
            <Icon name="check" size={14} />{T.SETTING.saved}
          </span>{/key}{/if}
    </div>
    <!-- One line under the name, whatever it says: what else has its key, what a change did, else
         the line about it. A second line that came and went moved every row under it. -->
    {#if conflicts.length}<p class="line one warn">{T.alsoBound(conflicts)}</p>
    {:else if note}<p class="line one">{note}</p>
    {:else if s.description}
      <div class="about">
        <p class={["line", { open: unfolded }]} id={`${id}-about`} {@attach measure}>
          {s.description}
        </p>
        {#if clamps}
          <button
            class="more-about"
            aria-expanded={unfolded}
            aria-controls={`${id}-about`}
            aria-label={unfolded ? T.SETTING.less(s.name) : T.SETTING.more(s.name)}
            title={unfolded ? T.SETTING.less(s.name) : T.SETTING.more(s.name)}
            onclick={() => (unfolded = !unfolded)}
          >
            <Icon name={unfolded ? "up" : "info"} size={15} />
          </button>
        {/if}
      </div>
    {/if}
  </div>

  <fieldset class="control" {disabled}>
    {#if control === "slider"}
      {const at = $derived(percentOf(s, s.value))}
      {const mark = $derived(percentOf(s, s.default))}
      <div class="slider" style={`--at: ${at}%; --mark: ${mark}%`}>
        <input
          type="range"
          min={s.min}
          max={s.max}
          step={stepOf(s)}
          value={typeof s.value === "number" ? s.value : 0}
          aria-labelledby={`${id}-name`}
          aria-valuetext={formatValue(s, s.value)}
          oninput={(e) => {
            typing = null;
            onchange(snapValue(s, Number(e.currentTarget.value)), SETTLE);
          }}
        />
        <span
          class={["mark", { hidden: atDefault }]}
          aria-hidden="true"
          title={T.SETTING.defaultMark(defaultText)}
        ></span>
      </div>
      {@render numberBox(T.SETTING.valueAria(s.name), undefined)}
    {:else if control === "number"}
      {@render numberBox(undefined, `${id}-name`)}
    {:else if control === "switch"}
      <input
        type="checkbox"
        role="switch"
        class="switch"
        aria-labelledby={`${id}-name`}
        checked={s.value === true}
        onchange={(e) => {
          onchange(e.currentTarget.checked, 0);
        }}
      />
    {:else if control === "segmented"}
      <div class="segmented" role="radiogroup" aria-labelledby={`${id}-name`}>
        {#each s.choices ?? [] as c (c.value)}
          <button
            role="radio"
            aria-checked={s.value === c.value}
            onclick={() => {
              onchange(c.value, 0);
            }}
          >
            {c.name}
          </button>
        {/each}
      </div>
    {:else if control === "select"}
      <!-- A pill like the segmented choices beside it, with the launcher's chevron: the system's own
           list opens on it. -->
      <span class="select">
        <select
          aria-labelledby={`${id}-name`}
          value={s.value}
          onchange={(e) => {
            onchange(e.currentTarget.value, 0);
          }}
        >
          {#each s.choices ?? [] as c (c.value)}<option value={c.value}>{c.name}</option>{/each}
        </select>
      </span>
    {:else if control === "keybind"}
      <KeyBindSetting
        setting={s}
        {clashing}
        onnote={(text) => (note = text)}
        onchange={(value) => {
          onchange(value, 0);
        }}
      />
    {:else}
      <input
        class="field"
        type="text"
        spellcheck="false"
        autocomplete="off"
        aria-labelledby={`${id}-name`}
        maxlength={s.maxLength}
        placeholder={T.SETTING.empty}
        value={textValue}
        oninput={(e) => {
          onchange(e.currentTarget.value, TYPED);
        }}
      />
    {/if}
    <button
      class={["reset", { hidden: atDefault }]}
      aria-hidden={atDefault}
      tabindex={atDefault ? -1 : 0}
      aria-label={T.SETTING.reset(s.name, defaultText)}
      title={T.SETTING.reset(s.name, defaultText)}
      onclick={() => {
        typing = null;
        onchange(s.default, 0);
      }}
    >
      <Icon name="reset" size={16} />
    </button>
  </fieldset>
</div>

<style>
  /* A row, always side by side: the words take what is left (and shrink, never the control), the
     control keeps its width at the right, so the controls line up down the page. Plain flex, no
     grid and no breakpoint, so every webview lays it out the same. */
  .setting-row {
    display: flex;
    flex-direction: row;
    flex-wrap: nowrap;
    align-items: center;
    gap: 24px;
    /* Room for the name and one line under it, so a line that comes (what else has a key) moves
       nothing. */
    min-height: 70px;
    padding: 12px 0;
    border-top: 1px solid var(--line);
  }

  .setting-row.child {
    margin-left: 24px;
    margin-bottom: 8px;
    padding-left: 16px;
    min-height: 52px;
    border-top: 0;
    border-left: 2px solid var(--line);
  }

  .child .name {
    font-size: 0.875rem;
    color: var(--soft);
  }

  .control:disabled {
    opacity: 0.5;
  }

  .setting-row:first-child {
    border-top: 0;
  }

  .text {
    flex: 1 1 0;
    min-width: 0;
  }

  .name-line {
    display: flex;
    align-items: baseline;
    gap: 10px;
  }

  .name {
    font-size: 0.9375rem;
    font-weight: 600;
    color: var(--text);
  }

  .tick {
    display: inline-flex;
    align-items: center;
    gap: 4px;
    font-size: 0.75rem;
    font-weight: 600;
    color: var(--ok);
    animation: tick 1.6s var(--ease) both;
  }

  @keyframes tick {
    0% {
      opacity: 0;
    }
    12%,
    70% {
      opacity: 1;
    }
    100% {
      opacity: 0;
    }
  }

  .about {
    display: flex;
    align-items: flex-start;
    gap: 6px;
    margin-top: 2px;
  }

  .line {
    margin: 2px 0 0;
    font-size: 0.8125rem;
    /* In px: every kind of line under a name is the same height, to the pixel. */
    line-height: 20px;
    color: var(--soft);
    max-width: 72ch;
  }

  .about .line {
    margin: 0;
    display: -webkit-box;
    -webkit-box-orient: vertical;
    -webkit-line-clamp: 1;
    line-clamp: 1;
    overflow: hidden;
  }

  .about .line.open {
    display: block;
    -webkit-line-clamp: unset;
    line-clamp: none;
  }

  .more-about {
    flex: none;
    display: grid;
    place-items: center;
    width: 24px;
    height: 20px;
    padding: 0;
    min-height: 0;
    border: 0;
    border-radius: 6px;
    background: none;
    box-shadow: none;
    color: var(--dim);
  }

  .more-about[aria-expanded="true"] {
    color: var(--amber);
  }

  .line.one {
    overflow: hidden;
    white-space: nowrap;
    text-overflow: ellipsis;
  }

  .line.warn {
    color: var(--amber);
  }

  /* Every row's control has the same column: 320 px (two key caps), then Reset. So sliders, caps
     and fields start and end on the same lines down the page; a switch or a choice ends on the
     column's right edge. */
  .control {
    border: 0;
    padding: 0;
    margin: 0;
    min-width: 0;
    flex: 0 0 auto;
    width: calc(320px + 8px + 36px);
    display: flex;
    flex-direction: row;
    flex-wrap: nowrap;
    align-items: center;
    justify-content: flex-end;
    gap: 8px;
  }

  /* The slider: a 6 px track filled in the brand's orange up to the value, a 20 px knob, a hit area
     36 px tall; a tick where the default is, while the value is elsewhere. */
  .slider {
    position: relative;
    flex: 1 1 0;
    min-width: 0;
    height: 36px;
    display: flex;
    align-items: center;
  }

  .slider input {
    appearance: none;
    width: 100%;
    height: 36px;
    margin: 0;
    background: transparent;
    box-shadow: none;
    cursor: pointer;
    position: relative;
    z-index: 1;
  }

  .slider input::-webkit-slider-runnable-track {
    height: 6px;
    border-radius: var(--radius-sm);
    background: linear-gradient(to right, var(--brand) var(--at), var(--ink-deep) var(--at));
  }

  .slider input::-moz-range-track {
    height: 6px;
    border-radius: var(--radius-sm);
    background: var(--ink-deep);
  }

  .slider input::-moz-range-progress {
    height: 6px;
    border-radius: var(--radius-sm);
    background: var(--brand);
  }

  .slider input::-webkit-slider-thumb {
    appearance: none;
    width: 20px;
    height: 20px;
    margin-top: -7px;
    border-radius: 50%;
    background: var(--text);
    box-shadow: 0 2px 6px rgb(0 0 0 / 0.45);
    transition: transform var(--fast) var(--ease);
  }

  .slider input::-moz-range-thumb {
    width: 16px;
    height: 16px;
    border-radius: 50%;
    background: var(--text);
    box-shadow: 0 2px 6px rgb(0 0 0 / 0.45);
  }

  .slider input:active::-webkit-slider-thumb {
    transform: scale(1.12);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .slider input:hover::-webkit-slider-thumb {
      transform: scale(1.08);
    }

    :global(html:where(:not([data-input="pad"]))) .more-about:hover,
    :global(html:where(:not([data-input="pad"]))) .reset:hover {
      color: var(--text);
    }
  }

  /* The focus rings the thumb, a controller's too (pad.ts), whose left and right move it. */
  .slider input:focus-visible,
  :global(html[data-input="pad"]) .slider input:focus {
    outline: none;
  }

  .slider input:focus-visible::-webkit-slider-thumb,
  :global(html[data-input="pad"]) .slider input:focus::-webkit-slider-thumb {
    outline: 2px solid var(--amber);
    outline-offset: 2px;
  }

  .slider input:focus-visible::-moz-range-thumb {
    outline: 2px solid var(--amber);
    outline-offset: 2px;
  }

  .mark {
    position: absolute;
    left: calc(10px + (100% - 20px) * var(--mark) / 100);
    top: 50%;
    width: 2px;
    height: 14px;
    margin-left: -1px;
    transform: translateY(-50%);
    border-radius: 1px;
    background: var(--soft);
    opacity: 0.7;
  }

  .mark.hidden {
    display: none;
  }

  /* The value, a field to type in (the arrow keys step, Shift by ten), and two small buttons that
     step it: one control, the same wherever a number is set. */
  .num-box {
    flex: none;
    display: flex;
    align-items: stretch;
    width: 96px;
    height: 40px;
    border-radius: var(--radius-sm);
    background: var(--control);
    overflow: hidden;
  }

  .num-box:focus-within {
    box-shadow: inset 0 0 0 2px var(--amber);
  }

  .num-box.invalid {
    box-shadow: inset 0 0 0 2px var(--err);
  }

  .num {
    flex: 1;
    min-width: 0;
    width: auto;
    min-height: 0;
    /* The digits stand in the middle of the room left of the step buttons. */
    padding: 0 0 0 8px;
    background: none;
    box-shadow: none;
    text-align: center;
    line-height: 40px;
    font-variant-numeric: tabular-nums;
    font-size: 0.9375rem;
    font-weight: 600;
  }

  .num:focus-visible,
  .num[aria-invalid="true"] {
    box-shadow: none;
  }

  .steps {
    flex: none;
    display: flex;
    flex-direction: column;
    width: 24px;
  }

  .steps button {
    flex: 1;
    display: grid;
    place-items: center;
    min-height: 0;
    padding: 0;
    border-radius: 0;
    background: none;
    box-shadow: none;
    color: var(--soft);
  }

  .steps button:disabled {
    opacity: 0.35;
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .steps button:hover:not(:disabled) {
      background: var(--control-hi);
      color: var(--text);
    }

    :global(html:where(:not([data-input="pad"]))) .num:hover:not(:focus):not(:disabled) {
      background: none;
    }
  }

  .field {
    flex: 0 0 auto;
    width: 320px;
    height: 40px;
    font-size: 0.9375rem;
  }

  .segmented button {
    min-height: 34px;
    padding: 6px 16px;
    font-size: 0.875rem;
  }

  .select {
    position: relative;
    display: inline-flex;
  }

  .select,
  select {
    width: 100%;
  }

  .select::after {
    content: "";
    position: absolute;
    right: 18px;
    top: 50%;
    width: 7px;
    height: 7px;
    margin-top: -6px;
    border-right: 2px solid var(--soft);
    border-bottom: 2px solid var(--soft);
    transform: rotate(45deg);
    pointer-events: none;
  }

  select {
    min-width: 200px;
    min-height: 38px;
    font: inherit;
    font-size: 0.875rem;
    font-weight: 600;
    color: var(--gold);
    background: var(--control);
    border-radius: var(--radius-sm);
    padding: 6px 44px 6px 18px;
    appearance: none;
    cursor: pointer;
  }

  select option {
    color: var(--text);
    background: var(--card);
    --control: var(--control-card);
    --control-hi: var(--control-card-hi);
  }

  :global(html[data-platform="android"]) select {
    min-height: 52px;
  }

  select:focus-visible,
  .reset:focus-visible,
  .more-about:focus-visible {
    outline: 2px solid var(--amber);
    outline-offset: 2px;
  }

  .reset {
    flex: none;
    display: grid;
    place-items: center;
    width: 36px;
    height: 36px;
    padding: 0;
    min-height: 0;
    background: transparent;
    box-shadow: none;
    color: var(--soft);
  }

  .reset.hidden {
    visibility: hidden;
  }

  /* The narrowest windows only (below the launcher's 960 px floor): the control under the words. */
  @media (max-width: 599px) {
    .setting-row {
      flex-wrap: wrap;
    }

    .text {
      flex-basis: 100%;
    }

    .control {
      width: 100%;
    }
  }
</style>
