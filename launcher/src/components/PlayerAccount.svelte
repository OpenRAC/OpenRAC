<script lang="ts">
  // The dialog of the online player: signing in, coming back to a player, and the profile. The steps
  // are AccountFlow's (lib/accountFlow.svelte.ts); each group of screens is a component of its own.
  import { onMount, tick } from "svelte";

  import { account, type AccountPage } from "$lib/account.svelte";
  import { AccountFlow, type AccountScreen } from "$lib/accountFlow.svelte";
  import { api, onAndroid } from "$lib/api";
  import { app } from "$lib/app.svelte";
  import { keyboardFor } from "$lib/playerKeyboard";
  import { modal } from "$lib/portal";

  import AccountBackup from "./AccountBackup.svelte";
  import AccountProfile from "./AccountProfile.svelte";
  import AccountReturn from "./AccountReturn.svelte";
  import AccountSetup from "./AccountSetup.svelte";
  import PlayerKeyboard from "./PlayerKeyboard.svelte";

  let { page }: { page: AccountPage } = $props();
  // The page is the dialog's key (App.svelte): another one opens a new dialog.
  // svelte-ignore state_referenced_locally
  const flow = new AccountFlow(page);
  /** The screens one walks through: one height, so the buttons stay where they are. */
  const STEADY: AccountScreen[] = [
    ...(["welcome", "words", "check", "passphrase", "name", "migrate"] as const),
    ...(["return", "recover", "pair", "backup"] as const),
  ];
  let dialog = $state<HTMLElement>();
  let keyboard = $state<HTMLInputElement | null>(null);
  let restoring = false;
  const pad = () => document.documentElement.dataset.input === "pad";

  onMount(() => void flow.open());

  $effect(() => {
    flow.follow(account.view);
  });

  // A new screen starts at its top, on its first field. Not on a touch screen: the keyboard would
  // cover what the screen says.
  $effect(() => {
    if (!flow.screen) return;
    void tick().then(() => {
      keyboard = null;
      dialog?.querySelector("[data-scroll]")?.scrollTo(0, 0);
      const field =
        onAndroid && !pad()
          ? null
          : dialog?.querySelector<HTMLElement>("input:not([type=checkbox])");
      const target = field ?? (pad() ? dialog?.querySelector<HTMLElement>("button.primary") : null);

      (target ?? dialog)?.focus();
    });
  });

  // A press waits with everything disabled, which drops the focus: it comes back with the answer.
  let held: HTMLElement | null = null;

  $effect.pre(() => {
    if (!flow.busy) return;
    const { activeElement } = document;

    held = activeElement instanceof HTMLElement ? activeElement : null;
  });
  $effect(() => {
    if (flow.busy || !held) return;
    const back = held;

    held = null;
    if (back.isConnected && document.activeElement === document.body) back.focus();
  });

  /** Which keyboard a field opens: the launcher's own for a controller, once A presses the field;
   *  Android's for a finger, the launcher's when that one does not come. */
  function keyFields(node: HTMLElement) {
    const typed = (event: Event) => {
      const field = event.target;

      if (
        restoring ||
        keyboard ||
        !(field instanceof HTMLInputElement) ||
        !["text", "password"].includes(field.type) ||
        field.disabled ||
        field.readOnly
      )
        return;
      const kind = keyboardFor(pad(), !!app.info?.handheld, onAndroid);

      if (kind === "launcher" && event.type === "click") keyboard = field;
      else if (kind === "system" && event.type === "focusin") {
        void api
          .playerKeyboard()
          .catch(() => false)
          .then((shown) => {
            if (!shown && field === document.activeElement && field.isConnected) keyboard = field;
          });
      }
    };

    node.addEventListener("focusin", typed);
    node.addEventListener("click", typed);

    return () => {
      node.removeEventListener("focusin", typed);
      node.removeEventListener("click", typed);
    };
  }

  function finishTyping() {
    const field = keyboard;

    restoring = true;
    keyboard = null;
    void tick().then(() => {
      field?.focus();
      restoring = false;
    });
  }

  /** Android's keyboard takes most of a low window: the field typed in stays in what is left. */
  function keepField() {
    const field = document.activeElement;

    if (field instanceof HTMLInputElement && dialog?.contains(field))
      field.scrollIntoView({ block: "center" });
  }
</script>

<svelte:window
  onresize={keepField}
  onkeydown={(event) => {
    if (!flow.screen || event.key !== "Escape") return;
    if (keyboard) finishTyping();
    else flow.back();
  }}
/>

{#if flow.screen && flow.view}
  <div class="overlay" inert={!!keyboard} {@attach modal}>
    <button
      class="backdrop"
      tabindex="-1"
      aria-label="Close"
      onclick={() => {
        // A press beside the dialog must not throw away the words just written down.
        if (!flow.words.length) flow.close();
      }}
    ></button>
    <div
      class={[
        "modal rise",
        { steady: STEADY.includes(flow.screen), wide: flow.screen === "profile" },
      ]}
      role="dialog"
      aria-modal="true"
      aria-labelledby="account-title"
      tabindex="-1"
      bind:this={dialog}
      {@attach keyFields}
    >
      {#if ["welcome", "words", "check", "passphrase", "name", "migrate"].includes(flow.screen)}
        <AccountSetup {flow} />
      {:else if ["unlock", "return", "recover", "pair"].includes(flow.screen)}
        <AccountReturn {flow} />
      {:else if flow.screen === "backup"}
        <AccountBackup {flow} />
      {:else}
        <AccountProfile {flow} />
      {/if}
    </div>
  </div>
{/if}

{#if keyboard}<PlayerKeyboard field={keyboard} done={finishTyping} />{/if}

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
    border: 0;
    border-radius: 0;
    background: color-mix(in srgb, var(--ink-deep) 75%, transparent);
    backdrop-filter: blur(4px);
  }

  .modal {
    position: relative;
    z-index: 1;
    display: flex;
    flex-direction: column;
    width: 100%;
    max-width: 560px;
    max-height: 100%;
    overflow: hidden;
    border-radius: var(--radius);
    background: var(--card);
    box-shadow: var(--shadow);
    --control: var(--control-card);
    --control-hi: var(--control-card-hi);
  }

  .modal.steady {
    min-height: min(470px, 100%);
  }

  /* One height for every tab: the dialog does not jump from one to the next. */
  .modal.wide {
    max-width: 720px;
    height: 720px;
  }

  .modal:focus {
    outline: none;
  }

  @media (max-width: 560px), (max-height: 520px) {
    .overlay {
      padding: 8px;
    }
  }

  /* A phone held sideways: as wide as it can be, for what it lacks in height. */
  @media (max-height: 520px) {
    .modal {
      max-width: 720px;
    }
  }

  /* A phone's keyboard is open: all the room there is. */
  @media (max-height: 300px) {
    .overlay {
      padding: 0;
    }

    .modal {
      height: 100%;
      border-radius: 0;
    }
  }
</style>
