# printf formats.
printf '%s|%5s|%-5s|%.2s\n' abc abc abc abc
printf '%d %i %05d %-4d| %+d %x %X %o %#x\n' 42 -7 42 3 5 255 255 8 255
printf '%.3f %8.2f %e %g\n' 3.14159 2.5 12345.678 0.0001
printf '%c%c\n' hello world
printf '%%literal\n'
printf '%s\n' one two three
printf '%s=%s\n' a 1 b 2 c
printf 'tab\there\nnewline \x41 \101 é\n'
printf '%b\n' 'escapes\tin %b\n'
printf '%q\n' "a b" "it's" plain
printf -v var '%03d' 7; echo "var=$var"
printf '%*d|%-*s|\n' 5 42 4 ab
printf '%d\n' "'A"
printf 'no newline'; echo
printf '%s\n'
printf '[%s]\n' ""
