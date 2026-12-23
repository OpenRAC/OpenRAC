# Room filters and moderation

## Menu integration

Use [mp_filters.h](../host/mp_filters.h) and [mp_admin.h](../host/mp_admin.h) on the game thread. Snapshot pointers expire with the next reply, server change or role change. Retain a world id, session id or case id when opening a confirmation screen. Look it up again before sending.

* Call `mp_city_open()` when opening the city picker. The native city request also starts a sweep. Up to four workers time a connection without sending a login. The time includes address resolution and connection setup. `mp_city_measuring()` tells the menu when to refresh. `mp_city_sorted(row)` gives the original catalog index with unavailable cities last. `mp_city_ping(index)` returns milliseconds or -1. Keep the selected city by id as the order changes. Only the game server's measurements count for admission.
* Pass host 0 for the list or 1 for new-game settings. Iterate `mp_filter_count`, read `mp_filter_name` and `mp_filter_choice`, then resolve the selection with `mp_filter_value`. A null value ends a choice list. `mp_filter_step` accepts a direction and saves immediately to the game settings. `mp_filter_platforms`, `mp_filter_inputs` and `mp_filter_ping` expose masks and milliseconds. Zero ping means any. Keep at least one platform selected.
* `mp_filters_listing(world)` exposes the public rules, map, mode, voice mode, advertised latency and host card. Host input or platform -1 means private or absent. `mp_filter_joinable` and `mp_filter_reason` give the local decision. A password prompt is joinable. Hidden, locked and full are independent. Host settings use the locked and full row indices for visibility and idle removal. Passwords stay in the existing ephemeral forms.
* After changing the signed profile's blocks, call `mp_filters_refresh_blocks()` or pass up to 64 public roots to `mp_filters_profile`. The native block and unblock actions do this automatically. `mp_filters_blocked(session)` maps the current roster to the local block list. Blocking suppresses chat, voice and markers regardless of the browser setting.
* Draw the server badge from `mp_admin_role(session)`. Use `mp_admin_self()` to show server tools to `MP_ADMIN` and `MP_OWNER`. Test `mp_admin_powers(session) & (1u << operation)` before showing a player action. A missing bit or missing roster hides it. `mp_admin_game_mutes()` means both mutes last for this game and the length picker should be hidden. Use `mp_admin_team`, `mp_admin_kick`, `mp_admin_chat`, `mp_admin_voice`, `mp_admin_rename`, `mp_admin_ban` and `mp_admin_grant`. A kick is immediate. Show `mp_admin_ip_warning()` before an address or network ban.
* Iterate `mp_admin_reason` for both ready reasons and report categories. `mp_admin_length` gives the minute value and a short label. Zero is permanent, -1 ends the choices. `mp_report_player` accepts an optional note. Offer sharing unchecked only when `mp_report_issuer()` names a recipient. Explain that sharing sends the subject key, reason, note and selected chat and game observations.
* Call `mp_admin_ask(list, page)` with `MP_REPORTS`, `MP_GAMES` or `MP_BANS`, starting at page zero. Use `mp_admin_count` for the returned page and more flag and `mp_admin_item` for its rows. Honor the allowed flag on games and restrictions. Report rows identify reporter, player, reason, note, reporter accuracy, line count and whether states are attached. Call `mp_admin_evidence(id)` then read `mp_admin_detail(id)`. Compare the sender ids, observer and subject with the original report. Chat ages, server movement ages and sample ages are milliseconds before submission. Samples are observer data, never a server verdict.
* Request one case with `mp_admin_evidence(id)` and read `mp_admin_detail(id)`. Tab exposes them as `evidence` and `detail`. The borrowed detail is valid until the next request, response or access reset. A server integrity review has observer zero and no player evidence.
* Send `mp_admin_review(id, accept)`, `mp_admin_edit`, `mp_admin_lift`, `mp_admin_close` or `mp_admin_broadcast`. A nonzero send result means queued. The action result comes back asynchronously. Refresh the affected page after a decision.
* `mp_notice_sanction(index)` keeps the eight newest live or refused-login decisions across teardown. Read index zero first. Display action, author, reason, time left and the whole domain as text. Use `game_only` before interpreting seconds -1 as forever. Never turn message or appeal text into a link. `mp_notice_clear()` dismisses the list.

## Negotiation

The game link adds `EXT_ADMIN = 256` to the existing HELLO extension word. It requires TLS, `EXT_FILTERS` and `CLIENT_CHAT`. A supporting server appends version 1 and two unsigned 16-bit relay protocol bounds to its HELLO session id. Without this suffix use the existing layouts. A refusal carries `INCOMPATIBLE` and `update min max` or `server-old min max`. The client displays the relevant instruction. `mp_filter_protocol` exposes the accepted range.

All integers on these frames are big endian. A string uses the existing signed 16-bit byte length and UTF-8 bytes, with -1 for empty. Existing opaque Medius advert words remain little endian.

* CREATE2 adds u16 maximum combined RTT, u8 voice (0 off, 1 open, 2 team) and u8 idle removal immediately after the private key lists and before the password. Blocked keys never enter a listing.
* Each LIST2 policy suffix adds host platform and input (two u8, both 255 if hidden), u16 maximum RTT, u8 voice, u8 idle and u8 local refusal. Refusals 0 through 7 mean eligible, trust, platform, input, measuring, ping, protocol and width. The public flags also cover locked and full. Option 16 in GenericField3 is one-based. Selection 1 names map 40. GameLevel carries the lobby channel.
* PARTY ROLES carries a count, then session i32, powers u16, public root string and role u8 per member. The final fields are the optional sharing issuer and a u8 creator-mute flag for this viewer. The roles in order are player, host, creator, admin and owner. Operation numbers match the enum in `mp_admin.h`.

## Control frames

Packet 28 is ADMIN (`GAME_ADMIN` in Java, separate from the existing hub control packet). Packet 29 is SANCTION. Packet 31 is REPORT. These are reliable control frames. Unknown or partial replies never replace a snapshot.

| Packet and operation | Body after the operation byte |
| --- | --- |
| ADMIN 0 | Action u8, session i32, minutes i32, team u8 for a team change only, reason string. The reply is a success byte. |
| ADMIN 1, 2, 3 | Page u16 for reports, games or restrictions. Reply has page u16, more u8, count u8 and up to 16 rows. |
| ADMIN 4 | Case i32 and accept u8. |
| ADMIN 5, 6 | Close by game code string and reason, or broadcast a message string. |
| ADMIN 7, 8 | Restriction i32, minutes i32 and reason. Lift uses zero minutes. |
| ADMIN 9 | Server to client only. Game code string and team u8 for the local console in staging. |
| ADMIN 10 | Case i32. Reply includes case, observer, subject and generation as i32, slot u8, a counted u16 movement-age list, counted chat records with i32 age, u16 length and original CHAT2 bytes, then counted 20-byte states. Counts are u8. |
| ADMIN 11 | Server to client only with `EXT_VOICE_MUTE` (0x2000) and secure ADMIN. The i32 holds seconds left, zero to clear or -1 until lifted. Sent after HELLO, on resume and on changes. |
| SANCTION | Action u8, flags u8 (1 game only, 2 closing), seconds i32, author, reason and optional HTTPS appeal strings. Can precede HELLO on refusal. |
| REPORT 0 | Session i32, category u8, share u8, issuer string only if sharing, note string, u8 line count, each receipt i64 and u16-length CHAT2 record, generation i32, slot u8, count u8 and up to 60 compact states. |
| REPORT 1 | Generation i32, subject i32, slot u8 and one age-zero state. The server pairs the digest with recent admitted movement. |
| REPORT 2 | Session i32 and channel u8 of a rejected relay. A client complaint is attributed separately from the server's own checks. |

A state holds age u16, three positions u16 in 1/64 units, signed health i16 in hundredths, weapon, vehicle, context and flags u8, ammo mask and interval u16, damage and damage weapon u8. A health value of -32768 means unavailable. Report states run from oldest to newest. The report path never records voice.
