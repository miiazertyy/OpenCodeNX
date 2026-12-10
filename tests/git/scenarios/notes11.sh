git init -q
git notes add -m x; echo rc=$?
git notes list; echo rc=$?
git notes show; echo rc=$?
n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
c one; c two; c three
mkdir sub; echo "from top" > nf; echo "from sub" > sub/nf
cd sub
git notes add -F nf; echo rc=$?
git notes show
git notes add -f -F ../nf; echo rc=$?
git notes add -f -F missing; echo rc=$?
echo stdin note | git notes add -f -F -; echo rc=$?
git notes show
cd ..
git -c core.notesRef=refs/heads/x notes add -m y; echo rc=$?
GIT_NOTES_REF=refs/notes/env git notes add -m envnote HEAD~1
GIT_NOTES_REF=refs/notes/env git log -2 --format='%h %N'
GIT_NOTES_DISPLAY_REF=refs/notes/env git log -2 --format='%h [%N]'
GIT_NOTES_DISPLAY_REF='refs/notes/*' git log -1 --notes=env --format='%h [%N]'
git -c notes.displayRef=refs/notes/env -c notes.displayRef=refs/notes/commits log -2 --oneline --notes
git log --notes --pretty=reference -1
git log --notes -p -1
git log --graph --notes -2
git tag -a -m tagged t1 HEAD~1
git show t1 --notes=env
git -c notes.rewriteRef=refs/notes/commits notes copy --for-rewrite=amend <<X
$(git rev-parse HEAD) $(git rev-parse HEAD~2)
X
echo rc=$?
git notes list
git -c notes.rewriteRef=refs/notes/commits -c notes.rewriteMode=overwrite notes copy --for-rewrite=amend <<X
$(git rev-parse HEAD) $(git rev-parse HEAD~2)
X
git notes show HEAD~2
git -c notes.rewriteRef=refs/notes/commits -c notes.rewrite.amend=false notes copy --for-rewrite=amend <<X
$(git rev-parse HEAD~1) $(git rev-parse HEAD~2)
X
echo rc=$?
git -c notes.rewriteRef=bogus notes copy --for-rewrite=x < /dev/null; echo rc=$?
echo "badline" | git notes copy --stdin; echo rc=$?
git format-patch -1 --notes -o out
cat out/*.patch | sed -n '/^---/,/^ f/p'
git log --format=%s refs/notes/commits | head -3
git whatchanged -1 --notes | head -12
