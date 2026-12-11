# curl against the real one. Each request goes to a one-shot listener
# (nc -l) that answers with a canned response and keeps what curl sent, which
# is shown with the User-Agent and multipart boundaries masked: methods,
# headers, -d and its forms, -G, --json, -F, -u, -b and -c, -e, -r, -C -,
# -T, -o, -O, -J, -i, -I, -D, -w, -L, -f and --fail-with-body, exit codes.
# needs: curl nc
P=39301 Q=39302
mask() {
    tr -d '\r' | sed -e 's/^User-Agent: .*/User-Agent: UA/' \
        -e 's/-\{10,\}[0-9a-zA-Z]\{8,\}/BOUNDARY/g' \
        -e 's/^Content-Length: [0-9]*$/Content-Length: N/'
}
listen() {   # listen RESPONSE [PORT]: one connection, what it got in req.txt
    nc -l 127.0.0.1 "${2:-$P}" < "$1" > "req${2:-}.txt" &
    sleep 0.3
}
# For uploads: no answer at all (curl -m 1 gives up), so curl can't read an
# answer and hang up before it has sent the whole body.
quiet() {
    nc -l 127.0.0.1 $P < /dev/null > req.txt &
    sleep 0.3
}
show() { wait; echo "--- sent:"; mask < req.txt; echo "---"; }
printf 'HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 6\r\nConnection: close\r\n\r\nhello\n' > ok.r
printf 'HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: 8\r\nConnection: close\r\n\r\nmissing\n' > nf.r
printf 'HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%s/next\r\nContent-Length: 0\r\nConnection: close\r\n\r\n' $Q > moved.r
printf 'HTTP/1.1 200 OK\r\nSet-Cookie: sid=abc123; Path=/\r\nSet-Cookie: theme=dark; Path=/; Max-Age=3600\r\nContent-Length: 3\r\nConnection: close\r\n\r\nok\n' > cookie.r
printf 'HTTP/1.1 200 OK\r\nContent-Disposition: attachment; filename="report.txt"\r\nContent-Length: 7\r\nConnection: close\r\n\r\nreport\n' > disp.r
printf 'HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 5-9/10\r\nContent-Length: 5\r\nConnection: close\r\n\r\nWORLD' > part.r
printf 'HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n' > empty.r
printf 'line one\nline two\n' > body.txt
printf 'uploaded\n' > up.txt

echo "== GET"
listen ok.r; curl -s http://127.0.0.1:$P/path?q=1; echo "rc=$?"; show
echo "== -w"
listen ok.r; curl -s -o /dev/null -w '%{http_code} %{content_type} %{size_download} %{num_redirects} %{method}\n' http://127.0.0.1:$P/; echo "rc=$?"; show
echo "== -i"
listen ok.r; curl -s -i http://127.0.0.1:$P/ | tr -d '\r'; show
echo "== -I"
listen ok.r; curl -s -I http://127.0.0.1:$P/h | tr -d '\r'; show
echo "== -d twice"
listen ok.r; curl -s -d 'a=1' -d 'b=two words' http://127.0.0.1:$P/post >/dev/null; show
echo "== -d @file"
listen ok.r; curl -s -d @body.txt http://127.0.0.1:$P/ >/dev/null; show
echo "== --data-binary @file"
listen ok.r; curl -s --data-binary @body.txt http://127.0.0.1:$P/ >/dev/null; show
echo "== --data-urlencode"
listen ok.r; curl -s --data-urlencode 'q=hello world&x=1' --data-urlencode 'plain text' --data-urlencode 'f@body.txt' http://127.0.0.1:$P/ >/dev/null; show
echo "== -G"
listen ok.r; curl -s -G -d 'a=1' -d 'b=2' http://127.0.0.1:$P/search >/dev/null; show
echo "== --json"
listen ok.r; curl -s --json '{"a":1}' http://127.0.0.1:$P/api >/dev/null; show
echo "== -X PUT, -H, header removed, -A"
listen ok.r; curl -s -X PUT -H 'X-Test: 1' -H 'Accept:' -H 'X-Empty;' -A 'agent/1.0' -d 'x' http://127.0.0.1:$P/res >/dev/null; show
echo "== -u, -e, -b"
listen ok.r; curl -s -u user:secret -e http://ref.example/ -b 'k=v; k2=v2' http://127.0.0.1:$P/ >/dev/null; show
echo "== -r"
listen part.r; curl -s -r 5-9 http://127.0.0.1:$P/f; echo; show
echo "== -F"
quiet; curl -s -m 1 -F 'name=value' -F 'file=@up.txt' -F 'note=<body.txt' -F 'typed=x;type=text/x-custom' http://127.0.0.1:$P/upload; echo "rc=$?"; show
echo "== -T"
quiet; curl -s -m 1 -T up.txt http://127.0.0.1:$P/dir/; echo "rc=$?"; show
echo "== -o and -D"
listen ok.r; curl -s -o out.txt -D hdr.txt http://127.0.0.1:$P/; echo "rc=$?"; cat out.txt; tr -d '\r' < hdr.txt; show
echo "== -O"
listen ok.r; curl -s -O http://127.0.0.1:$P/files/name.txt; echo "rc=$?"; cat name.txt; show
echo "== -O -J"
listen disp.r; curl -s -O -J http://127.0.0.1:$P/download; echo "rc=$?"; cat report.txt; show
echo "== an empty body still makes the file"
listen empty.r; curl -s -o empty.txt http://127.0.0.1:$P/; echo "rc=$? $(wc -c < empty.txt)"; show
echo "== -C -"
printf 'hello' > resume.txt
listen part.r; curl -s -C - -o resume.txt http://127.0.0.1:$P/f; echo "rc=$?"; cat resume.txt; echo; show
echo "== -c jar"
listen cookie.r; curl -s -c jar.txt http://127.0.0.1:$P/login >/dev/null; grep -v '^#' jar.txt | grep . | cut -f1-4,6-7; show
echo "== -b jar"
listen ok.r; curl -s -b jar.txt http://127.0.0.1:$P/next >/dev/null; show
echo "== -L"
listen moved.r; listen ok.r $Q; curl -s -L -w '%{num_redirects} %{url_effective}\n' http://127.0.0.1:$P/start; echo "rc=$?"; wait; mask < req.txt; mask < req$Q.txt
echo "== no -L"
listen moved.r; curl -s -w '%{http_code} %{redirect_url}\n' http://127.0.0.1:$P/start; echo "rc=$?"; show
echo "== -f"
listen nf.r; curl -s -f http://127.0.0.1:$P/missing; echo "rc=$?"; show
echo "== --fail-with-body"
listen nf.r; curl -s --fail-with-body http://127.0.0.1:$P/missing; echo "rc=$?"; show
echo "== 404 without -f"
listen nf.r; curl -s -w '%{http_code}\n' http://127.0.0.1:$P/missing; echo "rc=$?"; show
echo "== errors"
# (-O on a URL with no file name is left out: curl 8.5 stops at once, newer
# curls connect first.)
curl -s http://127.0.0.1:1/; echo "rc=$?"
curl -s; echo "rc=$?"
curl -s --bogus http://127.0.0.1:1/; echo "rc=$?"
curl -s -o; echo "rc=$?"
curl -s -w '%{exitcode} %{http_code}\n' http://127.0.0.1:1/; echo "rc=$?"
