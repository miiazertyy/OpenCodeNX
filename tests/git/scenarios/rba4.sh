git init -q r; cd r
git config notes.rewriteRef refs/notes/commits
printf "a\nb\nc\n" > f; git add f; git commit -q -m base
git checkout -q -b topic; echo t1 > t1; git add t1; git commit -q -m t1
git notes add -m "note on t1" HEAD
sed -i s/b/B/ f; git commit -q -a -m "change b"
git notes add -m "note on b" HEAD
git checkout -q master; sed -i s/b/X/ f; git commit -q -a -m "b to X"
git checkout -q topic
git rebase --apply master > /dev/null; echo rc=$?
printf "a\nXB\nc\n" > f; git add f; git rebase --continue; echo rc=$?
git log --format='%s: %N' | cat
git checkout -q -b other master~1; sed -i s/b/W/ f; git commit -q -a -m W
git checkout -q --detach master; echo d > d; git add d; git commit -q -m "detached change"
git rebase --apply other > /dev/null; echo rc=$?
git branch; git status | head -4
git rebase --abort; git status | head -1
git checkout -q -b same master~1; sed -i s/b/X/ f; git commit -q -a -m "same as upstream but later"; echo z > z; git add z; git commit -q -m z
git rebase --apply master; echo rc=$?
git log --oneline | cat
git checkout -q master; git format-patch -q -1 -o ../p topic; git reset -q --hard HEAD~1
sed -i s/a/A/ f; git commit -q -a -m "A"
git am ../p/*; echo rc=$?
git status
git rebase --apply topic; echo rc=$?
git rebase --continue; echo rc=$?
git am --skip; echo rc=$?
git am ../p/*; echo rc=$?
git rebase --abort; echo rc=$?
git am --abort; git status --short
echo > ../empty.patch; git am ../empty.patch; echo rc=$?
