n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q r; cd r; c base; git checkout -q -b topic; c t1; c t2; c t3; git checkout -q master; c m1; git checkout -q topic
git rebase master; git log --oneline --graph -5; git rebase master
git checkout -q -b c1 master; echo X > f3; git add f3; git commit -qm cx; git checkout -q topic
git rebase c1; echo rc=$?; git status; echo R > f3; git add f3; GIT_EDITOR=true git rebase --continue; echo rc=$?
GIT_SEQUENCE_EDITOR="sed -i -e 2s/^pick/squash/ -e 3s/^pick/reword/" GIT_EDITOR="sed -i 1s/\$/!/" git rebase -i master; git log --format='%s|%b' -3
echo dirty > f2; git rebase --autostash -f HEAD~1; cat f2; git reflog -4
