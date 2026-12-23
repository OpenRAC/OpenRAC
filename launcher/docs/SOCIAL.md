# Friends, homes and recovery

Friends, recently played and blocked players show the same four-digit
key tag as the game. Check the tag when two names look alike. The full
public key is available in the row's details.

Open **Settings → Player key → Friends and recovery** after unlocking your
device. Use the same account hub on each device. The game uses the account
from the launcher that started it. A standalone game has no private connection
to a player key.

## Friends and invitations

Send a request by player name or full account key. Check the four-digit tag
beside a name before you accept. Expand the row to compare the full key.
Incoming requests can be accepted or declined. Withdraw a sent request to
cancel it. New friendships show **Signed friendship** once the launcher has
checked both decisions and their device approvals. A migrated friendship can
appear without signatures. Only an eligible signed pair can be a trustee.

You can keep 32 friends and 64 blocked keys. Blocking removes the friendship
and invitations, silences chat, voice and pings from that key, and hides
rooms the player hosts. The game sends your private block list when you host
on a server with room policies. Other players see a generic refusal. Unblock
from **Friends** to allow contact again. Send a new request to reconnect.

The launcher refreshes while its Friends page is open, and whenever a running
game reads a list older than 8 seconds. Invisible is the default. It clears
last seen and pauses Discord. Visible friends see your status and may see your
game server and whether its lobby is open. A visible player card adds platform
and input. Hide it in the game to hide both. Status expires after two minutes.
Discord also requires the separate sharing permission in Settings.

Send an invitation with a server address and an optional six-character room
code, for example `game.example.org:7770 ABC234`. It expires after ten minutes.
Only invitations carry room codes. **Join game** selects the exact server you
already reviewed. Review an unfamiliar server in the browser first. Start the
game and go online. A code selects the matching room in the game list. Without
a code you reach the lobby. You still decide whether to join. Room passwords,
blocks and other entry conditions apply.

## Players and clans

**Players** shows the latest 32 people from your signed multiplayer results.
Each entry shows games played together, wins shared, last map and last date.
A win counts when both players won. The game supplies names when available.
An unknown player appears under their key tag. Forgetting history removes
that player's counters. A later match starts fresh.

Use the voice slider or **Mute** beside a player. The range is 0 to 200%.
Unmuting keeps the volume. Returning to 100% unmuted frees one of 64 saved
settings. Players with a setting who left your recent list are still shown.

Create a clan with a name and an optional tag of up to five letters or digits.
Accept invitations under **Friends**. The leader can invite and remove players,
withdraw invitations, change the message, promote another member or disband.
Leaving as leader hands control to the next member. A clan holds 16 players.

## Servers and rankings

Keep the selected hub first in **Servers**. Choose up to two mirrors supported
by its operator. Check the waiting count before retiring a mirror. Refresh
after a conflict with another device. Favourites and recent servers each hold
32 addresses. Removing a favourite leaves your server review intact.

Only the reviewed cities carry the launcher's saved region, lock flag and last
probe time into the game. A changed policy requires another review. An official
signed listing must include a [publisher-approved](SERVER_DISCOVERY.md) ban list key (`banList`),
a future Unix expiry in seconds (`followedUntil`) and a public HTTPS
`deletionPolicy`. The publisher can remove an entry in a newer signed list.
You may still review a server independently.

Save a **Ranking hub** that knows your account and accepts signed results.
Leave it blank to use the game's normal rankings. The choice applies at the
next login. **Send saved results** submits your signed copies from both discs
to the saved ranking hub, or the account hub if the field is blank. They
include the other players' public keys. The receiving index checks its trust
policy and ignores duplicates. Your private career is separate from rankings.

## Move when a home is offline

1. Use the same unlocked device that last synced your lists. This needs a
   readable local copy and the 24 recovery words with any extra passphrase.
2. Save the new hub under multiplayer settings. Open **Friends and recovery**
   and **Servers**, then **Move from an offline home**. The option also appears
   when the new hub has yet to register your key.
3. Enter the previous home with its port. Check the destination and confirm.
   The launcher signs a higher version locally. It contacts the replacement
   and tries to publish the new address on your previous mirrors. It never
   asks the previous primary to authorize the change.
4. Set up recovery, linked devices and mirrors at the new home. The new hub
   manages its own names and clans. Only contacts with saved signed decisions
   move. Restored contacts do not grant recovery votes. Your old hub can
   retain its copy. Moving does not cancel a request there or erase its data.

Use **Find friends after a move** to check a trusted home or republish your
new address. A check shares your queried friends' public keys with that home.
The launcher verifies address signatures and remembers the newest version.
Use **Check status** on a friend's row to contact the displayed home. A
visitor unknown to that directory needs the device that signed the friendship.

## Keep a separate copy of your list key

In **Recovery**, choose **Show list key** on an unlocked device. Store the key
privately. On a second device linked to the same account, use **Import list
key**. Anyone with the key and ciphertext can read those lists.

The launcher wraps a random list key and the local cache using a secret derived
from the device key. It encrypts friends, blocks, saved servers, player history, voice settings
and the 256 cosmetic career bytes with XChaCha20-Poly1305. The account and
revision are authenticated with every copy.
The primary separately keeps the routing records it needs to deliver requests,
check blocks and validate friendships. Those records are encrypted at rest.

**Neither recovery method restores your list key.** If every copy is gone,
the private lists and career are lost. Clearing them publishes a signed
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

## Game interface

Use [openrac/social.h](../../port/game/common/include/openrac/social.h) on the
game thread. Call `openrac_social_refresh()` for the launcher's current
snapshot and read it with `openrac_social_read()`. It never waits for the home:
an old snapshot is renewed on another thread, for the next call to find. A null
pointer means there is no unlocked social profile. Copy any strings needed across calls.
`openrac_social_sync()` explicitly contacts the home. A setter returns one
after acknowledgement. An incomplete page leaves the previous snapshot in
place. Clear it on logout.

The inherited signer pipe keeps the original ticket and `ok` reply.
`social2 0 0` starts version 2. Replies carry a generation, page count and
hex payload. Request later pages with the same generation and zero-based
page number. Pages carry up to 3,800 bytes and the whole image is capped at
65,536 bytes. `change2` takes an allowed action and two hex text fields
(`0` for empty). `activity2` queues the game card with hex text, hex server,
join flag, platform plus one, input plus one and hex label. Use zero for both
card numbers and an empty label to hide the card. `met2` supplies names
for signed match participants. `index2` and `rank2` read rankings.
The game cannot sign arbitrary data, export the list key or initiate recovery.

The original city catalogue stays at version 1. The optional
`OPENRAC_SERVER_STATUS` value begins with `1` followed by newline-separated
rows of slot, pinned key, lock and milliseconds, separated by tabs. See
[mp_city_status.h](../../port/game/rac3-pal/host/mp_city_status.h) for reads.
Unknown lock is -1 and a missing timing is zero.
