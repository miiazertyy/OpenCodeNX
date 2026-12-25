# OpenCodeNX Dev Installer

A small homebrew app for the builds between releases. Start it from the
Homebrew Menu, and it:

0. updates itself: when a newer `OpenCodeNX-DevInstaller` is out (from a later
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
copy already on the SD card, **X** tries again and **Y** asks for a GitHub
token.

Its screen looks like OpenCode: the OpenCode wordmark on OpenCode's dark
theme, JetBrains Mono (the font the app uses), the newest build in a square
panel with a bar down its left side, a progress bar with the speed under it,
coloured notes for what happened, and the keys along the bottom.

It used to be called the Dev Build. A Dev Build that updates itself gets
the Dev Installer (the build workflow also keeps it under the old name,
`OpenCodeNX-DevBuild`, for 30 days), which then moves itself to
`/switch/OpenCodeNX-DevInstaller/`. When the old
`/switch/OpenCodeNX-DevBuild/OpenCodeNX-DevBuild.nro` is on the SD card next
to the Dev Installer, the Dev Installer takes it off, so the Homebrew Menu
lists one of them.

Releases don't need it: OpenCodeNX's own updater (**+ › Updates**) offers them.
The Dev Installer is never in a release. It is an artifact of the build workflow,
`OpenCodeNX-DevInstaller`.

## Getting it

Download `OpenCodeNX-DevInstaller.zip` from a build of `main`, or from
[nightly.link](https://nightly.link/miiazertyy/OpenCodeNX/workflows/build.yml/main/OpenCodeNX-DevInstaller.zip)
without signing in to GitHub. Unzip it, and put `OpenCodeNX-DevInstaller.nro` in
`/switch/OpenCodeNX-DevInstaller/` on the SD card. It gets a folder of its own
because the Homebrew Menu lists one app per folder.

## Where the download comes from

GitHub lists its builds to anyone, but gives an artifact's zip only to someone
signed in. So the zip comes through [nightly.link](https://nightly.link), a
free service that serves the artifacts of public repositories. The SHA-256
check means the zip is the one GitHub made, whoever passes it on.

nightly.link is sometimes down for every repository at once: it then answers
504 after a minute. The Dev Installer says so (it isn't the console) and
doesn't ask it a second time for the same start: when its own update met it,
it goes straight to **X** to try again or **A** for the copy on the SD card.

### A GitHub token, from your phone

When there's no token on the SD card, the Dev Installer asks for one before
anything else: a screen with the steps and a QR code. The code opens a page
the Dev Installer serves on the local network (port 4100, with a code of
its own in the address), in OpenCode's look:

1. **Make a token on GitHub** opens GitHub's form already filled in: a
   classic token named "OpenCodeNX Dev Installer". Leave every box unticked
   (it then reads public repositories and nothing else) and press
   **Generate token**.
2. Copy it and paste it in the page; **Send to the console**.
3. The console checks it with GitHub (it asks where the newest build's zip
   is, without downloading it) and keeps it in
   `/switch/OpenCodeNX/github-token.txt`.

**A** types it on the console's keyboard instead. **B** goes on without one
this time (it asks again next time), **Y** never asks again (the file
`/switch/OpenCodeNX-DevInstaller/no-token-question.txt`; delete it to be asked
again). When GitHub stops taking the token (it ran out), the Dev Installer
asks for a new one, and **Y** on a failure screen asks for one too.

With a GitHub token in `/switch/OpenCodeNX/github-token.txt` (a fine-grained
token with no permissions is enough for a public repository), the zip comes
straight from GitHub instead. Without a token, GitHub answers 60 requests an
hour per address, and each start uses two (three when the Dev Installer updates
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
make -C devinstaller
```

It needs devkitPro with `switch-curl` and `switch-zlib`. The code that finds,
downloads, checks and unpacks the build is in `source/devinstaller.cpp`, which
the host tests run against a pretend GitHub (`dev_installer_nro` in
`tests/test_main.cpp`). `source/screen.cpp` draws the screen into a picture
without a GPU, so the host tests draw it too (`dev_installer_screen`;
`OCNX_SCREEN_PNG=screen.png ./build/oc_tests dev_installer_screen` keeps a
picture of it), and `source/main.cpp` puts it in libnx's framebuffer.

The fonts are the app's JetBrains Mono (`romfs/fonts`), built into the NRO;
they're under the SIL Open Font License 1.1 (`romfs/fonts/OFL.txt`).
