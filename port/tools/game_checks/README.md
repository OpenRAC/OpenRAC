# Game checks

Scripts that run a built game by script and check what it does: pages it prints, pictures it
draws. Each game has its own folder. They need the player's disc, so CI does not run them.

| Script | What it checks |
| --- | --- |
| `rac3/menus.py` | Up Your Arsenal: walks every front-end page and checks each one prints, responds and keeps running. |
| `rac3/online.py` | Up Your Arsenal: hosts and joins a game through the online menus with two clients and a server on this computer, and fails unless both players are in the match. Also runs one client by script. |
| `rac3/netlab.py` | Up Your Arsenal: plays online matches with two clients on bad connections and slow computers, and fails when a player is shown too late, jumps, stops, or the game loses ticks. No screen needed. |
| `rac3/badlink.py` | No check of its own: a bad connection to play through, by hand or in `netlab.py`. |
| `rac3/widgets.py` | Up Your Arsenal: no check of its own; lists the widgets of a match's HUD from a memory dump. |
| `rac3/flashes.py` | Up Your Arsenal (NTSC-U): fires the Nitro Launcher and fails on a flat picture or a flash that does not brighten the frame. |

## The network lab

```sh
python3 port/tools/game_checks/rac3/netlab.py run quick \
  --server-jar server.jar --exe port/build/release/openrac-rac3-pal --data build/data/rac3pal
```

`netlab.py list` shows every case: distance, loss, jitter, reordering, Wi-Fi holds, a slow line, no
UDP, a new address, a broken connection, slow computers and hangs. `run all` plays them all, and
`run my --guest "delay=120 loss=4"` plays your own. The table shows, for each player, how late and
how wrong the other one was shown. The weapon cases hit the guest with every weapon, and the vehicle
cases get in, drive and get out. `three` and `four` play with more players. `mines` and
`units` also compare the mines, AI units and turrets of the consoles. `flags` plays Capture the Flag:
the host takes a flag, drops it, takes it again, brings it home, and both consoles have to agree on it.

`netlab.py compare OLD NEW` puts the results of two builds side by side and fails when any number got
worse. Two runs are never the same, so play each build a few times with another `--seed` and give all
the folders: `compare old1,old2,old3 new1,new2,new3`. It uses the middle value.

Run one lab at a time, because labs use the same addresses. `--jobs N` plays N matches at once:
use at most half as many as the computer has cores, or the games lose ticks. On macOS, first run
`sudo ifconfig lo0 alias 127.0.0.2` and the same for `127.0.0.3` to `127.0.0.5`.

Run a script with `--help` for its arguments. A new check for any game goes in `<game>/` here,
with a row in this table.

Shared harnesses stay in their own folders: `port/tools/regress` (level tours for every game),
`port/tools/perf`, `port/tools/interface_runs`.
