c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
mkdir r; cd r; git init -q; n=0
echo a > a; git add a; GIT_EDITOR=cat git commit; echo rc=$?
GIT_EDITOR="sed -i 1s/^/first/" git commit; echo rc=$?; git log --oneline
echo b > b; git add b; echo c > a; GIT_EDITOR=cat git commit --amend; echo rc=$?
echo "== empty msg"; echo x > x; git add x; GIT_EDITOR="sed -i 1d" git commit; echo rc=$?
echo "== edit -m"; GIT_EDITOR=cat git commit -e -m hello; echo rc=$?
echo "== author differs"; echo y > y; git add y; GIT_EDITOR=cat git commit --author="Bob <bob@x>"; echo rc=$?
echo "== merge"; git checkout -q -b side; echo s > a; git commit -qam s; git checkout -q master; echo m > a; git commit -qam m; git merge side >/dev/null; echo X > a; git add a; GIT_EDITOR=cat git commit; echo rc=$?
echo "== merge clean"; git checkout -q -b s2; echo q > q; git add q; git commit -qm q; git checkout -q master; echo w > w; git add w; git commit -qm w; GIT_EDITOR=cat git merge s2; echo rc=$?; git log -1 --format=%B
echo "== no-edit merge editor fail"; git checkout -q -b s3; echo e > e; git add e; git commit -qm e; git checkout -q master; echo r > r; git add r; git commit -qm r; GIT_EDITOR=false git merge s3; echo rc=$?
echo "== -c"; echo z > z; git add z; GIT_EDITOR=cat git commit -c HEAD~1; echo rc=$?
echo "== verbose"; echo zz > z; git add z; GIT_EDITOR=cat git commit -v 2>&1 | head -30
echo "== template"; echo tpl > ../tpl; echo zzz > z; git add z; GIT_EDITOR=cat git commit -t ../tpl; echo rc=$?
echo "== cleanup"; git log -2 --format='[%B]'
