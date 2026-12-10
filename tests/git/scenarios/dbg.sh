git init -q
echo t > t.txt; git add .; git commit -q -m base
git checkout -q -b side; echo side > t.txt; git commit -q -am side
git checkout -q master; echo master > t.txt; git commit -q -am master
git merge side >/dev/null; ls; git rm -q --cached t.txt; ls; git status -s
