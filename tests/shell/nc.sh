# nc: messages and checks of the options, port lists and scans (-z), TCP
# and UDP through a listener in the background (-l), -N, -C, -q, -w, -d,
# -W, -n, -s/-p, and SOCKS 5, SOCKS 4 and HTTP CONNECT proxies (fake ones,
# made with nc -l). Everything is on 127.0.0.1.
# needs: nc
# skip-unless: nc -h 2>&1 | grep -q '"4A"'
exec 2>&1
nc -h 2>&1 | tail -n +2
nc -y; echo "rc=$?"
nc -w; echo "rc=$?"
nc; echo "rc=$?"
nc 127.0.0.1; echo "rc=$?"
nc -zv 127.0.0.1 1; echo "rc=$?"
nc -z -w abc 127.0.0.1 1; echo "rc=$?"
nc -zv 127.0.0.1 0; echo "rc=$?"
nc -zv 127.0.0.1 70000; echo "rc=$?"
nc -zv 127.0.0.1 foo; echo "rc=$?"
nc -zv 127.0.0.1 http; echo "rc=$?"
nc -zvn localhost 39133; echo "rc=$?"
nc -l -z 1; echo "rc=$?"
nc -k 1 2; echo "rc=$?"
nc -l -p 1 2 3; echo "rc=$?"
nc -X 9 127.0.0.1 1; echo "rc=$?"
nc -W 0 127.0.0.1 1; echo "rc=$?"
nc -q x 127.0.0.1 1; echo "rc=$?"
nc -T bogus 127.0.0.1 1; echo "rc=$?"
nc -M 300 127.0.0.1 1; echo "rc=$?"
nc -i -1 127.0.0.1 1; echo "rc=$?"
nc -ul -x 1.2.3.4 127.0.0.1 1; echo "rc=$?"
nc -x 1.2.3.4 -u 127.0.0.1 1; echo "rc=$?"
nc -zv 127.0.0.1 39130-39132; echo "rc=$?"
nc -zv 127.0.0.1 39132-39130; echo "rc=$?"
nc -zv 127.0.0.1 1-x; echo "rc=$?"
P=39141
nc -l 127.0.0.1 $P > got1 &
sleep 0.5
echo hello | nc -N 127.0.0.1 $P; echo "rc=$?"
wait; echo "got: $(cat got1)"
printf 'reply\n' > r.txt
nc -l 127.0.0.1 $P < r.txt > got2 &
sleep 0.5
printf 'a\nb\n' | nc -C -N 127.0.0.1 $P; echo "rc=$?"
wait; od -c got2 | head -2
nc -lv 127.0.0.1 $P > got3 2> err3 &
sleep 0.5
nc -zv 127.0.0.1 $P; echo "rc=$?"
wait; cat got3; sed 's/ [0-9]*$/ PORT/' err3
nc -l $P > got4 &
sleep 0.5
nc -zv 127.0.0.1 $((P+1)) $P; echo "rc=$?"
wait
nc -u -l -W 1 127.0.0.1 $P > got5 &
sleep 0.5
echo udp-hi | nc -u -q 0 127.0.0.1 $P; echo "rc=$?"
wait; echo "got5: $(cat got5)"
nc -l 127.0.0.1 $P > got6 &
sleep 0.5
seq 1 20000 | nc -N 127.0.0.1 $P; echo "rc=$?"
wait; wc -l < got6; tail -1 got6
rm -f got1 got2 got3 got4 got5 got6 err3
# -d: never read stdin; -w ends the idle connection.
nc -l 127.0.0.1 $P > /dev/null &
sleep 0.5
nc -w 1 -d 127.0.0.1 $P; echo "rc=$?"
wait
# A fake HTTP proxy: answers 200, then the "remote" talks.
printf 'HTTP/1.0 200 Connection established\r\nVia: fake\r\n\r\nthrough the proxy\n' | nc -l 127.0.0.1 $P > req &
sleep 0.5
nc -N -X connect -x 127.0.0.1:$P example.com 80 < /dev/null; echo "rc=$?"
wait; od -c req | head -3
printf 'HTTP/1.1 403 Forbidden\r\n\r\n' | nc -l 127.0.0.1 $P > /dev/null &
sleep 0.5
nc -N -X connect -x 127.0.0.1:$P example.com 80 < /dev/null; echo "rc=$?"
wait
# A fake SOCKS5 proxy.
printf '\005\000\005\000\000\001\012\000\000\001\000\120hi from socks\n' | nc -l 127.0.0.1 $P > req &
sleep 0.5
nc -N -x 127.0.0.1:$P 10.0.0.1 80 < /dev/null; echo "rc=$?"
wait; od -An -tx1 req
printf '\005\000\005\005\000\001' | nc -l 127.0.0.1 $P > /dev/null &
sleep 0.5
nc -N -x 127.0.0.1:$P 10.0.0.1 80 < /dev/null; echo "rc=$?"
wait
printf '\000\132\000\120\012\000\000\001socks4 ok\n' | nc -l 127.0.0.1 $P > req &
sleep 0.5
nc -N -X 4 -x 127.0.0.1:$P 10.0.0.1 80 < /dev/null; echo "rc=$?"
wait; od -An -tx1 req
# SOCKS 4A: the proxy gets the name, not an address.
printf '\000\132\000\120\000\000\000\001socks4a ok\n' | nc -l 127.0.0.1 $P > req &
sleep 0.5
nc -N -X 4a -x 127.0.0.1:$P example.com 80 < /dev/null; echo "rc=$?"
wait; od -An -c req
nc -x 127.0.0.1:1 10.0.0.1 80; echo "rc=$?"
nc -v -x 127.0.0.1:1 10.0.0.1 80; echo "rc=$?"
# -q: stdin ends, wait a little, quit.
nc -l 127.0.0.1 $P > got &
sleep 0.5
echo q-test | nc -q 1 127.0.0.1 $P; echo "rc=$?"
wait; cat got
# -n with -v when listening, and -s/-p.
nc -lnv 127.0.0.1 $P 2> err >/dev/null &
sleep 0.5
nc -N 127.0.0.1 $P < /dev/null; echo "rc=$?"
wait; sed 's/ [0-9]*$/ PORT/' err
nc -lv -s 127.0.0.1 -p $P 2> err >/dev/null &
sleep 0.5
nc -N 127.0.0.1 $P < /dev/null; echo "rc=$?"
wait; sed 's/ [0-9]*$/ PORT/' err
rm -f req got err r.txt
