n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q up; cd up; c base; c second; git branch side; cd ..
git clone -q --bare up b.git; cd b.git; git worktree add ../bw master; echo rc=$?; git worktree add ../bs side; git worktree list; git worktree list --porcelain; git branch; cd ../bw; git worktree list; git status -sb; cd ..
cd up; mkdir -p ../a ../b; git worktree add --detach ../a/x; git worktree add --detach ../b/x/; ls .git/worktrees; git worktree list
git worktree lock b/x; git worktree unlock ../b/x/; echo rc=$?
rm .git/worktrees/x1/gitdir; git worktree list; git worktree prune -n; git worktree prune -v; ls .git/worktrees
echo > .git/worktrees/junk; git worktree prune -n -v; git worktree prune; ls .git/worktrees
git worktree add --detach ../d1; git worktree add --detach ../d2; cp .git/worktrees/d1/gitdir .git/worktrees/d2/gitdir; git worktree list; git worktree prune -v; git worktree list
: > .git/worktrees/x/gitdir; git worktree list; git worktree prune -v; ls .git/worktrees
git worktree add --detach ../gone; rm -r ../gone; git worktree remove gone; echo rc=$?; ls .git/worktrees
git worktree add --detach ../gone2; rm -r ../gone2; git worktree move gone2 ../g3; echo rc=$?; git worktree prune
git worktree add --detach ../bad; echo junk > ../bad/.git; git worktree remove bad; echo rc=$?; git worktree move bad ../bad2; echo rc=$?; git worktree repair; git worktree remove bad; echo rc=$?
mkdir ../full; touch ../full/x; git worktree add --detach ../d3; git worktree move d3 ../full; echo rc=$?; git worktree move d3 ../full/x; echo rc=$?; git worktree remove d3
git worktree add -b 'a..b' ../inv; echo rc=$?
git worktree add ../t/; echo rc=$?; ls .git/worktrees; git worktree list
git worktree add sub/nested; echo rc=$?; git status --short; git worktree remove sub/nested; ls sub 2>&1
git worktree add -q --detach ../dq HEAD~1; echo rc=$?; git -C ../dq log --oneline -1
git log --oneline --since=1.year.ago -1; git log --oneline --until=2.years.ago | wc -l
git branch -u side t; git branch -vv
