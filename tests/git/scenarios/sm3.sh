git config --global protocol.file.allow always
git init -q inner; cd inner; echo i > i; git add i; git commit -qm i1; cd ..
git init -q sub; cd sub; echo s > s; git add s; git commit -qm s1; git submodule add -q ../inner in; git commit -qm withinner; cd ..
git init -q r; cd r; echo a > a; git add a; git commit -qm a
git submodule add ../sub; echo rc=$?; git submodule status --recursive; git submodule update --init --recursive; git submodule status --recursive
git submodule foreach --recursive 'echo $displaypath'
git submodule add ../sub; echo rc=$?; git submodule add ../sub other; echo rc=$?; git submodule add ../nope x; echo rc=$?
git submodule add -b master --name nm ../inner p/q; echo rc=$?; cat .gitmodules; git config -l | grep '^submodule'
mkdir d; cd d; git submodule add ../../inner here; echo rc=$?; git submodule; cd ..
git commit -qm subs
git submodule deinit; echo rc=$?
echo x > sub/new; git submodule deinit sub; echo rc=$?; git submodule deinit -f sub; echo rc=$?; ls -a sub; git submodule
git submodule deinit --all; echo rc=$?; git submodule; git config -l | grep '^submodule'
git submodule update --init p/q; git submodule
git submodule status nope; echo rc=$?; git submodule update nope; echo rc=$?; git submodule bogus; echo rc=$?
git submodule status --cached
