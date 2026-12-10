git init -q r; cd r; mkdir -p d/e; echo hi > a; printf "bin\0x" > d/b; echo x > d/e/c; seq 1 300 > big
git add .; git add --chmod=+x d/e/c; git ls-files -s d/e/c; git commit -qm m
h() { sha256sum | cut -c1-16; }
git archive HEAD | h; git archive --format=zip HEAD | h; git archive --format=tgz HEAD | h; git archive --format=zip -9 HEAD | h
git archive --prefix=p/ HEAD d | tar tvf -; git archive HEAD^{tree} | tar tf -
git archive -o ../o.zip HEAD; unzip -Z ../o.zip
echo '$Format:%H %s$' > subst; printf 'subst export-subst\nbig export-ignore\n' > .gitattributes; git add .; git commit -qm attrs
git archive HEAD | tar tf -; git archive HEAD subst | tar xOf - subst
git archive --add-virtual-file=v.txt:hello --prefix=q/ HEAD a | tar tvf -
git archive HEAD nope; echo rc=$?; git archive --format=x HEAD; echo rc=$?; git archive -7 HEAD; echo rc=$?
git -c tar.umask=022 archive --mtime=@1000000000 HEAD d | tar tvf -
