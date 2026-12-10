git init -q r; cd r; git fsck; echo rc=$?
echo a > a; git add a; git fsck; echo rc=$?; git prune -n
git commit -q -m one; echo zz > z; git add z; git write-tree; git rm -q --cached z
git fsck; git prune -n
echo y > y; git add y; git commit -q -m two; git tag -a t2 -m t2; git reset -q --hard HEAD~1
git fsck; echo rc=$?
git fsck --root --tags
git fsck --unreachable --no-reflogs
git fsck --no-reflogs
git fsck --no-reflogs --no-dangling; echo rc=$?
git tag -d t2 >/dev/null
git fsck --no-reflogs --lost-found; find .git/lost-found -type f | sort
git prune -n --expire=now; git prune -v; git fsck --unreachable; git count-objects
echo == missing
git rm -q --cached a; echo a2 > a; git add a; git commit -q -m three
rm .git/objects/78/981922613b2afb6025042ff6bd878ac1994e85
git fsck; echo rc=$?
git fsck --connectivity-only; echo rc=$?
echo 1111111111111111111111111111111111111111 > .git/refs/heads/bad
git fsck; echo rc=$?
rm .git/refs/heads/bad
f=$(ls .git/objects/aa/*); chmod u+w $f; printf garbage > $f
git fsck; echo rc=$?
