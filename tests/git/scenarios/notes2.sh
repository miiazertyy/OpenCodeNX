git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
c one; c two; c three
git notes add -m ""; echo rc=$?
git notes list; git rev-parse -q --verify refs/notes/commits; echo rc=$?
git notes add --allow-empty -m ""; echo rc=$?
git notes list; git log -1 | cat -A
git notes add -f -m "  spaced  " -m "" -m "x   "; echo rc=$?
git notes show | cat -A
git notes add -f --no-stripspace -m "  spaced  " -m "x   "; echo rc=$?
git notes show | cat -A
printf 'from file\n\n\n# comment\nend\n' > nf
git notes add -f -F nf HEAD~1; echo rc=$?
git notes show HEAD~1 | cat -A
git notes add -f -C HEAD~1 HEAD~2; echo rc=$?
git notes show HEAD~2
git notes add -f -C nosuch; echo rc=$?
git notes add -f -C HEAD; echo rc=$?
B=$(git rev-parse HEAD:f)
git notes add -m "blob note" $B; echo rc=$?
git notes list $B; git notes show $B
git notes add -m x nosuch; echo rc=$?
git notes show nosuch; echo rc=$?
git notes list nosuch; echo rc=$?
git notes list HEAD~1; echo rc=$?
git notes remove; echo rc=$?
git notes remove HEAD HEAD~1 HEAD; echo rc=$?
git notes list
git notes append --separator=--- -m a -m b; echo rc=$?
git notes show
git notes append --separator='***' -m c; echo rc=$?
git notes show | cat -A
git notes append --no-separator -m d; echo rc=$?
git notes show | cat -A
git notes edit -m "edited"; echo rc=$?
git notes show
git notes edit -m "e2" HEAD~1; echo rc=$?
git notes show HEAD~1
git notes append -m "" HEAD; echo rc=$?
git notes add -f -m "" HEAD; echo rc=$?
git notes list
git notes frob; echo rc=$?
git notes add -m a -F nf; echo rc=$?
git notes add -m a HEAD HEAD~1; echo rc=$?
git notes copy HEAD; echo rc=$?
git notes copy; echo rc=$?
git notes copy HEAD~2 HEAD; echo rc=$?
git notes copy HEAD~1 HEAD; echo rc=$?
git notes show HEAD~2 HEAD~1; echo rc=$?
git notes list HEAD HEAD~1; echo rc=$?
