git config --global protocol.file.allow always
git init -q sub; cd sub; echo s > s; git add s; git commit -qm s1; git tag v1; echo t > t; git add t; git commit -qm s2; cd ..
git init -q r; cd r; echo a > a; git add a; git commit -qm a
git submodule add -q ../sub lib/sub; echo rc=$?; git commit -qm addsub; cd ..
git clone r c; cd c; git submodule; git submodule status; ls lib/sub | wc -l
git submodule init; echo rc=$?; git config -l | grep submodule; git submodule
git submodule update; echo rc=$?; git submodule; cat lib/sub/.git; git -C lib/sub status | head -2
git submodule update; echo rc=$?
git -C lib/sub checkout -q v1; git submodule update; git submodule
git submodule foreach 'echo $name $sm_path $displaypath $sha1 $toplevel; git log --oneline -1'
cd lib; git submodule; git submodule foreach pwd; cd ..
git submodule sync; git config submodule.lib/sub.url
git submodule set-url lib/sub ../sub2; cat .gitmodules; git config submodule.lib/sub.url
git submodule set-branch -b dev lib/sub; cat .gitmodules; git submodule set-branch -d lib/sub; cat .gitmodules
git submodule deinit lib/sub; echo rc=$?; ls -a lib/sub; git submodule; git config -l | grep submodule
git submodule deinit lib/sub; echo rc=$?
git submodule update --init; echo rc=$?; git submodule
cd ..; git clone -q --recurse-submodules r c2; echo rc=$?; git -C c2 submodule
git clone --recurse-submodules r c3 2>&1; echo rc=$?
