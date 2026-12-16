# Zstandard 1.5.7

The library part of Zstandard 1.5.7
(https://github.com/facebook/zstd/releases/tag/v1.5.7,
`zstd-1.5.7.tar.gz`, sha256
`eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3`), under
the BSD licence in `LICENSE` (Zstandard is dual-licensed BSD or GPLv2;
OpenCodeNX uses it under the BSD licence).

Only `lib/zstd.h`, `lib/zstd_errors.h`, `lib/zdict.h`, `lib/common`,
`lib/compress` and `lib/decompress` are here, unchanged. The Switch build
compiles them for size (`-Os`, `ZSTD_NO_INLINE`) without the legacy
formats or multithreading, so `zstdmt_compress.*`, `pool.c`,
`threading.c`, `legacy/`, `dictBuilder/`, `deprecated/` and
`huf_decompress_amd64.S` are left out. These options change neither the
compressed bytes nor what can be decompressed, except the pre-1.0 (v0.5
to v0.7) frames.

The host build uses the system's libzstd when it is installed.
