git init -q r; cd r
echo a > a; git add a; git commit -q -m one
git maintenance run; echo rc=$?
ls .git/objects/pack | sed 's/-[0-9a-f]*\./-X./' | sort
git maintenance run --task=pack-refs --task=commit-graph; echo rc=$?
cat .git/packed-refs
git maintenance run --task=bogus; echo rc=$?
git maintenance run --task=gc --task=gc; echo rc=$?
git maintenance run --auto; echo rc=$?
git maintenance run --schedule=daily --auto; echo rc=$?
git maintenance register; echo rc=$?
git config --global --get-all maintenance.repo | sed "s|.*/|/X/|"
git config maintenance.auto; git config maintenance.strategy
git maintenance register; git config --global --get-all maintenance.repo | wc -l
git maintenance unregister; echo rc=$?
git config --global --get-all maintenance.repo; echo rc=$?
git maintenance unregister; echo rc=$?
git maintenance unregister --force; echo rc=$?
git maintenance; echo rc=$?
git maintenance frob; echo rc=$?
echo b > b; git add b; git commit -q -m two
git maintenance run --task=loose-objects; echo rc=$?
find .git/objects -type f | grep -v -e pack/ -e info/ | sort
ls .git/objects/pack | sed 's/-[0-9a-f]*\./-X./' | sort
git count-objects -v | grep -v size-pack
git commit-graph write --reachable; echo rc=$?; ls .git/objects/info
git commit-graph verify; echo rc=$?
git repack -A -d; ls .git/objects/pack | sed 's/-[0-9a-f]*\./-X./' | sort
git count-objects -v | grep -v size-pack
git gc --no-prune; git count-objects -v | grep -v size-pack
git repack -a -d -n; echo rc=$?
git prune-packed; git count-objects -H
git count-objects -vH | grep -v size-pack
