git init -q sub; cd sub; echo s > s; git add s; git commit -qm s1; git tag v1; echo t > t; git add t; git commit -qm s2; cd ..
git init -q r; cd r; echo a > a; git add a; git commit -qm a
git submodule add ../sub; echo rc=$?
git config --global protocol.file.allow always
git submodule add ../sub; echo rc=$?
cat .gitmodules; git status; git status -s; git diff --cached; git submodule; git submodule status
cat sub/.git; ls ../r/.git/modules; git config -l | grep submodule
git commit -qm addsub
git -C sub checkout -q v1; git status -s; git submodule; git diff; git status
echo dirty >> sub/s; git status -s; git diff; git status | grep sub
git -C sub checkout -q .; echo u > sub/u; git status -s; git status | grep sub; rm sub/u
git submodule update; echo rc=$?; git submodule
