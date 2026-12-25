# Building and testing

[Back to README](../README.md)

## Building

Build on x86-64 Linux with GCC, GNU Make and glibc:

```bash
make            # libfactorio_alloc.so, optimized for the build machine
make portable   # libfactorio_alloc_portable.so, targeting x86-64-v3
```

The native binary uses `-march=native`. For another CPU, use the portable build or set `PORTABLE_ARCH` to a compatible architecture (for example `x86-64`). When distributing the library, build against a version of glibc compatible with the target system.

The source modules in `src/` are compiled through `factorio_alloc.c`. To build and run the test suite, use `make test`. See [tests/README.md](../tests/README.md) for requirements and additional suites.
