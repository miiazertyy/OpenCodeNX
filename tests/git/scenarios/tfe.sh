n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q up; cd up; c base; git commit -q --allow-empty -m 'second

Body line.

Signed-off-by: Ada <ada@example.com>
Fixes: #12'; git tag v1.0 HEAD~1; git tag -a -m 'release' v1.10; git tag -a -m 'nested' v2.0-rc1 v1.10; git branch side HEAD~1; cd ..
git clone -q up r; cd r; git checkout -q -b topic origin/side; c t1; git push -q origin topic 2>/dev/null; c t2; git checkout -q master
git for-each-ref
git for-each-ref --format='%(refname:short) %(objecttype) %(objectname:short) %(upstream:short) %(upstream:track) %(push:short)' refs/heads
git for-each-ref --sort=-version:refname --format='%(refname:lstrip=2) %(*objecttype) %(taggername) %(contents:subject)' refs/tags
git for-each-ref --format='%(if)%(upstream)%(then)%(align:12)%(refname:short)%(end)|%(else)none %(refname:rstrip=-2)%(end)' refs/heads refs/remotes
git for-each-ref --shell --format='n=%(refname:short) s=%(subject)' refs/heads/master
git for-each-ref --format='%(trailers:key=Signed-off-by,valueonly)|%(contents:body)|%(HEAD)' refs/heads/master
git for-each-ref --count=2 --sort=refname --points-at=HEAD --format='%(refname) %(worktreepath)'
git for-each-ref --merged=topic --no-contains=side --format='%(refname:short)'
git for-each-ref --format='%(bogus)'; echo rc=$?
git for-each-ref --format='%(refname'; echo rc=$?
git branch --sort=-refname --format='%(refname:short)'
git tag --sort=version:refname -n1
