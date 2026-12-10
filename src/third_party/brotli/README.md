# Brotli 1.1.0

The files here are Brotli by the Brotli authors (Google), version 1.1.0:
its C library (`c/common`, `c/dec`, `c/enc`, `c/include`) from the Python
package's source, https://files.pythonhosted.org/packages/2f/c2/f9e977608bdf958650638c3f1e28f85a1b075f075ebbe77db8555463787b/Brotli-1.1.0.tar.gz
(SHA-256 81de08ac11bcb85841e440c13611c00b67d3bf82698314928d0b676362546724),
which has the same C sources as the 1.1.0 release, under the MIT License
(see `LICENSE`). Node 22 has this version (`process.versions.brotli`).
`c/tools`, the Python binding and the tests are left out.

nxsh runs it under `node`'s `zlib` (`src/core/nxsh_js.cpp`). The changes,
each marked `OpenCodeNX` in the source, keep the static tables out of the
app (about 400 KB):

* Built with `BROTLI_EXTERNAL_DICTIONARY_DATA` and
  `OC_BROTLI_RUNTIME_TABLES`. `BrotliGetDictionary()` (`c/common/dictionary.c`)
  makes the tables the first time it is called, under a lock
  (`c/common/oc_tables.c`, new): the RFC 7932 dictionary and the
  encoder's hash table on it (`c/enc/dictionary_hash.c`) are inflated from
  a deflated copy (`c/common/oc_tables_data.h`, made by `oc_pack.py`), and
  the encoder's lookup table (`c/enc/static_dict_lut.h`) is built from the
  dictionary, by the rule of `BuildDictionaryLut()` in `c/enc/encoder_dict.c`.
* `c/enc/dictionary_hash.h`, `c/enc/dictionary_hash.c` and
  `c/enc/static_dict_lut.h`: with `OC_BROTLI_RUNTIME_TABLES`, those tables
  are declared, not defined, and are not `const`. Brotli's own tables stay
  in the source, for `oc_pack.py`.

`oc_pack.py` reads the tables in Brotli's sources as text, checks the rule
for the lookup table against Brotli's own, and writes
`c/common/oc_tables_data.h` with the CRC-32 of each table; the unit test
`nxsh_node_brotli` checks the tables made at first use against them. Run
it again after updating Brotli: `python3 -I oc_pack.py`.
