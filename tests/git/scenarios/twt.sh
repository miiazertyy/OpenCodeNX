n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q r; cd r; c base; c second; git branch side
git worktree add ../wt; git worktree add -b nb ../w2 HEAD~1; git worktree add --detach ../w3; echo rc=$?
git worktree add ../w4 side; git worktree add ../w5 side; echo rc=$?
git worktree list; git worktree list --porcelain | head -8
git branch -vv; git checkout -q nb; echo rc=$?
git worktree lock --reason "on a stick" w2; git worktree list -v | grep -A1 w2; git worktree remove w2; echo rc=$?
git worktree unlock w2; echo x > ../w2/new; git worktree remove w2; echo rc=$?; git worktree remove --force w2
git worktree move w3 ../w3b; rm -r ../w4; git worktree list; git worktree prune -v
cd ../wt; c inwt; git rev-parse --git-dir --git-common-dir --show-toplevel; git branch; cd ../r; git branch -d wt; echo rc=$?
git worktree; echo rc=$?
