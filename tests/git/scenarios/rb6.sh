k=0; fresh() { k=$((k+1)); cd "$W"; mkdir r$k; cd r$k; git init -q; n=0; c base; git checkout -q -b topic; c t1; c t2; c t3; git checkout -q master; c m1; git checkout -q topic; }
c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
W=$PWD
echo "== detached at branch"; fresh; git checkout -q --detach topic; git status | head -1; git branch | head -1; git checkout -q --detach topic~1; git status | head -1
echo "== x no -i ff"; fresh; git rebase -x "echo hi" HEAD~2; echo rc=$?
echo "== i ff"; fresh; GIT_SEQUENCE_EDITOR=true git rebase -i HEAD~1; echo rc=$?; git reflog -3
echo "== autosquash no -i"; fresh; echo y > f2; git commit -qam "fixup! t1"; git rebase --autosquash master; echo rc=$?; git log --format=%s -5
echo "== detached no upstream"; fresh; git checkout -q --detach; git rebase; echo rc=$?
echo "== bad onto"; fresh; git rebase --onto nosuch master; echo rc=$?; git rebase --onto master...topic master; echo rc=$?
echo "== head up to date"; fresh; git checkout -q --detach; git rebase master~1; echo rc=$?; git rebase -f HEAD~1; echo rc=$?
echo "== i root"; fresh; GIT_SEQUENCE_EDITOR=cat git rebase -i --root > ../o 2>&1; echo rc=$?; head -5 ../o; git reflog -6
echo "== edit-todo"; fresh; GIT_SEQUENCE_EDITOR="sed -i 1s/^pick/edit/" git rebase -i master >/dev/null 2>&1; GIT_SEQUENCE_EDITOR=cat git rebase --edit-todo; echo rc=$?; GIT_SEQUENCE_EDITOR="sed -i 1d" git rebase --edit-todo; git status | head -6; git rebase --continue; echo rc=$?; git log --oneline -3
echo "== edit-todo none"; git rebase --edit-todo; echo rc=$?
echo "== implicit upstream"; fresh; git branch -q -u master; git rebase; echo rc=$?; git reflog -4
echo "== fork point"; fresh; git checkout -q master; git checkout -q -b up; c u1; c u2; git checkout -q -b down; c d1; git checkout -q up; git reset -q --hard HEAD~1; c u3; git checkout -q down; git branch -q -u up; git rebase; echo rc=$?; git log --oneline -4; git rebase --no-fork-point up 2>&1|tail -1; git log --oneline -5
echo "== status detached rebase"; fresh; git checkout -q -b c1 master; echo X > f2; git add f2; git commit -qm cx; git checkout -q --detach topic; git rebase c1 >/dev/null 2>&1; git status | head -12; git branch | head -1; git rebase --abort; git status | head -1
echo "== status many done"; fresh; GIT_SEQUENCE_EDITOR="sed -i 3s/^pick/edit/" git rebase -i master 2>/dev/null; git status
echo "== dash"; fresh; git checkout -q master; git checkout -q topic; git rebase -; echo rc=$?
echo "== stat no-stat"; fresh; git rebase --stat master; echo rc=$?
