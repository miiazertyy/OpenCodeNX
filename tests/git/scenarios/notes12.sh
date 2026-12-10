git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f$n; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
c one; c two; c three
git config notes.rewriteRef refs/notes/commits
git notes add -m "on three"
git commit -q --amend -m "three amended"
git notes list
git log -1 --format='%s %N'
git log -1 --format=%s refs/notes/commits
git notes add -m "on two" HEAD~1
git checkout -q -b side HEAD~2; c side
git checkout -q master
git rebase -q side; echo rc=$?
git log --format='%s [%N]'
git log -3 --format=%s refs/notes/commits
git reflog -3 --format=%gs refs/notes/commits
git config notes.rewriteMode ignore
git notes add -m "x" HEAD~1 2>/dev/null || true
git commit -q --amend -m "again"
git log -2 --format='%s [%N]'
git config --unset notes.rewriteMode
git -c notes.rewrite.amend=false commit -q --amend -m "no copy"
git log -1 --format='%s [%N]'
