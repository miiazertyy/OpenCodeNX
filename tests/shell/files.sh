# File commands: find, xargs, ls, stat, touch, dd, mktemp and checksums,
# compared with GNU findutils and coreutils.
mkdir -p tree/a/b tree/c tree/empty
printf 'hello\n' > tree/a/one.txt
printf 'twotwo\n' > tree/a/b/two.txt
printf '' > tree/c/zero.log
printf 'x%.0s' {1..2000} > tree/c/big.bin
printf 'c' > tree/top.c

echo "== find"
find tree | sort
find tree -type f | sort
find tree -type d | sort
find tree -name '*.txt' | sort
find tree -name '*.txt' -o -name '*.log' | sort
find tree \( -name '*.txt' -o -name '*.c' \) -type f | sort
find tree ! -name '*.txt' -type f | sort
find tree -not -type d -name 't*' | sort
find tree -maxdepth 1 | sort
find tree -mindepth 2 -type f | sort
find tree -maxdepth 1 -type d -empty
find tree -empty | sort
find tree -size +1k | sort
find tree -size -1 -type f | sort
find tree -path '*a/b*' | sort
find tree -regex '.*/[a-z]+\.txt' | sort
find tree -iname 'ONE.TXT'
find tree -name a -prune -o -type f -print | sort
find tree -type f -printf '%f %s %d %y\n' | sort
find tree/a -printf '%p|%P|%h\n' | sort
find tree -name '*.txt' -exec cat {} \; | sort
find tree -name '*.txt' -exec echo found {} + | tr ' ' '\n' | sort
find tree -name one.txt -execdir pwd \; | sed 's|.*/tree|tree|'
find tree -type f -name '*.txt' -print0 | tr '\0' '\n' | sort
find tree -name '*.c' -quit -o -print >/dev/null; echo "quit ok"
find tree/a tree/c -type f | sort
find nowhere 2>&1; echo "status $?"
find tree -bogus 2>&1 | head -1; echo "status ${PIPESTATUS[0]}"
cp -r tree t2 && find t2 -name '*.log' -delete && find t2 -name '*.log' | wc -l
find t2 -type d -empty -delete && find t2 -type d | sort
touch -d '2020-01-01 00:00:00' tree/a/one.txt
find tree -name '*.txt' -newer tree/a/one.txt | sort
find tree -type f -mtime +365 | sort
find tree -newermt '2021-01-01' -name '*.txt' | sort

echo "== xargs"
echo "a b c" | xargs -n1
echo "a b c d" | xargs -n2 echo pair
printf 'f1\nf2\n' | xargs -I{} echo "file {} done"
printf 'one\0two words\0' | xargs -0 -n1 echo item
printf 'x,y,z' | xargs -d, -n1
printf '"quoted arg" plain\n' | xargs -n1
printf "it\\'s escaped\n" | xargs -n1
printf 'l1 a\nl2 b\nl3 c\n' | xargs -L2 echo
printf '' | xargs echo empty
printf '' | xargs -r echo never; echo "status $?"
echo a b | xargs -t echo 2>&1
echo 1 2 3 | xargs sh -c 'exit 1'; echo "status $?"
echo x | xargs nosuchcommand 2>/dev/null; echo "status $?"
printf 'a\nb\n' | xargs -I % sh -c 'echo [%]'
echo "a b c" | xargs -s 6 echo

echo "== ls"
mkdir -p lsd/sub; touch lsd/b.txt lsd/A.txt lsd/.hidden lsd/c10 lsd/c9
ls lsd
ls -1 lsd
ls -a lsd
ls -A lsd
ls -r lsd
ls -F lsd
ls -p lsd
ls -d lsd lsd/sub
ls -R lsd
ls lsd/b.txt lsd/sub
ls -v lsd
ls -m lsd
ls -Q lsd/b.txt
ls nowhere 2>&1; echo "status $?"

echo "== stat"
stat -c '%n %s %F' tree/a/one.txt tree/a tree/c/zero.log
stat --printf '%n:%s\n' tree/top.c
stat -c %Y tree/a/one.txt
stat nowhere 2>&1; echo "status $?"

echo "== touch"
touch -t 202301021530.45 stamp && stat -c %Y stamp && date -u -r stamp +%F
touch -d @86400 day && stat -c %Y day
touch -r day copy && stat -c %Y copy
touch -c nothing; ls nothing 2>/dev/null || echo "not created"

echo "== dd"
printf 'abcdefghij' > src.bin
dd if=src.bin of=out1 bs=4 count=2 status=none && cat out1; echo
dd if=src.bin bs=1 skip=3 count=4 status=none; echo
dd if=src.bin of=out2 bs=2 seek=2 status=none && od -c out2 | head -2
printf 'XY' | dd of=src.bin bs=1 seek=1 conv=notrunc status=none && cat src.bin; echo
printf 'hello' | dd conv=ucase status=none; echo
dd if=/dev/zero bs=100 count=3 status=none | wc -c
printf 'abcdefgh' | dd bs=3 2>&1 >/dev/null | head -2
dd if=src.bin of=out3 bs=4 count=1 status=noxfer 2>&1; cat out3; echo

echo "== mktemp"
f=$(mktemp tmp.XXXXXX) && test -f "$f" && echo "file ok ${#f}"
d=$(mktemp -d dir.XXXX) && test -d "$d" && echo "dir ok ${#d}"
mktemp bad.XX 2>&1; echo "status $?"
u=$(mktemp -u x.XXXXX) && test ! -e "$u" && echo "dry run ok"

echo "== checksums"
printf 'abc' > abc.txt
md5sum abc.txt
sha1sum abc.txt
sha256sum abc.txt
sha512sum abc.txt
sha384sum abc.txt
echo hi | sha1sum
cksum abc.txt
printf '' | cksum
sha256sum abc.txt > sums && sha256sum -c sums
echo tampered > abc.txt && sha256sum -c sums 2>&1; echo "status $?"
sha256sum --tag sums | cut -c1-14
