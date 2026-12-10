git init -q a; cd a
n=0; c() { n=$((n+1)); d="2026-12-01T10:$(printf %02d $n):00+0100"; echo $n > f; git add f; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "c$n"; }
c; git tag -a -m one v1; c; git tag light; c
git describe --all
git describe --all HEAD~1
git describe --all --exclude light HEAD~1
git describe --tags HEAD~1
git describe --tags --exclude 'l*'
git describe HEAD~1
git describe --match light; echo rc=$?
git describe --tags --match light --long
echo x > f; git describe --dirty --exclude nothing; git describe --dirty=-wip --match 'v*'
git checkout -q -- f
git checkout -q -b side HEAD~2; echo s > g; git add g; GIT_COMMITTER_DATE="2026-12-01T10:20:00+0100" git commit -q -m side; git tag -a -m s s1; git checkout -q master
GIT_COMMITTER_DATE="2026-12-01T10:30:00+0100" git merge -q --no-edit side
git describe; git describe --first-parent; git describe --exclude s1
git describe --match s1 --first-parent; echo rc=$?
git describe --all --match 'side' --exclude 's*'; echo rc=$?
git describe --all --match 's*'
git describe --tags --match v1 --match s1 HEAD^2
