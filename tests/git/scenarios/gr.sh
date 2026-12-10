mkdir r; cd r; git init -q
n=0
n=$((n+1)); echo base > f$n; git add -A; GIT_COMMITTER_DATE="@1796119200 +0000" GIT_AUTHOR_DATE="@1796119200 +0000" git commit -q -m base
git checkout -q master
n=$((n+1)); echo c1 > f$n; git add -A; GIT_COMMITTER_DATE="@1796122800 +0000" GIT_AUTHOR_DATE="@1796122800 +0000" git commit -q -m c1
git checkout -q master
n=$((n+1)); echo c3 > f$n; git add -A; GIT_COMMITTER_DATE="@1796122800 +0000" GIT_AUTHOR_DATE="@1796122800 +0000" git commit -q -m c3
git checkout -q -b b5 master~1 2>/dev/null || git checkout -q -b b5 master
n=$((n+1)); echo c5 > f$n; git add -A; GIT_COMMITTER_DATE="@1796122800 +0000" GIT_AUTHOR_DATE="@1796122800 +0000" git commit -q -m c5
git checkout -q master
n=$((n+1)); echo c7 > f$n; git add -A; GIT_COMMITTER_DATE="@1796122800 +0000" GIT_AUTHOR_DATE="@1796122800 +0000" git commit -q -m c7
git checkout -q b5
n=$((n+1)); echo c9 > f$n; git add -A; GIT_COMMITTER_DATE="@1796122800 +0000" GIT_AUTHOR_DATE="@1796122800 +0000" git commit -q -m c9
git checkout -q b5
GIT_COMMITTER_DATE="@1796122810 +0000" GIT_AUTHOR_DATE="@1796122810 +0000" git merge -q --no-edit master >/dev/null
git checkout -q -b b13 b5~1 2>/dev/null || git checkout -q -b b13 b5
n=$((n+1)); echo c13 > f$n; git add -A; GIT_COMMITTER_DATE="@1796126410 +0000" GIT_AUTHOR_DATE="@1796126410 +0000" git commit -q -m c13
git checkout -q master
GIT_COMMITTER_DATE="@1796126420 +0000" GIT_AUTHOR_DATE="@1796126420 +0000" git merge -q --no-edit b13 >/dev/null
git checkout -q b13
n=$((n+1)); echo c16 > f$n; git add -A; GIT_COMMITTER_DATE="@1796126390 +0000" GIT_AUTHOR_DATE="@1796126390 +0000" git commit -q -m c16
git checkout -q b5
n=$((n+1)); echo c17 > f$n; git add -A; GIT_COMMITTER_DATE="@1796126360 +0000" GIT_AUTHOR_DATE="@1796126360 +0000" git commit -q -m c17
git checkout -q -b b18 b13 2>/dev/null || git checkout -q -b b18 b13
n=$((n+1)); echo c18 > f$n; git add -A; GIT_COMMITTER_DATE="@1796129960 +0000" GIT_AUTHOR_DATE="@1796129960 +0000" git commit -q -m c18
git checkout -q master
GIT_COMMITTER_DATE="@1796129970 +0000" GIT_AUTHOR_DATE="@1796129970 +0000" git merge -q --no-edit b13 >/dev/null
git checkout -q b18
GIT_COMMITTER_DATE="@1796129980 +0000" GIT_AUTHOR_DATE="@1796129980 +0000" git merge -q --no-edit b5 >/dev/null
git checkout -q b18
C=$(git commit-tree HEAD^{tree} -p HEAD -p b13 -p b5 -m octo21); git reset -q --hard $C
git checkout -q -b b22 b13~2 2>/dev/null || git checkout -q -b b22 b13
n=$((n+1)); echo c22 > f$n; git add -A; GIT_COMMITTER_DATE="@1796129980 +0000" GIT_AUTHOR_DATE="@1796129980 +0000" git commit -q -m c22
git checkout -q -b b23 master~2 2>/dev/null || git checkout -q -b b23 master
n=$((n+1)); echo c23 > f$n; git add -A; GIT_COMMITTER_DATE="@1796133580 +0000" GIT_AUTHOR_DATE="@1796133580 +0000" git commit -q -m c23
git checkout -q b23
n=$((n+1)); echo c24 > f$n; git add -A; GIT_COMMITTER_DATE="@1796133550 +0000" GIT_AUTHOR_DATE="@1796133550 +0000" git commit -q -m c24
git checkout -q b5
GIT_COMMITTER_DATE="@1796133560 +0000" GIT_AUTHOR_DATE="@1796133560 +0000" git merge -q --no-edit b23 >/dev/null
git checkout -q master
GIT_COMMITTER_DATE="@1796133570 +0000" GIT_AUTHOR_DATE="@1796133570 +0000" git merge -q --no-edit b5 >/dev/null
git checkout -q b5
n=$((n+1)); echo c27 > f$n; git add -A; GIT_COMMITTER_DATE="@1796133630 +0000" GIT_AUTHOR_DATE="@1796133630 +0000" git commit -q -m c27
git checkout -q -b b28 b22 2>/dev/null || git checkout -q -b b28 b22
n=$((n+1)); echo c28 > f$n; git add -A; GIT_COMMITTER_DATE="@1796133630 +0000" GIT_AUTHOR_DATE="@1796133630 +0000" git commit -q -m c28
git checkout -q b23
GIT_COMMITTER_DATE="@1796133640 +0000" GIT_AUTHOR_DATE="@1796133640 +0000" git merge -q --no-edit b13 >/dev/null
git checkout -q b18
n=$((n+1)); echo c30 > f$n; git add -A; GIT_COMMITTER_DATE="@1796133610 +0000" GIT_AUTHOR_DATE="@1796133610 +0000" git commit -q -m c30
git checkout -q b28
n=$((n+1)); echo c31 > f$n; git add -A; GIT_COMMITTER_DATE="@1796137210 +0000" GIT_AUTHOR_DATE="@1796137210 +0000" git commit -q -m c31
git checkout -q b18
n=$((n+1)); echo c32 > f$n; git add -A; GIT_COMMITTER_DATE="@1796137210 +0000" GIT_AUTHOR_DATE="@1796137210 +0000" git commit -q -m c32
git checkout -q b28
n=$((n+1)); echo c33 > f$n; git add -A; GIT_COMMITTER_DATE="@1796137210 +0000" GIT_AUTHOR_DATE="@1796137210 +0000" git commit -q -m c33
git checkout -q master
git log --graph --oneline --all
git log --graph --format="%h %p %s" --all --date-order
git log --graph --oneline master
git log --graph --oneline --all -15 --skip=3
git log --graph --all | head -150
git log --oneline --all --topo-order
git log --graph --oneline --all -- f3 f7 f12
git log --graph --oneline --all --no-merges | head -60
git log --graph --oneline --all --color | head -80
git log --graph --color --decorate=short -4
