c() { echo $1 > $1; git add $1; git commit -qm "$1"; }
git init -q up; cd up; c a; c b; cd ..; git clone -q up r; cd r; c c1; git tag v1.0; git tag -a -m "annotated tag
with body" v1.10; c c2; git tag -a -m "on tag" vtt v1.10 2>/dev/null; git checkout -q -b feat; c f1; git checkout -q master
git commit -q --allow-empty -m "subj line
continued

body para one
more body

Signed-off-by: Ada <a@x.org>
Reviewed-by: Bob <b@x.org>
  folded line"
git tag -m "tag with sig
-----BEGIN PGP SIGNATURE-----
abc
-----END PGP SIGNATURE-----" sigt
F='git for-each-ref --format'
$F '%(then)'; echo rc=$?; $F '%(else)'; echo rc=$?; $F '%(if)a%(then)b%(then)c%(end)'; echo rc=$?; $F '%(if)a%(else)b%(end)'; echo rc=$?
$F '%(if)a%(then)b%(else)c%(else)d%(end)'; echo rc=$?; $F '%(if)a%(end)'; echo rc=$?; $F '%(if)%(then)%(else)%(then)%(end)'; echo rc=$?
$F '%(objecttype:x)'; echo rc=$?; $F '%(HEAD:x)'; echo rc=$?; $F '%(body:x)'; echo rc=$?; $F '%(rest)'; echo rc=$?; $F '%(rest:x)'; echo rc=$?
$F '%(objectsize:x)'; echo rc=$?; $F '%(objectname:short=x)'; echo rc=$?; $F '%(objectname:short=2)' refs/heads/master; $F '%(objectname:x)'; echo rc=$?
$F '%(refname:lstrip=x)'; echo rc=$?; $F '%(refname:rstrip=x)'; echo rc=$?; $F '%(subject:x)'; echo rc=$?; $F '%(contents:x)'; echo rc=$?; $F '%(contents:lines=x)'; echo rc=$?
$F '%(raw:x)'; echo rc=$?; $F '%(upstream:x)'; echo rc=$?; $F '%(push:x)'; echo rc=$?; $F '%(color)'; echo rc=$?; $F '%(color:)'; echo rc=$?; $F '%(color:bogus)'; echo rc=$?
$F '%(align)'; echo rc=$?; $F '%(align:x)'; echo rc=$?; $F '%(align:position=x)'; echo rc=$?; $F '%(align:width=x)'; echo rc=$?; $F '%(align:left)'; echo rc=$?; $F '%(if:x)'; echo rc=$?
$F '%(then:x)'; echo rc=$?; $F '%(end:x)' refs/heads/master; echo rc=$?; $F '%(describe:x)'; echo rc=$?; $F '%(describe:abbrev=x)'; echo rc=$?; $F '%(trailers:x)'; echo rc=$?
$F '%(deltabase:x)'; echo rc=$?; $F '%(*bogus)'; echo rc=$?; $F '%(ahead-behind)'; echo rc=$?; $F '%(ahead-behind:nope)'; echo rc=$?; $F '%(signature)'; echo rc=$?
$F '%(flag)|%(*refname)|%(*symref)|%(author:foo)|%(authorname:mailmap)|%(authoremail:mailmap)|%(authordate:bogus)' refs/heads/sym refs/heads/master; echo rc=$?
$F '%(taggerdate:bogus)' refs/heads; echo rc=$?; $F '%(taggerdate:bogus)' refs/tags; echo rc=$?
$F '[%(subject)][%(body)][%(contents:body)][%(contents:signature)][%(contents:lines=3)][%(contents:size)][%(trailers)]' refs/heads/master refs/tags/sigt
$F '[%(trailers:only)][%(trailers:unfold)][%(trailers:key=Signed-off-by)][%(trailers:separator=%x2C)][%(trailers:key_value_separator=%x3D,unfold)][%(contents:trailers:only=no)]' refs/heads/master; $F '[%(trailers:key=reviewed-by,valueonly)]' refs/heads/master
$F '%(subject:sanitize)|%(describe)|%(describe:tags)|%(describe:abbrev=3,tags)|%(describe:match=v1.1*)' refs/heads/master refs/tags/v1.10
$F '%(deltabase)|%(raw:size)|%(*objectsize)|%(*raw:size)' refs/heads/master refs/remotes/origin/master refs/tags/vtt
$F '%(ahead-behind:v1.0)|%(ahead-behind:HEAD)' ; $F '%(push:remotename)|%(push:remoteref)|%(upstream:remotename)|%(upstream:remoteref)|%(worktreepath)' refs/heads
git checkout -q --detach; $F '%(HEAD)%(refname)' refs/heads; git checkout -q master
git for-each-ref --shell --python; echo rc=$?; git for-each-ref --count=-1; echo rc=$?; git for-each-ref --color=bad; echo rc=$?; git for-each-ref --merged; echo rc=$?
git for-each-ref --merged=nope; echo rc=$?; git for-each-ref --contains=nope; echo rc=$?; git for-each-ref --merged=HEAD^{tree}; echo rc=$?; git for-each-ref --contains=HEAD^{tree}; echo rc=$?; git for-each-ref --bogus; echo rc=$?; git for-each-ref -x; echo rc=$?
echo refs/heads | git for-each-ref --stdin --format='%(refname)'; echo x | git for-each-ref --stdin refs; echo rc=$?
git for-each-ref --points-at=v1.0 --format='%(refname)'; git for-each-ref --ignore-case 'REFS/HEADS/*' --format='%(refname)'; git for-each-ref 'refs/*/m*' 'refs/remotes/' --format='%(refname)'; git for-each-ref 'refs/**' --count=2 --format='%(refname)'
git -c color.ui=always for-each-ref --format='%(color:red)x' refs/heads/master; git for-each-ref --color --format='%(color:red)x%(color:blue)y' refs/heads/master | od -c | head -3; git for-each-ref --color=never --format='%(color:red)x' refs/heads/master
git for-each-ref --sort=-objecttype --format='%(objecttype) %(refname)'; git for-each-ref --sort=numparent --sort=objectsize --format='%(objectsize) %(refname)' refs/tags; git for-each-ref --sort=upstream:trackshort --format='%(upstream:trackshort) %(refname)' refs/heads
git for-each-ref --shell --format='%(if)%(refname)%(then)A %(refname)%(else)B%(end) %(align:30)it'"'"'s %(refname)%(end)' refs/heads/master; git for-each-ref --tcl --format='%(contents)' refs/heads/master; git for-each-ref --python --format='%(contents)' refs/tags/v1.10
git for-each-ref --omit-empty --format='%(if)%(upstream)%(then)%(refname)%(end)' refs/heads; echo ---; git for-each-ref --format='%(parent:short)|%(tree:short=5)|%(*objectname:short)|%(object:short)' refs/heads/master refs/tags/v1.10
