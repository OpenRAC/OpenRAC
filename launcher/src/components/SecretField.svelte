<script lang="ts">
  // A passphrase, a password or recovery words: hidden as they are typed, shown on request. The line
  // under the field keeps its place, so nothing moves as what it says changes.
  import Icon from "./Icon.svelte";

  let {
    label,
    value = $bindable(),
    note = "",
    problem = "",
    maxlength,
  }: {
    label: string;
    value: string;
    /** The line under the field. */
    note?: string;
    /** What is wrong with it: said in the note's place. */
    problem?: string;
    maxlength?: number;
  } = $props();
  const id = $props.id();
  let shown = $state(false);
</script>

<div class="secret">
  <label for={id}>{label}</label>
  <div class="field">
    <input
      {id}
      type={shown ? "text" : "password"}
      autocomplete="off"
      autocapitalize="off"
      spellcheck="false"
      {maxlength}
      aria-invalid={!!problem}
      aria-describedby={note || problem ? id + "-note" : undefined}
      {value}
      oninput={(event) => (value = event.currentTarget.value)}
    />
    <button
      type="button"
      aria-pressed={shown}
      aria-label={shown ? "Hide what you typed" : "Show what you typed"}
      onclick={() => (shown = !shown)}
    >
      <Icon name={shown ? "eyeOff" : "eye"} />
    </button>
  </div>
  {#if note || problem}
    <small id={id + "-note"} class={{ problem }} aria-live="polite">{problem || note}</small>
  {/if}
</div>

<style>
  .secret {
    display: grid;
    gap: 6px;
    min-width: 0;
  }
  .field {
    position: relative;
  }
  input {
    padding-right: 48px;
  }
  /* Inside the field, as tall as it is. */
  button {
    position: absolute;
    inset: 0 0 0 auto;
    width: 44px;
    min-height: 0;
    justify-content: center;
    padding: 0;
    background: none;
    color: var(--soft);
  }
  button[aria-pressed="true"] {
    background: none;
    color: var(--amber);
  }
  small.problem {
    color: var(--err);
  }
</style>
