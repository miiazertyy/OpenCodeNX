mkdir r; cd r; git init -q; echo a > a; git add a; git commit -qm first
git checkout -q -b side; echo s > a; git commit -qam s; git checkout -q master; echo m > a; git commit -qam m; git merge side >/dev/null; echo X > a; git add a; git commit --no-edit; echo rc=$?; git log -1 --format='[%B]'
git checkout -q -b s2 HEAD~1; echo t > a; git commit -qam t; git checkout -q master; git merge s2 >/dev/null; echo Y > a; git add a; git merge --continue; echo rc=$?; GIT_EDITOR=true git merge --continue; echo rc=$?; git log -1 --format='[%B]'
git checkout -q -b s3 HEAD~2; echo u > a; git commit -qam u; git checkout -q master; git cherry-pick s3 >/dev/null 2>&1; echo Z > a; git add a; git cherry-pick --continue; echo rc=$?; git log -1 --format='[%B]'
