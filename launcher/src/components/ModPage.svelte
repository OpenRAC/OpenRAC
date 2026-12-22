<script lang="ts">
  // One gameplay mod's own page, opened from its row in My mods (PluginsPanel.svelte, lib/modNav):
  // the way back (a back button and where you are), the mod's head (its name, version, author and
  // source, its switch, Update, and the rest in its menu), what stops it, a folded About with the
  // long description and its folder, then its presets and its settings in the sections its manifest
  // groups them in. Every change saves as it is made (lib/autosave.ts): the line by the presets says
  // Saving… and then Saved; a refused one says why. Escape or Back returns to the list. No folder
  // shows outside About, folded (players share screenshots of this page).
  // A built-in entry (Enhanced graphics, core/src/enhanced.rs: `builtIn`) has no folder, menu or
  // source; its page also says how far its lighting bake is, with the way to run it. Keyboard and
  // mouse (core/src/keyboard_mouse.rs, kind "always-on") is built in and always on: no switch either.
  import { onDestroy, onMount, tick } from "svelte";

  import {
    api,
    ask,
    type BakeStatus,
    type ModSources,
    type ModUpdate,
    type PluginPreset,
    type PluginView,
  } from "$lib/api";
  import { gameRunning, guardShown } from "$lib/app.svelte";
  import { Saver, type SaveState } from "$lib/autosave";
  import { keybindConflicts, sharedBinds } from "$lib/keybinds";
  import { closeMod } from "$lib/modNav.svelte";
  import * as T from "$lib/modsText";
  import { modTrust } from "$lib/modTrust.svelte";
  import { modHint, modKind, settingGroups, sharedWith } from "$lib/plugins";
  import { isPreset, presetChanges } from "$lib/presets";
  import { phaseLabel, readProgress } from "$lib/progress";
  import type { Job } from "$lib/queue";
  import { tablist } from "$lib/tabs";

  import Icon from "./Icon.svelte";
  import Menu, { type MenuItem } from "./Menu.svelte";
  import ModSetting from "./ModSetting.svelte";
  import Reason from "./Reason.svelte";
  import TrustLabel from "./TrustLabel.svelte";

  let {
    mod,
    source = null,
    update = null,
    purist = false,
    developer = false,
    updating = false,
    onsave,
    onenable,
    onupdate,
    onpin,
    onhomepage,
    onremove,
    ontool = () => undefined,
    builtIn = null,
    onback = closeMod,
    backTo = T.MOD_PAGE.crumbRoot,
    plainHead = null,
  }: {
    mod: PluginView;
    source?: ModSources["mods"][string] | null;
    update?: ModUpdate | null;
    purist?: boolean;
    developer?: boolean;
    updating?: boolean;
    /** Saves one setting; rejects with the core's reason. */
    onsave: (key: string, value: unknown) => Promise<void>;
    onenable: (on: boolean) => void;
    onupdate: () => void;
    onpin: (pin: boolean) => void;
    onhomepage: () => void;
    onremove: () => void;
    /** Shows the mod's own page (ModTool.svelte), for a mod that has one (`tool`). */
    ontool?: () => void;
    /** A built-in entry's bake: its status, the job running it, and the way to start it. */
    builtIn?: {
      bake: BakeStatus;
      job: Job | null;
      onbake: () => void;
      ondelete: () => void;
    } | null;
    /** Where Back goes, and its crumb: the Mods list, or Settings for Keyboard and mouse. */
    onback?: () => void;
    backTo?: string;
    /** A page that is not a mod's (Settings' Keyboard and mouse): only this line under the name,
     *  no version, switch or About. */
    plainHead?: string | null;
  } = $props();

  const bakeProgress = $derived(
    builtIn?.job ? readProgress(builtIn.job.actionId, builtIn.job.lines) : null,
  );

  // ---- Saving as the player goes ----

  /** What the saver holds and does, copied on each of its changes so the page draws them. */
  let held = $state<Record<string, unknown>>({});
  let saveState = $state<SaveState>("idle");
  let failure = $state<string | null>(null);
  /** Per setting, how many times it was saved: its row's "Saved" plays again on each. */
  let savedCount = $state<Record<string, number>>({});
  /** The last time the saver went quiet having saved: the head's "Saved" for a few seconds. */
  let lastKey = $state<string | null>(null);

  const saver = new Saver<unknown>({
    save: (key, value) => onsave(key, value),
    onchange: () => {
      held = saver.held();
      saveState = saver.state;
    },
    onsaved: (key) => {
      savedCount[key] = (savedCount[key] ?? 0) + 1;
      lastKey = key;
      failure = null;
    },
    onerror: (key, e) => {
      const name = mod.settings.find((s) => s.key === key)?.name ?? key;

      failure = T.withName(
        name,
        typeof e === "string" ? e : e instanceof Error ? e.message : String(e),
      );
    },
  });

  /** The settings as their controls show them: a value not saved yet, else the core's. */
  const shown = $derived(
    mod.settings.map((s) => (s.key in held ? { ...s, value: held[s.key] } : s)),
  );
  const groups = $derived(settingGroups(shown));
  /** The built-in Keyboard and mouse page in two tabs, as the game's Controls tab has them
   *  (menu_items.cpp, draw_controls_tab): the gyro's section, a controller's, on a tab of its own. */
  const GYRO = "s-Gyro";
  let gyroTab = $state(false);
  const split = $derived(
    mod.id === T.KEYBOARD_MOUSE.id && groups.some((g) => g.id === GYRO) && groups.length > 1,
  );
  const tabGroups = $derived(split ? groups.filter((g) => (g.id === GYRO) === gyroTab) : groups);
  const clashes = $derived(keybindConflicts(shown));
  const presets = $derived(mod.presets ?? []);
  /** The buttons over the settings: the mod's presets, with Default first unless one is "default". */
  const presetButtons = $derived<(PluginPreset | null)[]>(
    presets.length ? (presets.some((p) => p.id === "default") ? presets : [null, ...presets]) : [],
  );
  const changed = $derived(
    shown.filter((s) => s.value !== s.default && String(s.value) !== String(s.default)),
  );

  function change(key: string, value: unknown, delay: number) {
    saver.set(key, value, delay);
  }

  function applyPreset(preset: PluginPreset | null) {
    for (const [key, value] of Object.entries(presetChanges(shown, presets, preset)))
      saver.set(key, value, 0);
  }

  async function resetAll() {
    if (!changed.length) return;
    if (!(await ask(T.MOD_PAGE.resetAllConfirm(mod.name), T.MOD_PAGE.resetAll))) return;
    for (const s of changed) saver.set(s.key, s.default, 0);
  }

  // ---- The page ----

  const kind = $derived(modKind(mod.kind));
  /** What the mod list says about its checks: none for a mod not in it. */
  const listed = $derived(modTrust.byId[mod.id] ?? null);
  const listedVersion = $derived(listed?.versions.find((x) => x.version === mod.version) ?? null);
  const built = $derived(listed?.versions[0]?.built ?? "");
  const trustLabel = $derived(T.trustKey(listed?.trust));
  const shared = $derived(sharedWith(mod));
  const sourceLabel = (url: string) => url.replace(/^https?:\/\/(www\.)?github\.com\//, "");
  const cannotLoad = $derived(
    mod.enabled && !purist && (mod.state === "refused" || mod.state === "failed"),
  );

  /** Built into the game and always on (Keyboard and mouse): no switch, folder or menu. */
  const alwaysOn = $derived(mod.kind === "always-on");

  const menu = $derived<MenuItem[]>(
    builtIn || alwaysOn
      ? []
      : [
          ...(source
            ? [
                {
                  label: source.pin ? T.PANEL.letUpdate : T.PANEL.keepVersion,
                  icon: "save" as const,
                  run: () => {
                    onpin(!source.pin);
                  },
                },
              ]
            : []),
          ...(mod.homepage
            ? [{ label: T.PANEL.homepage, icon: "external" as const, run: onhomepage }]
            : []),
          { label: T.PANEL.remove, icon: "trash" as const, danger: true, run: onremove },
        ],
  );

  let heading = $state<HTMLElement | null>(null);

  async function back() {
    await saver.flush();
    onback();
  }

  onMount(() => {
    void tick().then(() => heading?.focus({ preventScroll: true }));

    // Escape goes back, unless something on the page takes it first: an open menu (a popover), a
    // key cap waiting (it takes every key), a field being typed in (Escape leaves the field).
    const key = (e: KeyboardEvent) => {
      if (e.key !== "Escape" || e.defaultPrevented) return;
      if (document.querySelector(":popover-open")) return;
      const at = e.target as HTMLElement | null;

      if (at && (at.tagName === "INPUT" || at.tagName === "SELECT" || at.tagName === "TEXTAREA")) {
        const input = at as HTMLInputElement;

        if (input.type !== "checkbox" && input.type !== "range") {
          input.blur();

          return;
        }
      }

      e.preventDefault();
      void back();
    };

    window.addEventListener("keydown", key);

    return () => {
      window.removeEventListener("keydown", key);
    };
  });

  onDestroy(() => {
    void saver.flush();
  });
</script>

<div class="mod-page">
  <nav class="crumbs" aria-label={T.MOD_PAGE.crumbsLabel}>
    <button
      class="back"
      aria-label={T.MOD_PAGE.back}
      title={T.MOD_PAGE.back}
      onclick={() => void back()}
    >
      <Icon name="arrow" size={18} />
    </button>
    <ol>
      <li><button class="crumb" onclick={() => void back()}>{backTo}</button></li>
      <li aria-current="page"><Icon name="next" size={14} /><span>{mod.name}</span></li>
    </ol>
  </nav>

  {#if plainHead !== null}
    <header class="plain-head">
      <h2 bind:this={heading} tabindex="-1">{mod.name}</h2>
      <p class="desc">{plainHead}</p>
    </header>
  {:else}
    <section class={["panel head", { off: !mod.enabled && mod.kind !== "tool" }]}>
      <div class="title">
        <h2 bind:this={heading} tabindex="-1">{mod.name}</h2>
        <p class="meta">
          <span>{mod.version}</span>
          {#if mod.author}<span>{mod.author}</span>{/if}
          {#if source}<span>
              {T.fromSource(sourceLabel(source.url))}{#if source.pin}, {source.pinReason ===
                "shared"
                  ? T.pinnedShared
                  : source.pinReason === "rollback"
                    ? T.pinnedRollback
                    : T.keptAt(source.version)}{/if}
            </span>{/if}
          <span class={`kind ${kind.tone}`} title={modHint(mod.kind)}>
            <span class="dot"></span>{kind.text}
          </span>
        </p>
        {#if mod.description}<p class="desc">{mod.description}</p>{/if}
      </div>
      <div class="actions">
        {#if mod.tool}
          <button class="primary" title={T.MOD_PAGE.openToolHint(mod.name)} onclick={ontool}>
            <Icon name="external" size={16} />{T.MOD_PAGE.openTool}
          </button>
        {/if}
        {#if update && !source?.pin}
          <button disabled={updating} onclick={onupdate}>
            {#if updating}<span class="spinner"></span>{:else}<Icon
                name="refresh"
                size={16}
              />{/if}{T.MOD_PAGE.update(update.available)}
          </button>
        {/if}
        {#if mod.kind === "tool"}
          <!-- A tool can't be off: its switch shows on, greyed, and says why. -->
          <label class="power on" title={T.VIEW.toolAlwaysOn}>
            <span>{T.VIEW.toolAlwaysOnShort}</span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              aria-label={`${mod.name}: ${T.VIEW.toolAlwaysOn}`}
              checked
              disabled
            />
          </label>
        {:else if alwaysOn}
          <label class="power on" title={T.KEYBOARD_MOUSE.alwaysOn}>
            <span>{T.VIEW.toolAlwaysOnShort}</span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              aria-label={`${mod.name}: ${T.KEYBOARD_MOUSE.alwaysOn}`}
              checked
              disabled
            />
          </label>
        {:else}
          <label class={["power", { on: mod.enabled }]}>
            <span>{mod.enabled ? T.MOD_PAGE.on : T.MOD_PAGE.off}</span>
            <input
              type="checkbox"
              role="switch"
              class="switch"
              aria-label={T.useAria(mod.name)}
              checked={mod.enabled}
              disabled={!mod.enabled && mod.blocked !== ""}
              onchange={(e) => {
                onenable(e.currentTarget.checked);
              }}
            />
          </label>
        {/if}
        {#if menu.length}<Menu label={T.MOD_PAGE.more(mod.name)} items={menu} />{/if}
      </div>

      {#if purist && mod.enabled && !mod.tool && !alwaysOn}
        <p class="notice"><Icon name="info" size={16} /><span>{T.WITH_MODS.offNotice}</span></p>
      {/if}
      {#if cannotLoad}
        <div class="notice err">
          <Icon name="warn" size={16} /><Reason text={mod.reason} tone="err" />
        </div>
      {:else if !mod.enabled && mod.blocked}
        <div class="notice">
          <Icon name="info" size={16} /><Reason text={T.cannotSwitchOn(mod.blocked)} />
        </div>
      {:else if !mod.enabled && mod.settings.length}
        <p class="notice dim"><Icon name="info" size={16} /><span>{T.MOD_PAGE.offNote}</span></p>
      {/if}
      {#if builtIn}
        <p class="notice"><Icon name="info" size={16} /><span>{T.ENHANCED.vulkan}</span></p>
      {/if}
      {#if shared && mod.enabled}
        <p class="notice"><Icon name="info" size={16} /><span>{shared}</span></p>
      {/if}

      <details class="more about">
        <summary>{T.MOD_PAGE.about}</summary>
        <div class="about-body">
          {#if builtIn}<p class="long">{T.ENHANCED.about}</p>
          {:else if alwaysOn}<p class="long">{T.KEYBOARD_MOUSE.about}</p>
          {:else if mod.description}<p class="long">{mod.description}</p>{/if}
          <dl>
            <dt>{T.MOD_PAGE.aboutKind}</dt>
            <dd>{kind.text}. {modHint(mod.kind)}</dd>
            {#if source}
              <dt>{T.PANEL.source}</dt>
              <dd>
                <span class="mono">{source.url}</span>{#if source.path}&nbsp;(<span class="mono">
                    {source.path}/
                  </span>){/if}{#if source.tag}, {source.tag}{/if}
              </dd>
            {/if}
            {#if mod.license}<dt>{T.PANEL.license}</dt>
              <dd>{mod.license}</dd>{/if}
            {#if !builtIn && !alwaysOn}
              <dt>{T.PANEL.folder}</dt>
              <dd class="folder">
                <span class="mono">{mod.path}</span>
              </dd>
            {/if}
            {#if developer}
              <dt>{T.PANEL.id}</dt>
              <dd><code>{mod.id}</code></dd>
              {#if mod.hooks.length}<dt>{T.PANEL.hooks}</dt>
                <dd class="mono">{mod.hooks.join(", ")}</dd>{/if}
            {/if}
          </dl>
        </div>
      </details>

      {#if listed && !builtIn && !alwaysOn}
        <details class="more about">
          <summary>{T.SAFETY.title}</summary>
          <div class="about-body">
            <dl>
              {#if trustLabel}
                <dt>{T.SAFETY.label}</dt>
                <dd class="label"><TrustLabel trust={trustLabel} /> {T.TRUST_HINT[trustLabel]}</dd>
              {/if}
              {#if built}
                <dt>{T.SAFETY.built}</dt>
                <dd>{built === "ci" ? T.SAFETY.builtCi : T.SAFETY.builtHand}</dd>
              {/if}
              {#if listedVersion?.scan}
                <dt>{T.SAFETY.reach}</dt>
                <dd>
                  {listedVersion.scan.labels.length > 0
                    ? listedVersion.scan.labels.join(", ")
                    : T.SAFETY.reachNone}
                </dd>
              {/if}
              <dt class="mid">{T.SAFETY.problem}</dt>
              <dd class="mid">
                <button
                  class="small"
                  onclick={() => void guardShown(api.openUrl(T.reportUrl(mod.id)))}
                >
                  <Icon name="external" size={14} />{T.SAFETY.report}
                </button>
              </dd>
            </dl>
          </div>
        </details>
      {/if}
    </section>
  {/if}

  {#if builtIn}
    {const bake = $derived(builtIn.bake)}
    {const job = $derived(builtIn.job)}
    <section class="panel bake" aria-labelledby={`${mod.id}-bake`}>
      <div class="bake-text">
        <h3 id={`${mod.id}-bake`}>{T.ENHANCED.lightingTitle}</h3>
        <p class="muted" role="status">
          {#if job}
            {phaseLabel(job)}{bakeProgress?.percent != null
              ? `, ${Math.round(bakeProgress.percent)} %${bakeProgress.left ? `, ${bakeProgress.left}` : ""}`
              : "…"}
          {:else if !bake.available}
            {bake.noBakerHere
              ? T.ENHANCED.noBakerHere
              : bake.levels === 0
                ? T.ENHANCED.noLevels
                : T.ENHANCED.noBaker}
          {:else if bake.ready >= bake.levels}
            {T.ENHANCED.ready(bake.levels)}
          {:else}
            {T.ENHANCED.some(bake.ready, bake.levels)}
            {#if bake.partial}{T.ENHANCED.partial(bake.partial)}{/if}
            {#if bake.failed}{T.ENHANCED.failed(bake.failed)}{/if}
          {/if}
        </p>
        {#if job}
          <div
            class="track"
            role="progressbar"
            aria-valuemin={0}
            aria-valuemax={100}
            aria-valuenow={bakeProgress?.percent ?? undefined}
          >
            {#if bakeProgress?.percent != null}<i style:width={`${bakeProgress.percent}%`}
              ></i>{:else}<i class="moving"></i>{/if}
          </div>
        {:else if bake.ready < bake.levels && !bake.noBakerHere}
          <p class="dim small-print">{T.ENHANCED.fallback}</p>
        {/if}
      </div>
      {#if !job && (bake.available || bake.ready + bake.partial + bake.failed > 0)}
        <div class="bake-actions">
          {#if bake.available}
            <button class={{ ghost: bake.ready >= bake.levels }} onclick={builtIn.onbake}>
              <Icon name="refresh" size={16} />{bake.ready >= bake.levels
                ? T.ENHANCED.again
                : bake.partial
                  ? T.ENHANCED.goOn
                  : T.ENHANCED.prepare}
            </button>
          {/if}
          {#if bake.ready + bake.partial + bake.failed > 0}
            <!-- Under the main one, plainer: it takes away what took a while to make. -->
            <button
              class="ghost small danger"
              disabled={gameRunning()}
              title={gameRunning() ? "Close the game first" : undefined}
              onclick={builtIn.ondelete}
            >
              <Icon name="trash" size={14} />{T.ENHANCED.remove}
            </button>
          {/if}
        </div>
      {/if}
    </section>
  {/if}

  {#if mod.settings.length}
    {#if split}
      <div class="tabs" role="tablist" aria-label={T.KEYBOARD_MOUSE.tabsLabel} {@attach tablist}>
        {#each [false, true] as gyro (gyro)}
          <button
            role="tab"
            aria-selected={gyroTab === gyro}
            tabindex={gyroTab === gyro ? 0 : -1}
            class={{ on: gyroTab === gyro }}
            onclick={() => (gyroTab = gyro)}
          >
            {gyro ? T.KEYBOARD_MOUSE.tabGyro : T.KEYBOARD_MOUSE.tabKeys}
          </button>
        {/each}
      </div>
    {/if}
    <div class="toolbar">
      {#if presetButtons.length}
        <div class="presets">
          <span class="label" id={`${mod.id}-presets`}>{T.MOD_PAGE.presets}</span>
          <div class="segmented big" role="radiogroup" aria-labelledby={`${mod.id}-presets`}>
            {#each presetButtons as p (p?.id ?? "")}
              <button
                role="radio"
                aria-checked={isPreset(shown, presets, p)}
                onclick={() => {
                  applyPreset(p);
                }}
              >
                {p?.name ?? T.KEYBIND.defaults}
              </button>
            {/each}
          </div>
        </div>
      {/if}
      <div class={["status", { failed: saveState === "failed" }]} role="status" aria-live="polite">
        {#if saveState === "waiting" || saveState === "saving"}
          <span class="spinner"></span>{T.SAVE.saving}
        {:else if saveState === "failed"}
          <Icon name="warn" size={15} />{T.SAVE.failed}
        {:else if saveState === "saved" && lastKey}
          <Icon name="check" size={15} />{T.SAVE.saved}
        {:else}
          <Icon name="check" size={15} />{T.SAVE.idle}
        {/if}
      </div>
      <button class="small reset-all" disabled={!changed.length} onclick={() => void resetAll()}>
        <Icon name="reset" size={14} />{T.MOD_PAGE.resetAll}
      </button>
    </div>
    {#if failure}<div class="failure"><Reason text={failure} tone="err" role="alert" /></div>{/if}

    {#each tabGroups as g (g.id)}
      {#if g.id === "advanced"}
        <!-- Settings few need: folded, closed at first. -->
        <details class="panel group advanced more">
          <summary><h3 id={`${mod.id}-g-${g.id}`}>{T.ENHANCED.advanced}</h3></summary>
          <div class="rows">
            {#each g.settings as s (s.key)}
              <ModSetting
                setting={s}
                childOf={mod.id === "enhanced-graphics" && s.key === "agx_brightness"
                  ? `${mod.id}-agx_preview-name`
                  : undefined}
                disabled={mod.id === "enhanced-graphics" &&
                  s.key === "agx_brightness" &&
                  shown.find((setting) => setting.key === "agx_preview")?.value !== true}
                id={`${mod.id}-${s.key}`}
                saved={savedCount[s.key] ?? 0}
                conflicts={clashes[s.key] ?? []}
                clashing={clashes[s.key] ? sharedBinds(shown, s.key) : []}
                onchange={(value, delay) => {
                  change(s.key, value, delay);
                }}
              />
            {/each}
          </div>
        </details>
      {:else}
        <section class="panel group" aria-labelledby={`${mod.id}-g-${g.id}`}>
          <h3 id={`${mod.id}-g-${g.id}`}>{g.title}</h3>
          <div class="rows">
            {#each g.settings as s (s.key)}
              <ModSetting
                setting={s}
                childOf={mod.id === "enhanced-graphics" && s.key === "agx_brightness"
                  ? `${mod.id}-agx_preview-name`
                  : undefined}
                disabled={mod.id === "enhanced-graphics" &&
                  s.key === "agx_brightness" &&
                  shown.find((setting) => setting.key === "agx_preview")?.value !== true}
                id={`${mod.id}-${s.key}`}
                saved={savedCount[s.key] ?? 0}
                conflicts={clashes[s.key] ?? []}
                clashing={clashes[s.key] ? sharedBinds(shown, s.key) : []}
                onchange={(value, delay) => {
                  change(s.key, value, delay);
                }}
              />
            {/each}
          </div>
        </section>
      {/if}
    {/each}
  {:else}
    <p class="none">{mod.tool ? T.MOD_PAGE.toolSettings : T.MOD_PAGE.noSettings}</p>
  {/if}
</div>

<style>
  .mod-page {
    display: flex;
    flex-direction: column;
    gap: var(--page-gap, 16px);
  }

  /* Keyboard and mouse or Gyro: the Mods page's tabs (Mods.svelte), without icons. */
  .tabs {
    display: flex;
    align-self: flex-start;
    flex-wrap: wrap;
    gap: 6px;
  }

  .tabs button {
    border: 0;
    background: var(--control);
    padding: 8px 18px;
    font-size: 0.875rem;
    font-weight: 600;
    color: var(--soft);
    transition:
      color var(--fast) var(--ease),
      background var(--fast) var(--ease);
  }

  .tabs button.on {
    background: var(--on-fill);
    color: var(--amber);
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .tabs button:hover:not(.on) {
      background: var(--control-hi);
      color: var(--text);
    }
  }

  .tabs button:focus-visible {
    outline: 2px solid var(--amber);
    outline-offset: 2px;
  }

  /* Where you are: back, then My mods › the mod. */
  .crumbs {
    display: flex;
    flex-direction: row;
    align-items: center;
    gap: 10px;
  }

  .crumbs ol {
    display: flex;
    align-items: center;
    gap: 6px;
    margin: 0;
    padding: 0;
    list-style: none;
    font-size: 0.875rem;
    min-width: 0;
  }

  .crumbs li {
    display: inline-flex;
    align-items: center;
    gap: 6px;
    min-width: 0;
  }

  .crumbs li[aria-current="page"] {
    color: var(--text);
    font-weight: 600;
  }

  .crumbs li[aria-current="page"] :global(svg) {
    color: var(--dim);
    flex: none;
  }

  .crumbs li span {
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .back {
    width: 40px;
    height: 40px;
    padding: 0;
    justify-content: center;
    flex: none;
  }

  .crumb {
    border: 0;
    background: none;
    box-shadow: none;
    padding: 6px 8px;
    border-radius: 6px;
    color: var(--amber);
    font-weight: 600;
  }

  @media (hover: hover) {
    :global(html:where(:not([data-input="pad"]))) .crumb:hover {
      text-decoration: underline;
      text-underline-offset: 3px;
    }
  }

  /* The head: the name and what it is on the left, its switch and actions on the right. */
  /* The name and what it is on the left, the switch and actions on the right, side by side; the
     notices and About under both, the panel's width. Plain flex, no grid or :has(). */
  .head {
    display: flex;
    flex-direction: row;
    flex-wrap: wrap;
    align-items: flex-start;
    gap: 14px 24px;
  }

  .head > * {
    flex: 1 1 100%;
    min-width: 0;
  }

  .head > .title {
    flex: 1 1 0;
    min-width: 0;
  }

  .head > .actions {
    flex: 0 0 auto;
  }

  h2 {
    font-size: 1.375rem;
    line-height: 1.25;
    outline: none;
  }

  .meta {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 4px 14px;
    margin: 6px 0 0;
    font-size: 0.8125rem;
    color: var(--soft);
  }

  .desc {
    margin: 10px 0 0;
    max-width: 70ch;
    font-size: 0.875rem;
    color: var(--body);
    display: -webkit-box;
    -webkit-box-orient: vertical;
    -webkit-line-clamp: 2;
    line-clamp: 2;
    overflow: hidden;
  }

  .kind {
    display: inline-flex;
    align-items: center;
    gap: 7px;
    color: var(--dim);
    cursor: help;
  }

  .kind .dot {
    width: 7px;
    height: 7px;
    border-radius: 50%;
    background: currentColor;
  }

  .kind.warn {
    color: var(--warn);
  }

  .kind.ok .dot {
    background: var(--ok);
  }

  .actions {
    display: flex;
    flex-direction: row;
    flex-wrap: nowrap;
    align-items: center;
    gap: 12px;
  }

  /* The switch with its word, a target as big as a button. */
  .power {
    display: inline-flex;
    align-items: center;
    gap: 10px;
    min-height: 40px;
    padding: 0 6px 0 14px;
    border-radius: var(--radius-sm);
    background: var(--control);
    font-size: 0.875rem;
    font-weight: 600;
    color: var(--soft);
    cursor: pointer;
  }

  .power.on {
    color: var(--text);
  }

  .power input.switch {
    margin-right: 2px;
  }

  .power input:focus-visible {
    outline: 2px solid var(--amber);
    outline-offset: 2px;
  }

  .notice {
    display: flex;
    align-items: flex-start;
    gap: 10px;
    margin: 0;
    padding: 9px 12px;
    border-radius: var(--radius-sm);
    /* Warm, as the Get mods card: a hint about the game, not a grey slab. */
    background: color-mix(in srgb, var(--amber) 9%, var(--panel));
    --control: color-mix(in srgb, var(--amber) 16%, var(--panel));
    --control-hi: color-mix(in srgb, var(--amber) 24%, var(--panel));
    font-size: 0.8125rem;
    color: var(--body);
  }

  .notice > :global(svg) {
    flex: none;
    margin-top: 2px;
    color: var(--amber);
  }

  .notice.err {
    background: color-mix(in srgb, var(--err) 10%, var(--panel));
  }

  .notice.dim {
    background: var(--card-hi);
  }

  .notice.err > :global(svg) {
    color: var(--err);
  }

  .notice.dim {
    color: var(--soft);
  }

  .notice.dim > :global(svg) {
    color: var(--dim);
  }

  .notice > :global(.reason) {
    flex: 1;
  }

  .about {
    border-top: 1px solid var(--line);
    padding-top: 12px;
  }

  .about > summary {
    font-size: 0.875rem;
    font-weight: 600;
    color: var(--soft);
    padding: 4px 0;
  }

  .about-body {
    padding-top: 10px;
  }

  .long {
    margin: 0 0 12px;
    max-width: 72ch;
    font-size: 0.875rem;
    color: var(--body);
  }

  /* One label width for every list, so About and Safety line up under each other. */
  dl {
    display: grid;
    grid-template-columns: minmax(6.5em, max-content) minmax(0, 1fr);
    align-items: baseline;
    gap: 8px 18px;
    margin: 0;
    font-size: 0.8125rem;
  }

  dt {
    color: var(--dim);
  }

  /* A row whose value is a button: the label sits on the button's middle, not its icon. */
  .mid {
    align-self: center;
  }

  dd {
    margin: 0;
    color: var(--body);
    overflow-wrap: anywhere;
  }

  dd.label :global(.trust) {
    margin-right: 6px;
    vertical-align: 1px;
  }

  .folder {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 6px 12px;
  }

  .mono {
    font-family: var(--font-mono);
    font-size: 0.75rem;
  }

  /* Presets on the left, the saving line and Reset to defaults on the right. */
  .plain-head h2 {
    margin: 0;
  }

  .plain-head .desc {
    margin: 6px 0 0;
    max-width: 72ch;
    color: var(--soft);
  }

  /* One line, whatever the saving line says: a line that wrapped moved the whole page under it. */
  .toolbar {
    display: flex;
    flex-direction: row;
    align-items: center;
    gap: 12px 16px;
    min-height: 40px;
  }

  @media (max-width: 720px) {
    .toolbar {
      flex-wrap: wrap;
    }
  }

  .presets {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 8px 12px;
    margin-right: auto;
  }

  .presets .label {
    font-size: 0.8125rem;
    font-weight: 600;
    color: var(--soft);
  }

  .segmented.big {
    flex-wrap: wrap;
  }

  .segmented.big button {
    min-height: 36px;
    padding: 6px 18px;
    font-size: 0.875rem;
  }

  .status {
    display: inline-flex;
    align-items: center;
    gap: 7px;
    font-size: 0.8125rem;
    color: var(--dim);
    margin-left: auto;
    /* As wide as its longest words, so the button beside it stays put. */
    justify-content: flex-end;
    min-width: 9.5em;
    white-space: nowrap;
  }

  .status :global(svg) {
    color: var(--ok);
  }

  .status.failed {
    color: var(--err);
  }

  .status.failed :global(svg) {
    color: var(--err);
  }

  .status .spinner {
    width: 13px;
    height: 13px;
  }

  .reset-all {
    min-height: 40px;
  }

  .failure {
    margin-top: -6px;
  }

  .group h3 {
    font-family: var(--font-sans);
    font-size: 0.8125rem;
    font-weight: 700;
    letter-spacing: 0.06em;
    text-transform: uppercase;
    color: var(--gold);
    margin-bottom: 2px;
  }

  .rows {
    display: flex;
    flex-direction: column;
  }

  .none {
    margin: 0;
    color: var(--soft);
    font-size: 0.875rem;
  }

  /* A built-in entry's lighting bake: what it is at, a slim bar while it runs, its button. */
  .bake {
    display: flex;
    flex-direction: row;
    align-items: center;
    gap: 16px;
  }

  /* Prepare, and under it the plainer Delete. */
  .bake-actions {
    display: flex;
    flex-direction: column;
    align-items: flex-end;
    gap: 6px;
  }

  .bake-actions .danger {
    color: var(--err);
  }

  .bake-text {
    flex: 1 1 0;
    min-width: 0;
    display: flex;
    flex-direction: column;
    gap: 6px;
  }

  .bake h3,
  .advanced h3 {
    font-family: var(--font-sans);
    font-size: 0.8125rem;
    font-weight: 700;
    letter-spacing: 0.06em;
    text-transform: uppercase;
    color: var(--gold);
  }

  .bake p {
    margin: 0;
    font-size: 0.875rem;
  }

  .small-print {
    font-size: 0.8125rem;
  }

  /* Its heading where the other groups have theirs, the fold's chevron at the right (app.css). */
  .advanced > summary {
    min-height: 44px;
    margin: -10px 0;
  }

  .advanced[open] > summary {
    margin-bottom: 2px;
  }

  @media (max-width: 599px) {
    .head > .title {
      flex-basis: 100%;
    }
  }
</style>
