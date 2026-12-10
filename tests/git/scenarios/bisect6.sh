git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; echo "$1" >> "${2:-log}"; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
for i in 1 2 3 4 5; do c "c$i"; done
git bisect start HEAD HEAD~4 log; echo "[$(cat .git/BISECT_NAMES)]"; git bisect reset
git bisect start HEAD HEAD~4 log f; echo "[$(cat .git/BISECT_NAMES)]"; git bisect reset
git bisect start "it's" '!x'; echo "[$(cat .git/BISECT_NAMES)]"; git bisect log; git bisect reset
git bisect start; git bisect good HEAD~4; git bisect next; echo "rc=$?"; git bisect good HEAD~3 HEAD~2; echo "rc=$?"; git bisect log; git bisect reset
git bisect start --term-good; echo "rc=$?"; git bisect start --term-bad; echo "rc=$?"; git bisect reset
git bisect start --term-good fine --term-bad broken HEAD HEAD~4; git bisect terms; git bisect log; git bisect reset
git bisect start --term-new=a.lock; echo "rc=$?"; git bisect reset
git bisect new; echo "rc=$?"; git bisect terms; git bisect old HEAD~4; git bisect log; git bisect reset
git bisect start HEAD HEAD~4; git bisect skip HEAD~4..HEAD~2 HEAD~1; echo "rc=$?"; git bisect log | grep "^git"; git bisect reset
git bisect start HEAD HEAD~4; git bisect skip HEAD~4..nope; echo "rc=$?"; git bisect reset
git bisect start HEAD HEAD~4; git bisect good; git bisect reset HEAD~2; git branch; git checkout -q master
git bisect start HEAD HEAD~4; git bisect bad; git bisect bad; git bisect good; git bisect good; git bisect log | tail -3; echo "rc=$?"; git bisect reset
git bisect start HEAD~1 HEAD~4; git bisect bad HEAD; git bisect good HEAD; echo "rc=$?"; git bisect reset
