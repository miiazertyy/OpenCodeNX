# Parameter expansion.
s="hello world foo"
echo "${#s} ${s:6} ${s:6:5} ${s: -3} ${s:(-3):2}"
echo "${s#* } | ${s##* } | ${s% *} | ${s%% *}"
echo "${s/o/0} | ${s//o/0} | ${s/#hello/HI} | ${s/%foo/FOO} | ${s//o}"
echo "${s^} ${s^^} ${s,,}"
U="MiXeD"
echo "${U,} ${U,,} ${U^^}"
unset n
echo "${n:-def} ${n-unset} [${n:+alt}]"
n=""
echo "${n:-def} [${n-unset}] [${n:+alt}] [${n+set}]"
n="val"
echo "${n:-def} ${n:+alt}"
echo "${m:=assigned} $m"
path="/usr/local/lib/libfoo.so.1"
echo "${path##*/} ${path%/*} ${path%%.*} ${path#*.}"
file="archive.tar.gz"
echo "${file%.gz} ${file%%.*} ${file#*.}"
ref=s
echo "${!ref}"
num=42
echo "${#num}"
words="a-b-c"
echo "${words//-/ }"
echo "${s/world/"big world"}"
pre_one=1 pre_two=2
echo ${!pre_*}
echo "${s:0:1}${s:1}"
q="it's"
echo "${q@Q}"
echo "${s/o/[&]}"
# The word of an unquoted ${v-word} or ${v+word} keeps its quotes.
f() { printf "[%s]" ${2:+-m "$2"} ${2:+"a b" c} ${y:-"u v"} ${y:-""} ${y:-'a b'}; echo; }
f 1 "two words"
set -- "1 2" 3
printf "[%s]" ${y:-"$@"} ${y:-a  b} ${y:-${w:-"k l"} m}; echo
IFS=:; printf "[%s]" ${y:-a b} ${y:-a:b} ${y:-"a:b"c:d}; echo; IFS=" "
