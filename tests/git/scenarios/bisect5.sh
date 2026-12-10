git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; echo "$1" >> "${2:-log}"; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
for i in 1 2 3 4 5 6 7 8 9; do c "c$i"; done
git bisect start; git bisect foo; echo "rc=$?"; git bisect skip; echo "rc=$?"; git bisect log; git bisect reset
git bisect start HEAD HEAD~8; git bisect run sh -c 'grep -q c3 log && exit 125; grep -q c7 log && exit 1; exit 0'; echo "rc=$?"; git bisect reset
git bisect start HEAD HEAD~8; git bisect run sh -c 'nosuchcmd 2>/dev/null'; echo "rc=$?"; git bisect reset
git bisect start HEAD HEAD~8; git bisect run sh -c 'exit 127'; echo "rc=$?"; git bisect reset
git bisect start HEAD HEAD~8; git bisect run sh -c 'grep -q c5 log && exit 127; exit 0'; echo "rc=$?"; git bisect reset
git bisect start HEAD HEAD~8; git bisect run sh -c 'exit 200'; echo "rc=$?"; git bisect log | tail -2; git bisect reset
git bisect start HEAD HEAD~8; git bisect run sh -c 'echo out; echo err >&2; exit 125'; echo "rc=$?"; git bisect reset
git bisect start HEAD HEAD~8; git bisect visualize | head -3; git bisect view --format=%s; echo "rc=$?"; git bisect reset
git bisect start; git bisect visualize; echo "rc=$?"; git bisect reset
git bisect start HEAD HEAD~8; echo x > f; git bisect good; echo "rc=$?"; git checkout -q f; git bisect reset
git bisect start HEAD~2 HEAD~8; git branch -D master 2>&1; git bisect reset; echo "rc=$?"; git bisect reset HEAD; echo "rc=$?"
git branch master HEAD~0; git checkout -q master
git bisect start HEAD HEAD~8; git bisect good; git bisect log > ../bl; git bisect reset; sed -i 's/^git bisect good/git bisect  fine  /' ../bl; git bisect replay ../bl; echo "rc=$?"; git bisect reset
printf 'git bisect start --term-new=x --term-old=y\ngit bisect x HEAD\ngit bisect terms\ngit bisect terms --term-new\n# comment\ngit-bisect y HEAD~8\n' > ../bl2; git bisect replay ../bl2; echo "rc=$?"; git bisect terms; git bisect log; git bisect reset
