mkdir r; cd r; git init -q
printf 'int main() {\n\treturn 0;\n}\n\nvoid f() {\n  a;\n  b;\n  c;\n  d;\n  e;\n}\n' > m.c
printf 'one\ntwo\n' > t.txt; printf 'x\n' > "sp ace.txt"; printf '\0\1\2' > bin.dat; echo keep > k
git add -A; git commit -qm init
printf 'int main() {\n\treturn 1;\n}\n\nvoid f() {\n  a;\n  b;\n  c;\n  d;\n  E;  \n \tz\n}\n\n\n' > m.c
printf 'one\ntwo\nthree' > t.txt; printf 'y\n' > "sp ace.txt"; printf '\0\1\3' > bin.dat
git diff --color
git diff --color --stat
git diff --color --stat --patch
git add -A; git diff --cached --color m.c
git commit -qm second; git mv t.txt u.txt; git rm -q k; printf 'n\n\n' > newf; git add newf; git commit -qm third
git show --color -M
git log --color -p -2 --format=%s
git log --color --format='%C(auto)%h%d%Creset %C(bold red reverse)x%C(reset) %C(#ff0000)r%C(italic 208 blue)i%C(nobold no-ul)n%C(brightgreen)b'
git log --color --format='%C(foo)%h'
git log --color --format='%Cfoo%h' -1
git log --color --format=reference -1
git log --format=reference -1 --date=iso
git log --color --oneline --parents --source --decorate
