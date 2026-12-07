# Arithmetic.
echo $(( 1 + 2 * 3 )) $(( (1 + 2) * 3 )) $(( 7 / 2 )) $(( 7 % 3 )) $(( -7 / 2 )) $(( 2 ** 10 ))
echo $(( 0x10 )) $(( 010 )) $(( 2#1010 )) $(( 36#z ))
echo $(( 5 > 3 )) $(( 5 < 3 )) $(( 5 == 5 && 0 )) $(( 0 || 3 )) $(( !5 )) $(( ~0 ))
echo $(( 6 & 3 )) $(( 6 | 3 )) $(( 6 ^ 3 )) $(( 1 << 4 )) $(( 256 >> 2 ))
x=5
echo $(( x++ )) $x $(( ++x )) $x $(( x-- )) $(( --x ))
(( x += 10 )); echo $x
(( x *= 2, x -= 4 )); echo $x
echo $(( x > 20 ? 1 : 0 )) $(( x < 20 ? 100 : 200 ))
y=3
echo $(( x / y )) $(( x % y ))
let z=x+y; echo $z
let "z *= 2"; echo $z
(( 0 )); echo "status $?"
(( 5 )); echo "status $?"
n=10; while (( n > 0 )); do (( n -= 3 )); done; echo $n
i=0; (( i++ )); echo "post status $? i=$i"
a=b; b=7; echo $(( a + 1 ))
echo $(( 1, 2, 3 ))
echo $((   4 *  ( 2 + 1 )   ))
unset u; echo $(( u + 1 ))
declare -i iv=5
iv+=3; echo $iv
iv="2*4"; echo $iv
echo $(( 9223372036854775807 + 1 < 0 ))
echo $[ 2 + 3 ] 2>/dev/null || true
echo $(( 10 / 3 * 3 ))
echo $(( -2 ** 2 ))
