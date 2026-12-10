H=http://127.0.0.1:18765/git
git init -q --bare hub.git; git -C hub.git config http.receivepack true
mkdir up; cd up; git init -q; echo a > a; git add a; git commit -q -m one; git tag v1; git push -q ../hub.git master v1; cd ..
git clone $H/hub.git c; echo "rc=$?"; cd c; git log --oneline --decorate=short; git remote -v
git ls-remote; git ls-remote --symref $H/hub.git
echo b >> a; git commit -q -am two; git push; echo "rc=$?"; git push origin HEAD:side; git push origin --delete side
cd ../up; git commit -q --allow-empty -m up; git push -q -f ../hub.git master; cd ../c
git push; echo "rc=$?"; git fetch; echo "rc=$?"; git pull --no-rebase -q; echo "rc=$?"; git log --oneline -3
git push; echo "rc=$?"
git clone $H/nope.git n; echo "rc=$?"
git clone --depth 1 $H/hub.git sh; echo "rc=$?"; git -C sh log --oneline; cat sh/.git/shallow | wc -l
git ls-remote http://127.0.0.1:18766/x; echo "rc=$?"
