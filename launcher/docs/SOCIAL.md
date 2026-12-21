# Friends, homes and recovery

Open **Settings → Player key → Friends and recovery** after unlocking your
device. Use the same account hub on each device. The game uses the account
from the launcher that started it. A standalone game has no private connection
to a player key.

## Friends and servers

Send a request with a current player name or public account key. The recipient
accepts in **Friends**. Removing a friend ends the pair on both devices.
Blocking also drops invitations in both directions and prevents new ones.
Unblocking does not re-create a friendship.

The launcher checks the account once per minute. Invisible is the default.
Turning it on also pauses Discord. To share activity, opt in to Discord in
Settings and make your player visible. Old installations with Discord enabled
by default must opt in again. Friends see a presence flag. Only an explicit
game invitation shares a server address and optional room code with a friend.
These invitations expire in ten minutes. **Join game** on a received
invitation selects the server it names, which must be one you already reviewed
in **Servers**, at exactly that address and port; then start the game and go
online. An invitation with a room code moves the game list's cursor to that
game; one without opens the server's lobby. The launcher never joins on its
own: you still choose the game. When you join a listed game whose room code a
current invitation names on that same server, the game asks the server for the
invitation route; the launcher only answers whether such an invitation exists
and, for the one you opened, its room code.

In **Servers**, keep the selected account hub first. Choose up to two
additional homes supported by its operator. The hub orders all writes. A
disconnected mirror catches up automatically, including deletions. Check the
waiting count before retiring an old mirror. A conflicting edit from another
device requires a refresh and a new edit. Favourites and recently selected
servers each hold up to 32 entries. They are separate from the browser's
accepted server configuration.

## Keep a separate copy of your list key

In **Recovery**, choose **Show list key** on an unlocked device. Store the key
privately. On a second device linked to the same account, use **Import list
key**. Anyone with the key and ciphertext can read those lists.

The launcher wraps a random list key and the local cache using a secret derived
from the device key. It encrypts the portable list of friends, blocks, favourites
and history with XChaCha20-Poly1305 and binds it to the account and revision.
The primary separately keeps the routing records it needs to deliver requests,
check blocks and validate friendships. Those records are encrypted at rest.

**Neither recovery method restores your list key.** If every copy is gone,
the encrypted favourites and history are lost. Clearing them publishes a signed
deletion and creates a fresh local key. It preserves active friendships and
blocks. Export the new list key again after clearing.

## Replace a lost device

Keep your original 24 words safe. They remain the strongest recovery method.
For a password backup choose an unrelated passphrase that scores at least
3 out of 4. A backup seals a newly generated recovery-only signing seed. It
contains no account signing key, device key or list key. Each backup stores
a new 16-byte salt, Argon2id v19 parameters (65,536 KiB, three passes, four
lanes), a 24-byte nonce and authenticated ciphertext.

Alternatively choose five friends of at least 30 days. Removing a trustee
clears the selection. Make a request on the replacement device and keep it.
Share the exact request with the trustees. They should verify it with you
independently before approving. Paste three different approvals within one
day. Use a private channel and compare the entire request.

The **Player key** screen offers password or friend recovery before unlocking.
Use a new local passphrase and keep the replacement device. Only one request
can wait. Linked devices receive a warning on their next online refresh.
Cancel an unexpected request in **Player key**. Cancellation blocks both
methods for seven days. After 72 hours use **Check or finish** on the same
replacement device. The hub verifies that device again, revokes old devices
and clears the old recovery settings. Set them up again and import your
separate list key. Discarding a local request only removes the candidate key.
It cannot veto a pending takeover.
