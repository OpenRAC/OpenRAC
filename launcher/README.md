# OpenRAC Launcher

[![checks](https://ci.openrac.dev/api/v1/badges/1/status.svg?branch=develop)](https://ci.openrac.dev/repos/1)
[![openrac.dev](https://img.shields.io/badge/community-openrac.dev-e8a317)](https://openrac.dev/)
[![Discord](https://img.shields.io/badge/Discord-join%20us-5865F2?logo=discord&logoColor=white)](https://discord.gg/Sfd2B54PDG)

The launcher for OpenRAC's Ratchet & Clank games. It sets a game up from your
own disc, plays its native PC port, and opens its levels in OpenRAC Editor for
editing. It is OpenRAC's version of
[OpenGOAL's launcher](https://github.com/open-goal/launcher) for Jak and
Daxter. Nothing here emulates the console.

It covers all six games: Ratchet & Clank (PAL and NTSC-U, and PAL v1.00 and
Japan's disc, which it finds but cannot play yet), Going Commando, Up
Your Arsenal, Deadlocked, Size Matters and Secret Agent Clank. Ratchet &
Clank (PAL v2.00 and NTSC-U) and Going Commando (USA v1.01, USA v2.00 and
Europe's) are playable today. The others can be browsed, and set
up, built and checked where their projects support it. Each game's Play
button says what is still missing.

An installed launcher needs only your disc image. Its installer carries the
game built for your system, the set-up and level tools, and a Python to run
them ([tools/bundle_standalone.py](../tools/bundle_standalone.py), put
together by the [dev build](../.crow/scripts/dev-build.sh)). The
launcher uses this copy when it finds no OpenRAC checkout; a contributor's
checkout comes first. With the copy there is nothing to build: pick the
disc, prepare the levels, Play.

It is a [Tauri 2](https://tauri.app/) app. Rust does every file and process
operation (`core/` and `src-tauri/`); Svelte 5 draws the UI (`src/`), styled
after [openrac.dev](https://openrac.dev).

| A game                                                                                      | Mods                                                                          |
| ------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------- |
| ![A game: its main button, the set-up steps, its saves and help](docs/screenshots/game.jpg) | ![The Mods tab: get mods, add one, switch them on](docs/screenshots/mods.jpg) |

## Read first

| You want to                                                    | Read                                         |
| -------------------------------------------------------------- | -------------------------------------------- |
| Connect a game's set-up, build, checks or play to the launcher | [docs/INTEGRATION.md](docs/INTEGRATION.md)   |
| Understand how the parts fit, add a command or a page          | [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) |
| Set up a player key, link a device or recover an account       | [docs/PLAYER_KEYS.md](docs/PLAYER_KEYS.md)   |
| Change the look, add a game's colours                          | [docs/STYLE.md](docs/STYLE.md)               |
| Know where the native port stands                              | [docs/port](../docs/port/README.md)          |
| Build, package and publish a new launcher release              | [docs/RELEASING.md](docs/RELEASING.md)       |

OpenRAC's own rules apply here too ([CONTRIBUTING.md](../CONTRIBUTING.md),
[SOURCING.md](../docs/policy/SOURCING.md)):
the launcher never downloads, uploads or bundles a game.

## Using the launcher

### Quick start

1. Start the launcher and choose the folder with your PlayStation 2 disc
   images. It looks two folders deep. It knows a disc by the boot program its
   `SYSTEM.CNF` names, whatever the file is called. A `.chd` works too, made
   with `chdman createdvd` or `createcd`; it is unpacked once into the install
   folder
   ([core/src/discs.rs](core/src/discs.rs), [core/src/chd.rs](core/src/chd.rs)).
2. The launcher sets the game up from the disc with
   [tools/extractor.py](../tools/extractor.py). Then it prepares the levels
   and checks that the game can draw each one. Play appears after that check.
   A level that fails is read from the disc again and checked again.
3. Press **Play**. In a checkout, **Build the game** first builds the native
   port ([tools/build_port.py](../tools/build_port.py)). An installed
   launcher already carries a build.

**Remove the set-up** deletes what set-up made, like OpenGOAL's uninstall. It
keeps the disc image and the saves. The full flow is in
[docs/INTEGRATION.md](docs/INTEGRATION.md#2-setting-a-game-up).

### A game's page

Every game has the same page. Its main button always names the next step:
**Set up from your disc**, **Build the game** or **Play**. Rarer actions
(rebuild, open the folder, the activity log, remove the set-up) are in the
menu beside it. The list on the left switches games. The Games tab opens on
the game you used last.

- **Saves**: the port's memory card, in `memcard/<serial>/` of the data
  folder: `%LOCALAPPDATA%\openrac` on Windows,
  `~/Library/Application Support/OpenRAC` on macOS, `$XDG_DATA_HOME/openrac`
  or `~/.local/share/openrac` on Linux. Each slot shows its planet, bolts and
  save time, with backups you can restore. Its folder is in Settings,
  **Files**. **Edit** opens a slot in the save editor: planet, bolts, health
  upgrades, weapons, gadgets, ammo, gold weapons, gold bolts, planets and
  skill points. **Advanced save editing** adds every field and the raw bytes.
  The editor will not write while the game runs, backs up the card before
  every write, and offers Undo
  ([docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#the-save-editor)).
  A slot whose save has mods in it is marked **Mods**, with the mods' names
  on hover. Only mods that change the game count, not built-ins or input and
  cosmetic mods. The mark is a small file beside the save (`save0.bin.mods`),
  never a change to the save itself. Ratchet & Clank, Going Commando and Up
  Your Arsenal show the same mark on the game's own memory card page.
  **Import saves from PCSX2**, in the game's menu, copies the game's saves
  from a PCSX2 memory card (a `.ps2` file, or a folder card's
  `_pcsx2_superblock`) onto the card, after a backup of what was there.
  Ratchet & Clank and Going Commando also offer **PCSX2 folder card (.zip)**
  in the Export dialog. It includes all save slots and the PS2 card files
  while keeping OpenRAC metadata on the source card. Close both games, back up
  the existing PCSX2 folder card, and extract the game's folder into it. Replace
  that game's old folder with
  the exported folder rather than merging files, which can leave old metadata.
  This is a one-time copy, not live synchronization, a `.ps2` image, or an
  OpenRAC import file. Keep the source card and its mod data in OpenRAC.
  Normal **Export** and **Import** carry saves and their mod data to another
  computer or phone: Export puts all saves, or one slot, in one `.zip` where
  you choose; Import on the other device shows the file's slots, planets and
  bolts first, then brings in the slots you tick (the others stay) or
  replaces every save on the card, after a backup. A file from another game
  or disc (PAL and NTSC are different discs) is refused, and so is a damaged
  one ([docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#saves-between-devices)).
  **Copy from PAL** (or **Copy from NTSC-U**), on the Saves panel, brings the
  saves of the game's other disc onto this one's card the same way: each disc
  keeps its own card, but Ratchet & Clank's and Going Commando's discs read
  each other's saves.
- **Crashes**: the game page says when the game stopped unexpectedly. Your
  saves are kept. **Copy report** gives text for a
  [GitHub issue](https://github.com/OpenRAC/OpenRAC/issues) or Discord.
  **Save report** writes a `.zip` to Downloads. Home paths are shortened to
  `~`, so nothing personal goes in.
- **Logs**: every play session and crash is kept under **Help**, newest
  first, with the same Copy and Save actions. A recent crash marks the game
  in the list. **Detailed logs** makes the game write more, for when we ask.
- **Texture packs**: your own pictures in place of the game's. Your pack is
  a mod, first under the packs on Mods → My mods. Its menu shares it as a
  `.zip` or replaces it. Add a shared pack with **Add a mod**. **Make your
  own** saves the game's pictures while you play, so you can edit them
  ([docs/port/TEXTURE_PACKS.md](../docs/port/TEXTURE_PACKS.md)).
- **Fixes and changes**: for a game with a port, what it does
  differently and why. The game fixes are grouped (**Widescreen fixes**, **HUD and menu fixes**,
  **Gameplay fixes**, **Engine limits**) and can be switched (some are always on). They are
  switched here only, not in the game's menus. **Kept from crashing** and **Playing on a PC** are
  listed for the record. The list is
  `port/game/<game>/differences.json`
  ([docs/port/SETTINGS.md](../docs/port/SETTINGS.md#7-game-fixes-and-the-differences-from-the-original)).
- **Two discs of a game**: with developer tools on and both the PAL and
  NTSC-U images of a game present, a small **Disc** switch under Play picks
  the one the page uses. Each disc keeps its own set-up, levels and build.
  Switching moves the other aside as `iso_data/<game>@<version>` and never
  deletes it ([core/src/disc_choice.rs](core/src/disc_choice.rs)).
- **Files**: Settings, Files lists every folder OpenRAC keeps your files in
  (screenshots, saves, settings, controls, mod files, recordings, and the
  picked game's texture packs, mods, exports and logs), each with an Open
  button. No other page opens a folder; the game menu's Files tab has the
  same list.
- **Controls**: Settings, Controls changes the game's shortcuts (F12 for a
  screenshot, F11 for full screen...) and opens the picked game's Keyboard and
  mouse page (keys, mouse, gyro).
- **Layout**: Settings → Launcher switches between Compact (the default) and
  Classic. Compact puts the game's name and its main button side by side
  (`src/layouts/compact.css`).

### Multiplayer server

For Up Your Arsenal, **Settings > General > Browse servers** combines the hub with
signed lists, typed addresses, DNS, LAN discovery and one-hop recommendations. Review a
server's rules and privacy to add it to City Select and log in directly, even with the hub
offline. **Use hub** restores the saved hub route. See [server discovery](docs/SERVER_DISCOVERY.md)
for publishing lists and setting up local play.

Settings, General, has a **Multiplayer server**: the address of the hub
online play starts at, a host name or an IP address and a port,
`hub.openrac.dev` and `7177` (the official OpenRAC hub) unless changed. The
hub logs players in to their accounts and lists the game servers they pick
from. Anyone can host one (the
[OpenRAC/Server](https://github.com/OpenRAC/Server) repository, "The hub" and
"Self-hosting"); everyone playing together names the same one. **Reset to
official** puts the official hub back. **Test connection** verifies the TLS
connection without sending a login. Only host names, IP addresses and ports
from 1 to 65535 can be saved.

The launcher and Up Your Arsenal use TLS 1.3. Official hosts under `openrac.dev`
require a public certificate for the requested name. For a private server with a
self-signed certificate, the first connection saves the certificate fingerprint
in the [shared pin folder](../port/game/common/net/README.md). A change blocks
the connection. Verify the new fingerprint with the operator over a trusted
channel before removing that host and port's pin.

For a legacy private server, set `OPENRAC_PLAIN_SERVER` to its exact lowercase
`host:port` (bracket IPv6 addresses). This exposes logins to the network.
A failed TLS connection never triggers a clear-text retry.

Play gives it to every game as `OPENRAC_SERVER=host:port` (`[v6]:port` for
an IPv6 address): Up Your Arsenal's online play and the
[multiplayer mod](https://github.com/OpenRAC/openrac-mods/tree/master/multiplayer)
(Ratchet & Clank and Going Commando co-op) read it. The mod's own **Server**
setting, when set, still wins. It is kept in `launcher.json` as
`multiplayerServerHost` and `multiplayerServerPort`; a settings file from
before it has the official hub, and one that still names the official game
server from before the hub (`game.openrac.dev:7770`) reads as the hub. Android has the same setting; the iOS
app has no online play, so it does not show it.

## Mods and level editing

**Gameplay mods** come in two kinds, and each row says which: native mods
(small programs the game loads at start) and script mods (Luau files run in a
sandbox). Add a `.zip` or a folder, or drop one on the page, to install it
into `<data>/plugins/<id>`. Each mod has a switch, a place in the load order,
its settings and Remove. When a mod cannot load, it says why. Changes apply
from the game's next start. Play brings them only with the **Mods** switch under
it on (off by default: the game as the console plays it).
Android loads no native mods. Its Mods tab shows the script mods, Enhanced
graphics and the packs on one page, without the level editor.

**My mods** holds everything the game loads. The other tabs make things, and
what they make shows up there. The **Get mods** banner at the top opens the
hub (openrac.dev/mods); the launcher does not list mods itself. With six or
more mods a toolbar adds a search, kinds and an order. In load order, drag a
row by its grip, or use its menu (for a pad).

**Enhanced graphics** (experimental) is built in. It is the first row of
Gameplay mods for Ratchet & Clank (PAL and NTSC-U) and Going Commando
(NTSC-U, with developer tools on, as its Play is) and adds bounced light,
modern sun and Ratchet shadows, and ambient occlusion, from the game's Vulkan
renderer. Its page has:

- the main switch;
- Probe lighting, Modern shadows, and Ambient occlusion with its quality;
- Texture upscaling (Normal or Edge-aware 2x);
- an Advanced fold with the Bounce light slider.

Each change is saved to the game's settings file at once. While it is on,
Play uses the Vulkan renderer. The bounced light is baked on this computer
from your own extracted levels, one level per thread. That happens when it is
first switched on, and again after the levels are read from the disc again.
**Lighting** on its page shows the progress, with **Prepare lighting**. A
level without a bake keeps its original lighting. Nothing derived from the
game is downloaded
([port/enhanced/lighting/README.md](../port/enhanced/lighting/README.md#in-the-launcher)).

**Add from a link** takes a GitHub repository or release. Before installing
anything, the launcher shows the mods, their author, and whether this
computer's game can run them. Links you already added from are listed under
the field: one click reads that repository again.

- A gameplay mod is installed from its release `.zip`, and only when GitHub's
  digest or `SHA256SUMS` gives the same hash. Nothing is compiled locally.
- A script mod is its release `.zip` or the repository's files.
- A texture and model pack comes from the repository and goes to the packs.
  Packs also work from other git hosts if git is installed.

A linked mod remembers its source in `<data>/plugins/sources.json`. **Check
for updates** offers **Update to X**; **Keep this version** stops that
([docs/port/MODS.md](../docs/port/MODS.md#10-mods-in-a-git-repository)). The
launcher also looks once a day when it starts and offers them in one window,
with **Update all**; Settings → Updates turns that off, and the Mods tab
still looks whenever you ask.

**Level editing** has three steps for each editable game:

1. **Download OpenRAC Editor** on the Level editor tab (once: the launcher carries
   no editor), then **open** a level. Each level is its own project under
   `assets/levels/<game>`.
2. **Pack** the edits into `assets/packed/<game>`.
3. **Play** with them.

The disc image is never changed. With developer tools on, the page also shows
the folders and commands behind the buttons
([OpenRAC Editor's guide](https://git.openrac.dev/OpenRAC/openrac-editor/src/branch/main/docs/LEVEL_EDITOR.md)).

**Audio** exports the game's music, speech and effects as WAV files, and imports
edited ones back as a pack ([extractor/AUDIO_MODDING.md](../extractor/AUDIO_MODDING.md)).

**Models and textures** exports a level's models (glTF, with skeletons) and
textures (PNG), and imports edited folders back as overrides. It also manages
the packs: on or off, order, remove, add a `.zip` or folder, or drop one on
the page. With the **Mods** switch under Play on, Play first combines the packed
levels with the packs that are on ([extractor/MODDING.md](../extractor/MODDING.md)).

Going Commando is playable on all three discs (USA v1.01, USA v2.00 and Europe).
The installer carries the fully compiled programs. Pick the disc, get the levels
ready and choose **Play**.

Up Your Arsenal is playable in early access with the **PAL** (`SCES_524.56`)
and **NTSC-U** (`SCUS_973.53`) discs. The Windows, Linux, macOS and Android
builds include a separate kit for each disc. **Build the game from your disc**
uses the bundled Python and Zig tools to build the remaining code locally
([tools/asm_part.py](../tools/asm_part.py)). This takes several minutes and a
few GB of memory. Repeat it when an update changes the kit. Both Play actions
use the same library for that disc.

Up Your Arsenal and Deadlocked levels open in OpenRAC Editor. **Models and
textures** works, but level edits are not packed back yet. Their packs wait
in Your mods ([OpenRAC Editor's guide](https://git.openrac.dev/OpenRAC/openrac-editor/src/branch/main/docs/LEVEL_EDITOR.md)).
Deadlocked is not playable yet.

## Develop

When the checkout has no current build, the desktop launcher can use an
installed copy built from matching game and extractor sources. Set
`OPENRAC_INSTALLED_COPY` to the folder containing `STANDALONE` if the
installation is outside the usual locations. **Build** still builds from
source. Once that build is current, Play uses it again.

With **developer tools** on (Settings → Launcher), the app also shows
decompilation progress, disc serials, the Tasks tab, save file names and
sizes, and the details of the checks.

You need:

- Node 20+;
- Yarn, the version in `package.json`, through Corepack (`corepack enable`; on Node 25 and later, run
  `npm install --global corepack` first);
- Rust stable. On Windows, use Rust's MSVC toolchain. If your default is GNU,
  run `rustup override set stable-x86_64-pc-windows-msvc` in this folder.
- On Linux, Tauri's system libraries. On Debian and Ubuntu:
  `libwebkit2gtk-4.1-dev libgtk-3-dev librsvg2-dev libsoup-3.0-dev`. Other
  systems: [Tauri's prerequisites](https://tauri.app/start/prerequisites/).

```sh
cd launcher
yarn install
yarn dev           # UI in a browser at http://localhost:1430, with mock data
yarn tauri dev     # the desktop app, with the real Rust side
yarn tauri build   # an installer for this platform, in target/release/bundle/
```

The browser preview reads the real `games/*/game.json`,
`progress/summary.json` and `actions.json`. It makes up the rest, such as
which games are set up and what a job prints (`src/lib/mock.ts`). Add
`?setup` for the first-run screen, `?version=rac1/pal` for a game page, or
`?page=tasks` for Tasks.

Crow CI builds the installers for Windows, Linux, macOS and Android on
demand and for every dev release, onto a GitHub release
([.crow/README.md](../.crow/README.md), [RELEASING.md](docs/RELEASING.md)).
The installers are not signed
([dev-build.sh](../.crow/scripts/dev-build.sh)).

## Check

```sh
yarn verify                                            # svelte-check, ESLint, Prettier, Vitest
yarn test:android                                      # the Android pages in a browser (e2e/); once before:
                                                       #   yarn playwright-core install chromium-headless-shell
cargo test -p openrac-launcher-core                    # the Rust logic; no WebKit needed
cargo clippy --workspace --all-targets -- -D warnings  # needs Tauri's system libraries
cargo fmt --all --check
python3 -m unittest discover -s ../tools               # includes the extractor's tests
```

`cargo test -p openrac-launcher-core` also checks `actions.json` against the
checkout: every version key is in a `game.json`, no id is repeated, only
known placeholders are used, and every `docs` path exists. CI runs all of
these in `.crow/lint-launcher.yaml` and `.crow/launcher-linux.yaml`.

## Layout

```
launcher/
├── actions.json        what the launcher can run, per version: the file to edit to connect a game
├── core/               Rust, no window: games, actions, status, set-up, settings, detection, jobs,
│                       Discord presence (+ tests)
├── src-tauri/          the desktop app: Tauri commands over core/, window and bundle config, icons
├── src/                the UI: Svelte 5 + TypeScript
│   ├── lib/            api.ts (commands), generated/ (their types, from core/), mock.ts (browser preview), app state, queue, themes;
│   │                   the helpers pages share (format, clipboard, jobText, labels), each with its tests
│   ├── components/     header, game card, action card, progress bar, path field, toasts, icons
│   └── pages/          Library, Game (player and developer views), Tasks, Settings (also the first run)
├── public/             the favicon (the logo's mark), game backdrops and previews
└── docs/               ARCHITECTURE, INTEGRATION, STYLE, RELEASING
```

## Files and network

What the launcher writes, and when it goes online:

- **Settings**: `launcher.json` in the per-user config folder:
  `~/.config/dev.openrac.launcher/` on Linux,
  `~/Library/Application Support/dev.openrac.launcher/` on macOS,
  `%APPDATA%\dev.openrac.launcher\` on Windows. Settings shows the path.
- **Progress cache**: `progress.json` beside `launcher.json`, the latest
  figures from [openrac.dev](https://openrac.dev/progress.json), kept for the next start
  without a network. The launcher never writes the checkout's
  `progress/summary.json`.
- **Game installs**: the install folder (Settings; by default `~/OpenRAC` or
  `%USERPROFILE%\OpenRAC`), with `active/<game>/data/` laid out as OpenGOAL
  does. A developer's other disc waits beside it as
  `iso_data/<game>@<version>`.
- **Saves and game settings**: `memcard/` and `settings/` in the data folder
  (see Saves above), shared with the game. Saves that some development builds
  kept in the install folder are moved to `migrated/` in the data folder at
  start, so nothing is lost.
- **Texture packs**: your pack in `<data>/texture_packs/<id>/` (`rac2-ntsc`),
  the textures the game saved in `texture_dumps/<id>/` of the data folder,
  and `texture_dumps/<id>.dumping` while saving them is on. A replaced pack
  is kept as `texture_packs/<id> (before import <date>)`.
- **Mods**: `<data>/plugins/`, when you add, switch, order, update or remove
  one: each mod's folder, `plugins.json`, and `sources.json` for linked mods.
  Their downloads are checked, then deleted. A pack's files wait in
  `.downloads/` until the packs take them.
- **Logs**: `openrac-<id>.log` and the five before it, plus `crashes/`, in
  the game's data folder. The launcher's own log is `launcher.log` beside
  `launcher.json`, moved to `launcher.1.log` past 1 MB.
- **Activity log**: on a game's page, open the menu beside Play → Activity log,
  then Show output on the job. Audio import results also have Open activity log,
  which opens that import's output directly. With developer tools on it opens
  Develop's console. This output is kept for the current launcher session, until
  Clear finished or closing the launcher; it is not saved in `launcher.log`.
- **Reports**: `OpenRAC-<report>.zip` in your Downloads folder, only when you
  press Save report.
- **Memory card**: backups (`.backup_<time>…` beside the game's folder in the
  card), restored backups and edited slots, always after a backup of the
  whole card.
- **Tool output**: whatever the tools it runs write in the checkout
  (`baserom/` inputs, build output, `assets/levels` for the level editor), all
  ignored by git.
- **Linux desktop**: at every start, the launcher's icons in
  `~/.local/share/icons/hicolor/` and its two `.desktop` files in
  `~/.local/share/applications/`. For each game of the checkout with an icon
  (`port/game/<id>/icon.png`), that icon and two entries named the way the
  game's own window names itself, from its `game.json` ("Ratchet & Clank
  (PAL)"). Then the desktop caches are refreshed.

Online:

- **openrac.dev**, at start-up: `progress.json`, the progress the OpenRAC
  site shows, read from each project's own report. Without a network the
  cached figures are used.
- **GitHub**, only when adding a mod from a link or checking for updates:
  `api.github.com`, raw files and release downloads.
- **Test connection** (Settings, General, Multiplayer server) contacts the
  selected endpoint only when pressed. It closes after checking the connection.
- **Mod sets** use HTTPS on `game.openrac.dev:7771` to share or look up a short
  code. Set `OPENRAC_MODSET_SERVER=host:port` to use a private store. The store
  uses the same trust rules as the multiplayer server.
- **Discord**, unless switched off in Settings: Rich Presence over Discord's
  local socket (Linux, macOS) or named pipe (Windows). While a game plays it
  shows the game, planet, bolts and time, and links to openrac.dev and
  GitHub. In multiplayer it shows the stage (menus, lobby, staging, match,
  results), the mode, the map, the number of players and the time, never a
  room code, a server address or a player's name.

## License and credits

The launcher is under the GNU GPL v3 or later, like the rest of OpenRAC's top
level ([LICENSE.md](../LICENSE.md), [COPYING](../COPYING)). Credits, all in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md):

- its look follows the OpenRAC website (MIT); its logo and icons are
  OpenRAC's own;
- it bundles three fonts (SIL Open Font License);
- its design follows the T3SDK launcher for Thief: Deadly Shadows (MIT), and
  two small helpers are adapted from it;
- its disc set-up follows OpenGOAL's launcher and extractor (ISC), from their
  documented behaviour, with no code taken.
