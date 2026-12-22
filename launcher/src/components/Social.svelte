<script lang="ts">
  import { onMount } from "svelte";

  import { api, ask, errorText, type SocialView } from "$lib/api";

  let { recovering, back }: { recovering: boolean; back: () => void } = $props();
  const tabs = ["Friends", "Servers", "Clan", "Recovery"];
  let tab = $state("Friends");
  let view = $state<SocialView>();
  let busy = $state(false);
  let readAt = 0;
  let elapsed = $state(0);
  let error = $state("");
  let player = $state("");
  let server = $state("");
  let homes = $state("");
  let selections = $state<string[]>([]);
  let password = $state("");
  let passphrase = $state("");
  let request = $state("");
  let approvals = $state("");
  let method = $state("password");
  let transfer = $state("");
  let message = $state("");
  const friends = $derived(view?.roster.friends ?? []);
  const eligible = $derived(friends.filter((f) => f.since + 30 * 86400 <= (view?.now ?? 0)));
  const clan = $derived(view?.roster.clan);
  const leader = $derived(clan && clan.leader === view?.root);
  const date = (s: number) => new Date(s * 1000).toLocaleString();

  function clear() {
    error = message = password = passphrase = request = approvals = transfer = "";
    if (view) view.output = "";
  }

  async function run(action: string, value = "", extra = "") {
    if (busy) return;
    busy = true;
    error = message = "";

    try {
      const result = await api.playerSocial({
        action,
        value: value.trim(),
        extra,
        ...(["password", "backup"].includes(action) ? { password } : {}),
        ...(recovering ? { passphrase } : {}),
      });

      view = result;
      readAt = performance.now();
      elapsed = 0;

      if (recovering) {
        if (action === "prepare") {
          request = result.output;
          method = "submit";
          message =
            "Send the request to your trusted friends. Keep a copy until you submit their approvals.";
        } else if (result.ready) {
          method = "complete";
          message = "Return to this device after " + date(result.ready) + " to finish recovery.";
        } else if (action === "complete") back();
        else message = "Local request discarded.";
      } else {
        homes = result.homes.join(", ");
        selections = result.roster.trusted;
        if (action === "invite") message = "Friend request sent.";
        else if (action === "join") {
          message = "Game invitation sent. It expires in 10 minutes.";
          server = "";
        } else if (action === "open")
          message =
            "Server selected. Start the game and go online: the invited game is picked in the game list.";
        else if (action !== "refresh") message = "Saved.";
      }
    } catch (e) {
      error = errorText(e);
    } finally {
      password = transfer = "";
      busy = false;
    }
  }

  onMount(() => {
    if (recovering) return;
    void run("refresh");
    const timer = setInterval(() => {
      elapsed = Math.floor((performance.now() - readAt) / 1000);
    }, 1000);

    return () => {
      clearInterval(timer);
    };
  });
</script>

<fieldset disabled={busy}>
  <div class="bar">
    <button onclick={back}>Back</button>
    {#if !recovering}
      {#each tabs as title (title)}
        <button
          class={{ primary: tab === title }}
          aria-pressed={tab === title}
          onclick={() => {
            clear();
            tab = title;
          }}
        >
          {title}
        </button>
      {/each}
    {/if}
  </div>
  {#if recovering}
    <h3>Replace your device key</h3>
    <p>
      Only one request can wait at a time. Linked devices have 72 hours to cancel it. Cancellation
      locks these methods for seven days. Finishing signs out all other devices.
    </p>
    <p>
      Neither method restores your list key. You may lose favourites and history without a separate
      copy.
    </p>
    <label>
      Recovery step
      <select bind:value={method}>
        <option value="password">Use my backup password</option>
        <option value="prepare">Ask trusted friends</option>
        <option value="submit">Submit three approvals</option>
        <option value="complete">Check or finish a request</option>
        <option value="discard">Discard a local request</option>
      </select>
    </label>
    {#if method === "password" || method === "prepare"}
      <label>Player name or account key<input autocomplete="off" bind:value={player} /></label>
    {/if}
    {#if method === "password"}
      <label>
        Backup password<input type="password" autocomplete="off" bind:value={password} />
      </label>
    {:else if method === "submit"}
      <label>
        Original request, valid for one day<textarea
          rows="4"
          spellcheck="false"
          bind:value={request}></textarea>
      </label>
      <label>
        Three approvals, one per line<textarea rows="5" spellcheck="false" bind:value={approvals}
        ></textarea>
      </label>
    {:else if method === "discard"}
      <p>
        Discarding removes only the local replacement key. Cancel a pending takeover from a linked
        device first.
      </p>
    {/if}
    <label>
      Passphrase for the replacement device, at least 12 characters
      <input type="password" autocomplete="off" bind:value={passphrase} />
    </label>
    <button
      class="primary"
      disabled={passphrase.trim().length < 12}
      onclick={async () => {
        if (
          method === "discard" &&
          !(await ask(
            "Remove this replacement key? You cannot finish this request afterwards.",
            "Discard key",
          ))
        )
          return;
        if (
          method === "complete" &&
          !(await ask(
            "If the wait is over, this replaces the player key saved on this device and signs out your other devices.",
            "Check and finish",
          ))
        )
          return;
        await run(method, method === "submit" ? request : player, approvals);
      }}
    >
      {method === "prepare"
        ? "Make request"
        : method === "complete"
          ? "Check and finish"
          : method === "discard"
            ? "Discard key"
            : "Start 72-hour wait"}
    </button>
  {:else if view}
    {#if view.ready}<p role="alert">
        A replacement can take over on {date(view.ready)}. Go back to cancel recovery.
      </p>{/if}
    {#if tab === "Friends"}
      <label class="setting">
        <span class="text">
          <strong>Invisible</strong><small>
            Hide from friends and pause Discord. Discord also needs your approval in Settings.
          </small>
        </span>
        <input
          type="checkbox"
          role="switch"
          class="switch"
          checked={!view.roster.visible}
          onchange={(e) => void run("visible", e.currentTarget.checked ? "0" : "1")}
        />
      </label>
      <label>Player name or account key<input bind:value={player} maxlength="64" /></label>
      <div class="bar">
        <button
          class="primary"
          disabled={!player.trim()}
          onclick={() => void run("invite", player)}
        >
          Add friend
        </button>
        <button disabled={!player.trim()} onclick={() => void run("block", player)}>Block</button>
        <button disabled={!player.trim()} onclick={() => void run("revoke", player)}>
          Withdraw request or remove
        </button>
        <button onclick={() => void run("refresh")}>Refresh</button>
      </div>
      {#each view.roster.inbox.filter((m) => m.expires > (view?.now ?? 0) + elapsed) as note (note.id)}
        <section>
          <strong>
            {note.from.name} · {note.kind === "join"
              ? "Game"
              : note.kind === "invite"
                ? "Friend request"
                : "Clan invitation"}
          </strong>
          {#if note.text}<code>{note.text}</code>{/if}
          <small>Expires {date(note.expires)}</small>
          <div class="bar">
            {#if note.kind === "join"}<button
                class="primary"
                onclick={() => void run("open", note.id)}
              >
                Join game
              </button>{/if}
            {#if note.kind !== "join"}<button onclick={() => void run("accept", note.id)}>
                Accept
              </button>{/if}
            <button onclick={() => void run("dismiss", note.id)}>Dismiss</button>
            <button onclick={() => void run("block", note.from.root)}>Block</button>
          </div>
        </section>
      {/each}
      {#if friends.length}
        <label>
          Game invitation · server address and optional room code
          <input placeholder="game.example.org:7770 ABCD" bind:value={server} />
        </label>
      {/if}
      {#each friends as friend (friend.root)}
        <section>
          <strong>
            {friend.name} · {elapsed >= 120
              ? "Refresh for status"
              : friend.online
                ? "Online"
                : "Offline"}
          </strong>
          <div class="bar">
            <button disabled={!server.trim()} onclick={() => void run("join", friend.root, server)}>
              Invite to game
            </button>
            <button onclick={() => void run("revoke", friend.root)}>Remove</button>
            <button onclick={() => void run("block", friend.root)}>Block</button>
          </div>
        </section>
      {:else}<p>Accepted friends will appear here and in your game.</p>{/each}
      {#each view.roster.blocks as person (person.root)}
        <div class="bar">
          <strong>{person.name}</strong><button onclick={() => void run("unblock", person.root)}>
            Unblock
          </button>
        </div>
      {/each}
    {:else if tab === "Servers"}
      <label>
        Homes · keep your hub first, followed by up to two approved mirrors
        <input bind:value={homes} />
      </label>
      <button onclick={() => void run("profile", homes)}>Save homes</button>
      {#if view.roster.unsynced}<small>
          {view.roster.unsynced} mirror updates waiting. Your hub will retry.
        </small>{/if}
      {#if view.locked}
        <p>This device needs the list key to read encrypted history. Import it under Recovery.</p>
      {:else}
        <label>
          Favourite server<input bind:value={server} placeholder="game.example.org:7770" />
        </label>
        <button disabled={!server.trim()} onclick={() => void run("favourite", server)}>
          Save favourite
        </button>
        {#each view.favourites as entry (entry)}
          <div class="bar">
            <code>{entry}</code><button onclick={() => void run("forget", entry)}>Remove</button>
          </div>
        {/each}
        <h3>Recently selected</h3>
        {#each view.recent as entry (entry)}
          <div class="bar">
            <code>{entry}</code><button onclick={() => void run("favourite", entry)}>
              Favourite
            </button>
          </div>
        {:else}<small>Select a server in the browser to add it here.</small>{/each}
      {/if}
      <button
        onclick={async () => {
          if (await ask("Delete favourites and history on every device and home?", "Clear lists"))
            await run("clear");
        }}
      >
        Clear favourites and history
      </button>
    {:else if tab === "Clan"}
      {#if clan}
        <h3>{clan.name}</h3>
        {#if clan.message}<p>{clan.message}</p>{/if}
        {#each clan.members as member (member.root)}
          <div class="bar">
            <strong>{member.name}{member.root === clan.leader ? " · Leader" : ""}</strong>
            {#if leader && member.root !== view.root}
              <button onclick={() => void run("leader", member.root)}>Make leader</button>
              <button onclick={() => void run("kick", member.root)}>Remove</button>
            {/if}
          </div>
        {/each}
        {#if leader}
          {#each clan.invited as invited (invited.root)}
            <div class="bar">
              {invited.name}
              <button onclick={() => void run("withdraw", invited.root)}>
                Withdraw invitation
              </button>
            </div>
          {/each}
          <label>Player to invite<input bind:value={player} /></label>
          <button onclick={() => void run("clanInvite", player)}>Invite to clan</button>
          <button
            onclick={async () => {
              if (await ask("Disband this clan for every member?", "Disband")) await run("disband");
            }}
          >
            Disband clan
          </button>
        {:else}<button onclick={() => void run("kick", view?.root)}>Leave clan</button>{/if}
      {:else}
        <label>Clan name<input maxlength="16" bind:value={player} /></label>
        <button onclick={() => void run("clan", player)}>Create clan</button>
        <p>Check Friends for invitations.</p>
      {/if}
    {:else}
      <h3>{view.name} · Account key</h3>
      <code>{view.root}</code>
      <p>
        Keep this public key with your recovery instructions. A backup or three friends can request
        a new device key. Linked devices can cancel during the 72-hour wait. Cancellation locks both
        methods for seven days.
      </p>
      <p>
        Neither method restores encrypted history. Save your list key separately or you may lose
        your lists.
      </p>
      <label>
        New backup password<input
          type="password"
          autocomplete="new-password"
          bind:value={password}
        />
      </label>
      <small>Use several unrelated words. The password must score at least 3 out of 4.</small>
      <div class="bar">
        <button disabled={!password} onclick={() => void run("backup")}>
          {view.backup ? "Replace backup" : "Make backup"}
        </button>
        {#if view.backup}<button onclick={() => void run("removeBackup")}>
            Remove backup
          </button>{/if}
      </div>
      <h3>Trusted friends · {selections.length} of 5</h3>
      <p>
        Choose five friends of at least 30 days. Three must approve the same request. Removing a
        trustee clears the group.
      </p>
      {#each eligible as friend (friend.root)}
        <label class="bar">
          <input type="checkbox" value={friend.root} bind:group={selections} />{friend.name}
        </label>
      {/each}
      <div class="bar">
        <button
          disabled={selections.length !== 5}
          onclick={() => void run("trust", selections.join(","))}
        >
          Save five friends
        </button>
        <button disabled={!view.roster.trusted.length} onclick={() => void run("trust")}>
          Remove group
        </button>
      </div>
      <label>
        Approve a friend's request
        <textarea rows="3" spellcheck="false" bind:value={request}></textarea>
      </label>
      <button
        disabled={!request.trim()}
        onclick={async () => {
          const target = friends.find((f) => f.root === request.trim().split("|")[1]);

          if (
            target &&
            (await ask(
              "Have you verified this exact request with " +
                target.name +
                " in person or by a separate call? Your approval can replace all their devices.",
              "Approve recovery",
            ))
          )
            await run("approve", request);
          else if (!target) error = "This request does not match a friend.";
        }}
      >
        Approve replacement
      </button>
      <h3>List key</h3>
      <small>
        Anyone with this key and the encrypted copy can read your saved lists. Keep it private.
      </small>
      {#if !view.locked}<button onclick={() => void run("export")}>Show list key</button>{/if}
      <label>
        Key from another device<input type="password" autocomplete="off" bind:value={transfer} />
      </label>
      <button disabled={!transfer} onclick={() => void run("import", transfer)}>
        Import list key
      </button>
      {#if view.output}<label>
          Copy privately<textarea rows="4" readonly value={view.output}></textarea>
        </label>{/if}
    {/if}
  {/if}
  {#if busy}<p role="status">Working…</p>
  {:else if error}<p class="error" role="alert">{error}</p>
  {:else if message}<p role="status">{message}</p>{/if}
</fieldset>

<style>
  fieldset,
  section,
  label {
    display: grid;
    gap: 8px;
    min-width: 0;
  }
  fieldset {
    border: 0;
    gap: 14px;
    padding: 0;
    margin: 0;
  }
  section {
    background: var(--card-hi);
    border-radius: var(--radius-sm);
    padding: 12px;
  }
  h3,
  p {
    margin: 0;
  }
  h3 {
    color: var(--gold);
  }
  p,
  small {
    color: var(--body);
    line-height: 1.5;
  }
  .bar {
    display: flex;
    align-items: center;
    gap: 6px;
    flex-wrap: wrap;
  }
  input:not([type="checkbox"]),
  textarea,
  select {
    width: 100%;
    min-width: 0;
    min-height: 42px;
  }
  code {
    overflow-wrap: anywhere;
    user-select: text;
    font-family: var(--font-mono);
  }
  .error {
    color: var(--err);
  }
</style>
