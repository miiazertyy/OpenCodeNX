printf 'hello\nworld\n' > t.txt; printf 'bin\0x' > b.bin; printf '' > e.txt; seq 1 3000 > big.txt; printf 'a\033b\n' > esc.txt; mkdir dd
zip -q d.zip t.txt b.bin e.txt big.txt esc.txt dd; zip -q -0 s.zip t.txt b.bin e.txt big.txt esc.txt
unzip -Z d.zip | sed 's/ 26-...-.. ..:../ DATE/'; unzip -Z s.zip | sed 's/ 26-...-.. ..:../ DATE/'
git init -q r; cd r; echo hi > a; printf 'x\0' > b; mkdir d; echo 1 > d/c; git add .; git add --chmod=+x d/c; git commit -qm m
git archive --format=zip HEAD > ../a.zip; unzip -Z ../a.zip
git add --chmod=+y a; echo rc=$?; git add --chmod=-x d/c; git ls-files -s d/c; git add -n --chmod=+x a; git ls-files -s a
