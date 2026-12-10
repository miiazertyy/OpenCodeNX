git init -q r; cd r
echo a > a; git add a; git commit -q -m one; git tag -a v1 -m tag; git tag light
git branch -q feature/x; git update-ref refs/remotes/origin/main HEAD
git symbolic-ref refs/remotes/origin/HEAD refs/remotes/origin/main; git update-ref refs/bisect/bad HEAD
git pack-refs; cat .git/packed-refs; find .git/refs | sort
git pack-refs --all; cat .git/packed-refs; find .git/refs | sort
git show-ref; git rev-parse feature/x v1^{}
echo b > b; git add b; git commit -q -m two
git update-ref refs/heads/feature/x HEAD; git show-ref feature/x
git pack-refs --all --no-prune; ls .git/refs/heads/feature; git show-ref feature/x
echo x | git hash-object -w --stdin
git count-objects -v
git repack; echo rc=$?; ls .git/objects/pack | sed 's/-[0-9a-f]*\./-X./'
git repack; echo rc=$?
git count-objects -v
git prune-packed -n | sort
git prune -n | sort
git repack -a -d -q; ls .git/objects/pack | sed 's/-[0-9a-f]*\./-X./'
find .git/objects -type f | grep -v pack | sort
git count-objects -v
cat .git/objects/info/packs | sed 's/-[0-9a-f]*\./-X./'
cat .git/info/refs
git log --oneline --all | cat
git fsck; echo rc=$?
