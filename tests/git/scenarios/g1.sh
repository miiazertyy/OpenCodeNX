n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
oct() { a=""; for x in "$@"; do a="$a -p $x"; done; C=$(git commit-tree HEAD^{tree} -p HEAD $a -m "octo $*"); git reset -q --hard $C; }
mkdir r; cd r; git init -q; c base
git checkout -q -b a; c a1; c a2
git checkout -q master; c m1
git checkout -q -b b; c b1
git checkout -q master; git merge -q --no-edit a; c m2
git checkout -q b; c b2; git checkout -q master; git merge -q --no-edit b
git log --graph --oneline
git log --graph --oneline --all
git log --graph
git log --graph --format='%h %s' -3
git checkout -q -b x HEAD~2; c x1; git checkout -q -b y master~1; c y1; git checkout -q -b z master; c z1
git checkout -q master; oct x y z; git log --graph --oneline -12
git log --graph --oneline --all --decorate=short
git log --graph -2
git checkout -q -b w a; c w1; c w2; git checkout -q master; git merge -q --no-edit w
git log --graph --oneline
git log --graph --stat -2
git log --graph -p -1 --format=%s
git log --graph --oneline --first-parent
git log --graph --oneline --no-merges
git log --graph --oneline master ^a
git log --oneline --topo-order --all | head -20
git log --oneline --date-order --all | head -20
git log --graph --oneline -- f3 f5
