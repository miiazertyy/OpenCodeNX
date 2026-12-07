# dc: arithmetic and scale, bases, the stack commands, registers with their
# stacks and arrays, strings and macros, q and Q, `?` and `!`, files, -e and
# -f, line wrapping and the messages. Messages go to stdout so they are
# compared too (dc flushes stdout after p, n, f and P, not after a message).
# needs: dc
exec 2>&1
dc -e '2 3+p 10k 2v p 2 100^p 5 3/p 5k 5 3/p 5 3%p'
dc -e '[d1-d1<F*]sF 20lFxp'
dc -e '16o 255p 2o 10p 8i 17p' -e '_5 3~f' -e '2 10 1000|p'
dc -e '1 2 3 4 5 3R f c 1 2 3 4 5 _3R f c 1 2r f'
dc -e '[hello]p Z p 123.4500 X p Z p .05Zp 0Zp'
dc -e '65aP 10aP [abc]a p 256 256*256*P' | od -An -c
dc -e '0P _300.7P' | od -An -c
dc -e '3 1:a 4 2:a 2;a p 1;ap 9;ap' -e '1 sa 2 Sa 3 Sa la p La p La p La p'
dc -e '[a]sx [b]Sx [c]Sx Lxp Lxp Lxp Lxp'
dc -e '1 0:a 0Sa 2 0:a 0;a p La p 0;a p'
dc -e '5 0:z lz p' -e '5 0:z Lz p'
dc -e 'x' -e '1 0/' -e 'p' -e '[a]2+' -e 'g' -e '1 0%' -e '1 0~'; echo "rc=$?"
dc -e '1 2 3 4 5 [q]x 6 p' -e 7p
dc -e '[[1p q 2p]x 3p]x 4p' -e '[[1p 2Q 2p]x 3p]x 4p' -e '[[1p 3Q 2p]x 3p]x 4p'
dc -e '[1p 1Q 2p]x 3p' -e '0Q 1p' -e '[[[3Q]x 1p]x 2p]x 3p' -e '[[[4Q]x 1p]x 2p]x 3p'
dc -e '[q]sa 1 lax 2p' -e 3p -e '[2Q]sa [lax 5p]x 6p' -e '[3Q]sa [[lax 5p]x 6p]x 7p'
printf '[2Q]sa lax 1p\n[3Q]sa lax 1p\n1Q 2p\n' | dc
dc -e 'I K O p f' -e '17i 1i _1k 1o .5k _4v [a]v'
dc -e '1 2!<a 3p' -e '[9p]sa 1 2!<a 2 1!<a 2 1<a 1 1=a 1 2>a 1 1!=a'
dc -e '[yes]sa 1 1=a' -e 'p'
dc -e '2 300^p 100o 123456789p 1000o 12345.678p 20o _37.5p'
dc -e '16i FF.8p A.Bp 2i 101.1p' -e '1.50 2*p 3k 1 3/p 2k .1 .2*p'
dc -e '_ 5p _p 1_2p c z p 2 _3^p 4k 2 _3^p 2 1.5^p 2 99999999999999999999999^p'
dc -e '3 2 1 0|p 3 _1 5|p 2.5 3 7|p 9 2.7 5|p'
dc -e '0[1+dd1000>a]dsax p [d1-d0<a]sa 300 lax z p [d1-d0<a+]sa 200 lax p'
dc -e '1 2 3 4 [ d p 3Q ] x' -e '[ [1p]x ]sa [lax lax ]x'
DC_LINE_LENGTH=20 dc -e '2 100^p'
DC_LINE_LENGTH=0 dc -e '2 300^p'
DC_LINE_LENGTH=0x10 dc -e '2 100^p'
DC_LINE_LENGTH= dc -e '2 300^p'
DC_LINE_LENGTH=1 dc -e '2 100^p'
# Programs on stdin and in files, ? and !.
echo '1 2+p q 5p' | dc; echo "rc=$?"
echo '1 2+p' | dc; echo "rc=$?"
printf '[3p]sa\nlax\n' > m.dc
dc m.dc; echo "rc=$?"
dc -f m.dc -e '4p'; echo "rc=$?"
dc -e1p -e 2p m.dc -e3p
POSIXLY_CORRECT=1 dc m.dc -e 3p; echo "rc=$?"
dc nosuch; echo "rc=$?"
mkdir -p d; dc d; echo "rc=$?"
echo 'la' | dc; echo "rc=$?"
echo '5 sa 6 la' | dc -e 'f'
printf '?p\n7 8+\n' | dc
printf '1 2 3\n' > in.txt
dc -e '?f' < in.txt
printf '5\n' | dc -e '[?]x p'
dc -e '!echo hi from sh' -e '9p'
printf '!echo line\n5p\n' | dc
printf '1 2 s' > e.dc; dc e.dc; echo "rc=$?"
printf '1p # comment 2p\n3p\n' | dc
printf '1 [2p\n3p' | dc; echo "rc=$?"
printf '3p\nq\n4p\n' > q.dc; dc q.dc -e 9p; echo "rc=$?"
dc -e 2p q.dc; echo "rc=$?"
rm -rf d m.dc in.txt e.dc q.dc
# Options.
dc -h; echo "rc=$?"
dc -x; echo "rc=$?"
dc --bogus; echo "rc=$?"
dc -e; echo "rc=$?"
dc --file; echo "rc=$?"
dc --help=1; echo "rc=$?"
dc --expression=1p --exp 2p --e=3p
