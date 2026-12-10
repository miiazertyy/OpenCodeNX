git init -q
printf 'one\ntwo\nthree\n' > a.txt; git add a.txt; git commit -m base
git checkout -q -b side; printf 'one\n2\nthree\n' > a.txt; git commit -qam digit
git checkout -q master; printf 'one\nTWO\nthree\n' > a.txt; echo k > k.txt; git add k.txt; git commit -qam upper
git merge side; echo rc=$?
echo local >> k.txt
git status --short; git diff; git diff --stat
git checkout --theirs a.txt; git diff a.txt
git merge --abort; git status --short
git stash; git stash list; git stash pop -q; git status -s
git log --oneline --all
