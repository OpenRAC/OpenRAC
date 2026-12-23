# Lobby integration for PAL and NTSC-U

Use these headers in `game/rac3-pal/host` from the game thread. Consume returned
arrays before the next network pump or action. The ordinary `mp_net_pump` advances
every wait. None of the getters requires a separate login.

## Rooms, chat and voice

`mp_rooms.h` exposes zero-based room indices and counts. Read `mp_rooms()` and
request `mp_room_join(index)`. Keep showing the confirmed room until the server
sends its replacement list. A zero count means no named rooms yet. Show
`notice` for a failed switch or unavailable whisper recipient.

Use `mp_room_players`, `mp_room_key`, `mp_room_friend` and `mp_room_lines` for
the selected audience. Cards obey sender privacy. The port derives joins and
departures by comparing rosters. A first roster does not announce every player.
`openrac_online.send` says a line or a quick message in the selected room, with the ordinary
chat checks and receiver-side filtering.
`mp_whisper(session, text)` also accepts a player from another room or game.
Only `mp_whispers` holds private lines. Use sender and destination together
to select a conversation. `mp_room_report(session, reason)` sends the selected
player's most recent 20 available evidence receipts on a secure link. Limit
the reason to 128 printable UTF-8 bytes.

Call `mp_room_refresh` after launcher friend or ignore changes. `mp_room_block`
also supports an in-session block by account or guest session. The server
checks both directions. Voice uses the existing microphone and local mute
controls. Call `mp_room_talk(1)` on press and `mp_room_talk(0)` on release
or focus loss. Lobby audio always uses push-to-talk, flat mode, a current
voice revision and authenticated UDP. The jitter buffer checks the projected
total including the newly arrived frame against 200 ms.

## Invitations and Quick Match

`mp_match.h` provides a server directory. Ask `mp_peers_ask(0)`, then read
`mp_peers(&count, &more)`. When more is set pass the last session as the
next cursor. A friend with a nonempty game code supports `mp_friend_join`.
Use `mp_invite` from a game and display `mp_invite_status`. Read `mp_inbox`
on each draw for countdowns and expiry. `mp_invite_answer(id, 0)` declines.
Accept with `mp_invite_answer(id, 1)` from the lobby. A one-use grant can
supply a private listing without adding it to the public browser. The
launcher's separate path still uses `mp_filters_invitation`, the reviewed
endpoint and the normal JOIN2 code/password checks.

`mp_quick_start` takes -1 for any mode, 0 for Siege, 1 for CTF or 2 for Deathmatch.
It requests a list within the ordinary two-second list budget. Reject unavailable,
locked, hidden, running, unsupported and undersized games. Rank the remainder by
estimated latency (500 ms when unknown), subtract 4 ms per free seat and 120 ms for
a friend in the directory or advert. Break ties by code. If none qualifies, create
a public Bakisi Isles game with up to eight seats. Any mode defaults to Siege.
Local block and card restrictions still apply.

All three join actions use `mp_match_state`. Draw the search, join or creation
step and allow `mp_match_cancel` while pending. After `MP_MATCH_READY`, pass
`world` to the usual Medius game join. The port has already received both
membership and seat assignments. It answers the guest join for that world without
a second admission. A failed check ends the attempt.

## Connection and browser

Use `mp_connection.h` for `mp_reconnect()` and `mp_reconnect_cancel()`. A drop
retains the original peer key, endpoint, session, clock and seats for up to
120 seconds. After a new HELLO and offer, the port sends the held id and token
instead of requesting a signature. During the wait gameplay sends are suppressed.
The server can elect a successor after 15 seconds. A changed roster and host
are applied together. The lobby waits for a replacement roster. Expiry, a
changed key or refusal ends the attempt. No token goes to another peer.

`mp_connection()` returns milliseconds to the server and current host. The
local host reads zero. A missing sample or loss percentage reads -1. Inbound
loss is missing divided by received plus missing, over the current secure UDP
generation. Each authenticated packet kind has its own sequence space. Late
accepted packets fill gaps. Read `udp`, `running`, `bound`, `state_relay` and
`state_healthy` separately. A bound socket can still require TCP movement
fallback. Show the TLS protocol and the SHA-256 leaf certificate fingerprint
separately from the SHA-256 public key pin.

Read `mp_servers` from `mp_servers.h`. Hub rows use negotiated WATCH updates.
`mp_servers_refresh` queues a TLS STATUS v2 query for each unlisted favourite
in the launcher's accepted catalog. A single worker pins the approved key and
measures the reply after TLS. Cancel outstanding updates with `mp_servers_cancel`.
Use `details` to distinguish old count-only rows. Modes are Siege 1, CTF 2 and
Deathmatch 4. An index of -1 identifies a favourite outside the current retail
city table. Open these through the approved launcher selection.

Friends here counts known, unblocked friends. The directory and current roster
supply observations on the connected server. `mp_server_presence` accepts
explicitly shared endpoint observations for other servers. They expire after
one minute. The launcher's online boolean alone supplies no location. Show
unknown for -1. A missing probe time is also -1.
