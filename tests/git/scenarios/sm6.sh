git config --global protocol.file.allow always
git init -q sub; cd sub; git commit -q --allow-empty -m s; cd ..
git init -q r; cd r; mkdir d; git submodule add -q ../sub d/s; git commit -qm x
git mv d e; echo rc=$?; cat .gitmodules; cat e/s/.git; git -C .git/modules/d/s config core.worktree; git status -s; git status
git diff --cached --stat; git diff --cached -M | head -20; git commit -m mv; echo rc=$?
echo x >> .gitmodules; git mv e/s f; echo rc=$?; git checkout .gitmodules
git config -f .gitmodules --unset submodule.d/s.path; git add .gitmodules; git mv e/s f; echo rc=$?; git status -s; git submodule status; echo rc=$?
git log --stat --oneline -1 HEAD; git show --stat --format=%s HEAD
