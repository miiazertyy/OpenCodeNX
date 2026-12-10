git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > f; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q -m "$1"; }
c one; c two; c three
cat > ed.sh <<'X'
echo "--- editor got $1:"; cat -A "$1"; echo "edited by editor" > "$1"
X
chmod +x ed.sh
export GIT_EDITOR="sh $PWD/ed.sh"
git notes add; echo rc=$?
git notes show
git notes edit; echo rc=$?
git notes show
git notes add; echo rc=$?
git notes append; echo rc=$?
git notes show
git notes add -c HEAD HEAD~1; echo rc=$?
git notes show HEAD~1
git notes add -f -m "from m" -m "two" -e 2>&1; echo rc=$?
B=$(git rev-parse HEAD:f)
git notes add $B; echo rc=$?
git tag -a -m "tag msg" t1
git notes add t1; echo rc=$?
git notes list
cat > ed2.sh <<'X'
printf '\n\n# only comments\n' > "$1"
X
GIT_EDITOR="sh $PWD/ed2.sh" git notes edit; echo rc=$?
git notes list
GIT_EDITOR=false git notes edit HEAD~1; echo rc=$?
git notes list
