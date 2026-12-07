# Redirections.
echo first > f.txt
echo second >> f.txt
cat f.txt
{ echo out; echo err >&2; } > both.txt 2>&1
cat both.txt
{ echo out2; echo err2 >&2; } 2>/dev/null
echo hidden > /dev/null
cat nonexistent-file 2>/dev/null || echo "cat failed quietly"
{ echo a; echo b; } > grouped.txt
wc -l < grouped.txt
while read -r l; do echo "read: $l"; done < grouped.txt
cat < f.txt | head -n 1
echo "to err" 2>&1 >&2 | cat
x=$( { echo visible; echo invisible >&2; } 2>/dev/null )
echo "$x"
y=$( { echo o; echo e >&2; } 2>&1 )
echo "$y"
echo text &> amp.txt
cat amp.txt
: > empty.txt
[ -f empty.txt ] && [ ! -s empty.txt ] && echo "empty created"
printf 'l1\nl2\nl3\n' > lines.txt
mapfile -t arr < lines.txt
echo "${#arr[@]} ${arr[2]}"
for i in 1 2; do echo "loop $i"; done > loop.txt
cat loop.txt
if true; then echo "if output"; fi | tr a-z A-Z
echo "a b c" | { read p q r; echo "$r$q$p"; }
cat <<< "here" > hs.txt; cat hs.txt
f() { echo "fn out"; echo "fn err" >&2; }
f 2>/dev/null
f > fn.txt 2>&1; cat fn.txt
