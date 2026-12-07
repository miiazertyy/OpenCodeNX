# if, case, loops, break/continue.
for i in 1 2 3 4 5; do
  if [ $i -eq 2 ]; then continue; fi
  if [ $i -eq 5 ]; then break; fi
  echo "i=$i"
done
for ((j = 0; j < 3; j++)); do echo "j=$j"; done
k=0
while (( k < 3 )); do k=$((k+1)); done; echo "k=$k"
until [ $k -le 0 ]; do k=$((k-1)); done; echo "k=$k"
for x in a b; do for y in 1 2 3; do
  [ $y = 2 ] && continue 2
  echo "$x$y"
done; done
for x in a b; do for y in 1 2; do [ $x = b ] && break 2; echo "$x$y"; done; done
classify() {
  case "$1" in
    [0-9]*) echo "$1: number";;
    *.txt|*.md) echo "$1: text";;
    "quoted *") echo "$1: literal";;
    a) echo "a then";&
    b) echo "b (fell through)";;
    c) echo "c";;&
    c*) echo "c again";;
    *) echo "$1: other";;
  esac
}
for w in 42 notes.md "quoted *" a b c cat zz; do classify "$w"; done
case x in (x) echo paren;; esac
if false; then echo no; elif true; then echo elif; else echo else; fi
if ! false; then echo negated; fi
n=0
while read -r line; do n=$((n+1)); echo "line: $line"; done <<'END'
first
second line
third
END
echo "n=$n"
for f in; do echo never; done
echo done-empty
i=0
while true; do i=$((i+1)); [ $i -ge 3 ] && break; done; echo "i=$i"
for i in $(seq 1 3); do printf "%s " $i; done; echo
{ echo grouped; echo out; }
x=1; [[ $x == 1 ]] && echo yes || echo no
[[ $x == 2 ]] && echo yes || echo no
