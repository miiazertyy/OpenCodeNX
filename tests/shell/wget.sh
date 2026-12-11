# wget: GNU Wget 1.21's behaviour — file names (.1, -O, -P, -x, -nd, -nH,
# --cut-dirs, -E, --content-disposition), -c (with 206, 200 and 416), -nc,
# -N, redirects, -S, --spider, several URLs, errors and exit codes, its log
# (-v, -nv, -q) and dots, the request it sends, and recursion (-r -l -np -A
# -R -p -k -m, robots.txt). The server is python3 -m http.server (serve in
# nxsh, which answers as it does); nc stands in for odd servers. Dates,
# speeds, times, the User-Agent and the Server header are masked.
# needs: wget python3 nc
# skip-unless: wget --version | grep -q '^GNU Wget 1\.2[1-5]'
type serve >/dev/null 2>&1 || serve() { exec python3 -u -m http.server "$@"; }
P=39501 N=39502 X=39503
U=http://127.0.0.1:$P
mkdir -p site/sub/deep site/other work
printf 'hello\n' > site/a.txt
printf '<html><head><link rel="stylesheet" href="s.css"><script src="j.js"></script></head><body><a href="a.txt">a</a> <a href="sub/">sub</a> <img src="i.png"> <a href="http://127.0.0.1:%s/x.txt">other</a> <a href="../up.txt">up</a> <a href="#frag">f</a> <a href="mailto:x@y">m</a><a href="sub/b.txt?q=1">q</a></body></html>\n' $X > site/index.html
printf 'body{background:url(bg.png)}\n@import "imp.css";\n' > site/s.css
printf 'x\n' > site/j.js
printf 'png\n' > site/bg.png
printf '<a href="b.txt">b</a><a href="deep/">d</a><a href="../a.txt">a</a>\n' > site/sub/index.html
printf 'bee\n' > site/sub/b.txt
printf '<a href="c.txt">c</a>\n' > site/sub/deep/index.html
printf 'see\n' > site/sub/deep/c.txt
printf 'User-agent: *\nDisallow: /other/\n' > site/robots.txt
printf 'o\n' > site/other/o.txt
awk 'BEGIN { for (i = 0; i < 13000; i++) printf "%09d\n", i }' > site/big.txt
find site -type f | while read -r f; do touch -d @1704164645 "$f"; done
serve -b 127.0.0.1 -d site $P > srv.out 2> srv.err &
SRV=$!
for i in $(seq 100); do nc -z 127.0.0.1 $P && break; sleep 0.1; done

mask() {
    tr -d '\r' | sed -e 's/--[0-9-]* [0-9:]*--/--DATE--/' -e 's/^[0-9]\{4\}-[0-9-]* [0-9:]* /DATE /' \
        -e 's/([0-9.]* [KMGT]*B\/s)/(SPEED)/' -e 's/^Total wall clock time: .*/Total wall clock time: T/' \
        -e 's/ in [0-9.ms ]*s (SPEED)$/ in T (SPEED)/' -e 's/ in [0-9.]* seconds\.$/ in T seconds./' \
        -e 's/^\( *[0-9]*K[ .,]*\)\([0-9 ]*%\)\{0,1\} *[0-9.]*[BKMGT]\([= ]\).*/\1\2 SPEED\3T/' \
        -e 's/^  Server: .*/  Server: S/' -e 's/^  Date: .*/  Date: D/' -e 's/^User-Agent: .*/User-Agent: UA/'
}
# w ARGS...: wget in work/, its log masked, then its exit status.
w() { (cd work && wget "$@" 2> ../log; echo "rc=$?" > ../rc); mask < log; cat rc; }
tree() { (cd work && find . -type f | LC_ALL=C sort | while read -r f; do printf '%s %s\n' "$f" "$(wc -c < "$f" | tr -d ' ')"; done); }
clean() { rm -r work; mkdir work; }
canned() { printf "$1" > resp.bin; listen; }
listen() { nc -l 127.0.0.1 $N < resp.bin > req.txt & NC=$!; sleep 0.3; }
req() { wait $NC; mask < req.txt; echo; }

echo "== a file, then its .1"
w $U/a.txt
w $U/a.txt
w -nv $U/a.txt
w -q $U/a.txt
tree
date -r work/a.txt +%s
echo "== -O"
w -O out.txt $U/a.txt
w -O - $U/a.txt
w -nv -O - $U/a.txt
w -q -O - $U/sub/b.txt $U/a.txt
w -O o404.txt $U/nope.txt
tree
date -r work/out.txt +%s
clean
echo "== errors"
w $U/nope.txt
w -nv $U/nope.txt
w http://127.0.0.1:$X/x
w -nv http://127.0.0.1:$X/x
w ftp2://x/y
w
w --bogus $U/
w -Z $U/
w -O
w -nz $U/
w --tries $U/
echo "== -c, -nc, -N"
printf 'hel' > work/a.txt
w -c $U/a.txt
cat work/a.txt
printf 'hello world!!\n' > work/a.txt
w -c $U/a.txt
cat work/a.txt
w -nc $U/a.txt
w -nv -nc $U/a.txt
rm work/a.txt
w -N $U/a.txt
w -N $U/a.txt
w -nv -N $U/a.txt
printf 'hel' > work/b.txt
canned 'HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 3-5/6\r\nContent-Length: 3\r\nContent-Type: text/plain\r\nLast-Modified: Mon, 01 Jan 2024 03:04:05 GMT\r\nConnection: close\r\n\r\nlo\n'
w -c http://127.0.0.1:$N/b.txt
req
cat work/b.txt
date -r work/b.txt +%s
canned 'HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */6\r\nContent-Length: 0\r\nConnection: close\r\n\r\n'
w -c http://127.0.0.1:$N/b.txt
req
head -c 70000 site/big.txt > work/big.txt
{ printf 'HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 70000-129999/130000\r\nContent-Length: 60000\r\nConnection: close\r\n\r\n'; tail -c 60000 site/big.txt; } > resp.bin
listen
w -c http://127.0.0.1:$N/big.txt
req
cmp work/big.txt site/big.txt && echo same
# A connection that drops: Wget tries again from where it stopped.
printf 'HTTP/1.1 200 OK\r\nContent-Length: 10\r\nContent-Type: text/plain\r\nConnection: close\r\n\r\nhello' > r1.bin
printf 'HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 5-9/10\r\nContent-Length: 5\r\nConnection: close\r\n\r\nworld' > r2.bin
{ nc -N -l 127.0.0.1 $N < r1.bin > q1.txt; nc -N -l 127.0.0.1 $N < r2.bin > q2.txt; } &
NC=$!
sleep 0.3
w -t 2 http://127.0.0.1:$N/cut.txt
wait $NC
mask < q1.txt; mask < q2.txt
cat work/cut.txt; echo
printf 'HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nhello' > resp.bin
nc -N -l 127.0.0.1 $N < resp.bin > req.txt & NC=$!; sleep 0.3
w -nv -t 1 -O c2.txt http://127.0.0.1:$N/c2.txt
req
clean
echo "== dots, redirects, -S, --spider"
w $U/big.txt
w $U/sub
w -S $U/a.txt
w --spider $U/a.txt
w --spider $U/nope.txt
w -nv --spider $U/nope.txt
w -nv -S --spider $U/a.txt
tree
clean
echo "== several URLs, -P, -x, -i"
w -nv $U/a.txt $U/sub/b.txt $U/nope.txt
w -nv -P dl $U/a.txt
w -nv -x $U/sub/b.txt
printf '%s\n' $U/a.txt $U/sub/deep/c.txt > work/list
w -nv -i list
tree
clean
echo "== what is sent"
canned 'HTTP/1.1 200 OK\r\nContent-Disposition: attachment; filename="real name.txt"\r\nContent-Length: 3\r\nConnection: close\r\n\r\nhi\n'
w -nv --content-disposition --post-data 'a=1&b=2' --header 'X-A: b' -U ua/1 http://127.0.0.1:$N/dl
# (libcurl 8.13 and later send Connection after the other headers.)
req | grep -v '^Connection:'
touch -d @1704164645 work/real\ name.txt
canned 'HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nhi'
w -nv -N --referer http://r/ --user u --password p --auth-no-challenge -O 'real name.txt' http://127.0.0.1:$N/a.txt
req
canned 'HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Basic realm="x"\r\nContent-Length: 0\r\nConnection: close\r\n\r\n'
w http://127.0.0.1:$N/s
req
canned 'HTTP/1.1 500 Boom\r\nContent-Length: 3\r\nConnection: close\r\n\r\nerr'
w --content-on-error -O e.txt http://127.0.0.1:$N/x
req
cat work/e.txt; echo
tree
clean
echo "== -r"
w -nv -r $U/
tree
clean
w -r -l 1 -np $U/sub/
tree
clean
w -nv -r -nd $U/
tree
clean
w -nv -r -nH --cut-dirs=1 $U/sub/
tree
clean
w -nv -r -A txt $U/
tree
clean
w -r -R 'txt,css' $U/
tree
clean
w -nv -r -l 1 -p $U/sub/deep/
w -nv -p $U/
tree
clean
# The order Wget converts files in follows a hash table: sorted here.
w -r -k $U/ | grep -v '^Converting links in \|^[0-9]*-[0-9]*$'
grep -A1 '^Converting links in ' log | grep -v '^--$' | paste - - | LC_ALL=C sort
tree
cat work/127.0.0.1:$P/index.html work/127.0.0.1:$P/s.css work/127.0.0.1:$P/sub/index.html
clean
w -nv -r -E -e robots=off $U/sub
w -nv -m $U/sub/deep/
w -nv -r -l inf -np $U/sub/deep/
tree
kill $SRV
wait $SRV

true
