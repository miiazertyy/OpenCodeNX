k=0; fresh() { k=$((k+1)); cd "$W"; mkdir r$k; cd r$k; git init -q; n=0; c base; git checkout -q -b topic; c t1; c t2; c t3; git checkout -q master; c m1; git checkout -q topic; }
c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
W=$PWD
echo "== i squash"; fresh; GIT_SEQUENCE_EDITOR="sed -i '2s/^pick/squash/'" GIT_EDITOR=true git rebase -i master; echo rc=$?; git log --format='%h %s%n%b--' -3
echo "== i fixup reword drop"; fresh; GIT_SEQUENCE_EDITOR="sed -i -e '2s/^pick/fixup/' -e '3s/^pick/drop/' -e '1s/^pick/reword/'" GIT_EDITOR="sed -i 1s/t1/T1/" git rebase -i master; echo rc=$?; git log --oneline -3
echo "== i edit"; fresh; GIT_SEQUENCE_EDITOR="sed -i '2s/^pick/edit/'" git rebase -i master; echo rc=$?; git status; echo X >> f3; git commit -q --amend -a --no-edit; git rebase --continue; echo rc=$?; git log --oneline -4
echo "== i break"; fresh; GIT_SEQUENCE_EDITOR="sed -i '1a break'" git rebase -i master; echo rc=$?; git status | head -9; git rebase --continue; echo rc=$?
echo "== i empty todo"; fresh; GIT_SEQUENCE_EDITOR="sed -i '/^pick/d'" git rebase -i master; echo rc=$?
echo "== i noop"; fresh; GIT_SEQUENCE_EDITOR="true" git rebase -i master; echo rc=$?
echo "== i bad cmd"; fresh; GIT_SEQUENCE_EDITOR="sed -i '1s/^pick/frob/'" git rebase -i master; echo rc=$?; git status -sb | head -2
echo "== i todo content"; fresh; GIT_SEQUENCE_EDITOR="cat" git rebase -i master; echo rc=$?
echo "== autosquash"; fresh; echo y > f2; git commit -qam "fixup! t1"; echo z > f3; git commit -qam "squash! t2"; GIT_SEQUENCE_EDITOR=cat GIT_EDITOR=true git rebase -i --autosquash master; echo rc=$?; git log --format='%s|%b' -3
echo "== exec i"; fresh; GIT_SEQUENCE_EDITOR=cat git rebase -i -x "echo hi" HEAD~2; echo rc=$?
echo "== reflog topic"; git reflog topic -3
echo "== editor fail"; fresh; GIT_SEQUENCE_EDITOR=false git rebase -i master; echo rc=$?; git status -sb | head -1
echo "== squash editor fail"; fresh; GIT_SEQUENCE_EDITOR="sed -i '2s/^pick/squash/'" GIT_EDITOR=false git rebase -i master; echo rc=$?; git status | head -12
