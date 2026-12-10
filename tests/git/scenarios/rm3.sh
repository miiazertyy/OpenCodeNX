c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
show() { GIT_SEQUENCE_EDITOR="sed -n '/^# Rebase/q;p'" "$@"; }
git init -q r; cd r; c a; git checkout -qb t; c b; git checkout -qb topic; c c1; git branch c1b; c c2; git checkout -q t; c b2; git merge -q --no-ff topic; c d; git checkout -q master; c e; git checkout -q t
show git rebase -i -r --update-refs -x "echo run" master; echo rc=$?; git log --graph --oneline --decorate
git checkout -q -b u2 t; git commit -q --allow-empty -m "fixup! b2"; show git rebase -i -r --autosquash master; echo rc=$?
git checkout -q -b nr t~1; show git rebase -i master; echo rc=$?; git log --oneline
git checkout -q -b mm master~1; c m1; git merge -q --no-ff -m "Merge master into mm" master; c m2; show git rebase -i -r master; echo rc=$?; git log --graph --oneline -5
git checkout -q -b ed t; GIT_SEQUENCE_EDITOR="sed -i 's/^pick \(.*\) c1$/edit \1 c1/'" git rebase -i -r master; echo rc=$?; git status; git rebase --continue; echo rc=$?
git checkout -q -b ce t; GIT_EDITOR="sed -i '1s/.*/Reworded merge/'" GIT_SEQUENCE_EDITOR="sed -i 's/^merge -C/merge -c/'" git rebase -i -r --force-rebase master; echo rc=$?; git log --oneline -3
git checkout -q -b ou t; git rebase -r --onto master t~2; echo rc=$?; git log --graph --oneline -5
git checkout -q -b x2 master; git reset -q --hard HEAD~1; GIT_EDITOR="sed -i '1s/^/E:/'" GIT_SEQUENCE_EDITOR="printf 'reset HEAD\nmerge master # one line\n' >" git rebase -i -r HEAD; git log -1 --format=%B
git reset -q --hard HEAD~1; GIT_EDITOR="sed -i '1s/^/E:/'" GIT_SEQUENCE_EDITOR="printf 'reset HEAD\nmerge master\n' >" git rebase -i -r HEAD; git log -1 --format='%B%an %ad'
git reset -q --hard HEAD~1; GIT_EDITOR="sed -i '1s/^/E:/'" GIT_SEQUENCE_EDITOR="printf 'reset HEAD\nmerge -C master master\n' >" git rebase -i -r HEAD; git log -1 --format='%B%an %ad'
