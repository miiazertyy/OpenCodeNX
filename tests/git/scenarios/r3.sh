mkdir solo && cd solo && git init -q && echo x > x && git add x && git commit -q -m x
git fetch; echo "rc=$?"; git pull; echo "rc=$?"; git push; echo "rc=$?"; git ls-remote; echo "rc=$?"; cd ..
git init -q --bare hub.git; git clone -q hub.git w; cd w; echo 1 > f; git add f; git commit -q -m one; git push -q origin master
git checkout -q -b feat; git commit -q --allow-empty -m feat; git push; echo "rc=$?"
git -c push.default=current push; echo "rc=$?"; git branch -vv
git -c push.default=nothing push; echo "rc=$?"
git -c push.default=matching push; echo "rc=$?"
git branch --set-upstream-to=origin/master; git push; echo "rc=$?"; git -c push.default=upstream push; echo "rc=$?"
git -c push.autoSetupRemote=true checkout -q -b auto; git -c push.autoSetupRemote=true push; echo "rc=$?"; git branch -vv
git checkout -q master; git commit -q --allow-empty -m two; git push --dry-run; git push --porcelain; echo "rc=$?"
git push --porcelain origin master; git push -v; git push -q; echo "rc=$?"
git tag -a v1 -m v1; git commit -q --allow-empty -m three; git push --follow-tags; git ls-remote --tags origin
git push --force-with-lease; echo "rc=$?"
cd ..; git clone -q hub.git w2; cd w2; git commit -q --allow-empty -m w2; git push -q; cd ../w
git commit -q --allow-empty -m w; git push --force-with-lease; echo "rc=$?"; git push; echo "rc=$?"
git fetch --dry-run; git fetch --dry-run -v; git push --force-with-lease=master:origin/master origin master; echo "rc=$?"
git push origin :nope; echo "rc=$?"; git push origin -d auto feat; git branch -r; git remote prune origin; git remote prune -n origin
cd ..; git clone --mirror hub.git m.git; git -C m.git config --get remote.origin.mirror; git -C m.git config --get remote.origin.fetch; git -C m.git branch
git clone --single-branch -b feat hub.git sb; git -C sb branch -a; git -C sb config --get-all remote.origin.fetch
git clone -n hub.git nc; ls nc; git -C nc status --short | head -3
mkdir emp; git clone -q hub.git emp; ls emp; git clone -q hub.git/ ; ls -d hub; git clone -q file://$PWD/hub.git/ fu; git -C fu remote get-url origin
git init -q nb; cd nb; echo a > a; git add a; git commit -q -m a; cd ..; git clone -q nb nbc; cd nbc; git commit -q --allow-empty -m up; git push; echo "rc=$?"
git push origin master:other; cd ../nb; git -c receive.denyCurrentBranch=ignore status -s; git config receive.denyCurrentBranch warn; cd ../nbc; git push; echo "rc=$?"
cd ../nb; git config receive.denyCurrentBranch refuse; cd ../nbc; git commit -q --allow-empty -m up2; git push; echo "rc=$?"; git push origin :master; echo "rc=$?"
git remote set-head origin -a; git remote set-head origin other; git symbolic-ref refs/remotes/origin/HEAD; git remote set-head origin -d; git remote show origin; git ls-remote --get-url; git ls-remote --get-url nope
git remote set-branches origin master; git config --get-all remote.origin.fetch; git remote set-branches --add origin other; git config --get-all remote.origin.fetch
git fetch --prune-tags origin; echo "rc=$?"; git remote update; echo "rc=$?"; git fetch --all; echo "rc=$?"
