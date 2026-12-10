c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
show() { GIT_SEQUENCE_EDITOR="sed -n '/^# Rebase/q;p'" "$@"; }
git init -q r; cd r; c a; git checkout -qb t; c b; git checkout -qb topic; c c1; c c2; git checkout -q t; c b2; git merge -q --no-ff topic; c d
git checkout -qb side HEAD~2; c s1; git checkout -q t; git merge -q --no-ff -m "Merge side thing" side; git checkout -q master; c e; git checkout -q t
show git rebase -i -r master; echo rc=$?; git log --graph --oneline; git reflog -20; git show-ref | grep rewritten; ls .git/rebase-merge 2>&1
show git rebase -i -r master; echo rc=$?; git log --graph --oneline -3
git rebase -r master; echo rc=$?
git rebase -r --force-rebase master; echo rc=$?; git log --graph --oneline
git checkout -q -b cous master~1; c k1; git checkout -q -b cb HEAD~1; c k2; git merge -q --no-ff -m "Merge 'x y.' now" cous; git checkout -q -b cc master; c k3; git merge -q --no-ff -m "Merge pull request #7 from me/feat" cb
show git rebase -i -r master~1; echo rc=$?; show git rebase -i --rebase-merges=rebase-cousins master; echo rc=$?; git log --graph --oneline -8
