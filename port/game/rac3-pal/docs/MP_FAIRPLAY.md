# RAC3 fair play

The game server opts in with [packet 15](MP_PROTOCOL.md#fair-play-observations).
A host observes attached remote players. Each peer observes the host, even
after a migration away from client zero. Split-screen seats retain separate
histories. The server checks both sessions against the current settings roster.
Every flag is a lead for a human reviewer. No check changes simulation, applies
a movement correction, rejects a hit, kicks a player or issues a ban.

## Reading the game

The callbacks in `host/mp_fixes.c` run on the game thread. The observer in
`host/mp_fairplay.c` holds no guest pointers between calls and allocates no
heap memory. Its slot array, ten-entry trigger queue per slot and history
are fixed. A slot or player UID change, settings change or new observation
generation starts fresh. The generation belongs to the DME lifetime, so it
survives roster replacement while a late join is waiting for clock sync.

- `func_L39_00666160` finishes remote simulation and placement. Compare bit
  1 of net player +0x1AC before and after to identify a consumed placement.
  Take the sample after the temporary lag-out stamp is restored. Use the
  hero's position, replicated HP, active weapon and ammunition availability.
  `func_0019B478` advances sequence +0xC34 and can discard an extra state
  during catch-up. Respect byte wrap and treat skips as discontinuities.
- `func_L39_0065F4B8` publishes one nonempty bit per gadget at data +0x84.
  The observer cannot reconstruct exact reserve counts. It requires three
  successful triggers with the same selected weapon after a sustained empty
  state. Leave 500 ms plus the recorded local lead for pickups and a last shot.
- `func_L39_00672DD8` queues successful type 8 weapon events. Read the
  final stamp after the port's callback, ordering and timestamp clamp.
  Ignore duplicate, tied and reordered stamps. Test two consecutive short
  intervals for one weapon. Network arrival times can be identical.
- `func_L39_00626D38` and `func_L39_0063B5E0` assign the attacker, weapon
  and hit amount at +0x24CC, +0x24D0 and +0x24D4. Require an actual local
  HP decrease. Credit a tracked attacker by UID and keep the largest hit
  until the next observation. Several hits can arrive in one HP update.
  Damage to a third party cannot be attributed reliably from its HP delta.
- `func_L39_005C34A8` produces delayed, dead-zone-adjusted input. After local
  simulation, only when the server requests idle detection, aggregate held
  buttons and stick movement per seat for five seconds. Suppress summaries during input lock, loading, death or missing
  pad data. Only a boolean leaves the game. The server times continuous idle
  intervals independently and requires continued admitted movement traffic.

One ring holds 60 one-second observations per subject. A pending trigger has
its own slot. Omit rows older than 60 seconds, later than the incident or
sharing the trigger's timestamp. Backpressure leaves the trigger pending for
retry. Submit at most once per subject per minute and once per connection per
two seconds. The oldest row in a short match can be younger than one minute.
Only numeric state is transmitted. Raw pad values, voice and chat are excluded.

## Reproducing the limits

From the port repository root, supply the matched source at c022e47, the
extracted PAL and US level ELF trees, and the saved harness run directory.

```sh
python3 port/game/rac3-pal/mp/fairplay.py --source "$DECOMP" \
  --baserom "$PROBE/baserom" --runs "$HARNESS/out" --check
```

Omit `--check` to regenerate `host/mp_fair_limits.inc` and the anonymized
`port/tests/rac3_fair_trace.inc`. No disc files or full logs are shipped.
The recorder reads the existing integrity manifest, 14 PAL and 16 NTSC-U
overlays, and the matched shared movement and damage routines. It checks
vehicle class presence per overlay and pools the fastest rate and largest
hit across releases for each of the eight ranged weapon records. Both disc
versions agree on the available vehicle classes for their common overlays.

| Input | Measurement and use |
|---|---|
| Hero | State 0x7D in `L39_00648C20.c` approaches 0.6 by about 0.04 per tick. Use the unscaled step at 60 Hz for a conservative 36 units/s. Siege, CTF and Deathmatch share the same motion code. |
| Snap | In `d6-w40`, p0 and p1 yielded a maximum 35.10245-unit correction in under 100 ms. Exclude scripted warp routes. Add the six-unit correction in `L39_00662C90.c` and round up to 42. |
| Vehicle | `L39_00543AA8.c` separates by five units. Allow that every four ticks plus foot travel, or 111 units/s, with a further five on overlays 43 and 53 for their distinct bounce. Unknown vehicle classes suspend movement comparisons. |
| Knockback | `L39_00626D38.c` applies a 0.066 impulse. Permit the immediate correction and add four units/s in the following window. |
| Health | `func_L39_00628428` initializes 15 HP. Allow death at zero and healing up to 15. Check nonfinite or out-of-range HP independently. |
| Trigger | Across p0 and p1 logs, 42,171 increasing intervals for weapon 1 had a 236 ms minimum. The local lead was 83 ms. Use the faster of the observed and table rates, allow twice that rate and two 60 Hz ticks of jitter. |
| Damage | Allow four times the higher primary or secondary table value, with a floor of one full life. Ignore damage without a measured weapon record. |

Horizontal speed requires two consecutive one-second windows above the limit,
with a correction margin and at least the time represented by the simulated
ticks. Displacement tests one 3D step. Both allow the stock 126 ms or the
port's 500 ms freshness window under delay. Loss, a vehicle change, reliable
placement, death or respawn reset comparisons for 500 ms, plus the gadget
event lead ceiling (1000 ms) when delayed. The 3000 ms host stall and 7200 ms
remote lag-out thresholds are shared with `mp_fixes.c`. A still-attached hero
can be stale. The observer uses monotonic elapsed time for its own windows.

## False-positive budget and verification

The regression budget is **zero flags in the held-out run and no more than
one unexpected flag per 100,000 normal observations**. The `rac3_mp_fairplay`
CTest on this revision saw **0 / 197,862**. The held-out p2 view of slot 0 in
`d6-w40` contributed 811 positions over 82,040 ms and 34 actual shot stamps.
Position is sampled at about 10 Hz plus every step over one unit. HP and ammo
in this replay are fixtures. Synthetic cases contributed 192,000 observations
across 16 overlays and three modes, 4,000 weapon observations, 1,050 vehicle
observations and one explicit legal placement. Separate positive controls
exercise each of the six flags, guest memory immutability, wraparound, queue
pressure and a 61-row claim. The test prints its count and fails on any
unexpected flag.

These observations are correlated. The available logs contain no occupied
vehicle runs and only weapon 1 has recorded successful intervals. The other
weapon, vehicle and map limits are conservative code-derived envelopes.
The count measures regression coverage and cannot predict a live player-hour
rate. Keep the score advisory. Collect actual vehicle, aim, rapid fire, launch,
knockback, death, teleport and packet-loss routes on both releases before
using any score for admission.

Set `OPENRAC_RAC3_NET_LOG=1`. Count `fair_generation`, `fair_watch`,
`fair_claim` and `fair_drop` by client, slot and UID. During migration
expect the new generation before any more claims and an observer change for
every peer. A normal run should have zero claims. With a controlled anomalous
trace check one incident per subject per minute, the exact trigger at age
zero and no change to outcomes. With old endpoints expect no new opcodes.
