git config --global protocol.file.allow always
git init -q sub; cd sub; echo s > s; git add s; git commit -qm s1; echo t > t; git add t; git commit -qm s2; cd ..
git init -q r; cd r; echo a > a; git add a; git commit -qm a; git submodule add -q ../sub; git submodule add -q ../sub s2; git commit -qm add
git submodule foreach 'test $name = sub'; echo rc=$?
git submodule foreach --quiet 'echo $sm_path'
git -C sub checkout -q HEAD~1; git submodule summary; git submodule summary --files; git add sub; git submodule summary --cached; git commit -qm back
git submodule summary HEAD~1
(cd ../sub; echo n > n; git add n; git commit -qm s3)
git submodule update --remote sub; echo rc=$?; git submodule status
git config submodule.s2.update none; git submodule update --remote; echo rc=$?; git config --unset submodule.s2.update
git submodule update --remote --merge s2; echo rc=$?; git -C s2 log --oneline -1
git submodule update --rebase s2; echo rc=$?
git config submodule.sub.url "$(dirname "$(pwd)")/nope"; rm -rf .git/modules/sub; rm -rf sub; mkdir sub; git submodule update sub; echo rc=$?
git config submodule.sub.url "$(dirname "$(pwd)")/sub"; git submodule update sub; echo rc=$?
git rm sub; echo rc=$?; git status -s; cat .gitmodules; ls -a | tr '\n' ' '; echo; ls .git/modules
git commit -qm rmsub; git mv s2 moved; echo rc=$?; cat .gitmodules; cat moved/.git; git status -s; git submodule status
