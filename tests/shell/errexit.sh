# set -e, traps and set -u.
trap 'echo "exit trap ($?)"' EXIT
set -e
false || echo "or-list saved"
if false; then echo no; fi
! false
false && echo no
{ false && true; }
x=$(false || echo fallback)
echo "x=$x"
f() { false; echo "f continues in condition"; }
f || true
set +e
false
echo "after set +e"
set -u
echo "${undefined_var:-default under -u}"
count=0
trap 'count=$((count+1))' ERR
false
false
echo "err trap ran $count times"
trap - ERR
set -e
echo "last line"
false
echo "never printed"
