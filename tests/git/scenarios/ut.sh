n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
git init -q r; cd r; c base; git checkout -q -b a; c a1; git checkout -q master; c m1
git checkout -q -b b; c b1; git checkout -q master; git merge -q --no-edit a; git merge -q --no-edit b
C=$(git commit-tree HEAD^{tree} -p HEAD -p a~1 -p b -m octo); git reset -q --hard $C; git tag v1
git log --graph --oneline --decorate --all
git log --graph --color --format='%C(auto)%h%d %s' -3
printf 'x \n\ty\n' > f1; git diff --color --stat --patch
git log --oneline --parents --source -2 a
