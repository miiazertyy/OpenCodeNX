git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; printf "line1\nline$n\n" > f; echo "$n" > g$n; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1" ${2:+-m "$2"}; }
c "first commit"; c "second: with body" "This is the body.
More body."; c "third [tag] subject that is quite a bit longer than usual to test wrapping of long subjects"
git format-patch -2 --stdout
git format-patch -1 -s --stdout | sed -n 1,12p
git format-patch -1 -k --stdout | sed -n 1,6p
git format-patch -1 -N --stdout | sed -n 4p
git format-patch -2 -n --stdout | grep Subject
git format-patch --root HEAD~1 -o out; ls out
git format-patch -3 --cover-letter -o cl; ls cl; sed -n 1,30p cl/0000-cover-letter.patch
git format-patch -1 --numbered-files -o nf; ls nf
git format-patch -1 --subject-prefix=RFC --stdout | grep Subject
git format-patch -1 -v2 --stdout | grep Subject
git format-patch -1 --no-stat --stdout | sed -n '/^---/,/^diff/p'
git format-patch -1 --signature=sig --stdout | tail -3
git format-patch -1 --no-signature --stdout | tail -3
git format-patch -1 --zero-commit --stdout | head -1
git format-patch -1 --from="Other <o@x>" --stdout | sed -n 1,8p
git format-patch -1 --add-header="X-Foo: bar" --stdout | sed -n 1,6p
git format-patch -1 --to=a@b --cc=c@d --stdout | sed -n 1,8p
git format-patch HEAD~1..HEAD --stdout | head -1
git format-patch -1 --base=HEAD~1 --stdout | tail -5
git format-patch -1 --rfc --stdout | grep Subject
