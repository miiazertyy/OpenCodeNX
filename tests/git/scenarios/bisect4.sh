git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; echo "$1" >> "${2:-log}"; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
for i in 1 2 3; do c "m$i"; done
git checkout -q -b side HEAD~1; for i in 1 2 3; do c "s$i" slog; done
git checkout -q master; for i in 4 5 6; do c "m$i"; done
d="2026-12-01T10:50:00+0100"; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git merge -q --no-edit side; c m7
git log --oneline --graph
echo "== good on side, bad on master before merge"
git bisect start master~2 side; echo "rc=$?"; git bisect log | tail -2; git bisect good; echo "rc=$?"; git bisect bad; echo "rc=$?"; git bisect reset
echo "== merge base is bad"
git bisect start master~2 side; git bisect bad; echo "rc=$?"; git bisect reset
echo "== bad merge base, new/old"
git bisect start --term-new=new --term-old=old master~2 side; git bisect new; echo "rc=$?"; git bisect reset
git bisect start --term-new=broken --term-old=fine master~2 side; git bisect broken; echo "rc=$?"; git bisect reset
echo "== good after bad"
git bisect start side~2 side; echo "rc=$?"; git bisect reset
echo "== across the merge"
git bisect start master master~6; echo "rc=$?"; git bisect good; git bisect bad; git bisect good; git bisect bad; echo "rc=$?"; git bisect reset
echo "== first-parent"
git bisect start --first-parent master master~6; echo "rc=$?"; ls .git/BISECT_FIRST_PARENT && cat .git/BISECT_FIRST_PARENT | od -c | head -2; git bisect log; git bisect good; git bisect bad; git bisect good; echo "rc=$?"; git bisect reset
echo "== paths"
git bisect start master master~6 -- slog; echo "rc=$?"; git bisect good; git bisect bad; echo "rc=$?"; git bisect reset
git bisect start master~1 master~2 -- slog; echo "rc=$?"; git bisect reset
git bisect start master~1 master~3 -- nothing; echo "rc=$?"; git bisect reset
echo "== only bad"
git bisect start; git bisect bad master~4; git bisect next; echo "rc=$?"; git bisect reset
echo "== skip"
git bisect start master master~6; git bisect skip; git bisect skip; git bisect skip; echo "rc=$?"; git bisect log | grep -c skip; git bisect skip master~3..master; echo "rc=$?"; git bisect good; git bisect skip; git bisect skip;  echo "rc=$?"; git bisect reset
