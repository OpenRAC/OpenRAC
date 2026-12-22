<script lang="ts">
  // The save editors' skill points: one short row each, a tick, the game's name and its goal,
  // in save order. A changed row carries the editors' amber dot.
  let {
    on = $bindable(),
    was,
    points,
  }: {
    /** Each skill point earned or not, in save order. */
    on: boolean[];
    /** The same, as the save was read: a row that differs is marked. */
    was: boolean[];
    /** Each skill point's name and goal; a missing name is numbered. */
    points: { name: string; goal?: string }[];
  } = $props();
</script>

<ul class="list" aria-label="Skill points">
  {#each on as earned, k (k)}
    {const p = $derived(points[k])}
    {const name = $derived(p?.name ?? `Skill point ${String(k + 1)}`)}
    <li>
      <label class={{ on: earned }} title={p?.goal ? `${name}: ${p.goal}` : name}>
        <input type="checkbox" bind:checked={on[k]} />
        <span class="name">
          {name}{#if earned !== was[k]}<span class="mark" role="img" aria-label="changed"
            ></span>{/if}
        </span>
        {#if p?.goal}<span class="goal">{p.goal}</span>{/if}
      </label>
    </li>
  {/each}
</ul>

<style>
  .list {
    display: grid;
    grid-template-columns: repeat(auto-fill, minmax(300px, 1fr));
    column-gap: 24px;
    margin: 0;
    padding: 0;
    list-style: none;
  }

  li {
    min-width: 0;
    border-bottom: 1px solid var(--line);
  }

  label {
    display: flex;
    align-items: center;
    gap: 8px;
    height: 32px;
    min-width: 0;
    font-size: 0.8125rem;
    color: var(--soft);
    cursor: pointer;
  }

  label.on {
    color: var(--text);
  }

  input {
    flex: none;
    margin: 0;
  }

  .name {
    flex: none;
    max-width: 60%;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    font-weight: 500;
  }

  .goal {
    flex: 1;
    min-width: 0;
    overflow: hidden;
    text-overflow: ellipsis;
    white-space: nowrap;
    font-size: 0.75rem;
    color: var(--dim);
  }

  .mark {
    display: inline-block;
    width: 6px;
    height: 6px;
    margin-left: 6px;
    vertical-align: middle;
    border-radius: 50%;
    background: var(--amber);
  }
</style>
