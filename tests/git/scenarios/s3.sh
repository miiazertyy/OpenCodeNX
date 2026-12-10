git init -q
echo a > a.txt; echo b > b.txt; git add .; git commit -q -m base
git branch feature; git branch; git branch -v; git branch --show-current
git branch feature; echo "rc=$?"
git checkout feature; git checkout feature; git switch master; git switch -c topic; git checkout -b t2 master
git switch nope; echo "rc=$?"; git checkout nope; echo "rc=$?"
git switch master
echo change >> a.txt
git checkout feature; echo "rc=$?"
git stash; git stash list; git status -s
git checkout feature; echo x >> a.txt; git commit -q -am "feature change"; git checkout master
git stash pop; git status -s
echo y >> a.txt; git checkout feature; echo "rc=$?"
git restore a.txt; git status -s
git checkout -; git checkout -
git merge feature
git log --oneline
git reset --hard HEAD~1
git merge --no-ff feature -m "merge it"
git log --oneline
git reset -q --hard HEAD~1
echo master >> b.txt; git commit -q -am "master change"
git merge feature
git log --oneline --format='%s %p'
echo conflict > a.txt; git commit -q -am "conflict master"
git checkout -q feature; echo other > a.txt; git commit -q -am "conflict feature"; git checkout -q master
git merge feature; echo "rc=$?"
git status
git status -s
git merge --abort; git status -s
git branch -d feature; echo "rc=$?"; git branch -D feature
git branch -d topic t2
git branch -m master main; git branch
git tag v1; git tag -a v2 -m "two"; git tag; git tag -n; git tag v1; echo "rc=$?"; git tag -d v1
echo new > new.txt; git add new.txt; git reset; git status -s; git add new.txt; git reset new.txt; git status -s
git add new.txt; git commit -q -m new
git rm new.txt; git status -s; git commit -q -m rmnew
git mv b.txt c.txt; git status -s; git mv nope x; echo "rc=$?"
git commit -q -m mv
echo z > z.txt; mkdir d; echo q > d/q.txt
git clean; echo "rc=$?"; git clean -n; git clean -nd; git clean -fd
git rm nope.txt; echo "rc=$?"
git cherry-pick HEAD~1 ; echo "rc=$?"
echo pick > p.txt; git add p.txt; git commit -q -m pickme; git reset -q --hard HEAD~1; git cherry-pick HEAD@{1}
git revert --no-edit HEAD
git log --oneline -3
git commit -m "nothing"; echo "rc=$?"
git commit --allow-empty -m "empty"
git commit --amend -m "amended"
git status
git reset --soft HEAD~1; git status -s
git stash list; echo q >> a.txt; git stash push -m "my stash"; git stash list; git stash show; git stash show -p; git stash drop; git stash list
git stash; echo "rc=$?"
