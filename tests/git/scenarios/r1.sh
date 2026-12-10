mkdir up && cd up && git init -q && echo a > a.txt && git add . && git commit -q -m one && git tag v1 && git checkout -q -b side && echo s > s.txt && git add . && git commit -q -m side && git checkout -q master && cd ..
git clone up down; echo "rc=$?"
git clone up down; echo "rc=$?"
git clone nope x; echo "rc=$?"
cd down; git remote; git remote -v; git branch -a; git status; git log --oneline --all --decorate=short
git ls-remote; git ls-remote origin; git ls-remote --heads ../up; git ls-remote --tags; git ls-remote --symref origin HEAD; git ls-remote origin 'refs/heads/s*'; git ls-remote --exit-code origin nothere; echo "rc=$?"
cd ../up; echo b >> a.txt; git commit -q -am two; git branch -D -q side; git checkout -q -b new; git commit -q --allow-empty -m new; git tag v2; git checkout -q master; cd ../down
git fetch; echo "rc=$?"; git status -sb; git fetch -p; git fetch; git fetch -v; git branch -r
git pull; echo "rc=$?"; git log --oneline -3
echo c > c.txt; git add c.txt; git commit -q -m local; git push; echo "rc=$?"
git push origin HEAD:refs/heads/pushed; git push -u origin master:topic; git branch -vv; git push origin --delete topic; git push origin nope; echo "rc=$?"
cd ../up; git checkout -q --detach; cd ../down; git push; echo "rc=$?"; git push --tags; git push origin v1
cd ../up; git checkout -q master; git reset -q --hard HEAD~1; git commit -q --allow-empty -m diverge; git checkout -q --detach; cd ../down
git push; echo "rc=$?"; git push -f; echo "rc=$?"
git remote add other ../up; git remote; git remote add other x; echo "rc=$?"; git remote rename other second; git remote -v; git remote remove second; git remote get-url origin; git remote set-url origin ../up/.git; git remote get-url origin; git remote show; git remote show -n origin; git remote rm nope; echo "rc=$?"
