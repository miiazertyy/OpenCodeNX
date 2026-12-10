git init -q
printf 'int main() {\n  a();\n  b();\n  c();\n}\n\nvoid helper_function_with_a_rather_long_name_here(void) {\n  x();\n  y();\n  z();\n  w();\n  v();\n}\n' > m.c
seq 1 40 > n.txt; echo t > t.txt; git add .; git commit -q -m base
git checkout -q -b side
sed -i 's/  b();/  B();/; s/  y();/  Y();/; s/  v();/  V();/' m.c; sed -i 's/^10$/ten-s/; s/^20$/twenty/; s/^30$/30s/' n.txt; echo side > t.txt; git commit -q -am side
git checkout -q master
sed -i 's/  b();/  bb();/; s/  y();/  Y();/; s/  w();/  W();/' m.c; sed -i 's/^10$/ten-m/; s/^20$/twenty/; s/^31$/31m/' n.txt; echo master > t.txt; git commit -q -am master
git merge side >/dev/null; echo "rc=$?"
git diff m.c; git diff -U1 m.c; git diff -U0; git diff -U5 n.txt
printf 'int main() {\n  a();\n  b();\n  c();\n}\n' > m.c; git diff m.c
rm t.txt; git diff -- t.txt; git diff --stat -- t.txt; git diff --raw
echo local > new.txt; git add new.txt; echo more >> new.txt
git reset --merge; echo "rc=$?"; git status -s
git checkout -m m.c n.txt t.txt; echo "rc=$?"; git -c merge.conflictstyle=diff3 checkout -m m.c; head -12 m.c
git diff --cached --raw; git diff --cached --name-status; git diff HEAD --raw; git diff HEAD --stat
git restore --theirs t.txt; cat t.txt; git restore --ours n.txt; git diff --name-only
git checkout --ours -- n.txt; git checkout --theirs nope; echo "rc=$?"
git merge --abort; echo "rc=$?"; git status -s; cat new.txt; git log --oneline -1 --format=%s
git reset -q --hard; git merge side >/dev/null; echo dirty > untracked.txt
git rm -q --cached t.txt; git status -s; git reset --merge; echo "rc=$?"; git status -s
