git init -q; echo a > f; git add f; git commit -qm one; echo b > f; git commit -qam two
git notes add -m x
git reflog --format='%h|%gd|%gD|%gs|%gn|%ge|%s' refs/notes/commits
git reflog --format='%gd %gs' 
git reflog show --format='%gd %gs' master
git reflog -1 --format=%gs
git reflog --format='[%gd]' -1 refs/heads/master
git log -g --format='%gd|%gs' -2
git log -g -1 --oneline refs/notes/commits
git log --format='[%gd%gs]' -1
git reflog --pretty=oneline -1
git reflog --oneline -1
git reflog --format=medium -1
