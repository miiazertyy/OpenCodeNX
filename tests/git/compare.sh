#!/bin/bash
# Runs git scenarios twice, with the host's git and with nxsh's git, and diffs
# what they print. Both runs get the same dates, user and settings, so the
# output should match byte for byte.
#
#   tests/git/compare.sh                      every scenario, one line each
#   tests/git/compare.sh tests/git/scenarios/wt1.sh   one scenario, with its diff
#
# Environment: N=<diff lines to show> (60), T=<timeout in seconds> (120),
# OPENCODENX=<binary> (build/opencodenx). Scenarios that talk to
# 127.0.0.1:18765 get a local git http-backend (tests/git/http_server.py).
# Outputs are left in $OUT (a temp folder, printed at the end).
set -u
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
bin=${OPENCODENX:-$top/build/opencodenx}
[ -x "$bin" ] || { echo "build $bin first (cmake --build build -j8)"; exit 1; }
OUT=${OUT:-$(mktemp -d)}
R=$(mktemp -d)        # the SD card root nxsh runs on; its git works in /gw
pre='export GIT_AUTHOR_DATE="2026-12-01T10:00:00+0100" GIT_COMMITTER_DATE="2026-12-01T10:00:00+0100"
git config --global user.name "Ada Lovelace"; git config --global user.email ada@example.com
git config --global init.defaultBranch master
'
SP=
serve() {   # serve DIR over smart HTTP on 127.0.0.1:18765
  python3 -I "$here/http_server.py" 18765 "$1" > "$OUT/http.log" 2>&1 &
  SP=$!
  curl -s --noproxy '*' --retry-connrefused --retry 50 --retry-delay 0 -o /dev/null http://127.0.0.1:18765/
}
unserve() { [ -n "$SP" ] && { kill "$SP"; wait "$SP" 2>/dev/null; SP=; }; }
trap unserve EXIT

one() {   # one SCENARIO -> SAME, or DIFF and the diff
  local scen name http=0 D
  scen=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
  name=$(basename "$scen" .sh)
  grep -q '127.0.0.1:18765' "$scen" && http=1
  D=$(mktemp -d); mkdir -p "$D/home" "$D/w"
  [ $http = 1 ] && serve "$D/w"
  ( cd "$D/w" && unset GIT_EDITOR http_proxy HTTP_PROXY https_proxy HTTPS_PROXY all_proxy ALL_PROXY
    HOME=$D/home GIT_CONFIG_NOSYSTEM=1 TZ=UTC LC_ALL=C TERM=dumb timeout "${T:-120}" bash -c "$pre$(cat "$scen")" ) > "$OUT/$name.host" 2>&1
  unserve
  [ $http = 1 ] && serve "$R/gw"
  ( cd "$top" && TZ=UTC timeout "${T:-120}" env -u http_proxy -u HTTP_PROXY -u https_proxy -u HTTPS_PROXY -u all_proxy -u ALL_PROXY \
      "$bin" --root "$R" sh "rm -f ~/.gitconfig ~/.git-credentials; rm -r /gw 2>/dev/null; mkdir -p /gw; cd /gw; $pre$(cat "$scen")" ) > "$OUT/$name.our" 2>&1
  unserve
  sed -i "s|$D/w|/gw|g; s|$D/home|~|g" "$OUT/$name.host"
  if diff "$OUT/$name.host" "$OUT/$name.our" > "$OUT/$name.diff"; then
    echo "$name: SAME"
  else
    echo "$name: DIFF ($(grep -c '^[<>]' "$OUT/$name.diff") lines)"
    [ "${N:-60}" -gt 0 ] && head -"${N:-60}" "$OUT/$name.diff"
  fi
}

if [ $# = 0 ]; then
  N=${N:-0}
  for f in "$here"/scenarios/*.sh; do one "$f"; done
else
  for f in "$@"; do one "$f"; done
fi
echo "outputs: $OUT"
