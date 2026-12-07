# awk: the parts every awk agrees on.
printf 'banana 3 yellow\napple 10 red\ncherry 7 red\napple 2 green\n' > fruits.txt
awk '{ print $1 }' fruits.txt
awk '{ s += $2 } END { print "total", s, "avg", s / NR }' fruits.txt
awk '$3 == "red" { print NR ": " $0 }' fruits.txt
awk '/^a/ { n++ } END { print n " lines start with a" }' fruits.txt
awk '{ count[$1] += $2 } END { for (k in count) print k, count[k] }' fruits.txt | sort
awk -F' ' '{ print NF, $NF }' fruits.txt
awk 'NR == 2, NR == 3 { print "range:", $1 }' fruits.txt
awk '{ $2 = $2 * 10; print }' fruits.txt
awk 'BEGIN { OFS = "," } { $1 = $1; print }' fruits.txt
awk 'BEGIN { printf "%-8s|%5.1f|%03d|%x|%c\n", "name", 3.14159, 7, 255, 65 }'
awk 'BEGIN { print length("hello"), substr("hello", 2, 3), index("hello", "ll"), toupper("abc"), tolower("XyZ") }'
awk 'BEGIN { n = split("a,b,,c", parts, ","); print n, parts[1], parts[4] }'
awk 'BEGIN { s = "foo bar foo"; c = gsub(/foo/, "baz", s); print c, s; sub(/a/, "A", s); print s }'
awk 'BEGIN { if (match("xxabcxx", /b+c/)) print RSTART, RLENGTH }'
awk 'BEGIN { x = sprintf("%05.2f", 2.5); print x; print int(7.9), int(-7.9), 2^10, 7 % 3 }'
awk 'BEGIN { a["x"] = 1; delete a["x"]; print ("x" in a) ? "yes" : "no" }'
awk 'function fact(n) { return n <= 1 ? 1 : n * fact(n - 1) } BEGIN { print fact(10) }'
awk 'BEGIN { i = 0; while (i < 3) { printf "%d ", i; i++ }; print ""; for (j = 3; j > 0; j--) printf "%d ", j; print "" }'
awk 'BEGIN { do { k++ } while (k < 5); print k }'
awk '{ if ($2 > 5) print $1, "big"; else print $1, "small" }' fruits.txt
awk 'NR > 1 { exit } { print "first only:", $0 }' fruits.txt
awk 'BEGIN { exit 4 }'; echo "status $?"
echo "a:b:c" | awk -F: '{ print $2 }'
echo "1 2 3" | awk '{ for (i = NF; i > 0; i--) printf "%s%s", $i, (i > 1 ? " " : "\n") }'
awk -v name=World 'BEGIN { print "Hello, " name "!" }'
printf 'x\ny\n' | awk '{ print FNR, $0 > "out.txt" } END { close("out.txt"); while ((getline line < "out.txt") > 0) print "read:", line }'
awk 'BEGIN { "echo from a pipe" | getline v; print v }'
awk 'BEGIN { print "b\na\nc" | "sort"; close("sort"); print "after sort" }'
awk 'BEGIN { system("echo from system") }'
awk 'BEGIN { RS = "" } { print NR ": " $1 }' <<'EOF'
para one
still one

para two
EOF
printf 'k1=v1;k2=v2\n' | awk 'BEGIN { RS = ";"; FS = "=" } { gsub(/\n/, ""); print $1 " -> " $2 }'
awk 'BEGIN { printf "%s %s %s\n", 1e3, 0.1 + 0.2, 100000 * 100000 }'
awk 'BEGIN { x["a"]; x["b"]; n = 0; for (k in x) n++; print n }'
awk 'END { print NR, $0 }' fruits.txt
awk '{ print > ($3 ".txt") } END { close("red.txt"); while ((getline l < "red.txt") > 0) print "red:", l }' fruits.txt
cat > prog.awk <<'EOF'
{ total += $2 }
END { print "from -f:", total }
EOF
awk -f prog.awk fruits.txt
awk 'BEGIN { getline; print "getline:", $0; getline x; print "into var:", x }' < fruits.txt
awk 'BEGIN { print substr("hello", 0), substr("hello", 2), substr("hello", 4, 100) }'
awk 'BEGIN { print (1 == 1.0), ("10" < "9"), (10 < 9), ("abc" ~ /b/), ("abc" !~ /^b/) }'
