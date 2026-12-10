git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
c one; c two; c three; c four
git notes merge --abort; echo rc=$?
git notes merge --commit; echo rc=$?
git notes merge --commit x; echo rc=$?
git notes merge --abort --commit; echo rc=$?
git notes add -m base HEAD~3; git notes add -m base2 HEAD~2; git notes add -m base3 HEAD~1
git notes --ref x merge commits
git notes add -f -m "mine" HEAD~3; git notes remove HEAD~2; git notes add -m l1 HEAD
git notes --ref x add -f -m "theirs" HEAD~3; git notes --ref x add -f -m "t2" HEAD~2; git notes --ref x add -m t1 HEAD; git notes --ref x remove HEAD~1
git notes merge -q x; echo rc=$?
git cat-file -p NOTES_MERGE_PARTIAL
git cat-file -p 'NOTES_MERGE_PARTIAL^{tree}'
ls .git/NOTES_MERGE_WORKTREE; head .git/NOTES_MERGE_WORKTREE/*
git reflog -1 --format=%gs NOTES_MERGE_PARTIAL
git notes merge --abort; echo rc=$?
ls .git | grep NOTES
git notes merge -v -v x; echo rc=$?
git notes merge --commit -v; echo rc=$?
git cat-file -p refs/notes/commits | tail -n +3
git notes list
git reflog -2 --format=%gs refs/notes/commits
git notes --ref x merge commits; echo rc=$?
git cat-file -p refs/notes/other 2>&1
git notes --ref y add -m y HEAD
git notes --ref z add -m z HEAD~1
git notes --ref y merge -v z; echo rc=$?
git cat-file -p refs/notes/y | tail -n +3 | cat -A
git notes --ref empty merge emp2; echo rc=$?
git notes merge refs/heads/master; echo rc=$?
git notes --ref refs/heads/master merge x; echo rc=$?
