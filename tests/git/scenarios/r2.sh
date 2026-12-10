git init -q --bare hub.git
git clone hub.git a; echo "rc=$?"
cd a; echo 1 > f; git add f; git commit -q -m one; git push; echo "rc=$?"; git push origin master; echo "rc=$?"; git status -sb; cd ..
git clone hub.git b 2>&1; cd b; git log --oneline; git branch -vv; cd ..
git clone -q --bare hub.git c.git; ls c.git | head -3; git clone --depth 1 hub.git d; git clone --depth 1 file://$PWD/hub.git e; echo "rc=$?"; git -C e log --oneline; cat e/.git/shallow | wc -l
git clone -b nope hub.git f; echo "rc=$?"; git clone -o up -b master hub.git g; git -C g remote; git -C g branch -vv
cd a; echo 2 >> f; git commit -q -am two; git push -q; cd ../b
echo b >> f; git commit -q -am bside; git push; echo "rc=$?"
git fetch; git push; echo "rc=$?"
git pull; echo "rc=$?"
git pull --ff-only; echo "rc=$?"
git -c pull.rebase=false pull; echo "rc=$?"; git log --oneline --graph -4 | cat; git diff --name-only HEAD~1
git checkout -q -b local2; git pull; echo "rc=$?"
git checkout -q master; git push; echo "rc=$?"
cd ../a; git pull -q; git tag t1; git push origin t1; git tag -f t1 HEAD~1; git push origin t1; echo "rc=$?"; git push -f origin t1; cd ../b
git fetch; echo "rc=$?"; git fetch --tags; echo "rc=$?"; git fetch origin master; git fetch origin master:tmp; git fetch origin 'refs/heads/*:refs/remotes/x/*'; git fetch nope; echo "rc=$?"
cd ../a; git commit -q --amend -m amended; git push -f; cd ../b; git fetch; echo "rc=$?"; cat .git/FETCH_HEAD
cd ..; git -C d config --get-all remote.origin.fetch; git -C d branch -a
