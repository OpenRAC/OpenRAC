# Online play and recovery

Open **Set up online play** on the Up Your Arsenal page or in Settings under
General. You can also play as a guest. Guests have no rankings or friends.

## Keep your account

1. Choose **Make my player key**. Write the 24 words on paper in order.
   You see them once. Keep them private. No player, moderator or server
   needs these words.
2. Enter the three numbered words when asked. An extra passphrase for
   the paper is optional. If you choose one, store it separately. Losing it
   makes the paper unusable.
3. Choose a passphrase of at least 12 characters to unlock this device.
   You enter it once per launcher session. You can lock the key at any time.
4. Pick a name or choose **I have an old account** before claiming one.
   Check the hub shown on the screen. The old name, including capitals,
   and password are needed once to keep your name and stats.
5. For another way back, link a second device. On that device, choose
   **Link this device**. Open **Player key** and **Linked devices** on
   the first one. Approve the code you see on your own second screen within
   five minutes. Finish linking there and choose its own local passphrase.

If a device goes missing, remove it from **Linked devices**. If none of your
devices are left, choose **Use recovery words**. Enter the words and any
extra passphrase here only. Recovery replaces all your signing devices.
Link the ones you still trust again. The hub must be reachable for recovery
and linking. Other unlocked launchers check for changes every minute.

If the hub is unavailable, a new signed name request waits on this device
until the launcher can reach that hub again. You can play on a reachable
server under your key tag. Check that setup has reached the hub before
relying on the words from another installation.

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
approval in the launcher. After approval, retry the same server within
a minute. You can also allow replacement once from **Player key** before
starting the next game.

The game checks the TLS connection before it asks the launcher to sign.
The launcher checks Ed25519 challenge signatures, role and freshness.
Account changes use the same TLS 1.3 certificate checks and private server
pins as the game. Only migration sends an old password. If a private server
requires `OPENRAC_PLAIN_SERVER`, start as a guest. A signed login cannot
continue over a legacy connection.

## Local files and key format

The launcher has no existing OS credential store. It uses an encrypted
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

The home backup and trusted-friend checks belong to later work. The current
launcher can show and cancel a pending recovery. No backup is uploaded.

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
Changing devices or recovering with a new device key does not transfer these bytes.

The card directory also holds signed match records under `results/`. These are
public scoreboards with account ids and public roots. They do not contain the
encrypted career or login credentials. A participant can submit the original
bytes to the ranking hub, which checks its own trust policy and deletion journal.
