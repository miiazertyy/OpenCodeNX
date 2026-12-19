# OpenCodeNX Dev Build

A small homebrew app for the builds between releases. Start it from the
Homebrew Menu, and it:

0. updates itself: when a newer `OpenCodeNX-DevBuild` is out (from a later
   commit of `main`), it downloads it, puts it in its own place, starts it,
   and the new one goes on from step 1;
1. asks GitHub for the newest build of `main` (the
   [build workflow](https://github.com/miiazertyy/OpenCodeNX/actions/workflows/build.yml)'s
   `OpenCodeNX-dev-<commit>` artifacts) and shows its commit, when it was
   made and whether its checks passed;
2. downloads its zip and checks it against the SHA-256 GitHub gives for it;
3. unpacks `OpenCodeNX.nro` from it (checking its CRC-32, its size, its NRO
   header and that it is the version GitHub named) while the rest is still
   downloading, and puts it in place of
   `/switch/OpenCodeNX/OpenCodeNX.nro` (or `/switch/OpenCodeNX.nro` when that's
   where it is);
4. starts OpenCodeNX.

When the newest build is on the SD card already, it starts OpenCodeNX
straight away. It asks first only when the build's checks failed on GitHub.
**B** stops a download, and when GitHub can't be reached, **A** starts the
copy already on the SD card.

Releases don't need it: OpenCodeNX's own updater (**+ › Updates**) offers them.
The Dev Build is never in a release. It is an artifact of the build workflow,
`OpenCodeNX-DevBuild`.

## Getting it

Download `OpenCodeNX-DevBuild.zip` from a build of `main`, or from
[nightly.link](https://nightly.link/miiazertyy/OpenCodeNX/workflows/build.yml/main/OpenCodeNX-DevBuild.zip)
without signing in to GitHub. Unzip it, and put `OpenCodeNX-DevBuild.nro` in
`/switch/OpenCodeNX-DevBuild/` on the SD card. It gets a folder of its own
because the Homebrew Menu lists one app per folder.

## Where the download comes from

GitHub lists its builds to anyone, but gives an artifact's zip only to someone
signed in. So the zip comes through [nightly.link](https://nightly.link), a
free service that serves the artifacts of public repositories. The SHA-256
check means the zip is the one GitHub made, whoever passes it on.

With a GitHub token in `/switch/OpenCodeNX/github-token.txt` (a fine-grained
token with no permissions is enough for a public repository), the zip comes
straight from GitHub instead. Without a token, GitHub answers 60 requests an
hour per address, and each start uses two (three when the Dev Build updates
itself first).

## How it downloads fast

The zip comes into memory, not onto the SD card. The first request asks for
its first 256 KB and follows nightly.link (or GitHub) to GitHub's storage,
which sends files in parts: the rest then comes in 2 MB parts over four
connections at once, each on its own CPU core (the console's TLS is what
limits one connection), with the TLS session shared between them and the
CPU boosted while it lasts. A part that breaks is asked for again from
where it stopped. When a server sends no parts, all of it comes over the
one connection. `OpenCodeNX.nro` is unpacked to the SD card in 1 MB writes
as the zip comes in, and nothing is installed until the zip's SHA-256, the
NRO's CRC-32 and its size all match. At the end it shows how long it took.

## Building it

```bash
make -C devbuild
```

It needs devkitPro with `switch-curl` and `switch-zlib`. The code that finds,
downloads, checks and unpacks the build is in `source/devbuild.cpp`, which
the host tests run against a pretend GitHub (`dev_build_nro` in
`tests/test_main.cpp`). `source/main.cpp` is its screen.
