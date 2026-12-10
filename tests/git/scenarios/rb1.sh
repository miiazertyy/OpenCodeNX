n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
mkdir r; cd r; git init -q; c base; git checkout -q -b topic; c t1; c t2; git checkout -q master; c m1
echo "== rebase master (from topic)"; git checkout -q topic; git rebase master; echo "rc=$?"; git log --oneline --graph --all
echo "== again"; git rebase master; echo "rc=$?"
echo "== force"; git rebase -f master; echo rc=$?; git rebase --force-rebase master 2>&1; echo rc=$?
echo "== ff"; git checkout -q -b behind master~1; git rebase master; echo rc=$?; git log --oneline -1
echo "== upstream"; git checkout -q topic; git rebase; echo rc=$?
git branch -u master; git rebase; echo rc=$?
echo "== reflog"; git reflog -6
