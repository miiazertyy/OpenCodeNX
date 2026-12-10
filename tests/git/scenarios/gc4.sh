git init -q r; cd r
n=0; c() { n=$((n+1)); d="2026-12-01T10:$(printf %02d $n):00+0100"; echo $n > f; git add f; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m c$n; }
c; c; c; git reset -q --hard HEAD~1; c
git reflog | cat
git reflog expire --dry-run --verbose --expire-unreachable=now HEAD
git reflog expire --expire-unreachable=now --all; git reflog | cat; git reflog show master | cat
git reflog delete HEAD@{1}; echo rc=$?; git reflog | cat
git reflog delete --rewrite master@{0}; git reflog show master | cat; cat .git/logs/refs/heads/master | cut -c1-82
git reflog delete nope@{0}; echo rc=$?
git reflog delete master; echo rc=$?
git reflog expire --expire=now nope; echo rc=$?
git reflog expire --expire=now master; git reflog show master | cat; echo rc=$?
git worktree add -q ../wt HEAD~1
echo w > ../wt/w; git -C ../wt add w
git prune -n | cut -c1-40
git -C ../wt fsck; echo rc=$?
git -C ../wt prune -n
git -C ../wt checkout -q --detach HEAD; git branch -D -q -f master 2>/dev/null; git -C ../wt reset -q HEAD
git fsck --no-reflogs; echo rc=$?
