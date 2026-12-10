n=0; c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
mkdir r; cd r; git init -q; c base; c two
git tag v1; git tag -a v2 -m "ann"; git checkout -q -b feat; c f1
git update-ref refs/remotes/origin/master master; git update-ref refs/notes/x master
echo y >> f1; git stash -q
git log --color --oneline --decorate --all
git log --color --decorate=full --all -2
git log --color -1 --stat
git log --color -1 -p
git log --color --format='%C(auto)%h%d %s' --all
git log --color --format='%h%d %s' --all
git log --color --format='%C(red)%h%Creset %C(bold blue)%an%Creset %Cgreen%s%Creset' -2
git log --color --oneline --no-decorate
git log --color=always --oneline -1
git log --color=never --oneline -1
git show --color -1
git show --color v2
git log --color --format=fuller -1
git log --color --format=raw -1
git log --color --oneline --graph --all
git checkout -q --detach HEAD; git log --color --oneline -1 --decorate
git log --color --source --oneline --all | head -3
