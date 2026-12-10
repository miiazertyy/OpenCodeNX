c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
git init -q up; cd up; c a; c b; cd ..; git clone -q up r; cd r; c c1; git tag v1.0; git tag -a -m "annotated tag
with body" v1.10; c c2; git tag v1.2 HEAD; git tag -a -m "on tag" vtt v1.10; git checkout -q -b feat; c f1; git checkout -q master
git branch --set-upstream-to=origin/master feat >/dev/null; git symbolic-ref refs/heads/sym refs/heads/feat
git for-each-ref
git for-each-ref refs/heads; git for-each-ref refs/hea; git for-each-ref 'refs/tags/v1.*' refs/remotes/origin/HEAD
git for-each-ref --format='%(refname) %(refname:short) %(refname:lstrip=1) %(refname:lstrip=-1) %(refname:rstrip=1) %(refname:rstrip=-2) %(refname:strip=2)'
git for-each-ref --format='%(objectname:short) %(objectname:short=10) %(objecttype) %(objectsize) %(HEAD)%(symref) %(symref:short)'
git for-each-ref --format='%(upstream) %(upstream:short) %(upstream:track) %(upstream:trackshort) %(upstream:track,nobracket) %(upstream:remotename) %(upstream:remoteref) %(push) %(push:short)' refs/heads
git for-each-ref --format='%(tree) %(parent) %(numparent) | %(object) %(type) %(tag) | %(*objectname) %(*objecttype) %(*subject)' refs/tags
git for-each-ref --format='%(author)|%(authorname)|%(authoremail)|%(authoremail:trim)|%(authoremail:localpart)|%(authordate)|%(committerdate:iso)|%(committerdate:short)|%(committerdate:unix)|%(committerdate:raw)|%(committerdate:format:%Y/%m)' refs/heads/master
git for-each-ref --format='%(tagger)|%(taggername)|%(taggerdate:relative)|%(creator)|%(creatordate)' refs/tags
git for-each-ref --format='[%(subject)][%(subject:sanitize)][%(body)][%(contents)][%(contents:subject)][%(contents:body)][%(contents:lines=1)][%(contents:size)]' refs/tags/v1.10
git for-each-ref --format='%(if)%(upstream)%(then)tracks %(upstream:short)%(else)no upstream%(end) %(if:equals=master)%(refname:short)%(then)M%(else)-%(end)%(if:notequals=feat)%(refname:short)%(then)!%(end)' refs/heads
git for-each-ref --format='%(align:20,right)%(refname:short)%(end)|%(align:width=12,position=middle)%(objecttype)%(end)|%(align:5)%(refname)%(end)|' refs/heads
git for-each-ref --format='%(color:red)%(refname:short)%(color:reset) %%(lit) %(objecttype)' --color=always refs/heads; git for-each-ref --format='%(color:green)x%(color:reset)' refs/heads/master
git for-each-ref --sort=-refname --count=3; git for-each-ref --sort=objecttype --sort=-refname --format='%(objecttype) %(refname)'
git for-each-ref --sort=version:refname --format='%(refname:short)' refs/tags; git for-each-ref --sort=-v:refname --format='%(refname:short)' refs/tags; git for-each-ref --sort=committerdate --sort=refname --format='%(refname)'; git for-each-ref --sort=creatordate --format='%(refname)' refs/tags
git for-each-ref --shell --format='%(refname) %(subject)' refs/tags/v1.10; git for-each-ref --perl --format='%(refname)' refs/heads/master; git for-each-ref --python --format='%(refname)' refs/heads/master; git for-each-ref --tcl --format='%(refname)' refs/heads/master
git for-each-ref --points-at=HEAD --format='%(refname)'; git for-each-ref --merged=v1.0 --format='%(refname)'; git for-each-ref --no-merged=v1.0 --format='%(refname)'; git for-each-ref --contains=v1.10 --format='%(refname)'; git for-each-ref --no-contains=master --format='%(refname)'
git for-each-ref --exclude='refs/tags/v1.1*' --format='%(refname)' refs/tags; git for-each-ref --omit-empty --format='%(upstream:short)'; echo ---
git for-each-ref --format='%(bogus)'; echo rc=$?; git for-each-ref --format='%(refname:foo)'; echo rc=$?; git for-each-ref --format='%(if)x'; echo rc=$?; git for-each-ref --format='%(end)'; echo rc=$?; git for-each-ref --sort=bogus; echo rc=$?; git for-each-ref --format='%(refname' ; echo rc=$?; git for-each-ref --count=x; echo rc=$?; git for-each-ref --points-at=nope; echo rc=$?
git for-each-ref --format='%(worktreepath)|%(describe)|%(raw:size)|%(ahead-behind:master)' refs/heads
