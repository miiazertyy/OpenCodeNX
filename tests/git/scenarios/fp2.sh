git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; printf "line1\nline$n\n" > f; echo "$n" > g$n; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q "$@"; }
c -m base; c -m "two
lines of subject

and a body"; c -m "Ünïcödé subject é" --author="Jöhn Dœ <j@x>"; c -m "dots" --author="A. B. Name <ab@x>"
printf '\000\001\002' > bin; git add bin; git commit -q -m "binary file"
git format-patch -4 --cover-letter --stdout | sed -n '1,/^-- $/p'
git format-patch -3 -v2 -o v; ls v
git format-patch -2 --start-number=7 --suffix=.txt; ls *.txt
git format-patch -3 --stdout | grep -A3 "^From:"
git format-patch -1 --stdout HEAD~1 | sed -n 1,12p
git format-patch -1 --stdout
git format-patch -1 --stdout -q HEAD~3 | sed -n 4,9p
git format-patch -2 -q; ls 0*.patch
git format-patch --cover-letter -2 --cover-from-description=subject --stdout | sed -n 4p
git checkout -q -b side HEAD~2; echo z > z; git add z; GIT_COMMITTER_DATE="2026-12-01T11:00:00+0100" git commit -q -m side; git checkout -q master
GIT_COMMITTER_DATE="2026-12-01T11:01:00+0100" git merge -q --no-edit side
git format-patch -3 --stdout | grep "^Subject"
git format-patch --stdout -1 --in-reply-to="<abc@x>" | sed -n 1,8p
git format-patch -1 --no-binary --stdout HEAD~1 | tail -6
git format-patch HEAD~2 | head
git format-patch 2>&1 | head -3
git format-patch --stdout --signoff --signature-file=/dev/null -1 HEAD~1 | tail -4
git format-patch -1 -o "out dir" HEAD~1; ls "out dir"
