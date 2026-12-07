# Quoting, field splitting and positional parameters.
a="one  two   three"
echo $a
echo "$a"
printf '[%s]\n' $a
printf '[%s]\n' "$a"
set -- "x y" z "" w
echo "$#"
printf '<%s>\n' "$@"
printf '<%s>\n' $@
printf '<%s>\n' "$*"
IFS=:
printf '<%s>\n' "$*"
v="a:b::c"
printf '{%s}\n' $v
unset IFS
shift 2
echo "after shift: $# [$1]"
set --
printf '<%s>\n' "$@"
echo "none: [$*]"
echo 'single $a' "double \$a \"q\"" \$a
echo $'tab\there' $'nl\\n'
b=
echo "[${b}]" [$b] "${#b}"
x='*'
echo "$x"
echo "${x}y"
c="  lead and trail  "
printf '|%s|\n' $c
printf '|%s|\n' "$c"
echo "concat"${a}"end"
