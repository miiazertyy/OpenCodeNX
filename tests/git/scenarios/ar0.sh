git init -q r; cd r; mkdir -p d/e; echo hi > a; printf "bin\0x" > d/b; echo x > d/e/c; seq 1 300 > big
git add .; git add --chmod=+x d/e/c; git commit -qm m; git ls-tree -r HEAD; git log --format=%H
