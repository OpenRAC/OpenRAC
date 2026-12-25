# The native port

OpenRAC plays the games as a **native PC port**, built the way
[OpenGOAL](https://github.com/open-goal/jak-project) ported Jak and Daxter:

- the game's own code, decompiled to C, compiled for the PC and run as a
  normal program;
- OpenRAC's own renderer, which draws what the game asks for on a modern GPU,
  one renderer per kind of thing (terrain, ties, shrubs, mobys, sky,
  particles, 2D);
- the game's assets extracted once from the player's own disc.

**No emulation.** OpenRAC does not interpret the console's processors, run
the retail program, or model the GS, the vector units or the DMA controller.
An early emulation experiment was removed in October 2026 (git history keeps
it); the studies it produced are in this folder.

Nothing from the games is ever committed: no code bytes, data, microcode or
media from a disc ([SOURCING.md](../policy/SOURCING.md)).

The port starts with Ratchet & Clank ([games/rac1/decomp](../../games/rac1/decomp)), whose
decompilation is furthest along. The sequels follow, sharing the renderer
where their engines agree ([docs/engine](../engine/README.md)). The code is
in [port/](../../port/README.md).

## Start here

| Document | For |
|---|---|
| [WORKFLOW.md](WORKFLOW.md) | **To help:** from a player's report to a release: reproduce it by script, find the cause, fix it, check it |
| [DESIGN.md](DESIGN.md) | What is decided, the shape of the port, open decisions |
| [KNOWN_ISSUES.md](KNOWN_ISSUES.md) | Bugs that are understood and guarded but not properly fixed yet |

## Features

| Document | For |
|---|---|
| [SETTINGS.md](SETTINGS.md) | The settings file, frame pacing against the game's tick, graphics card checks, game fixes a player can switch off |
| [CONTROLS.md](CONTROLS.md) | The controls files, bindings, sticks, triggers, players, and what the games ask of a pad |
| [PHOTO_MODE.md](PHOTO_MODE.md) | Photo mode: the game held, a free camera near Ratchet, the bar and its keys |
| [FRAME_RECORDER.md](FRAME_RECORDER.md) | The native frame recorder (`openrac_frame_*`): host C hands the window its frame as ordered commands, no GS markers; the shared 2D layer and the per-game adapter |
| [RAC1_COVERS.md](RAC1_COVERS.md) | Native cover helpers and tests; the state, target and timing blockers that keep retail RAC1 fade, letterbox and capture-clear sites residual |
| [TEXTURES.md](TEXTURES.md) | Textures by the game's own data: images named by their game addresses and decoded once per content, images the game sends once kept as it sent them, texture packs re-keyed by content |
| [MULTIPLAYER_UI.md](MULTIPLAYER_UI.md) | The online menus: how they are built, and how to add a screen, a popup, a match option, a filter or a setting and try it |
| [MULTIPLAYER_LOBBY.md](MULTIPLAYER_LOBBY.md) | Up Your Arsenal's own lobby under the online menus: its screens by number, the ways between them, what a server can describe |
| [TEAM_PINGS.md](TEAM_PINGS.md) | Team pings in a match: how to use them, how they are drawn, what the server checks |
| [MODS.md](MODS.md) | Native and script mods, their manifest, hook points, purist mode, the [SDK](../../sdk/README.md) |
| [MOD_API.md](MOD_API.md) | Adding a call to the mods' interface: where each part goes, naming, tests, the version |
| [TEXTURE_PACKS.md](TEXTURE_PACKS.md) | Replacing the game's textures with your own pictures |
| [SHARED_MAPS.md](SHARED_MAPS.md) | Maps made in OpenRAC Editor: adding one in the launcher, the file, the built-in player of their cutscenes ([CUTSCENE_FORMAT.md](https://git.openrac.dev/OpenRAC/openrac-editor/src/branch/main/docs/CUTSCENE_FORMAT.md)) and moving objects ([BEHAVIOUR_FORMAT.md](https://git.openrac.dev/OpenRAC/openrac-editor/src/branch/main/docs/BEHAVIOUR_FORMAT.md)) |
| [MULTIPLAYER_MAPS.md](MULTIPLAYER_MAPS.md) | Players' own maps for Up Your Arsenal's online play: how they work, what keeps them safe, the file |
| [HDR.md](HDR.md) | HDR output |
| [speedrun/](speedrun/README.md) | Timing, LiveSplit, practice tools, save states, the game's speedrun meta |
| [ANDROID.md](ANDROID.md) | The port and the launcher on Android; building and device tests in [port/android](../../port/android/README.md) |

## Debugging and testing

| Document | For |
|---|---|
| [DEBUGGING.md](DEBUGGING.md) | The debug overlay, frame dumps, pause and slow motion, every `OPENRAC_*` variable |
| [RAC1_PAL_TESTING.md](RAC1_PAL_TESTING.md) | Playtesting by script: start any level, teleport, press buttons, take screenshots, read memory |
| [REGRESSION.md](REGRESSION.md) | Regression runs: every level played by route, traces compared with another build |
| [RAC1_NTSC_HINTS.md](RAC1_NTSC_HINTS.md) | Where the NTSC-U game's own code troubles a native build, and what the port does |
| [WEAPONS.md](WEAPONS.md) | Every weapon and how to test it (`GiveItem`, vendors, an `OPENRAC_WRITE` recipe) |
| [BACKFILL.md](BACKFILL.md) | Functions with no matching C yet: which to fill in, and the fcheck gate that checks them |
| [RAC2_IDENTIFIED.tsv](RAC2_IDENTIFIED.tsv) | Going Commando: functions and data identified during bring-up, for naming later |
| [GAME_MCP.md](GAME_MCP.md) | The game's MCP server: an AI assistant plays and looks at a level |
| [MOBY_STATES.md](MOBY_STATES.md) | `--moby-states`: the start state of each moby, for OpenRAC Editor |
| [RENDER_ORACLE.md](RENDER_ORACLE.md) | Renderer tests against a software model of the PS2's drawing side |
| [RAC2_NOTES.md](RAC2_NOTES.md) | Going Commando: where its code differs from Ratchet & Clank, and what the port does |
| [WIDE_SCENES.md](WIDE_SCENES.md) | cutscenes in a wide picture: the frame each game made them for, and how the port keeps it |
| [rac3-pal/docs](../../port/game/rac3-pal/docs/MP_PROTOCOL.md) | Up Your Arsenal online: the [protocol](../../port/game/rac3-pal/docs/MP_PROTOCOL.md) and [rooms past 8 players](../../port/game/rac3-pal/docs/MP_ROOMS.md) |
| [PROGRAMS.md](../../port/game/rac3-pal/docs/PROGRAMS.md) | Up Your Arsenal: which program is running, and pad start-up per program |

## Rendering and performance

| Document | For |
|---|---|
| [SCREEN_EFFECTS.md](SCREEN_EFFECTS.md) | Full-screen effects and frame copies without the graphics chip |
| [RENDERER.md](RENDERER.md) | How the game builds a frame, what it draws, the graphics chip's conventions |
| [VU_PROGRAMS.md](VU_PROGRAMS.md) | The games' vector unit programs, and which they share |
| [RAC1_GPU_DRIVEN.md](RAC1_GPU_DRIVEN.md) | Vulkan visibility, compaction, indirect batching, resource lifetime |
| [RENDER_PERF.md](RENDER_PERF.md) | What drawing costs: counters, timed passes, the optimisation registry |
| [PERFORMANCE_CAPTURE.md](PERFORMANCE_CAPTURE.md) | Recording a stretch of play into one short report |
| [PROFILING.md](PROFILING.md) | Optional Tracy CPU and Vulkan GPU captures |
| [RAC1_INTERIOR_INFERENCE.md](RAC1_INTERIOR_INFERENCE.md) | Offline interior lighting for probe bakes |
| [Enhanced rendering docs](../../port/polaris/enhanced/README.md) | [Probe GI](../../port/polaris/enhanced/docs/RAC1_PROBE_GI.md), [hero shadow](../../port/polaris/enhanced/docs/RAC1_HERO_SHADOW.md), [sun shadows](../../port/polaris/enhanced/docs/RAC1_SUN_SHADOW.md), [water](../../port/polaris/enhanced/docs/water.md), [atmosphere](../../port/polaris/enhanced/docs/atmosphere.md) |

## Background and research

| Document | For |
|---|---|
| [HARDWARE_SEMANTICS.md](HARDWARE_SEMANTICS.md) | What the code relies on in the PS2's processors (rounding, no NaN, 128-bit registers, ...) and how the port keeps each |
| [PORTABILITY.md](PORTABILITY.md) | What the matching C assumes about the console, and the choices for a PC build |
| [RAC1_PAL_SURVEY.md](RAC1_PAL_SURVEY.md) | The first survey (2026-10-08): disc, memory card, Sony library calls |
| [tools/extractor.py](../../tools/extractor.py) | The disc extractor (OpenGOAL's `extractor`, for OpenRAC) |
