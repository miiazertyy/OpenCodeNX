# Subshells, command substitution, pipelines.
x=1
( x=2; echo "in subshell $x" )
echo "after subshell $x"
y=$(x=3; echo $x)
echo "subst $y, x still $x"
echo a | read v
echo "pipeline read: [${v:-}]"
echo "status of false|true: $(false | true; echo $?)"
false | true
echo "PIPESTATUS: ${PIPESTATUS[*]}"
set -o pipefail
false | true
echo "pipefail: $?"
set +o pipefail
r=$( (exit 4) ; echo $? )
echo "subshell exit: $r"
(exit 5); echo "status $?"
z=$(exit 6); echo "subst status $?"
d=$(pwd)
(cd .. ; true)
[ "$(pwd)" = "$d" ] && echo "cwd kept"
out=$(echo one; echo two)
echo "$out" | wc -l
echo "$(echo "nested $(echo "deep")")"
n=$(printf 'trailing\n\n\n')
echo "[$n]"
cnt=0
printf '1\n2\n3\n' | while read l; do cnt=$((cnt+1)); done
echo "count after pipe loop: $cnt"
echo `echo backticks`
{ echo g1; echo g2; } | tr a-z A-Z
f() { echo "func out"; }
f | tr a-z A-Z
echo $(( $(echo 6) * 7 ))
