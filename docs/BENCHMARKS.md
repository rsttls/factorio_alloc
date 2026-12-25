# Benchmarks

[Back to README](../README.md)

## Release results

Pending completion of release benchmarks. No final recommended flag combinations have been selected.

## Running your own benchmarks

Use the same save, game version and mods for each configuration. Repeat measurements and compare simulation checksums—`--benchmark` prints the checksum on each run, and it should match Vanilla identically.

### Vanilla

```bash
./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```

### Default falloc

```bash
LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```

### Optional optimizations

```bash
FA_HUGE_TEXT=2 FA_CB_OPT=2 FA_STATS=1 \
  LD_PRELOAD=/absolute/path/to/libfactorio_alloc.so \
  ./bin/x64/factorio --benchmark save.zip --benchmark-ticks 2000 --benchmark-runs 3
```

These flags are examples, not recommendations. Test features individually and in combination. Keep CPU power settings and background load consistent, and use enough ticks to obtain stable results.