<script lang="ts">
  import { onMount } from "svelte";

  import PlayerName from "$components/PlayerName.svelte";
  import { api, ask, errorText, type SocialView } from "$lib/api";

  let { recovering, back }: { recovering: boolean; back: () => void } = $props();
  const tabs = ["Friends", "Players", "Servers", "Clan", "Recovery"];
  /** The game takes the choice from here (core/src/social/mod.rs, `Target`). */
  const GO = "Go online in Up Your Arsenal within 10 minutes to see the server's rules and join.";
  let tab = $state("Friends");
  let view = $state<SocialView>();
  let busy = $state(false);
  let readAt = 0;
  let elapsed = $state(0);
  let error = $state("");
  let player = $state("");
  let server = $state("");
  let homes = $state("");
  let oldHome = $state("");
  let relay = $state("");
  let words = $state("");
  let extraWords = $state("");
  let ranking = $state("");
  let notice = $state("");
  let clanTag = $state("");
  let selections = $state<string[]>([]);
  let password = $state("");
  let passphrase = $state("");
  let request = $state("");
  let approvals = $state("");
  let method = $state("password");
  let transfer = $state("");
  let message = $state("");
  const friends = $derived(view?.roster.friends ?? []);
  const eligible = $derived(
    friends.filter(
      (f) =>
        f.verified && !view?.carried.includes(f.root) && f.since + 30 * 86400 <= (view?.now ?? 0),
    ),
  );
  const clan = $derived(view?.roster.clan);
  const leader = $derived(clan && clan.leader === view?.root);
  const date = (s: number) => new Date(s * 1000).toLocaleString();

  const tag = (key: string) => "#" + key.slice(0, 4).toUpperCase();
  const inputs = ["Xbox", "PlayStation", "Switch", "Controller", "Keyboard / mouse", "Touch"];
  const platforms = ["Windows", "Linux", "macOS", "Android"];
  const active = $derived(friends.filter((f) => f.online && elapsed < 120));
  const waiting = $derived(
    view?.roster.inbox.filter((n) => n.expires > (view?.now ?? 0) + elapsed) ?? [],
  );
  const others = $derived(
    view?.voices.filter(
      (v) =>
        !friends.some((f) => f.root === v.root) && !view?.players.some((p) => p.root === v.root),
    ) ?? [],
  );
  function noteText(note: { kind: string; text: string }) {
    if (note.kind !== "join" || !/^(?:[0-9a-f]{2})+$/iu.test(note.text)) return note.text;

    return note.text.replace(/../gu, (byte) => String.fromCharCode(Number.parseInt(byte, 16)));
  }

  function clear() {
    player = server = words = extraWords = "";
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
        ...(action === "move" ? { password: words.trim() } : {}),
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
        ranking = result.indexer;
        notice = result.roster.clan?.message ?? "";
        selections = result.roster.trusted;
        if (action === "invite") {
          message = "Friend request sent.";
          player = "";
        } else if (action === "move" || action === "replay") message = result.output;
        else if (action === "choose") message = "Server selected. " + GO;
        else if (action === "discover")
          message = "Checked for signed addresses. See Friends for updates.";
        else if (action === "join") {
          message = "Game invitation sent. It expires in 10 minutes.";
          server = "";
        } else if (action === "open") message = "Invitation opened. " + GO;
        else if (action !== "refresh") message = "Saved.";
      }
    } catch (e) {
      error = errorText(e);
    } finally {
      words = extraWords = password = transfer = "";
      busy = false;
    }
  }

  onMount(() => {
    if (recovering) return;
    void run("refresh");
    const timer = setInterval(() => {
      elapsed = Math.floor((performance.now() - readAt) / 1000);
      if (
        view &&
        tab === "Friends" &&
        elapsed >= 60 &&
        !busy &&
        !error &&
        !document.hidden &&
        !player &&
        !server
      )
        void run("refresh");
    }, 1000);

    return () => {
      clearInterval(timer);
    };
  });
</script>

{#snippet sound(root: string, name: string)}
  {const setting = $derived(view?.voices.find((v) => v.root === root))}
  {const volume = $derived(setting?.volume ?? 100)}
  {const muted = $derived(setting?.muted ?? false)}
  {#if !view?.locked}
    <div class="sound">
      <label>
        Voice <input
          type="range"
          min="0"
          max="200"
          step="5"
          value={volume}
          aria-label={name + " voice volume"}
          oninput={(e) => {
            const amount = e.currentTarget.nextElementSibling;

            if (amount) amount.textContent = e.currentTarget.value + "%";
          }}
          onchange={(e) =>
            void run("voice", root, e.currentTarget.value + "," + (muted ? "1" : "0"))}
        /><output>{volume}%</output>
      </label>
      <button
        aria-pressed={muted}
        onclick={() => void run("voice", root, String(volume) + "," + (muted ? "0" : "1"))}
      >
        {muted ? "Unmute" : "Mute"}
      </button>
    </div>
  {/if}
{/snippet}

{#snippet moveHome()}
  <details>
    <summary>Move from an offline home</summary>
    <p>
      First select and save the new hub in Settings. Use the device that has your last copy. Your
      words stay on this device.
    </p>
    <label>Previous home<input bind:value={oldHome} placeholder="old.example.org:7177" /></label>
    <label>
      24 recovery words<input
        type="password"
        autocomplete="off"
        spellcheck="false"
        bind:value={words}
      />
    </label>
    <label>
      Extra passphrase, if set<input type="password" autocomplete="off" bind:value={extraWords} />
    </label>
    <button
      disabled={!oldHome.trim() || words.trim().split(/\s+/u).length !== 24}
      onclick={async () => {
        if (
          await ask(
            "Copy your signed friends, blocks and encrypted lists to this hub and share its address with your previous mirrors? Names, clans and recovery settings stay at the old hub.",
            "Move profile",
          )
        )
          await run("move", oldHome, extraWords);
      }}
    >
      Move profile
    </button>
  </details>
{/snippet}

<fieldset disabled={busy}>
  <div class="controls">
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
  {#if busy}<p role="status">Working…</p>
  {:else if error}<p class="error" role="alert">{error}</p>
  {:else if message}<p role="status">{message}</p>{/if}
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
    <div class="controls identity">
      <strong><PlayerName name={view.name} root={view.root} /></strong>
      <small>{view.roster.visible ? "Visible to friends" : "Invisible"}</small>
      <button onclick={() => void run("refresh")}>Refresh</button>
    </div>
    {#if view.ready}<p role="alert">
        A replacement can take over on {date(view.ready)}. Go back to cancel recovery.
      </p>{/if}
    {#if tab === "Friends"}
      <label class="setting">
        <span class="text">
          <strong>Invisible</strong><small>
            Hide your status, server and player card from friends. Pause Discord.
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
      <div class="controls">
        <button
          class="primary"
          disabled={!player.trim()}
          onclick={() => void run("invite", player)}
        >
          Add friend
        </button>
        <button disabled={!player.trim()} onclick={() => void run("block", player)}>Block</button>
      </div>
      {#if waiting.length || view.roster.outgoing.length}<h3>Requests and invitations</h3>{/if}
      {#each view.roster.outgoing as sent (sent.root)}
        <div class="controls">
          <strong><PlayerName name={sent.name} root={sent.root} /></strong><small>Sent</small>
          <button onclick={() => void run("revoke", sent.root)}>Withdraw</button>
        </div>
      {/each}
      {#each waiting as note (note.id)}
        <section>
          <strong>
            {note.from.name}
            {tag(note.from.root)} · {note.kind === "join"
              ? "Game"
              : note.kind === "invite"
                ? "Friend request"
                : "Clan invitation"}
          </strong>
          {#if note.text}<code>{noteText(note)}</code>{/if}
          <small>Expires {date(note.expires)}</small>
          <div class="controls">
            {#if note.kind === "join"}<button
                class="primary"
                onclick={() => void run("open", note.id)}
              >
                Join game
              </button>{/if}
            {#if note.kind !== "join"}<button onclick={() => void run("accept", note.id)}>
                Accept
              </button>{/if}
            <button onclick={() => void run("dismiss", note.id)}>
              {note.kind === "join" ? "Dismiss" : "Decline"}
            </button>
            <button onclick={() => void run("block", note.from.root)}>Block</button>
          </div>
        </section>
      {/each}
      <h3>Friends · {active.length} of {friends.length} online</h3>
      {#if friends.length}
        <label>
          Game invitation · server address and optional room code
          <input placeholder="game.example.org:7770 ABC234" bind:value={server} />
        </label>
      {/if}
      {#each [...active, ...friends.filter((f) => !active.includes(f))] as friend (friend.root)}
        {const card = $derived(friend.activity)}
        {const online = $derived(active.includes(friend))}
        {const home = $derived(view.locations[friend.root])}
        <section>
          <div class="controls identity">
            <strong><PlayerName name={friend.name} root={friend.root} /></strong>
            <small class={{ online }}>
              {online
                ? (card?.text ?? "Online")
                : elapsed >= 120
                  ? "Refresh for status"
                  : "Offline"}
            </small>
          </div>
          {#if online && card}
            {#if card.platform >= 0}<small>
                {platforms[card.platform] ?? card.label} · {inputs[card.input]}
              </small>{/if}
            {#if card.server}<div class="controls">
                <code>{card.server}</code>
                {#if card.joinable}<button onclick={() => void run("choose", card.server)}>
                    Select server
                  </button>{/if}
              </div>{/if}
          {:else if card?.seen}<small>Last seen {date(card.seen)}</small>{/if}
          {#if home}<div class="controls">
              <small>Signed home · {home}</small><button onclick={() => void run("discover", home)}>
                Check status
              </button>
            </div>{/if}
          <details>
            <summary>
              {friend.verified ? "Signed friendship" : "Earlier friendship"} · {date(friend.since)}
            </summary><code>{friend.root}</code>
          </details>
          {@render sound(friend.root, friend.name)}
          <div class="controls">
            <button disabled={!server.trim()} onclick={() => void run("join", friend.root, server)}>
              Invite to game
            </button>
            <button
              onclick={async () => {
                if (
                  await ask(
                    "Remove " + friend.name + " " + tag(friend.root) + " from your friends?",
                    "Remove friend",
                  )
                )
                  await run("revoke", friend.root);
              }}
            >
              Remove
            </button>
            <button onclick={() => void run("block", friend.root)}>Block</button>
          </div>
        </section>
      {:else}<p>Accepted friends will appear here and in your game.</p>{/each}
      <h3>Blocked · {view.roster.blocks.length}</h3>
      {#each view.roster.blocks as person (person.root)}
        <div class="controls">
          <details>
            <summary><PlayerName name={person.name} root={person.root} /></summary><code>
              {person.root}
            </code>
          </details>
          <button onclick={() => void run("unblock", person.root)}>Unblock</button>
        </div>
      {:else}<small>No blocked players.</small>{/each}
    {:else if tab === "Players"}
      <h3>Recently played</h3>
      {#if view.locked}
        <p>Import your list key in Recovery to see shared games and voice settings.</p>
      {:else}
        {#each view.players as person (person.root)}
          <section>
            <strong>You and <PlayerName name={person.name} root={person.root} /></strong>
            <span>
              {person.games}
              {person.games === 1 ? "game" : "games"} · {person.wins}
              {person.wins === 1 ? "win" : "wins"} together
            </span>
            <small>{person.map} · {date(person.played)}</small>
            <details><summary>Account key</summary><code>{person.root}</code></details>
            {@render sound(person.root, person.name)}
            <div class="controls">
              {#if view.roster.blocks.some((p) => p.root === person.root)}
                <button onclick={() => void run("unblock", person.root)}>Unblock</button>
              {:else}
                {#if !friends.some((f) => f.root === person.root) && !view.roster.outgoing.some((f) => f.root === person.root)}
                  <button onclick={() => void run("invite", person.root)}>Add friend</button>
                {/if}
                <button onclick={() => void run("block", person.root)}>Block</button>
              {/if}
              <button onclick={() => void run("forgetPlayer", person.root)}>Forget history</button>
            </div>
          </section>
        {:else}<p>Finish an online game to see who you played with.</p>{/each}
        {#if others.length}<h3>More voice settings</h3>{/if}
        {#each others as v (v.root)}
          <section><code>{v.root}</code>{@render sound(v.root, tag(v.root))}</section>
        {/each}
      {/if}
    {:else if tab === "Servers"}
      <h3>Profile homes</h3>
      <label>
        Homes · keep your hub first, followed by up to two approved mirrors
        <input bind:value={homes} />
      </label>
      <button onclick={() => void run("profile", homes)}>Save homes</button>
      {@render moveHome()}
      <details>
        <summary>Find friends after a move</summary>
        <p>
          Check a trusted home for new addresses signed by your friends. This shares your friend
          keys with that home.
        </p>
        <label>Home address<input placeholder="hub.example.org:7177" bind:value={relay} /></label>
        <div class="controls">
          <button disabled={!relay.trim()} onclick={() => void run("discover", relay)}>
            Find friends
          </button>
          {#if view.moved}<button
              disabled={!relay.trim()}
              onclick={() => void run("announce", relay)}
            >
              Share my new address
            </button>{/if}
        </div>
      </details>
      <h3>Rankings</h3>
      <label>Ranking hub<input placeholder="Default game rankings" bind:value={ranking} /></label>
      <small>Clear the address to use the game's rankings. Save before sending results.</small>
      <div class="controls">
        <button onclick={() => void run("indexer", ranking)}>Save ranking hub</button>
        <button
          disabled={ranking.trim() !== view.indexer}
          onclick={async () => {
            if (
              await ask(
                "Send your signed match results, including the other players’ keys, to " +
                  (view?.indexer.length ? view.indexer : (view?.homes[0] ?? "the selected hub")) +
                  "?",
                "Send results",
              )
            )
              await run("replay");
          }}
        >
          Send saved results
        </button>
      </div>
      <h3>Favourites</h3>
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
          <div class="controls">
            <code>{entry}</code><button onclick={() => void run("choose", entry)}>
              Select
            </button><button onclick={() => void run("forget", entry)}>Remove</button>
          </div>
        {/each}
        <h3>Recently selected</h3>
        {#each view.recent as entry (entry)}
          <div class="controls">
            <code>{entry}</code><button onclick={() => void run("choose", entry)}>
              Select
            </button><button onclick={() => void run("forgetRecent", entry)}>Forget</button><button
              onclick={() => void run("favourite", entry)}
            >
              Favourite
            </button>
          </div>
        {:else}<small>No recent servers.</small>{/each}
      {/if}
      <button
        onclick={async () => {
          if (
            await ask(
              "Clear saved servers, player history, voice settings and cosmetic career data on every device and home?",
              "Clear lists",
            )
          )
            await run("clear");
        }}
      >
        Clear saved lists and career
      </button>
    {:else if tab === "Clan"}
      {#if clan}
        <h3>{clan.tag ? "[" + clan.tag + "] " : ""}{clan.name} · {clan.members.length} members</h3>
        {#if leader}
          <label>Clan message<input maxlength="199" bind:value={notice} /></label>
          <button
            disabled={notice === clan.message}
            onclick={() => void run("notice", notice, String(clan.messageId))}
          >
            {notice.trim() ? "Post message" : "Clear message"}
          </button>
        {:else if clan.message}<p>{clan.message}</p>{/if}
        {#each clan.members as member (member.root)}
          <div class="controls">
            <strong>
              {member.name}
              {tag(member.root)}{member.root === clan.leader ? " · Leader" : ""}
            </strong>
            {#if leader && member.root !== view.root}
              <button
                onclick={async () => {
                  if (await ask("Give " + member.name + " control of the clan?", "Make leader"))
                    await run("leader", member.root);
                }}
              >
                Make leader
              </button>
              <button onclick={() => void run("kick", member.root)}>Remove</button>
            {/if}
          </div>
        {/each}
        {#if leader}
          {#each clan.invited as invited (invited.root)}
            <div class="controls">
              <PlayerName name={invited.name} root={invited.root} />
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
        {/if}
        <button
          onclick={async () => {
            if (await ask("Leave " + clan.name + "?", "Leave clan")) await run("kick", view?.root);
          }}
        >
          Leave clan
        </button>
      {:else}
        <label>Clan name<input maxlength="16" bind:value={player} /></label>
        <label>Tag · up to 5 letters or numbers<input maxlength="5" bind:value={clanTag} /></label>
        <button disabled={!player.trim()} onclick={() => void run("clan", player, clanTag)}>
          Create clan
        </button>
        <p>Check Friends for invitations.</p>
      {/if}
    {:else}
      <h3>Recovery</h3>
      <p>
        {view.backup ? "Password backup on" : "No password backup"} · {view.roster.trusted.length} trusted
        friends
      </p>
      {#if view.blocked > view.now}<p>Recovery locked until {date(view.blocked)}.</p>{/if}
      {#if view.recovered}<p>Last recovered {date(view.recovered)}</p>{/if}
      <details>
        <summary>Linked devices · {view.devices.length}</summary>
        {#each view.devices as device (device)}<code>{device}</code>{:else}<small>
            See Player key for device details.
          </small>{/each}
        <small>Go back to Player key to add or remove devices.</small>
      </details>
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
      <div class="controls">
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
        <label class="controls">
          <input type="checkbox" value={friend.root} bind:group={selections} /><PlayerName
            name={friend.name}
            root={friend.root}
          />
        </label>
      {/each}
      <div class="controls">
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
                " " +
                tag(target.root) +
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
  {:else if error}
    <button onclick={() => void run("refresh")}>Try again</button>
    {@render moveHome()}
  {/if}
</fieldset>

<style>
  fieldset,
  section,
  label:not(.setting, .controls) {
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
  .controls {
    display: flex;
    align-items: center;
    gap: 6px;
    flex-wrap: wrap;
  }
  .identity strong {
    margin-inline-end: auto;
  }
  .online {
    color: var(--gold);
  }
  .sound,
  .sound label {
    display: flex;
    align-items: center;
    gap: 10px;
    min-width: 0;
  }
  .sound label,
  .sound input {
    flex: 1;
  }
  output {
    font-variant-numeric: tabular-nums;
    min-width: 4ch;
    text-align: end;
  }
  details {
    min-width: 0;
    overflow-wrap: anywhere;
  }
  details > :global(* + *) {
    margin-block-start: 10px;
  }
  details code {
    display: block;
  }
  summary {
    cursor: pointer;
    padding-block: 6px;
  }
  input:not([type="checkbox"], [type="range"]),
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
