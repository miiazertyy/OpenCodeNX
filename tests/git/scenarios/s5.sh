git init -q
seq 1 30 > n.txt; printf 'keep\n' > k.txt; printf 'a\nb\nc\n' > d.txt; git add .; git commit -q -m base
git checkout -q -b side
sed -i 's/^5$/five-side/; s/^25$/25-side/' n.txt; printf 'a\nB\nc\n' > d.txt; echo side > only.txt; git add .; git commit -q -m side
git checkout -q master
sed -i 's/^5$/five-master/; s/^25$/25-master/; s/^15$/fifteen/' n.txt; git rm -q d.txt; echo master > only.txt; git add .; git commit -q -m master
git merge side; echo "rc=$?"
git status; git diff; echo "rc=$?"; git diff --exit-code; echo "rc=$?"
git diff n.txt | head -5; git diff -U1 n.txt
echo extra >> k.txt; git diff; git diff --stat; echo "rc=$?"
seq 1 30 > n.txt; git diff n.txt; echo "rc=$?"
git checkout --theirs n.txt; git diff n.txt; git checkout --ours n.txt; git diff n.txt
git merge --abort; git status -s
