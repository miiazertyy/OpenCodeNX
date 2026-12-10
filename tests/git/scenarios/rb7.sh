k=0; fresh() { k=$((k+1)); cd "$W"; mkdir r$k; cd r$k; git init -q; n=0; c base; git checkout -q -b topic; c t1; c t2; c t3; git checkout -q master; c m1; git checkout -q topic; }
c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
W=$PWD
echo "== dirty"; fresh; echo dirty > f2; git rebase master; echo rc=$?; git add f2; git rebase master; echo rc=$?; echo d2 > f3; git rebase master; echo rc=$?
echo "== autostash"; fresh; echo dirty > f2; git rebase --autostash master; echo rc=$?; git status -s; git stash list
echo "== autostash conflict"; fresh; git checkout -q master; echo M > f2; git add f2; git commit -qm mf2; git checkout -q topic; git checkout -q -b t9 topic~3; echo dirty > f2; git rebase --autostash master; echo rc=$?; git status -s; git stash list
echo "== autostash config"; fresh; git config rebase.autoStash true; echo dirty > f2; git rebase master; echo rc=$?; git status -s
echo "== autostash abort"; fresh; git checkout -q -b c1 master; echo X > f2; git add f2; git commit -qm cx; git checkout -q topic; echo dd > f4x; git add f4x; git rebase --autostash c1; echo rc=$?; git rebase --abort; echo rc=$?; git status -s
echo "== reword"; fresh; GIT_SEQUENCE_EDITOR="sed -i 2s/^pick/reword/" GIT_EDITOR="sed -i 1s/\$/-X/" git rebase -i master; echo rc=$?; git log --format=%s -4; git reflog -6
echo "== drop"; fresh; GIT_SEQUENCE_EDITOR="sed -i 1s/^pick/drop/" git rebase -i master; echo rc=$?; git log --format=%s -4
echo "== delete line"; fresh; GIT_SEQUENCE_EDITOR="sed -i 2d" git rebase -i master; echo rc=$?; git log --format=%s -4
echo "== squash"; fresh; GIT_SEQUENCE_EDITOR="sed -i 2s/^pick/squash/" GIT_EDITOR=cat git rebase -i master; echo rc=$?; git log --format='%s|%b' -3
echo "== fixup -C"; fresh; GIT_SEQUENCE_EDITOR="sed -i 2s/^pick/fixup -C/" git rebase -i master; echo rc=$?; git log --format='%s|%b' -3
echo "== fixup chain"; fresh; GIT_SEQUENCE_EDITOR="sed -i -e 2s/^pick/fixup/ -e 3s/^pick/fixup/" git rebase -i master; echo rc=$?; git log --format='%s|%b' -3; git reflog -5
echo "== squash conflict"; fresh; git checkout -q -b c2 master; echo Z > f3; git add f3; git commit -qm cz; git checkout -q topic; GIT_SEQUENCE_EDITOR="sed -i 2s/^pick/squash/" git rebase -i c2; echo rc=$?; git status; ls .git/rebase-merge | sort; echo R > f3; git add f3; GIT_EDITOR=cat git rebase --continue; echo rc=$?; git log --format='%s|%b' -3
echo "== break"; fresh; GIT_SEQUENCE_EDITOR="sed -i 1abreak" git rebase -i master; echo rc=$?; git status | head -9; git rebase --continue; echo rc=$?
echo "== reschedule"; fresh; git rebase --reschedule-failed-exec -x false master; echo rc=$?; cat .git/rebase-merge/git-rebase-todo; git rebase --abort
echo "== signoff"; fresh; git rebase --signoff master; echo rc=$?; git log --format='%s|%b' -2
echo "== ignore-date"; fresh; GIT_AUTHOR_DATE="2030-01-01T00:00:00Z" GIT_COMMITTER_DATE="2030-01-01T00:00:00Z" git rebase --ignore-date master; echo rc=$?; git log --format="%ad|%cd" --date=short -2
echo "== keep-base"; fresh; git rebase --keep-base master; echo rc=$?; git rebase -f --keep-base master; echo rc=$?; git log --oneline -4
echo "== bad todo"; fresh; GIT_SEQUENCE_EDITOR="sed -i 1s/^pick/frob/" git rebase -i master; echo rc=$?; git status | head -3; git rebase --abort
echo "== empty todo"; fresh; GIT_SEQUENCE_EDITOR="sed -i /^pick/d" git rebase -i master; echo rc=$?; git status | head -1
echo "== in progress"; fresh; GIT_SEQUENCE_EDITOR="sed -i 1abreak" git rebase -i master 2>/dev/null; git rebase master; echo rc=$?; git rebase --abort
echo "== none"; git rebase --continue; echo rc=$?; git rebase --skip; echo rc=$?; git rebase --abort; echo rc=$?
echo "== edit skip"; fresh; GIT_SEQUENCE_EDITOR="sed -i 1s/^pick/edit/" git rebase -i master; echo rc=$?; git rebase --skip; echo rc=$?; git log --format=%s -4
echo "== edit amend"; fresh; GIT_SEQUENCE_EDITOR="sed -i 2s/^pick/edit/" git rebase -i master; echo E > f3; git add f3; git commit -q --amend -m t2e; git rebase --continue; echo rc=$?; git log --format=%s -4
echo "== edit new commit"; fresh; GIT_SEQUENCE_EDITOR="sed -i 2s/^pick/edit/" git rebase -i master; echo N > nn; git add nn; git rebase --continue; echo rc=$?; git add nn; git commit -qm extra; git rebase --continue; echo rc=$?; git log --format=%s -5
echo "== becomes empty -i"; fresh; git checkout -q -b up master; echo t1 > f2; git add f2; git commit -qm "same as t1"; git checkout -q topic; GIT_SEQUENCE_EDITOR=true git rebase -i up; echo rc=$?; git status | head -5
