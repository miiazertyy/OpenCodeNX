# needs: sed
# skip-unless: sed --version | grep -q 'GNU sed) 4\.9'
# GNU sed 4.9: commands, addresses, hold space, branches, s flags, files, options, errors.
export LC_ALL=C
printf 'one\ntwo\nthree\nfour\nfive\n' > f1
printf 'alpha\nbeta\ngamma' > f2
printf 'x1\nx2\n' > f3
printf 'a\0b\0c' > nul
printf 'Hello World\nfoo bar baz\n\tTab\001\177\303\251\377 end\n' > mixed
: > empty
mkdir -p dir

echo '-- addresses'
sed -n '2p' f1
sed '2d;4d' f1
sed -n '$p' f1 f2; echo
sed -s -n '$p' f1 f2 f3
sed -n '/two/,/four/p' f1
sed -n '2,/o/p;0,/o/=' f1
sed -n '/t/,+1p' f1
sed -n '/t/,~4p' f1
sed -n '0~2p;2~0=' f1
sed -n '3,1p' f1
sed '2!d' f1
sed -n '$!{$!p}' f2; echo
printf '1\n2\n3\n4\n5\n6\n7\n' | sed -n '2,~3p;/5/,+1='
printf '1\n2\n3\n4\n5\n6\n7\n' | sed -n '/2/,4p;/5/,3p'
printf '1\n2\n3\n4\n5\n6\n7\n' | sed '2,4{4b;s/$/x/}'
printf '1\n2\n3\n' | sed '0,/2/d'
printf 'a\nb\nc\nb\nd\n' | sed -n '/b/,/b/p'
echo hello | sed -n '/HELLO/Ip;\,hel,p;\nhnp'

echo '-- hold space, N, D, P'
sed '1!G;h;$!d' f1
sed -n 'h;n;G;p' f1
sed '$!N;s/\n/ /' f1
sed 'N;N;s/\n/+/g' f1
POSIXLY_CORRECT=1 sed 'N;N;s/\n/+/g' f1
sed '$!N;P;D' f1
sed ':a;N;$!ba;s/\n/,/g' f1
sed -n 'H;${x;s/\n/,/g;p}' f1
sed '1D;s/^/x/' f1
sed 'z;s/^$/E/;x;G' f3
printf 'a\nb' | sed x; echo
printf 'a\nb' | sed '$!d;x;G'; echo
printf 'a\nb' | sed 'N;P;D'; echo

echo '-- branches'
sed 's/o/X/;T;s/$/!/' f1
sed 's/o/X/;t;s/$/!/' f1
sed -e 's/t/T/;tdone' -e 's/$/-/;:done' f1
printf '1\n2\n3\n4\n5\n' | sed -n '2,4{b skip;};p;:skip'
sed -n '2{p;q}' f1

echo '-- s'
sed 's/o/0/g;s/e/E/2' f1
sed -n 's/o/0/2gp' f1
sed 's/O/X/Ig' f1
sed 's/x*/-/g' f3
echo baaac | sed 's/a*/x/g'
echo abc | sed 's/b*/x/2'
echo hello | sed 's/\(l*\)o/[\1]/;s/$/!/2'
echo 'hello world' | sed 's/\w\+/\u&/g'
echo 'Hello World' | sed 's/\(.\)\(.*\)/\l\1\U\2/'
echo 'foo bar' | sed -E 's/(\w+) (\w+)/\U\2\E \1/'
echo 'ab cd' | sed -E 's/(\w+)/\u\L\1/g;s/()(c)/\u\1\2/'
echo 'aaa bbb' | sed 's/a/\
/g'
echo 'a.b&c' | sed 's/\./\n/g;s/&/[&]/;s/b/\&/'
echo 'path/to/x' | sed 's|/|\\|g;s,\\,\,,'
echo 'aXb' | sed 'sXaXyX'
sed 'N;s/^/>/Mg;s/$/</M' f1
sed 's/\t/TAB/;s/\x41/a/;s/\o154/L/;s/\d111/O/' mixed
echo 'one two' | sed 's/\<./\u&/g;s/\>/!/g;s/\B/-/g'
echo 'a|b' | sed 's/a\|b/X/g'
echo 'abab' | sed -E 's/(ab)\1/X/'
sed '/one/s//1/;s//?/' f1

echo '-- y, =, l, F, z'
echo 'abc/\' | sed 'y/abc\/\\/xyz|-/'
sed 'N;y/\n/X/' f1
sed = f2; echo
sed -n '$=' f1 f2 f3
sed -n l mixed
sed -n 'l 5' mixed
sed -l 6 -n l mixed
COLS=10 sed -n 'l;l 0' mixed
sed -s F f1 f3 | head -3
printf 'a\nb' | sed -n F

echo '-- a, i, c, r, R, w'
sed '2a\
added' f1
sed '2a added' f1
sed '2i\  inserted' f3
sed '2,4c\
changed' f1
sed '2,4!c\
changed' f1
sed '$!c\
X' f3
sed -e 'a\' -e 'x\' -e 'y' f3
sed '1{a foo
}' f3
sed '$a end' f2
sed '1r f3' f2
sed '0r f3' f2
sed 'r nofile' f3
sed 'R f3' f1
sed '3q;a X' f1
printf 'in1\nin2\n' | sed 'R /dev/stdin' f3
sed -n '/t/w out' f1; cat out
sed 's/o/0/w out2' f1 >/dev/null; cat out2
sed -n 'W out3' f1; cat out3
sed -n 's/x/y/w /dev/stdout' f3

echo '-- q, Q'
sed '2q' f1; echo $?
sed '2q5' f1; echo $?
sed '2Q7' f1; echo $?

echo '-- options'
printf 's/x/Y/\n2p\n' > s1; sed -f s1 -e '$=' f3
printf 's/x/Y/\n' | sed -f - f3
sed --expression=p -n f3
sed --quiet -e p f3
sed -E 's/(x)([0-9])/\2\1/' f3
sed -r 's/x+/y/' f3
sed --posix 's/x\+/y/' f3
sed -z 's/b/B/' nul | od -c
sed --null-data -n '$p' nul | od -c
sed '#n
p' f3
sed -n -- p f3
sed --debug 's/o/0/;2d' f3

echo '-- in place'
cp f1 g; sed -i 's/o/0/g' g; cat g
cp f1 g; sed -i.bak '1d' g; cat g g.bak
cp f1 g; cp f3 h; sed -i '$d' g h; cat g h
cp f1 g; sed -n -i 1p g; cat g
cp f1 g; sed --in-place=.orig 2d g; cat g.orig g
cp f2 g; sed -i '$a end' g; cat g
cp f1 g; mkdir bk; sed -i'bk/*.old' 1d g; cat bk/g.old
cp f1 g; sed -Ei 's/(o)/[\1]/' g; cat g
cp f1 g; sed -i 2q g; cat g

echo '-- e'
sed '1e echo hi' f3
sed 's/.*/echo X&/e' f3
echo 'echo hello' | sed e

echo '-- UTF-8'
LC_ALL=C.UTF-8 sed 's/./X/g' mixed
echo 'héllo wörld' | LC_ALL=C.UTF-8 sed 's/\w\+/\U&/g'
echo 'ÉCOLE ÇA αβγ' | LC_ALL=C.UTF-8 sed 's/.*/\L&/'
echo 'héllo' | LC_ALL=C.UTF-8 sed 'y/éh/EH/;l'
echo '日本語' | LC_ALL=C.UTF-8 sed -E 's/(.)(.)(.)/\3\2\1/'
echo 'aéb' | sed -n '/^a..b$/p;s/.*/\U&/p'

echo '-- errors'
sed; echo $?
sed -x p f1; echo $?
sed --bogus p f1; echo $?
sed --s p f1; echo $?
sed k f1; echo $?
sed 's/a/b' f1; echo $?
sed 's/a/b/gg' f1; echo $?
sed 's/a/b/0' f1; echo $?
sed 's/\(a\)/\2/' f1; echo $?
sed 'y/abc/de/' f1; echo $?
sed '2!!p' f1; echo $?
sed '{p' f1; echo $?
sed 'p}' f1; echo $?
sed 'b nolabel' f1; echo $?
sed '0p' f1; echo $?
sed '1,2q' f1; echo $?
sed 's/[:alpha:]/x/' f1; echo $?
sed 's/a\{1/x/' f1; echo $?
sed -E 's/(a/x/' f1; echo $?
sed 's//x/' f1; echo $?
sed 'v 9.0' f3; echo $?
sed --sandbox 'w x' f1; echo $?
sed p nofile f3; echo $?
sed p dir; echo $?
sed -i p; echo $?
sed -n 'l;L' f3; echo $?
sed --posix 'F' f1; echo $?
