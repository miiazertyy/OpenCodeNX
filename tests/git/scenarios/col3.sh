mkdir r; cd r; git init -q
printf 'void f() {\n  a;\n  b;\n  c;\n  d;\n}\n' > m.c; git add -A; git commit -qm init
git checkout -qb x; sed -i 's/b;/B;/' m.c; git commit -qam x
git checkout -q master; sed -i 's/b;/bb;/' m.c; git commit -qam m
git merge -q x
git diff --color
git diff --color --stat
git status --short
