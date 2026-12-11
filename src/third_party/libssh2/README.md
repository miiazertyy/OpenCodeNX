# libssh2 1.11.1

The SSH library under OpenCodeNX's `ssh`, `scp`, `sftp` and `ssh-keyscan`
(src/core/nxsh_ssh.cpp, src/core/nxsh_sftp.cpp); `ssh-keygen`
(src/core/nxsh_sshkey.cpp) uses its bcrypt_pbkdf for passphrases. From the
release tarball
`libssh2-1.11.1.tar.gz` (https://libssh2.org/download/, SHA-256
d9ec76cbe34db98eec3539fe2c899d26b0c837cb3eb466a56b0f109cabf658f7): its
`include/` and the `src/` files the Mbed TLS build uses. BSD-3-Clause: see
COPYING.

It runs on the app's Mbed TLS (src/third_party/mbedtls). What OpenCodeNX
changed or added:

- `src/libssh2_config.h` is OpenCodeNX's, in place of the one libssh2's
  CMake or configure script writes.
- `src/mbedtls_oc.c` is new, compiled at the end of `src/mbedtls.c`: what the
  Mbed TLS backend lacked. That is ssh-ed25519 keys and signatures and
  curve25519-sha256 (on TweetNaCl, src/third_party/tweetnacl),
  aes128-gcm/aes256-gcm@openssh.com, and CBC that works (the backend set the
  direction backwards and left padding on). It also reads private keys in
  OpenSSH's own format for RSA as well as ECDSA and Ed25519, and Ed25519
  keys in PKCS#8. It works out the public key of any private key (the backend
  only did it for RSA keys in PEM, and wrote it wrongly). Key files are read
  with stdio.
- `src/mbedtls.h` points those functions at `mbedtls_oc.c` and turns on
  `LIBSSH2_ED25519` and `LIBSSH2_AES_GCM`. `src/mbedtls.c` leaves out its
  three functions that use Mbed TLS's file functions (which this Mbed TLS
  is built without) and includes `mbedtls_oc.c`. `src/channel.c` keeps the
  server's reason when it refuses a channel ("Connection refused"), as
  OpenSSH prints it. `src/session.c` and `include/libssh2.h` add
  `libssh2_session_pump()`, which reads and handles what the server sent
  when there is no channel call to make (ssh -N serving port forwards).
  Each change is marked "OpenCodeNX".

The Switch build compiles these files into objects with an `ssh2_` prefix,
because five of them share a name with one of the app's files or Mbed TLS's.
