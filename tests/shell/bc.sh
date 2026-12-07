# bc: numbers and scale, bases, functions and arrays, control flow, the -l
# math library, line wrapping, syntax and runtime errors, -w, -s and -c,
# files and read(). Messages go to stdout so they are compared too.
exec 2>&1
printf '1+2\n2^100\nscale=10\n1/3\nsqrt(2)\n-7%%3\n.5\n-.5\n0.000\n(-0.1)^3\n' | bc
printf '100000000000000000000000000000000000000000000000000000000000000000000000000000000000000*99\n' | bc
printf 'obase=16\n255.5\n-10.25\nobase=100\n123456.789\nobase=2\n.1\nobase=17\n1234567\n-3.5\n' | bc
printf 'ibase=16\nA+1\nFF\nibase=A\n10\n' | bc
printf 'define f(x){ return x*2 }\nf(3)\ndefine void g(){ print "hi\\n" }\ng()\nx=g()\na[3]=5;a[3]\na[-1]=2\n"str\n"\nprint 1,2,"\\n"\nlimits\n' | bc
printf '1+2' | bc; echo rc=$?
printf '1 +; 2\n3\n' | bc
printf '1/0\n2;1/0;3\n4\n' | bc
printf 'scale=3\n2^-2\n(-2)^3\n2^0.5\n0^-1\n' | bc
printf '1; quit\n' | bc; echo rc=$?
printf '1+\n' | bc
printf 'define f(x) {return x}\nf(a[])\ndefine g(b[]) {return 1}\ng(5)\n' | bc
printf 's(1)\nc(1)\na(1)\nl(2)\ne(1)\nj(2,3)\nscale=50\n4*a(1)\ne(10)\nl(0)\ns(-2.5)\nscale=5\nj(-3,1.5)\n' | bc -l
printf 'scale=100\nsqrt(2)\n2^500\n1/7\n' | bc
printf 'scale=100\nsqrt(2)\n' | BC_LINE_LENGTH=0 bc
printf 'scale=100\nsqrt(2)\n' | BC_LINE_LENGTH=20 bc
printf 'scale=100\nsqrt(2)\n' | BC_LINE_LENGTH=2 bc
printf 'define fact(n) {\n  if (n <= 1) return (1);\n  return (n * fact(n-1));\n}\nfact(30)\nfor (i = 0; i < 5; i++) { i^2 }\nx = 10; while (x > 0) { x -= 3; print x, " " }; print "\\n"\n' | bc
printf 'define f(a[], n) { auto i, s; for (i=0;i<n;i++) s += a[i]; return (s) }\nfor (i=0;i<10;i++) v[i] = i*i\nf(v[], 10)\ndefine g(*a[]) { a[0] = 99 }\ng(v[])\nv[0]\ndefine h(a[]) { a[1] = 77 }\nh(v[])\nv[1]\n' | bc
printf 'a = 5; b = a++ + ++a; a; b\nc = 3; c *= 4; c ^= 2; c /= 7; c\nscale=4; c %%= 5; c\n!0; !5; 1 && 0; 0 || 2; (1 < 2) + (2 <= 2) + (3 > 1) + (1 >= 2) + (1 == 1) + (1 != 1)\n' | bc
printf 'x = 1.5\nlength(x); scale(x); length(0.0012); length(100)\nlast\n.\n' | bc
printf 'if (1) { 2 \n 3 +\n 4 }\n5\n' | bc
printf 'x = (1 + \n2)\n7\n' | bc
printf '1 $ 2\n3\n@\n4\n' | bc
printf 'a\r\n' | bc
printf 'break\ncontinue\nreturn 5\n' | bc
printf 'define f(x,x) { auto y,y; return 1 }\nf(1,1)\n' | bc
printf 'define f(x) { auto x; return 1 }\n' | bc
printf 'define void v() { return (1) }\n' | bc
printf '/* comment\nspans */ 5\n# hash comment\n6 # trailing\n/* unterminated\n' | bc
printf '"unterminated\n7\n' | bc
printf 'ibase=1\nibase=40\nobase=1\nscale=-1\nibase=-3\n' | bc
printf 'obase=3;-5;obase=37;100;obase=10\nibase=16;1A;ibase=A\n' | bc
printf 'x=5;x--;x;--x;ibase--;ibase;obase++;obase\n' | bc
printf 'sqrt(-1)\n3%%0\n' | bc
printf 'z = 2 ^ 99999999999999999999\n' | bc
printf 'print 1.5, "\\a\\b\\f\\q\\r\\t\\\\\\z", "\\n"\n' | bc | od -c | head -3
printf 'foo(1)\n' | bc
printf 'for (;;) { i++; if (i > 3) break }; i\nfor (i=0;;i++) { if (i == 2) continue; if (i > 4) break; i }\n' | bc
printf 'define f() {\n return (1)\n}\nf()\ndefine f() { return (2) }\nf()\n' | bc
prog='define foo(abc, d[]) { auto qq; print "x"; if (abc) return 1 else return (2); for (;;) break; while (0) continue }
foo(1, e[]); last; .; read; 3 && 4 || !5; a[1 < 2]; x = (1 == 2); ibase = 17
# comment
'
printf '%s\n' "$prog" | bc -w
printf '%s\n' "$prog" | bc -s
printf '%s\n' "$prog" | POSIXLY_CORRECT=1 bc
printf 'x=1\ndefine f(a,b[]) { auto c; return (a+c) }\nf(2,y[])\nif (x) 5 else 6\nwhile (x < 3) x++\n"s"\nprint x\n' | bc -c
printf 'scale=3\n1/3\n' > p.bc
printf '4/3\nquit\n' > q.bc
bc p.bc q.bc; echo rc=$?
bc p.bc missing.bc q.bc; echo rc=$?
mkdir d; bc d; echo rc=$?
printf 'x = read(); x * 2\ny = read(); y + 1\nhalt\n' > r.bc
printf '21\n-0.5\n' | bc r.bc
printf '1 2 3\n' | bc r.bc
bc -q -l p.bc </dev/null
bc --quiet --mathlib --standard p.bc </dev/null
bc -h; echo rc=$?
bc -x; echo rc=$?
bc --bogus; echo rc=$?
bc --help=3; echo rc=$?
printf '1\n' | BC_ENV_ARGS='-q   -l' bc
printf 'print 1, 2\n' | bc -- 
printf 'scale(1.250)\nlength(1.250)\n' | bc -l
