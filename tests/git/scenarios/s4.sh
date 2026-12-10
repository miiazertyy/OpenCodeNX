git init -q
printf 'one\ntwo\nthree\n' > a.txt; echo b > b.txt; git add .; git commit -q -m base
git merge nope; echo "rc=$?"
git checkout HEAD~0 2>&1; git checkout -q master
echo c > c.txt; git add c.txt; git commit -q -m second
git checkout HEAD~1; echo "rc=$?"
git checkout master; echo "rc=$?"
git checkout --detach; echo x > x.txt; git add x.txt; git commit -q -m orphan; git checkout master; echo "rc=$?"
git switch --detach HEAD~1; git switch v1 2>&1; echo "rc=$?"; git switch master
git switch HEAD~1; echo "rc=$?"
git tag v1 HEAD~1; git switch v1; echo "rc=$?"
echo mod >> a.txt; git checkout -- a.txt; git status -s; echo mod >> a.txt; git checkout HEAD -- a.txt b.txt; git checkout -- nope; echo "rc=$?"
echo mod >> a.txt; git add a.txt; git restore a.txt; git status -s; git restore --staged a.txt; git status -s; git restore a.txt; git status -s; git restore; echo "rc=$?"; git restore nope; echo "rc=$?"
git rm sub; echo "rc=$?"; mkdir sub; echo s > sub/s.txt; git add sub; git commit -q -m sub; git rm sub; echo "rc=$?"; git rm -r -n sub; git rm -q -r --cached sub; git status -s; git reset -q
echo mod >> a.txt; git rm a.txt; echo "rc=$?"; git add a.txt; git rm a.txt; echo "rc=$?"; echo more >> a.txt; git rm a.txt; echo "rc=$?"; git rm --cached a.txt; echo "rc=$?"; git reset -q --hard
git mv a.txt b.txt; echo "rc=$?"; git mv -n a.txt z.txt; git mv -v a.txt sub; git status -s; git mv sub/a.txt a.txt; git mv untracked q 2>&1; echo u > u.txt; git mv u.txt q.txt; echo "rc=$?"; rm u.txt
git branch -v; git branch --list 'm*'; git branch -a; git branch nope2 nope; echo "rc=$?"; git branch 'bad name'; echo "rc=$?"
git branch -d master; echo "rc=$?"; git branch -d nope3; echo "rc=$?"
git branch --merged; git branch --no-merged; git branch --contains HEAD~1
git checkout -q -b side HEAD~2; echo side > side.txt; git add side.txt; git commit -q -m side; git checkout -q master
git branch -vv; git branch --format='%(refname:short) %(objectname:short) %(HEAD)'
git tag -a v2 -m "version two" -m "more"; git tag -n; git tag -n2; git tag -l 'v*'; git tag -d nope; echo "rc=$?"; git tag 'bad..name'; echo "rc=$?"; git tag -f v1; git tag --contains HEAD~3
git merge side -m "merge side"; git log --oneline -3
git reset -q --hard HEAD~1; git merge --ff-only side; echo "rc=$?"
echo x > a.txt; git merge side; echo "rc=$?"; git checkout -q a.txt
git merge --abort; echo "rc=$?"
printf 'one\nTWO\nthree\n' > a.txt; git commit -q -am "two upper"; git checkout -q side; printf 'one\n2\nthree\n' > a.txt; echo y > b.txt; git commit -q -am "two digit"; git checkout -q master
echo bb > b.txt; git commit -q -am "b master"
git merge side; echo "rc=$?"; git diff; git merge side; echo "rc=$?"; git commit -q -am resolved; echo "rc=$?"; git merge side; echo "rc=$?"
git log --oneline --format=%s -1
git cherry-pick side; echo "rc=$?"
git reset -q --hard; git cherry-pick --abort; echo "rc=$?"
git cherry-pick --abort; echo "rc=$?"
git revert HEAD~1; echo "rc=$?"; git status; git revert --abort
printf 'p\n' > p.txt; git add p.txt; git commit -q -m "add p"; git revert --no-edit HEAD; git cherry-pick -x HEAD~1; git log -1 --format=%B
git reset -q --hard HEAD~2; git diff HEAD~1 > /dev/null 2>&1; true
git diff HEAD~1 HEAD > ../patch.diff; git reset -q --hard HEAD~1; git apply --stat ../patch.diff; git apply --check ../patch.diff; echo "rc=$?"; git apply ../patch.diff; git status -s; git apply ../patch.diff; echo "rc=$?"; git apply -R ../patch.diff; git status -s; git apply --index ../patch.diff; git status -s; git reset -q --hard
echo z > z.log; echo '*.log' > .gitignore; git add z.log; echo "rc=$?"; git add; echo "rc=$?"; git add -n .; git add -v .; git status -s; git clean -n; git clean -nx; git clean -nX
git stash pop; echo "rc=$?"; git stash drop; echo "rc=$?"; echo ch >> a.txt; git stash; git stash list; git stash show stash@{0}; git stash apply; git stash drop stash@{0}; git checkout -q a.txt
git commit; echo "rc=$?"
git -c user.name= commit --allow-empty -m e 2>&1 | head -3
git status --porcelain=v1 -b; git status -s -uno; git commit --amend -q -m "amended base"; git log -1 --format=%s
