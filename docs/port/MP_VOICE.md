# Voice chat in multiplayer

Voice starts off. After signing in, open **Multiplayer → Voice** and turn on **Voice chat**.
The room shows a speaker beside each active name. In a match, the
[talking list](MATCH_OVERLAYS.md) shows a level bar for each active speaker.
A crossed speaker marks a local mute and a crossed mic shows unavailable input. If the server has no secure voice or UDP is blocked, you can still
use [text chat](MULTIPLAYER_LOBBY.md). Audio never falls back to TCP.

## Setting up a microphone

* Choose a microphone, then use **Test microphone locally** with headphones. The meter
  shows input after mic volume. Testing plays only to you. Closing the menu ends the test.
* **Voice detection** opens when the level reaches the detection threshold. A short hold
  keeps the ends of words. For **Push to talk**, hold **B** or the selected pad button
  (initially Mic / Misc 1). **Controls** also offers D-pad down for pads without extra
  buttons and lets you change the keyboard shortcut. D-pad down works alone in plain play,
  and the game does not get the d-pad then. With the weapon quick select open, while
  choosing where to respawn, in the pause menu, on the start and end screens and in the
  lobby, hold **Select** with it ([Match overlays](MATCH_OVERLAYS.md#during-a-match)). On
  maps, touch players can hold the mic button with a free finger. Staging shows speakers
  in the player rows. Releasing the button, opening a lobby popup or losing focus stops
  push-to-talk. The input stays warm for 30 seconds after the last press.
* **Mute me** closes capture. Listening still works. Use each player row to mute voice
  independently of chat or adjust that player's volume from 0 to 200 percent.
  Identified players keep their settings by account. A linked profile supplies
  its saved voice preferences when available. Guest settings last one connection.
* **Game audio** mixes voices with the game. Pick another output to send voices there
  separately. If that device disappears, reselect it or choose Game audio. The game
  retries unavailable devices. **Mono voice** centres both ears. Turn off **3D sound**
  to remove distance changes too. **Data saver** uses longer frames at half the bitrate.
* Android and macOS request access on first use of the microphone. Denial, a missing
  microphone and a second game window on the same desktop allow listening only. To
  enable input later, allow microphone access in system settings. On Windows check
  **Privacy & security > Microphone > Let desktop apps access your microphone**.
  Android closes input while paused. With AAudio it prefers the built-in mic so Bluetooth
  headphones can stay in stereo. Headsets and hardware echo cancellation vary by device.

## Who can hear you

| Where you are | Who hears the microphone | Placement |
|---|---|---|
| City with lobby voice admission | Lobby audience assigned by the server, push to talk only | Centre |
| Outside a voice audience or awaiting admission | Nobody | Silent |
| Staging room | Members of the same party | Centre |
| Individual deathmatch | Other eligible sessions in the match | Camera to the speaker's first character |
| Team match, including team deathmatch | Only the same validated team | Centre |

Each console shares one microphone and one listening channel. In a match every local seat
must be assigned. In team games all seats must also have one known team in common. There
is no enemy proximity channel because the server cannot establish distance independently.
The staging room is shared even when players have chosen teams. In a match the spectator
camera also works. Menus, loading, missing characters and stale views use centred sound.

Four people can speak at once in a party. A fifth sees a waiting notice and a dim icon.
A pause of 400 ms frees a place. After ten seconds of continuous speech the longest turn
can give way, at most once per second. A server mute also shows a notice.

While the server has you muted, the microphone is off and **Test microphone locally**
is unavailable. The voice menu shows the seconds left on a timed mute. Closing a notice
leaves the mute in place. Your server can lift it early. A game-only mute ends when
you leave that game. Older servers can give the game a duration in a sanction notice.
A rejection on the voice channel alone gives only a brief warning.

## Audio and transport

The [wire format](../../port/game/rac3-pal/docs/MP_PROTOCOL.md#secure-udp-and-party-voice)
covers HELLO extensions, key delivery, authenticated binding, packet sizes and replay
windows. Encryption protects each hop. The server checks membership and forwards encoded
audio under each listener's key. The server has access to the encoded bytes. It does
not decode or save them. There is no direct connection between players.

The game publishes a copy of the room, seats, camera and wide player positions each tick.
Party admission and the current voice revision must agree before capture can transmit.
A roster change invalidates queued speech. Muting or losing a private channel cuts the
source immediately. A departed public speaker can fade over the last 20 ms of decoded
audio. A reconnect starts a new key generation and an empty playout buffer.

Voice and [RAC3 movement](../../port/game/rac3-pal/docs/MP_PROTOCOL.md#rac3-movement-over-secure-udp)
share one UDP socket. A network worker handles binding, probes and receive queues
through level loads. With movement negotiated it stays up when voice is switched
off, sending BIND with listening disabled. Toggling voice preserves packet counters.
Only enabling voice starts the audio worker, miniaudio and Opus.
Device callbacks exchange preallocated 10 ms blocks. Mono input
runs at 48 kHz. Normal mode uses 24 kbit/s and 40 ms frames. Data saver uses 12 kbit/s
and 60 ms frames. Both use discontinuous transmission and in-band loss recovery. Each
of four decoders has a 40 to 200 ms adaptive reorder buffer and a 120 ms decode bound.
A missing frame uses redundancy from the next packet when available, then concealment.
The receiver limits each voice and the sum before mixing. When a speaker leaves, the
decoded sound fades over two 10 ms blocks, including in team games. A mute, a change
of listener or a change of team cuts it immediately. The voice unit test checks the
Opus encoder, four decoders, queues and audio buffers against a 1,000,000 byte budget.

The normal path adds voice to the SDL float mix before its final limiter. Game dumps
have a separate limiter and recording paths read game audio upstream of voice. A separate
playback device opens only when explicitly selected.

## Building and checking

The RAC3 frontend fetches pinned miniaudio and Opus sources in
[`Voice.cmake`](../../port/cmake/Voice.cmake). For an offline build with Opus 1.6.1
installed through pkg-config, set `OPENRAC_SYSTEM_OPUS=ON` and point
`FETCHCONTENT_SOURCE_DIR_MINIAUDIO` at the directory containing the pinned header.

Build `voice_test` and run `ctest -R '^voice$'` in the build directory. The test uses
miniaudio's null backend, injected samples and a Java datagram fixture. For a live check,
set `OPENRAC_RAC3_NET_LOG=1` on two machines. Compare `voice-roster`, `voice session=`
and `voice speaker=` lines by session, revision, slot and team. Check UDP recovery,
team changes and a local mic test while the other player listens. Verify a game audio
dump contains neither speaker. Logs include counts and IDs without audio or keys.
