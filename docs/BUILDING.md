# Building and testing

[Back to README](../README.md)

## Building

Build `universal` once for the [supported x86-64 Linux builds](../README.md#compatibility). From the repository root, build with GCC, GNU Make and glibc.

```bash
make            # libfactorio_alloc.so, optimized for the build machine
make portable   # libfactorio_alloc_portable.so, targeting x86-64-v3
```

The native binary uses `-march=native`. The portable build requires an x86-64-v3 CPU by default. For older CPUs, run `make -B portable PORTABLE_ARCH=x86-64`. The `-B` forces a rebuild if the output already exists. Energy hooks still require AVX2 and radar hooks require BMI2. When distributing the library, build against a version of glibc compatible with the target system.

Follow the [launch instructions](../README.md#quick-start) to use the default preset. Set `FA_ALL_OPT=0` for the core allocator alone. If you built the portable library, substitute `libfactorio_alloc_portable.so` in the launch command.

## Testing

The source modules in `src/` are compiled through `factorio_alloc.c`. Run `make test` for the quick suite, `make -C tests opts` for the optimization tests, or `make -C tests full` for the extended randomized suite. All three work offline.

Run `make test-factorio` to download all eight supported headless test releases and compare each one with native Factorio. See [Factorio correctness checks](../tests/README.md#factorio-correctness-checks) for prerequisites and instructions for testing an existing installation.
