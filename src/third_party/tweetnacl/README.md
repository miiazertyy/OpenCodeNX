# TweetNaCl 20140427

Ed25519 signatures and X25519 for libssh2 (src/third_party/libssh2/src/mbedtls_oc.c:
ssh-ed25519 keys, curve25519-sha256) and `ssh-keygen`, from
https://tweetnacl.cr.yp.to/20140427/ (`tweetnacl.c`, `tweetnacl.h`),
unchanged. TweetNaCl is by Daniel J. Bernstein, Wesley Janssen, Tanja Lange,
Peter Schwabe, Matthew Dempsky and Sjaak Smetsers, and is in the public
domain.

It is compiled with `randombytes` renamed to `oc_nacl_randombytes`, which
mbedtls_oc.c defines on Mbed TLS's random generator.
