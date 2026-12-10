# git against host git

nxsh's `git` is checked by running the same scenario with the host's git
(2.43 in CI's Ubuntu) and with OpenCodeNX's, then diffing what they print.
Both runs get fixed dates (`2026-12-01T10:00:00+0100`), the user
"Ada Lovelace", `init.defaultBranch master`, `TZ=UTC` and `TERM=dumb`, so the
output should match byte for byte.

```bash
cmake --build build -j8
tests/git/compare.sh                              # every scenario, one line each
tests/git/compare.sh tests/git/scenarios/wt1.sh   # one scenario, with its diff
```

A scenario is a bash script in `scenarios/`, run in an empty folder (`/gw`
for nxsh). Scenarios that use `127.0.0.1:18765` get a local smart-HTTP
server (`http_server.py`, running the host's `git http-backend`).

These differ on purpose, and are the only differences today:

* `ar2`: `git archive --remote` is refused (no upload-archive here).
* `oc2`: host git prints two extra errors for a missing blob.
* `r4`: a merge message holds the remote's real path, which differs between
  the two runs, so the merge's hash differs (the harness, not git).
* `zz`: `git archive --format=zip` compresses a little better.

When a git feature is added, add a scenario, make it print `SAME`, and put
the host's output for one of them in a `nxsh_git_*` test in
`tests/test_main.cpp`.
