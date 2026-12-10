git init -q
seq 1 30 > n.txt; printf 'keep\n' > k.txt; printf 'a\nb\nc\n' > d.txt; printf 'x\ny\n' > e.txt; git add .; git commit -q -m base
git checkout -q -b side
sed -i 's/^5$/five-side/' n.txt; printf 'a\nB\nc\n' > d.txt; git rm -q e.txt; git add .; git commit -q -m side
git checkout -q master
sed -i 's/^5$/five-master/' n.txt; git rm -q d.txt; printf 'x\nY\n' > e.txt; git add .; git commit -q -m master
git merge side >/dev/null; echo "rc=$?"
echo extra >> k.txt
echo "--- name-only"; git diff --name-only
echo "--- name-status"; git diff --name-status
echo "--- raw"; git diff --raw
echo "--- numstat"; git diff --numstat
echo "--- shortstat"; git diff --shortstat
echo "--- summary"; git diff --summary
echo "--- stat"; git diff --stat
echo "--- patch"; git diff
echo "--- stat+patch"; git diff --stat -p
echo "--- ours"; git diff --ours
echo "--- theirs"; git diff --theirs
echo "--- base"; git diff --base n.txt
echo "--- -3"; git diff -3 --stat
echo "--- U0"; git diff -U0
echo "--- U1"; git diff -U1 n.txt
echo "--- cached"; git diff --cached; git diff --cached --stat
echo "--- HEAD"; git diff HEAD --stat; git diff HEAD | head -20
rm n.txt; echo "--- deleted"; git diff n.txt
chmod +x e.txt; git checkout -q --ours n.txt 2>&1; echo "rc=$?"; git checkout --theirs e.txt; echo "rc=$?"; git checkout -m n.txt; echo "rc=$?"; git diff n.txt
git merge --abort; git status -s; git diff
