git init -q; n=0
c() { n=$((n+1)); local d="2026-12-01T10:$(printf %02d $n):00+0100"; echo "$n" > g$n; git add -A; GIT_COMMITTER_DATE=$d GIT_AUTHOR_DATE=$d git commit -q "$@"; }
c -m base; c -m "sübject" -m "bödy"; c -m two; c -m three --author="Other <o@x>"
git format-patch -1 --stdout --to=a@b --to=c@d --cc=e@f HEAD~2 | sed -n '1,/^$/p'
git format-patch -2 --stdout --no-stat | sed -n '/^Subject/,/^diff/p'
git format-patch -2 --stdout --no-signature | grep -n -B2 "^From [0-9a-f]"
git format-patch -1 --stdout --cover-letter | grep -n -B3 "^From [0-9a-f]"
git format-patch -2 --stdout --cover-letter --base=HEAD~3 | sed -n '/BLURB/,/^-- $/p'
git format-patch -1 --stdout --cover-letter | grep "^Subject"
git format-patch -2 --stdout --start-number=5 | grep "^Subject"
git format-patch -3 --stdout --thread=deep --in-reply-to="<r@x>" | grep -E "^(Message-ID|In-Reply-To|References|	)" | sed 's/\.[0-9]*\.git\./.T.git./'
git format-patch -1 --stdout --from="Third <t@x>" | sed -n '/^Subject/,/^---/p'
git format-patch -1 --stdout --from="Jöhn <j@x>" | sed -n '2,/^---/p'
git format-patch -1 --stdout --from=bad 2>&1 | head -2
git format-patch -1 --stdout --base=HEAD 2>&1 | head -2
git format-patch -1 --stdout --base=nope 2>&1 | head -2
git format-patch -1 --stdout nope 2>&1 | head -3
git format-patch -o out -2 --cover-letter -v3 -q; ls out
git format-patch --stdout HEAD~2..HEAD~1 | grep ^Subject
git format-patch --stdout ^HEAD~1 HEAD | grep ^Subject
git config format.subjectPrefix "PATCH foo"; git config format.signature "my sig"; git format-patch -1 --stdout | grep -E "^Subject|^my sig"
git config --unset format.subjectPrefix; git config format.numbered true; git format-patch -1 --stdout | grep ^Subject
git config format.coverLetter true; git format-patch -1 -o cv; ls cv
