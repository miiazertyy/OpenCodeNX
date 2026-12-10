git config --global protocol.file.allow always
git init -q sub; cd sub; echo s > s; git add s; git commit -qm s1; echo t > t; git add t; git commit -qm s2; cd ..
git init -q r; cd r; git submodule add -q ../sub; git commit -qm add
(cd sub; echo u > u; git add u; git commit -qm s3; echo v >> s; git commit -qam s4)
git diff; git diff --submodule; git diff --submodule=log; git diff --submodule=short; git diff --submodule=diff
git -C sub checkout -q HEAD~3; git diff --submodule=log; git diff --submodule=diff
git -C sub checkout -q master; echo w > sub/w; echo z >> sub/s; git diff --submodule=log; git diff --submodule=diff; git diff --stat
git config diff.submodule log; git diff; git -C sub checkout -q -- s; rm sub/w; git add sub; git diff --cached; git commit -qm up; git log -p -1 --format=%s
git show --submodule=diff --format=%s
