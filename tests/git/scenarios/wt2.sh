n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q e; cd e; git worktree add ../e1; echo rc=$?; git worktree add -b nb ../e2; echo rc=$?; git worktree add ../e3 HEAD; echo rc=$?
git worktree list; cd ..
git init -q r; cd r; c base; c second
git worktree add --no-checkout ../nc; echo rc=$?; (cd ../nc; ls; git status --short | head -3)
git worktree add -q ../q; echo rc=$?
git worktree add --lock --reason "why not" ../lk; echo rc=$?
git worktree add --lock ../lk2; echo rc=$?
git worktree list --porcelain -z | tr '\0' '@'; echo
mkdir -p ../a ../b ../empty; git worktree add ../a/x; git worktree add ../b/x; git worktree add ../empty; echo rc=$?
ls .git/worktrees
git worktree list
git worktree lock x; echo rc=$?
git worktree lock a/x; echo rc=$?
git worktree unlock a/x; echo rc=$?
git worktree add ../a/x; echo rc=$?
mv ../q ../q2; git worktree list; git worktree repair; echo rc=$?; git worktree repair ../q2; echo rc=$?; git worktree list
rm ../nc/.git; git worktree repair; echo rc=$?; ls -a ../nc
echo junk > ../empty/.git; git worktree repair; echo rc=$?
git worktree repair ../nowhere; echo rc=$?
git worktree repair /; echo rc=$?
rm -r ../b/x; git worktree remove b/x; echo rc=$?; ls .git/worktrees
git worktree remove -f lk; echo rc=$?; git worktree remove -f -f lk; echo rc=$?
git worktree move lk2 ../lk3; echo rc=$?; git worktree move -f -f lk2 ../lk3; echo rc=$?
git worktree move . ../zz; echo rc=$?
git worktree move lk3 ../a; echo rc=$?
git worktree move lk3 ../a/x; echo rc=$?
cd ../lk3; git worktree list; git branch -a; cd ../r
git worktree add ../ign; cd ../ign; echo '*.o' > .gitignore; git add .gitignore; git commit -qm ign; touch x.o; cd ../r; git worktree remove ign; echo rc=$?; ls ../ign 2>&1
git worktree add ../sub; mkdir ../sub/d; touch ../sub/d/u; git worktree remove sub; echo rc=$?
git -C ../sub add d/u; git worktree remove sub; echo rc=$?; git worktree remove --force sub; echo rc=$?
git branch -m lk3 lk4 2>&1; git branch -m lk2 lkk; echo rc=$?; git worktree list | grep lk
