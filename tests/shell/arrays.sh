# Indexed and associative arrays.
a=(zero one "two words" three)
echo "${#a[@]} ${a[0]} ${a[2]} ${a[-1]}"
for x in "${a[@]}"; do echo "[$x]"; done
printf '<%s>\n' ${a[@]}
echo "${a[*]}"
a+=(four)
a[10]=ten
echo "${#a[@]} ${!a[@]}"
echo "${a[@]:1:2}"
unset 'a[1]'
echo "${!a[@]}"
b=("${a[@]}")
echo "${#b[@]} ${b[1]}"
declare -A m
m[apple]=red
m[banana]=yellow
m["kiwi fruit"]=green
echo "${m[apple]} ${m[kiwi fruit]} ${#m[@]}"
for k in "${!m[@]}"; do echo "$k=${m[$k]}"; done | sort
declare -A n=([x]=1 [y]=2)
echo "${n[x]}${n[y]}"
c=()
echo "empty: ${#c[@]}"
c[5]=five
echo "${c[5]} ${#c[@]}"
i=2
d=(a b c d)
echo "${d[i]} ${d[$i]} ${d[i+1]}"
d[i]=C
echo "${d[@]}"
read -ra parts <<< "p1 p2 p3"
echo "${#parts[@]} ${parts[1]}"
IFS=, read -ra csv <<< "x,y,,z"
echo "${#csv[@]}"
printf '%s|' "${csv[@]}"; echo
s="${d[*]}"
echo "$s"
e=(1 2 3)
echo $(( e[0] + e[1] * e[2] ))
declare -a f=(q r)
echo "${f[1]}"
echo "${a[@]/e/E}"
