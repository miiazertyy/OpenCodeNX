git init -q a; cd a
n=0; c() { n=$((n+1)); d="2026-12-01T10:$(printf %02d $n):00+0100"; echo $n > f; git add f; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "c$n"; }
c; git tag -a -m one v1.0; c; git tag v1.1-rc1; c; git tag -a -m two v1.1; c; git tag -a -m beta beta-1; c
git describe
git describe --match 'v*'
git describe --match 'v*' --match 'beta*'
git describe --exclude 'beta*'
git describe --exclude 'beta*' --exclude 'v1.1'
git describe --tags --exclude 'beta*' --exclude 'v1.1'
git describe --match 'v*' --exclude 'v1.1'
git describe --match 'nothing*'; echo rc=$?
git describe --exclude '*'; echo rc=$?
git describe --tags --match 'v1.1-*'
git describe --no-match --match 'v1.0'
git describe --match 'v1.0' --no-exclude --exclude 'v1.0'; echo rc=$?
git branch side HEAD~3
git describe --all
git describe --all --match 'side'
git describe --all --match 'master' HEAD~1
git describe --all --exclude 'v*' --exclude 'beta*' HEAD~3
git describe --all --exclude 'v*' HEAD~1
git describe --all --match '*' HEAD~2
git describe --long --match 'v1.0' --abbrev=4
git describe --candidates=1 --exclude beta-1
git describe --exact-match --exclude v1.1 HEAD~1; echo rc=$?
git describe --always --match zz
