# Building and testing

[Back to README](../README.md)

## Building

Build `universal` once for the [supported x86-64 Linux builds](../README.md#compatibility). From the repository root, build with GCC, GNU Make and glibc.

```bash
make            # libfactorio_alloc.so, optimized for the build machine
make portable   # libfactorio_alloc_portable.so, targeting baseline x86-64
```

The native build uses `-march=native`. The portable build defaults to `-march=x86-64` and can run without AVX2 or BMI2. Runtime checks enable the energy hooks only when AVX2 is available and the radar hooks only when BMI2 is available. The game and glibc must also support the target system.

To target a newer CPU level explicitly, run `make -B portable PORTABLE_ARCH=x86-64-v3`. Use `make -B portable` to return to the baseline. The `-B` forces a rebuild when changing flags. The chosen CPU level applies to the whole library, including startup.

Follow the [launch instructions](../README.md#quick-start) to use the default preset. Set `FA_ALL_OPT=0` for the core allocator alone. If you built the portable library, substitute `libfactorio_alloc_portable.so` in the launch command.

## Testing

The source modules in `src/` are compiled through `factorio_alloc.c`. Run `make test` for the quick suite, `make -C tests opts` for the optimization tests, or `make -C tests full` for the extended randomized suite. All three work offline.

Run `make test-factorio` to download all eight supported headless test releases and compare each one with native Factorio. With QEMU user-mode emulation installed, this also checks the portable library's energy and radar hooks with AVX2 and BMI2 independently enabled and disabled. See [Factorio correctness checks](../tests/README.md#factorio-correctness-checks) for prerequisites and instructions for testing an existing installation.
