git config --global protocol.file.allow always
git init -q sub; cd sub; echo s > s; git add s; git commit -qm s1; echo t > t; git add t; git commit -qm s2; cd ..
git init -q r; cd r; echo a > a; git add a; git commit -qm a; git submodule add -q ../sub; git commit -qm add
st() { echo "== $1"; git status | sed -n '/^Changes not/,$p'; git status -s; git status --porcelain; git status --porcelain=v2; git diff; git diff --stat; }
echo u > sub/u; st untracked
rm sub/u; echo m >> sub/s; st modified
git -C sub checkout -q .; git -C sub checkout -q HEAD~1; st newcommits
git add sub; git status; git status -s; git status --porcelain=v2; git diff --cached
echo m >> sub/s; git status -s; git status --porcelain=v2; git diff --submodule=short; git commit -qam x; git status -s
git -C sub checkout -q .; git -c status.submoduleSummary=true status | tail -4
git status --ignore-submodules=all -s; git status --ignore-submodules=dirty -s; echo m >> sub/s; git status --ignore-submodules=dirty -s; git status --ignore-submodules=untracked -s
