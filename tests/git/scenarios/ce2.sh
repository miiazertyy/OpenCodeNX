c() { n=$((n+1)); echo "$1" > "f$n"; git add -A; git commit -q -m "$1"; }
mkdir r; cd r; git init -q; n=0; c base; git checkout -q -b topic; echo T > f1; git commit -qam tt; c t2; git checkout -q master; echo M > f1; git commit -qam mm
git checkout -q topic; git rebase master 2>/dev/null; echo R > f1; git add f1; echo u > untr; GIT_EDITOR=cat git rebase --continue; echo rc=$?
echo "== tracking"; cd ..; git clone -q r r2; cd r2; echo z > z; git add z; GIT_EDITOR=cat git commit; echo rc=$?
echo "== cherry-pick conflict commit"; cd ../r; git checkout -q -b cp master~1; echo C > f1; git commit -qam cc; git cherry-pick master >/dev/null 2>&1; echo D > f1; git add f1; GIT_EDITOR=cat git commit; echo rc=$?
echo "== squash msg"; git checkout -q -b sq master; echo s > s1; git add s1; git commit -qm s1; git reset -q --soft HEAD~1; echo "Squashed stuff" > .git/SQUASH_MSG; GIT_EDITOR=cat git commit; echo rc=$?
echo "== reflog action"; echo w > w; git add w; GIT_REFLOG_ACTION="my thing" git commit -qm ww; git reflog -1
echo "== -F -e"; echo msg-from-file > ../m.txt; echo v > v; git add v; GIT_EDITOR=cat git commit -F ../m.txt -e; echo rc=$?
echo "== amend -F cleanup strip"; printf 'subj\n\n# comment\nbody\n' > ../m2.txt; GIT_EDITOR="sed -i 2d" git commit --amend -F ../m2.txt -e --cleanup=strip; git log -1 --format='[%B]'
