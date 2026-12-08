# Text commands: the output must match GNU coreutils and diffutils (C locale).
printf 'banana 3\napple 10\ncherry 7\napple 2\nDate 5\n' > fruits.txt
printf 'b 2\nc 3\na 1\n' > k.txt

echo "== sort"
sort fruits.txt
sort -r fruits.txt
sort -k2 -n fruits.txt
sort -k2,2nr fruits.txt
sort -k1,1 -k2,2n fruits.txt
sort -u -k1,1 fruits.txt
sort -f fruits.txt
sort -t' ' -k2n fruits.txt
printf '10\n9\n100\n-3\n2.5\n' | sort -n
printf '10\n9\n100\n-3\n2.5\n' | sort -g -r
printf '1K\n2M\n512\n3G\n' | sort -h
printf 'v1.10\nv1.2\nv1.9\n' | sort -V
printf 'FEB\njan\nDec\n' | sort -M
printf 'b\na\nb\nA\n' | sort -u
printf 'x:3\ny:1\nz:2\n' | sort -t: -k2
printf '  b\n a\nc\n' | sort -b
printf 'a\nb\nc\n' | sort -c && echo sorted
printf 'a\nc\nb\n' | sort -c 2>&1; echo "status $?"
printf 'a 1\nb 1\na 2\n' | sort -s -k2,2
printf 'b\0a\0' | sort -z | tr '\0' ,; echo
printf '3 x\n1 y\n2 z\n' | sort -nk1
sort -o sorted.txt k.txt && cat sorted.txt

echo "== paste"
printf 'x\ny\n' | paste -sd, -
paste k.txt fruits.txt
paste -d: k.txt k.txt
paste -s k.txt
paste -d '\t,' - - - < fruits.txt
printf '1\n2\n3\n4\n' | paste - -
printf '' | paste -s

echo "== comm"
printf 'a\nb\nd\n' > c1; printf 'b\nc\nd\n' > c2
comm c1 c2
comm -12 c1 c2
comm -3 c1 c2
comm -23 c1 c2

echo "== join"
printf 'a 1\nb 2\nc 3\n' > j1; printf 'a x\nc y\nd z\n' > j2
join j1 j2
join -a1 j1 j2
join -v2 j1 j2
join -o 1.2,2.2 j1 j2
join -a1 -a2 -e NULL -o 0,1.2,2.2 j1 j2
printf 'a,1\nb,2\n' > j3; printf 'a,p\nb,q\n' > j4
join -t, j3 j4

echo "== fold"
echo "abcdefg" | fold -w 3
echo "the quick brown fox jumps" | fold -w 10
echo "the quick brown fox jumps" | fold -s -w 10
printf 'a\tb\n' | fold -w 4

echo "== tac"
printf 'a\nb\nc\n' | tac
printf 'a\nb' | tac; echo
printf 'a,b,c,' | tac -s,; echo

echo "== expand"
printf 'a\tb\tc\n' | expand
printf 'a\tb\n' | expand -t 4
printf '\tx\ty\n' | expand -i | cat -A
printf '        x       y\n' | unexpand | cat -A
printf '        x       y\n' | unexpand -a | cat -A

echo "== expr"
expr 3 + 4
expr 10 / 3
expr 10 % 3
expr 2 \* 6
expr 5 \> 3
expr abc \< abd
expr length "hello"
expr substr "hello" 2 3
expr index "hello" l
expr "abc123" : '[a-z]*'
expr "abc123" : '[a-z]*\([0-9]*\)'
expr 0; echo "status $?"
expr "" \| 7
expr 3 \& 0
expr \( 1 + 2 \) \* 3
expr 1 / 0 2>&1; echo "status $?"
expr a + 1 2>&1; echo "status $?"
expr 7 = 7 2>&1
expr xyz : y; echo "anchored $?"
expr aa : 'a**'
expr 'a{' : '\{'
expr abc : '\(x\)*'; echo "empty-group $?"
expr ab : '\w\+'
expr ab : 'a\|ab'
expr abcabc : '\(abc\)\1'
expr foo.c : '\(.*\)\.c'
expr ab : '\(' 2>&1; echo "status $?"
expr a : 'a\)' 2>&1; echo "status $?"
LC_ALL=C expr 'éa' : '..'
LC_ALL=C.UTF-8 expr 'éa' : '.*'

echo "== seq"
seq 3
seq 2 2 8
seq -s, 5
seq -w 8 10
seq 5 -1 3
seq 0.1 0.1 0.4
seq 1 0.5 2.6
seq -f '%03g' 3
seq -w -1 1
seq 3 1
seq -s ' ' 1 3

echo "== od"
echo hi | od
echo hi | od -c
echo hi | od -t x1
echo hi | od -t d1
echo hi | od -A n -t u1
echo hi | od -c -t x1
echo hello world | od -t u4 -A x
printf 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa' | od -c
printf '\x01\x7f\xff \t' | od -c
echo hi | od -t x1z
echo hi | od -t a
printf 'abcdefgh' | od -j 2 -N 3 -c
printf 'abc' | od -x

echo "== cmp"
printf 'abc\n' > a1; printf 'abd\nx\n' > b1; printf 'ab' > c3
cmp a1 a1 && echo same
cmp a1 b1; echo "status $?"
cmp -s a1 b1; echo "status $?"
cmp -l a1 b1 2>/dev/null
{ cmp a1 c3 2>&1; echo "status $?"; } | tr -d "'"   # diffutils 3.11 and later quote the name

echo "== diff"
printf 'a\nb\nc\nd\n' > d1; printf 'a\nB\nc\nd\ne\n' > d2
diff d1 d2; echo "status $?"
diff d1 d1; echo "status $?"
diff -q d1 d2
diff -s d1 d1
printf 'x\ny\n' > d3; printf 'y\n' > d4
diff d3 d4
diff d4 d3
diff --label old --label new -u d1 d2
diff -U1 --label a --label b d1 d2
printf 'a' > n1; printf 'a\n' > n2
diff n1 n2
diff -i <(echo ABC) <(echo abc) && echo "same ignoring case"
diff -w <(echo "a  b") <(echo "ab") && echo "same ignoring space"
diff -b <(echo "a  b ") <(echo "a b") && echo "same ignoring space change"
mkdir -p da/s db/s; echo 1 > da/f; echo 2 > db/f; echo x > da/only; echo y > da/s/g; echo z > db/s/g
diff -r da db; echo "status $?"
diff da db; echo "status $?"

echo "== split"
seq 1 5 > s.txt
split -l 2 s.txt part_
cat part_aa; echo --; cat part_ab; echo --; cat part_ac
split -b 4 -d s.txt b_
ls b_*
split -n 2 s.txt n_ && cat n_aa n_ab
rm -f part_* b_* n_*

echo "== yes"
yes | head -n 2
yes hello | head -n 3
yes | head -c 6 | wc -c

echo "== shuf"
seq 5 | shuf | sort -n | tr '\n' ' '; echo
shuf -i 1-3 | sort | tr '\n' ' '; echo
shuf -n 2 -e a b c | wc -l
shuf -r -n 4 -e x | tr -d '\n'; echo
echo "== sed and grep: brackets and carriage returns"
echo 'x [d/e] y a]b^' | sed 's/ \[[^]]*\]/ [D]/; s/[]]/X/; s/[^]a-z ]/-/g'
printf 'a\r\nb\n' | sed -n '/\r$/p' | od -c | head -1
printf 'a\r\nb\n' | sed 's/\r$/<CR>/'
printf 'ab\n' | sed 's/b/\r/' | od -c | head -1
printf 'a\r\nb\n' | grep -c "$(printf '\r')"
printf 'a\r\nb\n' | head -n 1 | od -c | head -1
printf 'p]q\nr\n' | grep -E '[]x]'
echo '*a' | sed 's/*a/s/'
