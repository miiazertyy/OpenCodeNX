# eval, source, declare, readonly, command lookup, read.
cmd='echo evaluated $((1+1))'
eval "$cmd"
eval 'x=from_eval'; echo $x
cat > lib.sh <<'END'
lib_var=loaded
lib_fn() { echo "lib fn: $1"; }
END
source ./lib.sh
echo $lib_var; lib_fn hi
. ./lib.sh
readonly RO=1
( RO=2 ) 2>/dev/null || echo "readonly kept"
echo $RO
declare -i num=3+4; echo $num
declare -l lower=MIXED; echo $lower
declare -u upper=mixed; echo $upper
declare x2="has \"quotes\""
declare -p x2
arr=(a "b c")
declare -p arr
command -v echo >/dev/null && echo "echo exists"
command -v no_such_cmd_here >/dev/null || echo "missing cmd"
type -t lib_fn; type -t echo; type -t if
IFS=, read -r a b c <<< "1,2,3"
echo "$a-$b-$c"
read -r line <<< '  spaced   value  '
echo "[$line]"
read -r -n 3 three <<< "abcdef"
echo "$three"
echo "word1 word2" | { read -r w1 w2; echo "$w2 $w1"; }
unset x
echo "unset: [${x-gone}]"
f() { echo f; }; unset -f f; type f >/dev/null 2>&1 || echo "f removed"
v=abc; export v; bash -c 'echo "child sees $v"'
bash -c 'exit 3'; echo "bash -c status $?"
echo "$(basename /a/b/c.txt) $(dirname /a/b/c.txt)"
s="a,b;c"
IFS=',;' read -ra p <<< "$s"; echo "${#p[@]}"
true; echo "true $?"; false; echo "false $?"
echo "$(( RANDOM >= 0 ))"
