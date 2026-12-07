# Process substitution, namerefs, extglob, exec fds, select, more expansions.
while read -r l; do echo "ps: $l"; done < <(printf 'a\nb\n')
cat <(echo procsub)
declare -A m=([one]=1 [two]=2)
m[three]=3
for k in $(printf '%s\n' "${!m[@]}" | sort); do echo "$k=${m[$k]}"; done
echo "${#m[@]}"
f() { local -n ref=$1; ref=changed; }
v=orig; f v; echo $v
set -- a "b c" d
echo $#; for a in "$@"; do echo "[$a]"; done; for a in $*; do echo "<$a>"; done
echo "$*"; IFS=:; echo "$*"; unset IFS
g() { echo "${FUNCNAME[0]} from ${FUNCNAME[1]:-main}"; }
h() { g; }
h
echo "line $LINENO"
exec 3> fd3.txt
echo "to fd3" >&3
exec 3>&-
cat fd3.txt
shopt -s extglob
case foo.tar.gz in *.@(gz|xz)) echo extglob-case;; esac
x=abc; echo ${x@Q} ${x^^} ${x:1:1} ${x: -1}
arr=(z y x); echo "${arr[@]: -2}"; echo "${!arr[@]}"
str="a-b-c"; echo "${str//-/+}" "${str#*-}" "${str%-*}"
n=0; until [ $n -ge 3 ]; do n=$((n+1)); done; echo $n
for ((i=0;i<3;i++)); do printf '%d' $i; done; echo
select x in a b; do break; done </dev/null
echo "done select"
read -d '' -r multi <<'EOF'
line1
line2
EOF
echo "$multi"
echo $(( 2**10 )) $(( 7 % 3 )) $(( -7 / 2 )) $(( 1 << 4 )) $(( 0x1F )) $(( 010 ))
let "y = 5 * 3"; echo $y
echo ${undefined:-$(echo computed)}
: ${defaulted:=set_now}; echo $defaulted
a=(1 2 3); a+=(4); echo ${a[@]} ${#a[@]}
unset 'a[1]'; echo ${a[@]} ${!a[@]}
printf '%s\n' "${a[@]/#/x}"
echo $((${#str} + 1))
[[ -v defaulted ]] && echo isset
[[ abc == a?c ]] && echo qmark
cd /; echo $PWD; cd - >/dev/null; echo back
type cd | head -1
echo $'tab\there'
