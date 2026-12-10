git init -q r; cd r
printf "a\nb\nc\n" > f; git add f; git commit -q -m base
git checkout -q -b topic; echo t1 > t1; git add t1; git commit -q -m t1
git commit -q --allow-empty -m empty
sed -i s/b/B/ f; git commit -q -a -m "change b"
git checkout -q master; echo m > m; git add m; git commit -q -m m1
git checkout -q topic
for o in "-i" "--exec=true" "-r" "-s ort" "-Xours" "--update-refs" "--empty=keep" "--reapply-cherry-picks" "--no-reapply-cherry-picks" "--autosquash" "--root" "--keep-empty" "--reschedule-failed-exec" "-m"; do
  echo "== $o"; git rebase --apply $o master; echo rc=$?
done
git rebase -m --apply master; echo rc=$?
git rebase --keep-empty --apply master; echo rc=$?
git -c rebase.updateRefs=true rebase --apply master; echo rc=$?
git -c rebase.backend=frob rebase master; echo rc=$?
git rebase --apply master; echo rc=$?
git status
git rebase --skip; echo rc=$?
git log --oneline | cat
git reset -q --hard topic@{1}
git rebase --apply -q --signoff master; echo rc=$?
git rebase --skip; echo rc=$?
git log -2 --format=%B | cat
git checkout -q -b ff master~1; git rebase --apply master; echo rc=$?
git reflog -3 | cat; git reflog -2 ff | cat
git checkout -q --detach topic~1; git rebase --apply master; echo rc=$?
git log --oneline -3 | cat; git status | head -1
git checkout -q topic; echo dirty >> f
git rebase --apply master; echo rc=$?
git rebase --apply --autostash master; echo rc=$?
git status --short
git checkout -q -- f
git checkout -q -b side master; echo s > s; git add s; git commit -q -m side
git rebase --apply --onto master~1 master side; echo rc=$?
git log --oneline -3 | cat
git cherry-pick topic >/dev/null; git checkout -q -b more topic; echo x > x; git add x; git commit -q -m x
git rebase --apply -v side; echo rc=$?
git log --oneline -4 | cat
