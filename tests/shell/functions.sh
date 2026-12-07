# Functions, local variables, return codes, recursion.
greet() { echo "hello $1 ($#)"; }
greet world
greet "a b" c
function shout { echo "${1^^}"; }
shout quiet
x=global
f() { local x=local; g; echo "f: $x"; }
g() { echo "g sees $x"; x=changed; }
f
echo "after: $x"
ret() { return 3; }
ret; echo "status $?"
fact() { if (( $1 <= 1 )); then echo 1; else echo $(( $1 * $(fact $(( $1 - 1 ))) )); fi; }
fact 6
fib() { local n=$1; if (( n < 2 )); then echo $n; return; fi; echo $(( $(fib $((n-1))) + $(fib $((n-2))) )); }
fib 10
counter=0
inc() { counter=$((counter + 1)); }
inc; inc; inc
echo "counter $counter"
args() { for a; do echo "arg: $a"; done; }
args 1 "2 3"
outer() { inner() { echo "inner defined"; }; inner; }
outer
inner
name() { echo "${FUNCNAME[0]} called by ${FUNCNAME[1]}"; }
caller_fn() { name; }
caller_fn
loc() { local a b=2; a=1; echo "$a$b"; }
loc
echo "[${a-}${b-}]"
sum() { local t=0; for n in "$@"; do (( t += n )); done; echo $t; }
sum 1 2 3 4
rv=$(greet sub)
echo "captured: $rv"
early() { echo before; return 0; echo never; }
early
nested_ret() { for i in 1 2 3; do if [ $i = 2 ]; then return 7; fi; done; }
nested_ret; echo "nested $?"
