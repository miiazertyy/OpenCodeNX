c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
git init -q r; cd r; c a; echo base > f; git add f; git commit -qm f; git checkout -qb t; git checkout -qb topic; echo X > f; git commit -qam X; git checkout -q t; echo Y > f; git commit -qam Y; git merge topic >/dev/null; echo Z > f; git commit -qam "Merge branch 'topic' into t"; c d; git checkout -q master; c e; git checkout -q t
git rebase -r master; echo rc=$?; git status; cat .git/MERGE_MSG; cat .git/MERGE_MODE; echo; cat .git/rebase-merge/done; cat f; git rev-parse REBASE_HEAD
echo Z > f; git add f; git rebase --continue; echo rc=$?; git log --graph --oneline; git reflog -5; git show-ref | grep rewritten
git rebase -r master~1; git rebase --abort; echo rc=$?; git show-ref | grep rewritten; git log --oneline -1
git checkout -q -b m2 master; printf '1\n2\n3\n4\n5\n6\n7\n' > g; git add g; git commit -qm g; git checkout -q -b m2t; sed -i 's/1/one/' g; git commit -qam g1; git checkout -q m2; sed -i 's/7/seven/' g; git commit -qam g7; git merge -q --no-ff -m "Merge m2t" m2t; git checkout -q -b m3 master; c h; git checkout -q m2; git rebase -r m3; echo rc=$?; git log --graph --oneline -6
GIT_SEQUENCE_EDITOR="printf 'label onto\nreset nope\n' >" git rebase -i -r m3; echo rc=$?; git status | head -5; git rebase --abort
GIT_SEQUENCE_EDITOR="printf 'label onto\nlabel a:b\n' >" git rebase -i -r m3; echo rc=$?; git rebase --abort
GIT_SEQUENCE_EDITOR="printf 'label onto\nreset onto\nmerge -C m2~1 nolabel # x\n' >" git rebase -i -r m3; echo rc=$?; git rebase --abort 2>&1
GIT_SEQUENCE_EDITOR="printf 'label onto\nreset onto\npick m2t\nlabel x\nreset onto\nmerge x # Merging x now\n' >" git rebase -i -r m3; echo rc=$?; git log --graph --format='%s %an' -4
git checkout -q -b rt master; git rebase -i -r --root 2>&1 </dev/null | head -0; GIT_SEQUENCE_EDITOR="sed -n '/^# Rebase/q;p'" git rebase -i -r --root; echo rc=$?; git log --oneline | wc -l
