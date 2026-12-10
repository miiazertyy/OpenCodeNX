git init -q; echo a > f; git add f; git commit -qm one
git notes add -m seed
for i in $(seq 1 300); do echo "obj $i" | git hash-object -w --stdin; done > objs
sed "s/^/$(git rev-parse HEAD) /" objs | git notes copy --stdin; echo rc=$?
git ls-tree refs/notes/commits | head -5; git ls-tree refs/notes/commits | wc -l
git ls-tree -r refs/notes/commits | wc -l
git ls-tree refs/notes/commits^{tree} | awk '{print $2}' | sort | uniq -c
git rev-parse refs/notes/commits
git notes list | head -3; git notes list | wc -l
git notes show $(sed -n 5p objs)
git notes add -m another $(sed -n 7p objs); echo rc=$?
git notes add -f -m another $(sed -n 7p objs); echo rc=$?
git rev-parse refs/notes/commits^{tree}
head -200 objs | git notes remove --stdin 2>/dev/null; echo rc=$?
git rev-parse refs/notes/commits^{tree}
git ls-tree refs/notes/commits | head -3
git notes list | wc -l
git log --format=%N -1
git notes prune -n | wc -l
