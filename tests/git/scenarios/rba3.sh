git init -q r; cd r
printf "a\nb\nc\n" > f; git add f; git commit -q -m base
git checkout -q -b topic; echo t1 > t1; git add t1; git commit -q -m t1
sed -i s/b/B/ f; git commit -q -a -m "change b"
git notes add -m "a note" HEAD
git checkout -q master; sed -i s/b/X/ f; git commit -q -a -m "b to X"; echo m > m; git add m; git commit -q -m m1
git checkout -q topic
echo wip > t1
git -c notes.rewriteRef=refs/notes/commits rebase --apply --autostash master; echo rc=$?
git stash list | cat; git status --short
git rebase --abort; echo rc=$?
git status --short; git stash list | cat; cat t1
git checkout -q t1
git -c rebase.backend=apply -c notes.rewriteRef=refs/notes/commits rebase master; echo rc=$?
printf "a\nXB\nc\n" > f; git add f; git rebase --continue; echo rc=$?
git log --notes --format='%s %N' | cat
git checkout -q --detach topic~1
git rebase --apply master~1 > /dev/null; echo rc=$?
git branch; git status | head -3
git rebase --quit; echo rc=$?
test -d .git/rebase-apply || echo gone
git status | head -1
git checkout -q -f master
git checkout -q -b r2 master~2; echo r > r; git add r; git commit -q -m "r2 commit"
git rebase --apply --root --onto master r2; echo rc=$?
git log --oneline -3 | cat
git rebase --apply --root r2; echo rc=$?
git checkout -q master; git format-patch -q -1 -o ../p topic; git reset -q --hard HEAD~1
git am ../p/*; echo rc=$?
git status
git rebase --apply topic; echo rc=$?
git rebase --continue; echo rc=$?
git am --abort
