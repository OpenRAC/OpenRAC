# Speedrunning on the port

How the port is timed, how to split a run, and the practice tools.

| Document | For |
|---|---|
| [TIMING.md](TIMING.md) | The port's clock: 59.94 ticks a second, game time and real time, why times differ from a console's |
| [LIVESPLITTING.md](LIVESPLITTING.md) | Splitting with LiveSplit: the `live-splits` mod and its splits file |
| [PRACTICE.md](PRACTICE.md) | Pause, single step, slow motion, level select, scripted input |
| [SAVESTATES.md](SAVESTATES.md) | Save states: the port's snapshot calls and the mod that uses them |
| [META.md](META.md) | The game's speedrun categories, records, tricks and community links |
| [RULES.md](RULES.md) | What speedrun.com allows, and what a port category would need |
| [REFERENCE.md](REFERENCE.md) | Command line, environment variables, settings, keys, game addresses |

## In short

- The port ticks 59.94 times a second, as an NTSC console does, on the PAL disc too. Game time is
  ticks / 60, so it runs 0.1 % behind real time.
- Port times are not comparable to console times: the port has no disc reads or load screens.
  A port run needs its own category.
