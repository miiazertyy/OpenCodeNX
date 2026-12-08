# [[ ]], test and [.
s=hello
[[ $s == h* ]] && echo glob-match
[[ $s == "h*" ]] || echo quoted-no-glob
[[ $s != x* ]] && echo not-match
[[ -n $s && -z "" ]] && echo n-z
[[ $s < world ]] && echo less
[[ 10 -gt 9 ]] && echo numeric
[[ 1+1 -eq 2 ]] && echo arith-operands
v="version 1.2.3"
if [[ $v =~ ([0-9]+)\.([0-9]+)\.([0-9]+) ]]; then
  echo "major=${BASH_REMATCH[1]} minor=${BASH_REMATCH[2]} all=${BASH_REMATCH[0]}"
fi
re='^[a-z]+$'
[[ abc =~ $re ]] && echo var-regex
[[ abc1 =~ $re ]] || echo var-regex-no
[[ ! -e /nonexistent/file ]] && echo not-exists
touch afile
mkdir adir
[[ -f afile && -d adir && ! -f adir ]] && echo files
[ -e afile ] && echo test-e
[ -s afile ] || echo test-empty
echo data > afile
[ -s afile ] && echo test-nonempty
[ "$s" = hello ] && echo test-eq
[ 3 -lt 5 -a 5 -lt 7 ] && echo test-and
[ 3 -gt 5 -o 1 -eq 1 ] && echo test-or
[ ! -d afile ] && echo test-not
test -z "" && echo test-z
[ "(" = "(" ] && echo parens-literal
[[ ( $s == hello || $s == x ) && 1 -eq 1 ]] && echo grouped
x=
[[ $x ]] || echo empty-false
[[ -v s ]] && echo var-set
[[ -v nope ]] || echo var-unset
a=(1 2)
[[ -v a[1] ]] && echo elem-set
[[ abc == a?c ]] && echo question
[[ b == [abc] ]] && echo bracket
[[ x == [!abc] ]] && echo neg-bracket
[[ 5 == [[:digit:]] ]] && echo class
# =~ is POSIX ERE as glibc's regcomp reads it: leftmost-longest, a bad pattern is status 2.
[[ abc =~ x ]]; echo "no-match st=$? n=${#BASH_REMATCH[@]}"
[[ abc =~ (x)?b ]]; echo "unset-group [${BASH_REMATCH[0]}] [${BASH_REMATCH[1]}]"
[[ xyyy =~ (y|yy)+ ]]; echo "longest ${BASH_REMATCH[0]}"
bad='('; [[ a =~ $bad ]]; echo "bad st=$?"
star='*a'; [[ a =~ $star ]]; echo "star st=$?"
rp='a)'; [[ 'a)' =~ $rp ]] && echo "lone-paren ${BASH_REMATCH[0]}"
[[ ab =~ \w\b ]] || echo quoted-letters-literal
w='\w+'; [[ "ab cd" =~ $w ]] && echo "gnu-ops ${BASH_REMATCH[0]}"
shopt -s nocasematch; [[ ABC =~ b ]] && echo nocase; shopt -u nocasematch
