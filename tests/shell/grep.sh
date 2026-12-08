# needs: grep
# skip-unless: grep --version | grep -q 'GNU grep) 3\.11'
# GNU grep 3.11: matchers, -w -x -o -c -l -L -q -m, context and separators,
# binary files, -z, colors, -r with --include/--exclude, errors, -P.
export LC_ALL=C
printf 'one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\n' > f1
printf 'alpha\nbeta\ngamma' > f2
printf 'foo bar\nfoobar baz\nbar_foo qux\n(foo) [bar]\nFOO Bar\nabc abcd ab\nx-y z.w\n\nend\n' > words
: > empty
printf 'text line\nbin\000ary line\nmore text\n' > bin
{ echo 'match early'; yes 'filler line' | head -n 9000; printf 'match late\000x\nmatch after\n'; } > late
printf 'caf\303\251 na\303\257ve\n\303\211COLE ok\nbad \377 byte\n' > utf
printf 'dos line\r\nunix line\n' > crlf
printf 'foo\nbar\n' > pats
printf 'ok\n\\(\nfine\n[\n' > badpats
mkdir -p t/sub t/skip dir
echo 'hello a' > t/a.txt
echo 'hello b' > t/b.log
echo 'hello c' > t/sub/c.txt
echo 'hello hidden' > t/.hid
echo 'hello d' > t/skip/d.txt
printf '*.log  \n\n  \nb.txt\n' > excl

echo '-- basics, options, files, colors, -P'
( grep o f1; echo $? ) 2>&1
( grep zzz f1; echo $? ) 2>&1
( grep -n e f1 ) 2>&1
( grep -c e f1 f2 ) 2>&1
( grep -v e f1 ) 2>&1
( grep -vc e f1 ) 2>&1
( grep -i FOO words ) 2>&1
( grep -y foo words ) 2>&1
( grep -i --no-ignore-case FOO words ) 2>&1
( grep -w foo words ) 2>&1
( grep -w bar words ) 2>&1
( grep -wo ab words ) 2>&1
( grep -x 'foo bar' words ) 2>&1
( grep -x -e foo -e 'foo bar' words ) 2>&1
( grep -o 'ab\|abcd' words ) 2>&1
( grep -oE 'ab|abcd' words ) 2>&1
( grep -ob o f1 ) 2>&1
( grep -b e f1 ) 2>&1
( grep -bo 'e.' f1 ) 2>&1
( grep -n -o 'e' f1 ) 2>&1
( grep -l o f1 f2 words ) 2>&1
( grep -L o f1 f2 words; echo $? ) 2>&1
( grep -L zzz f1 f2; echo $? ) 2>&1
( grep -q e f1; echo $? ) 2>&1
( grep -q zzz f1; echo $? ) 2>&1
( grep -q e nofile f1; echo $? ) 2>&1
( grep -q e f1 nofile; echo $? ) 2>&1
( grep -s e nofile f1; echo $? ) 2>&1
( grep e nofile f1; echo $? ) 2>&1
( grep -m2 e f1 ) 2>&1
( grep -m1 -c e f1 ) 2>&1
( grep -m 0 e f1; echo $? ) 2>&1
( grep -m -1 e f1 | head -3 ) 2>&1
( grep -n -m1 -A2 . f1 ) 2>&1
( grep -A1 four f1 ) 2>&1
( grep -B2 four f1 ) 2>&1
( grep -C1 -n 'two\|six' f1 ) 2>&1
( grep -A1 -e two -e four f1 ) 2>&1
( grep -A0 -e two -e four f1 ) 2>&1
( grep -B1 -e two -e three f1 ) 2>&1
( grep -2 five f1 ) 2>&1
( grep -1 -n -e three -e seven f1 ) 2>&1
( grep -12 five f1 | wc -l ) 2>&1
( grep -C1 --group-separator=XX -e two -e six f1 ) 2>&1
( grep -C1 --no-group-separator -e two -e six f1 ) 2>&1
( grep -A1 -c e f1 ) 2>&1
( grep -vn -A1 e f1 ) 2>&1
( grep -H o f2 ) 2>&1
( grep -h o f1 f2 ) 2>&1
( grep -n o f1 f2 ) 2>&1
( grep -Z -l o f1 f2 | od -c | head -3 ) 2>&1
( grep -Z o f1 f2 | head -2 | od -c | head -3 ) 2>&1
( grep -T -n o f1 ) 2>&1
( grep -T -H o f2 ) 2>&1
( grep -T -b -n o f1 ) 2>&1
( grep -c o f1 empty f2 ) 2>&1
( grep -c '' empty; echo $? ) 2>&1
( grep '' f2 ) 2>&1
( grep -v '' f1; echo $? ) 2>&1
( grep -e '' -e x f2 ) 2>&1
( grep -x '' words ) 2>&1
( grep -n '^$' words ) 2>&1
( grep -c '^' f2 ) 2>&1
( grep 'a$' f2 ) 2>&1
( grep -E 'o{2}' words ) 2>&1
( grep 'o\{2\}' words ) 2>&1
( grep -E 'x{1' f1 words; echo $? ) 2>&1
( grep -F 'x-y' words ) 2>&1
( grep -F -e '(foo)' -e '[bar]' words ) 2>&1
( grep -F '.' words ) 2>&1
( grep -Fx 'end' words ) 2>&1
( grep -Fw foo words ) 2>&1
( grep -Fi foo words ) 2>&1
( grep -F -f pats words ) 2>&1
( grep -f pats words ) 2>&1
( grep -f empty words; echo $? ) 2>&1
( grep -v -f empty words | wc -l ) 2>&1
( grep -f nofile words; echo $? ) 2>&1
( grep -f dir words; echo $? ) 2>&1
( grep -e foo -f pats -e bar words ) 2>&1
( grep -f badpats words; echo $? ) 2>&1
( grep -e 'a\(' -e '[' words; echo $? ) 2>&1
( grep '\(' words; echo $? ) 2>&1
( grep -E '(' words; echo $? ) 2>&1
( grep -E ')' words; echo $? ) 2>&1
( grep -E 'a{2,1}' words; echo $? ) 2>&1
( grep '[[:foo:]]' words; echo $? ) 2>&1
( grep '[:space:]' words; echo $? ) 2>&1
( grep '[[:space:]]x' words; echo $? ) 2>&1
( grep -E '*foo' words ) 2>&1
( grep -E '+foo' words ) 2>&1
( grep -E 'a|*b' words ) 2>&1
( grep -E '{1}a' words ) 2>&1
( grep -oE '{1}a' words ) 2>&1
( grep '*foo' words; echo $? ) 2>&1
( grep 'a**' words | head -2 ) 2>&1
( grep '\(ab\)\1' words; echo $? ) 2>&1
( grep -E '(o)\1' words ) 2>&1
( grep -e '\(b\)\1' -e foo words ) 2>&1
( grep -o -e 'fo*' -e 'bar' words ) 2>&1
( grep -w -e foo -e foobar words ) 2>&1
( grep -w 'foo\|foobar' words ) 2>&1
( grep -w 'a*' words ) 2>&1
( grep -c -w '' words ) 2>&1
( grep '\<ab\>' words ) 2>&1
( grep -o '\bab' words ) 2>&1
( grep '\w\W\w' words | head -3 ) 2>&1
( grep '\sbaz' words ) 2>&1
( grep -z o f1 | od -c | head ) 2>&1
( printf 'a\0b\0ab\0' | grep -z a | od -c ) 2>&1
( printf 'a\nb\0c\nd' | grep -z -c . ) 2>&1
( grep bin bin; echo $? ) 2>&1
( grep text bin; echo $? ) 2>&1
( grep -c line bin ) 2>&1
( grep -a ary bin | od -c | head -2 ) 2>&1
( grep -I text bin; echo $? ) 2>&1
( grep --binary-files=without-match text bin; echo $? ) 2>&1
( grep --binary-files=text -c line bin ) 2>&1
( grep -o line bin; echo $? ) 2>&1
( grep -l line bin ) 2>&1
( grep -q line bin; echo $? ) 2>&1
( grep -v zzz bin; echo $? ) 2>&1
( grep -n match late ) 2>&1
( grep -c match late ) 2>&1
( grep -c filler late ) 2>&1
( printf 'a\0a\na\n' | grep -c a ) 2>&1
( printf 'x\0y\n' | grep -o x ) 2>&1
( grep line bin f1 2>&1; echo $? ) 2>&1
( grep --label=LBL -H a < f2 ) 2>&1
( cat f2 | grep -H a ) 2>&1
( cat f2 | grep -c a - ) 2>&1
( grep a - f2 < f1 ) 2>&1
( grep dos crlf | od -c | head -2 ) 2>&1
( grep -c 'line$' crlf ) 2>&1
( grep -o 'dos.*' crlf | od -c | head -2 ) 2>&1
( grep o dir; echo $? ) 2>&1
( grep -s o dir; echo $? ) 2>&1
( grep -c o dir f1; echo $? ) 2>&1
( grep -d skip o dir f1; echo $? ) 2>&1
( grep -d read o dir; echo $? ) 2>&1
( grep -d foo o dir; echo $? ) 2>&1
( grep -d re o dir; echo $? ) 2>&1
( grep -d rec hello t | sort ) 2>&1
( grep -r hello t | sort ) 2>&1
( grep -r hello t/ | sort ) 2>&1
( grep -R hello t | sort ) 2>&1
( cd t && grep -r hello | sort ) 2>&1
( cd t && grep -r hello . | sort ) 2>&1
( grep -rh hello t | sort ) 2>&1
( grep -rc hello t | sort ) 2>&1
( grep -rl hello t | sort ) 2>&1
( grep -rL hidden t | sort ) 2>&1
( grep -r hello t/a.txt ) 2>&1
( grep -r --include='*.txt' hello t | sort ) 2>&1
( grep -r --exclude='*.txt' hello t | sort ) 2>&1
( grep -r --exclude-dir=sub hello t | sort ) 2>&1
( grep -r --exclude-dir=sub/ hello t | sort ) 2>&1
( grep -r --exclude-dir=t hello t; echo $? ) 2>&1
( grep -r --exclude-dir=. hello .; echo $? ) 2>&1
( grep -r --exclude-from=excl hello t | sort ) 2>&1
( grep -r --include='*.txt' --exclude='a*' hello t | sort ) 2>&1
( grep -r --exclude='a*' --include='*.txt' hello t | sort ) 2>&1
( grep --exclude='*.txt' hello t/a.txt; echo $? ) 2>&1
( grep --exclude='a.txt' hello t/a.txt; echo $? ) 2>&1
( grep --exclude='t' hello t/a.txt; echo $? ) 2>&1
( grep --include='*.log' hello t/a.txt t/b.log; echo $? ) 2>&1
( grep --exclude-from=nofile x f1; echo $? ) 2>&1
( grep -r hello t --exclude-dir=s* | sort ) 2>&1
( grep -rn hello t/sub ) 2>&1
( grep hello t/*.txt t/sub/* ) 2>&1
( grep -E -F x f1; echo $? ) 2>&1
( grep -X foo x f1; echo $? ) 2>&1
( grep -X egrep 'o|e' f1 | head -2 ) 2>&1
( grep -X fgrep 'o|e' f1; echo $? ) 2>&1
( grep -D foo x f1; echo $? ) 2>&1
( grep --binary-files=tex x f1; echo $? ) 2>&1
( grep -m x x f1; echo $? ) 2>&1
( grep -A -1 x f1; echo $? ) 2>&1
( grep -A x x f1; echo $? ) 2>&1
( grep -C 99999999999999999999999 five f1 ) 2>&1
( grep -123456789012345678901234 x f1; echo $? ) 2>&1
( grep -k x f1; echo $? ) 2>&1
( grep -e; echo $? ) 2>&1
( grep; echo $? ) 2>&1
( grep --colr x f1; echo $? ) 2>&1
( grep --in x f1; echo $? ) 2>&1
( grep --no- x f1; echo $? ) 2>&1
( grep --count=3 x f1; echo $? ) 2>&1
( grep --file; echo $? ) 2>&1
( grep --fixed x f1; echo $? ) 2>&1
( grep --col=never o f2 ) 2>&1
( grep --colour=foo x f1 | head -3; echo $? ) 2>&1
( grep -u o f2; echo $? ) 2>&1
( grep --help | head -3 ) 2>&1
( grep --help | tail -4 ) 2>&1
( grep --color=always o f2 | od -c | head -4 ) 2>&1
( grep --color=always -n -H o f2 | od -c | head -6 ) 2>&1
( grep --color=always -o o f2 | od -c | head -3 ) 2>&1
( grep --color=always -v o f1 | head -2 ) 2>&1
( grep --color=always -A1 two f1 | od -c | head -6 ) 2>&1
( GREP_COLORS='ms=04;32:ln=33:fn=34:se=35' grep --color=always -n -H o f2 | od -c | head -6 ) 2>&1
( GREP_COLORS='sl=1:cx=2' grep --color=always -A1 two f1 | od -c | head -6 ) 2>&1
( GREP_COLORS='sl=1:cx=2:rv' grep --color=always -v -A1 two f1 | od -c | head -6 ) 2>&1
( GREP_COLORS='ne' grep --color=always o f2 | od -c | head -3 ) 2>&1
( GREP_COLOR='1;32' grep --color=always o f2 | od -c | head -3 ) 2>&1
( GREP_COLOR='1;32' GREP_COLORS='mt=1;34' grep --color=always o f2 | od -c | head -3 ) 2>&1
( grep --color=auto o f2 ) 2>&1
( grep --color=always '' f2 | od -c | head -3 ) 2>&1
( grep --color=always -E 'x*' f1 | head -2 ) 2>&1
( grep o f1 -n ) 2>&1
( POSIXLY_CORRECT=1 grep o f1 -n; echo $? ) 2>&1
( grep -- -y words; echo $? ) 2>&1
( grep '\-y' words ) 2>&1
( grep -e -y words ) 2>&1
( grep -c . utf ) 2>&1
( LC_ALL=C.UTF-8 grep a utf; echo $? ) 2>&1
( LC_ALL=C.UTF-8 grep -c . utf ) 2>&1
( LC_ALL=C.UTF-8 grep -a bad utf | od -c | head -2 ) 2>&1
( LC_ALL=C.UTF-8 grep -o 'caf.' utf ) 2>&1
( LC_ALL=C.UTF-8 grep -i 'école' utf ) 2>&1
( LC_ALL=C.UTF-8 grep -w 'na.ve' utf ) 2>&1
( grep -o 'caf.' utf | od -c | head -2 ) 2>&1
( grep -P '\d+' words; echo $? ) 2>&1
( grep -P 'fo{2}(?=bar)' words ) 2>&1
( grep -oP 'foo\Kbar' words ) 2>&1
( grep -oP '(?<=abc )\w+' words ) 2>&1
( grep -oP 'b.*?r' words ) 2>&1
( grep -P -e a -e b words; echo $? ) 2>&1
( grep -P '(' words; echo $? ) 2>&1
( grep -P 'a)' words; echo $? ) 2>&1
( grep -P '[a' words; echo $? ) 2>&1
( grep -P '*a' words; echo $? ) 2>&1
( grep -P 'a\' words; echo $? ) 2>&1
( grep -Pw 'foo' words ) 2>&1
( grep -Px 'end' words ) 2>&1
( grep -Pi 'FOO' words ) 2>&1
( grep -P '\bab\b' words ) 2>&1
( grep -oP '\w+(?= qux)' words ) 2>&1
( grep -cP '^$' words ) 2>&1
( grep -oP '[[:upper:]]+' words ) 2>&1
( egrep 'o|e' f2; echo $? ) 2>&1
( fgrep 'a|b' words; echo $? ) 2>&1
( egrep -F x f1; echo $? ) 2>&1
( grep -E 'a|' f2 | head -2 ) 2>&1
( grep -e 'x' -e '' f2 | head -1 ) 2>&1
( grep -c -E '()' f1 ) 2>&1
( grep -o '' f1; echo $? ) 2>&1
( grep -ov e f1; echo $? ) 2>&1
( grep -on 'o' words ) 2>&1
( grep -bo 'oo' words ) 2>&1
( grep -A1 -B1 -m2 o f1 ) 2>&1
( grep -c -m3 o f1 words ) 2>&1
( grep -lc o f1 f2 ) 2>&1
( grep -lq o f1; echo $? ) 2>&1
( grep -Lv o f1 f2; echo $? ) 2>&1
( grep -x -w 'foo bar' words ) 2>&1
( grep -ow 'foo' words ) 2>&1
( grep -c 'x\|' f1 ) 2>&1
( grep -w 'b.*' words ) 2>&1
( grep -i 'é' utf; echo $? ) 2>&1
echo '-- context, -w/-x, syntax, -f, binary, -z, -r, long options'
( grep -A1 o f1 f2 ) 2>&1
( grep -B1 -n o f1 f2 ) 2>&1
( grep -C1 -c o f1 f2 ) 2>&1
( grep -A2 -m1 -v o f1 ) 2>&1
( grep -B3 -m2 e f1 ) 2>&1
( grep -A1 -B1 -e one -e three -e five f1 ) 2>&1
( grep -A1 -e one -e two -e three f1 ) 2>&1
( grep -B1 ten f1 | head ) 2>&1
( grep -o -A1 two f1 ) 2>&1
( grep -o -C1 -n 'e' f1 ) 2>&1
( grep -c -v -m2 o f1 ) 2>&1
( grep -xw 'foo bar' words ) 2>&1
( grep -xwo 'foo bar' words | od -c | head -3 ) 2>&1
( grep -wo 'foo\|foobar\|bar' words ) 2>&1
( grep -w -o 'o*' words; echo $? ) 2>&1
( grep -w 'x-y' words ) 2>&1
( grep -w 'y z' words ) 2>&1
( grep -w -e '-y' words ) 2>&1
( grep -w '(foo)' words ) 2>&1
( grep -ow '[a-z]*' words | head -5 ) 2>&1
( grep -ow 'ab.' words ) 2>&1
( grep -w 'ab\|abc' words ) 2>&1
( grep -c -E '^(foo|bar)' words ) 2>&1
( grep -E 'o+b' words ) 2>&1
( grep -E 'fo?o' words ) 2>&1
( grep -E '(a|b)\1' words; echo $? ) 2>&1
( grep -E 'b(a)r.*\1' words ) 2>&1
( grep -i -E 'FOO|qux' words ) 2>&1
( grep -i 'foo bar' words ) 2>&1
( grep -io 'FoO' words ) 2>&1
( grep -E 'a{,2}b' words | head -2 ) 2>&1
( grep -E 'a{1,}b' words ) 2>&1
( grep '^\(foo\|bar\)' words ) 2>&1
( grep 'a\{2' words; echo $? ) 2>&1
( grep 'a\{2,1\}' words; echo $? ) 2>&1
( grep -E 'a{99999}' words; echo $? ) 2>&1
( grep 'a\)' words; echo $? ) 2>&1
( grep -E 'a\' words; echo $? ) 2>&1
( grep 'a\' words; echo $? ) 2>&1
( grep '[a' words; echo $? ) 2>&1
( grep '[^' words; echo $? ) 2>&1
( grep '[]x]' words; echo $? ) 2>&1
( grep '[^]x]' words | head -2 ) 2>&1
( grep '[[:alpha:]-]' words | head -2 ) 2>&1
( grep '[z-a]' words; echo $? ) 2>&1
( grep '[[.hyphen.]]' words; echo $? ) 2>&1
( grep '[[.-.]]' words ) 2>&1
( grep '[[=a=]]' words | head -2 ) 2>&1
( grep '[:alpha:]' words; echo $? ) 2>&1
( grep '[[:alpha:]' words; echo $? ) 2>&1
( grep -e ok -e '[:x:]' words; echo $? ) 2>&1
( grep '\(a\|b\)*c' words ) 2>&1
( grep -E '()' words | wc -l ) 2>&1
( grep -E 'a||b' words | wc -l ) 2>&1
( grep -E '(|a)' words | wc -l ) 2>&1
( grep -e foo -e foo -e foo words ) 2>&1
( grep -f pats -f pats words ) 2>&1
( grep -n -f pats -e baz words ) 2>&1
( printf 'foo\n\\(\n' > p2; grep -f p2 -e '[' words; echo $? ) 2>&1
( printf 'a\nb' > p3; grep -c -f p3 words ) 2>&1
( cat pats | grep -f - words ) 2>&1
( grep -f - words < pats ) 2>&1
( grep -e foo -f empty words ) 2>&1
( grep -x -f empty words; echo $? ) 2>&1
( grep -vx -f empty words | wc -l ) 2>&1
( grep -w -f empty words; echo $? ) 2>&1
( grep -c -f empty -v words ) 2>&1
( grep -L -f empty f1 f2; echo $? ) 2>&1
( grep -m0 -L x f1 f2; echo $? ) 2>&1
( grep -m0 x nofile; echo $? ) 2>&1
( grep -v '' nofile; echo $? ) 2>&1
( grep -c x f1 nofile; echo $? ) 2>&1
( grep -l x nofile f1; echo $? ) 2>&1
( grep -L x nofile f1; echo $? ) 2>&1
( grep -o 'o' f1 | wc -l ) 2>&1
( grep -c '' f2 ) 2>&1
( grep -n '' f2 ) 2>&1
( grep -b '' f2 ) 2>&1
( grep -nb 'a' f2 ) 2>&1
( grep -bo 'a' f2 ) 2>&1
( grep -on 'e.' f1 ) 2>&1
( printf 'abc' | grep b ) 2>&1
( printf 'abc' | grep -c b ) 2>&1
( printf 'abc' | grep -o c | od -c ) 2>&1
( printf '' | grep -c x; echo $? ) 2>&1
( printf '\n\n' | grep -c '' ) 2>&1
( printf '\n\n' | grep -n '^$' ) 2>&1
( printf 'a\r\nb\r\n' | grep -c 'a$' ) 2>&1
( printf 'a\r\nb\r\n' | grep --color=always a | od -c ) 2>&1
( printf 'x\0\ny\n' | grep -c y ) 2>&1
( printf 'x\0\ny\n' | grep y; echo $? ) 2>&1
( printf 'x\0\ny\n' | grep -n y; echo $? ) 2>&1
( printf 'x\0\ny\n' | grep -a -n y ) 2>&1
( printf 'x\0\ny\n' | grep -v zz; echo $? ) 2>&1
( printf 'x\0\ny\n' | grep -L y; echo $? ) 2>&1
( printf 'x\0\ny\n' | grep -o y; echo $? ) 2>&1
( printf 'x\0\ny\n' | grep -c -v zz ) 2>&1
( printf 'a\0b\n' | grep -z -c b ) 2>&1
( printf 'a\0b\0' | grep -z -n b | od -c ) 2>&1
( printf 'a\0b\0' | grep -z -x b | od -c ) 2>&1
( printf 'one\ntwo\0three\n' | grep -z '^t' | od -c ) 2>&1
( printf 'one\ntwo\0three\n' | grep -z 'one.two' | od -c ) 2>&1
( printf 'one\ntwo\0three\n' | grep -z -o 'o$' | od -c ) 2>&1
( grep -r -n hello t/sub t/a.txt ) 2>&1
( grep -r -l hello t/sub t/a.txt ) 2>&1
( grep -r hello nofile t/a.txt; echo $? ) 2>&1
( grep -r -c hello t/sub ) 2>&1
( grep -r -H hello t/a.txt ) 2>&1
( grep -r -h hello t/sub ) 2>&1
( grep -d recurse --include=c.txt hello t ) 2>&1
( grep -r --include=sub hello t; echo $? ) 2>&1
( grep -r --exclude-dir='s*' hello t | sort ) 2>&1
( grep -r --exclude-dir='*' hello t; echo $? ) 2>&1
( grep -r --exclude-dir='*' hello t/a.txt; echo $? ) 2>&1
( grep -r --include='*.txt' --include='*.log' hello t | sort ) 2>&1
( grep -r --exclude='*.txt' --exclude='*.log' hello t | sort ) 2>&1
( grep -r --exclude='\*.txt' hello t | sort ) 2>&1
( grep -r --exclude='t/a.txt' hello t | sort ) 2>&1
( grep -r --exclude='a.txt' hello t | sort ) 2>&1
( grep -r --include='a.txt' hello t | sort ) 2>&1
( cd t && grep -r --exclude-dir=. hello | sort ) 2>&1
( cd t && grep -r --exclude-dir=sub hello | sort ) 2>&1
( cd t && grep -r -l hello | sort ) 2>&1
( cd t && grep -rc hello | sort ) 2>&1
( grep -Zr -l hello t | sort -z | od -c | head -4 ) 2>&1
( grep -s -r x nofile; echo $? ) 2>&1
( grep -E 'x{1,2,3}' f1; echo $? ) 2>&1
( grep -E 'x{a}' f1; echo $? ) 2>&1
( grep -E 'a{1}{2}' words; echo $? ) 2>&1
( grep 'a*\{2\}' words; echo $? ) 2>&1
( grep -E 'a**' words | head -1 ) 2>&1
( grep -E 'a+*?' words | head -1 ) 2>&1
( grep -E '^*a' words | head -2 ) 2>&1
( grep -E '(*a)' words | head -2 ) 2>&1
( grep -E '(+a)' words | head -2 ) 2>&1
( grep -E 'x|+a' words | head -2 ) 2>&1
( grep '^*' words | head -1; echo $? ) 2>&1
( grep '\(*a\)' words | head -1 ) 2>&1
( grep 'a\|*b' words | head -2 ) 2>&1
( grep 'b\+' words | head -1 ) 2>&1
( grep -o 'o\+' words | head -3 ) 2>&1
( grep -E 'z.w' words ) 2>&1
( grep -F 'z.w' words ) 2>&1
( grep -F -x -e foo -e 'foo bar' words ) 2>&1
( grep -F -w -e foo -e foobar words ) 2>&1
( grep -F -o -e ab -e abcd words ) 2>&1
( grep -F -i -e ABC words ) 2>&1
( grep -F '' f2 | head -1 ) 2>&1
( grep -F -e x -e '' f2 | head -1 ) 2>&1
( grep -F -v -e o -e e f1 ) 2>&1
( grep -F -c 'a
b' words ) 2>&1
( grep -c 'foo
bar' words ) 2>&1
( grep -E -c 'foo
(' words; echo $? ) 2>&1
( grep -e 'a
\(' words; echo $? ) 2>&1
( grep --regexp=foo --count words ) 2>&1
( grep --file=pats --line-number words ) 2>&1
( grep --after-context=1 two f1 ) 2>&1
( grep --context 1 five f1 ) 2>&1
( grep --max-count=1 o f1 ) 2>&1
( grep --files-with-matches o f1 f2 ) 2>&1
( grep --files-without-match o f1 f2 ) 2>&1
( grep --invert-match --count o f1 ) 2>&1
( grep --word-regexp foo words ) 2>&1
( grep --line-regexp end words ) 2>&1
( grep --only-matching 'b.r' words ) 2>&1
( grep --null --files-with-matches o f1 | od -c ) 2>&1
( grep --with-filename o f2 ) 2>&1
( grep --no-filename o f1 f2 ) 2>&1
( grep --byte-offset o f2 ) 2>&1
( grep --initial-tab -n o f2 ) 2>&1
( grep --text ary bin | od -c | head -2 ) 2>&1
( grep --null-data -c o f1 ) 2>&1
( grep --basic-regexp 'o\+' f1 | head -1 ) 2>&1
( grep --extended-regexp 'o+' f1 | head -1 ) 2>&1
( grep --fixed-strings 'o+' f1; echo $? ) 2>&1
( grep --ignore-case ONE f1 ) 2>&1
( grep --quiet o f1; echo $? ) 2>&1
( grep --silent o f1; echo $? ) 2>&1
( grep --no-messages o nofile; echo $? ) 2>&1
( grep --recursive hello t/sub ) 2>&1
( grep --dereference-recursive hello t/sub ) 2>&1
( grep --directories=skip o dir; echo $? ) 2>&1
( grep --devices=skip o f2 ) 2>&1
( grep --label=X -H o - < f2 ) 2>&1
( grep --line-buffered o f2 ) 2>&1
( grep --binary o f2 ) 2>&1
( grep --unix-byte-offsets o f2; echo $? ) 2>&1
( grep --perl-regexp 'o(?=n)' f1 ) 2>&1
( grep --colour=always o f2 | od -c | head -2 ) 2>&1
( grep --exclude=f2 o f1 f2 ) 2>&1
( grep --include=f2 o f1 f2 ) 2>&1
( grep --help --version | head -1 ) 2>&1
( grep -c --context=x o f1; echo $? ) 2>&1
( grep -e foo -- -x words; echo $? ) 2>&1
( grep -- --foo words; echo $? ) 2>&1
( grep -e foo words -- -n; echo $? ) 2>&1
( grep -nfoo words; echo $? ) 2>&1
( grep -efoo words ) 2>&1
( grep -A1B1 four f1; echo $? ) 2>&1
( grep -A 1 -B 1 four f1 ) 2>&1
( grep -1n four f1 ) 2>&1
( grep -n1 four f1 ) 2>&1
( grep -0 -e two -e four f1 ) 2>&1
( grep -01 four f1 ) 2>&1
( grep -1 -2 five f1 ) 2>&1
( grep -5 -A1 five f1 ) 2>&1
( grep -C3 -A0 five f1 ) 2>&1
echo '-- what the DFA reads otherwise'
( grep -E '^*a' words | head -3 ) 2>&1
( grep -oE '^*a' words | head -3 ) 2>&1
( grep -E '^+a' words | head -3 ) 2>&1
( grep -E '^?b' words | head -3 ) 2>&1
( grep -E '^{1}a' words | head -3 ) 2>&1
( grep -E '^{0,1}b' words | head -3 ) 2>&1
( grep -E 'o$*' words | head -3 ) 2>&1
( grep -E 'x\<+y' words; echo $? ) 2>&1
( grep 'r\>*b' words; echo $? ) 2>&1
( grep -E 'r\>*b' words; echo $? ) 2>&1
( grep -c '\<*' words ) 2>&1
( grep -E '(^*f)' words | head -2 ) 2>&1
( grep -E 'a|^*f' words | head -3 ) 2>&1
( grep '^*f' words; echo $? ) 2>&1
( grep 'x\b\?y' words; echo $? ) 2>&1
( grep -E '{1}a' words | head -2 ) 2>&1
( grep -E '{1' words; echo $? ) 2>&1
( grep -E 'a{1' words; echo $? ) 2>&1
