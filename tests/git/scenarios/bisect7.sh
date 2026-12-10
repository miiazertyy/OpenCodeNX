git init -q; n=0; W=$PWD
# Every commit at the same time: git's order for ties decides.
c() { n=$((n+1)); echo "$n" > f; echo "$1" >> "${2:-log}"; git add -A; git commit -q -m "$1"; }
for i in 1 2 3; do c "m$i"; done
git checkout -q -b side HEAD~1; for i in 1 2 3 4; do c "s$i" slog; done
git checkout -q master; for i in 4 5 6; do c "m$i"; done
git merge -q --no-edit -X ours side 2>&1; c m7
git bisect --foo; echo "rc=$?"
git bisect start master master~7; echo "rc=$?"; git bisect good; git bisect bad; git bisect good; git bisect bad; echo "rc=$?"; git bisect reset
git bisect start master master~7; git bisect skip; git bisect skip; git bisect bad; git bisect skip; echo "rc=$?"; git bisect reset
echo "== skipped merge base"
git bisect start master~1 side; git bisect skip; echo "rc=$?"; git bisect reset
echo "== log --bisect outside"
git log --bisect --oneline; echo "rc=$?"
echo "== worktree"
git worktree add -q ../wt side~2
cd ../wt; git bisect start side side~3; echo "rc=$?"; git for-each-ref refs/bisect; cd "$W"
git for-each-ref refs/bisect; ls .git/worktrees/wt | grep BISECT
git branch -D side; git -C ../wt bisect reset; git -C ../wt status | head -1
echo "== in a subfolder"
mkdir -p sub; echo a > sub/x; git add sub; git commit -q -m sx; c m8; echo b > sub/x; git commit -q -am sy; c m9
cd sub; git bisect start HEAD HEAD~4 -- x; echo "rc=$?"; cat ../.git/BISECT_NAMES; git bisect good; echo "rc=$?"; git bisect visualize --oneline; git bisect reset; cd ..
cd sub; git bisect start HEAD HEAD~4; git bisect run sh -c 'pwd; test -f sub/x || exit 125; grep -q b sub/x && exit 1; exit 0'; echo "rc=$?"
git bisect log > bl; git bisect replay bl; echo "rc=$?"; git bisect replay sub/bl; echo "rc=$?"; git bisect reset; cd ..
