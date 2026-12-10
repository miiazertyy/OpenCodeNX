git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
c one; c two; c three; c four
git notes add -m "base1" HEAD~3
git notes merge foo; echo rc=$?
git notes --ref other add -m o1 HEAD~2
git notes merge other; echo rc=$?
git notes merge -v other; echo rc=$?
git notes list
git log --format='%h %s' refs/notes/commits
git notes --ref x add -m x1 HEAD~1
git notes --ref x merge commits; echo rc=$?
git notes --ref x list
git notes merge x; echo rc=$?
git notes list
git log --format='%h %s %p' refs/notes/commits
git notes add -f -m "mine" HEAD~3
git notes --ref x add -f -m "theirs" HEAD~3
git notes --ref x add -m "x only" HEAD
git notes add -m "c only" HEAD~2 2>/dev/null || git notes add -f -m "c only" HEAD~2
git notes merge -s ours x; echo rc=$?
git notes show HEAD~3; git notes list
git log -1 --format='%s%n%b' refs/notes/commits
git update-ref refs/notes/commits refs/notes/commits~1
git notes merge -s theirs -v x; echo rc=$?
git notes show HEAD~3
git update-ref refs/notes/commits refs/notes/commits~1
git notes merge -s union -v x; echo rc=$?
git notes show HEAD~3
git update-ref refs/notes/commits refs/notes/commits~1
git notes merge -s cat_sort_uniq x; echo rc=$?
git notes show HEAD~3
git update-ref refs/notes/commits refs/notes/commits~1
git notes merge -s bogus x; echo rc=$?
git notes merge x; echo rc=$?
ls .git/NOTES_MERGE_WORKTREE; cat .git/NOTES_MERGE_WORKTREE/*; cat .git/NOTES_MERGE_REF .git/NOTES_MERGE_PARTIAL
git notes merge x; echo rc=$?
git notes add -f -m zz HEAD; echo rc=$?
git notes merge --commit; echo rc=$?
git notes show HEAD~3
git log -1 --format='%s%n%b%n%p' refs/notes/commits
ls .git | grep NOTES
