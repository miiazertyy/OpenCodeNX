git init -q
echo a > a.txt; git add .; git commit -q -m base
echo b >> a.txt; git stash -q
git cat-file -p stash@{0} | cat -A
echo ---; git cat-file -p stash@{0}^2 | cat -A
