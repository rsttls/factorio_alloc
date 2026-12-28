# Building and testing

[Back to README](../README.md)

## Building

Use the `2.1.28` branch only with Factorio 2.1.28 on x86-64 Linux. From the repository root, build with GCC, GNU Make and glibc.

```bash
make            # libfactorio_alloc.so, optimized for the build machine
make portable   # libfactorio_alloc_portable.so, targeting baseline x86-64
```

The native build uses `-march=native`. The portable build defaults to `-march=x86-64` and can run without AVX2 or BMI2. Runtime checks enable the energy hooks only when AVX2 is available and the radar hooks only when BMI2 is available. The game and glibc must also support the target system.

To target a newer CPU level explicitly, run `make -B portable PORTABLE_ARCH=x86-64-v3`. Use `make -B portable` to return to the baseline. The `-B` forces a rebuild when changing flags. The chosen CPU level applies to the whole library, including startup.

Follow the [launch instructions](../README.md#quick-start) to use the default preset. Set `FA_ALL_OPT=0` for the core allocator alone. If you built the portable library, substitute `libfactorio_alloc_portable.so` in the launch command.

## Testing

The source modules in `src/` are compiled through `factorio_alloc.c`. Run `make test` for the quick suite, `make -C tests opts` for the control behavior, energy, entity and radar tests, or `make -C tests full` for the extended randomized suite. These suites run offline.

Use `make test-factorio` for the opt-in [Factorio 2.1.28 correctness checks](../tests/README.md#factorio-2128-correctness-checks). It downloads the official Linux headless archive into a private temporary directory, verifies its SHA-256 digest and removes the download and extracted game on exit. You can also run the checks against a local installation. See [tests/README.md](../tests/README.md) for requirements and additional suites.
