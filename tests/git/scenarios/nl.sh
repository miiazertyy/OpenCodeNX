mkdir r; cd r; git init -q
printf 'one\ntwo\n' > t.txt; printf 'x\n' > "sp ace.txt"; git add -A; git commit -qm init
printf 'one\ntwo\nthree' > t.txt; printf 'y\n' > "sp ace.txt"
git diff
git diff | od -c | grep -n 'N   o' 
