<script lang="ts">
  // The Up Your Arsenal save editor, a first view: one slot of the memory card, opened from the
  // Save files list. It shows what core/src/save_edit_rac3.rs reads (format:
  // docs/RAC3_SAVE_FORMAT.md): where the save resumes, the bolts, the weapons, the titanium bolts
  // and the skill points, and changes all but owning a weapon and its version. It saves through write_save_rac3, which
  // refuses while the game runs with the card and backs the card up first, as the Going Commando
  // editor (SaveEditorRac2.svelte) does.
  import { onMount } from "svelte";

  import Icon from "$components/Icon.svelte";
  import SaveEditorNav from "$components/SaveEditorNav.svelte";
  import SkillPointGrid from "$components/SkillPointGrid.svelte";
  import { api, type Rac3SaveFields, type Rac3SaveView, type SaveBackupInfo } from "$lib/api";
  import { toast } from "$lib/app.svelte";
  import { inertPage, portal } from "$lib/portal";
  import { slotSubtitle, slotTitle } from "$lib/saveEdit";
  import { changedRac3, fieldErrorsRac3, setAllTitanium, titaniumCount } from "$lib/saveEditRac3";

  let {
    serial,
    slot,
    playing = false,
    onclose,
  }: {
    serial: string;
    slot: number;
    /** The launcher is running the game, which writes the card too: saving waits until it is closed. */
    playing?: boolean;
    /** `true` when the card changed (saved or undone), so the list reads it again. */
    onclose: (changedCard: boolean) => void;
  } = $props();

  let view = $state<Rac3SaveView | null>(null);
  let fields = $state<Rac3SaveFields | null>(null);
  let loadError = $state<string | null>(null);
  let saveError = $state<string | null>(null);
  let busy = $state(false);
  let saved = $state<SaveBackupInfo | null>(null);
  let touchedCard = false;
  let modalEl = $state<HTMLElement | null>(null);

  const errors = $derived(view && fields ? fieldErrorsRac3(view, fields) : {});
  const dirty = $derived(!!view && !!fields && changedRac3(view, fields));
  const canSave = $derived(dirty && !busy && !playing && Object.keys(errors).length === 0);

  async function load() {
    loadError = null;

    try {
      const read = await api.readSaveRac3(serial, slot);

      view = read;
      fields = structuredClone(read.fields);
    } catch (e) {
      loadError = String(e);
    }
  }

  async function save() {
    if (!view || !fields || !canSave) return;
    busy = true;
    saveError = null;

    try {
      const result = await api.writeSaveRac3(
        serial,
        slot,
        view.fingerprint,
        $state.snapshot(fields),
      );

      view = result.view;
      fields = structuredClone(result.view.fields);
      saved = result.backup;
      touchedCard = true;
    } catch (e) {
      saveError = String(e);
    } finally {
      busy = false;
    }
  }

  async function undo() {
    if (!saved) return;
    busy = true;
    saveError = null;

    try {
      await api.restoreBackup(serial, saved.name);
      toast(`Slot ${String(slot + 1)} is back as it was before the edit.`, "info");
      onclose(true);
    } catch (e) {
      saveError = String(e);
    } finally {
      busy = false;
    }
  }

  function close() {
    if (busy) return;
    onclose(touchedCard);
  }

  /** The editor's parts, one open at a time. */
  type Part = "ratchet" | "weapons" | "titanium" | "skills";
  let current = $state<Part>("ratchet");
  let bodyEl = $state<HTMLElement | null>(null);

  /** A part opens at its top. */
  function top() {
    bodyEl?.scrollTo(0, 0);
  }

  const parts = $derived.by(() => {
    if (!view || !fields) return [];
    const was = view.fields;
    const now = fields;
    const differs = (a: unknown, b: unknown) => JSON.stringify(a) !== JSON.stringify(b);
    const count = ([a, b]: [number, number]) => `${String(a)}/${String(b)}`;
    const list: { key: Part; label: string; detail?: string; edited: boolean }[] = [
      { key: "ratchet", label: "Ratchet", edited: now.bolts !== was.bolts },
      {
        key: "weapons",
        label: "Weapons",
        detail: count([now.weapons.filter((w) => w.owned).length, now.weapons.length]),
        edited: differs(now.weapons, was.weapons),
      },
      {
        key: "titanium",
        label: "Titanium bolts",
        detail: count(titaniumCount(view, now)),
        edited: differs(now.planets, was.planets),
      },
      {
        key: "skills",
        label: "Skill points",
        detail: count([now.skillPoints.filter(Boolean).length, now.skillPoints.length]),
        edited: differs(now.skillPoints, was.skillPoints),
      },
    ];

    return list;
  });

  function reset() {
    if (view) fields = $state.snapshot(view.fields);
  }

  onMount(() => {
    const back = document.activeElement instanceof HTMLElement ? document.activeElement : null;
    const release = inertPage();

    modalEl?.focus();
    void load();

    return () => {
      release();
      back?.focus();
    };
  });
</script>

<svelte:window
  onkeydown={(e) => {
    if (e.key === "Escape") close();
    else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "s") {
      e.preventDefault();
      if (canSave) void save();
    }
  }}
/>

<div class="overlay" role="presentation" {@attach portal}>
  <button class="backdrop" onclick={close} tabindex="-1" aria-label="Close the save editor"
  ></button>
  <div
    class="modal rise"
    role="dialog"
    aria-modal="true"
    aria-labelledby="save-editor-rac3-title"
    tabindex="-1"
    bind:this={modalEl}
  >
    <div class="head">
      <div class="grow">
        <h2 id="save-editor-rac3-title">
          {view ? slotTitle(slot, view.planetName) : `Slot ${String(slot + 1)}`}
        </h2>
        {#if view && slotSubtitle(view.savedAt, view.playSeconds)}
          <p class="sub">{slotSubtitle(view.savedAt, view.playSeconds)}</p>
        {/if}
      </div>
    </div>

    <div class="frame">
      {#if view && fields && !loadError}
        <SaveEditorNav {parts} bind:current panel="save-editor-rac3-body" onopen={top} />
      {/if}
      <div
        class="body"
        id="save-editor-rac3-body"
        role={view && fields ? "tabpanel" : undefined}
        bind:this={bodyEl}
      >
        {#if loadError}
          <p class="problem"><Icon name="warn" size={16} />{loadError}</p>
        {:else if !view || !fields}
          <p class="muted row"><span class="spinner"></span>Reading the save…</p>
        {:else if current === "ratchet"}
          <section aria-labelledby="se3-ratchet-h">
            <h3 id="se3-ratchet-h">Ratchet</h3>
            <div class="line">
              <label for="se3-bolts">Bolts</label>
              <div class="field">
                <input
                  id="se3-bolts"
                  type="number"
                  min="0"
                  max={view.maxBolts}
                  step="1"
                  bind:value={fields.bolts}
                  aria-invalid={!!errors.bolts}
                />
                <button
                  class="ghost small"
                  onclick={() => {
                    if (view && fields) fields.bolts = view.maxBolts;
                  }}
                  disabled={fields.bolts === view.maxBolts}
                >
                  Max
                </button>
                {#if errors.bolts}<span class="err-text">{errors.bolts}</span>{/if}
              </div>
            </div>
          </section>
        {:else if current === "weapons"}
          <section aria-labelledby="se3-weapons-h">
            <h3 id="se3-weapons-h">
              Weapons <span class="count">
                {fields.weapons.filter((w) => w.owned).length} of {fields.weapons.length}
              </span>
            </h3>
            <p class="note">
              Owning a weapon and its version are shown as the save has them. The ammo of an owned
              weapon can be changed, up to its version's full ammo.
            </p>
            <table>
              <thead>
                <tr><th>Weapon</th><th>Version</th><th>Ammo</th></tr>
              </thead>
              <tbody>
                {#each fields.weapons as state, i (state.id)}
                  {const w = $derived(
                    view.weapons[i] ?? {
                      id: state.id,
                      name: "",
                      versionName: "",
                      version: 1,
                      maxAmmo: 0,
                      xp: 0,
                    },
                  )}
                  <tr class={{ dim: !state.owned }}>
                    <td>{w.name}</td>
                    <td>{state.owned ? w.versionName : "Not owned"}</td>
                    <td>
                      {#if state.owned && w.maxAmmo > 0}
                        <input
                          type="number"
                          min="0"
                          max={w.maxAmmo}
                          step="1"
                          aria-label={`${w.name} ammo`}
                          bind:value={state.ammo}
                          aria-invalid={!!errors[`ammo-${String(w.id)}`]}
                        />
                        <span class="dim"> / {w.maxAmmo}</span>
                        <button
                          class="ghost small"
                          onclick={() => {
                            state.ammo = w.maxAmmo;
                          }}
                          disabled={state.ammo === w.maxAmmo}
                        >
                          Fill
                        </button>
                      {:else}
                        <span class="dim">–</span>
                      {/if}
                    </td>
                  </tr>
                {/each}
              </tbody>
            </table>
          </section>
        {:else if current === "titanium"}
          <section aria-labelledby="se3-planets-h">
            <h3 id="se3-planets-h">
              Titanium bolts <span class="count">
                {titaniumCount(view, fields)[0]} of {titaniumCount(view, fields)[1]}
              </span>
              <span class="grow"></span>
              <button
                class="ghost small"
                onclick={() => {
                  if (view && fields) setAllTitanium(view, fields, true);
                }}
              >
                All
              </button>
              <button
                class="ghost small"
                onclick={() => {
                  if (view && fields) setAllTitanium(view, fields, false);
                }}
              >
                None
              </button>
            </h3>
            <div class="planets">
              {#each fields.planets as state, i (state.id)}
                {const p = $derived(view.planets[i])}
                {#if p}
                  {const found = $derived(p.titaniumPlaces.filter((k) => state.titanium[k]).length)}
                  <div class={["planet", { full: found === p.titaniumPlaces.length }]}>
                    <span class="planet-name" title={p.name}>{p.name}</span>
                    <div class="bolts" role="group" aria-label={`Titanium bolts on ${p.name}`}>
                      {#each p.titaniumPlaces as k, n (k)}
                        <button
                          class={[
                            "tbolt",
                            {
                              on: state.titanium[k],
                              edited: state.titanium[k] !== view.fields.planets[i]?.titanium[k],
                            },
                          ]}
                          aria-pressed={state.titanium[k]}
                          aria-label={`Titanium bolt ${String(n + 1)} on ${p.name}`}
                          onclick={() => (state.titanium[k] = !state.titanium[k])}
                        >
                          <Icon name="bolt" size={14} />
                        </button>
                      {/each}
                    </div>
                    <span class="planet-count">{found}/{p.titaniumPlaces.length}</span>
                  </div>
                {/if}
              {/each}
            </div>
            {#if errors.titanium}<p class="err-text">{errors.titanium}</p>{/if}
            <p class="note">
              Each planet shows only the titanium bolts it has. {view.titaniumSpent} spent on skins.
            </p>
          </section>
        {:else}
          <section aria-labelledby="se3-skills-h">
            <h3 id="se3-skills-h">
              Skill points <span class="count">
                {fields.skillPoints.filter(Boolean).length} of {fields.skillPoints.length}
              </span>
              <span class="grow"></span>
              <button
                class="ghost small"
                onclick={() => {
                  if (fields) fields.skillPoints = fields.skillPoints.map(() => true);
                }}
              >
                All
              </button>
              <button
                class="ghost small"
                onclick={() => {
                  if (fields) fields.skillPoints = fields.skillPoints.map(() => false);
                }}
              >
                None
              </button>
            </h3>
            <SkillPointGrid
              bind:on={fields.skillPoints}
              was={view.fields.skillPoints}
              points={view.skillPoints}
            />
          </section>
        {/if}
      </div>
    </div>

    <div class="foot">
      {#if saveError}
        <p class="problem"><Icon name="warn" size={16} />{saveError}</p>
      {/if}
      {#if saved && !dirty}
        <div class="row">
          <span class="grow ok">
            <Icon name="save" size={16} />Saved. Your card was backed up first: Undo puts it back.
          </span>
          <button class="ghost" onclick={undo} disabled={busy}>Undo</button>
          <button
            onclick={() => {
              onclose(true);
            }}
            disabled={busy}
          >
            Close
          </button>
        </div>
      {:else}
        <div class="row">
          <span class="grow dim">Your memory card is backed up before anything is written.</span>
          {#if dirty}
            <button class="ghost" onclick={reset} disabled={busy}>Reset</button>
          {/if}
          <button class="ghost" onclick={close} disabled={busy}>
            {dirty ? "Cancel" : "Close"}
          </button>
          <button
            class="primary"
            onclick={save}
            disabled={!canSave}
            title={playing ? "Close the game first" : "Save (Ctrl+S)"}
          >
            {#if busy}<span class="spinner"></span>{:else}<Icon name="save" size={16} />{/if}Save
          </button>
        </div>
      {/if}
    </div>
  </div>
</div>

<style>
  .overlay {
    position: fixed;
    inset: 0;
    z-index: 100;
    display: flex;
    align-items: center;
    justify-content: center;
    padding: 24px;
  }

  .backdrop {
    position: absolute;
    inset: 0;
    width: 100%;
    height: 100%;
    border: none;
    border-radius: 0;
    padding: 0;
    background: color-mix(in srgb, var(--ink-deep) 75%, transparent);
    backdrop-filter: blur(4px);
    cursor: default;
  }

  .modal {
    position: relative;
    z-index: 1;
    width: 100%;
    max-width: 980px;
    height: calc(100vh - 48px);
    background: var(--card);
    --control: var(--control-card);
    --control-hi: var(--control-card-hi);
    border-radius: var(--radius);
    box-shadow: var(--shadow);
    display: flex;
    flex-direction: column;
    overflow: hidden;
  }

  .modal:focus {
    outline: none;
  }

  .head,
  .foot {
    padding: 16px 22px;
    background: var(--card-hi);
  }

  .head {
    display: flex;
    align-items: flex-start;
    gap: 12px;
    border-bottom: 1px solid var(--line);
  }

  .head h2 {
    margin: 0;
    overflow-wrap: anywhere;
  }

  .sub {
    margin: 4px 0 0;
    font-size: 0.8125rem;
    color: var(--soft);
  }

  .note {
    margin: 8px 0;
    font-size: 0.75rem;
    color: var(--dim);
  }

  /* A short window keeps its height for the save itself. */
  @media (max-height: 640px) {
    .overlay {
      padding: 12px;
    }

    .modal {
      height: calc(100vh - 24px);
    }

    .head,
    .foot {
      padding: 10px 22px;
    }
  }

  /* The parts' tabs over the open part. */
  .frame {
    flex: 1;
    min-height: 0;
    display: flex;
    flex-direction: column;
  }

  .body {
    flex: 1;
    min-width: 0;
    min-height: 0;
    padding: 4px 22px 20px;
    overflow: auto;
  }

  .foot {
    border-top: 1px solid var(--line);
  }

  .foot .row {
    flex-wrap: wrap;
    gap: 8px;
    font-size: 0.8125rem;
  }

  .line {
    display: grid;
    grid-template-columns: minmax(0, 120px) minmax(0, 1fr);
    align-items: center;
    gap: 12px;
    padding: 10px 0;
    border-top: 1px solid var(--line);
  }

  .line:last-child {
    border-bottom: 1px solid var(--line);
  }

  .line label {
    min-width: 90px;
  }

  .field {
    display: flex;
    align-items: center;
    gap: 10px;
    flex-wrap: wrap;
  }

  table {
    width: 100%;
    border-collapse: collapse;
    font-size: 0.875rem;
  }

  th,
  td {
    text-align: left;
    height: 40px;
    padding: 0 12px 0 0;
    border-bottom: 1px solid var(--line);
  }

  th {
    height: 28px;
    font-size: 0.75rem;
    font-weight: 400;
    color: var(--dim);
  }

  input[type="number"] {
    font: inherit;
    font-size: 0.875rem;
    font-variant-numeric: tabular-nums;
    width: 130px;
    background: var(--control);
    color: var(--text);
    border-radius: var(--radius-sm);
    padding: 6px 10px;
  }

  input[type="number"][aria-invalid="true"] {
    box-shadow: inset 0 0 0 2px var(--err);
  }

  td input[type="number"] {
    width: 80px;
  }

  .dim {
    color: var(--soft);
  }

  .err-text {
    color: var(--err);
    font-size: 0.8125rem;
  }

  /* Room between the page's parts, as Going Commando's editor has. */
  section h3 {
    display: flex;
    flex-wrap: wrap;
    align-items: center;
    gap: 10px;
    margin: 14px 0 8px;
  }

  .count {
    font-size: 0.8125rem;
    font-weight: 500;
    color: var(--soft);
  }

  .planets {
    display: grid;
    margin-bottom: 8px;
  }

  /* One planet per row: name, its bolts, how many are found. */
  .planet {
    display: grid;
    grid-template-columns: 160px 1fr auto;
    align-items: center;
    gap: 12px;
    height: 40px;
    border-bottom: 1px solid var(--line);
  }

  .planet-name {
    min-width: 0;
    font-size: 0.8125rem;
    font-weight: 600;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
  }

  .planet-count {
    min-width: 28px;
    text-align: right;
    font-size: 0.75rem;
    color: var(--soft);
    font-variant-numeric: tabular-nums;
  }

  .planet.full .planet-count {
    color: var(--amber);
  }

  .bolts {
    display: flex;
    flex-wrap: wrap;
    gap: 4px;
  }

  .tbolt {
    position: relative;
    padding: 0;
    width: 26px;
    height: 26px;
    min-height: 0;
    justify-content: center;
    color: var(--dim);
    background: var(--control);
  }

  .tbolt.on {
    color: var(--bar-ink-deep);
    background: var(--gold);
    box-shadow: none;
  }

  /* A changed bolt: the editors' amber dot, in the corner. */
  .tbolt.edited::after {
    content: "";
    position: absolute;
    top: -3px;
    right: -3px;
    width: 8px;
    height: 8px;
    border-radius: 50%;
    background: var(--amber);
    box-shadow: 0 0 0 2px var(--panel);
  }

  .problem {
    display: flex;
    gap: 8px;
    align-items: center;
    color: var(--err);
  }
</style>
