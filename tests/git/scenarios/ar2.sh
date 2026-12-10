git archive HEAD; echo rc=$?
git init -q r; cd r; mkdir -p d/e; echo hi > a; echo x > d/e/c; printf 'a\r\nb\n' > crlf.txt
git add .; git commit -qm m
h() { sha256sum | cut -c1-16; }
git archive HEAD:d | tar tvf -; git archive HEAD:d e | tar tf -
git archive --format=tar -o ../x.zip HEAD; od -A n -t x1 -N 4 ../x.zip
git archive -o ../x.foo HEAD; od -A n -t x1 -N 4 ../x.foo
echo extra > ../extra.txt; git archive --add-file=../extra.txt --prefix=z/ HEAD a | tar tf -
git archive --remote=foo HEAD; echo rc=$?
git archive -h | head -3; echo rc=$?
git archive; echo rc=$?
echo 'crlf.txt eol=crlf' > .gitattributes; echo '*.txt text' >> .gitattributes; git add .gitattributes; git commit -qm a
git archive HEAD crlf.txt | tar xOf - crlf.txt | od -c | head -3
echo 'a export-ignore' > .gitattributes; git archive HEAD | tar tf -; git archive --worktree-attributes HEAD | tar tf -
git archive --format=zip HEAD a > ../a.zip; unzip -Z ../a.zip 2>&1 | tail -2
git archive --prefix=pre HEAD a | tar tf -
git archive HEAD a d | tar tf -; git archive HEAD 'd/*' | tar tf -
git archive HEAD -- a | tar tf -
git archive -v --prefix=v/ HEAD d >/dev/null
git archive --format=tar HEAD~5; echo rc=$?
