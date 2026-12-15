git init -q r; cd r
printf "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n" > f; git add f; git commit -qm base
sed -i 's/^7$/seven/; s/^2$/two/' f; git diff > ../p.diff; git checkout -q f
printf "top\ntop2\n" | cat - f > f2; mv f2 f; git commit -qam top
git apply -v ../p.diff; echo "rc=$?"; cat f; git checkout -q f
sed -i '1,3d' f; git apply --check -v ../p.diff; echo "rc=$?"
printf "x\n" >> f; git diff > ../q.diff; git checkout -q f; printf "y\n" >> f
git apply -v ../q.diff; echo "rc=$?"; tail -3 f; git checkout -q f
printf "0\n" | cat - f > f2; mv f2 f; git apply --index -v ../q.diff; echo "rc=$?"; tail -2 f
git checkout -q f; seq 1 30 > g; git add g; git commit -qm g
sed -i 's/^8$/eight/; s/^25$/twenty-five/' g; git diff > ../h.diff; git checkout -q g
sed -i '1i\
new1\
new2' g; sed -i '20d' g; git apply -v ../h.diff; echo "rc=$?"; git diff --stat; git checkout -q g
sed -i '3d' g; sed -i '1i\
x' g; sed -i '1i\
y' g; git apply -v --cached ../h.diff 2>&1; echo "rc=$?"; git checkout -q g
sed -i '4d' g; git apply -v ../h.diff; echo "rc=$?"; git diff | grep '^[-+][^-+]'; git checkout -q g
sed -i '20i\
z' g; git apply --check -v ../h.diff; git apply -R --check -v ../h.diff; echo "rc=$?"
git am --help >/dev/null 2>&1; true
