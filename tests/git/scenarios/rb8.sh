k=0; fresh() { k=$((k+1)); cd "$W"; mkdir r$k; cd r$k; git init -q; n=0; c base; git checkout -q -b topic; c t1; c t2; c t3; git checkout -q master; c m1; git checkout -q topic; }
c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
W=$PWD
echo "== ff reflog"; fresh; GIT_SEQUENCE_EDITOR="sed -i 3s/^pick/reword/" GIT_EDITOR="sed -i 1s/\$/-R/" git rebase -i HEAD~3; echo rc=$?; git reflog -6; git log --format=%s -3
echo "== edit first ff"; fresh; GIT_SEQUENCE_EDITOR="sed -i 1s/^pick/edit/" git rebase -i HEAD~2; echo rc=$?; git status; git rebase --continue; echo rc=$?; git reflog -5
echo "== reorder"; fresh; GIT_SEQUENCE_EDITOR="sed -i -n '2p;1p;3p'" git rebase -i master; echo rc=$?; git log --format=%s -4
echo "== exec in todo"; fresh; GIT_SEQUENCE_EDITOR="sed -i '1a exec echo run > ran.txt'" git rebase -i master; echo rc=$?; cat ran.txt; git status -s
echo "== exec dirty"; fresh; git rebase -x "echo x >> f2" master; echo rc=$?; git status | head -8; git checkout -- f2 2>/dev/null; git rebase --continue; echo rc=$?
echo "== conflict status v"; fresh; git checkout -q -b c1 master; echo X > f3; git add f3; git commit -qm cx; git checkout -q topic; git rebase c1; git status --porcelain=v2 --branch; git status -sb; git diff --name-only --diff-filter=U; cat .git/rebase-merge/message; cat .git/MERGE_MSG; git rebase --abort
echo "== continue unresolved"; git rebase c1 >/dev/null 2>&1; git rebase --continue; echo rc=$?; echo R > f3; git rebase --continue; echo rc=$?; git add f3; GIT_EDITOR=true git rebase --continue; echo rc=$?; git log --format=%s -4
echo "== continue resolved same as HEAD"; fresh; git checkout -q -b c1 master; echo X > f3; git add f3; git commit -qm cx; git checkout -q topic; git rebase c1 >/dev/null 2>&1; git checkout --ours f3; git add f3; git rebase --continue; echo rc=$?; git log --format=%s -4
echo "== rebase onto branch arg"; fresh; git checkout -q master; git rebase master topic; echo rc=$?; git branch --show-current; git reflog -3
echo "== up to date branch arg"; fresh; git checkout -q master; git rebase topic~3 topic; echo rc=$?; git branch --show-current; git reflog -2
echo "== no-ff"; fresh; git rebase --no-ff HEAD~1; echo rc=$?; git log --oneline -2
echo "== strategy option"; fresh; git checkout -q -b c1 master; echo X > f3; git add f3; git commit -qm cx; git checkout -q topic; git rebase -Xours c1; echo rc=$?; cat f3; cat .git/rebase-merge/strategy_opts 2>&1
echo "== quiet conflict"; fresh; git checkout -q -b c1 master; echo X > f3; git add f3; git commit -qm cx; git checkout -q topic; git rebase -q c1; echo rc=$?; git rebase --abort
echo "== unknown opt"; git rebase --frob; echo rc=$?; git rebase a b c; echo rc=$?
