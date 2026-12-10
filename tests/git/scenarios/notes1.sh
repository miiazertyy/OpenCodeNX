git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
c one; c two; c three
git notes; echo rc=$?
git notes list; echo rc=$?
git notes show; echo rc=$?
git notes add -m "first note"; echo rc=$?
git notes add -m "again"; echo rc=$?
git notes; git notes list HEAD; git notes show
git rev-parse refs/notes/commits; git cat-file -p refs/notes/commits; git cat-file -p 'refs/notes/commits^{tree}'
git log -1
git log -1 --oneline
git log -1 --format=%N
git log -1 --format='[%N]'
git notes add -f -m "forced" -m "second para"; echo rc=$?
git notes show
git log -2 --format=fuller
git notes append -m "appended"; echo rc=$?
git notes show
git notes append -m "a1" HEAD~1; echo rc=$?
git notes list
git notes copy HEAD HEAD~2; echo rc=$?
git notes copy HEAD HEAD~2; echo rc=$?
git notes copy -f HEAD HEAD~2; echo rc=$?
git notes remove HEAD~1; echo rc=$?
git notes remove HEAD~1; echo rc=$?
git notes remove --ignore-missing HEAD~1; echo rc=$?
git notes list
git log --format='%h %s' refs/notes/commits
git log -p refs/notes/commits -1 | cat
git notes get-ref
git notes --ref foo get-ref
git notes --ref refs/notes/x get-ref
git notes --ref notes/y get-ref
git notes --ref foo add -m "foo note"; echo rc=$?
git log -1
git log -1 --notes=foo
git log -1 --notes
git log -1 --show-notes=foo
git log -1 --no-notes
git log -1 --notes=foo --notes
git log -1 --no-notes --notes=foo
git show -s HEAD
git show --oneline -s HEAD
git log -1 --pretty=raw
git log -1 --pretty=short
git log -1 --pretty=email
