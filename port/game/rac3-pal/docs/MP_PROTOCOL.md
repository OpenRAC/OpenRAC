# Ratchet & Clank: Up Your Arsenal: online multiplayer protocol

See [Room filters and moderation](MP_MODERATION.md) for negotiated extensions to the lobby and control packets.

PAL disc (SCES-52456) unless marked; NTSC-U (SCUS-97353) notes where checked. Everything here comes
from the game's own binaries (the multiplayer executable I5BOOTN.ELF, unpacked, and the level
programs on the disc) and the rac3 decomp; no Sony SDK material. Every item carries our own name (see Naming); the public
Medius/DME/RT name appears only in the "Horizon name" column, next to the binary's evidence
(sizes, handlers, call sites). Markers, one per item: **V** verified in the code and seen in a
run of the port (its `OPENRAC_RAC3_NET_LOG` trace or the server's log), **C** read in the code
only (disassembly or the decomp's matched C), **I** inferred (section 6 gives each reason and a
plan to confirm it).

Contents:
- [Naming](#naming) (our id names, one prefix per layer)
- [RAC3 packet and capability table](#rac3-packet-and-capability-table)
- [Opcode index](#index) (every item, its layer, marker and section; V/C/I counts per layer)
1. Summary
2. The network stack
3. A full session (sequence diagram)
4. The protocol, layer by layer: [4.1 OpenRAC server wire](#l1), [4.2 SCE-RT frames](#l2),
   [4.3 Medius lobby](#l3), [4.4 DME](#l4), [4.5 in-game channels and net objects](#l5),
   [4.6 the port's payloads](#l6)
5. [Flows, roles and timing](#s5)
6. [What is still inferred, and how to confirm it](#s6); [6.1 the cross-check with Horizon](#s6-horizon)
7. What the port depends on (7.3: protocol findings that affect it)

**Names.** Every packet, frame and message carries our name, defined in [Naming](#naming); the
column "Horizon name" gives the public name only to recognise an item.

**Sources.** The binaries and the rac3 decomp; the OpenRAC server's README and enums; for
cross-checking only, the [Horizon Private Server](https://github.com/Horizon-Private-Server/horizon-server)
(MIT license; research only, no code copied; see [6.1](#s6-horizon)).

---

<a id="naming"></a>
## Naming

Every id of the protocol has one name: ALL UPPERCASE, words joined by underscores, a category
prefix for its layer, no mixed case. No prefix repeats a Sony-library or Horizon word. The same
names are the enumerators in `host/mp_protocol.h` and the code of `host/mp_net.c` and its parts (`mp_net_internal.h`); the old to new
mapping of every name is `names-map.tsv` next to this document.

| Layer | Prefix | Source of the value part | Example |
|---|---|---|---|
| 1 OpenRAC server wire | `PACKET_` + the packet id's name; `PARTY_` + the party opcode; `ERROR_` + the error reason; `DATAGRAM_` + the UDP kind; flag bits as the server names them (`FEATURE_`, `CLIENT_`, `LIST_`) | the server's own enums | `PACKET_RELAY`, `PARTY_SLOTS`, `ERROR_PARTY_FULL`, `DATAGRAM_BIND`, `FEATURE_REGIONS`, `CLIENT_SLOTS`, `LIST_ADVERTS` |
| 2 SCE-RT transport frames | `TRANSPORT_` | the frame's descriptive name | `TRANSPORT_TCP_CONNECT_REQUEST` |
| 3 Medius lobby exchanges | `LOBBY_` | the exchange's descriptive name | `LOBBY_LOGIN_REQUEST`, `LOBBY_GAME_REPORT`, `LOBBY_GAME_LIST_ENTRY` |
| 4 DME room messages | `ROOM_` | the message's descriptive name | `ROOM_JOIN_WELCOME`, `ROOM_OBJECT_STATE` |
| 5 in-game app channels | `CHANNEL_` (unused channels 6, 8, 13: `CHANNEL_UNUSED_6`, ...); the two net objects `OBJECT_` | the channel's descriptive name | `CHANNEL_ROOM_JOIN_REQUEST` = 16, `OBJECT_GAME_SETTINGS`, `OBJECT_PLAYER_DATA` |
| 6 the port's relay kinds | `RELAY_`; the advert payload `GAME_ADVERT` | the kind's descriptive name | `RELAY_ROOM_PACKET` = 1, `RELAY_OBJECT` = 2, `RELAY_OBJECT_RELEASE` = 3 |

- **Value part.** The descriptive name split word by word into UPPER_SNAKE: a request and its answer
  end in `_REQUEST` / `_ANSWER`, list replies in `_ENTRY`, unsolicited messages in `_NOTICE`;
  acronyms are one word (`TCP`, `UDP`, `ID`, `DNAS`). A name that already starts with its layer's
  word is not doubled (`LOBBY_CHAT_TOGGLE_REQUEST`, not `LOBBY_LOBBY_...`); layer 4 drops a leading DME word.
- **Wire values.** The game's fixed values stay explicit in the header: a lobby exchange is
  class << 8 | type (`LOBBY_SESSION_OPEN_REQUEST` = 0x103), channels are 0..19, RT frames 0x00..0x1E.
- **Collisions.** None between layers (the prefixes differ). Two names needed a word of their own: the
  class-4 answer of `LOBBY_LADDER_STATS_WRITE_REQUEST` is `LOBBY_LADDER_STATS_WRITE_ANSWER_EXT`
  (0x40C; the class-1 answer 0x1CF keeps `LOBBY_LADDER_STATS_WRITE_ANSWER`), and the two RT frames
  that share id 0x1D are `TRANSPORT_MEMORY_QUERY_REQUEST` and `TRANSPORT_MEMORY_QUERY_ANSWER`.
- **The game's own strings.** The net objects' type strings tNW_GameSettings and tNW_PlayerData
  are quoted only as references: they are the game's data, the names above are ours.
- **Not renamed.** Fields, status codes and enum values of the public lobby structs (SessionKey,
  StatusCode, NoResult, JoinedChatWorld ...), the library's function names, and the server's Java
  class and method names stay as they are: they are the evidence being described, not our protocol names.

---

<a id="index"></a>
## Opcode index

Every item of the six layers, in order. Markers as above; the link goes to the item's table.

Counts per layer:

| Layer | V | C | I | Items |
|---|---|---|---|---|
| 1 OpenRAC server | 15 | 52 | 0 | 67 |
| 2 SCE-RT | 0 | 31 | 0 | 31 |
| 3 Medius | 28 | 54 | 0 | 82 |
| 4 DME | 0 | 23 | 0 | 23 |
| 5 In game | 5 | 17 | 0 | 22 |
| 6 Port relay | 3 | 8 | 0 | 11 |

| Layer | Id | Name | Mark | Section |
|---|---|---|---|---|
| 1 OpenRAC server | 0 | `PACKET_HELLO` | V | [4.1](#l1) |
| 1 OpenRAC server | 1 | `PACKET_PARTY` | V | [4.1](#l1) |
| 1 OpenRAC server | 2 | `PACKET_CHAT` | C | [4.1](#l1) |
| 1 OpenRAC server | 3 | `PACKET_DATA` | C | [4.1](#l1) |
| 1 OpenRAC server | 4 | `PACKET_ERROR` | C | [4.1](#l1) |
| 1 OpenRAC server | 5 | `PACKET_TIME` | V | [4.1](#l1) |
| 1 OpenRAC server | 6 | `PACKET_UDP` | V | [4.1](#l1) |
| 1 OpenRAC server | 7 | `PACKET_RELAY` | V | [4.1](#l1) |
| 1 OpenRAC server | 8 | `PACKET_REGIONS` | V | [4.1](#l1) |
| 1 OpenRAC server | 9 | `PACKET_REGISTER` | V | [4.1](#l1) |
| 1 OpenRAC server | 10 | `PACKET_UI` | C | [4.1](#l1) |
| 1 OpenRAC server | 11 | `PACKET_HUB` | C | [4.1](#l1) |
| 1 OpenRAC server | 12 | `PACKET_SERVERS` | C | [4.1](#l1) |
| 1 OpenRAC server | 13 | `PACKET_ACCOUNT` | C | [4.1](#l1-account) |
| 1 OpenRAC server | 14 | `PACKET_STATS` | C | [4.1](#l1) |
| 1 OpenRAC server | 15 | `PACKET_INTEGRITY` | C | [4.1](#game-data-check) |
| 1 OpenRAC server | 16 | `PACKET_STATUS` | C | [4.1](#server-status-packet-16) |
| 1 OpenRAC server | 17 | `PACKET_CHAT2` | C | [4.1](#text-chat-and-player-cards) |
| 1 OpenRAC server | 18 | `PACKET_CARD` | C | [4.1](#text-chat-and-player-cards) |
| 1 OpenRAC server | 19 | `PACKET_ROSTER` | C | [4.1](#text-chat-and-player-cards) |
| 1 OpenRAC server | 20 | `PACKET_SECURE_UDP` | C | [4.1](#secure-udp-and-party-voice) |
| 1 OpenRAC server | 21 | `PACKET_VOICE_ROSTER` | C | [4.1](#secure-udp-and-party-voice) |
| 1 OpenRAC server | 22 | `PACKET_RELAY_STATE` | C | [4.1](#rac3-movement-over-secure-udp) |
| 1 OpenRAC server | 23 | `PACKET_STATE_GENERATION` | C | [4.1](#rac3-movement-over-secure-udp) |
| 1 OpenRAC server | 24 | `PACKET_PING` | C | [4.1](#reliable-team-pings) |
| 1 OpenRAC server | 25 | `PACKET_RESULTS` | C | [Signed results](#signed-rac3-results) |
| 1 OpenRAC server | PARTY 0 | `PARTY_CREATE` | V | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 1 | `PARTY_JOIN` | V | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 2 | `PARTY_LEAVE` | V | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 3 | `PARTY_INFO` | V | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 4 | `PARTY_JOINED` | V | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 5 | `PARTY_LEFT` | C | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 6 | `PARTY_END` | C | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 7 | `PARTY_FIND` | C | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 8 | `PARTY_LIST` | V | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 9 | `PARTY_HOST_CHANGED` | C | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 10 | `PARTY_RESUME` | C | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 11 | `PARTY_KICK` | C | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 12 | `PARTY_KICKED` | C | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 13 | `PARTY_ADVERT` | V | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 14 | `PARTY_SLOTS` | V | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 15 | `PARTY_STATE` | C | [4.1](#l1-party) |
| 1 OpenRAC server | PARTY 16 | `PARTY_LOADING` | C | [4.1](#l1-party) |
| 1 OpenRAC server | ERROR 0 | `ERROR_PARTY_NOT_FOUND` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 1 | `ERROR_PARTY_FULL` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 2 | `ERROR_ALREADY_IN_PARTY` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 3 | `ERROR_NOT_IN_PARTY` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 4 | `ERROR_NOT_HOST` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 5 | `ERROR_RESUME_REFUSED` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 6 | `ERROR_OTHER_GAME` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 7 | `ERROR_REGION_KEY` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 8 | `ERROR_HUB_FULL` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 9 | `HUB_ERROR_WRONG_PASSWORD` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 10 | `ERROR_INVALID_ACCOUNT` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 11 | `ERROR_SESSION_INVALID` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 12 | `ERROR_TRY_LATER` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 13 | `ERROR_NOT_LOGGED_IN` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 14 | `ERROR_MATCH_STARTED` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 15 | `ERROR_INCOMPATIBLE` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 16 | `ERROR_ALREADY_PLAYING` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 17 | `ERROR_MODS` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 18 | `ERROR_GAME_DATA` | C | [4.1](#l1-error) |
| 1 OpenRAC server | ERROR 24 | `ERROR_ADDRESS_LIMIT` | C | [4.1](#l1-error) |
| 1 OpenRAC server | UDP 0 | `DATAGRAM_BIND` | C | [4.1](#l1-udp) |
| 1 OpenRAC server | UDP 1 | `DATAGRAM_STATE` | C | [4.1](#l1-udp) |
| 1 OpenRAC server | Secure UDP 0 | `BIND` | C | [4.1](#secure-udp-and-party-voice) |
| 1 OpenRAC server | Secure UDP 1 | `VOICE` | C | [4.1](#secure-udp-and-party-voice) |
| 1 OpenRAC server | Secure UDP 2 | `RELAY_STATE` | C | [4.1](#rac3-movement-over-secure-udp) |
| 1 OpenRAC server | Secure UDP 3 | `STATUS` | C | [4.1](#secure-udp-and-party-voice) |
| 2 SCE-RT | 0x00 | `TRANSPORT_TCP_CONNECT_REQUEST` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x01 | `TRANSPORT_DISCONNECT_NOTICE` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x02 | `TRANSPORT_SEND_TO_WORLD` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x03 | `TRANSPORT_SEND_TO_CLIENT` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x04 | `TRANSPORT_SEND_TO_CLIENT_LIST` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x05 | `TRANSPORT_ECHO` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x06 | `TRANSPORT_CONNECT_REFUSED` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x07 | `TRANSPORT_TCP_CONNECT_ACCEPTED` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x08 | `TRANSPORT_CLIENT_CONNECTED_NOTICE` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x09 | `TRANSPORT_CLIENT_DISCONNECTED_NOTICE` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x0A | `TRANSPORT_FROM_SERVER` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x0B | `TRANSPORT_SEND_TO_SERVER` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x0C | `TRANSPORT_UDP_APP_MESSAGE` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x0D | `TRANSPORT_RECEIVE_FLAGS_SET` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x0E | `TRANSPORT_AGGREGATION_TIME_SET` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x0F | `TRANSPORT_FLUSH_ALL` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x10 | `TRANSPORT_FLUSH_TO_CLIENT` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x11 | `TRANSPORT_FORCED_DISCONNECT` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x12 | `TRANSPORT_CLIENT_PUBLIC_KEY` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x13 | `TRANSPORT_PEER_KEY` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x14 | `TRANSPORT_WORLD_KEY` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x15 | `TRANSPORT_TCP_CONNECT_WITH_UDP_REQUEST` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x16 | `TRANSPORT_UDP_HELLO` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x17 | `TRANSPORT_UDP_READY` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x18 | `TRANSPORT_UDP_SERVER_ADDRESS` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x19 | `TRANSPORT_UDP_ACCEPTED` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x1A | `TRANSPORT_CONNECT_COMPLETE` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x1B | `TRANSPORT_PEER_KEY_RELAY` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x1C | `TRANSPORT_SERVER_TEXT_NOTICE` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x1D | `TRANSPORT_MEMORY_QUERY_REQUEST / TRANSPORT_MEMORY_QUERY_ANSWER` | C | [4.2](#l2-ids) |
| 2 SCE-RT | 0x1E | `TRANSPORT_MEMORY_WRITE` | C | [4.2](#l2-ids) |
| 3 Medius | 1/0x00 → none | `LOBBY_GAME_REPORT` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x01 → none | `LOBBY_PLAYER_STATS_REPORT` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x02 → none | `LOBBY_GAME_LEAVE_REPORT` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x03 → 1/0x04 | `LOBBY_SESSION_OPEN_REQUEST / LOBBY_SESSION_OPEN_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x05 → 1/0x06 | `LOBBY_SESSION_CLOSE_REQUEST / LOBBY_SESSION_CLOSE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x07 → 1/0x08 | `LOBBY_LOGIN_REQUEST / LOBBY_LOGIN_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x11 → 1/0x12 | `LOBBY_CAREER_STATS_UPLOAD_REQUEST / LOBBY_CAREER_STATS_UPLOAD_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x15 → 1/0x16 | `LOBBY_LOGOUT_REQUEST / LOBBY_LOGOUT_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x17 → 1/0x18 | `LOBBY_ACCOUNT_ID_REQUEST / LOBBY_ACCOUNT_ID_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x1B → 1/0x1C | `LOBBY_KEEP_ALIVE_REQUEST / LOBBY_KEEP_ALIVE_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x1F → 1/0x20 | `LOBBY_SELF_HOSTED_GAME_CREATE_REQUEST / LOBBY_SELF_HOSTED_GAME_CREATE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x25 → 1/0x26 | `LOBBY_CHANNEL_JOIN_REQUEST / LOBBY_CHANNEL_JOIN_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x2F → 1/0x30 | `LOBBY_GAME_PLAYER_LIST_REQUEST / LOBBY_GAME_PLAYER_LIST_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x31 → 1/0x32 | `LOBBY_ACCOUNT_INFO_REQUEST / LOBBY_ACCOUNT_INFO_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x33 → 1/0x34 | `LOBBY_GAME_INFO_REQUEST / LOBBY_GAME_INFO_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x35 → 1/0x36 | `LOBBY_CHANNEL_INFO_REQUEST / LOBBY_CHANNEL_INFO_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x39 → 1/0x3A | `LOBBY_PLAYER_FIND_REQUEST / LOBBY_PLAYER_FIND_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x3B → none | `LOBBY_CHAT_LINE` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x3F → 1/0x40 | `LOBBY_BUDDY_ADD_REQUEST / LOBBY_BUDDY_ADD_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x41 → 1/0x42 | `LOBBY_BUDDY_REMOVE_REQUEST / LOBBY_BUDDY_REMOVE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x47 → 1/0x48 | `LOBBY_LICENCE_TEXT_REQUEST / LOBBY_LICENCE_TEXT_PART` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x49 → none | `LOBBY_PRESENCE_UPDATE` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x4B → 1/0x4D | `LOBBY_NEWS_REQUEST / LOBBY_NEWS_ENTRY` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x4C → 1/0x4D | `LOBBY_ALL_NEWS_REQUEST / LOBBY_NEWS_ENTRY` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x4E → 1/0x4F | `LOBBY_GAME_LIST_FILTER_ADD_REQUEST / LOBBY_GAME_LIST_FILTER_ADD_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x50 → 1/0x51 | `LOBBY_GAME_LIST_FILTER_REMOVE_REQUEST / LOBBY_GAME_LIST_FILTER_REMOVE_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x54 → 1/0x55 | `LOBBY_CLAN_CREATE_REQUEST / LOBBY_CLAN_CREATE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x56 → 1/0x57 | `LOBBY_CLAN_DISBAND_REQUEST / LOBBY_CLAN_DISBAND_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x58 → 1/0x59 | `LOBBY_CLAN_BY_ID_REQUEST / LOBBY_CLAN_BY_ID_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x5A → 1/0x5B | `LOBBY_CLAN_BY_NAME_REQUEST / LOBBY_CLAN_BY_NAME_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x5C → 1/0x5D | `LOBBY_CLAN_LEADER_TRANSFER_REQUEST / LOBBY_CLAN_LEADER_TRANSFER_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x60 → 1/0x61 | `LOBBY_CLAN_MEMBER_REMOVE_REQUEST / LOBBY_CLAN_MEMBER_REMOVE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x62 → 1/0x63 | `LOBBY_CLAN_INVITE_REQUEST / LOBBY_CLAN_INVITE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x64 → 1/0x65 | `LOBBY_CLAN_INVITATION_LIST_REQUEST / LOBBY_CLAN_INVITATION_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x66 → 1/0x67 | `LOBBY_CLAN_INVITATION_REPLY_REQUEST / LOBBY_CLAN_INVITATION_REPLY_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x68 → 1/0x69 | `LOBBY_CLAN_INVITATION_REVOKE_REQUEST / LOBBY_CLAN_INVITATION_REVOKE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x6A → 1/0x6B | `LOBBY_CLAN_CHALLENGE_REQUEST / LOBBY_CLAN_CHALLENGE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x6C → 1/0x6D | `LOBBY_CLAN_MESSAGE_LIST_REQUEST / LOBBY_CLAN_MESSAGE_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x6E → 1/0x6F | `LOBBY_CLAN_MESSAGE_POST_REQUEST / LOBBY_CLAN_MESSAGE_POST_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x70 → 1/0x71 | `LOBBY_CLAN_MESSAGE_EDIT_REQUEST / LOBBY_CLAN_MESSAGE_EDIT_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x72 → 1/0x73 | `LOBBY_CLAN_MESSAGE_DELETE_REQUEST / LOBBY_CLAN_MESSAGE_DELETE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x74 → 1/0x75 | `LOBBY_CLAN_CHALLENGE_REPLY_REQUEST / LOBBY_CLAN_CHALLENGE_REPLY_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x76 → 1/0x77 | `LOBBY_CLAN_CHALLENGE_REVOKE_REQUEST / LOBBY_CLAN_CHALLENGE_REVOKE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x78 → 1/0x79 | `LOBBY_CLAN_CHALLENGE_HISTORY_REQUEST / LOBBY_CLAN_CHALLENGE_HISTORY_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x7A → 1/0x7B | `LOBBY_CLAN_INVITATIONS_SENT_REQUEST / LOBBY_CLAN_INVITATIONS_SENT_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x7C → 1/0x7D | `LOBBY_MY_CLAN_REQUEST / LOBBY_MY_CLAN_ENTRY` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x7E → 1/0x7F | `LOBBY_CLAN_ALL_MESSAGES_REQUEST / LOBBY_CLAN_ALL_MESSAGES_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x82 → 1/0x83 | `LOBBY_CLAN_CHALLENGE_LIST_REQUEST / LOBBY_CLAN_CHALLENGE_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x84 → 1/0x85 | `LOBBY_CLAN_STATS_UPLOAD_REQUEST / LOBBY_CLAN_STATS_UPLOAD_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x88 → 1/0x89 | `LOBBY_WORLD_SECURITY_REQUEST / LOBBY_WORLD_SECURITY_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x8C → 1/0x8D | `LOBBY_CITY_LIST_REQUEST / LOBBY_CITY_LIST_ENTRY` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x96 → 1/0x97 | `LOBBY_CHAT_TOGGLE_REQUEST / LOBBY_CHAT_TOGGLE_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x98 → 1/0x99 | `LOBBY_CHAT_TEXT_CHECK_REQUEST / LOBBY_CHAT_TEXT_CHECK_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xA3 → 1/0xA4 | `LOBBY_LOCALE_SET_REQUEST / LOBBY_LOCALE_SET_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xA5 → 1/0xA6 | `LOBBY_FILE_CREATE_REQUEST / LOBBY_FILE_CREATE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xA7 → 1/0xA9 | `LOBBY_FILE_UPLOAD_REQUEST / LOBBY_FILE_CHUNK_REQUEST` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xA8 → none | `LOBBY_FILE_CHUNK` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xAA → 1/0xAB | `LOBBY_FILE_CLOSE_REQUEST / LOBBY_FILE_CLOSE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xAC → 1/0xAD | `LOBBY_FILE_DOWNLOAD_REQUEST / LOBBY_FILE_DOWNLOAD_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xC0 → 1/0xC1 | `LOBBY_IGNORE_LIST_REQUEST / LOBBY_IGNORE_LIST_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xC2 → 1/0xC3 | `LOBBY_IGNORE_ADD_REQUEST / LOBBY_IGNORE_ADD_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xC4 → 1/0xC5 | `LOBBY_IGNORE_REMOVE_REQUEST / LOBBY_IGNORE_REMOVE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xD2 → 1/0xD3 | `LOBBY_CLAN_LADDER_REQUEST / LOBBY_CLAN_LADDER_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xD6 → 1/0xD7 | `LOBBY_BUDDY_LIST_REQUEST / LOBBY_BUDDY_LIST_ENTRY` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xDA → 1/0xDB | `LOBBY_CLAN_MEMBER_LIST_REQUEST / LOBBY_CLAN_MEMBER_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xDC → 1/0xDD | `LOBBY_CHANNEL_PLAYER_LIST_REQUEST / LOBBY_CHANNEL_PLAYER_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xEA → 1/0xEB | `LOBBY_GAME_LIST_REQUEST / LOBBY_GAME_LIST_ENTRY` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xF1 → 1/0xF2 | `LOBBY_LADDER_POSITION_REQUEST / LOBBY_LADDER_POSITION_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xF3 → 1/0x24 | `LOBBY_GAME_JOIN_REQUEST / LOBBY_GAME_JOIN_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 1/0xF4 → 1/0x1E | `LOBBY_GAME_CREATE_REQUEST / LOBBY_GAME_CREATE_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 4/0x0A → none | `LOBBY_DNAS_SIGNATURE_REPORT` | C | [4.3](#l3-exchanges) |
| 3 Medius | 4/0x0B → 1/0xCF or 4/0x0C | `LOBBY_LADDER_STATS_WRITE_REQUEST / LOBBY_LADDER_STATS_WRITE_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 4/0x0D → 4/0x0E | `LOBBY_LADDER_STATS_READ_REQUEST / LOBBY_LADDER_STATS_READ_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 4/0x0F → 1/0xF0 | `LOBBY_LADDER_PAGE_REQUEST / LOBBY_LADDER_PAGE_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 4/0x12 → 4/0x13 | `LOBBY_CHANNEL_FILTER_SET_REQUEST / LOBBY_CHANNEL_FILTER_SET_ANSWER` | V | [4.3](#l3-exchanges) |
| 3 Medius | 4/0x14 → 1/0x22 | `LOBBY_CHANNEL_CREATE_REQUEST / LOBBY_CHANNEL_CREATE_ANSWER` | C | [4.3](#l3-exchanges) |
| 3 Medius | 4/0x15 → 1/0xED | `LOBBY_CHANNEL_LIST_REQUEST / LOBBY_CHANNEL_LIST_ENTRY` | C | [4.3](#l3-exchanges) |
| 3 Medius | 1/0x3C | `LOBBY_CHAT_LINE_NOTICE` | C | [4.3](#l3-unsolicited) |
| 3 Medius | 1/0x4A | `LOBBY_SERVER_ERROR_NOTICE` | C | [4.3](#l3-unsolicited) |
| 3 Medius | 1/0x9A | `LOBBY_GAME_WORLD_ID_CHANGED_NOTICE` | C | [4.3](#l3-unsolicited) |
| 3 Medius | 4/0x17 | `LOBBY_BINARY_MESSAGE_NOTICE` | C | [4.3](#l3-unsolicited) |
| 3 Medius | 4/0x06 | `LOBBY_BUDDY_ADDED_NOTICE` | C | [4.3](#l3-unsolicited) |
| 4 DME | 0x00 | `ROOM_SERVER_VERSION_NOTICE` | C | [4.4](#l4-ids) |
| 4 DME | 0x01 | `ROOM_PING` | C | [4.4](#l4-ids) |
| 4 DME | 0x02 | `ROOM_FRAGMENT` | C | [4.4](#l4-ids) |
| 4 DME | 0x03 | `ROOM_OBJECT_FIELD_UPDATE` | C | [4.4](#l4-ids) |
| 4 DME | 0x04 | `ROOM_OBJECT_STATE` | C | [4.4](#l4-ids) |
| 4 DME | 0x05 | `ROOM_STREAM_CLOSE` | C | [4.4](#l4-ids) |
| 4 DME | 0x09 | `ROOM_JOIN_WELCOME` | C | [4.4](#l4-ids) |
| 4 DME | 0x0A | `ROOM_OBJECT_DESTROYED` | C | [4.4](#l4-ids) |
| 4 DME | 0x0B | `ROOM_OBJECT_OWNERSHIP_REQUEST` | C | [4.4](#l4-ids) |
| 4 DME | 0x0C | `ROOM_OBJECT_OWNERSHIP_ANSWER` | C | [4.4](#l4-ids) |
| 4 DME | 0x0D | `ROOM_OBJECT_RELEASED` | C | [4.4](#l4-ids) |
| 4 DME | 0x0E | `ROOM_STREAM_CHUNK` | C | [4.4](#l4-ids) |
| 4 DME | 0x0F | `ROOM_CLIENT_RECORD` | C | [4.4](#l4-ids) |
| 4 DME | 0x10 | `ROOM_PEER_HELLO` | C | [4.4](#l4-ids) |
| 4 DME | 0x12 | `ROOM_CLIENT_LEAVING` | C | [4.4](#l4-ids) |
| 4 DME | 0x13 | `ROOM_SERVER_LIST_QUERY` | C | [4.4](#l4-ids) |
| 4 DME | 0x14 | `ROOM_SERVER_LIST_ANSWER` | C | [4.4](#l4-ids) |
| 4 DME | 0x15 | `ROOM_SESSION_JOIN_REQUEST` | C | [4.4](#l4-ids) |
| 4 DME | 0x16 | `ROOM_CLIENT_STATUS` | C | [4.4](#l4-ids) |
| 4 DME | 0x17 | `ROOM_JOIN_ORDER` | C | [4.4](#l4-ids) |
| 4 DME | 0x18 | `ROOM_VOICE_STREAM_SETUP` | C | [4.4](#l4-ids) |
| 4 DME | 0x19 | `ROOM_LAN_FIND_REQUEST` | C | [4.4](#l4-ids) |
| 4 DME | 0x1A | `ROOM_LAN_FIND_ANSWER` | C | [4.4](#l4-ids) |
| 5 In game | 0 (0x002405A8) | `CHANNEL_PLAYER_STATE_CHANGE` | C | [4.5](#l5) |
| 5 In game | 1 (0x002405AC) | `CHANNEL_DAMAGE_EVENT` | C | [4.5](#l5) |
| 5 In game | 2 (0x002405B0) | `CHANNEL_PROXIMITY_TRIGGER` | C | [4.5](#l5) |
| 5 In game | 3 (0x002405B4) | `CHANNEL_VEHICLE_UPDATE` | C | [4.5](#l5) |
| 5 In game | 4 (0x002405B8) | `CHANNEL_PLAYER_KILLED` | C | [4.5](#l5) |
| 5 In game | 5 (0x002405BC) | `CHANNEL_MATCH_STATE` | C | [4.5](#l5) |
| 5 In game | 6 (0x002405C0) | `CHANNEL_UNUSED_6` | C | [4.5](#l5) |
| 5 In game | 7 (0x002405C4) | `CHANNEL_UNIT_MESSAGE` | C | [4.5](#l5) |
| 5 In game | 8 (0x002405C8) | `CHANNEL_UNUSED_8` | C | [4.5](#l5) |
| 5 In game | 9 (0x002405CC) | `CHANNEL_PLAYER_STATE_STREAM` | C | [4.5](#l5) |
| 5 In game | 10 (0x002405D0) | `CHANNEL_PLAYER_SPAWN` | C | [4.5](#l5) |
| 5 In game | 11 (0x002405D4) | `CHANNEL_OBJECT_LINK` | C | [4.5](#l5) |
| 5 In game | 12 (0x002405D8) | `CHANNEL_DELAYED_DIRECTED_MESSAGE` | C | [4.5](#l5) |
| 5 In game | 13 (0x002405DC) | `CHANNEL_UNUSED_13` | C | [4.5](#l5) |
| 5 In game | 14 (0x002405E0) | `CHANNEL_WEAPON_FIRE` | C | [4.5](#l5) |
| 5 In game | 15 (0x002405E4) | `CHANNEL_KNOCKBACK` | C | [4.5](#l5) |
| 5 In game | 16 (0x00240648) | `CHANNEL_ROOM_JOIN_REQUEST` | V | [4.5](#l5) |
| 5 In game | 17 (0x00240640) | `CHANNEL_SLOT_UPDATE` | V | [4.5](#l5) |
| 5 In game | 18 (0x0024064C) | `CHANNEL_ROOM_JOIN_ANSWER` | V | [4.5](#l5) |
| 5 In game | 19 (0x00240644) | `CHANNEL_TALKING_FLAG` | V | [4.5](#l5) |
| 5 In game | — | `OBJECT_PLAYER_DATA` (the game's string "tNW_PlayerData" at 0x00241678; type var 0x0024063C) | C | [4.5](#l5-objects) |
| 5 In game | — | `OBJECT_GAME_SETTINGS` (the game's string "tNW_GameSettings" at 0x00241688; type var 0x00240638) | V | [4.5](#l5-objects) |
| 6 Port relay | 1 | `RELAY_ROOM_PACKET` | V | [4.6](#l6) |
| 6 Port relay | 2 | `RELAY_OBJECT` | V | [4.6](#l6) |
| 6 Port relay | 3 | `RELAY_OBJECT_RELEASE` | C | [4.6](#l6) |
| 6 Port relay | 4 | `RELAY_OBJECT_WIDE` | C | [4.6](#l6) |
| 6 Port relay | 5 | `RELAY_MATCH_END_WIDE` | C | [4.6](#l6) |
| 6 Port relay | 6 | `RELAY_ROOM_STATE` | C | [4.6](#l6) |
| 6 Port relay | 7 | `RELAY_ROOM_REQUEST` | C | [4.6](#l6) |
| 6 Port relay | 8 | `RELAY_REPLAY` | C | [4.6](#l6) |
| 6 Port relay | 9 | `RELAY_KINDS` | C | [4.6](#l6) |
| 6 Port relay | 10 | `RELAY_TYPED` | C | [4.6](#l6) |
| 11 | `RELAY_WORLD_REQUEST` | u32 request number | A [late player](#late-joins) asks the host for the match. |
| 12 | `RELAY_WORLD` | u32 request number, u8 part, u8 parts, then a part of the match | The host's answer, to that player only. |
| 6 Port relay | — | `GAME_ADVERT` | V | [4.6](#l6) |

---

## 1. Summary

- **Where the code is.** I5BOOTN.ELF is i5bootn's loader carrying a WAD-packed game: an engine core
  at 0x00118E80-0x0019D550 (the same SDK build as the boot program's, plus all the network
  libraries), the front end at 0x0027B100, and the multiplayer levels' programs loaded at 0x00241A00:
  **level 39** is the multiplayer menus and the whole online lobby (and the DNAS library, 112
  encrypted blocks), levels 40-49 the online/LAN maps, 50-55 split screen. The PAL catalogue currently ends at 53.
- **Libraries** (version strings in core.rdata): SCE-RT `rt_comm` 2.7.0, `rt_msg_client` 2.7.2,
  `rt_udp` 2.7.5 with `rt_p2p`, `rt_crypt` 2.7.0 (an RC4 variant, SHA1, 512-bit RSA), `rt_upnp`
  1.01, **Medius client 2.7.1** (lobby), **DME 2.7.10** (game rooms, net objects, StreamMedia
  voice), `libnetb` 2.00.0014 over the IOP's LIBNET, `ezNetCnf`/`ezNetCtl` (network configuration),
  the DNAS 2 client, Nellymoser voice, USB keyboard (lgkbm) and headset (lgaud).
- **Servers.** Medius authentication on `randc3-master.online.scee.com:10075` (PAL; the Australian
  `randc3-prod.rt.au.playstation.com` when the network profile says so); the lobby and channel
  servers come back in the login and join-channel replies; DNAS on `gate1.eu.dnas.playstation.org`
  and `ts01.eu.dnas.playstation.org`. ApplicationID 10683 (PAL) / 10684 (NTSC-U).
- **Topology.** Client-server through a DME world: every game message travels as an RT app message
  to the DME server, which forwards it to one client or all (`TRANSPORT_SEND_TO_CLIENT` / `TRANSPORT_SEND_TO_WORLD`). The game creates its worlds with host type 4 (*ClientServerAuxUDP*) or 0
  (*ClientServer*); the library's P2P paths exist but are dormant (`RATCHET3_LOBBY_USE_P2P` is parsed
  from a lobby announcement and ignored). Inside the world, one console is the **game host**, elected
  by DME. It publishes `OBJECT_GAME_SETTINGS` and controls admissions and the match clock.
  Each console publishes its own `OBJECT_PLAYER_DATA`, input stream and events. The game assigns
  unit ownership across clients. A missing hero can prevent the unit system from starting.
- **Reliability.** Retail selects the alternate transport only when active in mode 1 and
  `(kind & 0x50) == 0`. The port preserves these flags and limits [secure UDP](#rac3-movement-over-secure-udp) to validated channel 9.
- **Rates.** At 60 Hz on both port releases, channel 9 normally emits 15 packets per second
  per local player, with an extension on every fifth packet. Channel 7 flushes at most five
  messages every 15 frames. The game flags host silence after 1.2 s and reports every 15 s.

## 2. The network stack

```
 level 39 lobby screens (Ratchet3 code)            map programs 40-53 (game code)
        |  MediusXxx(req, cb, ud)                          |  16 app channels + 4 net-object channels
        v                                                  v
 Medius client 2.7.1 (0x17CD78-0x183C40)          DME 2.7.10 (0x14A440-0x150600, 0x16EAF0-0x174700)
   request -> MediusSendLobbyMessage 0x17DFA8         dme_send_app 0x14AD08 -> 0x14CB98
   reply   <- dispatcher 0x152FB8 (class,type)        receive 0x14CE48 -> dispatcher 0x152FB8 (class 2, id)
        \___________________ both on DME connections (0x14ADD0) ___________________/
                                    |
                     rt_msg_client 2.7.2 (table 0x1D7E30): RT frames, crypto, aux UDP
                                    |
                     rt_comm platform sockets (table 0x1D3970, 25 slots)
                                    |
                     libnetb (command ring to the IOP) -> LIBNET.IRX / INET / SMAP / DEV9 (IOP)
 DNAS 2 (level 39) -> its own BSD shim (level 39 0x5187D0..) -> libnet RPC -> LIBNET.IRX
 ezNetCnf / ezNetCtl (core 0x136D40..0x137700) -> RPC 0x75499128 / 0x75488909 -> NETCNF / INETCTL
```

## 3. A full session

```
 Console A (host)                    Retail servers                       Console B
 ----------------                    --------------                       ---------
 MULTIPLAYER > ONLINE PLAY
 profile + network configuration (memory card: the game's net.bin profiles, BWNETCNF)
 ezNetCnfGetCombinationList/GetProperties/SetProperties/UpInterface;
 poll ezNetCtlGetStatus until +0x30 == 5 (30 s)          [L39 0x67D758]
 DNAS: init, auth, poll status until type 5  ---HTTP POST--> gate1/ts01.eu.dnas   [L39 0x67ABC8]
 resolver thread: randc3-master -> IP        ---DNS------>                        [L39 0x67A7E0]
 net_lib_start: DME, rt_msg, rt_crypt, Medius init       [0x198478 -> 0x198690]
 MediusConnect(auth, 10075)  ===RT 0x15/0x07/0x18/0x16/0x19/0x17/0x1A===> MAS
 LOBBY_SESSION_OPEN_REQUEST 1/0x03 ----------------------------------> MAS
                     <----------------------------------  1/0x04 LOBBY_SESSION_OPEN_ANSWER (SessionKey)
 LOBBY_LOCALE_SET_REQUEST 1/0xA3 / LOBBY_LOCALE_SET_ANSWER 1/0xA4
 LOBBY_DNAS_SIGNATURE_REPORT 4/0x0A (no reply)
 LOBBY_LOGIN_REQUEST 1/0x07 (name, password) -----------------> MAS
                     <----------------------------------  1/0x08 LOBBY_LOGIN_ANSWER (AccountID + lobby NetConnectionInfo)
 MediusDisconnect; MediusConnect(lobby)  =============> MLS
 LOBBY_PRESENCE_UPDATE(JoinedChatWorld) 1/0x49
 LOBBY_LICENCE_TEXT_REQUEST 1/0x47, LOBBY_NEWS_REQUEST / LOBBY_ALL_NEWS_REQUEST 1/0x4B/0x4C,
 LOBBY_CHAT_TOGGLE_REQUEST 1/0x96
 LOBBY_CHANNEL_LIST_REQUEST 4/0x15 / LOBBY_CHANNEL_LIST_ENTRY 1/0xED records; pick a numbered channel
 (or LOBBY_CHANNEL_CREATE_REQUEST 4/0x14)
 LOBBY_CHANNEL_JOIN_REQUEST 1/0x25 / LOBBY_CHANNEL_JOIN_ANSWER 1/0x26 channel NetConnectionInfo;
 reconnect to it; LOBBY_PRESENCE_UPDATE(1)
 LOBBY_GAME_LIST_REQUEST 1/0xEA / LOBBY_GAME_LIST_ENTRY 1/0xEB records (periodic refresh)
 CREATE GAME: LOBBY_GAME_CREATE_REQUEST 1/0xF4 (settings packed into Min/Max/Level/Skill/Rules/GF1-3)
                     <----------------------------------  1/0x1E LOBBY_GAME_CREATE_ANSWER (MediusWorldID)
 LOBBY_GAME_JOIN_REQUEST 1/0xF3 (own world) / LOBBY_GAME_JOIN_ANSWER 1/0x24 DME NetConnectionInfo
 LOBBY_GAME_REPORT 1/0x00 (no reply), then LOBBY_GAME_INFO_REQUEST 1/0x33 polled (<= 21 times) until it echoes the report
 DME connect(world)  ===RT handshake===> DME server; dme_join_session (net+0x5E name)
 join complete -> I am client 0, host = me; create OBJECT_GAME_SETTINGS
                                                                          ... B: same login, list ...
                                                                          LOBBY_GAME_LIST_ENTRY 1/0xEB shows A's game
                                                                          LOBBY_GAME_INFO_REQUEST 1/0x33 / LOBBY_GAME_INFO_ANSWER 1/0x34
                                                                          LOBBY_GAME_JOIN_REQUEST 1/0xF3 / LOBBY_GAME_JOIN_ANSWER 1/0x24
                                     DME server <======================= DME connect + join session
 client-status cb: B joined (index 1)                                     join complete: index 1, host 0
 <-- ch 0x240648 join/settings request (0x58) ------- via DME server ---- B
 --> ch 0x24064C answer (4) --------------------------------------------> B
 <-- ch 0x240640 slot request (0x20) to the host ------------------------ B
 OBJECT_GAME_SETTINGS +0xE0/+0xF0 slot -> client; net-object update -> all
 staging room: both ready -> host starts the match (match state, ch 5) and the map loads
 in game: ch 9 every four captured samples (UDP eligible), ch 7 unit messages every 15 frames (TCP),
          ch 1 damage, ch 4 kills, ch 14 weapon fire, ch 15 knockback, ch 3 vehicles, ch 5 state
 end: host broadcasts ch 5 command 0x82 (scores); stats to Medius (LOBBY_CAREER_STATS_UPLOAD_REQUEST 1/0x11,
      LOBBY_LADDER_STATS_WRITE_REQUEST 4/0x0B, LOBBY_CLAN_STATS_UPLOAD_REQUEST 1/0x84,
      LOBBY_PLAYER_STATS_REPORT 1/0x01, LOBBY_GAME_LEAVE_REPORT 1/0x02)
 leave: dme_leave_session, dme_disconnect; LOBBY_PRESENCE_UPDATE(LeftGameWorld) then (JoinedChatWorld)
 log out: LOBBY_SESSION_CLOSE_REQUEST 1/0x05, MediusDisconnect
```


---

---

## 4. The protocol, layer by layer

One table per layer, from the wire the port speaks today down to the game's own messages:
4.1 the OpenRAC server, 4.2 SCE-RT frames, 4.3 Medius, 4.4 DME, 4.5 the in-game channels and
net objects, 4.6 the port's own payloads. Each row: what the item does, its sender and receiver
(functions with PAL addresses), direction, reliability, and one marker; fields in sub-tables.

<a id="l1"></a>
### 4.1 Layer 1: the OpenRAC server wire

Source of truth: OpenRAC/Server `README.md` ("Wire format", "UDP", "Hub and regions") and the
enums `services/common/.../packets/Packets.java` (packet id = ordinal) and `Opcodes.java`
(`Party`, `Error`). Server side: `services/server/.../net/ServerPacketHandler.java` (`handleXxx`),
`party/PartyController.java`, `hub/RegionController.java`, `net/ServerDatagramHandler.java`. Port
side: `port/game/rac3-pal/host/mp_*.c` (`mp_net_srv_open` in `mp_link.c`, `mp_net_lobby_request` in
`mp_lobby.c`, `on_frame` in `mp_packets.c`, `mp_net_on_party` in `mp_party.c`, `dme_relay` in `mp_dme.c`,
`obj_send` in `mp_netobj.c`). Markers: **V** seen in the port's runs (box1 server log and the port's
`OPENRAC_RAC3_NET_LOG` trace), **C** read in the server or port code only.

**Transport.** The hub and selected game server have separate TCP streams. The
[shared client](../../common/net/README.md) negotiates TLS 1.3 before sending game
bytes. The launcher uses rustls with the same certificate pins. Each endpoint may
reuse a TLS session ticket. This does not recover a game session. A legacy listener
requires `OPENRAC_PLAIN_SERVER=host:port` for that exact private endpoint. A failed
TLS handshake ends the attempt. There is no automatic fallback.

The game submits queued frames at SyncV, while polling a blocking login and before
a load. TLS records can contain multiple frames or part of one. A retry preserves
all offered bytes, including a movement snapshot. The TIME worker shares the game
stream under a lock and only starts a write between complete foreground batches.

**Framing (C).** Frame = `u32` big-endian length
(of what follows), `u8` packet id, then a `u8` opcode where defined, then the payload. At
most 65,536 bytes a frame. Integers big-endian; a *string* is `s16` length then UTF-8 bytes (-1 =
empty). TCP: reliable and in order; each packet kind has its own rate limit (README "Limits").
Player connections begin with `PACKET_HELLO`. A game server registering with the hub sends
`PACKET_REGISTER` first. A TLS status query starts with `PACKET_STATUS`. Anything malformed,
unknown or oversized closes the connection.

| Id | Name | Horizon name | Dir | What it does (sender → receiver) | Payload (big-endian) | Port uses | Mark |
|---|---|---|---|---|---|---|---|
| 0 | `PACKET_HELLO` | - | C→S | Both connections send the trailer. Legacy readers stop after flags. | version string `rac3-online-1`, name string, [flags u8 (254 discovery, 255 game)](#discovery-and-chat-negotiation), protocol u16 (1), build commit string, region u8 (PAL 1, NTSC-U 2), supported width u8 (8 or 16), mod state string, [extensions u32](#secure-udp-and-party-voice) | yes | C |
| 0 | `PACKET_HELLO` | - | S→C | Assigns a session. Login waits for the offer and any negotiated challenge. | session id `s32` (from 1) | yes | V |
| 1 | `PACKET_PARTY` | — | both | Party requests and notices: `u8` opcode ([table](#l1-party)), then its payload |  | yes | V |
| 2 | `PACKET_CHAT` | - | C→S / S→members | Legacy party text including sender echo | C→S message string (1 to 128 UTF-8 bytes), S→C sender session `s32` then message string | yes | C |
| 3 | `PACKET_DATA` | — | C→S / S→C | Host-star game data: a member's goes to the host (target ignored); the host's to target 0 (all others) or one session. Server `handleData` | C→S: target `s32`, bytes to the end; S→C: sender `s32`, bytes | no | C |
| 4 | `PACKET_ERROR` | - | S→C | A refused request; `u8` reason ([table](#l1-error)). Port `on_frame`: answers a pending LOBBY_GAME_JOIN_REQUEST with -978 for an incorrect room password, -991 for throttling or -977 for unavailable, a pending LOBBY_GAME_CREATE_REQUEST with -987, a pending list with NoResult | reason `u8` (string follows for 6 and 15) | yes | C |
| 5 | `PACKET_TIME` | - | both | Keep the connection active and sample the server clock. A zero echo belongs to the loading keep-alive. | client ms s64, reply appends server ms s64 and the optional [RTT nonce](#room-policy-and-moderation) | yes | C |
| 6 | `PACKET_UDP` | - | S→C | The port reads the features and checks game policy. Voice and movement use a separate secure offer. | token s64, port s32, features u8, optional resume token s64, optional [policy string](#server-status-packet-16), on a resume optional [count](#sent-again) s32, optional [chat flags u8](#text-chat-and-player-cards) | yes | C |
| 7 | `PACKET_RELAY` | - | both | One party member to one or all other members over TCP. The server supplies the identity of the sender. | target session s32 (0 for broadcast) or sender session s32 on receive, then [layer 6](#l6) | yes | C |
| 8 | `PACKET_REGIONS` | - | C→hub / hub→C | The region list (the game's city list). Port: `mp_net_lobby_request` 1/0x8C LOBBY_CITY_LIST_REQUEST sends it when the server's feature bit 16 is set; `on_frame` turns the answer into LOBBY_CITY_LIST_ENTRY records. Server: `RegionController.list` | C→S: family string (`rac3-60-1`); S→C: count `u8`, per region: name string, host string (empty = the hub's address), port `s32`, players `s32`, followed after all regions by an optional string per server for its display name | yes | V |
| 9 | `PACKET_REGISTER` | - | region→hub | A region registers as its first frame. Heartbeats follow on the same link. | key string, name string, host string, port `s32`, players `s32`, optional server name string | no (server to server) | V |
| 10 | `PACKET_UI` | - | both | GET, DESCRIPTION, ACTION and NOTICE | opcode u8, then opcode fields | yes | C |
| 11 | `PACKET_HUB` | - | game server and hub | Server control and account services | opcode u8, then opcode fields | no | C |
| 12 | `PACKET_SERVERS` | - | client and hub | WATCH, ADDED, CHANGED and REMOVED | opcode u8, then opcode fields | yes | C |
| 13 | `PACKET_ACCOUNT` | - | both | Sign in at each service | opcode u8 and [account fields](#l1-account) | yes | C |
| 14 | `PACKET_STATS` | - | both | Career totals and ladders | opcode u8, then opcode fields | yes | C |
| 15 | `PACKET_INTEGRITY` | - | both | Map checks and observations | [challenges](#game-data-check) and [fair play](#fair-play-observations) | yes | C |
| 16 | `PACKET_STATUS` | - | both | Launcher only, separate TLS connection | [status fields](#server-status-packet-16) | yes | C |
| 17 | `PACKET_CHAT2` | - | both | Lobby, party and team messages | [layout](#text-chat-and-player-cards) | yes | C |
| 18 | `PACKET_CARD` | - | both | Device, build and privacy | [layout](#text-chat-and-player-cards) | yes | C |
| 19 | `PACKET_ROSTER` | - | S→C | Chat audience and validated seats | [layout](#text-chat-and-player-cards) | yes | C |
| 20 | `PACKET_SECURE_UDP` | - | S→C | Game link after successful login | [version, session and directional keys](#secure-udp-and-party-voice) | yes | C |
| 21 | `PACKET_VOICE_ROSTER` | - | S→C | Party audience or phase change | [revision, mode and eligibility](#secure-udp-and-party-voice) | yes | C |
| 22 | `PACKET_RELAY_STATE` | - | both | Negotiated movement over TCP | [same body as secure kind 2 movement](#rac3-movement-over-secure-udp) | yes | C |
| 23 | `PACKET_STATE_GENERATION` | - | S→C | Match and membership changes | [party generation u32](#rac3-movement-over-secure-udp) | yes | C |
| 24 | `PACKET_PING` | - | both | Team marker generation, add or cancel | [5, 12 or 16 bytes](#reliable-team-pings) | yes | C |
| 25 | `PACKET_RESULTS` | - | both | Signed results and verified index | [Opcode and payload](#signed-rac3-results) | yes | C |

The optional HELLO mod state follows width as a UTF-8 string (up to 512 bytes).
Only the four bytes `none` pass. A list of mod IDs, an empty string or a partial
field fails before login on both links. An extended HELLO must include the
declaration. Older clients can omit the field when `ALLOW_MISSING_MOD_STATE`
is true, the default. Both services log missing fields.
The game checks its loaded modules and mounts before connecting, so a modded
launch shows their names locally and sends no HELLO.

<a id="discovery-and-chat-negotiation"></a>
### RAC3 packet and capability table

Both discs send HELLO **254** for discovery and **255** on the game link. After the mod string
`none` the big-endian u32 is **48** on the first connection (signed results plus
room policies, because the configured address may be a locked standalone game
server; a hub can ignore it) and **131071** (`00 01 ff ff`, including Quick Match, with
[lobby rooms and invitations](MP_LOBBY.md)) on the game link.
Older clients can send 126 without the word, or 254 with mask 15, 31 or 1039.
TCP 20 grants up to **32775** (bits 1, 2, 4 and 32768).
TCP 24 announces pings independently, even when UDP is unavailable.

Read numbers within their own field. Flag values are masks in decimal unless marked
hexadecimal. Packet IDs, relay kinds and datagram kinds are ordinal values.

| Field | Value | Name | Purpose or requirement |
|---|---:|---|---|
| TCP | 0 | HELLO | Version and name, optional client flags and trailer. Reply assigns a session. |
| TCP | 1 | PARTY | Room operations, including SLOTS opcode 14 with a final capacity byte on current servers |
| TCP | 2 | CHAT | Legacy party text |
| TCP | 3 | DATA | Legacy host routing |
| TCP | 4 | ERROR | Refused request |
| TCP | 5 | TIME | Clock and keep-alive |
| TCP | 6 | UDP | Offer on TCP, including server features and resume token |
| TCP | 7 | RELAY | Directed or broadcast game frame |
| TCP | 8 | REGIONS | Hub region list |
| TCP | 9 | REGISTER | Game server registration at the hub |
| TCP | 10 | UI | Screen description, actions and notices |
| TCP | 11 | HUB | Game server and hub commands |
| TCP | 12 | SERVERS | Live city list |
| TCP | 13 | ACCOUNT | Hub and game login |
| TCP | 14 | STATS | Hub statistics and verified ladders |
| TCP | 15 | INTEGRITY | Map data checks and optional fair play observations |
| TCP | 16 | STATUS | Separate launcher TLS query before login |
| TCP | 17 | CHAT2 | City, party or team chat |
| TCP | 18 | CARD | Player details and privacy. First submission subscribes to chat. |
| TCP | 19 | ROSTER | Chat audience and validated seats |
| TCP | 20 | SECURE_UDP | Authenticated datagram grant and directional keys after LOGGED_IN |
| TCP | 21 | VOICE_ROSTER | Party voice revision, mode and eligibility |
| TCP | 22 | RELAY_STATE | Sequenced movement fallback, same body as secure kind 2 |
| TCP | 23 | STATE_GENERATION | Movement generation, zero when inactive |
| TCP | 24 | PING | Team marker generation, add or cancel |
| TCP | 25 | RESULTS | Signed results and verified index |
| TCP | 26 | ROOMS | Game links only, separate from service ADMIN |
| TCP | 27 | WHISPER | Private text and delivery result |
| TCP | 30 | INVITE | Game invitations and directory |
| TCP | 32 | MAPS | [Custom maps](#custom-maps) |
| HELLO u8 | 1 | CLIENT_RESUMES | Request session retention on a game link |
| HELLO u8 | 2 | CLIENT_SLOTS | Stable client indices |
| HELLO u8 | 4 | CLIENT_KEEPS_ALIVE | Periodic TIME |
| HELLO u8 | 8 | CLIENT_KEYS | Signed login or verified guest |
| HELLO u8 | 16 | CLIENT_INTEGRITY | Game data challenges |
| HELLO u8 | 32 | CLIENT_POLICY | Append the policy string to the game offer |
| HELLO u8 | 64 | CLIENT_CHAT | Append the chat byte to the game offer |
| HELLO u8 | 128 | CLIENT_EXTENDED | Read one u32 after the mod declaration |
| HELLO u32 | 1 | EXT_SECURE_UDP | Request TCP 20 over authenticated TLS |
| HELLO u32 | 2 | EXT_VOICE | Requires secure UDP and chat. Party audio also requires a card. |
| HELLO u32 | 4 | EXT_RELAY_STATE | Requires secure UDP. Works without chat or voice. |
| HELLO u32 | 8 | EXT_PING | Requires chat and a card. Uses TCP only. |
| HELLO u32 | 16 | EXT_RESULTS | [Signed results and verified index](#signed-rac3-results) |
| HELLO u32 | 32 | EXT_FILTERS | Requires chat. Negotiates [room policy and moderation](#room-policy-and-moderation). |
| HELLO u32 | 64 | EXT_NOTICES | Game link only; requires chat. [Structured notices](#native-menus-tcp-10-feature_ui) on TCP 10 |
| HELLO u32 | 128 | EXT_ROOMS | Requires chat and room policy |
| HELLO u32 | 256 | EXT_ADMIN | Requires EXT_FILTERS. Roles, mutes and review pages on TCP 28 |
| HELLO u32 | 512 | EXT_INVITES | Requires EXT_ROOMS |
| HELLO u32 | 1024 | EXT_FAIRPLAY | [Optional observations](#fair-play-observations) on TCP 15 |
| HELLO u32 | 2048 | EXT_SCORE_PING | Party round trips on TIME replies with EXT_FILTERS |
| HELLO u32 | 4096 | EXT_MODERATOR | Accept the moderator badge in TLS rosters |
| HELLO u32 | 8192 | EXT_VOICE_MUTE | Requires TLS and EXT_ADMIN. Receive the effective voice mute on TCP 28, command 11. |
| HELLO u32 | 16384 | EXT_QUICK_MATCH | Request a suitability bit for Quick Match |
| HELLO u32 | 32768 | EXT_STATE_REPEAT | Requires EXT_RELAY_STATE. [Repeated movement](#repeated-movement) |
| HELLO u32 | 65536 | EXT_MAPS | [Custom maps](#custom-maps) on TCP 32. Works without keys. |
| HELLO u32 | 131072 | EXT_LATE_JOIN | [Join running matches](#late-joins) and take players who do |
| HELLO u32 | 262144 | EXT_BOTS | Run [bots](MP_ROOMS.md#6-bots) for this console's own game |
| TCP 6 features u8 | 1 | FEATURE_KICK | Host kick |
| TCP 6 features u8 | 2 | FEATURE_RESUME | Server supports session return |
| TCP 6 features u8 | 4 | FEATURE_ADVERT | Party adverts |
| TCP 6 features u8 | 8 | FEATURE_RELAY | Peer relay |
| TCP 6 features u8 | 16 | FEATURE_REGIONS | Region query |
| TCP 6 features u8 | 32 | FEATURE_UI | Server screens |
| TCP 6 features u8 | 64 | FEATURE_SERVERS | Live server list |
| TCP 6 features u8 | 128 | FEATURE_KEYS | Login challenge |
| TCP 6 final u8 | 1 | OFFER_CHAT | Enables TCP 17 to 19 |
| TCP 6 final u8 | 2, 4 | OFFER_FILTERS, OFFER_LOCKED | Room policy negotiated; the city's CHANNEL2 password is pending |
| TCP 6 final u8 | 8 | OFFER_NOTICES | NOTICE may carry kind and action |
| TCP 6 final u8 | 16 | OFFER_ROOMS | Lobby rooms, host probes and whispers |
| TCP 6 final u8 | 32 | OFFER_INVITES | In-game invitations and player directory |
| TCP 6 final u8 | 64 | OFFER_RECONNECT | Token-only TLS resume |
| TCP 6 final u8 | 128 | OFFER_QUICK_MATCH | LIST2 flag 32 marks a suitable host |
| TCP 16 flags | 1, 2 | Hidden, locked | Suppress recommendations, require CHANNEL2 or refuse admission when closed |
| PARTY LIST flags | 1 | LIST_ADVERTS | Include advert bytes |
| PARTY STATE flags | 1 | STATE_ADMITS_JOINS | Allow [late joins](#late-joins). Set while a match runs that takes new players. |
| RELAY kind | 1, 2, 3 | ROOM_PACKET, OBJECT, OBJECT_RELEASE | Untyped message and object lifetime |
| RELAY kind | 4, 5 | OBJECT_WIDE, MATCH_END_WIDE | Reliable companions for slots above eight |
| RELAY kind | 6, 7 | ROOM_STATE, ROOM_REQUEST | Host snapshot and player request |
| RELAY kind | 8, 9, 10 | REPLAY, KINDS, TYPED | Directed replay, capability announcement and flagged game message |
| RELAY kind | 11, 12 | WORLD_REQUEST, WORLD | The running match for a [late player](#late-joins) |
| TYPED flags | 0x10, 0x40, 0x80 | Send flags | Either of the first two requires TCP. Only flags 0 or 0x80 on validated class 2 channel 9 can use secure movement. |
| Legacy UDP kind | 0, 1 | BIND, STATE | Token and host routing |
| Secure UDP kind | 0 | BIND | Endpoint, listening flag and acknowledgement |
| Secure UDP kind | 1 | VOICE | Opus audio |
| Secure UDP kind | 2 | RELAY_STATE | Movement, a movement bundle or an eight-byte path probe |
| Secure UDP kind | 3 | STATUS | Speaker waiting or muted |
| PING flags | 0x03, 0x04, 0xf8 | Kind, cancel, local ordinal | Low two bits select the icon, bit 2 cancels, upper five bits select the local player |

The hub offer ends at the resume token. On a game link start with flags 30 for slots,
keep-alive, keys and integrity. Discovery alone (62) adds a 66-byte policy string,
chat alone (94) adds one byte, and both (126) add 67 bytes in that order.
An extended client adds 128 to its flags. For example, 222 with mask 3 requests
voice and chat without discovery, and 190 with mask 5 requests discovery and
movement without chat. Legacy clients may stop after the name. Their offers have
neither suffix. TCP 25 is RESULTS. Game packet 26 has a separate service-link meaning.

[STATUS](#server-status-packet-16) runs on a separate TLS connection without HELLO.
Bit 32 requests the commitment to that policy during game login. The string contains
`00 40` followed by 64 lowercase hex digits. The client consumes the optional final
chat byte **before** validating the policy against the approved TLS key. A catalog
login requires a matching policy even when chat is available. A missing or changed
policy stops that login before ACCOUNT or CARD.

On legacy routes an older server may omit either extension. A missing chat byte or a
clear bit 0 selects party CHAT only. With bit 0 set (`OFFER_CHAT = 1`), the first
[CARD](#text-chat-and-player-cards) after login subscribes the session to chat and rosters.

### Fair play observations

Game HELLO extension bit 10 (1024, `EXT_FAIRPLAY`) requests observations over the
game TCP connection. It requires no UDP keys, chat or voice. A supporting server
sends packet 15 opcode 4 only to members requesting it. Until that arrives with
a nonzero generation the client sends no observations. Old servers ignore the
bit, old clients receive no new opcodes and both sides keep the original challenge
format. The challenges and their outcomes are independent of the new reports.

| Packet 15 opcode | Direction | Body after opcode, big endian |
|---|---|---|
| 4 OBSERVE | server to game | party movement generation u32, zero in staging, optional request for activity summaries u8 (1) |
| 5 CLAIM | game to server | generation u32, subject session u32, settings slot u8, overlay u8, mode u8, checks u8, row count u8, rows |
| 6 ACTIVITY | game to server | generation u32, own settings slot u8, any activity u8 (0 or 1) |

An absent or zero activity request disables opcode 6. Only a server with
`FAIRPLAY_AFK=true` requests activity for a started match. Each new generation
replaces the previous request.

A claim contains 1 to 61 rows of 20 bytes each. Ages strictly decrease from at
most 60000 ms to 0. The final row is the trigger and its checks must equal
the nonzero header mask. The largest claim after the packet id is 1234 bytes.

| Byte | Value |
|---|---|
| 0 | age before trigger u16 ms |
| 2, 4, 6 | X, Y, Z in world units multiplied by 64, rounded and saturated to u16 |
| 8 | health times 100 as i16, −32768 for nonfinite |
| 10, 11 | weapon id u8 (0 unknown), vehicle u8 (0 on foot, 1 to 3 game kind plus one, 255 unknown) |
| 12 | context u8, spawn 1, dead 2, reliable placement 4, knockback 8, delay 16, loss 32, riding 64, stale 128 |
| 13 | checks u8, speed 1, displacement 2, fire interval 4, ammo 8, health 16, damage 32 |
| 14, 16 | nonempty weapon mask u16, observed interval u16 ms (0 absent, saturated) |
| 18, 19 | damage u8 (saturated), credited weapon id u8 |

The server supplies the reporting identity and checks the admitted seats, map
(including its split-screen overlay), mode, generation and host relationship.
One endpoint must be the host. Claims against the same subject session within
a minute count once across masks, seats and reporters. A generation change
retires old measurements. The minute limit survives a membership change in
the same match. Neither the server nor the game applies a penalty for a flag.

See [limits, replay data and acceptance checks](MP_FAIRPLAY.md).

### Native menus (TCP 10, FEATURE_UI)

The framing and feature bit are unchanged. Each payload begins with a u8 opcode.

| Opcode | Direction | Remaining payload |
| --- | --- | --- |
| 0 GET | Client to server | Family string, then u8: the newest schema the client reads, 3. A server from before schema 3 stops at the family |
| 1 DESCRIPTION | Server to client | Revision s32 and the remaining bytes as UTF-8 JSON, at most 32 KiB |
| 2 ACTION | Client to server | Key string and value s32, then the text string the player typed, when there is one |
| 3 NOTICE | Server to client | Text string for the game's message box; with EXT_NOTICES and OFFER_NOTICES optionally kind u8 and action string |

The default description uses schema 1. The game reads schemas 1 to 3: see
[what a server describes](../../../../docs/port/MULTIPLAYER_LOBBY.md#4-what-a-server-describes).
A client that does not name schema 3 in GET gets such a description's texts and limits as schema 1.
An empty DESCRIPTION leaves the menus as they are. A refused one leaves the last valid one of this
session in force. The server strips its notice dictionary before sending DESCRIPTION. ACTION looks up
a notice and is told to the host's own program (`UI_HOOK`). Pointer input, clipboard contents, focus
changes and selections stay local.

**Structured notices.** The game link requests `EXT_NOTICES` (64) beside
CLIENT_CHAT. The game sends extension word 131071 and discovery stays at 48.
The server acknowledges with `OFFER_NOTICES` (8) in the final offer byte, and
only then may a NOTICE carry, after its text (at most 256 characters, 1024 UTF-8
bytes), a kind u8 (INFO 0, WARNING 1, MAINTENANCE 2) and an action string, empty
(-1) or `server:` and a key of 1 to 24 of `[a-z0-9_]`. A NOTICE whose text is
the whole frame stays legal on every link. `mp_net_notice` (host/mp_packets.c)
reads a trailer only on a negotiated link and only when bytes follow; a malformed
one keeps the text and drops the action. Every notice opens the game's own message
box (`func_L39_006872E8`, host/mp_ui_notices.c), or the online
menus' in its place, never text over the screen.
WARNING and MAINTENANCE take the tall layout the game uses for its server
messages; INFO is sized by its text. A notice with an action asks with the box's
own YES and NO buttons. YES sends UI ACTION with the key alone and value 0; NO,
or the notice arriving, sends nothing.

### Game data check

Only members advertising client bit 4 (16) in family `rac3-60-1` receive packet 15 challenges.
The server starts a match generation on the transition to STARTED, clears it on
STAGING and sends an initial challenge while the map loads. The game replies on
the game link when the map and heroes are ready. The first check holds the map
release. Subsequent checks run every 30 seconds without pausing play.

| Opcode | Direction | Payload after opcode (big endian) |
|---|---|---|
| 0 initial, 1 periodic | server to game | manifest u8 (1), sample u8 (0 through 4), match u32, round u32, random nonce (32 bytes) |
| 2 answer | game to server | match u32, round u32, shared digest (16 bytes), disc digest (16 bytes) |
| 3 release | server to game | match u32, round u32, after successful initial comparison |

Each digest uses keyed BLAKE2b with output size 16, keyed with the nonce.
The first ten challenge bytes after the opcode prefix both messages, then
the map byte. That byte is the map's number with one player on the console, 40
through 49: a console with two players runs the split-screen program 50 through
55 and hashes that number less 10. The sampled fields of both programs of a map
are the same. Game fields retain their little-endian representation.

* Shared digest appends the fix byte (bit 0 enables simulation fixes, bit 1
  enables the input delay fix), settings bytes 17C..17D, 180..19D and 19F
  (hex), then fields 04..08, 0B, 1E..1F, 21, 24..2B and 30..37 of each
  of 25 gadget and weapon records in order. Finish with class IDs (four
  bytes each) starting at the sample index and stepping by five entries.
  On a [custom map](#custom-maps) 33 more bytes follow: the file's SHA-256, then a u8 with the
  parts the game took (bit 0 the objects, bit 1 the solid ground). Without one nothing follows.
* Disc digest appends the region byte (1 PAL, 2 NTSC-U) and the corresponding
  four-byte weapon damage constant for that sample. A random starting sample
  rotates through all five groups. Each round has a new nonce.

One vote per participating session, regardless of controllers. Count the first
complete reply for the pending match and round. A late join triggers a fresh
initial check after the current vote. Departures discard that member's vote.
Allow the configured load window plus 10 seconds initially, shortened to 10
seconds when all participants have answered or finished loading. Periodic
checks allow 10 seconds. A reply that does not arrive is no vote: it is not a
mismatch and supplies no evidence of one, the host's own included.
With REQUIRE_INTEGRITY, relay protocol 1 needs HELLO bit 16. Three consecutive
unanswered rounds with other traffic also give ERROR 18 with the detail
"This server needs the game data check." Loading and reconnects reset the count. Require
strictly more than half the replies received to agree, first across discs,
then within each surviving disc group. A singleton has no comparison. A tie or
plurality without a majority ends the match. If the host is outvoted, the
server ends the match without succession and flags its verified key for review.
In either joint stop everyone receives error 18 (GAME_DATA) with the same
neutral message before END. Other outliers receive an individual error 18
before KICKED. Legacy members have no vote.

**Retiring the vote.** The game answers challenges only while a map overlay
(40 through 55) is loaded (`mp_net_integrity_ready`), so the server retires a
match's ballot on any of: the host's accepted reliable class 2 channel 5
command 0x82 broadcast (the match end, its wide companion first in a wide room),
the accepted RESULTS FINAL, PARTY STATE with STAGING, or the party's closure.
A repeated STARTED cannot revive a retired ballot; the next match has a fresh
one. The port sends each signal: `mp_dme.c` relays the wide companion, then the
0x82 broadcast, then `mp_net_results_end` sends FINAL from exactly those bytes;
when the match map unloads (the overlay leaves 40 through 55 while the START
sentinel stays up through Game Over), `mp_net_party_frame` reports the match
over, and the host sends PARTY STATE (15) with STAGING u8 0 and flags u8 0.
PARTY LOADING (16) with i16 zero also follows hero attachment and normal play;
it is not a match end and does not retire the vote.
The checks compare client reports. They cannot establish that a client ran
unmodified code.

**Manifest 1 evidence.** `host/mp_integrity.c` lists every address by map and disc
in `integrity_maps` (PAL then NTSC-U, each map 40 through 55). Addresses refer to
the loaded overlay after PAL60 normalization. The columns are the following.

* Gadget and weapon descriptors are at 0049C890 in the level 39 reference and
  0049C950 in NTSC-U (`release_names.json`, D_L39_0049C890). The map copies
  match the primary class sequence in the retail data section. See
  `levels/shared/L39_0063EE68.c`, func_L39_0063FDA8 for primary, secondary,
  tag and alternate, and `L39_00672828.c`, func_L39_006729B0 for count,
  stride 80 hex, ammo and weapon tuning. The sampled scalar offsets agree
  across both disc images for every map.
* Moby classes use the start and record count of the overlay's lvl.vtbl
  section, read with hostgen retail.read_image (section order in the
  decompilation's tools/levels.py). Each 12-byte entry starts with a class
  number followed by two addresses. Stop before the -1 terminator. The ID
  sequences agree on both discs. The level 39 bases are 004B2500 and 004B2300.
* The five regional literals come from the last five calls to
  func_L39_00672930 in each map copy of func_L39_006729B0 (NTSC-U 00670060,
  config/us/map.tsv). Read the lui/addiu pair for argument 0 at each call,
  checking class arguments 107C, 107C, 107E, 107E and 10C2. The reference
  addresses are PAL 24ABD4, 24ABDC, 24AED8, 24AD94, 24AAE0 and NTSC-U
  24ACE4, 24ACEC, 24AFE8, 24AEA4, 24ABF0. Compare this disc-specific tuning
  within each region even where the original values coincide.
* Rules use the settings object through PAL 00241640 or NTSC-U 002417C0
  (MP_NAMES.md, SETTINGS, and mp_core/net/game_settings.c). Include map, mode, rules
  and create options. Exclude addresses, player arrays, state, both start
  clocks, talking mask and object ID. The fix byte is 0 with
  OPENRAC_RAC3_MP_STOCK and 3 without. The player's own
  camera settings do not affect this check.

<a id="l1-account"></a>**Player login (C).** The hub and game server each answer HELLO
with a session id and a UDP offer. A service that advertises `FEATURE_KEYS` over authenticated
TLS receives `ACCOUNT_BEGIN`. Each connection gets its own single-use challenge. A direct
game server omits `FEATURE_SERVERS`, so the port reopens it as the game link before BEGIN.
The launcher's [player key guide](../../../../launcher/docs/PLAYER_KEYS.md) describes signing.

| Op | Name | Direction | Payload |
|---|---|---|---|
| 0 | `ACCOUNT_LOGIN` | legacy client → hub | Name and password strings for an unmigrated account |
| 1 | `ACCOUNT_LOGGED_IN` | service → client | Account id s64, name string, token string, created u8. PROOF and GUEST receive an empty token and created 0 |
| 2 | `ACCOUNT_TOKEN` | legacy client → game | Hub token string |
| 3 | `ACCOUNT_LOGOUT` | legacy client → hub | Hub token string |
| 4 | `ACCOUNT_BEGIN` | client → service | Empty |
| 5 | `ACCOUNT_CHALLENGE` | service → client | Signed string containing role (HUB or GAME), public key, nonce, timestamp and signature |
| 6 | `ACCOUNT_PROOF` | client → service | One string with root, device, scoped install id, replacement consent, signature and approval chain |
| 7 | `ACCOUNT_GUEST` | client → service | Requested name and scoped install id strings |
| 8 | `ACCOUNT_IDENTITY` | launcher → hub | Request and optional old password strings |
| 9 | `ACCOUNT_REPLY` | hub → launcher | Result string, private for signed social requests |

The port echoes the disc MessageID and keeps the profile password local. An authenticated hub
login starts the city watch. A positive account id enables stats. A zero id uses the hub
session id in Medius and the local staging row. A direct server uses its own session id.
LIST, CREATE and JOIN wait for the selected city's login. An older or explicitly plain
server can admit a guest on its offer. Failed authentication or a missing reply after
15 seconds closes the link. Logout ends the hub grant by closing the connection.

<a id="l1-social"></a>**Social homes and level 39** (C)

The launcher uses the existing TLS-only ACCOUNT 8 request and ACCOUNT 9
reply. The optional old password is empty. Legacy requests retain their
original format and limits. A hub without `home:` support can still perform
ordinary identity operations. An absent launcher leaves social lists empty.
No party, DME or Medius packet size changes.

The new request is `home:` followed by printable ASCII, at most 31,500 bytes.
The reply is one signed-length string (up to 32,767 bytes). Signatures are
Ed25519 over the exact UTF-8 text preceding the last delimiter. Keys, signatures
and SHA-256 hashes use lowercase hex. Times are epoch seconds on the hub.

| Body after the prefix | Use |
| --- | --- |
| `lookup:<account key, current name or #number>` | Public JSON containing the account and policy revisions, signed profile, encrypted password backup, ordering key and recovery times |
| `clan:<name or #number>` | Public clan and leader ids and names |
| `openrac-social-v1\|root\|device\|action\|version\|value\|signature` | An active device reads a private roster or writes its next social revision. The primary returns the current roster or an error |
| `openrac-recovery-v1\|root\|identityVersion\|policyVersion\|candidate\|expiry\|method\|candidateSignature\|approvals` | The candidate and approvers sign the same prefix through method. Expiry is within one day. Password supplies one recovery signature. Friends supply three comma-separated device-key and signature pairs |
| `openrac-finish-v1\|root\|identityVersion\|candidate\|signature` | Proof by the pending candidate after 72 hours |
| `openrac-mirror-v1\|authority\|image\|signature` | The ordering hub signs the target-specific JSON image. Split at the last pipe because the image contains signed records |
| `copy:authority/root` | The signed mirror image, including encrypted portable data or a tombstone |

The root public key identifies the account. `profile` contains a hex display name,
a semicolon and one to three comma-separated endpoints. The complete signed
profile fits in 4,096 bytes. `blob` carries base64 ciphertext (up to 12,288 bytes
decoded). The empty `clear` replaces it with a signed tombstone. Writes require
the next revision. `read`, `poll` and `fetch` instead carry hub time and a fresh
16-byte hex nonce. Only `poll` refreshes the visibility lease. The private roster
contains the current blob revision and digest. Only a matching signed replica
can supply the ciphertext. `visible` takes 0 or 1.

`invite` and `clanInvite` carry the destination root and expiry separated by a
comma. `join` adds a third field for the hex-encoded server and optional code.
Only accepted friends can send it. `accept` and `dismiss` sign the full invitation
hash. `revoke`, `block`, `unblock`, `withdraw`, `kick` and `leader` identify the
other account. `clan` names a new clan, `notice` takes a bulletin id and hex text,
and `disband` removes the clan. `backup` stores the restricted public key and
password-sealed seed. `trust` selects five roots. Empty values remove either
recovery policy.

The primary orders `pending` and `replace` as hub-signed `openrac-id-v1` events.
The existing device or paper `cancel` veto applies across both weak methods.
Deploy updated journal readers before issuing the new events. Mirrors have no
vote. See [launcher recovery and privacy](../../../../launcher/docs/SOCIAL.md).

The inherited game pipe uses `openrac-sign SOCIAL <ticket> <operation> [argument]`
and returns `social <ticket> ok <data>` or a refusal. A late ticket cannot be
mistaken for the next answer. Names are hex. Lists have comma-separated
`id online name` rows. No recovery operations, keys or game invites are exposed.

`mp_social.c` supplies the disc's existing Medius replies. In level 39,
`006915C8` reads the buddy status at +0x40. `0068F810`, `006949F0` and
`006C9C48` read the ignored players, members and sent invitations at +0x1C
and +0x20. Received invitations use +0x28 for the clan name. Each list has
exactly one EndOfList. The disc supplies its own empty states (0x101B members,
0x101D invitations, 0x101E bulletin) and the confirmation in `00695BA0`.
FindPlayer returns no location. Online status never grants a world or join code.

Clan leaders sign `challenge` with the other clan id. The invited leader can
sign `agree` or `decline` with the resulting ticket. The originator can sign
`cancelMatch`. Each leader can have 16 active challenges, expiring after seven
days. The game requests pending or agreed challenges with +0x34 set to 0 or 1.
`006D25E0` reads EndOfList at +0x1BC. `00692918`, `00692C38` and `00692F20`
read the two clan ids at +0x1C and +0x20 and the ticket at +0x1C0. These
screens immediately read the other clan's name and leader in GetClanByID.
Keep those fields with the batch, including while the launcher is unavailable.
This exchange carries no match results or server location.

<a id="l1-party"></a>**`PACKET_PARTY` opcodes** (`Opcodes.Party`; port `mp_net_on_party`, server `handleParty` / `PartyController`):

| Op | Name | Horizon name | Dir | What it does | Payload after the opcode | Port uses | Mark |
|---|---|---|---|---|---|---|---|
| 0 | `PARTY_CREATE` | - | C→S | Create world 900. The host reports the actual local count and requested player capacity. | description string, family string, optional local players u8 and size u8 | yes | C |
| 1 | `PARTY_JOIN` | - | C→S | Join the selected world. Refusal fails the pending Medius request. | code string, family string, optional local players u8 | yes | C |
| 2 | `PARTY_LEAVE` | - | C→S | DME leave, game disconnect or exit through presence, once per room | empty | yes | C |
| 3 | `PARTY_INFO` | - | S→C | Initial identities in join order. Admission also needs SLOTS and a synchronized clock. | code string, host s32, count u8, repeated (id s32, name string), description string, optional epoch s32 and away count u8 with that many s32 ids | yes | C |
| 4 | `PARTY_JOINED` | - | S→members | Stage the newcomer until the complete SLOTS snapshot arrives. | id s32, name string, optional slot u8 | yes | C |
| 5 | `PARTY_LEFT` | - | S→members | Remove the client, destroy its player objects, then release its remaining ownership. | id s32 | yes | C |
| 6 | `PARTY_END` | - | S→members | End the local DME generation. A successful host election keeps the party alive. | empty | yes | C |
| 7 | `PARTY_FIND` | - | C→S | Join the oldest party of the family with room, else host one | family string, optional local players u8 | Find Game uses LIST then JOIN | C |
| 8 | `PARTY_LIST` | - | C→S / S→C | The family's parties with room (not the asker's own), oldest first, at most 32. Port: LOBBY_GAME_LIST_REQUEST (1/0xEA) → `PARTY_LIST` with adverts; `on_list` → one LOBBY_GAME_LIST_ENTRY record per party whose advert parses (version 1) | C→S: family string, flags `u8` (bit 0 = with adverts); S→C: count `u8`, per party: code string, host name string, players `u8` (sessions on older servers), max size `u8`, description string, then (adverts) length `u16` + advert bytes ([format](#l6-advert)) | yes | V |
| 9 | `PARTY_HOST_CHANGED` | - | C→S / S→members | C→S (host only): who may follow it, or a new host declining; S→C: the new host. Port: `room.host`, host callback (+0x30) | C→S: decline `u8`, count `u8`, ids `s32`; S→C: new host id `s32`, epoch `s32` | yes | C |
| 10 | `PARTY_RESUME` | - | C→S / S→members | Come back after a drop (clients that set `PACKET_HELLO` bit 0) | C→S: code string, session id `s32`, resume token `s64`, optional [count](#sent-again) `s32`; S→C: id `s32`, `u8` 0 dropped / 1 back | both | C |
| 11 | `PARTY_KICK` | — | C→S | Host removes a member | member id `s32` | no | C |
| 12 | `PARTY_KICKED` | — | S→member | The host removed you. Port: as `PARTY_END` | — | yes | C |
| 13 | `PARTY_ADVERT` | - | C→S | Host sets the opaque bytes `PARTY_LIST` shows (≤ 512). Port `mp_net_lobby_send_advert`: after LOBBY_GAME_CREATE_REQUEST's `PARTY_INFO`, and when a LOBBY_GAME_REPORT changes the game | advert bytes to the end ([format](#l6-advert)) | yes | V |
| 14 | `PARTY_SLOTS` | - | S→members | Stable session-to-client assignments. The reader accepts an optional final room capacity byte. | count u8, repeated (id s32, slot u8), optional capacity u8 | yes | C |
| 15 | `PARTY_STATE` | - | C→S | Host freezes admission at START and reopens in staging on supporting servers. | state u8 (0 staging, 1 started), flags u8 (0) | yes | C |
| 16 | `PARTY_LOADING` | - | C→S | A server with STATE also accepts a loading interval. | seconds u16 (120 at START, 0 when heroes are ready) | yes | C |
| 17 to 25 | [Room policy and moderation](#room-policy-and-moderation) | - | Both | Negotiated separately in the offer byte. | See packet layouts below | yes | C |

<a id="l1-error"></a>**`PACKET_ERROR` reasons** (`Opcodes.Error`, server → client, after packet id 4)

| Reason | Name | Horizon name | When | Mark |
|---|---|---|---|---|
| 0 | `ERROR_PARTY_NOT_FOUND` | — | `PARTY_JOIN` to an unknown code (or another family's, when the client named none) | C |
| 1 | `ERROR_PARTY_FULL` | — | `PARTY_JOIN` to a full party (rac3 families: 8, `FAMILY_PARTY_SIZES`) | C |
| 2 | `ERROR_ALREADY_IN_PARTY` | — | `PARTY_CREATE`/`PARTY_JOIN`/`PARTY_FIND` while in a party | C |
| 3 | `ERROR_NOT_IN_PARTY` | — | `PARTY_LEAVE`, `PACKET_CHAT`, `PARTY_ADVERT`, `PARTY_KICK`, `PARTY_HOST_CHANGED` outside a party | C |
| 4 | `ERROR_NOT_HOST` | — | `PARTY_ADVERT`, `PARTY_KICK`, `PARTY_HOST_CHANGED` from a member | C |
| 5 | `ERROR_RESUME_REFUSED` | — | `PARTY_RESUME` with a gone slot or a wrong token | C |
| 6 | `ERROR_OTHER_GAME` | — | `PARTY_JOIN` into another family's party; the party's family string follows | C |
| 7 | `ERROR_REGION_KEY` | - | Region registration lacks the hub key. | C |
| 8 | `ERROR_HUB_FULL` | - | The hub has no free listing. | C |
| 9 | `HUB_ERROR_WRONG_PASSWORD` | - | The login password differs. | C |
| 10 | `ERROR_INVALID_ACCOUNT` | - | The account name or password is invalid. | C |
| 11 | `ERROR_SESSION_INVALID` | - | Invalid proof or session token. | C |
| 12 | `ERROR_TRY_LATER` | - | Service unavailable or attempts limited. | C |
| 13 | `ERROR_NOT_LOGGED_IN` | - | Stats request requires login. | C |
| 14 | `ERROR_MATCH_STARTED` | - | Join after the host closed admission. | C |
| 15 | `ERROR_INCOMPATIBLE` | - | A string follows with the required protocol, update or width. | C |
| 16 | `ERROR_ALREADY_PLAYING` | - | Another game is using this key on the server. The launcher asks for replacement consent. | C |
| 17 | `ERROR_MODS` | string | Turn off mods to play online. Medius login fails, JOIN uses dialog 0x28. | C |
| 18 | `ERROR_GAME_DATA` | string | Game data does not match, or the server requires the check. Individual removals identify the affected player to themselves. | C |
| 24 | `ERROR_ADDRESS_LIMIT` | none | Too many connections from your address. The hub or game server flushes this before closing, even before HELLO. | C |

<a id="l1-udp"></a>**Legacy `DATAGRAM_` kinds over UDP** (same port; optional; `ServerDatagramHandler`). Client → server: session id `s32`,
token `s64`, kind `u8`, payload; server → client: kind `u8`, payload. No length prefix, ≤ 1,200
bytes, big-endian, unreliable and unordered. RAC3 never sends these legacy datagrams. It negotiates [secure UDP](#rac3-movement-over-secure-udp) separately.

| Kind | Name | Horizon name | Dir | Payload | Mark |
|---|---|---|---|---|---|
| 0 | `DATAGRAM_BIND` | — | C→S | none: binds/rebinds the sender's address to the session (NAT keep-alive) | C |
| 1 | `DATAGRAM_STATE` | — | C→S / S→C | C→S: target `s32`, bytes; S→C: sender `s32`, bytes. `PACKET_DATA`'s routing; falls back to TCP `PACKET_DATA` for an unbound receiver | C |

<a id="l1-flags"></a>**Flag bytes (C).** The port sends HELLO flags 254 for discovery and 255 on game links.
See the [packet and capability table](#rac3-packet-and-capability-table) for the game extension mask and server grants.

| Bit | Value | HELLO flag | Effect |
|---|---|---|---|
| 0 | 1 | `CLIENT_RESUMES` | Allows `PARTY_RESUME`. Set on game links. |
| 1 | 2 | `CLIENT_SLOTS` | Requests `PARTY_SLOTS` |
| 2 | 4 | `CLIENT_KEEPS_ALIVE` | Sends periodic `PACKET_TIME` and accepts a timeout on silence |
| 3 | 8 | `CLIENT_KEYS` | Requests player login |
| 4 | 16 | `CLIENT_INTEGRITY` | Accepts game data challenges |
| 5 | 32 | `CLIENT_POLICY` | Requests a policy commitment on game links |
| 6 | 64 | `CLIENT_CHAT` | Requests chat and player cards on game links |
| 7 | 128 | `CLIENT_EXTENDED` | Appends a u32 after the mod declaration on either link |

`PARTY_LIST` uses bit 0 (1) for `LIST_ADVERTS`. `PACKET_UDP`'s server feature bits (`Constants.FEATURES`): bit 0 (1) `FEATURE_KICK`,
bit 1 (2) `FEATURE_RESUME`, bit 2 (4) `FEATURE_ADVERT`, bit 3 (8) `FEATURE_RELAY`, bit 4 (16)
`FEATURE_REGIONS`, bit 5 (32) `FEATURE_UI`, bit 6 (64) `FEATURE_SERVERS` and bit 7 (128) `FEATURE_KEYS`.
Both discs use the family `rac3-60-1`. Their local player counts are one or two per session.
A server with the extended CREATE and JOIN readers counts players against the room limit.

**Admission.** A newcomer receives INFO then SLOTS before the first relay.
Existing members receive JOINED and then SLOTS. The optional slot on JOINED
must agree with the complete, unique SLOTS mapping. The port waits for its own
index, the host index and a synchronized clock before acknowledging a join.
Older servers may send relays first. Queued messages wait for their sender's
assignment. A departure retires queued traffic before that index can be reused.

The optional final SLOTS capacity takes precedence over the requested size or
LIST row. Without it the port bounds the listed size by the host's advert.
CREATE and JOIN include one or two local players. Capacity counts gameplay slots.
On PAL a console with two players neither hosts nor joins Metropolis and Blackwater
City: the port has no program of levels 54 and 55 there.
Find Game lists candidates and joins the selected code.

**Match state.** An inline JOINED slot or extended SLOTS identifies a server
that understands STATE and LOADING. The host shares this information through
kind 9 with guests whose initial SLOTS lacked capacity. Without evidence the
port suppresses both opcodes because older servers can close on an unknown
opcode. A solo creator on a server that omits capacity must wait for the first
extended JOINED. The host sets STARTED at the slot-zero START sentinel and
STAGING on return, with flags zero. Flag 1 for admitting between rounds is
unused. Legacy servers still receive status in the advert. A late channel 16
request receives result 4 and cannot add a hero mid-match.

A refusal before DME skips the normal channel 18 handler. Error 14 writes
JOIN_STARTED (4) and queues the game's in-progress dialog 0x31 in the lobby
context, preserving any first pending dialog as `func_L39_006D34D8` does.
Error 15 uses the failed connection dialog 0x28 and a native notice with the
server's string, also during HELLO. Both fail a waiting Medius JOIN.
Error 16 during a game proof reports an active session to the launcher. A waiting
JOIN gets failed connection (0x28) and a direct login gets LoginFailed (-995).
Retrying after approval signs a fresh challenge
with replacement consent for that game server.

**Migration.** The host offers present successors in slot order. HOST_CHANGED
advances the epoch. The client passes old and new client indices to
`func_00197460`, updates the Medius host bit and transfers the existing settings
object to the successor. LEFT retires a departing host before the next SLOTS.
A client still waiting on DME, its host callback or its settings declines with
bytes `01 00`. A decline alone leaves its client slot intact. Only staging can
move the new host's primary hero to slot zero.

With [TLS resume](MP_LOBBY.md) the port keeps the guest generation through a drop,
reconciles the INFO and SLOTS snapshot, and resends local objects. With
[repeats](#sent-again) it also gets the events it missed. Older links retain their original disconnect handling.

**Clock.** The game thread probes twice before admission, then normally every two seconds.
Only a matching outstanding nonzero echo with RTT at most 1,500 ms enters the estimator.
A new probe waits while the last one is outstanding and younger than that, so a link slower
than the probe interval still syncs. After the first two samples only those within 60 ms of
the best RTT move the offset.
A poll gap over 250 ms invalidates the probe. Later low-delay samples slew the offset by
at most 2 ms. Half the server RTT seeds each remote client's 100-entry DME latency ring.
This estimates the server leg only. While the game thread is loading, a serialized writer
sends TIME(0) after two seconds of idle time. It cannot split a partially written frame.
This also covers a server without LOADING or a refused override. On a supporting server
LOADING 120 is flushed before blocking at START or entering the overlay loader.
LOADING 0 ends the interval at hero attachment or on return to the menus. Repeated
polls and same-load callbacks issue no extra requests.
The room clock normally matches the legacy low 31 bits. A room created within one day
of their wrap moves the origin forward by 2^30 ms for the life of that room. Clients
that ignore the epoch trailer cannot share deadlines in that rollover window.


<a id="l2"></a>
### 4.2 Layer 2: SCE-RT transport frames (rt_msg_client 2.7.2)

The retail transport under Medius and DME. The port replaces the layers above it (Medius at
`MediusSendLobbyMessage`, DME at its API), so **no RT frame is ever built or parsed in the port's
runs: nothing here is V**. Everything below was read in the code (C) unless marked: receive
dispatch `rt_dispatch` **0x0016CDD8** (jump table 0x001BBF80, index id-2, 29 entries for ids
0x02-0x1E; anything else goes to the default 0x0016D030 "ignore", result 3), frame builder
`rt_frame_flush` **0x0016E618**, the one queueing function `rt_queue_msg(conn, id, target, data,
len, flush)` **0x0016CA28** (10 call sites, every constant id below is read at one of them,
script `protocol-v2/rt/jargs2.py`), app send `rt_send_app` **0x0016ACE0** (API slot +0x30).

<a id="l2-frame"></a>**TCP frame (C, 0x0016E618 build / 0x0016CC58 parse).** All integers little-endian
(0x00152418 put16, 0x00152478 put32, 0x00152440 get16, 0x001524B0 get32). Outbound frames ≤ 0x248 bytes, app
data ≤ 0x200 a message. Messages of one type and target are aggregated in the connection's queue
(+0x80) and flushed together. The aux UDP stream carries the same frames.

| Off | Size | Type | Field | Values |
|---|---|---|---|---|
| 0 | 1 | u8 | id \| 0x80 when encrypted | ids below |
| 1 | 2 | u16 | payload length (bytes after the header) | ≤ 0x245 outbound |
| 3 | 4 | u32 | hash (only when bit 7 is set and length > 0): RC4-variant/SHA1 4-byte tag (rt_crypt table 0x001D3660: +0x3C encrypt, +0x40 decrypt) | |
| 3 / 7 | n | | payload; for 0x03 and 0x1B the first u16 (target client) is sent in clear, the cipher covers the rest; encrypted payloads padded to 64 when the context's hash has bits 29-31 set | |

The parser waits for the complete declared frame. `0x0016ACE0` chooses the alternate
endpoint at +0x74 only when active, mode 1 and `!(flags & 0x50)`. Otherwise it uses
the ordered stream at +0x78. Bit 0x80 independently selects destination tracking
in `0x0016CA28`. `0x0016D650` reads the source on both inbound application paths.

<a id="l2-ids"></a>

| Id | Name | Horizon name | Dir | Sender (when) | Receiver / handler (what it does) | Body | Mark |
|---|---|---|---|---|---|---|---|
| 0x00 | `TRANSPORT_TCP_CONNECT_REQUEST` | *RT_MSG_CLIENT_CONNECT_TCP* | C→S | 0x0016C710 when the connection has no aux UDP (+4 == 0), first message on a new socket | server | [connect body](#l2-connect) | C |
| 0x01 | `TRANSPORT_DISCONNECT_NOTICE` | *RT_MSG_CLIENT_DISCONNECT* | — | never sent (no 0x0016CA28 site passes it) | ignored on receive (default) | — | C (unused) |
| 0x02 | `TRANSPORT_SEND_TO_WORLD` | *RT_MSG_CLIENT_APP_BROADCAST* | C→S→C | `rt_send_app` with target 0xFFFE (DME dest -1) | 0x0016D650 app delivery (state 8): DME / Medius dispatch 0x00152FB8 | outbound app bytes `[class][id][payload]...`, inbound u16 source then app bytes | C |
| 0x03 | `TRANSPORT_SEND_TO_CLIENT` | *RT_MSG_CLIENT_APP_SINGLE* | C→S→C | `rt_send_app` with a client index | 0x0016D650 | outbound u16 target (clear), inbound u16 source, then app bytes | C |
| 0x04 | `TRANSPORT_SEND_TO_CLIENT_LIST` | *RT_MSG_CLIENT_APP_LIST* | — | never sent | ignored | — | C (unused) |
| 0x05 | `TRANSPORT_ECHO` | *RT_MSG_CLIENT_ECHO* | C↔S | 0x0016BE08 (the RT update) when the echo interval (+0x2C ms) passed; counts outstanding echoes (+0x38) | 0x0016CF90: decrements +0x38 | 1 byte 0xA5 | C |
| 0x06 | `TRANSPORT_CONNECT_REFUSED` | *RT_MSG_SERVER_CONNECT_REJECT* | S→C | server | 0x0016D080: error 2..9 by reason, connection fails | 3-byte version, u8 reason 0..6 | C |
| 0x07 | `TRANSPORT_TCP_CONNECT_ACCEPTED` | *RT_MSG_SERVER_CONNECT_ACCEPT_TCP* | S→C | server, answer to 0x00/0x15 | 0x0016D080: checks the version (0x0016EA50), my client index → +0x54, u16 → +0x58, IP string → +0x60, `crypt[+0x58](ctx, index)`; state 5 (aux UDP next) or 7 | [accept body](#l2-connect) | C |
| 0x08 | `TRANSPORT_CLIENT_CONNECTED_NOTICE` | *RT_MSG_SERVER_CONNECT_NOTIFY* | S→C | server | 0x0016D4D0 → the RT connect-notify callback (DME 0x0014D098: sends DME 0x10 ROOM_PEER_HELLO to it) | 0x52 bytes (checked): u16 client index, 16-byte address (parsed by 0x00151FA8), 64-byte public key (copied) | C |
| 0x09 | `TRANSPORT_CLIENT_DISCONNECTED_NOTICE` | *RT_MSG_SERVER_DISCONNECT_NOTIFY* | S→C | server | 0x0016D4D0 → disconnect callback (DME: client left, 0x001725C0) | 0x12 bytes (checked): u16 client index, 16-byte address | C |
| 0x0A | `TRANSPORT_FROM_SERVER` | *RT_MSG_SERVER_APP* | S→C | server (Medius replies; DME server messages) | 0x0016D650 → 0x00152FB8 | app bytes | C |
| 0x0B | `TRANSPORT_SEND_TO_SERVER` | *RT_MSG_CLIENT_APP_TOSERVER* | C→S | `rt_send_app` with target 0xFFFF: every Medius request (`MediusSendLobbyMessage` → 0x0014AC48) | server | app bytes | C |
| 0x0C | `TRANSPORT_UDP_APP_MESSAGE` | *RT_MSG_UDP_APP* | — | never sent (UDP uses 0x02/0x03/0x0B) | ignored | — | C (unused) |
| 0x0D | `TRANSPORT_RECEIVE_FLAGS_SET` | *RT_MSG_CLIENT_SET_RECV_FLAG* | C→S | 0x0016B210 (API slot +0x50) | server | u16 flag | C (I: Horizon says RT_RECV_FLAG bits 1 broadcast, 2 list, 4 single, 8 notification) |
| 0x0E | `TRANSPORT_AGGREGATION_TIME_SET` | *RT_MSG_CLIENT_SET_AGG_TIME* | C→S | 0x0016B3F8 (API slot +0x5C) | server | u16 ms | C |
| 0x0F | `TRANSPORT_FLUSH_ALL` | *RT_MSG_CLIENT_FLUSH_ALL* | C→S | 0x0016BE08 when aggregation is on (+0x40) and its time (+0x3C) passed, queue target 0xFFFE | server | none | C |
| 0x10 | `TRANSPORT_FLUSH_TO_CLIENT` | *RT_MSG_CLIENT_FLUSH_SINGLE* | C→S | 0x0016BE08, queue target a client | server | u16 target | C |
| 0x11 | `TRANSPORT_FORCED_DISCONNECT` | *RT_MSG_SERVER_FORCED_DISCONNECT* | S→C | server | 0x0016D728: connection closed | (not read; I: Horizon says u8 reason 0 none … 7 banned) | C |
| 0x12 | `TRANSPORT_CLIENT_PUBLIC_KEY` | *RT_MSG_CLIENT_CRYPTKEY_PUBLIC* | C→S | 0x0016C6C8 (encrypted connect) | server | 64-byte key (0x00151E40) | C (position in the handshake: I) |
| 0x13 | `TRANSPORT_PEER_KEY` | *RT_MSG_SERVER_CRYPTKEY_PEER* | S→C | server | 0x0016D7C8: installs the peer key | key bytes | C |
| 0x14 | `TRANSPORT_WORLD_KEY` | *RT_MSG_SERVER_CRYPTKEY_GAME* | S→C | server | `crypt[+0x24](ctx, ..., data)`: sets the world's key | key bytes | C |
| 0x15 | `TRANSPORT_TCP_CONNECT_WITH_UDP_REQUEST` | *RT_MSG_CLIENT_CONNECT_TCP_AUX_UDP* | C→S | 0x0016C710 (DME world connections) | server | [connect body](#l2-connect) | C |
| 0x16 | `TRANSPORT_UDP_HELLO` | *RT_MSG_CLIENT_CONNECT_AUX_UDP* | C→S (UDP) | 0x0016C908 on 0x18; resent every 200 ms while in state 6 (0x0016BE08) | server | 29 bytes: 3-byte version, u16 world (+0x18), u32 app id, 16-byte IP string, u16 UDP port, u16 my index | C |
| 0x17 | `TRANSPORT_UDP_READY` | *RT_MSG_CLIENT_CONNECT_READY_AUX_UDP* | C→S | 0x0016D2E0 on 0x19 | server | none | C |
| 0x18 | `TRANSPORT_UDP_SERVER_ADDRESS` | *RT_MSG_SERVER_INFO_AUX_UDP* | S→C | server | 0x0016D888: sends 0x16, state 6 | 16-byte IP string, u16 UDP port | C |
| 0x19 | `TRANSPORT_UDP_ACCEPTED` | *RT_MSG_SERVER_CONNECT_ACCEPT_AUX_UDP* | S→C | server | 0x0016D2E0 (state 6): sends 0x17 | (not read) | C |
| 0x1A | `TRANSPORT_CONNECT_COMPLETE` | *RT_MSG_SERVER_CONNECT_COMPLETE* | S→C | server | 0x0016D438: u16 → +0x58, state 8 (app messages flow), connect callback `(+0x80)(+0x7C, 1, index, u16, 0)` | u16 | C |
| 0x1B | `TRANSPORT_PEER_KEY_RELAY` | *RT_MSG_CLIENT_CRYPTKEY_PEER (Horizon: RT_MSG_CLIENT_CRYPTKEY_PEER)* | S→C | server | same handler as 0x13 (0x0016CFB0) | u16 target (clear), key | C |
| 0x1C | `TRANSPORT_SERVER_TEXT_NOTICE` | *RT_MSG_SERVER_SYSTEM_MESSAGE* | S→C | server | 0x0016D958 | (not read; I: Horizon says u8 severity, u8 encoding, u8 language, u8 end flag, text) | C |
| 0x1D | `TRANSPORT_MEMORY_QUERY_REQUEST / TRANSPORT_MEMORY_QUERY_ANSWER` | *RT_MSG_SERVER_CHEAT_QUERY* | S→C, C→S | server; reply by 0x0016D9A0 with id 0x1D (13 bytes) | 0x0016D9A0: hashes/reads memory (crypt +0x64..+0x70) | (I: Horizon says u8 query type, s32 sequence, u32 address, s32 length, data) | C |
| 0x1E | `TRANSPORT_MEMORY_WRITE` | *RT_MSG_SERVER_MEMORY_POKE* | S→C | server | 0x0016E168: memcpy to the address | u32 address, u32 length, bytes | C |

<a id="l2-connect"></a>**Connect bodies (C).**

| Message | Off | Size | Type | Field |
|---|---|---|---|---|
| 0x00 / 0x15 | 0 | 3 | u8[3] | version `01 08 01` (0x0016EA80) |
| | 3 | 2 | u16 | world id (connection +0x18; the Medius world of the DME connect) |
| | 5 | 4 | u32 | application id (`[[0x001A1B38]]`: 10683 = 0x29BB PAL at 0x001A3358, 10684 NTSC-U) |
| | 9 | 64 | u8[64] | session key encrypted with the server key (`crypt[+0x78]` makes it, `crypt[+0x48]` encrypts); 64 zero bytes when crypto is off |
| | 0x49 | n | | access-key blob (connection +0x34 pointer, +0x38 length) |
| 0x07 | 0 | 3 | u8[3] | server version (checked) |
| | 3 | 2 | u16 | my client index → +0x54 |
| | 5 | 2 | u16 | → +0x58 (I: Horizon says PlayerCount for Medius ≤ 1.08) |
| | 7 | 16 | char[16] | my IP as the server sees it → +0x60 |

Handshake (C): socket (rt_comm slot +0x14) → **0x15** (or 0x00) → **0x07** (or 0x06) → state 5 →
**0x18** → **0x16** over UDP → state 6 → **0x19** → **0x17** → **0x1A** → state 8; then 0x05 echoes and
0x0F/0x10 flushes from 0x0016BE08. App messages (Medius, DME) ride in 0x0B (to the server), 0x0A
(from it), 0x02/0x03 (via it to other clients).

<a id="l3"></a>
### 4.3 Layer 3: Medius lobby requests and responses (Medius client 2.7.1)

Library at core.text 0x0017CD78-0x00183C40 (request API 0x0017CD78-0x0017FC7C, response handlers
0x0017FFC8-0x00182600, registration 0x00182610). Names: the binary has no message-name strings, so
every message carries our name and, in the Horizon name column, the public one (from public Medius write-ups, used only to recognise the
message), next to the binary's evidence: the library's own struct size for that (class, type) (the
handler's return value / the send size, all 268 agree with the public layouts), the handler it
registers, and the call sites; and a descriptive name from what the code does with it.

**Framing (C, 0x00152FB8).** One RT app message (RT 0x0B up, 0x0A down) carries one or more records
`[u8 class][u8 type][struct of exactly <size> bytes]`, packed. Class 1 = Lobby, class 4 = LobbyExt
*(public names)*. Structs are little-endian; strings are fixed NUL-terminated arrays.
**Request header (C, every sender):** `+0x00 MessageID char[21]` (the game writes the 2-byte string
"1"; LOBBY_KEEP_ALIVE_REQUEST and the core LOBBY_ACCOUNT_INFO_REQUEST write an empty or 1-byte id), `+0x15 SessionKey char[17]`
(requests that carry one, copied by 0x001206F4 / MediusGetSessionKey 0x0017DF20), pad to 0x28.
**Response header (C):** `+0x00 MessageID[21]`, pad, `+0x18 s32 StatusCode` (except LOBBY_CITY_LIST_REQUEST,
below). The library never matches MessageID: the response's (class, type) picks the callback slot
(0x001EB570 + 4·slot, user data 0x001EB380 + 4·slot). Lists: one record per item, the last with
EndOfList = 1 (an empty list: one record, StatusCode 1 NoResult, EndOfList 1).
**Send** (C): every request goes through `MediusSendLobbyMessage(class, type, size, data)`
**0x0017DFA8** (77 call sites in 74 functions) → `0x0014AC48(0x40, [0x001A30DC], 0xFFFF, ...)`:
reliable (TCP), to the lobby server, in order. **Receive** (C): MediusUpdate 0x0017E208 (and its
twins 0x0017E1A0/0x0017E2D0, all from the net update 0x001959F8, pumped by the game through
0x00195410) → 0x00152FB8 → the library handler → the game's callback, mostly through the core
trampolines 0x00197638-0x001980D8 into the level-39 table 0x0022F280 (filled by L39_006D7930).
Marks: **V** request sent and its reply consumed in the port's runs (logged by
`OPENRAC_RAC3_NET_LOG`), **C** read in the code, **I** inferred.

<a id="l3-status"></a>**StatusCode values** (C: the name table MediusCallbackStatus at 0x001A3128, not referenced
by code): 0 Success, 1 NoResult, 2 RequestAccepted, 3 WorldCreatedSizeReduced, 4 Pass; -1000
BeginSessionFailed, -999 AccountAlreadyExists, -998 AccountNotFound, -997 AccountLoggedIn, -996
EndSessionFailed, -995 LoginFailed, -994 RegistrationFailed, -993 IncorrectLoginStep, -992
AlreadyLeaderOfClan, -991 WMError, -990 NotClanLeader, -989 PlayerNotPrivileged, -988 DBError,
-987 DMEError, -986 ExceedsMaxWorlds, -985 RequestDenied, -984/-983/-982 Set/Clear/GetGameListFilter
Failed, -981 NumFiltersAtMax, -980 FilterNotFound, -979 InvalidRequestMsg, -978 InvalidPassword,
-977 GameNotFound, -976 ChannelNotFound, -975 GameNameExists, -974 ChannelNameExists, -973
GameNameNotFound, -972 PlayerBanned, -971 ClanNotFound, -970 ClanNameInUse, -969 SessionKeyInvalid,
-968 TextStringInvalid, -967 FilterFailed, -966 Fail. API return codes (MediusErrorCode, 0x001A3270):
0 None, -5 SendingMessage, -11 SessionInactive, -14 NoResult, -15 NotInitialized, -16
NotConnected, -17 AlreadyConnected, -19 CallMediusCloseBareBeforeReinitializing.

**How many messages.** The library registers 267 (class, type) handlers (0x00182610). It can send
**77 requests** (one per (class, type); the "79" is not a count in the binary: 77 requests plus
LOBBY_CHAT_LINE_NOTICE and LOBBY_SERVER_ERROR_NOTICE, the two unsolicited messages the game registers callbacks for, is
the nearest reading). The game calls 71 of them; the other 6 are library-internal (LOBBY_SELF_HOSTED_GAME_CREATE_REQUEST,
the four file transfers, LOBBY_FILE_CHUNK). It handles 5 unsolicited server messages. The
remaining 117 registered types are never sent or used by this build ([list](#l3-unused)).

<a id="l3-exchanges"></a>
#### 4.3.1 Every exchange

Sender = the API function ← the game function that fills the struct (L39 = level 39, the lobby;
core = the executable's net code). Receiver = the library handler → the game's handler. Sizes are
request / reply. Fields: the offsets the game writes (C), beyond the header; field tables linked. On
the clan, buddy, ignore and ladder rows the field *names* come from the public layouts (I) unless the
game's use shows them; their offsets and constants are read at the call sites (`protocol-v2/medius/reqfields.txt`).

| Req → reply | Name | Horizon name | Size | Sender: when | Receiver: what it does | Fields | Mark |
|---|---|---|---|---|---|---|---|
| 1/0x00 → none | `LOBBY_GAME_REPORT` | *WorldReport0* | 0x180 / — | 0x0017F010 ← core 0x00196478 (fills 0x00196380): at create (L39_006D3A30), every 15 s and when flagged (net update 0x001959F8, host only), and at leave with WorldStatus 3 (0x00196038) | server: the game's listing (LOBBY_GAME_LIST_ENTRY and LOBBY_GAME_INFO_ANSWER echo it) | [table](#l3-worldreport) | V |
| 1/0x01 → none | `LOBBY_PLAYER_STATS_REPORT` | *PlayerReport* | 0x118 / — | 0x0017EFB0 ← core 0x00196218: in a world, every 15 s or when net+0x47C is set | server | +0x00 SessionKey, +0x14 MediusWorldID, +0x18 0x34 bytes of stat words from net+0x88, rest of Stats[256] zero | V |
| 1/0x02 → none | `LOBBY_GAME_LEAVE_REPORT` | *EndGameReport* | 0x7C / — | 0x0017F070 ← core 0x00196038 (leave: L39_006D40B0, L39_006AEF70, L39 0x005FBF18), after the final LOBBY_GAME_REPORT | server | +0x00 SessionKey, +0x14 MediusWorldID, +0x18 "" , +0x58 "", +0x78 0 (offsets C; I: Horizon says WinningTeam[64], WinningPlayer[32], FinalScore) | V |
| 1/0x03 → 1/0x04 | `LOBBY_SESSION_OPEN_REQUEST / LOBBY_SESSION_OPEN_ANSWER` | *SessionBegin / SessionBeginResponse* | 0x1C / 0x30 | 0x0017E370 ← L39_006DC7C8: after each connect to the authentication server | 0x00180020 copies +0x1C SessionKey to 0x001A30E8 when status 0 → L39_006DCD38: clears conn+0x99, keeps the reply | [table](#l3-session) | V |
| 1/0x05 → 1/0x06 | `LOBBY_SESSION_CLOSE_REQUEST / LOBBY_SESSION_CLOSE_ANSWER` | *SessionEnd / SessionEndResponse* | 0x26 / 0x1C | 0x0017E3E8 ← L39_006DCAD0: log out | 0x00180088 clears the key → L39_006DCCE0: status | header only | C |
| 1/0x07 → 1/0x08 | `LOBBY_LOGIN_REQUEST / LOBBY_LOGIN_ANSWER` | *AccountLogin / AccountLoginResponse* | 0x66 / 0xC4 | 0x0017E4E0 ← L39_006CCE90 (from L39_006CCD08, login screen 0x0068C4E0) | 0x001800E8 saves reply +0x44 to 0x001E7E08 → L39_006CD2C8: AccountID → net+0x34; -997 → log out and retry | [table](#l3-session) | V |
| 1/0x11 → 1/0x12 | `LOBBY_CAREER_STATS_UPLOAD_REQUEST / LOBBY_CAREER_STATS_UPLOAD_ANSWER` | *AccountUpdateStats / AccountUpdateStatsResponse* | 0x126 / 0x1C | 0x0017E600 ← core 0x00196700: net update when not in a world and net+0x47C set; L39 0x006E0B38 | 0x00180288 → core 0x00196CF0: net+0x628 = 0, net+0x62C = status | +0x26 Stats[256] (the game's stat words, de-obfuscated from 0x00240410..) | V |
| 1/0x15 → 1/0x16 | `LOBBY_LOGOUT_REQUEST / LOBBY_LOGOUT_ANSWER` | *AccountLogout / AccountLogoutResponse* | 0x26 / 0x1C | 0x0017E568 ← L39_006CD038: after -997 at login, or -991 | 0x00180148 → L39_006CD488: status (-988/-991 special) | header only | C |
| 1/0x17 → 1/0x18 | `LOBBY_ACCOUNT_ID_REQUEST / LOBBY_ACCOUNT_ID_ANSWER` | *AccountGetID / AccountGetIDResponse* | 0x46 / 0x20 | 0x0017F468 ← L39_006D9C90 (buddy/clan screens) | 0x00181220 → L39_006D9E10 | +0x26 AccountName[32]; reply +0x18 AccountID, +0x1C StatusCode (order as copied by L39_006D9C90) | C |
| 1/0x1B → 1/0x1C | `LOBBY_KEEP_ALIVE_REQUEST / LOBBY_KEEP_ALIVE_ANSWER` | *GetMyIP / GetMyIPResponse* | 0x26 / 0x30 | 0x0017F360 ← core 0x001959F8: online, ≥ 2 clients, the player stream silent > 1.5 s, none pending | 0x001810E0 → core 0x00197638: clears the pending byte, net+0x7D0 = net time; the IP (+0x1C) is not read | header (empty MessageID) | V |
| 1/0x1F → 1/0x20 | `LOBBY_SELF_HOSTED_GAME_CREATE_REQUEST / LOBBY_SELF_HOSTED_GAME_CREATE_ANSWER` | *CreateGameOnSelf / CreateGameOnSelfResponse* | 0xEC / 0x20 | 0x0017DC48 (deferred sender; the tag 0x12 that would queue it has no setter) | 0x00180350 (slot 16) | addresses at +0xBC | C (never sent) |
| 1/0x25 → 1/0x26 | `LOBBY_CHANNEL_JOIN_REQUEST / LOBBY_CHANNEL_JOIN_ANSWER` | *JoinChannel / JoinChannelResponse* | 0x4C / 0xB8 | 0x0017E920 ← L39_006DA680(chan, world, password): after picking a channel | 0x00180428 → L39_006DA878: copies the reply; the game reconnects to its +0x1C NetConnectionInfo, LOBBY_PRESENCE_UPDATE(1), 0x001A5D48 = world | [table](#l3-channels) | V |
| 1/0x2F → 1/0x30 | `LOBBY_GAME_PLAYER_LIST_REQUEST / LOBBY_GAME_PLAYER_LIST_ENTRY` | *GameWorldPlayerList / GameWorldPlayerListResponse* | 0x2C / 0x148 ×n | 0x0017E9B8 ← L39_006D45B8, L39_006D48C8 (game info and staging screens) | 0x00180538 → L39_006D4688 / L39_006D4A68: one record per player | [table](#l3-games) | C |
| 1/0x31 → 1/0x32 | `LOBBY_ACCOUNT_INFO_REQUEST / LOBBY_ACCOUNT_INFO_ANSWER` | *PlayerInfo / PlayerInfoResponse* | 0x2C / 0x148 | 0x0017EA38 ← L39_006D9328 (+0x28 AccountID), core 0x00199C80 (while the host builds OBJECT_GAME_SETTINGS) | 0x00180578 → L39_006D9808: copies 0x148 to its context, clears the wait byte | req +0x28 AccountID; reply fields: [table](#l3-misc) | V |
| 1/0x33 → 1/0x34 | `LOBBY_GAME_INFO_REQUEST / LOBBY_GAME_INFO_ANSWER` | *GameInfo0 / GameInfoResponse0* | 0x2C / 0x18C | 0x0017EAB8 ← L39_006D4188, L39_006D4380 (game details; the host's create check polls it ≤ 21 times) | 0x001805B8 → L39_006D4278 / L39_006D44F0: copies; the host compares it with its LOBBY_GAME_REPORT | [table](#l3-games) | V |
| 1/0x35 → 1/0x36 | `LOBBY_CHANNEL_INFO_REQUEST / LOBBY_CHANNEL_INFO_ANSWER` | *ChannelInfo / ChannelInfoResponse* | 0x2C / 0x64 | 0x0017EB38 ← L39_006DB750 | 0x001805F8 → L39_006DB890: copies 0x64 to channel ctx+0xF8 | req +0x28 MediusWorldID; reply: [table](#l3-misc) | V |
| 1/0x39 → 1/0x3A | `LOBBY_PLAYER_FIND_REQUEST / LOBBY_PLAYER_FIND_ANSWER` | *FindPlayer / FindPlayerResponse* | 0x50 / 0x70 | 0x0017EBB8 ← L39_006D98C8 (by id), L39_006D9A40 (by name) | 0x00180678 → L39_006D9BC0 | +0x28 search type (0 id, 1 name: C, agrees with Horizon), +0x2C AccountID, +0x30 name[32] | C |
| 1/0x3B → none | `LOBBY_CHAT_LINE` | *ChatMessage* | 0x70 / — | 0x0017EC38 ← L39_006DA090 (to all), L39_006D9E68 (whisper), after LOBBY_CHAT_TEXT_CHECK_REQUEST | server (others get LOBBY_CHAT_LINE_NOTICE) | +0x28 type (0 broadcast, 1 whisper: C, agrees with Horizon), +0x2C target (-1 all), +0x30 Message[64] | C |
| 1/0x3F → 1/0x40 | `LOBBY_BUDDY_ADD_REQUEST / LOBBY_BUDDY_ADD_ANSWER` | *AddToBuddyList / AddToBuddyListResponse* | 0x2C / 0x1C | 0x0017ECA8 ← L39_006CDC30 | 0x00180778 → L39_006CDD90 | +0x28 AccountID | C |
| 1/0x41 → 1/0x42 | `LOBBY_BUDDY_REMOVE_REQUEST / LOBBY_BUDDY_REMOVE_ANSWER` | *RemoveFromBuddyList / RemoveFromBuddyListResponse* | 0x2C / 0x1C | 0x0017ED28 ← L39_006CDDB0 | 0x001807B8 → L39_006CDF18 | +0x28 AccountID | C |
| 1/0x47 → 1/0x48 | `LOBBY_LICENCE_TEXT_REQUEST / LOBBY_LICENCE_TEXT_PART` | *Policy / PolicyResponse* | 0x2C / 0x120 ×n | 0x0017EF30 ← L39_006DDE00 (licence screen 0x006AF318) | 0x00180950 → L39_006DDF78: appends +0x1C Text[256] until +0x11C EndOfText | [table](#l3-session) | V |
| 1/0x49 → none | `LOBBY_PRESENCE_UPDATE` | *UpdateUserState* | 0x18 / — | 0x0017E310 ← L39_006DD060 (1 after each lobby connect), L39_006D40B0 (2 then 1 on leaving a game) | server | [table](#l3-session) | V |
| 1/0x4B → 1/0x4D | `LOBBY_NEWS_REQUEST / LOBBY_NEWS_ENTRY` | *GetAnnouncements / GetAnnouncementsResponse* | 0x2C / 0x40C ×n | 0x0017F0D8 ← L39_006DD860 (arg 0) | 0x001809A0 → L39_006DD9B0: shows the text, or parses it as lobby settings when it starts with "{RATCHET3_LOBBY_SETTINGS}" ([4.3.3](#l3-settings)) | +0x28 ApplicationID (0x00183BDC); reply [table](#l3-session) | V |
| 1/0x4C → 1/0x4D | `LOBBY_ALL_NEWS_REQUEST / LOBBY_NEWS_ENTRY` | *GetAllAnnouncements / GetAnnouncementsResponse* | 0x2C / 0x40C ×n | 0x0017F158 ← L39_006DD860 (arg 1) | as 1/0x4B | as 1/0x4B | V |
| 1/0x4E → 1/0x4F | `LOBBY_GAME_LIST_FILTER_ADD_REQUEST / LOBBY_GAME_LIST_FILTER_ADD_ANSWER` | *SetGameListFilter0 / SetGameListFilterResponse0* | 0x34 / 0x1C | 0x0017F1D8 ← L39_006D52D0(list, field, op, value), from L39_006CC930 per active search option | 0x001809E0 → L39_006D5440: status | [table](#l3-games) | V |
| 1/0x50 → 1/0x51 | `LOBBY_GAME_LIST_FILTER_REMOVE_REQUEST / LOBBY_GAME_LIST_FILTER_REMOVE_ANSWER` | *ClearGameListFilter0 / ClearGameListFilterResponse* | 0x2C / 0x1C | 0x0017F258 ← L39_006D5460(list, id) | 0x00180A20 → L39_006D55C0: 0 or -980 both count as cleared | +0x28 FilterID | V |
| 1/0x54 → 1/0x55 | `LOBBY_CLAN_CREATE_REQUEST / LOBBY_CLAN_CREATE_ANSWER` | *CreateClan / CreateClanResponse* | 0x4C / 0x20 | 0x0017CD78 ← L39_006CEEE0 | 0x00180AA0 → L39_006CF080 | +0x28 AppID, +0x2C ClanName[32] | C |
| 1/0x56 → 1/0x57 | `LOBBY_CLAN_DISBAND_REQUEST / LOBBY_CLAN_DISBAND_ANSWER` | *DisbandClan / DisbandClanResponse* | 0x2C / 0x1C | 0x0017CDF8 ← L39_006CF0A0 | 0x00180AE0 → L39_006CF218 | +0x28 ClanID | C |
| 1/0x58 → 1/0x59 | `LOBBY_CLAN_BY_ID_REQUEST / LOBBY_CLAN_BY_ID_ANSWER` | *GetClanByID / GetClanByIDResponse* | 0x30 / 0x168 | 0x0017CEF8 ← L39_006D31B8 | 0x00180B20 → L39_006D3318 | +0x28 AppID, +0x2C ClanID | C |
| 1/0x5A → 1/0x5B | `LOBBY_CLAN_BY_NAME_REQUEST / LOBBY_CLAN_BY_NAME_ANSWER` | *GetClanByName / GetClanByNameResponse* | 0x4C / 0x148 | 0x0017CE78 ← L39_006D2FA0 | 0x00180B60 → L39_006D30F8 | +0x28 AppID, +0x2C ClanName[32] | C |
| 1/0x5C → 1/0x5D | `LOBBY_CLAN_LEADER_TRANSFER_REQUEST / LOBBY_CLAN_LEADER_TRANSFER_ANSWER` | *TransferClanLeadership / TransferClanLeadershipResponse* | 0x4C / 0x1C | 0x0017CF78 ← L39_006CF238 | 0x00180BA0 → L39_006CF3C8 | +0x28 new leader AccountID, +0x2C name[32] | C |
| 1/0x60 → 1/0x61 | `LOBBY_CLAN_MEMBER_REMOVE_REQUEST / LOBBY_CLAN_MEMBER_REMOVE_ANSWER` | *RemovePlayerFromClan / RemovePlayerFromClanResponse* | 0x30 / 0x1C | 0x0017CFF8 ← L39_006D0228 | 0x00180C20 → L39_006D0398 | +0x28 AccountID, +0x2C ClanID | C |
| 1/0x62 → 1/0x63 | `LOBBY_CLAN_INVITE_REQUEST / LOBBY_CLAN_INVITE_ANSWER` | *InvitePlayerToClan / InvitePlayerToClanResponse* | 0xF4 / 0x1C | 0x0017D078 ← L39_006CFEA8 | 0x00180C60 → L39_006D0058 | +0x28 AccountID, +0x2C invite message | C |
| 1/0x64 → 1/0x65 | `LOBBY_CLAN_INVITATION_LIST_REQUEST / LOBBY_CLAN_INVITATION_ENTRY` | *CheckMyClanInvitations / CheckMyClanInvitationsResponse* | 0x30 / 0x118 ×n | 0x0017D0F8 ← L39_006D1B40 | 0x00180CA0 → L39_006D1BF8 | +0x28 Start = 1, +0x2C PageSize | C |
| 1/0x66 → 1/0x67 | `LOBBY_CLAN_INVITATION_REPLY_REQUEST / LOBBY_CLAN_INVITATION_REPLY_ANSWER` | *RespondToClanInvitation / RespondToClanInvitationResponse* | 0xF8 / 0x1C | 0x0017D1F8 ← L39_006D03B8 | 0x00180D20 → L39_006D0550 | +0x28 invitation id, +0x2C response, +0x30 message | C |
| 1/0x68 → 1/0x69 | `LOBBY_CLAN_INVITATION_REVOKE_REQUEST / LOBBY_CLAN_INVITATION_REVOKE_ANSWER` | *RevokeClanInvitation / RevokeClanInvitationResponse* | 0x2C / 0x1C | 0x0017D278 ← L39_006D0078 | 0x00180D60 → L39_006D0208 | +0x28 AccountID | C |
| 1/0x6A → 1/0x6B | `LOBBY_CLAN_CHALLENGE_REQUEST / LOBBY_CLAN_CHALLENGE_ANSWER` | *RequestClanTeamChallenge / RequestClanTeamChallengeResponse* | 0xF4 / 0x1C | 0x0017D4F8 ← L39_006CF920 | 0x00180DA0 → L39_006CFAD0 | +0x28 ClanID, +0x2C message | C |
| 1/0x6C → 1/0x6D | `LOBBY_CLAN_MESSAGE_LIST_REQUEST / LOBBY_CLAN_MESSAGE_ENTRY` | *GetMyClanMessages / GetMyClanMessagesResponse* | 0x34 / 0xEC ×n | 0x0017D2F8 ← L39_006D0DD0 | 0x00180DE0 → L39_006D12C8 | +0x28 ClanID, +0x2C Start = 1, +0x30 PageSize | C |
| 1/0x6E → 1/0x6F | `LOBBY_CLAN_MESSAGE_POST_REQUEST / LOBBY_CLAN_MESSAGE_POST_ANSWER` | *SendClanMessage / SendClanMessageResponse* | 0xEE / 0x1C | 0x0017D378 ← L39_006CF3E8 | 0x00180E20 → L39_006CF588 | +0x26 message | C |
| 1/0x70 → 1/0x71 | `LOBBY_CLAN_MESSAGE_EDIT_REQUEST / LOBBY_CLAN_MESSAGE_EDIT_ANSWER` | *ModifyClanMessage / ModifyClanMessageResponse* | 0xF4 / 0x1C | 0x0017D3F8 ← L39_006CF5A8 | 0x00180E60 → L39_006CF750 | +0x28 message id, +0x2C message | C |
| 1/0x72 → 1/0x73 | `LOBBY_CLAN_MESSAGE_DELETE_REQUEST / LOBBY_CLAN_MESSAGE_DELETE_ANSWER` | *DeleteClanMessage / DeleteClanMessageResponse* | 0x2C / 0x1C | 0x0017D478 ← L39_006CF770 | 0x00180EA0 → L39_006CF900 | +0x28 message id | C |
| 1/0x74 → 1/0x75 | `LOBBY_CLAN_CHALLENGE_REPLY_REQUEST / LOBBY_CLAN_CHALLENGE_REPLY_ANSWER` | *RespondToClanTeamChallenge / RespondToClanTeamChallengeResponse* | 0xF8 / 0x1C | 0x0017D578 ← L39_006CFAF0 | 0x00180EE0 → L39_006CFCB0 | +0x28 challenge id, +0x2C response, +0x30 message | C |
| 1/0x76 → 1/0x77 | `LOBBY_CLAN_CHALLENGE_REVOKE_REQUEST / LOBBY_CLAN_CHALLENGE_REVOKE_ANSWER` | *RevokeClanTeamChallenge / RevokeClanTeamChallengeResponse* | 0x2C / 0x1C | 0x0017D5F8 ← L39_006CFCD0 | 0x00180F20 → L39_006CFE68 | +0x28 challenge id | C |
| 1/0x78 → 1/0x79 | `LOBBY_CLAN_CHALLENGE_HISTORY_REQUEST / LOBBY_CLAN_CHALLENGE_HISTORY_ENTRY` | *GetClanTeamChallengeHistory / GetClanTeamChallengeHistoryResponse* | 0x38 / 0x28 ×n | 0x0017D800 ← L39_006D29F0 | 0x00181060 → L39_006D2AC0 | +0x28 ClanID, +0x2C, +0x30 Start = 1, +0x34 PageSize | C |
| 1/0x7A → 1/0x7B | `LOBBY_CLAN_INVITATIONS_SENT_REQUEST / LOBBY_CLAN_INVITATIONS_SENT_ENTRY` | *GetClanInvitationsSent / GetClanInvitationsSentResponse* | 0x30 / 0x114 ×n | 0x0017D178 ← L39_006D1658 | 0x00180CE0 → L39_006D1710 | +0x28 Start = 1, +0x2C PageSize | C |
| 1/0x7C → 1/0x7D | `LOBBY_MY_CLAN_REQUEST / LOBBY_MY_CLAN_ENTRY` | *GetMyClans / GetMyClansResponse* | 0x30 / 0x170 ×n | 0x0017D6F8 ← L39_006CEA18 (connect flow, clan screens) | 0x00180F60 → L39_006CED88: ClanID → net+0x38, name → net+0x3C, leader → net+0x5D | [table](#l3-misc) | V |
| 1/0x7E → 1/0x7F | `LOBBY_CLAN_ALL_MESSAGES_REQUEST / LOBBY_CLAN_ALL_MESSAGES_ENTRY` | *GetAllClanMessages / GetAllClanMessagesResponse* | 0x30 / 0xF0 ×n | 0x0017D780 ← L39_006D0DD0 | 0x00181020 → L39_006D0F08 | +0x28 Start = 1, +0x2C PageSize | C |
| 1/0x82 → 1/0x83 | `LOBBY_CLAN_CHALLENGE_LIST_REQUEST / LOBBY_CLAN_CHALLENGE_ENTRY` | *GetClanTeamChallenges / GetClanTeamChallengesResponse* | 0x3C / 0x1C4 ×n | 0x0017D678 ← L39_006D2500 | 0x00180FA0 → L39_006D25E0 | +0x28 ClanID, +0x2C Start = 1, +0x30, +0x34, +0x38 | C |
| 1/0x84 → 1/0x85 | `LOBBY_CLAN_STATS_UPLOAD_REQUEST / LOBBY_CLAN_STATS_UPLOAD_ANSWER` | *UpdateClanStats / UpdateClanStatsResponse* | 0x12C / 0x1C | 0x0017D880 ← core 0x00196F18 | 0x001810A0 → core 0x001970E0: net+0x624 = status | +0x28 ClanID, +0x2C stats (4 × 8 bytes copied) | C |
| 1/0x88 → 1/0x89 | `LOBBY_WORLD_SECURITY_REQUEST / LOBBY_WORLD_SECURITY_ANSWER` | *GetWorldSecurityLevel / GetWorldSecurityLevelResponse* | 0x30 / 0x28 | 0x0017F3E0 ← L39_006DE380 | 0x00181160 → L39_006DE4E0 | +0x28 MediusWorldID, +0x2C AppType | C |
| 1/0x8C → 1/0x8D | `LOBBY_CITY_LIST_REQUEST / LOBBY_CITY_LIST_ENTRY` | *GetLocations / GetLocationsResponse* | 0x26 / 0x64 ×n | 0x0017F4E8 ← L39_006D7018 (connect screen 0x0068BAD8, city screens) | 0x00181260 → L39_006D7138: keeps ids 40..99; none kept → the game's own five cities | [table](#l3-locations) | V |
| 1/0x96 → 1/0x97 | `LOBBY_CHAT_TOGGLE_REQUEST / LOBBY_CHAT_TOGGLE_ANSWER` | *ChatToggle / ChatToggleResponse* | 0x2C / 0x1C | 0x0017F590 ← L39_006DE030 (0), L39_006DE180 (1) | 0x001813E0 → L39_006DE2D0: status → ctx+0x2F58 | +0x28 0 / 1 (off/on: I, public enum) | V |
| 1/0x98 → 1/0x99 | `LOBBY_CHAT_TEXT_CHECK_REQUEST / LOBBY_CHAT_TEXT_CHECK_ANSWER` | *TextFilter / TextFilterResponse* | 0x6C / 0x5C | 0x0017E720 ← L39_006DD608 (before LOBBY_CHAT_LINE) | 0x00181420 → L39_006DD770 | +0x28 type, +0x2C Text[64]; reply +0x1C Text[64] (I) | C |
| 1/0xA3 → 1/0xA4 | `LOBBY_LOCALE_SET_REQUEST / LOBBY_LOCALE_SET_ANSWER` | *SetLocalizationParams / SetLocalizationParamsResponse* | 0x30 / 0x1C | 0x0017F748 ← L39_006DC7C8 after LOBBY_SESSION_OPEN_REQUEST | 0x00181598 → L39_006DD3D0: status ≠ 0 → UI error 0x51; clears conn+0x9C | [table](#l3-session) | V |
| 1/0xA5 → 1/0xA6 | `LOBBY_FILE_CREATE_REQUEST / LOBBY_FILE_CREATE_ANSWER` | *FileCreate / FileCreateResponse* | 0x1D8 / 0xC8 | 0x0017FCB0 (reconnect resume only) | 0x001819B0 (slot 103) | (library-internal) | C (game never) |
| 1/0xA7 → 1/0xA9 | `LOBBY_FILE_UPLOAD_REQUEST / LOBBY_FILE_CHUNK_REQUEST` | *FileUpload / FileUploadServerReq* | 0xCC / 0x28 | 0x0017FCB0 (resume only) | 0x001819F8 LOBBY_FILE_CHUNK_REQUEST: answers with 1/0xA8 | (library-internal) | C (game never) |
| 1/0xA8 → none | `LOBBY_FILE_CHUNK` | *FileUploadResponse* | 0x1FC / — | handler 0x001819F8 (answer to LOBBY_FILE_CHUNK_REQUEST) | server | (library-internal) | C (game never) |
| 1/0xAA → 1/0xAB | `LOBBY_FILE_CLOSE_REQUEST / LOBBY_FILE_CLOSE_ANSWER` | *FileClose / FileCloseResponse* | 0xC4 / 0xC8 | 0x0017FCB0 (resume only) | 0x00181AD8 | (library-internal) | C (game never) |
| 1/0xAC → 1/0xAD | `LOBBY_FILE_DOWNLOAD_REQUEST / LOBBY_FILE_DOWNLOAD_ANSWER` | *FileDownload / FileDownloadResponse* | 0xC4 / 0x1FC | 0x0017FCB0 (resume only) | 0x00181B18 | (library-internal) | C (game never) |
| 1/0xC0 → 1/0xC1 | `LOBBY_IGNORE_LIST_REQUEST / LOBBY_IGNORE_LIST_ENTRY` | *GetIgnoreList / GetIgnoreListResponse* | 0x26 / 0x48 ×n | 0x0017EDB0 ← L39_006D5D68 | 0x00180890 → L39_006D5DF8 | header only | C |
| 1/0xC2 → 1/0xC3 | `LOBBY_IGNORE_ADD_REQUEST / LOBBY_IGNORE_ADD_ANSWER` | *AddToIgnoreList / AddToIgnoreListResponse* | 0x2C / 0x1C | 0x0017EE30 ← L39_006D6210 | 0x001808D0 → L39_006D6378 | +0x28 AccountID | C |
| 1/0xC4 → 1/0xC5 | `LOBBY_IGNORE_REMOVE_REQUEST / LOBBY_IGNORE_REMOVE_ANSWER` | *RemoveFromIgnoreList / RemoveFromIgnoreListResponse* | 0x2C / 0x1C | 0x0017EEB0 ← L39_006D6398 | 0x00180910 → L39_006D6500 | +0x28 AccountID | C |
| 1/0xD2 → 1/0xD3 | `LOBBY_CLAN_LADDER_REQUEST / LOBBY_CLAN_LADDER_ENTRY` | *ClanLadderList / ClanLadderListResponse* | 0x28 / 0x48 ×n | 0x0017D908 ← L39_006D2030 | 0x00181618 → L39_006D20E8 | +0x18, +0x1C, +0x20, +0x24 (sort, start, page: names I) | C |
| 1/0xD6 → 1/0xD7 | `LOBBY_BUDDY_LIST_REQUEST / LOBBY_BUDDY_LIST_ENTRY` | *GetBuddyList_ExtraInfo / GetBuddyList_ExtraInfoResponse* | 0x15 / 0xD0 ×n | 0x0017F7D8 ← L39_006CD768 | 0x00181698 → L39_006CD808: copies +0x00..0xC0, EndOfList +0xCC | MessageID only; reply: [table](#l3-misc) | V |
| 1/0xDA → 1/0xDB | `LOBBY_CLAN_MEMBER_LIST_REQUEST / LOBBY_CLAN_MEMBER_ENTRY` | *GetClanMemberList_ExtraInfo / GetClanMemberList_ExtraInfoResponse* | 0x24 / 0x1DC ×n | 0x0017D990 ← L39_006D08E8 | 0x00181758 → L39_006D0990 | +0x18 ClanID, +0x1C, +0x20 (start, page) | C |
| 1/0xDC → 1/0xDD | `LOBBY_CHANNEL_PLAYER_LIST_REQUEST / LOBBY_CHANNEL_PLAYER_ENTRY` | *GetLobbyPlayerNames_ExtraInfo / GetLobbyPlayerNames_ExtraInfoResponse* | 0x1C / 0xD0 ×n | 0x0017F858 ← L39_006DAB18 | 0x00181718 → L39_006DABF0 | +0x18 MediusWorldID; entry +0x1C AccountID, +0x20 AccountName[32] (the PLAYERS list's text, L39_006BDE00), +0x40..+0xCB copied whole (I: the online state), +0xCC EndOfList | C |
| 1/0xEA → 1/0xEB | `LOBBY_GAME_LIST_REQUEST / LOBBY_GAME_LIST_ENTRY` | *GameList_ExtraInfo0 / GameList_ExtraInfoResponse0* | 0x1A / 0x190 ×n | 0x0017F8D0 ← L39_006D5AB8 (list screens; refreshed by L39_006D8B88) | 0x00181798 → L39_006D55E0: keeps records with status 0, PlayerCount ≠ 0, name ≠ "\t[DEAD GAME]" | [table](#l3-games) | V |
| 1/0xF1 → 1/0xF2 | `LOBBY_LADDER_POSITION_REQUEST / LOBBY_LADDER_POSITION_ANSWER` | *LadderPosition_ExtraInfo / LadderPosition_ExtraInfoResponse* | 0x24 / 0x24 | 0x0017FA40 ← L39_006D6CF8 | 0x00181970 → L39_006D6808 | +0x18, +0x1C, +0x20 (id, type, sort: names I) | C |
| 1/0xF3 → 1/0x24 | `LOBBY_GAME_JOIN_REQUEST / LOBBY_GAME_JOIN_ANSWER` | *JoinGame / JoinGameResponse* | 0xC4 / 0xBC | 0x0017E828 ← L39_006D34D8 (join screens; L39_006D3A30 for the host's own world) | 0x001803E8 → L39_006D3950: status; then the DME connect 0x00195530 on reply +0x20 | [table](#l3-games) | V |
| 1/0xF4 → 1/0x1E | `LOBBY_GAME_CREATE_REQUEST / LOBBY_GAME_CREATE_ANSWER` | *CreateGame1 / CreateGameResponse* | 0xD4 / 0x20 | 0x0017E698 ← L39_006D3A30 (create screen L39_0069A630 via L39_0069AEF0) | 0x00180310 → L39_006D4030: world id stored (0x0019B5B8); -975 → UI 0x2B, -967 → 3, else 0x2A | [table](#l3-games) | V |
| 4/0x0A → none | `LOBBY_DNAS_SIGNATURE_REPORT` | *DnasSignaturePost* | 0x50 / — | 0x0017E480 ← L39_0068C210 after login to the authentication server | server | +0x15 SessionKey, +0x28 DNAS data (L39_0067BBE8; the port writes none; I: Horizon says +0x28 DnasCategory, +0x2C u8 length, +0x2D signature[32]) | C |
| 4/0x0B → 1/0xCF or 4/0x0C | `LOBBY_LADDER_STATS_WRITE_REQUEST / LOBBY_LADDER_STATS_WRITE_ANSWER` | *UpdateLadderStatsWide / UpdateLadderStatsResponse* | 0x1AC / 0x1C | 0x0017FAC8 ← core 0x00196510 (via L39_006D6E30, 6 callers); waits ≤ 5 s | 0x00181878 / 0x001818B0 (one slot, 68) → core 0x001966E8: net+0x60C = 0, net+0x610 = status | +0x18 LadderType (0; I: Horizon says Player), +0x1C s32[100] Stats (agrees with Horizon) | V |
| 4/0x0D → 4/0x0E | `LOBBY_LADDER_STATS_READ_REQUEST / LOBBY_LADDER_STATS_READ_ANSWER` | *GetLadderStatsWide / GetLadderStatsWideResponse* | 0x20 / 0x1B0 | 0x0017FB48 ← core 0x00196D08 (via L39_006D6E50, 15 callers: connect screen with the AccountID, clan screens); waits ≤ 5 s | 0x00181930 → core 0x00196E38: status → net+0x61C, +0x20 Stats[100] → the caller's buffer (net+0x618) | +0x18 AccountID or ClanID, +0x1C LadderType (0) | V |
| 4/0x0F → 1/0xF0 | `LOBBY_LADDER_PAGE_REQUEST / LOBBY_LADDER_PAGE_ENTRY` | *LadderList_ExtraInfo / LadderList_ExtraInfoResponse* | 0x28 / 0x1D8 ×n | 0x0017F9C0 ← L39_006D6750 | 0x00181828 → L39_006D68C0 | +0x18..+0x24 (field, sort, start, page: names I) | C |
| 4/0x12 → 4/0x13 | `LOBBY_CHANNEL_FILTER_SET_REQUEST / LOBBY_CHANNEL_FILTER_SET_ANSWER` | *SetLobbyWorldFilter / SetLobbyWorldFilterResponse* | 0x30 / 0x34 | 0x0017FBC8 ← L39_006DC148 (city chosen), L39_006DC1D8 (game chat channels), L39_006DB5D0 (clear); the API keeps a copy the reconnect resume re-sends | 0x00182548 → L39_006DB5B0 / L39_006DB730: status | [table](#l3-channels) | V |
| 4/0x14 → 1/0x22 | `LOBBY_CHANNEL_CREATE_REQUEST / LOBBY_CHANNEL_CREATE_ANSWER` | *CreateChannel / CreateChannelResponse* | 0xA4 / 0x20 | 0x0017E7A0 ← L39_006DA3F8 (when no listed channel fits; also a game's chat channel) | 0x001803A0 → L39_006DA628 | [table](#l3-channels) | C |
| 4/0x15 → 1/0xED | `LOBBY_CHANNEL_LIST_REQUEST / LOBBY_CHANNEL_LIST_ENTRY` | *ChannelList_ExtraInfo1 / ChannelList_ExtraInfoResponse* | 0x1A / 0x80 ×n | 0x0017F948 ← L39_006DAFC8 (channel pick L39_006DB948) | 0x001817E0 → L39_006DB098: records until EndOfList | [table](#l3-channels) | C |

<a id="l3-unsolicited"></a>**Unsolicited server → client** (callbacks given at MediusInitialize 0x0017DE30 by L39_006D8D80):

| Type | Name | Horizon name | Size | Receiver: what it does | Mark |
|---|---|---|---|---|---|
| 1/0x3C | `LOBBY_CHAT_LINE_NOTICE` | *ChatFwdMessage* | 0x80 | 0x001806B8, slot 27 → 0x00198028 → L39_006D8E90: the chat screen's hook (lobby ctx+0x20) | C |
| 1/0x4A | `LOBBY_SERVER_ERROR_NOTICE` | *ErrorMessage* | 0x104 | 0x0017FFC8, slot 0 → 0x00198050 → L39_006D8EC0: lobby ctx+0x24 hook | C |
| 1/0x9A | `LOBBY_GAME_WORLD_ID_CHANGED_NOTICE` | *ServerReassignGameMediusWorldID* | 0x8 | 0x00181458, slot 52 → 0x00198078: in a world, its id := +0x04 (0x0019B5B8) | C |
| 4/0x17 | `LOBBY_BINARY_MESSAGE_NOTICE` | *BinaryFwdMessage* | 0x1B0 | 0x001806F8, slot 73: no game callback (dropped) | C |
| 4/0x06 | `LOBBY_BUDDY_ADDED_NOTICE` | *AddToBuddyListFwdConfirmation* | 0x40 | 0x00180838, slot 31: no game callback (dropped) | C |

#### 4.3.2 Field layouts

<a id="l3-session"></a>**Session and login** (offsets after the header; C unless marked):

| Message | Off | Size | Type | Field | Values / units |
|---|---|---|---|---|---|
| LOBBY_SESSION_OPEN_REQUEST 1/0x03 | 0x18 | 4 | s32 | ConnectionClass *(public)* | 1 (I: Horizon says MediusConnectionType 1 = Ethernet) |
| LOBBY_SESSION_OPEN_ANSWER 1/0x04 | 0x18 | 4 | s32 | StatusCode | 0 = go on |
| | 0x1C | 17 | char | SessionKey | any 16 chars; the library keeps it for every later request |
| LOBBY_LOCALE_SET_REQUEST 1/0xA3 | 0x28 | 4 | s32 | character encoding | 2 (I: Horizon says UTF8) |
| | 0x2C | 4 | s32 | language | from the game's language byte 0x001A58C7 via 0x0019B760: 0→2, 2→8, 3→7, 4→6, 5→5 (I: Horizon says 2 UK English, 5 Italian, 6 Spanish, 7 German, 8 French, matching a PAL game's English, French, German, Spanish, Italian) |
| LOBBY_LOGIN_REQUEST 1/0x07 | 0x26 | 32 | char | AccountName | the profile's name |
| | 0x46 | 32 | char | Password | the profile's password |
| LOBBY_LOGIN_ANSWER 1/0x08 | 0x18 | 4 | s32 | StatusCode | 0; -998 → UI 0xF; -997 → UI 0x10 + logout/retry; -991/-989/-987 → UI 1; -978 → UI 0xA |
| | 0x1C | 4 | s32 | AccountID | → account ctx +0, net+0x34 (put in OBJECT_PLAYER_DATA / OBJECT_GAME_SETTINGS) |
| | 0x20 | 4 | s32 | AccountType *(public)* | not read (I) |
| | 0x24 | 4 | s32 | MediusWorldID *(public)* | not read (I) |
| | 0x28 | 0x9C | NetConnectionInfo | the lobby server to connect to next ([below](#l3-nci)); +0x44 (its 2nd address) saved at 0x001E7E08 | |
| LOBBY_LICENCE_TEXT_REQUEST 1/0x47 | 0x28 | 4 | s32 | PolicyType *(public)* | 1 (I: Horizon says 1 = Privacy, 0 = Usage) |
| LOBBY_LICENCE_TEXT_PART 1/0x48 | 0x1C / 0x11C | 256 / 4 | char / s32 | Text, EndOfText | text appended per record until EndOfText ≠ 0 |
| LOBBY_NEWS_ENTRY 1/0x4D | 0x1C / 0x20 / 0x408 | 4 / 1000 / 4 | s32 / char / s32 | AnnouncementID (not read, I), Announcement, EndOfList | |
| LOBBY_PRESENCE_UPDATE 1/0x49 | 0x00 / 0x14 | 17 / 4 | char / s32 | SessionKey, UserAction | 1 joined the chat world, 2 left the game world (0 keep-alive: public, unused) |

<a id="l3-nci"></a>**NetConnectionInfo (0x9C) and ConnectParams (0x100)** (C, MediusMakeConnectParams 0x0017F620 and
the game's reconnects): +0x00 s32 Type (1); +0x04 two addresses {s32 AddressType, char Address[16],
u32 Port} at +0x04/+0x08/+0x18 and +0x1C/+0x20/+0x30; +0x34 s32 WorldID; +0x38 u8[64] ServerKey
(0x001A3318 when encrypted); +0x78 char[17] SessionKey; +0x89 char[17] AccessKey (zeroed; name I);
ConnectParams adds +0x9C..+0xEF RT options (from 0x0014DD58), +0xF0 s32 (0xFF), +0xF4 the connect
callback (game 0x006DD028), +0xF8/+0xFC two more callbacks (empty; I: disconnect notices).

<a id="l3-locations"></a>**LOBBY_CITY_LIST_ENTRY 1/0x8D (0x64, its own layout, C, L39_006D7138):**

| Off | Size | Type | Field | Values |
|---|---|---|---|---|
| 0x00 | 21 | char | MessageID | copied |
| 0x18 | 4 | s32 | LocationID | kept only if 40 ≤ id < 100; it becomes the city's filter bit (`1 << (id-40)`) |
| 0x1C | 64 | char | LocationName | shown |
| 0x5C | 4 | s32 | StatusCode | 0 = a record |
| 0x60 | 4 | s32 | EndOfList | read as a byte; at the end with nothing kept the game adds 75 Veldin, 76 Blackwater City, 77 Metropolis, 78 Aridia, 79 Orxon |

<a id="l3-channels"></a>**Channels:**

| Message | Off | Size | Type | Field | Values (C unless marked) |
|---|---|---|---|---|---|
| LOBBY_CHANNEL_FILTER_SET_REQUEST 4/0x12 | 0x18 | 4 | u32 | channel kind *(FilterMask1)* | 1 city lobby channels, 6 a game's chat channel, 0xFFFFFFFF clear (compared with a channel's GenericField1: I) |
| | 0x1C | 4 | u32 | city bits 0-31 *(FilterMask2)* | `1 << (LocationID-40)` for 40-71; 0; all ones to clear |
| | 0x20 | 4 | u32 | city bits 32-63 *(FilterMask3)* | `1 << (LocationID-72)` for 72-103 (75 Veldin = bit 3) |
| | 0x24 | 4 | u32 | *(FilterMask4)* | 0 / all ones |
| | 0x28 | 4 | s32 | *(LobbyFilterType)* | 1 set, 0 clear (I: Horizon says 1 EqualsFilter, 0 EqualsLobby) |
| | 0x2C | 4 | s32 | *(FilterMaskLevelType)* | 0x20 (I: Horizon says Level123 = masks 1-3 compared) |
| LOBBY_CHANNEL_FILTER_SET_ANSWER 4/0x13 | 0x18 | 4 | s32 | StatusCode | the rest (+0x1C..+0x33) not read (I: the masks echoed) |
| LOBBY_CHANNEL_LIST_REQUEST 4/0x15 | 0x16 / 0x18 | 2 / 2 | u16 | PageID (1), PageSize | |
| LOBBY_CHANNEL_LIST_ENTRY 1/0xED | 0x1C | 4 | s32 | MediusWorldID | |
| | 0x20 / 0x22 | 2 / 2 | u16 | PlayerCount (auto-pick needs < 219) / MaxPlayers (I) | |
| | 0x24 | 4 | s32 | SecurityLevel (I) | |
| | 0x28 | 4 | s32 | GenericField1: channel kind | 1 numbered city channel (its name +0xB parsed "%02X"), 6 game chat |
| | 0x2C..0x38 | 4 each | s32 | GenericField2-4, GenericFieldLevel (I) | |
| | 0x3C / 0x7C | 64 / 4 | char / s32 | LobbyName, EndOfList | |
| LOBBY_CHANNEL_JOIN_REQUEST 1/0x25 | 0x28 / 0x2C | 4 / 32 | s32 / char | MediusWorldID, LobbyChannelPassword | |
| LOBBY_CHANNEL_JOIN_ANSWER 1/0x26 | 0x1C | 0x9C | NetConnectionInfo | the channel's lobby server: the game reconnects to it | |
| LOBBY_CHANNEL_CREATE_REQUEST 4/0x14 | 0x28..0xA0 | | | ApplicationID, MaxPlayers, LobbyName[64] +0x30, LobbyPassword[32] +0x70, GenericField1-4 +0x90..+0x9C, GenericFieldLevel +0xA0 | offsets C, names I |
| LOBBY_CHANNEL_CREATE_ANSWER 1/0x22 | 0x18 / 0x1C | 4 / 4 | s32 | StatusCode (0, 3, or -974 for GF1 6: existing id), MediusWorldID | |

<a id="l3-games"></a>**Games:**

| Message | Off | Size | Type | Field | Values (C unless marked) |
|---|---|---|---|---|---|
| LOBBY_GAME_LIST_REQUEST 1/0xEA | 0x16 / 0x18 | 2 / 2 | u16 | PageID (1), PageSize | |
| LOBBY_GAME_LIST_ENTRY 1/0xEB | 0x1C | 4 | s32 | MediusWorldID (what LOBBY_GAME_JOIN_REQUEST/LOBBY_GAME_INFO_REQUEST name) | |
| | 0x20 | 2 | u16 | PlayerCount | 0 hides the record |
| | 0x22 / 0x24 | 2 / 2 | u16 | MinPlayers, MaxPlayers | (I: shown via the copy) |
| | 0x28..0x3C | 4 each | s32 | GameLevel, PlayerSkillLevel, RulesSet, GenericField1-3 | the create settings ([4.3.3](#l3-settings)) (I: read via the copy by the list screens) |
| | 0x40 / 0x44 / 0x48 | 4 each | s32 | WorldSecurityLevel, WorldStatus, GameHostType | (I) |
| | 0x4C | 64 | char | GameName | "\t[DEAD GAME]" hides it |
| | 0x8C / 0x18C | 256 / 4 | | GameStats (I), EndOfList (read as a byte) | |
| LOBBY_GAME_LIST_FILTER_ADD_REQUEST 1/0x4E | 0x28 / 0x2C / 0x30 | 4 each | s32 | settings word index (FilterField), comparison mask from L39_006CC2A8 (ComparisonOperator: I), baseline value | |
| LOBBY_GAME_INFO_REQUEST 1/0x33 | 0x28 | 4 | s32 | MediusWorldID | |
| LOBBY_GAME_INFO_ANSWER 1/0x34 | 0x1C | 4 | s32 | ApplicationID (I) | |
| | 0x20..0x2C | 4 each | s32 | MinPlayers, MaxPlayers, GameLevel, PlayerSkillLevel | compared with the host's report |
| | 0x30 / 0x34 | 4 / 256 | | PlayerCount (I), GameStats (I) | |
| | 0x134 | 64 | char | GameName | compared |
| | 0x174..0x180 | 4 each | s32 | RulesSet, GenericField1-3 | compared |
| | 0x184 / 0x188 | 4 / 4 | s32 | WorldStatus, GameHostType (I; layout agrees with Horizon) | |
| LOBBY_GAME_CREATE_REQUEST 1/0xF4 | 0x28 / 0x2C / 0x30 / 0x34 | 4 each | s32 | ApplicationID, MinPlayers, MaxPlayers, GameLevel | from the settings object |
| | 0x38 / 0x78 | 64 / 64 | char | GameName, password block | the game copies one string at +0x78 (C); Horizon says GamePassword[32] +0x78 and SpectatorPassword[32] +0x98 (I) |
| | 0xB8 / 0xBC / 0xC0-0xC8 | 4 each | s32 | PlayerSkillLevel, RulesSet, GenericField1-3 | packed options ([4.3.3](#l3-settings)) |
| | 0xCC / 0xD0 | 4 / 4 | s32 | GameHostType, WorldAttributes (I) | 4 ClientServerAuxUDP when byte 0x001A5F98 is set, else 0 ClientServer *(public names)*; 0 |
| LOBBY_GAME_CREATE_ANSWER 1/0x1E | 0x18 / 0x1C | 4 / 4 | s32 | StatusCode, MediusWorldID | |
| LOBBY_GAME_JOIN_REQUEST 1/0xF3 | 0x28 / 0x2C | 4 / 4 | s32 | MediusWorldID, JoinType (0; I: Horizon says JoinAsPlayer) | |
| | 0x30 / 0x50 | 32 / 4 | | GamePassword, GameHostType (as create) | |
| | 0x54 / 0x94 | 64 / 0x30 | | PubKey (zero; I), NetAddressList (only on the dormant P2P path) | |
| LOBBY_GAME_JOIN_ANSWER 1/0x24 | 0x18 / 0x1C | 4 / 4 | s32 | StatusCode, GameHostType (I) | |
| | 0x20 | 0x80 used | NetConnectionInfo | the DME server of the game: copied into the DME connect (0x00195530) | |
| LOBBY_GAME_PLAYER_LIST_REQUEST 1/0x2F | 0x28 | 4 | s32 | MediusWorldID | |
| LOBBY_GAME_PLAYER_LIST_ENTRY 1/0x30 | 0x18 | 4 | s32 | StatusCode | 0 a player, 1 end/empty, -991/-977 → UI 0x35, other < 0 → 0x2F |
| | 0x1C / 0x20 / 0x40 / 0x144 | 4 / 32 / 256 / 4 | | AccountID, AccountName, Stats, EndOfList | |

<a id="l3-worldreport"></a>**LOBBY_GAME_REPORT 1/0x00 (0x180, buffer net+0x48C = 0x001A615C; C):**

| Off | Size | Type | Field | Source |
|---|---|---|---|---|
| 0x00 | 17 | char | SessionKey | 0x0017DF20 |
| 0x14 | 4 | s32 | MediusWorldID | 0x0019B5C8 |
| 0x18 | 4 | s32 | PlayerCount | 1 at create; no other writer found (I: may stay 1) |
| 0x1C | 64 | char | GameName | settings +0 |
| 0x5C | 256 | | GameStats | zeroed |
| 0x15C..0x178 | 4 each | s32 | MinPlayers, MaxPlayers, GameLevel, PlayerSkillLevel, RulesSet, GenericField1-3 | settings +0x168, +0x164, +0x16C, +0x170, +0x174, +0x178, +0x17C, +0x180 |
| 0x17C | 4 | s32 | WorldStatus | net+0x136C (0x0019B5F8); 3 at leave (I: Horizon says 3 = WorldClosed; 0 Inactive, 1 Staging, 2 Active) |

<a id="l3-misc"></a>**Other replies the game reads:**

| Message | Off | Size | Field | Use (C unless marked) |
|---|---|---|---|---|
| LOBBY_MY_CLAN_ENTRY 1/0x7D (0x170) | 0x1C | 4 | ClanID | → net+0x38; status ≠ 0 = no clan (net+0x38 = -1) |
| | 0x24 | 32 | ClanName | → net+0x3C (the clan tag source) |
| | 0x44 / 0x48 | 4 / 32 | LeaderAccountID, LeaderAccountName | = my AccountID → net+0x5D "I lead" |
| | 0x68 | 256 | ClanStats | parsed by L39_006CED20 into 12 bytes |
| | 0x20, 0x168, 0x16C | | ApplicationID, ClanStatus, EndOfList | not read (I) |
| LOBBY_ACCOUNT_INFO_ANSWER 1/0x32 (0x148) | 0x1C / 0x3C / 0x40 / 0x44 / 0x48 | 32 / 4 / 4 / 4 / 256 | AccountName, ApplicationID, PlayerStatus, ConnectionClass, Stats | copied whole, inner fields I |
| LOBBY_CHANNEL_INFO_ANSWER 1/0x36 (0x64) | 0x1C / 0x5C / 0x60 | 64 / 4 / 4 | LobbyName, ActivePlayerCount, MaxPlayers | copied whole (C, L39_006DB750 returns the copy). LobbyName's first letters give the channel's kind (C): `CY` a city (`%08X` at +2 is the city's LocationID less 40: the city lobby L39_006BD408 looks the city up by it, and a created game, L39_0069AEF0, takes its city from it), `CC` a clan (`%08X-%08X`), `CR`, `H`; another name and the city lobby goes back to ONLINE PLAY. The counts I |
| LOBBY_BUDDY_LIST_ENTRY 1/0xD7 (0xD0) | 0x1C / 0x20 / 0x40.. / 0xCC | | AccountID, AccountName, online state, EndOfList | EndOfList C; the rest I |
| LOBBY_KEEP_ALIVE_ANSWER 1/0x1C (0x30) | — | | IP, StatusCode | not read (C); Horizon says IP char[20] at +0x15 and StatusCode at +0x2C, unlike the usual +0x18 (I) |

<a id="l3-settings"></a>#### 4.3.3 What the game puts in the lobby's generic fields (C, L39_006CC360 / 006CC4F8 / 006CC458)

The create screen's 29 options (an s32 array) are packed into LOBBY_GAME_CREATE_REQUEST's words by the table at
0x0047F0C0 ({option, field, mask, flag}): options 0/1/2 → Min/Max/GameLevel; 3 → PlayerSkillLevel
bits 24-31; 4-11 → PlayerSkillLevel bits 0-7 (one flag each); 12 → RulesSet; 13 → GenericField1; 14
→ GenericField2; 15/16/17 → GenericField3 bits 0-2 / 3-6 / 11-12; 18, 19, 20 → bits 13, 14, 18; 21/22/23
→ bits 19-21 / 22 / 23-26; 24-28 → bits 27-31. Meanings proven: option 16 + 0x27 = the map's level
(40-55, also OBJECT_GAME_SETTINGS +0x17C); option 0x11 = game mode (OBJECT_GAME_SETTINGS +0x180); option 12 RulesSet
(OBJECT_GAME_SETTINGS +0x184; 2 makes LOBBY_GAME_CREATE_REQUEST compare GenericField1 with the player's clan id); option 0x16
→ OBJECT_GAME_SETTINGS +0x19F. Everything else: I (no strings tie the options to names). The host checks
after create + join that LOBBY_GAME_INFO_ANSWER echoes name, Min/Max, Level, Skill, Rules and GF1-3 (≤ 21
polls, else UI error 2), so a lobby must serve LOBBY_GAME_INFO_ANSWER from the latest LOBBY_GAME_REPORT.

Both game lists and invitations validate the whole advert before publishing it. The player
range must fit 0 to 24, with a positive maximum and room for the optional roster. The level
is unselected (0), the lobby (2) or a map (40 to 55). Skill uses only the weapon byte and
a tier of 0 to 4 or 9 to 12. Rules and mode each range from 0 to 2. The packed map is
1 to 16. Reserved option bits and all 256 world stats bytes must be zero. The status is
0 to 3 and host type is 0 or 4. A rejected advert is consumed and the result cleared.

An announcement starting with **"{RATCHET3_LOBBY_SETTINGS}"** (0x0024A018) is not shown but parsed
(L39_006DE688 → L39_006DE8D8) as `key = value` lines: the float tuning table 0x004B2258, `kEnableCS`,
`kEnableCSCD`, `CSBLK[n]` (n < 192, into 0x001A6A80), and per-weapon arrays `ma[n]`, `mps[n]`, `sps[n]`,
`gd1[n]`, `gd2[n]` (n < 26), `bdd`, `bpd`, `fdd`, `fpd`, `td` (into 0x001A6D90). The key
`RATCHET3_LOBBY_USE_P2P` is skipped (C): P2P stays off.

<a id="l3-unused"></a>#### 4.3.4 Registered but unused (C: a handler exists, no request API or game callback uses it)

1/0x09-0x0A LOBBY_ACCOUNT_REGISTRATION (+ answer), 0x0B-0x0C LOBBY_ACCOUNT_GET_PROFILE, 0x0D-0x0E
LOBBY_ACCOUNT_UPDATE_PROFILE, 0x0F-0x10 LOBBY_ACCOUNT_UPDATE_PASSWORD (+ status), 0x13-0x14 LOBBY_ACCOUNT_DELETE, 0x19-0x1A
LOBBY_ANONYMOUS_LOGIN, 0x1D LOBBY_GAME_CREATE_REQUEST_OLD, 0x21 LOBBY_CHANNEL_CREATE_REQUEST_OLD, 0x23 LOBBY_GAME_JOIN_REQUEST_OLD, 0x27-0x28
LOBBY_JOIN_CHANNEL_FWD, 0x29-0x2A LOBBY_GAME_LIST_OLD, 0x2B-0x2C LOBBY_CHANNEL_LIST_OLD, 0x2D-0x2E LOBBY_WORLD_PLAYER_LIST, 0x37-0x38
LOBBY_FIND_WORLD_BY_NAME, 0x3D-0x3E LOBBY_GET_BUDDY_LIST, 0x43-0x46 LOBBY_ADD_TO_BUDDY_LIST_CONFIRMATION (request/fwd forms),
0x52-0x53 LOBBY_GET_GAME_LIST_FILTER, 0x5E-0x5F LOBBY_ADD_PLAYER_TO_CLAN, 0x80-0x81 LOBBY_CONFIRM_CLAN_TEAM_CHALLENGE, 0x86-0x87
LOBBY_VERSION_SERVER, 0x8A-0x8B LOBBY_BAN_PLAYER, 0x8E-0x8F LOBBY_PICK_LOCATION, 0x90-0x91 LOBBY_GET_CLAN_MEMBER_LIST, 0x92-0x93
LOBBY_LADDER_POSITION, 0x94-0x95 LOBBY_LADDER_LIST, 0x9B-0xA2 LOBBY_GET_TOTAL_GAMES / LOBBY_GET_TOTAL_CHANNELS /
LOBBY_GET_LOBBY_PLAYER_NAMES / LOBBY_GET_TOTAL_USERS, 0xAE-0xBF the other file operations (stream download, delete,
list, attributes, metadata, search, cancel), 0xC6-0xC7 LOBBY_SET_MESSAGE_AS_READ, 0xC8-0xCA
LOBBY_GET_UNIVERSE_INFORMATION / LOBBY_UNIVERSE_NEWS / LOBBY_UNIVERSE_STATUS_LIST, 0xCB LOBBY_MACHINE_SIGNATURE_POST, 0xCC-0xCD
LOBBY_LADDER_POSITION_FAST, 0xCE / 0xD0-0xD1 LOBBY_UPDATE_LADDER_STATS / LOBBY_GET_LADDER_STATS (narrow forms), 0xD4-0xD5
LOBBY_CLAN_LADDER_POSITION, 0xD8-0xD9 LOBBY_GET_TOTAL_RANKINGS, 0xEC LOBBY_CHANNEL_LIST_EXTRA_INFO_OLD, 0xEE
LOBBY_INVITE_PLAYER_TO_CLAN_BY_NAME, 0xEF LOBBY_LADDER_LIST_EXTRA_INFO_OLD, 0xF5-0xFC the Util*World messages;
4/0x00 LOBBY_CHANNEL_CREATE_EXT, 0x01-0x02 LOBBY_UTIL_GET_SERVER_VERSION, 0x03-0x04 LOBBY_GET_UNIVERSE_EXTRA_INFO /
LOBBY_UNIVERSE_STATUS_LIST_EXTRA_INFO, 0x05 / 0x07 LOBBY_ADD_TO_BUDDY_LIST_CONFIRMATION forms, 0x08-0x09
LOBBY_GET_BUDDY_INVITATIONS, 0x10 LOBBY_UTIL_EVENT_MSG_HANDLER, 0x11 LOBBY_UNIVERSE_VARIABLE_INFORMATION, 0x16 LOBBY_BINARY_MESSAGE,
0x18-0x19 LOBBY_POST_DEBUG_INFO (names of ours for the public layouts, recognised by size). Script:
`protocol-v2/medius/unused.py`.

<a id="l4"></a>
### 4.4 Layer 4: DME messages (dme 2.7.10): the library's own (class 0) and the app channels (class 2)

The game room. A DME connection (`DmeConn`, 4-slot table 0x001CD4C8) runs over its own RT connection
to the DME server (`dme_connect_world` 0x0014ADD0 with the NetConnectionInfo from LOBBY_GAME_JOIN_ANSWER),
or over rt_p2p when the connection's slot is 0 (dormant in this build). Marks: **V** seen in the
port's runs, **C** read in the code (m2c of every sender and handler: `protocol-v2/dme/dec/`),
**I** inferred.

**Framing (C).** A DME packet is one or more items `[u8 class][u8 id][payload]`, packed; it travels
as the payload of RT 0x02 (to every other client: dest -1 → 0xFFFE), 0x03 (one client) or 0x0B (the
DME server: dest 0xFFFF). The receive dispatcher **0x00152FB8**(conn, index, src, buf, len, 0) walks
the items; each handler `handler(conn, index, src_client, payload)` returns the payload bytes it
consumed. Registry 0x00152C88: **6 classes × 256 ids** (table 0x001A27CC, lookup 0x001531C8).
Classes: **0** DME's own (23 ids: 22 registered by 0x00150FF0, one more through 0x00152EE0), **1 / 4** the Medius lobby (layer 3,
on the lobby connection), **2** the game's app channels (layer 5), 3 and 5 unused.

**Sending (C).** App: `dme_send_app(kind, conn, dest, id, len, data)` **0x0014AD08** → 0x0014CB98
with class 2. Internal: `dme_send_internal(conn, dest, id, len, data)` **0x0014CE08** = 0x0014CB98
with class 0 and kind **0x50**. 0x0014CB98 checks class < 6, id < 0x100, len > 0; a message of
0x1FF bytes or more is cut into class-0 id-2 fragments (not to the server). Server path: 0x0014CAB8
→ 0x0014C7D8 → rt_msg slot +0x30 (0x0016ACE0); peer path (conn slot 0): 0x0014C950 → rt_p2p.
**Reliability by kind (C, 0x0016ACE0).** 0x10, 0x40, 0x50 and 0xC0 select the reliable
stream. Both zero and 0x80 can select the active alternate transport in mode 1.
The fallback at net+0x7D4 ORs 0x40 into the send kind. A channel alone cannot identify
reliability. Destinations are a client index, −1 for all others, or 0xFFFF for the DME
server. Both send paths suppress self sends.

**Receiving (C).** Server path: rt_msg app callback 0x0014D6C0 (registered by 0x0014DE98); peer
path: 0x00150338. Both → **0x0014CE48**(index, conn, src, buf, len) → 0x00152FB8. Runs inside
`dme_update` **0x0014B118** (impl 0x0014F0A8; each frame from 0x0019B728 in the net update
0x001959F8), which also runs the object sync tick (world slot +0x84 = 0x00171B78), the stream tick
(+0x88 = 0x00171878) and 0x00171D30 (+0x8C), and sends pings.

<a id="l4-ids"></a>
#### 4.4.1 DME's own messages (class 0)

Handlers from the registration 0x00150FF0 and the world-object table 0x001D86A0 (filled by
0x00172248). Ids 0x06-0x08, 0x11 and 0x1B-0xFF are not registered (dropped).

| Id | Name | Horizon name | Size | Sender: when | Dest, kind | Receiver: what it does | Mark |
|---|---|---|---|---|---|---|---|
| 0x00 | `ROOM_SERVER_VERSION_NOTICE` | *ServerVersion* | 0x10 | the DME server only (no client sender) | — | 0x00150738: copies 16 bytes to conn+0x410 (size agrees with Horizon's version string, DME_VERSION_LENGTH 16) | C (meaning I: Horizon says the DME server's version string) |
| 0x01 | `ROOM_PING` | *Ping* | 8 | 0x0014ECD8 via 0x0014AC48: from dme_update (periodic) and 3 times after a ROOM_JOIN_WELCOME (0x00173FC0); the echo from the handler | one client, **0x80 (UDP)** | 0x00150AA0: request → echo {own clock, slot, 0}; echo → round trip = now - sent (table 0x001EA598), sets the clock parameters 0x001A1B38+0x54/+0x58, calls the slot's callback | C |
| 0x02 | `ROOM_FRAGMENT` | *PacketFragment* | 0x14 + piece | 0x0014CB98 for any message ≥ 0x1FF bytes | as the message; kind \| 0x50 | 0x00150C90: stores the piece in the reassembly buffer (0x001511F0); when complete, calls the original (class, id) handler with the whole message | C |
| 0x03 | `ROOM_OBJECT_FIELD_UPDATE` | — | 4 + n × (1 + field bytes) | 0x001709A0: the object sync tick (0x00171B78, from dme_update) for the fields changed since the last send (0x001706F8 diffs data against the last-sent copy +0x20); once more on release (0x001704D8, kind 0x50) | every other client (or the object's client bitmap) | 0x00173210: copies each field into the object's data and copy, stamps its time, calls the type's **on_update(owner, id, field index)** | C |
| 0x04 | `ROOM_OBJECT_STATE` | — | 0x24 + all fields | 0x00170AE0 = **nwobj_send (API 0x0016EF40)**(target, id): the game calls it after creating or changing an object (0x00199C80, 0x0019A6F8, 0x00199A20, 0x0019A180); the sync tick sends it to a newcomer and every obj+0x30 ms | target client or all | 0x00172DC0: new id → allocates the record (0x44) and data, **on_create(creator, id)**; known → copies all fields, **on_update(creator, id, -1)** (-1 = whole object) | C |
| 0x05 | `ROOM_STREAM_CLOSE` | — | 1 | 0x00171710 from the stream tick when a send stream is done | the stream's peer | 0x00173BF0: the stream type's close callback, frees it | C (purpose I: no game call reaches the stream API) |
| 0x09 | `ROOM_JOIN_WELCOME` | — | 8 | 0x00173FC0 by the **session master** (state 5) answering a 0x15 from a new client | the joiner, 0x50 | 0x001508D0: state 4 (joined), 0x16 to all, **host := sender** (0x00171D18 sets conn+0x408), **DME clock := +0** (0x0014C1D8), my object/stream id bases, broadcasts my 0x0F, join complete (0x00172020 → the game's join callback) | C |
| 0x0A | `ROOM_OBJECT_DESTROYED` | — | 2 | 0x0016F4A0 from nwobj_destroy (world slot +0x74) by the object's creator | every other client | 0x00172B30 → 0x0016F378: on_destroy, frees the record | C (the game never calls +0x74) |
| 0x0B | `ROOM_OBJECT_OWNERSHIP_REQUEST` | — | 2 | 0x00170388 (world slot +0x78, take ownership) when the object is unowned and not mine | the object's creator | 0x00173558: unowned → the app hook conn+0x458 decides (grant when none) → owner := requester, on_update(owner, id, -2), 0x0C result 1 to all; refused → 0x0C result 2; owned → result 3 | C (the game never calls +0x78) |
| 0x0C | `ROOM_OBJECT_OWNERSHIP_ANSWER` | — | 6 | 0x00170388, 0x00173558 | all / the requester | 0x001737A8: result 1 → owner := +0, on_update(owner, id, -2); ownership hook conn+0x450 | C |
| 0x0D | `ROOM_OBJECT_RELEASED` | — | 2 | 0x001704D8 = **nwobj_release (API 0x0016EDD0)**, owner only: owner := -1, a last 0x03, then 0x0D | every other client | 0x00173898: owner := -1, on_update(-1, id, -2) (or hook conn+0x450 result 4). **The object stays** | C |
| 0x0E | `ROOM_STREAM_CHUNK` | — | 0xC + n | 0x00171878 (stream tick, ≤ 90,000 B/s) | the stream's peer | 0x00173960: opens the receive stream on first data, appends, the type's data callback | C (purpose I, as 0x05) |
| 0x0F | `ROOM_CLIENT_RECORD` | — | 0x24 | 0x0014A668(conn, dest): at join complete (0x00172020, to all), to a newcomer (0x001720B0), after nwobj_set_player 0x0016ED68 (to all) | one / all, 0x50 | 0x001507A8: creates/updates the sender's record; **a client's first record → the game's client-status callback, kind 0 (joined)**, and our own 0x0F back to it | C |
| 0x10 | `ROOM_PEER_HELLO` | *ClientConnects* | 0x48 | 0x0014C390: on the RT connect notify (RT 0x08 → 0x0014D098) and its p2p twin 0x00150230 | the new client | 0x00150650: unless our own echo, installs the peer's key (rt_crypt +0x18), answers with 0x0014C390, marks the client active, 0x16 status | C (fields +0/+2 I) |
| 0x12 | `ROOM_CLIENT_LEAVING` | — | 1 | 0x00171EE8 = dme_leave_session (API 0x0014B1B8) | every other client | 0x00150770 → 0x001725C0: record state 2, **client-status callback kind 1 (left)**, its owned objects → unowned, the objects it created destroyed, its id ranges freed | C |
| 0x13 | `ROOM_SERVER_LIST_QUERY` | *RequestServers* | 4 | none in the client | — | 0x001508C0: consumes 4 bytes | C (meaning I) |
| 0x14 | `ROOM_SERVER_LIST_ANSWER` | *ServerResponse* | 8 | none in the client | — | 0x001508C8: consumes 8 bytes | C (meaning I) |
| 0x15 | `ROOM_SESSION_JOIN_REQUEST` | — | 4 | 0x0016F7D8 = dme_join_session (API 0x0014B448) to every active other client; 0x00150DD8 replies to a peer while joining | each other client, 0x50 | 0x00173D28: sender's state := +0, our 0x16 back; **if I am session master: 0x00173FC0 → 0x09 welcome, 0x17 order, 3 pings** | C |
| 0x16 | `ROOM_CLIENT_STATUS` | *UpdateClientStatus* | 0x10 | 0x0014BDB0(conn, dest or -1): on every state change (join, leave, welcome, peer hello) | one / all others, 0x50 | 0x00150DD8: updates the sender's record; state 5 → host := sender (0x00171D18, host migration); first → conn+0x420 callback; while joining → reply 0x15; else the per-state jump table 0x001B70D0 | C (jump-table cases I) |
| 0x17 | `ROOM_JOIN_ORDER` | — | 4 | 0x00173FC0 (session master, after 0x09) | the joiner | 0x00173DE0: my record +0x18 := order (max + 1), 0x16 to all | C (use of the order I: likely the host-migration rank) |
| 0x18 | `ROOM_VOICE_STREAM_SETUP` | — | 0x1C | 0x001754B0 (StreamMedia, from 0x00175190 / 0x00175A18) | one client | 0x00173E90: StreamMedia table [0x001A1B68]+0x24 | C (fields I) |
| 0x19 | `ROOM_LAN_FIND_REQUEST` | *LANFindPacket* | TLV | not via 0x0014CE08 (broadcast socket) | broadcast | 0x0014B500: answers with tag 0x8001 (0x6C info block: version 0x0207000A "2.7.10", app id, client count) | C (purpose I) |
| 0x1A | `ROOM_LAN_FIND_ANSWER` | *LANFindResultsPacket* | TLV | 0x0014B500 | the querier | 0x0014B998: parses tags 0x8001 (info) / 0x8002 (user data), filters (0x001A1B48), calls 0x001A1B48+8 | C (purpose I) |

<a id="l4-fields"></a>**Field layouts (C unless marked):**

| Id | Off | Size | Type | Field | Values |
|---|---|---|---|---|---|
| 0x01 ROOM_PING | 0 | 4 | u32 | sender's DME clock | ms (0x0014C6B0) |
| | 4 | 1 | u8 | pending slot | index into 0x001EA598 |
| | 5 | 1 | u8 | 1 request, 0 echo | |
| 0x02 ROOM_FRAGMENT | 0 / 1 | 1 / 1 | u8 | original class, original id | |
| | 2 / 4 / 6 | 2 each | u16 | piece length (≤ 0x1EA = 490; Horizon caps 484), piece count (⌈len/490⌉), piece index | |
| | 8 | 1 | u8 | message tag | random (0x00152768) |
| | 0xC / 0x10 | 4 / 4 | u32 | total length, offset of this piece | |
| | 0x14 | n | | piece bytes | |
| 0x03 Field update | 0 / 1 | 1 / 1 | u8 | type id, field count n | |
| | 2 | 2 | u16 | object id | < 0x1000 |
| | 4.. | | | n × {u8 field index, the field's bytes (size × count)} | |
| 0x04 Full state | 0 / 1 | 1 / 1 | u8 | creator client, type id (< 16) | |
| | 2 / 3 / 4 | 1 each | u8 | distribution flag (≠ 0: per-client bitmap), obj+3, obj+2 | |
| | 6 / 8 | 2 / 2 | u16 | owner client (0xFFFF none), object id | |
| | 0xC / 0x10 | 4 / 4 | u32 | obj+0x2C (I), obj+0x30 resend interval (I: ms, compared with the clock) | |
| | 0x14 | 16 | char | object name | the type name the game passes |
| | 0x24 | Σ | | every field in type order (sum < 0x1DB) | whole object, not a diff |
| 0x05 Stream closed | 0 | 1 | u8 | stream id | |
| 0x09 Join welcome | 0 | 4 | u32 | master's DME clock | ms |
| | 4 / 6 | 2 / 2 | u16 | joiner's object id base, stream id base | |
| 0x0A / 0x0B / 0x0D | 0 | 2 | u16 | object id | |
| 0x0C Ownership result | 0 / 2 / 4 | 1 / 2 / 1 | u8 / u16 / u8 | new owner, object id, result | 1 granted, 2 refused, 3 already owned (4 = released, hook only) |
| 0x0E Stream chunk | 0..4 | 1 each | u8 | stream id, route flag, stream type, ordered flag, buffered flag | |
| | 6 / 0xA / 0xC | 2 / 2 / n | u16 | buffer size, n, data | |
| 0x0F Client record | 0 | 1 | u8 | client index | |
| | 8 | 2 | u16 | the client's player object id | 0x1000 none |
| | 0xA / 0xC / 0xE / 0x10 | 2 each | u16 | object id base, count, stream id base, count | |
| | 0x16 | 12 | char | client name | dme_join_session's name (net+0x5E) |
| 0x10 Peer hello | 0 / 1 / 2 | 1 / 1 / 4 | | ? (I), sender's index, a 4-byte value compared with ours to drop our own echo (I: Horizon says the player's IPv4 address, which fits that check) | |
| | 8 | 64 | | public key (0x00151E40) | |
| 0x12 Leaving | 0 | 1 | u8 | leaver's index | |
| 0x15 Join request | 0 / 1 / 2 / 3 | 1 each | u8 | sender's state (3 joining), sender's index, object ids wanted (game: 3), streams wanted (0) | |
| 0x16 Status | 0 / 1 | 1 / 1 | u8 | state, sender's index | 0 none, 2 left/idle, 3 joining, 4 joined, 5 session master (host) (C, agrees with Horizon's NetClientStatus: 1 NotConnected, 2 Connected, 3 Joining, 4 Joined, 5 JoinedSessionMaster) |
| | 2 / 3 / 4 | 1 / 1 / 2 | | rec+0xC, rec+0x10, world slot +0x18 value (I) | |
| | 8 / 0xC | 4 / 4 | u32 | join order, conn+0x440 | |
| 0x17 Join order | 0 | 4 | u32 | order | 1 = first client |
| 0x18 Voice setup | 0 | 28 | u32[7] | StreamMedia parameters | I |

Session sequence: see [5.3](#s-dme-session).

#### 4.4.2 App channels (class 2)

`dme_register_app_handler(&id, handler)` **0x0014AB38** gives the next free class-2 id (`count[2]++`,
C). It has exactly 20 callers, all from `net_channels_register` 0x001987F0 at start-up (16 channels
by 0x00198868, then 4 by 0x00199180), so **the ids are the registration order and the same on every
console** (C): ids 0-15 = the channel variables 0x002405A8 + 4·n, 16 = 0x00240648, 17 = 0x00240640,
18 = 0x0024064C, 19 = 0x00240644 (V: the port's run saw id 19 every frame). Each channel is one row
of [layer 5](#l5).

<a id="l5"></a>
### 4.5 Layer 5: in game: the 20 app channels and the two net objects

PAL executable with level 39 (lobby, staging) or 40 (Bakisi Isles) overlaid; level code given as
its level-39 twin (`L39_...`, matched C in the decomp's `src/levels/shared/`) with the L40 address
where useful. Every channel is a DME class-2 message (layer 4): `[u8 2][u8 id][payload]`. Handlers
`handler(conn, index, src_client, payload)` return their fixed length. The 16 game channels go
through core receive wrappers (0x00198A38..0x00198FF0, one per channel) that stamp
`net+0x68C[slot of src]` = net time (channel 9 also net+0x7B0/net+0x7D0) and call the level's handler
at 0x002405E8 + 4·n (installed by L39_006774F0, cleared by L39_006775B8; none installed → -1).
Every map sender is guarded by `net+0x170 == 0` (online) and sends `kind = net+0x7D4 | flag`.
Kind: R = reliable (0x10/0x40/0x50 → TCP), U = alternate eligible (0 or 0x80), RU = 0xC0 (TCP on the server
path). Dest -1 = every other client. `net` = the game's net state block 0x001A5CD0. Marks: V seen in
the port's runs, C read in code (fields C unless the field row says I), I inferred.

| DME id | Variable | Name | Horizon name | Len | Kind, dest | Sender: when | Receiver: what it does | Mark |
|---|---|---|---|---|---|---|---|---|
| 0 | 0x002405A8 | `CHANNEL_PLAYER_STATE_CHANGE` | — | 0x1C | U, all | L39_0064EA40 (L40 0x520B40), the hero update, on a state/command change | L39_006775E8: by the player index +0, if the player is valid (protected byte +0x19E4, net-player +0x2558), copies 28 bytes to net-player +0x255C | C |
| 1 | 0x002405AC | `CHANNEL_DAMAGE_EVENT` | — | 0x20 | R (one site U), all | L39_00539398 ×4, L39_0066E100, L39_00672C30: when this console's player or unit deals damage | L39_006776D8: kind 13 → L39_0053BED0, else L39_0066E100(attacker, victim, kind, 0, event UID, time) applies it | C |
| 2 | 0x002405B0 | `CHANNEL_PROXIMITY_TRIGGER` | — | 3 | RU / U, all | L39_0054C7E8 (L40 0x404568), L39_0054B4B8: a level object sees the player within range and line of sight | the level's handler (installed by L40 0x004EDEF0) | C (receiver's use I) |
| 3 | 0x002405B4 | `CHANNEL_VEHICLE_UPDATE` | — | 0x24 | R (0x10), all | L39_006670C0 (L40 0x5391C0): the driver's vehicle state | L39_00677B40: only if the UID's type nibble is 3 (vehicle) → L39_006684A0 | C |
| 4 | 0x002405B8 | `CHANNEL_PLAYER_KILLED` | none | 0xC | R, all | L39_00628038 (L40 0x4F9F30): when this console's player dies; also applied locally. Byte 0 is the killer's slot, −1, or −10..−7 for a unit class (func_L39_0066F558); byte 2 the victim's slot | L39_00677B88 → L39_00670AE0: the kill (score, respawn) | C |
| 5 | 0x002405BC | `CHANNEL_MATCH_STATE` | — | 0x68 | R, all or one | core 0x001959F8 (0x80, 0x81), L39_0066F948 (state, to one client), L39_00670C50 (0x82 end/scores, host) | L39_00677CB8 → L39_0066FA90: 0x80 → net+0x7D4 = 0x40 (everyone reliable); 0x81 ignored; 0x82 end and score blocks; else the match state into the game-mode struct 0x00352940 | C |
| 6 | 0x002405C0 | `CHANNEL_UNUSED_6` | — | — | — | no sender | no handler installed | C |
| 7 | 0x002405C4 | `CHANNEL_UNIT_MESSAGE` | - | var | R (0x50), all | L39_0066BD80 (L40 0x53ED70): every 15th frame, ≤ 5 messages from the head of a LIFO queue (create/update/destroy of AI units), also applied locally | L39_0066C110: queues it on the unit's inbox (unit+0x38) or the create inbox 0x0024CF64; destroy of an unknown unit cancels its pending create | C |
| 8 | 0x002405C8 | `CHANNEL_UNUSED_8` | — | — | — | no sender | none | C |
| 9 | 0x002405CC | `CHANNEL_PLAYER_STATE_STREAM` | - | 0x18 + n (≤ 0x98) | U, all | L39_0065F4B8 (L40 0x5315B8): once per four successful pad samples after startup, adding 17 bytes every fifth packet | L39_00677740 → core 0x0019AF90: 16-entry jitter buffer (net-player +0x1F0, 0xA4 each) ordered by seq (window 100), played back with a delay; refreshes net+0x7B0 (UDP health) | C |
| 10 | 0x002405D0 | `CHANNEL_PLAYER_SPAWN` | — | 0x20 | R, all | L39_00637EC8 (L40 0x509DC0) | L39_006778A0: copies 32 bytes to net-player +0x1D0, flag 2 at +0x1AC | C |
| 11 | 0x002405D4 | `CHANNEL_OBJECT_LINK` | — | 8 | R, all | L41 0x0041C170 (not on L40) | L39_006779A8: moby (0x0024BF5C + index·0x100, skipped when its state is 0xFE/0xFD): if `*(moby+0x68)[0]` is -1, stores the value | C |
| 12 | 0x002405D8 | `CHANNEL_DELAYED_DIRECTED_MESSAGE` | — | var | R, one client | L39_00662830 (L40 0x534930): a queue (0x001DAAE4) of nodes sent when net time ≥ node+0x4C to client node+0x50 | L40 0x0054B400 → 0x005349F0 (L01_00489FB0) | C (payload I) |
| 13 | 0x002405DC | `CHANNEL_UNUSED_13` | — | — | — | no sender | none | C |
| 14 | 0x002405E0 | `CHANNEL_WEAPON_FIRE` | — | 0x24 | U, all | L39_005514A0 (L40 0x409220), L39_00672DD8 (L40 0x546510): when this console's player fires | L39_00677A20 → L39_00672DD8: runs the weapon at player +0x1A40 with the sender's time | C |
| 15 | 0x002405E4 | `CHANNEL_KNOCKBACK` | — | 0x10 | U, all | L39_00627EF8 (L40 0x4F9DF0), L39_006618D8 (L40 0x5339D8): an impulse on another player | L39_00677BB8 → L39_00627F88: adds the vector to the target's +0x24EC, ORs the flags into +0x24FA | C |
| 16 | 0x00240648 | `CHANNEL_ROOM_JOIN_REQUEST` | — | 0x58 | R (0x50), all | L39_006D34D8 (LOBBY_GAME_JOIN_REQUEST flow, in `L39_006D08E8.c`) after the DME connect and session join, when not host; L39_006D3A30 after create (ignored by others); then waits on net+0x630 | 0x0019A6F8 (host only): checks room, account, start, teams; on accept fills free OBJECT_GAME_SETTINGS slots and sends the whole object (0x0016EF40), world report due; answers on id 18 || V |
| 17 | 0x00240640 | `CHANNEL_SLOT_UPDATE` | — | 0x20 | R (0x50), client → host or host → one client | client: L39_006D4ED8 (ready 6 / not ready 0, from staging L39_006C20B0), L39_006C4308 (leave: 1), L39_00575CC8 (L40 0x4425C8: map loaded, 8); host: L39_006A0540, L39_006A5F30, L39_006CC018 (slot released 2/3), L39_006C4360 (removed, 4) | 0x0019A4D0: host → applies to the sender's slot in OBJECT_GAME_SETTINGS; client → net+0x680 = 1, +0x684 = state, +0x688 = local index (the staging screen reacts) || V |
| 18 | 0x0024064C | `CHANNEL_ROOM_JOIN_ANSWER` | — | 4 | R (0x50), the requester | 0x0019A6F8 (host) | 0x0019AE40: net+0x634 = result, net+0x630 = 0 (ends the wait; L39_006D34D8 maps 4/1/3/5 to UI errors 0x31/0x32/0x33/0x34) || V |
| 19 | 0x00240644 | `CHANNEL_TALKING_FLAG` | — | 4 | R (0x50), **the host** | the voice update 0x0019C2C0 (non-host), when `[0x00241704] % 60 == 0`: that word is the network's vblank counter (incremented by the VBLANK_S handler 0x0019BC10, installed by 0x0019BEB8 with AddIntcHandler2(2, ..)), so once every 60 vblanks, 1.2 s PAL | 0x0019A460 (host only): sets/clears bit `1 << src` in OBJECT_GAME_SETTINGS +0x19E | V |

#### 4.5.1 Channel field layouts (C unless marked)

A session id names a connection. The server's slot is its DME client index.
One client can own two GameSettings slots. Channel 9 resolves the sender and
bit 25 of the word at +0x14 to that client's first or second slot in order.
Channel 0 instead names a gameplay slot directly. Channel 16 supplies the
Medius account and both local players in a single request. GameSettings
keeps their account fields at +0x150. A compacted staging row can move when
another player leaves and is never a relay identity.

Player and moby UIDs use four creator bits. Channels 1, 3 and 4 compare the full
UID. Channels 14 and 15 mask player targets to four bits. See [7.1](#71-player-count-limits-in-the-games-net-code-for-rooms-larger-than-8)
for the limit this imposes on both index spaces.

| Ch | Off | Size | Type | Field | Values / units |
|---|---|---|---|---|---|
| 0 | 0 / 1 | 1 / 1 | u8 | player index, command/state | |
| | 2 / 3 | 1 / 1 | u8 | sequence counters (player +0x44ED / +0x44EE) | |
| | 4 / 0x10 | 12 / 12 | vec3 | player +0xA0, +0xB0 (I: velocity / position offset) | |
| 1 | 0x00 | 12 | vec3 | hit position | world units |
| | 0x0C | 4 | s32 | net time | ms |
| | 0x10 / 0x14 / 0x18 | 4 each | u32 | attacker UID, victim UID (type 0 player, 2 unit, 3 vehicle), event UID | |
| | 0x1C | 1 | u8 | damage kind | 13 = special path |
| 2 | 0 | 1 | u8 | the object's index (its vars +0x64) | (meaning I) |
| | 1 | 1 | u8 | command | 2 = player in range |
| | 2 | 1 | u8 | value (vars +0x68) | (meaning I: pickup/trigger) |
| 3 | 0x00 / 0x0C | 12 / 12 | vec3 | vehicle +0x230 / +0x240 (or +0x210) (I: position, velocity) | |
| | 0x18 | 4 | s32 | seat/driver (I) | |
| | 0x1C | 4 | u32 | vehicle UID (type nibble 3 checked) | |
| | 0x20 | 4 | s32 | flags | 1/2/4/8 (I) |
| 4 | 0 | 1 | s8 | killer player index | -1 none / not a player |
| | 1 | 1 | u8 | victim's decoded state byte (protected +0x19E4) | |
| | 2 / 3 | 1 / 1 | u8 | victim player index, cause (player +0x24D0) | |
| | 4 | 1 | u8 | random 0-15 | |
| | 8 | 4 | u32 | killer UID (player +0x24CC, last attacker) | |
| 5 | 0x00 | 1 | u8 | end result (0x82: argument of the end, L39_00670D90) | |
| | 0x04 / 0x08 | 4 / 4 | s32 | game-mode words (0x00352940 +0 / +4) | |
| | 0x0C | 1 | u8 | command | 0x80 all reliable, 0x81 UDP probe (ignored), 0x82 end/scores, other = state (mode +8) |
| | 0x0D | 1 | u8 | sub-state (mode +0xC) | |
| | 0x0E / 0x10 | 2 / 2 | s16 | 0x82: two counters (mode +0x210 → +8/+0xC) (I: team scores) | |
| | 0x12 | 8 | u8[8] | objective ownership | fixed length, independent of player count |
| | 0x1C | 4 | s32 | 0x82: mode +0x10; -1 in state sends | |
| | 0x20 / 0x40 / 0x50 / 0x58 / 0x60 | 32 / 16 / 8 / 8 / 8 | | 0x82 score blocks (mode +0x18, +0x198, +0x38, +0x48, +0x50) | meanings I |
| 7 | 0x00 | 4 | s32 | size of the whole message | |
| | 0x04 / 0x08 | 4 / 4 | s32 | sender client, type | 0 create, 1 update, 2 destroy, 3 group, 4 request, 5 handoff, 6 ownership claim after departure (latest time wins, lower client breaks ties) |
| | 0x0C / 0x10 / 0x14 | 4 each | u32 / s32 / s32 | unit UID (creator in the top nibble), scheduled net time in ms (+500, +5000 for Ranger respawn), class or argument | |
| | 0x18 | n | | the class's data (`include/structs/guber.h`, names.tsv ranger_*, ball_bot_*, ...) | |
| 9 | 0x00 | 16 | | 4 recent history words (or 8 bytes from player +0x431C in vehicle/turret mode) | |
| | 0x10 | 8 | bits | x, y, z as u16 (position·64 + 0.5), wrapping sequence u8 at +0x16. Word +0x14 holds the pad-change mask in bits 28-31, mode in 26-27, local ordinal in 25 and extension in 24 | |
| | 0x18 | 8 + ⌈bits/8⌉ | | input/animation bitstream (player +0x430C), length from L39_0066F260 | |
| | … | 0x11 | | extended block (every fifth emitted packet): packed vector (player +0xB0), 1 protected byte (I: health), f32 position ×3 | |
| 10 | 0 / 1 / 2 / 3 | 1 each | u8 | player index, two flags (I), sequence | |
| | 4 / 0x10 | 12 / 12 | vec3 | position, rotation | |
| | 0x1C / 0x1E | 2 / 1 | s16 / u8 | (I) | |
| 11 | 0 / 4 | 4 / 4 | s32 | moby index, value stored | |
| 12 | 0 | n | | the queued node's bytes | For objective damage the attacker credits use one byte per slot. Accept the original 8 bytes or the negotiated width. |
| 13 | 0 | 52 | | the port's own [hit claim](#repeated-movement) | |
| 14 | 0x00 | 2 | s16 | gadget descriptor index | 0 to 24, 3 in L39_005514A0 |
| | 0x02 / 0x03 | 1 / 1 | u8 | player index (low nibble) \| 0x40/0x80 flags, fire event | |
| | 0x04 / 0x08 | 4 / 4 | s32 / u32 | net time (ms), target UID | |
| | 0x0C / 0x18 | 12 / 12 | vec3 | origin, offset to the target | |
| 15 | 0x00 | 12 | vec3 | impulse | |
| | 0x0C / 0x0D / 0x0E | 1 each | u8 | sender's sequence (net-player +0xC34), target player (low nibble), flags (net-player +0xC31 \| 0x40) | |
| 16 | 0x00 | 4 | s32 | local players asking (net+0xC: 1, or 2 split screen) | |
| | 0x04 | 4 | s32 | account id (LOBBY_LOGIN_ANSWER) | refused (2) if already in OBJECT_GAME_SETTINGS +0x150 |
| | 0x08 / 0x18 | 16 / 16 | f32[4] | net+0x88 / net+0x98 per-mode values → OBJECT_GAME_SETTINGS +0x110 / +0x130 | I: per-mode ratings |
| | 0x28 / 0x2C | 4 / 4 | u16[2] | team pick, skin per local player | |
| | 0x30 / 0x40 | 16 / 16 | char | name (net+0x5E), second player's name ("%s ~ %d") | |
| | 0x50 | 8 | char | clan tag (net+0x80, 4 chars used) | |
| 17 | 0x00 | 4 | s32 | local index (which of the sender's slots) | |
| | 0x04 / 0x05 / 0x06 | 1 each | u8 | team pick, skin, slot state | states below |
| | 0x07 / 0x17 | 16 / 4 | char | name, clan tag | |
| 18 | 0 | 4 | s32 | result | 0 ok, 1 room full, 2 refused, 3 no reserved slot (I: clan hook), 4 already started, 5 team full |
| 19 | 0 | 4 | s32 | talking | 1 while the voice stream handle 0x002416B8 is open (I: "talking"), else 0 |

Slot states (OBJECT_GAME_SETTINGS +0xF0[slot], C from L39_006C1730 / L39_006C20B0 / L39_00575CC8 / 0x0019A4D0):
0 joined, not ready; 1 request: leave this slot; 2/3 host: slot released (in staging / after start);
4 host: you are removed; 5 being kicked; 6 ready; 7 (slot 0) START pressed; 8 map loaded.

<a id="l5-objects"></a>#### 4.5.2 Net objects

Types are registered once by 0x00199180 (`nwtype_add_field(&id, offset, elem_size, type, count,
default)` 0x0016EB60 → 0x001741A8: ≤ 0x40 fields a type, field data < 0x1DB bytes a type, ≤ 16
types). Type codes (from the sizes and values: I for the names): 0 bytes/char, 1 u8, 2 s16, 3 u16,
4 s32, 5 UID, 6 f32, 0xD vec3. On the wire an object is DME class 0 **0x04** (whole) or **0x03**
(changed fields) ([layer 4](#l4)); the object record (`nwobj_get` 0x0016ED00): +0x00 type, +0x04
owner client (-1 none), +0x08 **creator client index**, +0x0C name, +0x1C data, +0x20 last-sent copy.

| Object | Horizon name | Size | Created by: when | Callbacks (create / update / destroy) | Mark |
|---|---|---|---|---|---|
| `OBJECT_PLAYER_DATA` (the game's string "tNW_PlayerData" at 0x00241678; type var 0x0024063C) | — (the game's own string) | 0x90 | each console for each of its players: 0x0019A180(index, spawn pos, spawn rot, ?, spawn kind, team, max health, ..) from L39_00661A40 (L40 0x533B40), then nwobj_send and nwobj_set_player | 0x00199A60 (net-player slot = data +0x54; net-player +0 = record +0x08; clears the jitter buffer) / 0x00199B00 (field ≠ -2: bit `1 << field` in data +0x7C) / 0x00199B78 | C |
| `OBJECT_GAME_SETTINGS` (the game's string "tNW_GameSettings" at 0x00241688; type var 0x00240638) | — (the game's own string) | 0x1A4 | the host only: 0x00196150 → 0x00199C80 when the session is joined (offline at 0x002359E0); sent whole at creation, after each accepted join, at START (then released, 0x00199A20); field changes by DME's tick | 0x00199968 (adopt the pointer gp-0x6980, +0x1A0 = id) / 0x001999B8 (net+0x130 = +0x178, net+0x638 = +0x17E) / 0x001999E8 || V |

**OBJECT_PLAYER_DATA (0x90):**

| Off | Elem·count | Type | Field | Meaning (C unless marked) |
|---|---|---|---|---|
| 0x00 | 0x10·4 | 6 | position (field 0) | spawn x, y, z at creation; registered as 4 × 16 bytes overlapping the next fields (I: a 4-vector history) |
| 0x10 | 0xC·1 | 0xD | spawn rotation | vec3 |
| 0x1C | 4·1 | 4 | creation time | net time, ms |
| 0x34 | 4·1 | 4 | account id | net+0x34 |
| 0x38 | 4·1 | 5 | player UID | `client << 28 \| 0 << 24 \| counter` (0x00197498) |
| 0x3C | 4·1 | 4 | spawn kind | player +0x251A (indexes 0x001DAAA0; meaning I) |
| 0x40 | 4·1 | 4 | team | OBJECT_GAME_SETTINGS +0xD0[slot] |
| 0x44 | 4·1 | 6 | max health | 15.0 at setup (name I) |
| 0x48 | 4·1 | 4 | (player +0x478) | I |
| 0x4C / 0x50 | 4·1 each | 4 | (0 at creation) | I: no reader found |
| 0x54 | 4·1 | 4 | player slot | 0-7 |
| 0x58 / 0x64 / 0x70 | 4·3 each | 4 | invert Y, invert X, camera speed, per camera mode | from 0x001A58D0 / 0x001A5930 / 0x001A5990 (speed /64, clamped 0.25-1.25) |
| 0x7C | 4 | — | dirty mask (local, not a field) | `1 << field` |
| 0x80 / 0x82 / 0x84 | 2·1 each | 3 | (0 at creation) | I: no reader found |
| 0x86 | 2·1 | 3 | camera mode | 0, 1, 2 (0x001A58B4[slot]); applied by L39_00647150 (mode names I) |

**OBJECT_GAME_SETTINGS (0x1A4):**

| Off | Elem·count | Type | Field | Meaning (C unless marked) |
|---|---|---|---|---|
| 0x000 | 16·8 | 0 | name[slot] | host "%s" of net+0x5E; extra local player "%s P%d" offline, "%s ~ %d" online |
| 0x080 | 8·8 | 0 | clan tag[slot] | 4 chars |
| 0x0C0 | 2·8 | 2 | skin[slot] | |
| 0x0D0 | 2·8 | 2 | team[slot] | 0x00199C48: free-for-all → slot index, else the pick |
| 0x0E0 | 2·8 | 2 | client[slot] | owning DME client index, -1 empty |
| 0x0F0 | 2·8 | 2 | state[slot] | slot states above; [0] ≥ 7 = started |
| 0x100 | 2·8 | — | reservation[slot] (local) | 3 the host's, 1-8 from joins |
| 0x110 / 0x130 | 4·8 each | 6 | per-mode values A / B [slot] | from the join request +0x08 / +0x18 (I: ratings) |
| 0x150 | 4·8 | 4 | account id[slot] | -1 empty |
| 0x170 | 4·1 | 4 | map start time | net time + 550 ms once all reached state 8 |
| 0x174 | 4·1 | 4 | match start time | START: net time + 4000 ms; staging starts the map at it |
| 0x178 | 4·1 | 4 | player count | → net+0x130 on update |
| 0x17C | 2·1 | 2 | map level | create option 0x10 + 0x27 (40-55) |
| 0x17E | 2·1 | 2 | (→ net+0x638) | I: no other reader |
| 0x180 | 4·1 | 4 | game mode | create option 0x11 (names I) |
| 0x184 | 4·1 | 4 | rules set | create option 0xC |
| 0x188 | 1·22 | 0 | create-menu option bytes | copy of 0x00241648; +0x19D = team-play flag; others I |
| 0x19E | 1·1 | 1 | talking mask | bit per client (channel 19) |
| 0x19F | 1·1 | 0 | option 0x16 | GenericField3 bit 22 (meaning I) |
| 0x1A0 | 4 | — | object id (local) | |

<a id="l6"></a>
### 4.6 Layer 6: the port's own payloads (`mp_netobj.c`, `mp_dme.c`)

The port replaces Medius at `MediusSendLobbyMessage` (its lobby answers from `mp_net_lobby_request`) and DME
at its API (the rac3 [README](../README.md), "Online play"), so between consoles `PACKET_RELAY` (packet 7),
[RELAY_STATE](#rac3-movement-over-secure-udp) and the party advert carry game bytes. A `PACKET_RELAY` payload starts with a one-byte kind; the
integers the port adds are big-endian (`mp_net_srv_i32`), the game's own bytes inside stay little-endian.
Kinds 1 and 10 allow at most 0x600 bytes after the kind, including the flag byte
in kind 10. A full-size game packet uses kind 1. Other frames allow 2,048 bytes
including the kind. These counts exclude the outer session id. Only the current
host may send kinds 4, 5 and 6. The receiver checks authority after preceding
membership changes have run. The send kind still
determines which queued movements can be replaced. Destinations −1 and 0xFFFE mean all
other members. A directed send resolves a stable client index to a session id. A missing
target is an error. The game server supplies the source session id.

| Kind | Name | Payload following kind | Delivery |
|---|---|---|---|
| 1 | `RELAY_ROOM_PACKET` | u8 class, u8 id, game bytes | Original envelope. The receiver conservatively queues all of these as reliable because the sender flags are absent. |
| 2 | `RELAY_OBJECT` | s32 id, type, owner and creator, registered data bytes, optional settings trailer | Creator is the DME client index. Owner −1 releases ownership. The id remains valid. |
| 3 | `RELAY_OBJECT_RELEASE` | s32 id | Explicit destruction from a valid publisher. `0x0016EDD0` sends kind 2 with owner −1. |
| 4 | `RELAY_OBJECT_WIDE` | s32 id, companion bytes, optional u32 revision | Settings arrays beyond eight. Stage until the matching base arrives. |
| 5 | `RELAY_MATCH_END_WIDE` | u8 width, additional score entries | Host only, immediately before channel 5 command 0x82. |
| 6 | `RELAY_ROOM_STATE` | version 1, width and count (u8 each), records and optional acknowledgements | One host snapshot per change or membership update, refreshed after 150 DME updates. |
| 7 | `RELAY_ROOM_REQUEST` | op 1 and local ordinal (u8 each), LE s16 team, skin and state, optional edit trailer | Sent to the host during staging. The sender may edit only its own admitted player. |
| 8 | `RELAY_REPLAY` | empty | Request a directed copy of the publisher's objects when a player binding is missing. |
| 9 | `RELAY_KINDS` | empty or one byte `01` | Announces typed DME. Only a host with evidence of STATE support adds the optional byte. An empty announcement still enables kind 10. |
| 10 | `RELAY_TYPED` | u8 send flags, then the kind 1 payload | When every recipient has announced kind 9 or the server negotiated RELAY_STATE and translates for older receivers. The receiver continues to accept kind 1. |

**Validation before dispatch.** [The relay schema](../mp/relay.tsv) gives exact byte counts
after the kind, or after class and channel for individual application rows. It describes
one send per relay as emitted by `mp_net_dme_send_one`. Class 0 belongs to DME's private
transport. Peers cannot invoke it. Channels 6, 8, 13 and unregistered channels are invalid.
The optional flags on kind 10 have bits from 0xD0. A bad body cannot replace good queued
movement. Both the server and client check the envelope and message. The server resolves
the session, target, roster and publisher before forwarding. The port resolves the sender
in membership order, including messages that can pass a blocked head.

Channel 7 uses the whole LE length, client, op and UID, even for a destroy. The six create
layouts come from `L40_003D88A8`, `003EBB98`, `003F4510`, `0040A4D0`, `00420BC8`
and `L41_003ED748`. The 76-byte update comes from `L40_003EDC68`. Class membership
follows the overlay lists in `config/levels/functions.tsv` and the live ten-row class
table. `mp_validate.c` records both discs' table addresses from the address load in
each copy of `L39_0066C428`. A placed moby must fit the actual base and end and match the
class before `L40_0053F570` can use its variables. A scheduled create can still follow
an update. A supported class can wait for its local registration during map startup. Transferring a unit preserves its UID. Sender +0x3C changes on handoff.
Only a create or group names its sender twice: the header's client and the UID's
creator nibble (`func_00197498`). No other op is checked against an owner. Any
console destroys a unit it sees die or leave the map (`func_L39_0066C470` from
`func_L40_0040B1D0`, `func_L40_003EC050`, `func_L40_0053F508` and others), a
0x109D update with argument 6 comes from the target's console (`func_L40_003F11C8`),
an attack message hands a Shock Droid to its target's console (`func_L40_0053F038`)
without a handoff, and a handoff or claim changes the owner only when it falls due on
each console, so the old owner keeps sending until then.

Channel 9 walks the stop bits MSB first, exactly as `L39_0066F260` does. Each change
takes 5, 10, 15 or 19 bits. Only bit 24 selects a 17-byte extension. The receiver zeros
the 0x98-byte dispatcher scratch through `D_001A27C8` (NTSC-U 0x001A2948) before the
dispatcher copies the short body. The wire never needs padding. Channels 16 and 17
validate the fields the retail operation actually initializes. The second name belongs
to the same console account. A stale roster acknowledgement discards the whole snapshot.

**Relay compatibility.** Protocol 1 accepts the original kind 1 and settings
records without trailers. Earlier clients ignore the new kinds. A relay that
classifies only kinds 1-7 forwards kinds 8-10 as unknown traffic. To thin typed
movement it must parse the flags before class and channel and preserve reliable
boundaries. Raising the protocol number is required for future relay layout changes.

**Wide extensions.** The settings companion retains its 0x2E0-byte layout. Its byte
at +0x210 is the talker mask for clients 8-15, with client 8 at bit zero. This is the
otherwise unused slot 16 reservation byte under the four-bit limit. Channel 12 objective
damage preserves the original eight attacker credits and appends one byte per
extra slot. The existing payload length distinguishes eight bytes from the
negotiated width.
Channel 5's fixed objective ownership array at +0x12 stays eight bytes.

Kind 5 carries nine bytes per extra player in array order after its width. Only the
host can send it. The receiver stages it until that host's next packet 7 relay, which must
be a complete channel 5 command 0x82 for the same overlay, width and round. Both
halves apply in the same poll. A change of host, round or room clears a pending half.
A missing or invalid half in a wide room cancels the pair and counts a drop.

**Delivery.** `mp_net_enqueue` puts membership, objects and DME traffic in one FIFO.
The 1 MiB byte limit stops socket consumption at a complete frame. A full send buffer
fails the link explicitly. Work per DME poll is bounded. Only wholly unsent or undelivered
channel 0 and 9 samples with `(flags & 0x50) == 0` may be superseded, keyed by sender,
channel and slot (0) or local ordinal (9), plus destination on send. A reliable message
from that sender or a membership change ends the replacement window. No channel 7, 10 or
17 entry is replaceable. A break in a reliable stream requires a new guest session.

An early message waits for identity and slots. During startup the missing player objects,
slot reports and membership prerequisites can run to unblock the head. Channel 7 updates
and claims wait for the UID to exist while its create can still come. A pending create
lives on the game's own scheduled list until its constructor runs. An update for a known
unit is handed to the game at once: the guest prepends it to the unit's inbox and applies
due entries from the head, and the sender sends newest first (LIFO), so each batch is
applied oldest first on every console, the sender's own included. A destroy can cancel a
pending create. A cancelled update is counted. An update
or claim for a UID with no create pending (in the game's list or behind it in the inbox)
is dropped as the game's receive (0x0066C110) drops it, at once when this console applied
that UID's destroy and otherwise after 1 s (`unit-orphan`): the sender's LIFO queue sends a
destroy before the updates it queued earlier, which a client taking over a departed host's
units does. A dependency that stays unresolved for 30 seconds on a runnable map fails the
connection. DME and the Medius update variants that poll DME dispatch through
`0x0014CE48(slot, conn, client, buf, len)`. The guest connection has slot at +0x434 and
transport at +0x448, both 1 for this world. `OPENRAC_RAC3_NET_LOG=1` records queue depth,
drop reason, dispatch result, unit UID, movement ordinal and sequence, member and object
lifetime, and per-channel totals on exit.

**Losing the room in a match.** A lost server, its END or a kick during a match (not a
planned leave) runs the game's own offline conversion (L39_005FBF18) around the teardown:
the local PlayerData copies at 0x002357A0, the settings copy at 0x002359E0, the kept-client
mark (0x00197528 / 0x00197538) so that the hero destructor spares the local heroes, then
net+0x170 and net+0x168 set. The player plays on alone until they quit. As the game does,
it first sets the lost-connection flag 0x00242A04 (the map's copy, relocated from level 39's)
and clears the options' HELPDESK TEXT byte 0x001A5815: each local view's HUD pass
(L39_00635270 -> L39_00634F80) then draws the game's network-error box, text 0x1280, for the
rest of the match, and no help message opens over it. The flag is the map's own data, so the box
goes when the match ends and level 39 loads again. In the lobby and the staging room the game
tells a lost server itself: the first request left unanswered makes its manager's update
(L39_006862D0) show text 0x1189 with Disconnect, so the port adds no notice of its own. A
server's KICKED is told in the game's text 0x1600, the staging room's "You have been kicked from
the game.", once the player is back in the lobby.

**Objects.** A record is scoped to the current connection generation and publishing
session. The 0x44-byte header stores type, flags, state, mode, owner (+4), creator (+8),
name, data (+0x1C), shadow (+0x20), send metadata, acknowledgement and field-time pointers.
`0x0016EC18` takes eight translated arguments plus name and type on the guest stack.
`mp_net_obj_create` accepts all ten directly. `0x0016ED00` writes a null pointer on a
lookup miss. `0x0016ED68` records the local player id after ownership validation. Peers
learn the association from PlayerData. Both game constructors call `0x0016EF40` after
binding. A directed send never advances the broadcast shadow.

Only the elected host publishes GameSettings, including the state-8 loading barrier.
The optional kind 2 settings trailer has a BE u32 revision and a BE u32 clock epoch
in units of 2^30 ms. The reader also accepts a revision alone or no trailer. Wide and
base halves must share a publisher, id, generation and revision. Legacy pairs have
revision zero. A host election transfers the existing object and resets its revision.
The first record invokes create. Subsequent settings snapshots use field −1. Owner
changes use −2. PlayerData changes invoke the registered fields individually so that
the receiver retains its local dirty mask.

A departure first invokes client status 1, then destroys the departing state-2 objects
while their callbacks can look them up. `0x00199BE8` runs pending removals, including
the map destructor `L39_00666E48`, before other ownership is released. END, leave and
link loss invalidate callbacks, objects, shadows, reports, traffic and counters. Late
PlayerData repeats the attachment check from `L39_00575CC8` through `0x00199878`.
A client defers the received start until the bound heroes match the admitted settings
slots. `L39_0061CC70` still requires exact equality to start networked units.

**Staging.** Kind 6 records are 30 bytes each. The client byte uses bit 7 for local
ordinal 1, followed by READY u8, LE s16 team and skin, clan[8] and name[16]. After all
records the extension supplies LE s32 session and u32 acknowledged sequence per record.
The kind 7 trailer adds a mask u8 (team 1, skin 2, READY 4, identity 8), LE u32 sequence,
name[16] and clan[8]. Legacy 8-byte requests and snapshots without acknowledgements are
accepted. The original channel 17 still handles leave and map-loaded transitions.

<a id="l6-advert"></a>**Advert v1 (361-byte prefix, up to 506 bytes with the optional roster)**

| Off | Size | Type | Field | From |
|---|---|---|---|---|
| 0 | 1 | u8 | version | 1 (`ADVERT_VERSION`); other versions are not listed |
| 1 | 40 | s32[10] LE | MinPlayers, MaxPlayers, GameLevel, PlayerSkillLevel, RulesSet, GenericField1-3, WorldStatus, GameHostType | LOBBY_GAME_CREATE_REQUEST (+0x2C..+0xCC), then each LOBBY_GAME_REPORT (+0x15C..+0x17C) |
| 41 | 64 | char | GameName | LOBBY_GAME_CREATE_REQUEST +0x38 / LOBBY_GAME_REPORT +0x1C |
| 105 | 256 | | GameStats | LOBBY_GAME_REPORT +0x5C |
| 361 | 1 | u8 | optional roster count | at most eight |
| 362 | 18 per row | BE s32, char[14] | AccountID and display name prefix | admitted GameSettings slots, including split-screen players |

The server keeps the advert opaque. The reader accepts the original 361 bytes. A legacy
listing with no roster yields NoResult for the player query. An unknown world yields
GameNotFound. `L39_006D4688` and `L39_006D4A68` append to eight-row tables, so even a
larger room can return at most eight rows with EndOfList on the last. Details are bound
to the requested world at +0x28 and to the Medius MessageID.

The lobby uses world 2, local CREATE uses 900, and listed worlds receive ids starting
at 1000 that stay stable across refreshes on the selected server. The session key is
`OPENRACSESSION01` and the guest NetConnectionInfo names `127.0.0.1:10075`. The hub
supplies AccountID for authenticated players. Direct servers use session ids.


---

<a id="s5"></a>
## 5. Flows, roles and timing

### 5.1 The lobby flow (level 39; C)

Lobby context `D_L39_0024D760` (created by L39_006D7930): +0x01 waiting, +0x08 deadline (now +
0x24000 ticks), +0x10/+0x14 UI error codes, +0x30 account, +0x3C game, +0x4C channel, +0x50 connection
object (SessionKey +0, server IP +0x11, port +0x94, +0x9D connected), +0x54 announcements, +0x70 game
list. Every blocking step sets a waiting byte, sends, then loops `0x00195410(); if
(!L39_006D8AD8(ctx)) fail;` until the callback clears it. The pump hook L39_0067CA48 runs the net
update 0x001959F8 and the lobby's periodic work L39_006D8B88 (game-list and channel refresh).

| Step | Function | Messages (layer 3) |
|---|---|---|
| init | L39_006D8D80 | MediusInitialize (ChatFwd, LOBBY_SERVER_ERROR_NOTICE, ReassignWorldID callbacks) |
| authentication server + session | L39_0068C210 → L39_006DC7C8(conn, crypto byte 0x001A5E50, ip 0x001A5E52, port 0x001A5F94) → L39_006DCDB8 | MediusConnect (4 tries), LOBBY_SESSION_OPEN_REQUEST, MediusGetSessionKey, LOBBY_LOCALE_SET_REQUEST, LOBBY_DNAS_SIGNATURE_REPORT |
| login | L39_006CCD08 → L39_006CCE90 | LOBBY_LOGIN_REQUEST (-997: LOBBY_LOGOUT_REQUEST and retry) |
| lobby server | L39_006CCD08 → L39_006DD340, L39_006DD060 | MediusDisconnect, MediusConnect(reply +0x28), LOBBY_PRESENCE_UPDATE(1); LOBBY_MY_CLAN_REQUEST, LOBBY_LADDER_STATS_READ_REQUEST, LOBBY_LADDER_STATS_WRITE_REQUEST, LOBBY_BUDDY_LIST_REQUEST |
| licence, news, chat | L39_006DDE00, L39_006DD860, L39_006DE030 | LOBBY_LICENCE_TEXT_REQUEST, LOBBY_NEWS_REQUEST / LOBBY_ALL_NEWS_REQUEST, LOBBY_CHAT_TOGGLE_REQUEST |
| city | L39_006D7018, L39_006DC148 | LOBBY_CITY_LIST_REQUEST, LOBBY_CHANNEL_FILTER_SET_REQUEST (the city bit) |
| channel | L39_006DB948 (auto-pick: numbered channels, < 219 players), L39_006DAFC8, L39_006DA3F8, L39_006DB750 | LOBBY_CHANNEL_LIST_REQUEST, LOBBY_CHANNEL_CREATE_REQUEST (none fits), LOBBY_CHANNEL_INFO_REQUEST |
| join channel | L39_006DA680 | LOBBY_CHANNEL_JOIN_REQUEST; reconnect to its server; LOBBY_PRESENCE_UPDATE(1) |
| game list | L39_006D5AB8 (filters L39_006D52D0 / L39_006D5460) | LOBBY_GAME_LIST_FILTER_ADD_REQUEST / LOBBY_GAME_LIST_FILTER_REMOVE_REQUEST, LOBBY_GAME_LIST_REQUEST |
| details | L39_006D4188 / L39_006D4380 | LOBBY_GAME_INFO_REQUEST, LOBBY_GAME_PLAYER_LIST_REQUEST |
| create | L39_006D3A30 (create screen L39_0069A630) | LOBBY_GAME_CREATE_REQUEST, LOBBY_GAME_JOIN_REQUEST (own world), LOBBY_GAME_REPORT, LOBBY_GAME_INFO_REQUEST poll (≤ 21) until it echoes the report; DME connect + join; room join request (ch 16); game chat channel (L39_006DC3D0) |
| join | L39_006D34D8 | LOBBY_GAME_JOIN_REQUEST → DME connect 0x00195530(reply +0x20), session join 0x00195810, room join request (ch 16), wait for ch 18 (net+0x630); LOBBY_GAME_PLAYER_LIST_REQUEST |
| in game | core 0x001959F8 | LOBBY_GAME_REPORT (host, 15 s), LOBBY_PLAYER_STATS_REPORT (15 s), LOBBY_KEEP_ALIVE_REQUEST (keep-alive), LOBBY_CAREER_STATS_UPLOAD_REQUEST |
| leave | L39_006D40B0 → core 0x00196038 | LOBBY_GAME_REPORT (status 3), LOBBY_GAME_LEAVE_REPORT, dme_leave_session + dme_disconnect, LOBBY_PRESENCE_UPDATE(2), LOBBY_PRESENCE_UPDATE(1) |
| log out | L39_006DCAD0 | LOBBY_SESSION_CLOSE_REQUEST, MediusDisconnect |

There is no "start game" lobby message: the match starts in the room (slot state 7, OBJECT_GAME_SETTINGS
+0x174, channel 5).

<a id="s-dme-session"></a>
### 5.2 Connecting to a game room (C)

1. 0x00198690 (once): DME init (UDP port 6000 + rand%500, callback 0x00197598); 0x001987F0 registers
   the 20 channels and the two object types.
2. **0x00195530**(connect info): net state 6, `dme_connect_world` (RT handshake, layer 2), loop {1 ms
   sleep, dme_update, status} until connected → net+4 = DmeConn*, state 7.
3. **0x00195810**: state 9, `dme_join_session` (name net+0x5E, callbacks 0x00195F98 join complete,
   0x001970F8 client status, 0x00197460 host changed), loop until state ≠ 9 (30 s inside DME).
4. Inside DME (layer 4): RT 0x08 for each client already there → **0x10** peer hello both ways →
   **0x16** status. The join sends **0x15** to every other client; with nobody there the console
   becomes session master (state 5, host = itself, order 1, join complete at once). Otherwise the
   master answers **0x16**, **0x09** welcome (its clock, the joiner's id ranges, host := master),
   **0x17** order and 3 **0x01** pings; the joiner broadcasts **0x0F**; each console seeing a client's
   first 0x0F calls the game's client-status callback (kind 0: net+0x148[n] = client, net+0x6AD[client]
   = n, net+0x12C++) and the object tick sends the newcomer every owned object (**0x04**).
5. State 0xA: 0x00196150 sets net+0x16C = host (0x0016EFB0) and, on the host, creates OBJECT_GAME_SETTINGS
   (0x00199C80); dme_set_timeouts (90,90) / (30,30) / (0,0).
6. The joiner sends the **room join request** (ch 16); the host accepts into OBJECT_GAME_SETTINGS, sends it
   whole (**0x04**) and answers (ch 18). Staging: **slot updates** (ch 17) both ways; OBJECT_GAME_SETTINGS field
   changes go out as **0x03** from DME's tick.
7. START: the host sets slot 0 state 7 and +0x174 = now + 4 s, sends OBJECT_GAME_SETTINGS whole and releases
   it (**0x0D**, 0x00199A20); each console loads the map, creates its **OBJECT_PLAYER_DATA** (0x0019A180)
   and reports state 8 (ch 17); the host sets +0x170.
8. Leaving: **0x12** (dme_leave_session) → client-status kind 1 on the others; dme_disconnect.
   Host migration: a **0x16** with state 5 makes its sender host (0x00171D18 → callback 0x00197460:
   net+0x16C, net+0x168, net+0x169).

Offline play (net+0x170 = 1) synthesizes a local join. Online split screen uses
one server session and one DME index with two separate settings slots, PlayerData
objects, hero pointers and input streams. The nth slot belonging to a client is its
local ordinal n.

### 5.3 Roles

The host (the DME session master) owns OBJECT_GAME_SETTINGS, slot assignment (ch 16/17/18), the match
state (ch 5, scores 0x82) and the AI units it creates; each console owns its OBJECT_PLAYER_DATA, its
player stream (ch 9) and the events it causes (ch 0, 1, 4, 10, 14, 15).

### 5.4 Rates and timeouts (C)

| What | Value |
|---|---|
| dme_update, the net update | every frame, 60 Hz on both port releases. Game deadlines use server-derived milliseconds at net+0x128. |
| Player state stream (ch 9) | four valid pad samples per packet, normally 15 Hz per player. Every fifth adds 17 bytes (3 Hz). The eight-bit sequence wraps in about 17 s. |
| Unit messages (ch 7) | every 15 frames, ≤ 5 |
| Host silence | net+0x6AC = 1 after 1,200 ms without a message from the host |
| UDP health | a client's stream older than 3,000 ms → ch 5 command 0x81 (≤ every 3 s); every stream ≥ 10,000 ms behind → net+0x7D4 = 0x40 and ch 5 command 0x80 (everyone reliable) |
| Talking flag (ch 19) | every 60 vblanks (1.2 s PAL): `[0x00241704]`, counted by the vblank handler 0x0019BC10 |
| LOBBY_KEEP_ALIVE_REQUEST keep-alive | player stream silent > 1,500 ms, ≥ 2 clients |
| LOBBY_GAME_REPORT / LOBBY_PLAYER_STATS_REPORT | every 15,000 ms (or when flagged) |
| Join wait | 30,000 ms (0x0016F7D8); lobby steps: deadline 0x24000 ticks; ladder requests 5,000 ms |
| RT echo, aux UDP hello | echo at the connection's interval (+0x2C); 0x16 resent every 200 ms until 0x19 |

### 5.5 Below the protocol

The socket layers are libnet / libnetb / rt_comm's 25-slot table 0x001D3970 and the DNAS insock
shim; the rt_msg_client API table is at 0x001D7E30. Server addresses (C, `mp_level_boot` 0x0059DEB8 fills
net+0x180..): +0x180 crypto byte (1), +0x182 the IP string in use, +0x1A2 `randc3-master.online.scee.com`,
+0x202 `nightcrawler.insomniacgames.com` (unused), +0x262 `randc3-prod.rt.au.playstation.com`,
+0x2C4 port 10075 (0x275B); the resolver L39_0067A7E0 fills the IP strings; L39_0068C210 picks the
SCEE or the Australian server by the network profile's byte +0x4E.

---

<a id="s6"></a>
## 6. What is still inferred (I), why, and how to confirm it

No item of any layer is I: every packet, frame id, request, DME message, channel and object above has
its sender and receiver read in the code (C) or was also seen in a run (V). What remains inferred is
the meaning of some fields and enum values, listed here. "Retail capture" means a recorded session
with a retail-compatible Medius/DME server (none is available); "port run" means a logged
`OPENRAC_RAC3_NET_LOG` run on box1, which the protocol work can ask for.

| Layer | Field(s) | Why it is I | Plan to confirm |
|---|---|---|---|
| 2 RT | 0x07 accept +5 (u16 → conn+0x58), 0x0D's flag, bodies of 0x11 / 0x19 / 0x1C, the 0x1D query layout | the client stores or ignores them; only a server gives them meaning | read the readers of conn+0x58 and 0x0016D9A0 in full; a retail capture for the server-only bodies |
| 2 RT | where 0x12 (client public key) falls in the handshake; the two 64-byte key blocks 0x001A3360/0x001A33A0 | the sender 0x0016C6C8 is reached through the encrypted-connect path, not followed to its caller | follow the callers of 0x0016C6C8 and 0x00183BE8; irrelevant to the port (it runs no RT) |
| 3 Medius | enum values the game writes but never interprets: ConnectionClass 1, character encoding 2, the language codes, PolicyType 1, LOBBY_CHAT_TOGGLE_REQUEST 0/1, LobbyFilterType, FilterMaskLevelType 0x20, LadderType 0, ComparisonOperator, JoinType 0, WorldStatus, GameHostType 0/4 names | the code just passes constants; Horizon's enums name them (given at each field in 4.3.2: Ethernet, UTF8, the languages, Privacy, EqualsFilter, Level123, WorldClosed, ...) | none needed for the port (its lobby echoes them); a retail capture would confirm |
| 3 Medius | reply fields the game copies whole but does not read: AccountType and WorldID (login reply), LOBBY_ACCOUNT_INFO_REQUEST, LOBBY_CHANNEL_INFO_REQUEST's counts and buddy-list inner fields, LOBBY_KEEP_ALIVE_REQUEST's IP, LOBBY_CHANNEL_FILTER_SET_ANSWER +0x1C.., LOBBY_GAME_LIST_ENTRY record +0x22..+0x48 and +0x8C, LOBBY_GAME_INFO_ANSWER +0x1C/+0x30/+0x34/+0x184/+0x188, LOBBY_GAME_JOIN_ANSWER +0x1C, LOBBY_CHAT_TEXT_CHECK_ANSWER text | the copies' readers (the screens that draw them) were not followed | trace the context offsets of each copy (e.g. channel ctx+0xF8, ctx48+4) into the screen code of level 39; or a port run with distinctive values and a look at the screen |
| 3 Medius | clan challenges and ladder messages beyond the offsets | the [social callbacks](#l1-social) cover membership and invitations | check the remaining challenge and ranking screens |
| 3 Medius | LOBBY_GAME_REPORT PlayerCount (+0x18) | 1 at create, no other writer found | search the writes into 0x001A6174 (net+0x4A4) by all levels; a port run where a second player joins |
| 3 Medius | GameName/settings option meanings (29 options, game-mode and RulesSet names) | no strings tie options to names | match the create screen's option rows (L39_006AC860, table 0x0047F0C0) with the screen's text ids in a port run |
| 3 Medius | channel GenericField2-4 / GenericFieldLevel, SecurityLevel, MaxPlayers; NetConnectionInfo AccessKey and callbacks +0xF8/+0xFC | not read on the paths followed | read L39_006DB098's list screens and the RT connect for the AccessKey |
| 4 DME | 0x00, 0x13, 0x14 meanings | sent only by the DME server; the client stores (0x00 → conn+0x410) or skips them | read the readers of conn+0x410; a retail capture |
| 4 DME | 0x05 / 0x0E data streams and 0x18 voice setup: purpose and the 0x18 fields | no game call reaches the stream API; StreamMedia (voice) was not followed | read 0x00175190, 0x00175A18 and 0x0017C1E0 (voice) when voice is done |
| 4 DME | 0x19 / 0x1A LAN discovery: purpose | the query's sender on the broadcast socket was not found | search the rt_p2p table 0x001D7D00 users for the tag 0x8001 builder |
| 4 DME | 0x10 bytes +0/+2, 0x16 bytes +2..+4 and its per-state jump table 0x001B70D0, the use of 0x17's order, 0x04's obj+0x2C/+0x30, which kind bits 0x001706F8 adds to 0x03 | not read past the fields the handlers store | read 0x00150650, the 0x001B70D0 cases, 0x00171D18's choice of the next host, 0x001706F8 |
| 5 in game | ch 0 vectors, ch 3 vectors/seat/flags, ch 9's protected byte (health?), ch 10 flags and +0x1C/+0x1E, ch 5's score blocks and +0x0E/+0x10 | copied whole into player/net-player structs whose readers were not traced | trace the net-player fields (+0x255C, +0x1D0) and the game-mode struct 0x00352940 in the scoreboard code; matched C helps (L39_0066FA90) |
| 5 in game | ch 2 b0/b2 and its receiver; ch 12 payload | handlers are level-specific (L40 0x004EDEF0, 0x005349F0), not read | read those two handlers on level 40 |
| 5 in game | ch 16 per-mode f32 values (net+0x88 / +0x98, OBJECT_GAME_SETTINGS +0x110/+0x130) | only seen being copied | find the writer of net+0x88 (likely the stats/skill code) |
| 5 in game | ch 18 result 3 (reserved slots) | depends on a level hook at gp-0x6AB4 | read the hook installed in level 39 (clan games) |
| 5 in game | ch 19: "talking" = the voice stream handle 0x002416B8 is open | the value is 0x0019B910's test of that handle; the handle's writer in StreamMedia was not read | read the writers of $gp-0x6908 (0x002416B8) in the voice code 0x0019C2C0 / StreamMedia |
| 5 in game | startup input and delay | `L39_005C3E30` captures before `005C34A8` reads the delayed sample. `0065F4B8` suppresses slot zero while +0x44EC is under five. Holding the mapped 0x40 button can keep it at zero. The port's input-delay fix changes the local simulation delay from five ticks to zero. | Compare identical input at 0 and 5 ticks, including holding Cross through activation. Trace +0x44EC, +0x44ED, emitted packets and remote correction error. The code alone does not establish a persistent desync. |
| 5 objects | OBJECT_PLAYER_DATA +0x00 (4 × 16 span), +0x3C meaning, +0x44 name, +0x48, +0x4C, +0x50, +0x80..+0x84, camera-mode names; OBJECT_GAME_SETTINGS +0x17E, game-mode names, most of the 22 option bytes, +0x19F; the type codes' names | no reader found, or no strings | readers of net-player +4 → +0x20..+0x30; the map code's reads of OBJECT_PLAYER_DATA through `nwobj_get`; the option bytes' writer L39_006AC860 against the create screen's labels |

<a id="s6-horizon"></a>
### 6.1 Cross-check with the Horizon Private Server

[Horizon Private Server](https://github.com/Horizon-Private-Server/horizon-server) (MIT license; its
`RT.Common/Types.cs` and `Constants.cs`, the `RT.Models` message classes and `Server.Medius`
MAS/MLS/MPS, read on 2026-11-22) was used as research only: no code was copied, and every field it
names was looked up in the binary. "C, agrees with Horizon" means the binary was read as well;
"Horizon says" alone stays I.

**Agrees (C in the binary, same in Horizon):** all RT ids 0x00-0x1E and their names; the Medius
class/type of all 77 requests and 5 notices; the message classes (0 DME, 1 Lobby, 2 Application,
3 LobbyReport, 4 LobbyExt, 5 LobbyAuthentication: this build uses 0, 1, 2, 4); the sizes and layouts
of LOBBY_CITY_LIST_ENTRY (its own layout), LOBBY_GAME_LIST_ENTRY (incl. SecurityLevel/WorldStatus/HostType at
+0x40/+0x44/+0x48), LOBBY_GAME_INFO_ANSWER, LOBBY_GAME_CREATE_REQUEST, LOBBY_GAME_JOIN_REQUEST, LOBBY_LOGIN_ANSWER,
LOBBY_CHANNEL_FILTER_SET_REQUEST, LOBBY_CHANNEL_LIST_ENTRY (Horizon's extra GameWorldCount applies only to Medius > 1.08),
LOBBY_GAME_REPORT, LOBBY_PLAYER_STATS_REPORT, LOBBY_GAME_LEAVE_REPORT, LOBBY_LADDER_STATS_READ_REQUEST / LOBBY_LADDER_STATS_WRITE_REQUEST, LOBBY_GAME_LIST_FILTER_ADD_REQUEST,
LOBBY_CHAT_LINE and LOBBY_PLAYER_FIND_REQUEST type values, LOBBY_CHAT_TEXT_CHECK_REQUEST, LOBBY_PRESENCE_UPDATE actions,
NetConnectionInfo (0x9C); for Medius ≤ 1.08 the RT accept, aux-UDP hello, connect/disconnect
notices and echo; DME ROOM_FRAGMENT's header and ROOM_CLIENT_STATUS's states (Horizon's NetClientStatus).
**Architecture:** Horizon's MAS (sessions, login), MLS (channels, games), MPS (bridge to the room
server) and DME server match the binary's three lobby connects (authentication, lobby, channel)
and the DME connect. Horizon's universe list (GetUniverseInformation) is registered in this build
but never sent (C): the game takes its server from the hard-coded hostnames and its city from
LOBBY_CITY_LIST_REQUEST. The one UYA-specific rule found: Horizon pads *JoinGameResponse*'s connection info
for application ids 10683/10684 (`PadLegacyConnectionInfo`).

**Disagreements (the binary wins in this document):**

| # | Item | Binary (C) | Horizon |
|---|---|---|---|
| 1 | RT 0x00/0x15 connect body, first 5 bytes | 3 version bytes `01 08 01` (0x0016EA80), then u16 world id, then u32 app id | u32 TargetWorldId, one byte (Medius < 1.09), then app id: same length, different split |
| 2 | RT 0x1B | received (same handler as 0x13), never sent | named CLIENT_CRYPTKEY_PEER (a client message) |
| 3 | DME 0x02 fragment piece | 0x1EA = 490 bytes (0x0014CB98, checked) | at most 484 (DME_FRAGMENT_MAX_PAYLOAD_SIZE) |
| 4 | LOBBY_GAME_JOIN_ANSWER size | the library consumes 0xBC = 0x20 + 0x9C | writes 2 pad bytes more for UYA (4 for other games); the dispatcher would read them as a further record (I: harmless only if a short tail is dropped) |
| 5 | LOBBY_KEEP_ALIVE_ANSWER (*GetMyIPResponse*) | not read by the game; the port writes status at +0x18 | IP char[20] at +0x15, StatusCode at +0x2C |
| 6 | LOBBY_CHAT_TOGGLE_REQUEST (*ChatToggle*) | 0x2C bytes: SessionKey and 0/1 at +0x28 | models only the MessageID |
| 7 | LOBBY_GAME_CREATE_REQUEST +0x78 | one string copied at +0x78 (64-byte block) | GamePassword[32] + SpectatorPassword[32] (consistent for passwords ≤ 31 chars) |
| 8 | DME ids | 23 handlers; 0x03-0x0F, 0x12, 0x15, 0x17, 0x18 (net objects, session) | no names for those; lists LANTextMessage 0x21 and LANRawMessage 0x22, not registered in this build |
| 9 | DME 0x10 ROOM_PEER_HELLO | +2 is compared with this console's own value | names it the player's IPv4 address (fits the check; kept I) |

---

## 7. What the port depends on

How the port routes the game onto the OpenRAC server is in the rac3 [README](../README.md), "Online play".

### 7.1 Player-count limits in the game's net code (for rooms larger than 8)

`RAC3_ROOM_LIMIT` defaults to 8. A PAL build can set it to 16. NTSC-U stays at
8 even with that build setting. HELLO reports this disc and build ceiling. The
server description and `OPENRAC_RAC3_MAX_PLAYERS` can lower it for the lobby,
never raise the selected size. A negotiated room can be smaller than the
physical eight-row minimum. `RAC3_ROOM_MAX` reserves 24 storage rows for
compatible layouts. The following addresses refer to PAL.

| Where | Address | Size | What it bounds |
| --- | --- | --- | --- |
| DME connection table | 0x001CD4C8 | 4 slots | connections (lobby, game world); not players |
| DME per-client records | `0x0014F8E8(conn, i)` in the DmeConn | by +0x43C (client count) | DME's own session layer (the port bypasses it) |
| DME message ids | 0x0014AB38 | id < 0x100, class < 6 | app channels, not players |
| net block: client by slot | net + 0x148 (0x001A5E18) | 8 words (V) | the session's clients in join order |
| net block: slot by client | net + 0x6AD (0x001A637D) | byte per client index (I: 8) | maps a DME client index to a slot |
| net block: last receive time per slot | net + 0x68C (0x001A635C) | 8 words (V) | host silence, UDP health |
| net block: last player-state time per slot | net + 0x7B0 (0x001A6480) | 8 words (V) | UDP health (0x001959F8) |
| net block: per-player names | net + 0x7DD (0x001A64AD) | 8 x 0x10 (V, 0x00198478 clears 8) | names in the session |
| net block: per-player bytes | net + 0x7D5 (0x001A64A5) | 8 (V) | cleared per session |
| net block: per-player words | net + 0x640 (0x001A6310) | 8 words (V, set to -1 by 0x00198478) | slot requests (host side, 0x0019A4D0) |
| net-player table | 0x0022F3D0 | 8 x 0xC70 (V) | each remote player's state, jitter buffer (16 x 0xA4 at +0x1F0) |
| offline OBJECT_PLAYER_DATA copies | 0x002357A0 | 8 x 0x90 (V) | local / split-screen players |
| OBJECT_GAME_SETTINGS | (object, 0x1A4 bytes) | arrays of 8 (V): names 16 x 8 at +0x000, clan tags 8 x 8 at +0x080, skins/teams/client/state 2 x 8 at +0x0C0..+0x0F0, floats 4 x 8 at +0x110/+0x130, account ids 4 x 8 at +0x150 | the staging room's slots, teams and names |
| OBJECT_GAME_SETTINGS talking mask | +0x19E | 1 byte, bit per client (V) | clients 0-7, plus 8-15 at +0x210 in the wide companion |
| per-player lobby values | 0x001A58D0 / 0x001A5930 / 0x001A5990 | stride 0x20, read by player index (I: 8 or fewer) | loadout values copied into OBJECT_PLAYER_DATA |
| player UID | 0x00197498 | creator 4 bits, type 4 bits, counter 24 bits | clients 0-15 |
| moby UID | L39_0061D800 | creator 4 bits, type 4 bits, generation 12 bits, index 12 bits | clients 0-15 |
| match state, channel 5 | payload +0x12 | 8 objective owners (V) | Fixed independently of the command 0x82 score arrays at +0x20 and above |
| player-state stream, channel 9 | word +0x14 | bit 25 selects local ordinal 0 or 1. Bits 28-31 mark pad changes | client plus ordinal resolves to a player slot |
| weapon fire and knockback, channels 14 and 15 | byte +2 and +0xD respectively | low nibble selects the player | slots 16-23 alias 0-7 |
| create-game settings | option 1 (MaxPlayers) | whole word (V), spinner clamped to the negotiated limit | the game's own maximum |
| net-object types | 0x001741A8 | 0x40 fields a type, 0x400 in all, 475 bytes of data a type, 16 types (V) | the OBJECT_GAME_SETTINGS layout above cannot grow past 475 bytes without a new type |
| staging and scoreboard pages | level 39 screens (0x006C1730 staging; the end-of-game board in the maps) | 8 rows drawn (I, the pages list PLAYER/SKILL/TEAM/SKIN/READY for 8) | the native roster and PAL HUD page through larger rooms |

A fifth creator bit would overlap the type or other UID fields. Supporting 24
players would require new versioned identities or a shared handle mapping,
including the target fields in channels 14 and 15. [MP_ROOMS.md](MP_ROOMS.md)
covers the migrated tables, the eight-record Medius callback limit and the
separate handling of the eight objective owners and variable player scores.

### 7.2 Hub and regions: where the game's services land

The retail service is split the same way the OpenRAC server now is (Server README, "Hub and
regions"): an authentication server, then a choice of lobby servers, then the game rooms of the
chosen one.

| Game step (retail) | Retail server | OpenRAC |
| --- | --- | --- |
| MediusConnect #1, LOBBY_SESSION_OPEN_REQUEST, LOBBY_LOGIN_REQUEST | MAS (authentication) | `PACKET_HELLO` to the configured hub, or to a server known here when there is none |
| LOBBY_CITY_LIST_REQUEST (1/0x8C) | MAS/MLS location list | the hub's live SERVERS list and the player's own servers, LocationID 40 plus stable slot. Legacy servers may answer REGIONS. |
| LOBBY_CHANNEL_FILTER_SET_REQUEST, LOBBY_GAME_LIST_FILTER_ADD_REQUEST | MLS city selection | the selected game server, on its own TCP link |
| LOBBY_GAME_LIST_REQUEST, LOBBY_GAME_INFO_REQUEST, LOBBY_GAME_CREATE_REQUEST, LOBBY_GAME_JOIN_REQUEST, LOBBY_GAME_REPORT | MLS | the region's parties and adverts |
| DME connect / join, in-game traffic | DME server of the world | the region's party: `PACKET_RELAY`, `PARTY_SLOTS`, the port's object store |

`L39_0068BAD8` records the selected city at net+0x70. The licence and news use this
selection. Find uses field 7, equality 2, with the LocationID at +0x30. Any City and
Quick Play use the profile city, falling back to the server picked or the first of the hub.
The port tracks the server behind each stable slot, clears cached listings and descriptions
on endpoint changes, and keeps the hub link for account services when using the hub route.

Legacy STATE and TCP DATA use host-star addressing. The port only dispatches
peer movement through RELAY or [RELAY_STATE](#rac3-movement-over-secure-udp).

### 7.3 Protocol findings that affect the port

The handoff between the translated game and the native network core uses these contracts.

| Game call | Port behavior |
|---|---|
| `0x0014C950` and `0x0014CAB8` | Suppress sends to self. `L39_00575CC8` writes the host's own loaded states directly. |
| `0x0016EF40` | Send the complete bound object to the requested target or all members. |
| `0x0016EDD0` | Release ownership while keeping the elected host as the settings publisher. |
| `0x00199A60` | Bind PlayerData to its creator and settings slot. |
| `0x0014B008` | Return monotonic synchronized room time. The host schedules map start 550 ms ahead. |
| `0x0019C2C0` | Channel 19 is the talking flag, evaluated every 60 vblanks. Channel 16 is the join request. |
| `0x0012E3E8` | Run the timer alarm handler so voice shutdown at START can finish. |

## Server status (packet 16)

STATUS goes over a fresh connection to a game server, after the TLS 1.3 handshake. The game
(`host/mp_status.c`) sends a normal big-endian frame with body `10 01` (hex, id and version)
instead of HELLO, to read a server's rules. Version 2 asks what the SERVERS list shows. The server
answers once and closes. No session, player identity, login proof or UDP datagram is involved.
Plaintext, other versions, extra bytes and requests after HELLO are refused. Older servers may
close on this separate connection. Their existing login and city-list packets stay usable.

The reply body is `u8 16, u8 1, u8 flags, i32 players, string name, string region, string rules,
string privacy, u8 count, string[count] recommendations`. Integers are big-endian, strings have
signed 16-bit UTF-8 byte lengths (-1 for empty). Bit 0 hides a server except by typed address.
Bit 1 locks admission. Other bits are reserved. The name is printable ASCII up to 32 bytes, the
region an existing region code. Both policy fields are required, up to 1024 bytes each. At most
eight endpoints use host:port or [IPv6]:port. Recommendations stop at one hop. Hidden servers
provide none. A status frame is bounded to 8192 bytes by the game.

The game knows a server by lowercase SHA-256 of the leaf TLS SubjectPublicKeyInfo DER
obtained from the handshake. The separate Ed25519 player-login key and the certificate file
hash used for private endpoint pins retain their existing purposes. For clients advertising
HELLO bit 5 (`CLIENT_POLICY = 32`), the game service appends one string to the TCP-carried UDP
offer after the 8-byte resume token. It contains lowercase hex SHA-256 of UTF-8 rules, a zero
byte, then UTF-8 privacy. This lets the client reject a policy change before sending ACCOUNT.
The hub offer is unchanged. Old clients receive the old offer.

### Rules the player accepts

A server's offer names the digest of its rules (above). The game goes on only when the player has
accepted that digest for that TLS key. Otherwise:

1. `rules_accepted()` (`host/mp_packets.c`) closes the link before any proof is sent.
2. `host/mp_rules.c` asks the server for its rules with STATUS and shows them (`screens/rules.cpp`).
   The game's own waits stand still meanwhile.
3. **Accept** saves the digest of the text that was on the screen, and logs in again. **Cancel** ends
   what waited. The server is then asked again only when the player goes there.

New rules or a new TLS key ask again. A match that is taken up again after a lost connection never
asks: the seat is given up, and the lobby asks at the next login. A server that names no rules, or
has no TLS, asks nothing.

`rac3-servers.txt` in the player's data home keeps the answers (`host/mp_known.c`). The first line is
the version, `1`. Each server is a line of fields with tabs between them, the newest first, 64 at
most:

| Field | Text |
|---|---|
| Host | a name, IPv4, or IPv6 without brackets |
| Port | 1 to 65535 |
| Added | 1 when the player added it by address, 0 otherwise |
| TLS key | 64 lowercase hexadecimal digits, `-` for none |
| Rules | 64 lowercase hexadecimal digits, `-` for none |
| Name | up to 32 printable ASCII characters |

A line that does not read costs only that server.

### The player's own servers

SERVERS shows the hub's servers and up to 16 that the player added by address. They take the game's
city places from the end (31 down), so the hub's keep theirs. One that the hub lists too is one row.
Without a hub, online play starts at the newest server in the file that answers the login, and the
list holds all of them (`net_login.hubless`). With `OPENRAC_SERVER` naming a game server there is no
hub either; going to another server from there works the same way.

City Select (screen 36) gets one `LOBBY_CITY_LIST_ENTRY` per city, with only the last marked
EndOfList. `func_L39_006C87E8` scrolls a seven-row window over up to 50 entries.
`func_L39_0068BAD8` keeps LocationID 40 through 99 and stores the choice at net+0x70.
The 32-server hub bound fits the first city mask (FilterMask2). The port uses 40 + slot
(40 through 71) and CY channel index slot. Surviving hub IDs retain their bits across changes to the watch order. WATCH has
no terminator, so the initial reply waits for a 100 ms gap in additions or a two-second limit.

A game server named directly that takes no `PACKET_REGIONS` lists no cities. PAL then shows its
own five (LocationID 75 Veldin to 79 Orxon). NTSC-U's level 39 has none: it offers its fallback
name, LIMBO, whose channel the city lobby (`func_L39_006BD408`) finds in no list, and it goes back
to ONLINE PLAY. On NTSC-U the port therefore answers with one city, LocationID 40, named OpenRAC:
the server itself, on channel `CY00000000`.

## Room policy and moderation

The game requests bit 5 (32) of the **extension word** and the existing chat
capability. The game server confirms with bit 1 (2) in the final offer byte.
Bit 2 (4) means channel authentication is pending. A missing extension or reply
bit selects the v1 packets. Offers to old clients retain their previous layout.
A locked server requires negotiation. A client with a password or private policy
fails closed if the connection lacks either negotiation or TLS.

All fields below follow the PARTY opcode. Integers are big-endian. Strings have
a signed 16-bit UTF-8 byte length, with -1 for empty. `schema` is u8 1. `game`
means schema, family string `rac3-60-1`, local player count u8 (1 or 2).
`keys` means u8 count up to 64, followed by that many distinct 64-character
lowercase public key strings. Passwords are strings of up to 32 bytes.
Private lists and passwords travel directly to the region over TLS. Neither
the Medius advert nor the public suffix contains credentials or device ids.

| PARTY | Direction | Payload |
|---|---|---|
| 17 CREATE2 | C→S | game, requested capacity u8, title string, flags u8, platforms u8, inputs u8, blocked keys, allowed keys, password |
| 18 JOIN2 | C→S | game, route u8 (0 direct, 1 FIND, 2 invitation: a friend's current game invitation in the launcher names the code and this game server), code string (empty only for FIND), revision i32 (0 without a listing), password |
| 19 LIST2 | C→S | game |
| 19 LIST2 | S→C | schema, count u8, then one v1 LIST row including its length-prefixed advert and one public suffix per row |
| 20 CHANNEL2 | C→S | schema, channel password |
| 20 CHANNEL2 | S→C | result u8, 0 for success or ERROR number plus one |
| 21 RESERVED | S→C | random 64-bit token |
| 21 RESERVED | C→S | schema and the same eight bytes while the JOIN is pending |
| 22 ACTION | C→S | operation u8, target session i32, duration in seconds i32 (1 to 604800), reason string (1 to 128 bytes), report references only for operation 6 |
| 23 RECEIPT | S→C | operation u8, accepted u8 (0 or 1) |
| 24 EVIDENCE | S→C | sender session i32, CHAT2 message i32, evidence id i64, 32 raw digest bytes |
| 25 ROLES | S→C | count u8, then session i32, available operation bits u16 and public player key string (empty for guest) per member |

The public suffix contains revision i32, flags u8, phase u8 (0 staging, 1
started), reserved seats u8, platforms u8, inputs u8, host RTT i16, estimated
RTT i16 and the current host's public key string. The preceding v1 capacity
is the effective player limit. A reservation covers both local seats when
required. Full includes reservations and the requesting console's player count.
A change of host or phase invalidates the displayed revision. The first five
flag bits mean locked, full, voice, hidden and trusted-only. CREATE2 accepts
voice 4, hidden 8 and trusted-only 16; the server computes the first two. No
score or claim of trust goes on the client wire: an official region with admin
actions and `TRUSTED_MIN_SCORE` 1 to 100 checks the account against the hub's
fresh scores at creation, reservation, admission and resume, and a missing
score never admits. A refused creation is FILTERED; the port shows the game's
CREATE GAME FAILED over the reason. A trusted-only request, like a password,
hidden game or key list, never falls back to a v1 CREATE. Only qualifying
viewers are listed a trusted-only game; the game list marks it `[T]`.

**Invitations.** A friend's game invitation is a launcher inbox item whose
signed location is `host:port`, optionally a space and a six-character room code
(`ABCDEFGHJKLMNPQRSTUVWXYZ23456789`), for at most ten minutes. JOIN GAME on the
item starts the game or brings it up. The game asks the launcher's pipe `invitation` every few
seconds in the menus, and gets `serial address [code]`, or nothing after ten minutes. Each new
serial is followed once: the game goes to that server, adding it to the list when it is new there,
shows its rules when they are not accepted yet, and joins the game with that code. An address alone
just goes to the server.
`invited <code> <hex endpoint>` answers whether an unexpired invitation
names that code on this very server; then JOIN2 uses route 2 with just the code,
the listing's revision (0 without a fresh row) and the separately entered room
password. Direct entry is route 0, FIND route 1 with an empty code, revision 0
and an empty password. Nothing else follows JOIN2, and the region applies the
same checks on every route. Without a launcher, the file `OPENRAC_RAC3_MP_INVITATION`
names (first line `host:port [CODE]`) stands in for an opened invitation in test runs. Each mask uses the corresponding
CARD enum as its bit index. A card change is checked against active restrictions.

TIME retains the v1 pair of i64 timestamps. On negotiated connections the server
appends eight random bytes. The client replies with TIME(i64 -1, those bytes).
The server accepts the latest challenge once within ten seconds. Estimates add
the viewer and host round trips in milliseconds. A sample older than fifteen
seconds or an unavailable estimate is -1.

With both EXT_FILTERS and EXT_SCORE_PING the server can append the party's
round trips after the eight challenge bytes. A u8 count precedes up to 24
pairs of i32 session and u16 milliseconds in big-endian order. A console with
two seats appears once. A value from 0 through 10000 is a measurement to the
game server. The value 65535 clears a missing or expired sample. The client
rejects the whole suffix for a duplicate or nonpositive session, an invalid
time or a length mismatch. Only the challenge is echoed. Without the suffix
the original TIME exchange works and unknown pings have empty bars.

A slot is held for 20 seconds. Confirmation rechecks the identity, policy,
occupancy, phase, client width and card under the membership lock before INFO
and SLOTS. FIND skips locked and hidden games. Direct codes and invitations
have identical admission checks. RESUME requires the original token, identity
and policy eligibility. A returning seat keeps its earlier password grant and
can rejoin its own running match. A new connection to a locked city still
needs CHANNEL2. A versioned game with every member away closes after two minutes.

The appended ERROR numbers are 19 ROOM_PASSWORD, 20 POLICY_CHANGED, 21
FILTERED, 22 SECURE_ONLY and 23 RESERVATION_EXPIRED. A blocked user gets the
ordinary unavailable response. The port returns Medius InvalidPassword (-978)
and maps refusals through the native join context used by `func_L39_006D34D8`.
Full, started and filtered set net+0x634 to 1, 4 and 3 and select messages
0x32, 0x31 and 0x33 respectively. Wrong passwords use 0x0A. Rate and transport
errors use 1. Other unavailable joins use 0x28.

Operation bits 0 through 8 select kick, text mute, voice mute, key ban, device
ban, network ban, report, delegate and revoke. The mask describes the current
viewer. Both the region and administration service recheck authority. Local
host blocks and invitations to the next game's allow list use the public keys.

EVIDENCE precedes the corresponding CHAT2. A report carries a u8 count up to
20 and that many (i64 id, 32 digest bytes) pairs for displayed messages from
the target. The digest is SHA-256 of the ASCII standard Base64 of the canonical
outgoing CHAT2 bytes, including packet id and excluding TCP length. Filtering
and localization happen afterward. The region matches the recipient, sender,
id and digest against a two-minute ledger. JOINED, HOST_CHANGED and STATE events
encode the PARTY opcode, session i32 and slot, epoch or phase i32. These records may fill
remaining space for up to 60 seconds. The ledger and submitted evidence each
have a 10 KiB budget per recipient. Submitted evidence is a limited exception
to ordinary chat privacy and expires after 90 days. Audit records last 365 days.
No voice sample is submitted.

## Text chat and player cards

HELLO client bit 64 requests this extension. A game server that accepts it appends one byte
at the end of the UDP offer, after the resume token and any requested discovery policy
string, with bit 0 set. A missing byte or clear bit means legacy
party CHAT only. The hub does not participate. The first CARD after login subscribes the
connection. A client without this extension never receives packets 17 through 19.

All integers below are big endian. A string has a two-byte byte count followed by strict UTF-8
(0xffff for empty). Every message and roster occupies one TCP frame.

| Id | Name | Direction | Body |
|---|---|---|---|
| 17 | CHAT2 | client to server | channel u8, format u8, message id u32, body to end |
| 17 | CHAT2 | server to client | sender session u32 followed by the same fields |
| 18 | CARD | client to server | fields below, then visibility u8 (0 hidden, 1 visible) |
| 18 | CARD | server to client | session u32, public card |
| 19 | ROSTER | server to client | host session u32 (0 lobby), member count u8, members, seat count u8, seats |

Channels are lobby 0, party 1 and team 2. Only non-party sessions share a lobby, up to 32 on
the same server across discs. Party and team delivery includes the sender. Team delivery
requires all local players on a console to have the same validated team. Incomplete, mixed
or individual teams get no team messages. There is no fallback to a wider audience.

Format 0 is 1 to 128 UTF-8 bytes, without a length prefix, control codes or line breaks. Format 1
is one byte. IDs 0 to 7 mean Good game, Help!, Attacking the base, Defend the base, Thanks,
Sorry, Follow me and On my way, shown in English. The port's newer presets (Good luck, have fun;
Ready; One more?; I have the flag!; They have our flag!; Take the nodes; Nice shot!; Get in!)
travel as format 0 with exactly that text. A server lets a new key that may only send quick
messages send these exact lines too. A server older than this list refuses them from such a key,
and the player sees "Finish a few games to type. Quick chat works." An older port shows them as
ordinary text, and drops them in quick chat only mode. Message ids are nonzero and scoped to the
sending session. Zero denotes a legacy CHAT translated to a party line. Party text alone also
translates back to packet 2 for older recipients. Both encodings share a bucket of five sends and
one refill per second. The server neither stores history nor logs message bodies.

A line the sender may not send goes nowhere. The server then answers the sender alone with
CHAT2 channel 3: its own session, channel 3, reason u8 (0 muted, 1 quick messages only until
the key has enough finished games), the line's id and no body. The port prints the reason as a
gold line, at most once per reason in five seconds. Older ports drop channel 3.

Card fields in order are platform u8 (Windows 0, Linux 1, macOS 2, Android 3, other 4),
other-platform string (1 to 16 printable ASCII bytes for other, empty otherwise), input u8
(Xbox 0, PlayStation 1, Switch 2, other pad 3, keyboard and mouse 4, touch 5), version
and build strings (1 to 32 printable ASCII bytes each), official u8 (0 or 1), mod-state
string (up to 512 UTF-8 bytes) and visibility u8 (0 or 1). The server accepts only
`none`. A different declaration gets ERROR 17 (MODS) before any card publication,
even if the card is hidden. These fields are self-reported. Send changes only,
at least two seconds apart. A public card is one byte (0 unavailable, 1 hidden, 2 visible)
followed by the card fields only for 2. The server retains the full declaration for policy.

Each member is session u32, roster name string, account u64 (0 guest), DME client u8
(255 lobby), public card. Each seat is session u32, local ordinal u8, game slot u8, team
u8 (255 unassigned or individual). The server derives seats from accepted host settings
including the paired wide extension, in ascending slot order within a console. A full
snapshot replaces the previous one on membership, host or seat changes. The receiver
derives system events from these changes. No player packet can supply a system line,
sender name or team assignment.

### Medius chat bridge

The city keyboard waits inside `func_L39_006DD608`. The port queues a local 1/0x99 for
1/0x98 (0x6C bytes, 64-byte text at +0x2C). A failed check returns -0x3C7. A valid line
survives cleaning unchanged, fits the field including NUL and has 1 to 62 characters.
On the city keyboard this also checks for repeats and available burst credit before
the game can echo a line. Only a send spends credit. Other name checks are independent.
The queue reserves space for a blocking answer. It admits a chat notice only while fewer
than 16 entries are pending. Each dispatch removes the entry before invoking guest code.

Only 1/0x3B (0x70 bytes) with type 0 at +0x28 and target -1 at +0x2C can forward
the text at +0x30. The port generates 1/0x3C (0x80 bytes) from the validated roster
with game account at +0x18, name at +0x1C, type **0** at +0x3C and text at +0x40.
The keyboard echoes locally. Type 1 is reserved for the game's control path.
In particular N and R can change lobby state in `func_L39_0067F210`.

Receivers remove control and format codes, bidi controls, invisible characters and
accents beyond two per base. They optionally mask whole words in text and names.
The overlay keeps Unicode, while the game receives up to 62 display characters
with Latin letters folded and unsupported glyphs mapped to `?`. The client allows
a burst of three, regains one send per 1.5 seconds and suppresses repeats for ten seconds.

## Secure UDP and party voice

See [Voice chat](../../../../docs/port/MP_VOICE.md) for controls, audio and permissions.

The game connection can set HELLO bit 7 (128) and append **one big-endian u32 after the
mod-state string**. Bit 0 requests secure datagrams, bit 1 requests voice, bit 2
requests [RAC3 movement](#rac3-movement-over-secure-udp), bit 3 requests
[reliable team pings](#reliable-team-pings), bit 4 requests
[signed results](#signed-rac3-results) and bit 5 requests
[room policy and moderation](#room-policy-and-moderation). Bit 10 requests
[fair play observations](#fair-play-observations). The hub needs none of
these extensions. Old game servers can stop at the mod declaration.
The room policy bits share the final chat byte. Absence of the following
TLS packet means no secure UDP. An ordinary UDP token never authorizes voice.

| ID | Server to game over authenticated TLS | Body, big-endian |
|---|---|---|
| 20 | SECURE_UDP after LOGGED_IN | version u8 = 1, negotiated bits u32, session u32, UDP port u32, generation u32, 32 client-to-server key bytes, 32 server-to-client key bytes |
| 21 | VOICE_ROSTER following ROSTER or a phase change | revision u32, mode u8 (0 staging, 1 individual, 2 team), count u8, then count pairs of session u32 and eligibility u8 (0 or 1) |

Voice also requires chat, a card and party membership. Only parties receive voice rosters.
Missing sessions have no voice. Compare both rosters by session. Discard old revisions at
both ends, including queued speech. Staging is party-wide. Individual matches require all
local seats. In team matches all locals must be assigned to the same known team. The first
local represents the shared microphone. No enemy proximity audio is sent.

Keys are fresh independent random values on each authenticated connection including a
resume. The 22-byte header below is the associated data for ChaCha20-Poly1305. All fields
are big-endian. Ciphertext follows it and ends with the 16-byte tag.

| Offset | Field |
|---|---|
| 0 | magic u32 0xd5524143 |
| 4 | version u8 = 1, kind u8 |
| 6 | receiving session on downlink or sending session on uplink, u32 |
| 10 | generation u32 |
| 14 | sequence u64, 1 through 2^63 − 1 |

The nonce is kind as u32 followed by the sequence as u64. Each direction and kind has
its own counter and 64-packet replay window. Commit a sequence only after authentication.
Keep counters across device changes, party changes, rebinds and voice off/on. Stop at
exhaustion. Only a fresh key starts a new counter. The relay authenticates, checks the
audience and encrypts separately for each listener. The server can hear the stream in
principle. It neither decodes nor records it.

| Kind | Uplink plaintext | Downlink plaintext |
|---|---|---|
| 0 BIND | listen u8 (0 off, 1 on) | acknowledged uplink sequence u64 |
| 1 VOICE | revision u32, source frame u32, 1-350 Opus bytes | server-stamped source session u32, then the uplink body |
| 2 RELAY_STATE | movement or probe | stamped movement or probe reply |
| 3 STATUS | unused | code u8, 1 waiting or 2 server-muted |

Only a strictly newer authenticated bind moves the endpoint. Bind to the TLS peer address
at the offered port and renew every two seconds. Listening expires after six seconds.
Audio requires a recent acknowledgement and never uses TCP. The datagram ceiling is
1200 bytes, with a voice limit of 400 including the stamped source and tag. Allow at most
30 voice frames per sliding second per sender. Four speakers share a party. A slot expires
after 400 ms of quiet. A fifth speaker waits unless the longest uninterrupted turn reached
ten seconds, then takes that slot (lowest index breaks ties, at most one takeover per second).

## RAC3 movement over secure UDP

The game requests extension mask 1791 including observation bit 1024. The low three bits retain their mask 7 meanings. Packet 20 must grant both secure datagrams and
movement (mask 5) on the authenticated game connection. Movement works with voice
off and without a chat subscription. Without this negotiation use the ordinary TCP
RELAY (7), accepting both the original kind 1 and typed kind 10. The old token-based
STATE and DATA follow host routing and never carry this peer stream.

| Carrier | Direction | Body in network order, excluding the packet ID or secure envelope |
|---|---|---|
| TLS 23 STATE_GENERATION | server to game | party generation u32 |
| TLS 22 RELAY_STATE or secure kind 2 | either | party generation u32, source sequence u32, destination or source session u32, typed relay bytes |
| Secure kind 2, exactly 8 bytes | game to server | probe serial u32, last server challenge u32 (initially zero) |
| Secure kind 2, exactly 8 bytes | server to game | echoed probe serial u32, new nonzero challenge u32 |

**Eligibility.** Only a validated `10, flags, 2, 9` prefix (four u8 values) and the
game's unmodified little-endian compressed pad qualify. Accept only flags 0 and
0x80. The 1200-byte datagram includes a 22-byte header, a 16-byte tag and the
12-byte movement prefix, leaving 1150 bytes for the typed relay. Do not fragment
UDP. Unknown formats, other channels, forced reliability and oversized sends stay
on the ordinary TCP path, subject to its normal validation and limits.

**Authority.** The server verifies the binding on UDP. Both carriers share the
sender's rate budgets, active RAC3 party, generation, target, map, payload and
local-seat checks. Only accepted samples advance the source window. Target zero
reaches all other admitted members. A session ID selects that peer even when
neither peer hosts. The server replaces the target with the authenticated sender's
session and protects each downlink separately. A client without the extension
receives TCP 7, typed if it advertised RELAY_KINDS and kind 1 otherwise.
With the extension the sender also preserves flags on ordinary TCP 7 sends that
fit the typed format. The server strips them for legacy recipients only after
classifying the frame so forced-reliable movement stays reliable in the outbox.

**Health.** The network worker renews BIND every two seconds, including during
loads. The client checks the authenticated acknowledgement against its latest
BIND sequence within two seconds. A binding expires after six seconds. While bound,
send a probe every 500 ms. On a round trip of 400 ms or more, or after two probes
without a reply, wait up to 1000 ms for the reply before the next one, so a slow link
keeps UDP. A reply to the current probe within 1000 ms permits
uplink UDP for two seconds from probe transmission. The server requires its
single-use challenge back from the same endpoint within two seconds and times
downlink eligibility from the challenge's issue. An endpoint change clears that
proof. Renewal of BIND alone cannot sustain movement. A failed local write or
expired proof selects TCP 22 on that leg. The other leg and every other recipient
make independent decisions. Keep probing to recover. No switch affects audio
reliability or moves reliable game events to UDP.

**Ordering.** TLS announces a nonzero generation at match start and rotates it on
membership changes, migration or a session returning. Zero disables movement
relays in staging. This generation is separate from the connection key generation.
A send with no recipient succeeds without advancing the movement window.
The sender increments one wrapping u32 across both seats and transports, including
zero on wrap. Both server and receiver filter by generation and source session
with a 64-sequence window and require forward progress per local seat, using
modulo-32-bit subtraction with a strict half-range limit. A delayed sample for
seat 1 may follow seat 0 without replacing newer input for either. The game's
own byte sequence and the secure envelope's per-kind counters are independent.

The game drains both paths through the usual relay queue and sender checks.
A new generation invalidates old queued movement, unless [repeats](#repeated-movement)
are on. The UDP reader retains at most
256 samples for less than 500 ms during stalls. State cannot consume or cancel a
wide companion. Between a host's two reliable halves, skip delayed host movement
for older receivers that cannot distinguish it from the next TCP 7 record.

<a id="repeated-movement"></a>
### Repeated movement

A movement packet is a piece of the pad's history, so a lost one makes the player jump on the other
consoles. With bit 32768 granted in packet 20, both sides send movement over UDP in bundles that
repeat each packet until it is confirmed (`host/mp_repeat.c`). A bundle is a secure kind 2 body that
starts with a zero, which is never a generation:

| Field | Type |
|---|---|
| zero | u32 |
| number of acks, 0 to 24 | u8 |
| each ack: source session, generation, sequence | u32, u32, u32 |
| each packet, oldest first, at least one: length, then the movement body above | u16, bytes |

A body is at most 1162 bytes. A malformed bundle is dropped whole.

- **Acks.** An ack covers that packet and all before it from that source. The game names the
  source session and acks each one it heard in the last second. The server's only ack has source 0,
  for the game's own movement.
- **Repeats.** A new packet carries the unconfirmed ones with it: up to 32, no older than 500 ms.
- **Generations.** A join, leave or new host loses no movement: packets of the same match's older
  generation count until their source sends a newer one. The number of a new generation comes over TCP, so a
  packet of it can be here first. It counts too, if its source was heard in the last 3 seconds.
- **TCP.** When the UDP path is lost, the unconfirmed packets go once over TCP 22, in order. When
  it is back, the next bundle has those still unconfirmed, as it may overtake them. Probes notice a
  lost path only after 2 seconds, so TCP takes the packets too when no newer ack came for 250 ms.
- **Backlog.** The game keeps up to 32 packets and parts a player for a busy inbox, not only the newest.
- **Held units.** Movement and player events pass a unit message that waits for its create.

**Events.** Copies of some reliable events travel in the bundles too, so a lost TCP segment does not
hold them up: channels 0, 1, 3, 14 and 15, and hit claims. The event itself goes over TCP as ever.
The game takes the first of the two and drops the other (`event_done` in `mp_dme.c`). An event of channel 0 or 3 that
comes over TCP after the copy of a newer one for the same player or vehicle is dropped too. A copy never goes over
TCP 22 and never to a game without repeats.
A copy on channel 1 that waits in the game outlives its generation and the connection, as its event is dropped. The copy of a moment does not.

**Parts.** A movement packet has four ticks of input, so its first tick is already late when the
packet is full. So the ticks go out as they come: parts with the first one, two and three, then the
whole packet. A part is a sample of its own with the same layout and number (byte 0x16 of the
message). In byte 0x17 its bits 0x0C are 0x08, and the top bits tell the ticks: 0x40 one, 0x80 or
0xC0 three, else two. A newer sample of the same number and player replaces a part that waits for
its ack, unless the part has a full state (bit 0x01), which no other has.

A part with one or three ticks and no full state is spare: it only saves a tick of waiting. It goes
only while one way, UDP or TCP, carries the movement, in rooms for up to 8, and not while the line
is crowded: acks that take 60 ms more than the best one for 150 ms stop them for a minute, then four
times as long, up to 10 minutes. Meanwhile packets older than 160 ms are not repeated, and the state
goes with the part of two ticks. The server decides the same for each recipient. It sends parts only
to games with repeats, and counts them as movement in fair play and reports.

The game queues a part at once and adds the other ticks later (`host/mp_playback.c`). It takes the
bits that tell the ticks away before the game reads the packet, as they mean buttons there. The state
that ends every fifth packet goes with the next packet's first part, because it fits that place.

**Hit claims.** Channel 13 is the port's own. The shooter's game tells the target's game what it hit
with a bullet, the shotgun, the lava gun or the wrench. It is sent to the target's session alone.

| Offset | Type | Field |
|---|---|---|
| 0, 1 | u8, u8 | target's slot, shooter's slot |
| 2 | u8 | weapon: 1 bullet, 2 shotgun, 7 lava, 10 wrench |
| 3 | u8 | bits: 1 it pushes, 2 it hit the vehicle the target rides in |
| 4 | u8, u8, u16 | the game's kind of damage |
| 8 | u32 | the shooter's own count |
| 12 | u32 | damage flags, only those of these weapons |
| 16, 20 | f32, f32 | damage, power. At most 3, 15, 10 and 9 for the four weapons |
| 24 | f32 x 4 | push |
| 40 | f32 x 3 | where the shooter saw the target |

The target's game (`host/mp_hits.c`) looks for the place in the last second of its own movement. A claim
no older than 450 ms does its damage through the game's own queue, so shields, teams and the time after a
hit count as always. From then on the target's game leaves that shooter's direct hits to the claims. After a
later claim it decides itself again, until five claims in a row come in time. A hit that both the claim and the
target's own copy of the shot tell of counts once. Explosions, rockets and mines stay with the target.

The lava gun and the wrench hit on every frame but claim 20 times a second, and a swing at a player once. On a vehicle a claim has the damage of all
frames since the last one, up to eight. The target's game drops claims that come faster than the weapon shoots.

<a id="sent-again"></a>
**Sent again after a broken connection.** TCP loses what was on its way when it breaks, and a unit
created then would stay unseen for the whole match. So with `EXT_STATE_REPEAT` both ends count the
`PACKET_RELAY` frames of the session. `PARTY_RESUME` ends with the count the game received. The
server's new `PACKET_UDP` has the server's count after the policy string. Each end sends the later
frames again, oldest first, and those it made while the connection was away (`host/mp_replay.c`). Movement, shots
and other events of a moment (channels 0, 3, 9, 13, 14, 15 and 19) are not sent again. Each end
keeps at most 128 KB, and the server 120 seconds.
A frame of a player who is away now is older than that player's own break, so it counts, except those of a moment.
Nothing of a late joiner counts. Frames of a player who left meanwhile are dropped.

### Late joins

A player can join a match that already runs, in every mode. The host can turn it off with a rule of
CREATE GAME (`MP_FILTER_LATE`). The match is open from 3 seconds after its start until a minute
before its end (`host/mp_late.c`).

1. The host's [PARTY STATE](#rac3-packet-and-capability-table) says the match takes players. The
   server lists it as open for clients with `EXT_LATE_JOIN`.
2. The newcomer joins the party and sends the game's own join request. The host runs the game's own
   handler, which refuses everybody in a started match, so the host hides the start from it for
   that one call.
3. The host picks the team: the one with fewer players, then the one that is behind, then the one
   the player asked for. In Deathmatch without teams each player has their own.
4. The newcomer loads the map as at any start. On a custom map it first gets the file.
5. It asks for the match with `RELAY_WORLD_REQUEST`. The host answers with `RELAY_WORLD` parts of at
   most 1024 bytes. It asks again when an answer is not whole after 3 seconds. It asks a second time
   in any case, for what changed while the first answer was on its way.

The match is a list of records: u8 type, u16 length, then the fields (`host/mp_world.c`). A reader
skips a type it does not know, so a new one goes at the end.

| Type | What | Fields |
|---|---|---|
| 1 | an object of the map | who decides about it, its state, and for a node its owner, for a flag its carrier and place, for a pickup its item |
| 2 | a vehicle | its place, health and riders |
| 3 | a room packet about an AI unit | as its sender made it, so the newcomer makes the same unit |
| 4 | an AI unit | its place, health and state |
| 5 | one player's score | |
| 6 | the match | the clock and the captures of each team |

The newcomer changes its own game with the game's own events where there is one, so sounds, lights
and the radar follow. Until the match is here it keeps its world still.

### Playback of remote players

The game keeps a fixed small buffer for each remote player: empty means a stop, full means lost input.
`host/mp_playback.c` runs the game's own queue at a pace of its own (`host/mp_timeline.c`).

- **Delay.** It grows by one or two ticks when data comes late twice within two seconds, by 50 ms at most.
  The rest of a gap is guessed. It shrinks as soon as some of it was not needed for half a second,
  and after three calm seconds the last spare tick goes too.
- **Slower.** For one frame the packet is hidden from the game, and the last buttons are read again.
- **Faster.** Two ticks run in one frame. Ticks 0 and 2 of a packet are always played, as the game reads the
  position and the state in them.
- **No data.** The last buttons stay held. After 4 ticks the player slows down to a walk, and after two seconds
  it stands. So a turn that is not known yet takes it less far off.
- **Place.** The game moves a player on foot by at most 0.15 units a tick to where the owner is. A player
  who is further off now gets there within one packet.
- **State changes.** One whose packet was played already counts at once.
- **Wrong jumps.** The game never corrects the height of a player in the air. A player who stands on the
  owner's screen but is more than a unit higher here for two packets goes to the owner's place.
- **The place that is sent.** A packet's place belongs to five ticks before its last buttons, as the game
  delays the local player's buttons. The port has no such delay, so the place would be five
  ticks too new and the player would stop at each corner on the other screens. The packet gets the place of
  five ticks ago.

### The player's own shots

A shot is stamped 83 ms ahead for the other consoles. On the shooter's own console it starts at once.
The others start it 50 ms before its stamp, or when it arrives, so it leaves the shooter's body where it is seen.

### Vehicles and turrets

- A driven vehicle that leaves the path the others guess for it sends again after 34 ms, not 67.
- Every game counts the hits on a node turret, not only the one in charge of it. So the turret keeps its
  damage when another game takes charge. Only the game in charge destroys it.

The log counts movement packets received, repaired, lost and doubled when a match ends.

### RAC3 send and receive audit

The [channel table](#l5) records retail transport eligibility. The following
decisions apply to this port, checked against rac3-decomp c022e47.

- **Send flags.** `mp_core/dme/api.c` passes the signed byte through
  `func_0014CDD0` to `func_0014CB98` in `14BDB0.c`. At 511 bytes and above the
  game forces reliable fragments with `kind | 0x50`. The port sends the complete
  message on TCP. Both `0014C950` and `0014CAB8` pass the original low byte into
  `mp_net_dme_send_one` and `dme_relay`. In `16AC10.c`, `func_0016ACE0` tests
  `!(flags & 0x50)` before selecting an active alternate endpoint in mode 1.
  Bit 7 alone permits it. The retail fallback at net+0x7D4 sets bit 6, making
  0x80 into 0xC0. It overrides a healthy path on both discs.
- **9, allow validated movement.** In `levels/shared/L39_0065D0A0.c`,
  `func_L39_0065F4B8` sends on `D_L39_002405CC` with net+0x7D4 OR 0x80.
  Four successful captures yield a compressed sample history from `0066EE90`,
  with a 17-byte extension every fifth packet. `func_L39_00677740` in
  `L39_006774F0.c` resolves the authenticated source and local ordinal (bit 25
  of payload word +0x14). `0066F260` decodes the history. In `mp_core/net/player_state.c`,
  `func_0019AF90` queues up to 16 samples and rejects repeats and the preceding
  99 byte sequences across wrap. `0019B478` catches up after gaps. A newer
  sample can advance this stream without replaying every intervening sample.
  The transport's longer counter also prevents very late TCP samples from
  looking new after the game's byte wraps.
- **0, keep TCP.** `0064EA40` sends state changes to `006775E8`. Existing
  per-slot coalescing supplies no proof that losing a command is safe.
- **1, keep TCP.** `006776D8` applies damage. An alternate-eligible call site
  does not establish that a later message repeats the damage.
- **2, keep TCP.** `0054C7E8` and `0054B4B8` trigger level-specific actions.
  The handlers have no demonstrated recovery from a missing trigger.
- **3, keep TCP.** `006670C0` sends vehicle updates with 0x10 to `00677B40`.
- **14, keep TCP.** `00677A20` runs the weapon with the sender's time. A later
  shot represents a different event.
- **15, keep TCP.** `00677BB8` applies an impulse. Losing one changes the sum.

Only channel 9 is cleared for UDP alone. [Copies](#repeated-movement) of channels 0, 1, 3, 14 and 15 may
travel beside it. A full loss and reordering audit of every
map would be needed before expanding this list. Kills, match commands and
scores, all unit messages including creation and destruction, player spawns,
joins, slots, objects and wide companions stay ordered on TCP.

### Comparing the two paths

Use `OPENRAC_RAC3_NET_LOG=1` and server verbose logs. Join `state send`, server
`Relay state`, `state recv` and game `movement` by generation, source session
and source sequence. Split by recipient and local ordinal. The `game` byte is
the game's `sequence` at dispatch. Count `fresh=0`, `state inbox`, `drop` by
reason, and per-channel sent, received and dispatched totals separately. Count
`Relay probe` echoes across loads, binds, confirmations, generation changes and
the time of the first TCP and recovered UDP delivery on each leg.

Run the same continuously moving trace twice with Linux netem 2% loss and 50 ms
delay on the same link and direction. Record the seed, placement, regions and
builds. Block UDP before login for the TCP run and verify TCP in both logs.
Measure per-seat intervals between consecutive fresh remote movement dispatches
while sending, including stalls at either end of the active interval. Also
measure rendered position stalls while that player is moving. Report sample
counts, p50, p95, p99 and maximum in milliseconds for each run, separating
intentional stops and level loads. Compare ordered event counts, surviving
object and unit IDs, all score slots, winner and match result on every screen.

## Reliable team pings

The game sets `EXT_PING` (8) in the existing extended HELLO word. It needs the chat
roster and a card, including a hidden card. Turning off chat display, the microphone
or UDP leaves pings available. Legacy clients omit the bit. The server sends them
no packet 24. A legacy server never acknowledges the bit, so the client never sends
packet 24 there. Packet 20 and the UDP movement generation have no part in pings.

Packet 24 uses the reliable game TCP stream. Sizes exclude framing and the packet ID.
All multibyte fields use network byte order.

| Direction | Bytes | Fields |
|---|---:|---|
| Server to game | 5 | Generation u32, settings level u8 |
| Game to server | 12 | Generation u32, marker ID u8, flags u8, x, y and z as three u16 |
| Server to team, including sender | 16 | Authenticated session u32 followed by the accepted 12-byte record |

A nonzero generation acknowledges support for this match. Zero disables markers during
staging, on missing settings or in individual deathmatch. A changed match, roster,
team, host or map retires the old generation. An unchanged announcement is idempotent.
A recipient must have every local seat on one known team. A mixed split pair can
neither send nor see team markers. Both sides check seats against ROSTER. The server
also checks current party membership. It accepts no client-supplied sender or team.

The ID is nonzero within a generation and sending seat. Flags bits 0-1 mean Go (0),
Enemy (1), Help (2) or Item (3). Bit 2 cancels. The remaining bits encode the
zero-based local player. Coordinates are in 1/32 world units, inclusive range
0-32768. A miss sends nothing. The server rejects other lengths, out-of-range
coordinates and invalid seats. It broadcasts the original marker when cancelling.
An add within one world unit of an existing marker from that seat becomes a cancel
even if the first echo has yet to arrive. A client waits for the echo before drawing.

Each seat can have three live markers. Adds are at least one second apart, including
across cancellation. A marker expires at six seconds. The server prunes expired
entries before evaluating a request. Each client times its display from receipt.
A local ping mute discards that sender's markers immediately and filters new ones.
It leaves voice and text unchanged. See [the HUD and controls](../../../../docs/port/TEAM_PINGS.md).

## Signed RAC3 results

Packet 25 (`RESULTS`) runs on the authenticated TCP links. The HELLO extension
word uses bit 4 (`EXT_RESULTS = 16`). Older clients can omit the word or this bit.
Older servers can ignore it. Reports require a server-issued START. A hub appends
the optional schema byte 1 to `HUB REGISTERED` after the listing id to invite
uploads. A game server waits for this byte before draining its hub queue.
Both forms of REGISTERED remain valid. The original room relay and the layouts
of `STATS` and `HUB RESULT` are unchanged.

All multi-byte fields below are big-endian. Each packet starts with id 25 and an
opcode byte. UUIDs occupy 16 bytes in network order. The fields in this table
follow the opcode, without padding.

| Opcode | Direction | Payload in order |
|---|---|---|
| 0 START | game server → member | match UUID, party host epoch i32, host session i32, width u8, last accepted sequence i32 |
| 1 CHECKPOINT | host → game server | match UUID, epoch i32, sequence i32, observation |
| 2 FINAL | host → game server | same layout as CHECKPOINT |
| 3 SIGNED_RESULT | game server → players or hub, player → hub | complete signed envelope, at most 2048 bytes |
| 4 ACK | player or hub → sender | receipt u8, exact trailing signature of the delivered envelope (64 bytes) |
| 5 INDEX | hub or game server → client | schema u8 (1), verified ladder reads available |

An observation holds width u8, reason u8, objective winner i32, blue and red
captures u16 each, then exactly one score per game slot in ascending order.
A score is kills, deaths and suicides as three u16 values followed by three
mode-specific u8 values. Width is at least eight, including empty slots.
The host increments the sequence within its epoch. It samples live mode tables
every 10 seconds after heroes load. A checkpoint uses reason 0, winner −1 and
zero captures.

For FINAL, `func_L39_00670C50` broadcasts reliable channel 5 command 0x82.
In the 0x68-byte little-endian payload after class 2 and channel 5, reason
is at +0, command at +0x0c, captures at +0x0e and +0x10, and winner at +0x1c.
The eight kill/death pairs begin at +0x20, suicides at +0x40 and the other
columns at +0x50, +0x58 and +0x60. The wide companion precedes the broadcast
and has the same five arrays for slots 8 and up. The host sends FINAL after
the pair. The game server compares the entire observation with the accepted
broadcast before using it. The report contains no player identities.

### SIGNED_RESULT schema 1

The Ed25519 signature covers the concatenation below, in order. Fixed ASCII
and raw bytes have no length prefix. Only the domain ends in a zero byte.

1. ASCII `OpenRAC/SIGNED_RESULT`, zero byte, schema u8 (1), match UUID v4,
   raw 32-byte server identity public key, ASCII `rac3-60-1`.
2. Map u8, mode u8 (0 siege, 1 capture the flag, 2 deathmatch), settings
   rule word i32, individual deathmatch u8 (0 or 1), frag or capture limit
   u8, start and end i64 (Unix milliseconds).
3. Host count u8, then each host epoch i32 and console index u8 in election order.
4. End reason u8 (0 partial, 1 through 5 retail final), blue and red captures
   u16 each, winning side i8 (−1 draw or partial), starting player count u8.
5. For each starting slot in strictly increasing order, slot u8, console index
   u8, local ordinal u8, team i8 (−1 individual), account i64, raw 32-byte
   public account root, played milliseconds i32, participation u8 and score.
   Participation is 0 present, 1 left, 2 kicked or 3 away. A guest or second
   local player has account zero and an all-zero root. Individual winners use
   game slots. Neither the console index nor the slot is a session id.
6. Append the 64-byte signature. No display names, device credentials, session
   secrets, addresses, career data or arbitrary relay bytes are included.

A player acknowledges after saving the exact bytes under the card directory
as `results/<SHA-256 of envelope>.signed`. A logged-in participant can submit
the same bytes to the hub, which performs the same checks as for a server
upload. The port forwards a copy when the hub has announced INDEX. Receipt
values are 0 stored, 1 duplicate, 2 rejected, 3 conflict, 4 deleted and
5 untrusted. A receipt only applies to the signature and destination it names.

### Medius reads

The hub is the default index. A direct or catalog connection can read the
game server's local index. Without INDEX, legacy hub reads and writes still
work. With INDEX the port ignores client ladder writes and bypasses the last
written row. `func_00196E38` receives the requested id at +0x1c and 100 i32
values at +0x20. Columns 0 through 8 hold points, completed games, wins,
kills, deaths, suicides, kills minus suicides, partials and played seconds.
Other columns are zero. Page entries use +0x1c position, +0x20 sorted value,
+0x24 account, +0x28 name and +0x1d4 EndOfList, including an empty last
entry for a missing or timed-out page. Position replies contain position
and total at +0x1c and +0x20. The port gives up at 4500 ms before the game's
5000 ms wait. Career bytes stay cosmetic and never enter the index.

### Quick Match preference

HELLO extension 8192 and game offer bit 128 negotiate LIST2 flag 32
("suits you"). For a key under a day old or with trust below 50, the
server marks similar hosts. Other viewers can take any eligible game.
Only Quick Match prefers the marked rows. It refreshes every two seconds
and uses the best available fallback after eight seconds. Older servers
keep the immediate selection. Scores and account age stay on the server.

## Custom maps

A server can offer maps that players made ([the file](../../../../docs/port/MULTIPLAYER_MAPS.md)).
Its option `CUSTOM_MAPS` is off by default. Then it sends nothing of this section, and every byte is
as before. The game asks with HELLO extension 65536 on the game link, and stays silent on packet 32
until the server's OFFER. An older server never sends one.

Packet 32 starts with an opcode u8. Numbers are big endian. *Map number* is a u16 the server gives a
file while it runs, from 1 up; 0 means a map of the disc.

| Opcode | Way | Body |
|---:|---|---|
| 0 OFFER | S→C | ticket 16 bytes, count u8, then each map: number u16, SHA-256 32 bytes, size u32, base map u8 (40 to 49), name string, maker string |
| 1 ROOM_MAP | C→S, S→C | C→S: number u16. S→C: party id s32, number u16 |
| 2 PROGRESS | C→S | number u16, state u8 |
| 3 MEMBER | S→C | session s32, state u8 |
| 4 GET | C→S | ticket 16 bytes, SHA-256 32 bytes, offset u32 |
| 5 DATA | S→C | offset u32, then 1 to 32,768 bytes to the end of the frame |
| 6 REFUSED | S→C | reason u8: 1 ticket, 2 no such map, 3 busy, 4 too fast |

*State*: 0 to 100 is the percent downloaded, 200 has the map, 201 failed. 100 is not yet 200: the
game still checks the file.

**The offer.** It comes after a login on the game link, and again when the maps folder changes. It
replaces the one before. It holds 64 maps at most, and always the map of the player's room. The
ticket is random, belongs to this session and ends with it.

**A room's map.** The host sends ROOM_MAP after CREATED and before the first settings with that map. The
server takes it from the host only, before START, with a number it offers. It refuses it when a member
has no extension 65536. Then it tells every member. A joiner and a returning player get ROOM_MAP right
after the party INFO, also with number 0. The room stays on the map for its whole life, PLAY AGAIN
included. The settings object and the advert carry the base map, as for any game. The server drops
settings with another map number.

**Who can join.** A game without the extension gets error INCOMPATIBLE. Quick Match on the server passes
these rooms by. LIST2 rows end with one more u16, the room's map number, on links that got an OFFER.

**Download.** The game opens a second TLS connection to the same address, expects the same key and
sends GET as its first and only frame. The answer is DATA frames in order from the offset to the end
of the file, and then the server closes. REFUSED closes too; the game waits and asks again after 3 (busy) and
4. The game checks the SHA-256 of the whole file before it opens it.

**START.** The game sends PROGRESS at most once a second and when the state changes. The server passes it on as
MEMBER to the others, and tells a joiner the state of each member. A player without the map cannot press
READY, and the host's START waits until every member's state is 200, the host's own too. The map's
SHA-256 is part of the [data check](#game-data-check).

**Results.** A match on a custom map is not ranked and gets no fair play flags.
