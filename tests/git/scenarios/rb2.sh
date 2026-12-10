n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
mkdir r; cd r; git init -q; c base; git checkout -q -b topic; c t1; c t2; git checkout -q master; c m1
echo "== conflict"; git checkout -q -b c1 master; echo X > f1; git commit -qam cx; echo Y > f2; git add f2; git commit -qm cy; git checkout -q -b c2 master; echo Z > f1; git commit -qam cz; echo W > f3; git add f3; git commit -qm cw
git rebase c1; echo rc=$?
cat f1; cat .git/rebase-merge/stopped-sha .git/rebase-merge/author-script .git/rebase-merge/onto .git/rebase-merge/orig-head; cat .git/REBASE_HEAD .git/MERGE_MSG; echo ---; cat .git/rebase-merge/patch; echo ---; cat .git/rebase-merge/git-rebase-todo.backup; cat .git/rebase-merge/end .git/rebase-merge/msgnum; echo "q=$(cat .git/rebase-merge/quiet 2>/dev/null)"
git status
echo "== resolved"; echo Q > f1; git add f1; git status; GIT_EDITOR=true git rebase --continue; echo rc=$?; git log --oneline -4
echo "== empty after resolution"; git checkout -q -b c3 master; echo W > f1; git commit -qam cw; git rebase c1; git checkout c1 -- f1; git status --short; GIT_EDITOR=true git rebase --continue; echo rc=$?; git log --oneline -3; git status -sb
echo "== dirty"; git checkout -q topic; echo dirt > f1; git rebase master; echo rc=$?; git add f1; git rebase master; echo rc=$?; git reset -q --hard
echo "== autostash"; echo dirt > f2; git rebase --autostash master; echo rc=$?; git status --short; git checkout -q f2
echo "== bad"; git rebase nosuch; echo rc=$?; git rebase master nosuch; echo rc=$?
