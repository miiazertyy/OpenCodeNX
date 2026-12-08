# ping: iputils ping's header, reply lines and statistics against 127.0.0.1
# (times masked), its quiet and timestamp modes, small and big packets, a
# fill pattern, and its option errors and exit statuses. Skipped where this
# user can't open an ICMP socket (nxsh would time TCP connections instead).
# tcping and watch are nxsh's own and are checked in test_main.cpp.
# needs: ping awk
# skip-unless: ping -c 1 -W 2 127.0.0.1 && { [ "$(id -u)" = 0 ] || awk -v g="$(id -g)" '$1 <= g && g <= $2 { ok = 1 } END { exit !ok }' /proc/sys/net/ipv4/ping_group_range; }
m() { sed -E 's/time=[0-9.]+ ms/time=T ms/; s/, time [0-9]+ms/, time Tms/; s#= [0-9.]+/[0-9.]+/[0-9.]+/[0-9.]+ ms#= R ms#; s/^\[[0-9]+\.[0-9]{6}\] /[TS] /'; }
p() { ping "$@" > out.txt 2>&1; st=$?; m < out.txt; echo "st=$st"; }
p -c 3 -i 0.2 127.0.0.1
p -c 2 -i 0.2 -q 127.0.0.1
p -c 2 -i 0.2 -4 localhost
p -c 1 -n -4 localhost
p -c 1 -s 100 -t 7 127.0.0.1
p -c 1 -s 8 127.0.0.1
p -c 1 -s 0 127.0.0.1
p -c 2 -i 0.2 -D 127.0.0.1
p -c 1 -p ff 127.0.0.1
p -c 1 -p 0a1b2c 127.0.0.1
p -c 2 -w 3 -i 0.2 127.0.0.1
p 127.0.0.1 -c 1
p -c 1 -O 127.0.0.1
p
p -c 0 127.0.0.1
p -c abc 127.0.0.1
p -c 99999999999999999999 127.0.0.1
p -z 127.0.0.1
p -c
p -4 -6 127.0.0.1
p -c 1 -s 70000 127.0.0.1
p -c 1 -p zz 127.0.0.1
p -c 1 -M sometimes 127.0.0.1
p -c 1 -t 300 127.0.0.1
p -c 1 -W -1 127.0.0.1
p -c 1 nosuch.invalid
