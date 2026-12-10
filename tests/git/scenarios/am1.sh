git init -q a; cd a; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; printf "line1\nline$n\n" > f; echo "$n" > g$n; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1" ${2:+-m "$2"}; }
c "first commit"; c "second: with body" "This is the body.
More body."; c "[topic] third"
git format-patch -q -2 -o ../p
git format-patch -1 --stdout HEAD~1 > ../one.patch
git reset -q --hard HEAD~2
git am ../p/*.patch; echo rc=$?
git log --format='%an <%ae> %ad%n%s%n%b--' --date=iso
git log -1 --format=%cd --date=iso
git reset -q --hard HEAD~2
git am -s -k ../p/0002*.patch ../p/0001*.patch; echo rc=$?
git log -2 --format='%s%n%b--'
git status --short
ls .git/rebase-apply
cat .git/rebase-apply/next .git/rebase-apply/last
git am --show-current-patch=diff | head -5
git am --skip; echo rc=$?
git log -3 --format='%s%n%b--'
git reset -q --hard HEAD~2
git am --keep-non-patch ../p/0002*.patch; git log -1 --format=%s
git reset -q --hard HEAD~1
git am -m ../p/0002*.patch; git log -1 --format=%B
