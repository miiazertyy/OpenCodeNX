git init -q a; cd a
printf "a\nb\nc\nd\ne\nf\ng\nh\n" > f; git add f; git commit -q -m base
git checkout -q -b side
sed -i 's/^b$/B/' f; git commit -q -am "change b"
sed -i 's/^g$/G/' f; git commit -q -am "change g"
git format-patch -q -o ../p master
git checkout -q master
sed -i 's/^a$/A/' f; git commit -q -am "change a"
printf "x\n" > other; git add other; git commit -q -m other
git am ../p/0001*.patch; echo rc=$?
git reset -q --hard HEAD~1
sed -i 's/^c$/C/' f; git commit -q -am "change c"
git am ../p/*.patch; echo rc=$?
git am --abort; echo rc=$?
git log --oneline | cat
git am -3 ../p/*.patch; echo rc=$?
git log --format=%s | cat
cat f
git reset -q --hard HEAD~2
sed -i 's/^B$/b/; s/^b$/X/' f; git commit -q -am "b to X"
git am -3 ../p/*.patch; echo rc=$?
git status --short
cat f
git am --continue; echo rc=$?
printf "a\nX\nC\nd\ne\nf\ng\nh\n" > f
git add f
git am --continue; echo rc=$?
git log --format=%s | cat
cat f
git am ../p/0001*.patch; echo rc=$?
git am --skip; echo rc=$?
git status --short
git am --abort; echo rc=$?
