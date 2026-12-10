git init -q r; cd r
for i in 1 2 3; do echo $i > f$i; git add f$i; git commit -q -m c$i; done
git checkout -q -b side HEAD~1; echo s > s; git add s; git commit -q -m side; git checkout -q master
echo dangling | git hash-object -w --stdin
git gc; echo rc=$?
ls .git/objects/pack | sed 's/-[0-9a-f]*\./-X./' | sort
find .git/objects -type f | grep -v pack/ | sort
cat .git/packed-refs
git count-objects -v | grep -v size-pack
git fsck; echo rc=$?
git log --oneline --all --graph | cat
git gc --prune=now; echo rc=$?
ls .git/objects/pack | sed 's/-[0-9a-f]*\./-X./' | sort
git count-objects -v | grep -v size-pack
git fsck --unreachable; echo rc=$?
git gc --auto; echo rc=$?
git -c gc.auto=1 gc --auto; echo rc=$?
git reflog expire --expire=now --all; git reflog | cat
git branch -D -q side; git gc --prune=now -q; git fsck --unreachable; git count-objects -v | grep in-pack
git reflog | cat
