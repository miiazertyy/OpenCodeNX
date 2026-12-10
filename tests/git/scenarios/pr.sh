n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q --bare up.git; git clone -q up.git a 2>&1; cd a; c base; git push -q origin master 2>&1; cd ..; git clone -q up.git b; cd a; c a1; git push -q 2>&1; cd ../b
echo "== ff"; git pull --rebase; echo rc=$?; git log --oneline -3
echo "== replay"; cd ../a; c a2; git push -q; cd ../b; c b1; c b2; git pull --rebase; echo rc=$?; git log --oneline -5; git reflog -6
echo "== up to date"; git pull --rebase; echo rc=$?
echo "== dirty"; cd ../a; c a3; git push -q; cd ../b; echo d > f2; git pull --rebase; echo rc=$?; git add f2; git pull --rebase; echo rc=$?; git reset -q --hard
echo "== autostash"; echo d > f2; git pull --rebase --autostash; echo rc=$?; git status -s; git checkout -- f2
echo "== config"; cd ../a; c a4; git push -q; cd ../b; c b3; git config pull.rebase true; git pull; echo rc=$?; git log --oneline -3
echo "== conflict"; cd ../a; echo A > f1; git commit -qam ca; git push -q; cd ../b; echo B > f1; git commit -qam cb; git pull; echo rc=$?; git status | head -5; git rebase --abort; git log --oneline -1
echo "== upstream rewritten"; cd ../a; git reset -q --hard HEAD~1; c anew; git push -q -f 2>&1; cd ../b; git pull; echo rc=$?; git log --oneline -4
echo "== quiet"; cd ../a; c a5; git push -q; cd ../b; c b4; git pull -q --rebase; echo rc=$?
echo "== explicit"; cd ../a; c a6; git push -q; cd ../b; git pull --rebase origin master; echo rc=$?; git log --oneline -2
