c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
git init -q up; cd up; c a; c b; cd ..; git clone -q up r; cd r; c c1; git tag v1.0; git tag -a -m "ann
second line

body" v1.10; c c2; git tag v1.2; git tag v2.0-rc1; git checkout -q -b feat; c f1; git checkout -q -b zed; git checkout -q master
git branch --format='%(HEAD) %(refname:short) %(upstream:short) %(objectname:short)'; git branch -a --format='%(refname)|%(symref:short)'
git branch --sort=-refname; git branch -a --sort=-refname; git branch -v --sort=-committerdate --sort=refname; git branch --sort=objectname --format='%(refname:short)'
git checkout -q --detach HEAD~1; git branch --format='[%(refname)][%(refname:short)][%(HEAD)][%(objectname:short)]'; git branch --sort=-refname; git branch -a --sort=-refname --format='%(refname:lstrip=1)'; git checkout -q master
git tag -l --format='%(refname:short) %(objecttype) %(*objecttype)'; git tag --sort=-version:refname; git tag --sort=version:refname; git -c versionsort.suffix=-rc tag --sort=version:refname
git tag -n; git tag -n2; git tag -n --sort=-refname 'v1*'; git tag --sort=taggerdate --sort=-refname --format='%(refname)'; git -c tag.sort=-refname tag; git -c branch.sort=-refname branch
git tag --format='%(bogus)'; echo rc=$?; git tag --format='%(refname'; echo rc=$?; git branch --format='%(refname'; echo rc=$?; git tag --sort=bogus; echo rc=$?; git branch --sort=bogus; echo rc=$?
git tag --format='%(if)%(*objectname)%(then)annotated %(refname:short)%(else)light %(refname:short)%(end)' --sort=refname; git branch --format='%(align:10,right)%(refname:short)%(end)|'
