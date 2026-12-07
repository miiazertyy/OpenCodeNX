# serve: a static file server like python3 -m http.server — files and their
# types, listings, the redirect to a folder's slash, index.html, HEAD,
# If-Modified-Since, HTTP/0.9, the errors (404, 400, 414, 431, 501, 505),
# keep-alive and Expect: 100-continue with -p HTTP/1.1, big files, and the
# log. nc is the client. Dates, the Server header and the <style> block
# that Python 3.14 added to its pages are masked, so any Python 3 matches.
# needs: python3 nc
type serve >/dev/null 2>&1 || serve() { exec python3 -u -m http.server "$@"; }
mkdir -p site/files/d site/idx site/empty
printf 'hello\n' > site/a.txt
printf 'bee\n' > site/b.txt
printf '{"k": 1}\n' > site/files/B.json
printf 'PNG' > site/files/c.png
printf '<p>hi</p>\n' > site/files/page.html
printf 'p{}\n' > site/files/s.css
printf 'x' > site/files/pic.svgz
printf 'x' > site/files/t.tgz
printf 'x' > site/files/d.tar.gz
printf 'x' > site/files/f.qqq
printf 'x' > site/files/README.TXT
printf 'x' > site/files/y.br
printf 'x' > site/files/noext
printf 'x' > site/files/.hidden
printf 'sp\n' > "site/files/sp ace.txt"
printf 'amp\n' > "site/files/x&y<z>.html"
printf 'e\n' > "site/files/é.txt"
printf 'a\n' > site/files/a.txt
printf '<h1>index</h1>\n' > site/idx/index.html
awk 'BEGIN { for (i = 0; i < 30000; i++) print "line " i }' > site/big.txt
for f in site/a.txt site/b.txt site/idx/index.html site/files/*; do touch -d @1704164645 "$f"; done
touch -d @1704164645 site/files/.hidden
P=39181 Q=39182
serve -b 127.0.0.1 -d site $P > out1.log 2> err1.log &
S1=$!
serve -b 127.0.0.1 -d site -p HTTP/1.1 $Q > out2.log 2> err2.log &
S2=$!
for i in $(seq 100); do nc -z 127.0.0.1 $P && nc -z 127.0.0.1 $Q && break; sleep 0.1; done
norm() {
    tr -d '\r' | awk '
        /^Server: / { print "Server: S"; next }
        /^Date: / { print "Date: D"; next }
        /^Content-[Tt]ype: text\/html/ { html = 1 }
        html && /^Content-Length: / { print "Content-Length: N"; next }
        /^$/ { html = 0 }
        /<style/ { skip = 1 }
        skip { if (/<\/style>/) skip = 0; next }
        { print }'
}
r() { printf '%b' "$1" | nc -N 127.0.0.1 $P | norm; echo "--"; }
r2() { printf '%b' "$1" | nc -N 127.0.0.1 $Q | norm; echo "--"; }
# A bad request line: older CPython (3.14.2 included) sends only the error
# page, newer ones (and serve) put the status line and headers first. Only
# the page is compared.
rp() { printf '%b' "$1" | nc -N 127.0.0.1 $P | norm | awk 'NR == 1 && /^HTTP\// { h = 1 } h { if ($0 == "") h = 0; next } { print }'; echo "--"; }
r 'GET /a.txt HTTP/1.0\r\n\r\n'
r 'HEAD /a.txt HTTP/1.0\r\n\r\n'
r 'GET / HTTP/1.0\r\n\r\n'
r 'GET /files HTTP/1.0\r\n\r\n'
r 'GET /files?x=1#top HTTP/1.0\r\n\r\n'
r 'GET /files/ HTTP/1.0\r\n\r\n'
r 'HEAD /files/?sort HTTP/1.0\r\n\r\n'
r 'GET /idx/ HTTP/1.0\r\n\r\n'
r 'GET /empty/ HTTP/1.0\r\n\r\n'
for f in B.json c.png page.html s.css pic.svgz t.tgz d.tar.gz f.qqq README.TXT y.br noext .hidden; do
    printf 'HEAD /files/%s HTTP/1.0\r\n\r\n' "$f" | nc -N 127.0.0.1 $P | tr -d '\r' | grep '^Content-type'
done
r 'GET /files/sp%20ace.txt HTTP/1.0\r\n\r\n'
r 'GET /files/x%26y%3Cz%3E.html HTTP/1.0\r\n\r\n'
r 'GET /files/%C3%A9.txt HTTP/1.0\r\n\r\n'
r 'GET /files/%61.txt?q=1 HTTP/1.0\r\n\r\n'
r 'GET //files//./d/../a.txt HTTP/1.0\r\n\r\n'
r 'GET /../../a.txt HTTP/1.0\r\n\r\n'
r 'GET /nope HTTP/1.0\r\n\r\n'
r 'HEAD /nope HTTP/1.0\r\n\r\n'
r 'GET /a.txt/ HTTP/1.0\r\n\r\n'
r 'GET /a.txt HTTP/1.0\r\nIf-Modified-Since: Tue, 02 Jan 2024 03:04:05 GMT\r\n\r\n'
r 'GET /a.txt HTTP/1.0\r\nif-modified-since: Tue, 02 Jan 2024 03:04:04 GMT\r\n\r\n'
r 'GET /a.txt HTTP/1.0\r\nIf-Modified-Since: Tue, 02 Jan 2024 05:04:05 +0200\r\n\r\n'
r 'GET /a.txt HTTP/1.0\r\nIf-Modified-Since: Tue Jan  2 03:04:05 2024\r\n\r\n'
r 'GET /a.txt HTTP/1.0\r\nIf-Modified-Since: Tuesday, 02-Jan-24 04:00:00 UTC\r\n\r\n'
r 'GET /a.txt HTTP/1.0\r\nIf-Modified-Since: garbage\r\n\r\n'
r 'GET /a.txt HTTP/1.0\r\nIf-Modified-Since: Tue, 02 Jan 2024 03:04:05 GMT\r\nIf-None-Match: "x"\r\n\r\n'
r 'GET /a.txt\r\n'
r 'GET /nope\r\n'
rp 'POST /\r\n'
r 'POST / HTTP/1.0\r\n\r\n'
rp 'GET / HTTP/2.0\r\n\r\n'
rp "GET / HTTP'1\r\n\r\n"
rp 'GET / HTTP/1.x\r\n\r\n'
rp 'GET / HTTP/01.0000000000001\r\n\r\n'
rp 'GET\r\n\r\n'
rp 'GET / a b\r\n\r\n'
r 'GET /\x01\\ HTTP/1.0\r\n\r\n'
r '\r\n'
awk 'BEGIN { printf "HEAD / HTTP/1.0\r\n"; for (i = 0; i < 99; i++) printf "X%d: y\r\n", i; printf "\r\n" }' | nc -N 127.0.0.1 $P | norm
awk 'BEGIN { printf "HEAD / HTTP/1.0\r\n"; for (i = 0; i < 100; i++) printf "X%d: y\r\n", i; printf "\r\n" }' | nc -N 127.0.0.1 $P | norm
awk 'BEGIN { s = "a"; while (length(s) < 65532) s = s s; printf "GET /%s", substr(s, 1, 65532) }' | nc -N 127.0.0.1 $P | norm
awk 'BEGIN { s = "x"; while (length(s) < 65537) s = s s; printf "GET / HTTP/1.0\r\n%s", substr(s, 1, 65537) }' | nc -N 127.0.0.1 $P | norm
printf 'GET /big.txt HTTP/1.0\r\n\r\n' | nc -N 127.0.0.1 $P | sed '1,/^\r$/d' | wc -c
printf 'GET /big.txt HTTP/1.0\r\n\r\n' | nc -N 127.0.0.1 $P | tail -n 2
r2 'GET /a.txt HTTP/1.1\r\nHost: x\r\n\r\nGET /files HTTP/1.1\r\nHost: x\r\n\r\nGET /b.txt HTTP/1.1\r\nConnection: close\r\n\r\n'
r2 'GET /a.txt HTTP/1.1\r\nExpect: 100-continue\r\nConnection: close\r\n\r\n'
r2 'GET /a.txt HTTP/1.0\r\nConnection: keep-alive\r\n\r\nHEAD /b.txt HTTP/1.0\r\n\r\n'
r2 'GET /nope HTTP/1.1\r\n\r\n'
r2 'GET /a.txt HTTP/1.1\r\n\r\n'
kill $S1 $S2
wait 2>/dev/null
cat out1.log out2.log
sed 's/ - - \[[^]]*\]/ - - [DATE]/' err1.log err2.log
