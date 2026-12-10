c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
mkdir r; cd r; git init -q; n=0; c base; git checkout -q -b topic; echo T > f1; git commit -qam tt; c t2; git checkout -q master; echo M > f1; git commit -qam mm
git checkout -q topic; git rebase master; echo rc=$?; echo R > f1; git add f1; git rebase --continue; echo rc=$?; git status | head -5
GIT_EDITOR=true git rebase --continue; echo rc=$?; git log --oneline -3; git reflog -6; git reflog topic -2
echo "== edit stop dirty"; GIT_SEQUENCE_EDITOR="sed -i 1s/^pick/edit/" git rebase -i master; echo X > f2; git rebase --continue; echo rc=$?; git add f2; git rebase --continue; echo rc=$?; GIT_EDITOR=true git rebase --continue; echo rc=$?; git log --oneline -4
