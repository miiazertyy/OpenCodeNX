n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q r; cd r; c base; c second; git branch side
git worktree; echo rc=$?
git worktree -h; echo rc=$?
git worktree add ../wt; echo rc=$?
git worktree add ../w2 side; echo rc=$?
git worktree add -b nb ../w3 HEAD~1; echo rc=$?
git worktree add --detach ../w4; echo rc=$?
git worktree add ../w5 HEAD~1; echo rc=$?
git worktree add -B side ../w6; echo rc=$?
git worktree add -B nb2 ../w6 master; echo rc=$?
git worktree add ../w7 side; echo rc=$?
git worktree add ../wt; echo rc=$?
git worktree add ../w8 nosuch; echo rc=$?
git worktree add -b side ../w9; echo rc=$?
git worktree list; echo rc=$?
git worktree list --porcelain; echo rc=$?
git worktree list -v
git branch
git branch -vv
git worktree lock ../w2 --reason "on a stick"; echo rc=$?
git worktree lock w3; echo rc=$?
git worktree lock w3; echo rc=$?
git worktree lock ../w2; echo rc=$?
git worktree lock .; echo rc=$?
git worktree list
git worktree list -v
git worktree list --porcelain
git worktree remove w2; echo rc=$?
git worktree remove w3; echo rc=$?
git worktree unlock w3; echo rc=$?
git worktree unlock w3; echo rc=$?
echo x > ../w3/new; git worktree remove w3; echo rc=$?
git worktree remove --force w3; echo rc=$?
git worktree remove .; echo rc=$?
git worktree remove nowhere; echo rc=$?
git worktree move w4 ../w4b; echo rc=$?
git worktree move w4b ../wt; echo rc=$?
mkdir ../dir; git worktree move w4b ../dir; echo rc=$?
git worktree list
rm -r ../w5; git worktree list; git worktree list -v; git worktree prune -n; echo rc=$?
git worktree prune -v; echo rc=$?
git worktree list
ls .git/worktrees
cd ../wt; git status; git rev-parse --git-dir --git-common-dir --show-toplevel; git log --oneline -1
c inwt; git log --oneline -2; git branch; cd ../r; git log --oneline wt -1
git checkout wt; echo rc=$?
git branch -d wt; echo rc=$?
git branch -f wt master; echo rc=$?
