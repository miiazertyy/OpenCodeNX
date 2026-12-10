git status; echo "rc=$?"
git init -q
git status; echo "rc=$?"
echo hello > a.txt; mkdir -p sub/deep; echo x > sub/deep/x.txt; echo y > sub/y.txt
git status; echo "rc=$?"
git status -s; git status --porcelain; git status -sb
git add a.txt
git status
git status -s
git commit -m "first"; echo "rc=$?"
git add .
git commit -m "second" -m "body line"
echo more >> a.txt; echo new > b.txt
git status
git status -s
git diff
git diff --stat
git add a.txt
git diff --cached
git commit -q -m third
git log
git log --oneline
git log --format='%H %h %an <%ae> %ad %s'
git log -n 1 --stat
git show --stat HEAD~1
git show HEAD:a.txt
git rev-parse HEAD HEAD~1 --short HEAD
git rev-parse --abbrev-ref HEAD --show-toplevel --git-dir --is-inside-work-tree
cd sub; git rev-parse --show-prefix --show-cdup; git status -s; git ls-files; cd ..
git ls-files; git ls-files -s
git cat-file -t HEAD; git cat-file -p HEAD; git cat-file -p HEAD^{tree}; git cat-file -s HEAD:a.txt
