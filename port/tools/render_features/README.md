# render_features

A list of every render feature of each game, and a report of the ones the port does not draw
as the PS2 does yet. Missing effects (a tree that does not sway, a lamp that does not glow) show
up here before a player finds them.

- [features.tsv](features.tsv): one row per game and feature: where it comes from (`data`, `proc`
  or `gs`), how far the port draws it (`drawn`, `partial`, `missing`, `off`, `unknown`) and where.
- The extractor counts the `data` features each level uses (`extractor/render_features.py`, the
  manifest's `stats.render_features`).
- [report.py](report.py) reads extracted levels and the table, and lists per game what is not
  drawn yet, with the levels that use it.

```sh
# From the top of OpenRAC.
python3 port/tools/render_features/report.py build/ntsc-levels/level_*          # the report
python3 port/tools/render_features/report.py --check build/ntsc-levels/level_*  # exit 1 on a feature the table lacks
python3 -m unittest discover -s port/tools/render_features -v                    # its tests
```

A new feature the extractor counts needs a row for each game that has it, or `--check` fails.
Fixing a feature means changing its status here in the same change.
