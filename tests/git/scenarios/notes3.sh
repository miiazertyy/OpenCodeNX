git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
c one; c two; c three
git notes add -m "n3" -m "para"; git notes add -m n2 HEAD~1
git notes --ref=foo add -m "foo3"
git log --oneline --notes
git log --format='%h %s' --notes
git log --format='%h %s%n%N--' --no-notes
git log --format='%h %s%n%N--'
git log --format='%h %s%n%N--' --notes=foo
git log --format=fuller --notes -1
git log --format=email --notes -1
git log --pretty=raw --notes -1
git log --pretty=short --notes=foo -1
git format-patch -1 --stdout --notes | sed 1d
git format-patch -1 --stdout | grep -c Notes
git format-patch -1 --stdout --notes=foo | sed -n '/^---/,/^ f/p'
git log -1 --notes=nosuch; echo rc=$?
git log -1 --notes='*'
git log -1 --notes='refs/notes/*'
GIT_NOTES_REF=refs/notes/foo git log -1
GIT_NOTES_REF=refs/notes/foo git notes list
git -c core.notesRef=refs/notes/foo log -1
git -c core.notesRef=foo notes list
git -c notes.displayRef=refs/notes/foo log -1 --format=%N
git -c notes.displayRef='refs/notes/*' log -1
git reflog refs/notes/commits
git reflog show --format='%gs' refs/notes/foo
git notes list --ref foo 2>&1 | head -3
git notes --ref foo list
git notes --ref foo show
git show --notes=foo -s
git log --show-notes -1 --oneline
git log --standard-notes -1 --oneline
git log --oneline --notes --graph
git log --notes -1 --stat
git show --notes HEAD~1
