git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
c one; c two; c three
git notes add -m a HEAD
B=$(echo gone | git hash-object -w --stdin)
git notes add -m b $B
git notes add -m z 0123456789012345678901234567890123456789; echo rc=$?
printf '%s\n' "$B" > /dev/null
rm -f .git/objects/${B:0:2}/${B:2}
git notes list
git notes prune -n; echo rc=$?
git notes prune -n -v; echo rc=$?
git notes prune -v; echo rc=$?
git notes list
git notes prune; echo rc=$?
git log -1 --format=%s refs/notes/commits
git notes add -m x HEAD~1; git notes add -m y HEAD~2
printf '%s %s\n' $(git rev-parse HEAD HEAD~1) | git notes copy --stdin; echo rc=$?
printf '%s %s\n' $(git rev-parse HEAD HEAD~1) | git notes copy -f --stdin; echo rc=$?
git notes show HEAD~1
printf '%s\n%s\n' HEAD~1 HEAD~2 | git notes remove --stdin; echo rc=$?
git notes list
git notes remove --stdin HEAD < /dev/null; echo rc=$?
git notes list
git log -3 --format=%s refs/notes/commits
