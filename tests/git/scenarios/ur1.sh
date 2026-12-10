c() { echo $1 > $1; git add $1; git commit -qm $1; }
git init -q r; cd r; c a; git checkout -qb t; c b; git branch bb; git branch aa; git branch cc; c c; git branch t-copy; git tag v1; c d; git branch dd; git checkout -q master; c e; git checkout -q t
GIT_SEQUENCE_EDITOR="sed -n '/^# Rebase/q;p'" git rebase -i --update-refs master; echo rc=$?; git log --oneline --decorate --all --graph; git reflog -2 aa
git checkout -q dd; git branch -f t HEAD~2; git checkout -q t; GIT_SEQUENCE_EDITOR="sed -n '/^# Rebase/q;p'" git rebase -i --update-refs master; echo rc=$?
git checkout -q -b t3 master~1; c x; git branch y; c z; git branch w; c v; GIT_SEQUENCE_EDITOR="sed -i 's/^pick \(.*\) z$/edit \1 z/'" git rebase -i --update-refs master; echo rc=$?; cat .git/rebase-merge/update-refs; git status; git rebase --continue; echo rc=$?; git log --oneline --decorate -4
git checkout -q -b t5 master~1; c p; git branch p1; c p2; git branch p3; git commit -q --allow-empty -m "fixup! p"; git branch fx; c p4; GIT_SEQUENCE_EDITOR="cat" git rebase -i --update-refs --autosquash master; echo rc=$?; git log --oneline --decorate -6
git checkout -q -b t6 master~1; c q1; git branch q; c q2; GIT_SEQUENCE_EDITOR="sed -i '/update-ref/d'" git rebase -i --update-refs master; echo rc=$?; git log --oneline --decorate -3; ls .git/rebase-merge 2>&1
git checkout -q -b t7 master~1; c r1; git branch rr; c r2; git -c rebase.updateRefs=true rebase -x "echo hi" master; echo rc=$?; git log --oneline --decorate -3
git checkout -q -b t8 master~1; c s1; git branch ss; c s2; git rebase -q --update-refs master; echo rc=$?; git log --oneline --decorate -3
git checkout -q -b t9 master~1; c u1; git branch uu; c u2; git branch uu2; c u3; GIT_SEQUENCE_EDITOR="sed -i 's/^pick \(.*\) u2$/edit \1 u2/'" git rebase -i --update-refs master; GIT_EDITOR="sed -i 's|update-ref refs/heads/uu2|update-ref refs/heads/new|'" git rebase --edit-todo; cat .git/rebase-merge/update-refs; git rebase --continue; git branch --list 'uu*' 'new' -v
