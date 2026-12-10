git init -q
echo a > a.txt; git add a.txt; git commit -q -m one
printf 'l1\nl2\nl3\nl4\nl5\nl6\nl7\nl8\nl9\nl10\n' > b.txt; git add b.txt; git commit -q -m "two

body of two
second line"
sed -i 's/l5/L5/' b.txt; git mv a.txt c.txt; git commit -q -am three
git tag v1; git tag -a v2 -m "version 2" HEAD~1
git log -p
git log --stat --oneline
git log --oneline -p -1
git log --format='%h|%t|%p|%an|%ae|%al|%ai|%aI|%as|%aD|%at|%cn|%ct|%s|%b|%d|%D|%%|%x41|%n-' -2
git log --pretty=format:'%h %s' 
echo
git log --pretty=short -1; git log --pretty=full -1; git log --pretty=fuller -1; git log --pretty=raw -1; git log --pretty=reference
git log --decorate --oneline; git log --decorate=full -1
git log --name-status; git log --name-only --oneline; git log --numstat --oneline; git log --shortstat --oneline; git log --summary --oneline
git log --date=iso -1; git log --date=short -1 ; git log --date=rfc -1; git log --date=raw -1; git log --date=unix -1; git log --date=iso-strict -1; git log --date=format:'%Y/%m/%d %H' -1
git show v2; git show v1 --stat; git show HEAD~2 --format=%s
git show HEAD^{tree}; git show HEAD:b.txt | head -2
git diff HEAD~2 HEAD; git diff HEAD~2..HEAD --stat; git diff --name-status HEAD~1
git log --oneline v1..; git log --oneline HEAD~2..HEAD; git log --oneline -- b.txt; git log --oneline --reverse; git log --oneline -n2 --skip=1
git log --author=Ada --oneline; git log --grep=two --oneline; git log --oneline --format=%s --since=2020-01-01 | head -1
git rev-list HEAD; git rev-list --count HEAD; git rev-list --max-count=1 HEAD
git describe; git describe --tags; git describe --always HEAD~2; git describe --long --tags
git blame b.txt
git shortlog HEAD; git shortlog -sn HEAD; git shortlog -se HEAD
git reflog
