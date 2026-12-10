c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
git init -q r; cd r; c a; printf '1\n2\n3\n' > m; git add m; git commit -qm m; git tag v0; git branch b1; git branch b2; git branch b3
git checkout -q b1; c x1; git tag v1; git checkout -q b2; c x2; git checkout -q b3; c x3; sed -i s/3/three/ m; git commit -qam m3
git checkout -q -b c1 master; sed -i s/1/one/ m; git commit -qam m1; git checkout -q -b c2 master; sed -i s/3/THREE/ m; git commit -qam m3b
git checkout -q -b d1 master; git rm -q m; git commit -qm rm; git checkout -q master; c y
run() { echo "== $*"; "$@" >$HOME/../o 2>$HOME/../e; echo rc=$?; echo "--out"; cat $HOME/../o; echo "--err"; cat $HOME/../e; }
git checkout -q -b t1 master; run git merge b1 b2 b3; git reflog -1; git log -1 --format='%s|%P'; git log --graph --oneline
git checkout -q -b t2 master~1; run git merge b1 b2; git log -1 --format='%s|%P'
git checkout -q -b t3 b2; run git merge b2 b1 t1; git reflog -1
git checkout -q -b t4 master; git update-ref refs/remotes/origin/zz b2; run git merge v1 origin/zz $(git rev-parse b3); git log -1 --format=%s
git checkout -q --detach master; run git merge b1 b2; git log -1 --format=%s; git reflog -1; run git merge b3; git log -1 --format=%s
git checkout -q -b t5 master; run git merge b1 c1 b3 c2; git status --short; cat m | sed 's/merge_file_....../merge_file_X/'; cat .git/MERGE_HEAD; cat .git/MERGE_MSG; cat .git/MERGE_MODE; git ls-files -s m
echo y > m; git add m; run git commit --no-edit; git log -1 --format='%s|%P'; git reflog -1
git checkout -q -b t6 master; run git merge c2 b3 b1; git status --short; git log -1 --format=%s; ls .git | grep MERGE
run git merge b3 d1 b1; run git merge b3 d1; git status --short; git ls-files -s m; cat m; git reset -q --hard
echo staged > a; echo s2 > m; git add a m; run git merge b1 b2; git status --short; git reset -q --hard
echo dirty > x1; run git merge b1 b2; git status --short; rm x1
echo dirty > a; run git merge b1 b2; git status --short; cat a; git log -1 --format=%s; git reset -q --hard HEAD~1
echo dirty > m; run git merge b1 b3; git status --short; cat m; git checkout -q m
run git merge --ff-only b1 b2
git checkout -q -b t7 b1~1; run git merge --no-ff b1 b2; git log -1 --format='%s|%P'
run git merge -s octopus b3; git checkout -q -b t8 master; run git merge -s ort b1 b2; run git merge -s resolve b1 b2; run git merge -s octopus b1
git checkout -q --orphan u; run git merge b1 b2; git checkout -q -f master
git checkout -q -b t9 master; run git merge -q --no-commit b1 b2~0 b3^; cat .git/MERGE_HEAD .git/MERGE_MSG; echo "--mode"; cat .git/MERGE_MODE; git status --short; git merge --abort
run git merge --squash b1 b2; cat .git/SQUASH_MSG; ls .git | grep MERGE; git reset -q --hard
run git merge --squash -q b1 c2 b3; cat .git/MERGE_MSG; ls .git | grep -E "MERGE|SQUASH"; git reset -q --hard
run git merge b1~1 b2~1; run git merge --squash b1~1; run git merge --squash --no-ff b1
run git merge b1 nope b2; run git merge -m "hello there" -m two b1 b2; git log -1 --format=%B; git reset -q --hard HEAD~1
git checkout -q -b t10 b1~1; run git merge -m hi b1; git reflog -1; run git merge -q --squash b2; git reset -q --hard
git merge -q b1 b2 b1 b2; git log -1 --format='%s|%P'; git reset -q --hard HEAD~1; git merge -q HEAD b1 b3; git log -1 --format='%s|%P'
