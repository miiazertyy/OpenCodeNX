k=0; fresh() { k=$((k+1)); cd "$W"; mkdir r$k; cd r$k; git init -q; n=0; c base; git checkout -q -b topic; c t1; c t2; git checkout -q master; c m1; }
c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
W=$PWD
echo "== root"; fresh; git checkout -q topic; git rebase --root; echo rc=$?; git rebase -f --root; echo rc=$?; git log --oneline
echo "== skipped cherry"; fresh; git checkout -q -b up master; git cherry-pick topic~1 >/dev/null; c up1; git checkout -q -b down topic; git rebase up; echo rc=$?; git log --oneline -4
echo "== reapply"; git reset -q --hard topic; git rebase --reapply-cherry-picks up; echo rc=$?; git log --oneline -5
echo "== detached"; fresh; git checkout -q --detach topic; git rebase master; echo rc=$?; git status | head -2; git reflog -3
echo "== verbose"; fresh; git checkout -q topic; git rebase -v master; echo rc=$?
echo "== exec"; fresh; git checkout -q topic; git rebase -x "echo hi" master; echo rc=$?
echo "== exec fail"; fresh; git checkout -q topic; git rebase -x "false" master; echo rc=$?; git status; git rebase --continue; echo rc=$?
echo "== empty commit kept"; fresh; git checkout -q topic; git commit -q --allow-empty -m empty; git rebase master; echo rc=$?; git log --oneline -4
echo "== becomes empty"; fresh; git checkout -q -b up master; echo t1 > f2; git add f2; git commit -qm "same as t1"; git checkout -q topic; git rebase up; echo rc=$?; git log --oneline -4
echo "== onto"; fresh; git checkout -q -b side master; c s1; git checkout -q topic; git rebase --onto side master topic; echo rc=$?; git log --oneline -5; git reflog -4
echo "== onto3"; fresh; git checkout -q topic; git rebase --onto master topic~1; echo rc=$?; git log --oneline -3
echo "== conflict mid"; fresh; git checkout -q -b c1 master; echo X > f2; git add f2; git commit -qm cx; git checkout -q topic; git rebase c1; echo rc=$?; git status; git branch; git log --oneline -2
echo "== skip mid"; git rebase --skip; echo rc=$?; git log --oneline -3
echo "== abort after"; fresh; git checkout -q -b c1 master; echo X > f2; git add f2; git commit -qm cx; git checkout -q topic; git rebase c1 >/dev/null 2>&1; git rebase --abort; echo rc=$?; git log --oneline -1; git reflog -3; git status -sb
echo "== quit"; git rebase c1 >/dev/null 2>&1; git rebase --quit; echo rc=$?; git status -sb | head -3; git reset -q --hard
echo "== show-current"; git checkout -q topic 2>/dev/null; git rebase c1 >/dev/null 2>&1; git rebase --show-current-patch; echo rc=$?; git rebase --abort
echo "== commit during"; git rebase c1 >/dev/null 2>&1; echo R > f2; git add f2; git commit -qm "manual"; git rebase --continue; echo rc=$?; git log --oneline -4
echo "== theirs"; fresh; git checkout -q -b c1 master; echo X > f2; git add f2; git commit -qm cx; git checkout -q topic; git rebase -X theirs c1; echo rc=$?; cat f2
echo "== quiet"; fresh; git checkout -q topic; git rebase -q master; echo rc=$?
echo "== cdate"; fresh; git checkout -q topic; GIT_COMMITTER_DATE="2027-01-01T00:00:00Z" git rebase --committer-date-is-author-date master; git log -1 --format='%ad|%cd'
echo "== nobranch"; fresh; git rebase; echo rc=$?
