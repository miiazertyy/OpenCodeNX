git config --global protocol.file.allow always
git init -q sub; cd sub; echo s>s; git add s; git commit -qm s1; git commit -q --allow-empty -m s2; cd ..
git init -q r; cd r; git submodule add -q ../sub; git diff --cached --submodule=log; git diff --cached --submodule=diff; git commit -qm a
git -C sub checkout -q HEAD~1; (cd sub; git commit -q --allow-empty -m side); git diff --submodule=log --color | cat -v
echo w > sub/w; echo m >> sub/s; git diff --submodule=log --ignore-submodules=none --color | cat -v; git diff --submodule=diff --color | cat -v
git diff --submodule=log --ignore-submodules=dirty; git diff --submodule=diff --ignore-submodules=all; echo rc=$?
git rm -q --cached sub; git diff --cached --submodule=log; git diff --cached --submodule=diff; git diff --cached --submodule=log -R; git diff --cached --submodule=diff -R
git diff --cached --no-prefix; git diff --cached --src-prefix=x/ --dst-prefix=y/; git diff --cached --submodule=diff --src-prefix=L/ --dst-prefix=R/
git commit -qm rm; git log -p --submodule=log --format=%s; git log -p --submodule=diff --format=%s -1 HEAD~1; git show --no-prefix --format=%s HEAD~1
