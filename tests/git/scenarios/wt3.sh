n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q up; cd up; c base; c second; git branch feat; git branch other; cd ..
git clone -q up r; cd r
git worktree add ../feat; echo rc=$?
git worktree add ../o2 other; echo rc=$?
git worktree add --guess-remote ../other; echo rc=$?
git -c worktree.guessRemote=true worktree add ../nothere; echo rc=$?
git worktree add -B feat ../fb; echo rc=$?
git worktree add -B master2 ../m2 HEAD~1; echo rc=$?
git worktree add -B master2 ../m3 HEAD; echo rc=$?
git worktree add --track -b tr ../tr origin/feat; echo rc=$?
git worktree add --no-track -b nt ../nt origin/feat; echo rc=$?
git worktree add --detach --track ../dt; echo rc=$?
git branch -vv
git for-each-ref --format='%(refname:short) %(worktreepath)' refs/heads
cd ../feat; c "in feat"; git status -sb; echo x > f9; git stash -q; git stash list; git stash pop -q; git status --short
git config wt.key val; git -C ../r config wt.key; git rev-parse --git-common-dir; mkdir -p sub/dir; cd sub/dir; git rev-parse --git-common-dir --show-toplevel --show-prefix; cd ../..
git reflog -3; git log --oneline -3 --decorate
git worktree list; cd ../r; git rev-parse --git-common-dir; mkdir -p s1/s2; (cd s1/s2; git rev-parse --git-common-dir)
git checkout -B feat; echo rc=$?
git switch feat; echo rc=$?
git switch --ignore-other-worktrees feat; echo rc=$?; git switch -q master
git worktree lock --reason 'two
lines "q"' ../nt; git worktree list --porcelain | grep locked; git worktree list --porcelain -z | tr '\0' '|' | grep -o 'locked[^|]*'
git worktree lock --reas x ../tr; echo rc=$?; git worktree list -v | grep -A1 /tr
git worktree lock --reason; echo rc=$?
git worktree remove -x ../tr; echo rc=$?
git worktree remove --force=1 ../tr; echo rc=$?
git worktree prune --expire 2.weeks.ago -v; echo rc=$?
git worktree list --expire bogus-date-xx; echo rc=$?
cd s1; git worktree add ../../sub1; echo rc=$?; git worktree add sub2; echo rc=$?; cd ..; git worktree list | grep sub
git worktree move s1/sub2 ../moved; echo rc=$?
git worktree list | grep moved
git branch -d feat; echo rc=$?
git branch -m tr tr2; git worktree list | grep tr
git branch -c nt nt-copy; echo rc=$?
