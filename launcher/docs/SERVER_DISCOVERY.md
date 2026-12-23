# Finding Up Your Arsenal servers

Open **Settings > General > Browse servers**. The saved multiplayer hub defaults to
`hub.openrac.dev:7177`. It supplies one list. You can still find, approve and play on game
servers if it is offline.

1. Enter an address such as `game.example.org`, `192.0.2.5:7770` or `[2001:db8::5]:7770`.
   A bare IPv6 address also works. The default game port is 7770. Hostnames can be up to
   253 characters. **Find on LAN** looks for a local DNS-SD advertisement.
2. Check the source, player count and response time. **Review** shows the endpoint, TLS
   public key fingerprint, rules and privacy text. On first contact with a private server,
   compare the fingerprint with one received directly from its operator.
3. **OK · Add and use** accepts that policy for that key on this device. Start the game
   again for changes to take effect. Play online with a player key or as a guest. The first
   login goes directly to the selected city. The game's own City Select lists your approved
   servers. A profile with a valid saved city can skip City Select.
4. **Use hub** returns to the configured hub, its live list and its account stats. Your
   approvals remain available for game servers on that list. A new or changed policy requires
   launcher review before admission. **My cities and sources** lets you forget an approval,
   remove an address, change subscriptions and check individual source failures.

Reviewing an entry sends no player identity. A locked server still answers status and can be
reviewed like any other: when you enter it, the game asks for its password with the masked
keyboard and sends it over TLS (room policy, CHANNEL2). Locking or unlocking an approved city
needs review again. A private
server is reachable by typed address or an existing approval. Private mode hides automatic
listings after status arrives. It does not control who can connect. Older endpoints without
STATUS still work through the original address setting and old login path.

## Sources and trust

The launcher merges address hints first, then merges verified aliases by the SHA-256 of the
TLS leaf public key (DER SubjectPublicKeyInfo). It shows every current source and keeps up to 32 original source labels with each
approved city. These historical labels in **My cities and sources** cannot authorize later
changes. Different keys for the same address block selection. A signed key must match before saving a
private endpoint's first certificate pin. The [certificate pin](../../port/game/common/net/README.md)
and the [player key](PLAYER_KEYS.md) are separate. Confirm a rotation with the operator
before forgetting a city or removing a private certificate pin.

While browsing, the launcher refreshes the hub, followed domains and signed lists every ten
minutes, sooner if a list expires. **Refresh** checks immediately. Only visible rows on the
current six-row page get a game STATUS request, on display and about every ten seconds.
Probing pauses while reading a policy or when the page is hidden. The displayed time measures
the status round trip after TLS negotiation. The launcher sends no UDP game pings.

Each independent source can surface servers that recommend up to eight more endpoints.
**Recommended by** names the referring server and the start of its TLS fingerprint. Saving
a recommendation never makes it a source of more recommendations. A separate listing or
typed address makes that endpoint an independent source.

The launcher stores up to 32 typed addresses, four DNS domains, four community publishers,
verified copies and 32 approved cities in `server-list.json` in the launcher data directory.
Removing a publisher stops checks and retains its serial history (up to 16 publisher keys,
including the official one). Expiry removes a source's authority. Explicitly saved cities
retain their pins. The [catalog](../../port/game/rac3-pal/docs/MP_PROTOCOL.md#launcher-catalog)
carries approved cities to the game. Removing one leaves the others in their original slots.

## Publishing a list

The built-in list uses the OpenRAC index minisign public key and the following mirror paths.

- `https://git.openrac.dev/OpenRAC/servers/raw/branch/main/servers.json`
- `https://raw.githubusercontent.com/OpenRAC/servers/main/servers.json`

The built-in publisher lists the approved ban list public keys in the
**trusted** minisign comment. Use the same keys as the hub's
`BAN_LIST_AUTHORITIES`, without issuer names, in a comma-separated list
of up to 32 lowercase hex keys. For example, sign with
`minisign -S -s publisher.key -m servers.json -t "openrac-ban-lists-v1=$KEY1,$KEY2"`.
Increment the serial even if only approvals change. A missing or invalid
approval list qualifies no server. The signed JSON format stays the same.

Each entry signed by the built-in publisher also needs a lowercase 64-digit
hex `banList` public key from those approvals, a `followedUntil` expiry in Unix seconds and an HTTPS
`deletionPolicy` address without credentials. The publisher verifies the
subscription and policy before signing. Clients hide incomplete entries and
check the deadline even on cached copies. Publish a higher serial without a
server to withdraw it. This gate covers only the built-in publisher.

Community publishers use their own signing keys. In **My cities and sources**, enter a
display name, a direct HTTPS JSON URL, an optional mirror and the base64 public key line
from `minisign.pub`. Verify that line independently. The two URLs for a publisher should
serve identical files. Sign the exact UTF-8 bytes and place the detached signature beside
the JSON at the same URL plus `.minisig`.

```json
{
  "format": "openrac-servers-1",
  "serial": 1,
  "expires": 1893456000,
  "servers": [
    {
      "name": "Example",
      "address": "game.example.org:7770",
      "key": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
    }
  ]
}
```

Replace the example key with the server's logged TLS public key SHA-256 in lowercase hex.
Use a positive, increasing integer serial and a future expiry in Unix seconds. Update the
serial on every edit, including expiry changes. Keep the list within 64 KiB and 128 entries,
each name within 32 UTF-8 bytes, and the signature within 4096 bytes. For example, run
`minisign -S -s publisher.key -m servers.json` offline. Publish only `servers.json` and
`servers.json.minisig`.

Clients send per-mirror ETags and recheck signatures even on cached or unchanged replies.
The highest valid unexpired serial wins. Rollbacks and different bodies at the same serial
cannot replace a verified copy. If the mirrors disagree at the same serial or go offline,
a last verified copy is usable only through its expiry.

## DNS and local play

**Add domain** opts that domain into DNS over HTTPS queries to Cloudflare. For
`example.org`, publish either or both of these records.

```dns
_openrac._tcp.example.org. 300 IN SRV 0 0 7770 game.example.org.
_openrac.example.org.      300 IN TXT "openrac=game.example.org:7770"
```

For LAN play advertise `_openrac._tcp.local` on the game host with a DNS-SD responder.
For example, run `dns-sd -R "Local game" _openrac._tcp local 7770` or
`avahi-publish-service "Local game" _openrac._tcp 7770`. The launcher sends an IPv4 mDNS
query and listens for unicast replies for 1.25 seconds. A LAN that filters multicast can
still use typed addresses. DNS records supply endpoints only. Every game query requires TLS.
