# Multiplayer tab and match overlays

Open **Multiplayer** from the in-game menu or touch drawer while connected.
Each heading opens a group. **Bindings in Controls** jumps to the controls page.
The groups share one list in [chat.cpp](../../port/game/common/debug/chat.cpp).
Add a group by registering its title, drawing function and visibility there.

## Players

Select a name to see its public version, build, commit and mod state. Computer
and phone marks show the platform. A controller, keyboard or finger shows
the last input. Other systems have a question mark and can supply a short name.
A crossed eye means the player hid their card. The server can still apply its
room rules. A missing card has no input mark. A custom build can join.

Each player has separate controls for chat, voice and pings. If two people
share a console, silence each player's pings separately. Set voice volume
under the same name. **Block account** and **Report** ask for confirmation.
Where the server supports detailed reports, select a reason, add an optional
note and choose whether to share with the listed provider. Sharing starts off.

**Friends**, **Invites** and **Blocked players** read the signed-in account.
Use **Refresh** to request a new list. A linked profile adds the key tag,
invisible mode, recovery status and device names under **Account**. Recovery
words stay out of the menu. A guest sees only the information available for
this connection. Game invitations expire and use a separate server inbox.

**Connection** distinguishes server and host round trips. Packet loss shows
the sample counts. A missing measurement reads **No sample**. When supplied
by the connection, the certificate fingerprint and server key appear separately
in four lines of 16 digits. On older links the voice worker supplies its UDP
status. Text chat stays available if voice UDP fails.

**Admin** appears only with permission. Select a player for the actions the
server permits. A game mute lasts until the end of that game. Server admins
can review reports, change or lift restrictions, close a game and send a server
notice when those commands are available. A plus after the pending count means
there are more pages. Changing a restriction and closing a game need a reason.
The menu checks permissions again before showing a confirmation.

Open **Admin**, select **Pending reports**, then choose **View evidence** under a report.
Read the attached chat with the sender and time before the report. The original words
may be offensive. The movement times come from the server. The reporting player supplied
the observations below them. Use the arrows on **Observations** to read five at a time
across the last minute. A flagged sample is a reason to check the surrounding conditions.
**Hide evidence** closes the detail. Opening another report replaces the current one.

An unfamiliar device has a question mark and a short platform name together on the
Players and Admin rows. A player who hides their card keeps that name private.

## During a match

| Action | Keyboard and mouse | Default pad | Touch |
|---|---|---|---|
| Chat | Enter, T for team | Hold D-pad up, release at centre | Tap Chat, then tap the draft for the system keyboard if available |
| Quick message | Y then 1 to 8 | Hold D-pad up, point the right stick and release | Tap a message in the list |
| Team ping | G, arrows while held | D-pad right, right stick while held | Tap or swipe from Ping |
| Push to talk | Hold B | Hold Mic / Misc 1 | Hold the mic |
| Change score page | Page Up, Page Down or wheel | Left or right shoulder | Swipe |

In plain play during a match, D-pad up (quick chat), D-pad right (team ping) and D-pad
down (push to talk, when chosen) work alone, and the game does not get the d-pad: move
with the left stick. While the weapon quick select is open, while you choose where to
respawn, in the pause menu, on the start and end screens and in the lobby, the game keeps
the d-pad and these need Select held. If none of the three uses a d-pad button, the game
always gets the d-pad.

The pad bindings keep the face buttons free for play. Quick chat, ping and talk
share one set of assignments across modes. Selectors skip a button already
taken by another action. If an old file assigns the same button to quick chat
and talk, talk keeps it and quick chat goes back to D-pad up.

Quick messages are in English in every language. Each mode has its own
eight, and Thanks and Sorry keep their places in all of them:

| Direction | Lobby | Siege | Capture the flag | Deathmatch |
|---|---|---|---|---|
| Up | Good luck, have fun | Help! | Help! | Nice shot! |
| Up right | Ready | Attacking the base | I have the flag! | Get in! |
| Right | Thanks | Thanks | Thanks | Thanks |
| Down right | Sorry | Sorry | Sorry | Sorry |
| Down | Good game | Defend the base | They have our flag! | Help! |
| Down left | One more? | Take the nodes | Defend the base | One more? |
| Left | On my way | Get in! | Follow me | On my way |
| Up left | Follow me | Good game | Good game | Good game |

**Quick messages** lets you exchange two directions and replace a preset
with your own words. Custom phrases use ordinary chat and its rate and text
limits. **Quick chat only** hides typed messages but still shows the presets.
Saved phrases remain available when you turn it off.

Chat keeps 64 lines. By default up to five recent messages stay on screen for
eight seconds and fade in the last second. Messages received while paused, in a
menu or during a load start that timer when the feed is visible again. Open the
composer to read older messages. The feed ends above the game's kill and departure lines. The
speaker list sits on the right, above the radar. Four remote speakers can
show at once. A waiting local speaker has a grey row. The level bar measures
decoded audio before distance changes. The local row uses the mic meter.

The live scoreboard takes the place of that view's HUD while scores are up.
A star marks your console. Team marks are a circle, square, triangle and
diamond, then the same four with a hole. Teams stay together, with totals
repeated across a page break. Capture the flag uses captures then returns.
Other modes count kills less suicides, breaking team ties by fewer deaths.
Players within those teams rank by score less deaths. Individual play uses
score then fewer deaths. Equal rows keep slot order. The eight-player pages
turn every four seconds. A manual turn restarts the interval.

Ping bars show the server round trip. Four bars mean below 60 ms, three
below 110, two below 180 and one at 180 or more. An empty scale means no
sample. See [TIME](../../port/game/rac3-pal/docs/MP_PROTOCOL.md#room-policy-and-moderation)
for the optional reply fields.

In team games the port places the same team shape beside visible radar directions
and matching player name tags. The map supplies the visible widgets and printed
names. The port never projects other players into view for this purpose.

## Maintaining the marks

The native HUD and the menu use the same coverage masks. The source is the
front end's `draw_icon_sheet`. With the front end and NanoSVG available,
regenerate the masks from the repository root on macOS with the following commands.

```sh
clang++ -std=c++20 -Iport -Iport/build/release/_deps/nanosvg-src/src \
  port/tools/mp_badges.cpp port/mpui/front/icons.cpp \
  port/build/release/libopenrac_nanosvg.a -o port/build/release/mp_badges
port/build/release/mp_badges port/mpui/badge_masks.h
```

The [HUD test](../../port/tests/rac3_mp_ping_test.c) checks bounds, accent marks,
fade, player changes and page turns. [Menu tests](../../port/tests/menu_multiplayer_test.cpp)
drive the player and admin controls without a game or account connection.
