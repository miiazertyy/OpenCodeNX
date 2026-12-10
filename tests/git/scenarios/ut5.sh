c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
git init -q r; cd r; c a; printf '1\n2\n3\n' > m; git add m; git commit -qm m
git branch b1; git branch b2; git branch b3
git checkout -q b1; c x1; git checkout -q b2; c x2; git checkout -q b3; c x3; sed -i s/3/three/ m; git commit -qam m3
git checkout -q -b c2 master; sed -i s/3/THREE/ m; git commit -qam m3b; git checkout -q master; c y
git merge b1 b2 b3 2>&1; git log --graph --oneline; git reflog -1
git checkout -q -b t1 master~1; git merge b1 b3 c2 2>&1; echo rc=$?; git status --short; cat .git/MERGE_HEAD; cat .git/MERGE_MSG
echo y > m; git add m; git commit --no-edit; git log -1 --format='%s|%P'
git checkout -q -b t2 master~1; git merge c2 b3 b1 2>&1; echo rc=$?; git status --short
git checkout -q -b up master~1; c u
git checkout -q -b t3 master; git rebase -r up 2>&1 | tr '\r' '\n' | grep -v '^Rebasing\|^ *$'; git log --graph --oneline -7
git checkout -q -b st up~1; c s1; git branch mid; c s2; git rebase --update-refs up 2>&1 | tr '\r' '\n' | grep -v '^Rebasing\|^ *$'; git log --oneline --decorate -4
