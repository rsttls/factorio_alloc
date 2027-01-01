# Building and testing

[Back to README](../README.md)

## Building

Use the `2.1.28-experiemental` branch only with Factorio 2.1.28 on x86-64 Linux. From the repository root, build with GCC, GNU Make and glibc.

```bash
make            # libfactorio_alloc.so, optimized for the build machine
make portable   # libfactorio_alloc_portable.so, targeting x86-64-v3
```

The native build uses `-march=native`. The portable build defaults to `-march=x86-64-v3`. To target another CPU level explicitly, run `make -B portable PORTABLE_ARCH=x86-64` (the `-B` forces a rebuild when changing flags). Runtime checks enable the energy hooks only when AVX2 is available and the radar hooks only when BMI2 is available. The game and glibc must also support the target system.

`FA_EN_V128=1` builds the electric network code with two 128-bit halves instead of 256-bit vectors. Results are the same bit for bit. On an i7-12700KF, 256-bit floating point appears to lower the clock for everything else, and this build was faster there. See Exp 55 in [EXPERIMENTS.md](../EXPERIMENTS.md).

```bash
make -B CFLAGS="-O3 -march=native -Wall -Wextra -Werror -DFA_EN_V128=1"
```

Follow the [launch instructions](../README.md#quick-start) to enable `FA_ALL_OPT=1` (off by default on `2.1.28-experiemental`). If you built the portable library, substitute `libfactorio_alloc_portable.so` in the launch command.

## Testing

The source modules in `src/` are compiled through `factorio_alloc.c`. Run `make test` for the offline test suite. See [tests/README.md](../tests/README.md) for requirements and additional suites.
