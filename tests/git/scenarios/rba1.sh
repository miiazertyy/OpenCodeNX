git init -q r; cd r
printf "a\nb\nc\n" > f; git add f; git commit -q -m base
git checkout -q -b topic; echo t1 > t1; git add t1; git commit -q -m t1
sed -i s/b/B/ f; git commit -q -a -m "change b" -m "the body"
git checkout -q master; echo m > m; git add m; git commit -q -m m1
git checkout -q topic
git rebase --apply master; echo rc=$?
git log --oneline --graph --all | cat
git reflog -5 | cat
git reflog -3 topic | cat
git log -1 --format='%an %ae %ad%n%cn %cd%n%B' | cat
git rebase --apply master; echo rc=$?
git checkout -q master; sed -i s/b/X/ f; git commit -q -a -m "b to X"; git checkout -q topic
git rebase --apply master; echo rc=$?
git status
git branch
cat f
git rebase --show-current-patch
git rebase --edit-todo; echo rc=$?
git rebase --apply master; echo rc=$?
git rebase --continue; echo rc=$?
git rebase --abort; echo rc=$?
git log --oneline | cat
git reflog -3 | cat
test -d .git/rebase-apply && echo still there
git rebase --apply master > /dev/null; echo rc=$?
printf "a\nY\nc\n" > f; git add f
git rebase --continue; echo rc=$?
git log --oneline | cat
git reflog -6 | cat
test -e .git/REBASE_HEAD && echo REBASE_HEAD left
git reset -q --hard topic@{1}
git rebase --apply master > /dev/null; echo rc=$?
git rebase --skip; echo rc=$?
git log --oneline | cat
