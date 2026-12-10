git config --global protocol.file.allow always
git init -q sub; cd sub; echo s > s; git add s; git commit -qm s1; echo t > t; git add t; git commit -qm s2; cd ..
git init -q r; cd r; echo a > a; git add a; git commit -qm a
git submodule add ../sub 2>&1; git submodule add -q ../sub s2; git commit -qm add; git submodule status
cat .gitmodules; cat sub/.git; git config submodule.sub.url
(cd ../sub; echo n > n; git add n; git commit -qm s3)
git submodule update --remote sub; git status -s; git diff --submodule=log; git submodule summary
echo x >> sub/s; echo u > sub/u; git status; git status --porcelain=v2 | cut -c1-12
git diff --submodule=diff; git diff
git -C sub checkout -q -- s; rm sub/u; git commit -qam up
git submodule foreach 'echo $name $sm_path $displaypath'
git mv s2 moved; git status -s; cat moved/.git; git commit -qm mv; git submodule status
git submodule deinit moved; ls moved | wc -l; git submodule update --init moved 2>&1; git submodule status moved
cd ..; git clone -q --recurse-submodules r c 2>&1; git -C c submodule status
cd r; git rm -q sub; git status -s; ls .git/modules; git submodule status
