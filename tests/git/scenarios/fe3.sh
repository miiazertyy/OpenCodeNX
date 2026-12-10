c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
git init -q up; cd up; c a; c b; git checkout -q -b gone; cd ..; git clone -q up r; cd r; git checkout -q gone; git -C ../up checkout -q master; git -C ../up branch -q -D gone; git fetch -q -p
git checkout -q master; c c1; git tag v1.0; git tag -a -m "annotated" v1.10; git symbolic-ref refs/heads/sym refs/heads/master
git commit -q --allow-empty -m "subj

body

Signed-off-by: Ada <a@x.org>
Reviewed-by: Bob <b@x.org>
  folded line"
git branch -q loc master~1; git branch -q --set-upstream-to=master loc 2>&1; git branch -q other; git config branch.other.remote origin; git config branch.other.merge refs/heads/zzz
git update-ref refs/tree HEAD^{tree}; git update-ref refs/blob HEAD:a; git symbolic-ref refs/heads/broken refs/heads/nothere; git stash -q 2>/dev/null; echo x > a; git stash -q
git merge -q --no-ff -m merge loc 2>/dev/null; git checkout -q -b mrg; git checkout -q master
F='git for-each-ref --format'
$F '%(flag)|%(*refname)|%(*symref)|%(author:foo)|%(authorname:mailmap)|%(authoremail:mailmap)|%(committer:x)|%(*objecttype)|%(objecttype)|%(numparent)'
$F '[%(trailers:key=Signed-off-by)][%(contents:trailers:key=reviewed-by,valueonly=yes)][%(trailers:only=no,unfold=yes)][%(trailers:key)]' refs/heads/master; echo rc=$?
$F '[%(trailers:key=reviewed-by,valueonly,separator=%x3B)]' refs/heads/master
$F '%(refname:short) %(upstream) %(upstream:short) %(upstream:track) %(upstream:trackshort) %(upstream:remotename) %(upstream:remoteref) %(upstream:lstrip=-1) %(push) %(push:track)' refs/heads
git config push.default current; $F '%(refname:short) %(push) %(push:short) %(push:remotename) %(push:track)' refs/heads; git config push.default upstream; $F '%(refname:short) %(push)' refs/heads
git config push.default nothing; $F '%(refname:short) %(push)' refs/heads; git config push.default matching; $F '%(refname:short) %(push)' refs/heads; git config --unset push.default
git config remote.pushDefault origin; $F '%(refname:short) %(push) %(push:remotename)' refs/heads; git config remote.origin.push 'refs/heads/*:refs/heads/up/*'; $F '%(refname:short) %(push) %(push:remoteref)' refs/heads
git config --unset remote.pushDefault; git config --unset remote.origin.push
$F '%(objectname:short=50)|%(contents:lines=0)|%(symref:lstrip=1)|%(symref:short)|%(*creator)|%(creator)' refs/heads/sym refs/tags/v1.10
$F '%(raw)' --shell refs/heads/master; echo rc=$?; $F '%(raw:size)' --shell refs/heads/master; $F '%(raw)' --perl refs/blob; $F '%(raw)' refs/blob
$F '' refs/heads/master; echo rc=$?; $F '100%x %' refs/heads/master; $F '%(color:bold red)a%(color:#ff0000)b%(color:reset)' --color refs/heads/master | od -c | head
git branch -q B; git branch -q a; git for-each-ref --ignore-case --format='%(refname)' refs/heads; git for-each-ref --format='%(refname)' refs/heads
$F '%(if:equals=a b)%(contents:subject)%(then)Y%(else)N%(end)|%(align:middle,10)x%(end)|%(align:10,middle)y%(end)|' refs/heads/master
git for-each-ref --sort=authordate --format='%(refname)' refs/tags; git for-each-ref --sort=taggerdate --sort=-refname --format='%(refname)' refs/tags
git for-each-ref --merged=HEAD --format='%(refname)'; git for-each-ref --no-merged master --format='%(refname)' ; git for-each-ref --contains master~1 --no-contains master --format='%(refname)'; git for-each-ref --merged --merged=v1.0 --format='%(refname)'
git for-each-ref --exclude refs/heads --exclude 'refs/tags/*' --format='%(refname)'; git for-each-ref --points-at master^{tree} --format='%(refname)'
