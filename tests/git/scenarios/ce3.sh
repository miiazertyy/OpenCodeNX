mkdir r; cd r; git init -q; echo a > a; git add a; git commit -qm first
echo b > a; git add a; GIT_EDITOR=cat git commit --fixup HEAD; echo rc=$?
echo c > a; git add a; GIT_EDITOR=cat git commit --squash HEAD~1; echo rc=$?
echo d > a; git add a; GIT_EDITOR=cat git commit -C HEAD~1; echo rc=$?
echo e > a; git add a; GIT_EDITOR=cat git commit -F - <<<"from stdin"; echo rc=$?
echo f > a; GIT_EDITOR="sed -i 1s/^/X/" git commit -a --amend -q; git log -1 --format=%s; git reflog -1
echo g > a; GIT_EDITOR=false git commit -a; echo rc=$?
echo "== no change"; GIT_EDITOR=cat git commit --amend --allow-empty -q --no-edit; echo rc=$?
