# Online play and recovery

**Play online** is on Up Your Arsenal's page, and on Android beside its disc
in Games. The first time you choose it, the launcher opens setup. **Play as a guest** skips it until you quit the launcher.
Guests have no rankings or friends. You can also start setup from **Profile**
on the game page or in Settings under General.

## Keep your account

1. Choose **Make a player**. Write the 24 words on paper in order.
   You see them once. Keep them private. No player, moderator or server
   needs these words.
2. Enter the three numbered words when asked.
3. Choose a passphrase of at least 12 characters to unlock this device.
   You enter it once after a restart. Locking the key ends that unlock
   early. **Protect the 24 words too** adds an optional extra passphrase
   for the paper. Store it separately. Losing it makes the paper unusable.
4. Pick a name, or choose **I have a name** to link one you registered.
   Check the hub shown on the screen. The old name, including capitals,
   and password are needed once to keep your name and stats.
5. For another way back, link a second device. On that device, choose
   **I have a player** and **Another device**. On the first one open
   **Profile** and **Linked devices**. Scan the QR code, choose a local photo or type the code.
   Compare the code on both screens before approving within five minutes.
   A scan fills the field only. Finish linking on the second device and
   choose its own local passphrase.

On Steam Deck or with a controller, focus a passphrase field to open the
launcher keyboard. Choose **Done** to return. Android uses its own keyboard
for touch and the launcher keyboard for controller input.

After locking, you can opt in to device storage on the next passphrase unlock.
The encrypted player file still works with your passphrase. The operating
system protects an unlock key for that exact file. The launcher uses macOS
Keychain, Windows DPAPI, Android Keystore, Linux Secret Service through
`secret-tool`, or the Flatpak Secret portal. If storage is unavailable,
leave the option off and use the encrypted file. Anyone who can unlock the
system store may be able to use this player. Remove the saved unlock from
**Profile** on a shared machine.

Without permanent storage, the launcher caches only the secret that
opens this exact encrypted file. Linux uses the kernel user keyring.
On macOS and Linux without that keyring, a small launcher process holds
it in memory and checks the user and launcher executable on its private
socket. Windows uses a session credential. Android binds the wrapped
secret to the system boot count and file fingerprint in Keystore.
Restarting clears access. Signing out of the OS, closing the helper or a
system restriction on temporary storage can require an earlier unlock.

If a device goes missing, remove it from **Linked devices**. If none of your
devices are left, choose **I have a player** and **24 recovery words**. Enter the words and any
extra passphrase here only. Recovery replaces all your signing devices.
Link the ones you still trust again. The hub must be reachable for recovery
and linking. The launcher checks for changes at startup and once a minute.
The Games page and a launcher notification explain a pending recovery,
use of your paper or why this device was signed out. Open **Profile** to
cancel a pending recovery. Once unlocked, this device keeps a public
record beside the encrypted key so it can check even while locked.
It contains the hub, public keys, file fingerprint and recovery status.
It grants no signing rights.

If the hub is unavailable, a new signed name request waits on this device
until the launcher can reach that hub again. While unlocked, the launcher
tries again after 5, 10, 20 and 40 seconds, then once a minute. It tells you
when your name is accepted or needs another choice. You can play on a reachable
server under your key tag. Check that setup has reached the hub before
relying on the words from another installation.

## Website sign-in

Open **Profile** from the game's page or Settings. With a named key,
choose **Sign in** beside **Website** and enter the eight letters or digits
shown by the site. Opening the site's sign-in link does the same thing.
Check your name, the site and the code. Leave **No** selected unless you
started the sign-in yourself. Be especially careful when the browser is
on another network.

Already registered a website name? Enter that exact name when setting up
a new player key. If it's taken, enter your website password to link the
account. Check the hub address before submitting. The launcher sends the
password once over the encrypted connection and forgets it. Your password
still works on the website. A rename or deletion link opens a review
screen. A deletion must match your current account number.

The launcher accepts only `https://openrac.dev` and, in a development
build, `http://localhost:3000`. A link cannot choose a hub. The device
checks the exact challenge against the key from the selected hub's
authenticated features reply. It signs only after approval, including
the network field when present. Older hubs get an unknown-network
warning. A second request waits in memory. Duplicate requests are ignored.

## How game login works

The existing random 128-bit `OPENRAC_IDENTITY_KEY` remains the mod install
id. The launcher sends a server-specific HMAC of that id in the signed login.
A standalone game keeps its own randomly generated install id in
`.openrac-install` in the card directory. The game never receives a player
private key, recovery words, local passphrase or old hub password.

The desktop launcher sets `OPENRAC_SIGNER=pipe` for the Up Your Arsenal
play job. A line starting with `openrac-sign GAME ` or `openrac-sign HUB `
on the child's stderr carries the signed challenge. The launcher intercepts
it before job output and answers on the child's stdin. On Android the game
process uses an app-private Unix socket with the same line format. Locking
the key or learning of its revocation disables the signer. A failed proof
does not authorize guest play. A guest can still use an older server.
The disc's profile password remains local.

The server checks one account per game server. A second game asks for
approval. On Android the question appears over the game, with **No**
selected. The launcher passes a private reply channel to that game at
startup. Closing or ignoring the question never grants permission.
After approval, retry the same server within a minute. On desktop you
can also turn on **Close my other game** in **Profile** before starting
the next game.

The game checks the TLS connection before it asks the launcher to sign.
The launcher checks Ed25519 challenge signatures, role and freshness.
Account changes use the same TLS 1.3 certificate checks and private server
pins as the game. Only migration sends an old password. If a private server
requires `OPENRAC_PLAIN_SERVER`, start as a guest. A signed login cannot
continue over a legacy connection.

## Local files and key format

The launcher always keeps an encrypted
`player.key` beside `launcher.json`. It stores a random Ed25519 device
seed, the public account root and a chain of signed device approvals.
The file begins with `ORACKEY1`, a random 16-byte salt and a 24-byte nonce.
Argon2id v1.3 with 64 MiB, three passes and one lane derives the 32-byte
XChaCha20-Poly1305 key. Temporary files contain only authenticated
ciphertext. A pending `player.claim` contains the hub address and a public
signed request. Deleting the local files does not cancel a device at the hub.

The paper uses 256 random bits and the English BIP-39 checksum. The first
32 bytes of the BIP-39 seed with the optional extra passphrase are the
Ed25519 recovery seed. The public recovery key is the account identity.
The launcher keeps no recovery seed on disk. Each linked device generates
a new signing seed locally. A signed record has a monotonically increasing
account version. Creation and name claims require 24 leading zero bits in
the SHA-256 of the unsigned record. The hub and game server implement the
same record format in their `docs/player-keys.md`.

A [home backup or three trusted friends](SOCIAL.md#replace-a-lost-device)
can authorize a delayed replacement. The backup seals a separate restricted
signing seed. It cannot sign a login or decrypt the portable lists.

## RAC3 career and match copies

During signed play the game asks the unlocked launcher for the device's
256 cosmetic career bytes through the same private pipe. `openrac-sign CAREER read`
returns 512 lowercase hex digits or `empty`. A write supplies exactly 512 hex
digits in place of `read` and returns `saved`. A locked device, unreadable
file or invalid request returns `refused`. These requests never sign game data.

The launcher keeps an encrypted sibling of the vault with the device id and
`.rac3` extension. A separate HMAC-SHA256 derivation binds this key to the device,
the account root and the label `openrac-rac3-career-v1`. Each atomic replacement
uses XChaCha20-Poly1305 with a fresh 24-byte nonce. An empty device may import a
legacy hub copy. The launcher removes this device's copy on account deletion.
The launcher includes the career in the encrypted lists at the next sync.
Save the separate list key and import it on another device to restore these
bytes. Recovery words alone cannot decrypt the lists.

The card directory also holds signed match records under `results/`. These are
public scoreboards with account ids and public roots. They do not contain the
encrypted career or login credentials. A participant can submit the original
bytes to the ranking hub, which checks its own trust policy and deletion journal.
