git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; echo "$1" >> "${2:-log}"; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
for i in 1 2 3 4 5 6 7 8 9 10; do c "c$i"; done
git bisect bad; echo "rc=$?"
git bisect good HEAD; echo "rc=$?"
git bisect log; echo "rc=$?"
git bisect reset; echo "rc=$?"
git bisect start; echo "rc=$?"
git bisect log
git bisect start; echo "rc=$?"
git bisect bad; echo "rc=$?"
git bisect log
git bisect good HEAD~9; echo "rc=$?"
git branch; git status
git bisect bad; echo "rc=$?"
git bisect good; echo "rc=$?"
git bisect bad; echo "rc=$?"
git bisect log; echo "rc=$?"
git bisect bad; echo "rc=$?"
git bisect reset; echo "rc=$?"
git status | head -2; ls .git | grep -i bisect; git for-each-ref refs/bisect
