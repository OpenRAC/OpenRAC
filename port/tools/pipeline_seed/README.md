# pipeline_seed

Makes the pipeline seed: the Vulkan pipeline keys of the project's own runs, built into the
program so a first run makes them ahead (`pipeline-seed` in docs/port/RENDER_PERF.md).

A Vulkan run saves its keys beside its pipeline cache, as `vulkan_pipelines_*.bin.manifest` in the
cache folder. Merge the manifests of runs on several devices into the seed file:

```sh
# From the top of OpenRAC.
python3 port/tools/pipeline_seed/seed.py merge port/polaris/backends/vulkan/pipelines/pipeline_seed.manifest RUN.manifest...
python3 port/tools/pipeline_seed/seed.py show port/polaris/backends/vulkan/pipelines/pipeline_seed.manifest
python3 -m unittest discover -s port/tools/pipeline_seed -v   # its tests
```

Record every level of every game, with Enhanced and without: what the seed does not name is made
later, at the level that needs it.

Make the seed again after a shader change: keys name their programs by a hash of the SPIR-V,
so an old seed's keys stop matching (they do no harm).
