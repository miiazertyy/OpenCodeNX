git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; echo "$1" >> "${2:-log}"; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
for i in 1 2 3 4 5 6 7 8; do c "c$i"; done
git bisect; echo "rc=$?"
git bisect foo; echo "rc=$?"
git bisect help; echo "rc=$?"
git bisect -h; echo "rc=$?"
git bisect start --foo; echo "rc=$?"
git bisect start nope; echo "rc=$?"; git bisect log
git bisect start nope --; echo "rc=$?"
git bisect start HEAD nope -- f; echo "rc=$?"
git bisect reset
git bisect start HEAD HEAD~7 -- log; echo "rc=$?"; cat .git/BISECT_NAMES; cat .git/BISECT_START; cat .git/BISECT_TERMS; cat .git/BISECT_EXPECTED_REV; ls .git/refs/bisect; git bisect log
git bisect bad HEAD HEAD~1; echo "rc=$?"
git bisect good nope; echo "rc=$?"
git bisect good HEAD^{tree}; echo "rc=$?"
git bisect next; echo "rc=$?"
git bisect next x; echo "rc=$?"
git bisect log x; echo "rc=$?"
git bisect terms a b; echo "rc=$?"
git bisect reset a b; echo "rc=$?"
git bisect reset nope; echo "rc=$?"
git bisect replay; echo "rc=$?"
git bisect replay nofile; echo "rc=$?"
git bisect run; echo "rc=$?"
git bisect run sh -c 'grep -q c6 log && exit 1; exit 0'; echo "rc=$?"
git bisect log
git bisect reset
git checkout -q HEAD~2; git bisect start; git status; git branch; git bisect bad; git bisect good HEAD~3; git branch; git bisect reset; git status | head -1
git checkout -q master
git bisect start --no-checkout HEAD HEAD~7; echo "rc=$?"; git rev-parse HEAD BISECT_HEAD; git status | head -3; git bisect good; git bisect bad; git bisect run sh -c 'git show BISECT_HEAD:log | grep -q c3 && exit 1; exit 0'; git bisect reset; git status | head -2
