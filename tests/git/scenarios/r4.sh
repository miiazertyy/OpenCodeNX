git init -q --bare hub.git; git clone -q hub.git a; cd a; echo 1 > f; git add f; git commit -q -m one; git push -u origin master
cd ..; git clone hub.git b; cd a; echo 2 >> f; git commit -q -am two; git tag v1; git push --tags; git push; cd ../b
echo b > g; git add g; git commit -q -m bside; git push; echo "rc=$?"
git fetch; git status -sb; git pull --no-rebase -q; git cat-file -p HEAD; git push; git ls-remote --heads origin; git remote -v
