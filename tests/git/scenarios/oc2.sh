c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
git init -q r; cd r; c a; git branch b1; git branch b2; git branch b3; git checkout -q b1; c x1; git checkout -q b2; c x2; git checkout -q b3; c x3; git checkout -q master; c y; GIT_AUTHOR_NAME=Bob GIT_AUTHOR_DATE="2026-11-01T09:00:00-0500" git merge -q b1 b2 b3
git checkout -q -b up master~1; c u; git checkout -q -b up3 master~1; echo up > x3; git add x3; git commit -qm u3; git checkout -q -b up2 master~1; echo up > x2; git add x2; git commit -qm u2
git checkout -q -b t0 master; GIT_SEQUENCE_EDITOR="sed -n '/^# Rebase/q;p'" git rebase -i -r master~1; echo rc=$?; git log -1 --format=%H; git rev-parse master
git checkout -q -b t1 master; git rebase -r up; echo rc=$?; git log --graph --oneline; git reflog -3; git log -1 --format='%an %ad|%cn %cd|%s'
git checkout -q -b t3b master; GIT_SEQUENCE_EDITOR="sed -i 's/^merge -C [0-9a-f]* /merge /'" git rebase -i -r up; echo rc=$?; git status; cat .git/MERGE_MSG; cat .git/MERGE_HEAD; git rebase --abort; echo rc=$?
git checkout -q -b t3 master; GIT_EDITOR=true GIT_SEQUENCE_EDITOR="sed -i 's/^merge -C [0-9a-f]* /merge /'" git rebase -i -r up; echo rc=$?; git log -1 --format='%an|%s'
git checkout -q -b t4 master; GIT_EDITOR=true GIT_SEQUENCE_EDITOR="sed -i 's/^merge -C [0-9a-f]* \(.*\) #.*/merge \1/'" git rebase -i -r up; echo rc=$?; git log -1 --format='%an|%s'
git checkout -q -b t5 master; git rebase -r up3; echo rc=$?; git status; cat .git/MERGE_MSG; cat .git/MERGE_HEAD; cat .git/rebase-merge/author-script; git ls-files -s x3; echo x > x3; git add x3; GIT_EDITOR=true git rebase --continue; echo rc=$?; git log -1 --format='%an %ad|%s|%P'; git reflog -3
git checkout -q -b t6 master; git rebase -r up2; echo rc=$?; git status; ls .git | grep -i merge; git rebase --abort; echo rc=$?; git log -1 --format=%s
