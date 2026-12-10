git init -q r; cd r; mkdir -p d/e; echo hi > a; printf "bin\0x" > d/b; echo x > d/e/c; seq 1 300 > big
git add .; git add --chmod=+x d/e/c; git commit -qm m
h() { sha256sum | cut -c1-16; }
git archive HEAD | h; git archive --format=zip HEAD | h; git archive --format=tgz HEAD | h; git archive --format=tar.gz -9 HEAD | h
git archive --prefix=p/ HEAD d | h; git archive HEAD d/e | h; git archive --prefix=x// HEAD | h
git archive HEAD^{tree} > ../t.tar; tar tf ../t.tar
git archive -o ../o.zip HEAD; od -A n -t x1 -N 4 ../o.zip; git archive -o ../o.tgz HEAD; od -A n -t x1 -N 3 ../o.tgz
git archive -v HEAD > /dev/null; git archive -l
git archive --format=zip -0 HEAD | h; git archive --format=zip -9 HEAD | h
echo '$Format:%H %s$' > subst; echo 'subst export-subst' > .gitattributes; echo 'big export-ignore' >> .gitattributes; echo 'd/e export-ignore' >> .gitattributes; git add .; git commit -qm attrs
git archive HEAD | tar tf -; git archive HEAD subst | tar xOf - subst
git archive --add-virtual-file=v.txt:hello --prefix=q/ HEAD a | tar tvf -
long=dddddddddddddddddddddddddddddddddddddddddddddddddd/eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee; mkdir -p $long; echo l > $long/ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff; git add .; git commit -qm long
git archive HEAD | h; git archive --format=zip HEAD | h
git archive HEAD nope; echo rc=$?; git archive --format=x HEAD; echo rc=$?; git archive -7 HEAD; echo rc=$?; git archive nope; echo rc=$?
git archive --mtime=@1000000000 HEAD a | tar tvf -
git -c tar.umask=022 archive HEAD d | tar tvf -
