git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; echo "$1" >> "${2:-log}"; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
for i in 1 2 3 4 5 6 7 8 9 10 11 12; do c "c$i"; done
git bisect start --term-old=fast --term-new=slow HEAD HEAD~11; echo "rc=$?"
git bisect terms; echo "rc=$?"
git bisect terms --term-good; git bisect terms --term-bad; git bisect terms --term-old; git bisect terms --term-new; git bisect terms --foo; echo "rc=$?"
git bisect good; echo "rc=$?"
git bisect bad; echo "rc=$?"
git bisect fast; echo "rc=$?"
git bisect skip; echo "rc=$?"
git bisect skip HEAD~1 HEAD~2; echo "rc=$?"
git bisect visualize --oneline; echo "rc=$?"
git bisect view --stat -1; echo "rc=$?"
git bisect slow; echo "rc=$?"
git bisect log > ../bl; git bisect reset; echo "rc=$?"
git bisect replay ../bl; echo "rc=$?"
git bisect reset HEAD~3; echo "rc=$?"; git log --oneline -1; git status | head -1
git checkout -q master
git bisect start --term-good=a --term-bad=b; git bisect terms; git bisect b; git bisect a HEAD~4; git bisect a; git bisect b; git bisect a; git bisect a;  echo "rc=$?"; git bisect log | tail -3; git bisect reset
git bisect start --term-new=good; echo "rc=$?"
git bisect start --term-old=bad --term-new=good; echo "rc=$?"
git bisect start --term-old=x --term-new=x; echo "rc=$?"
git bisect start --term-old=skip; echo "rc=$?"
git bisect start --term-new=new --term-old=old HEAD HEAD~2; echo "rc=$?"; git bisect new; git bisect terms; git bisect reset
git bisect start --term-old=bad; echo "rc=$?"
git bisect reset
