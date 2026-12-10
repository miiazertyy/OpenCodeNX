git init -q r; cd r
git commit -q --allow-empty -m "subj

body

Signed-off-by: Ada <a@x.org>
Reviewed-by: Bob <b@x.org>
  folded line
Not a trailer line
"
git commit -q --allow-empty -m "s2

Signed-off-by: Ada <a@x.org>
Helped-by: Cy
Reviewed-by: Bob <b@x.org>
  folded line"
git commit -q --allow-empty -m "s3

Fixes: #1
(cherry picked from commit abc)
random text"
git tag t1 HEAD~2; git tag t2 HEAD~1
F='git for-each-ref --format'
for a in trailers trailers:key=Signed-off-by trailers:key=reviewed-by: contents:trailers:key=reviewed-by,valueonly=yes trailers:only=no,unfold=yes trailers:only=no trailers:unfold trailers:valueonly trailers:separator=%x2C trailers:key_value_separator=%x3D trailers:key=Helped-by,only=no trailers:keyonly trailers:key=Signed-off-by,keyonly 'trailers:separator=X%x0aY' 'trailers:only=bogus' 'trailers:key=' ; do echo "== $a"; $F "[%($a)]"; echo rc=$?; done
git checkout -q --orphan new; $F '%(HEAD)%(refname)'; cd ..; git init -q e; cd e; git for-each-ref; echo rc=$?; $F '%(bogus)'; echo rc=$?; cd /; git for-each-ref; echo rc=$?
