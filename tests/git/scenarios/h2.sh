git init -q --bare hub.git; mkdir up; cd up; git init -q; echo a > a; git add a; git commit -q -m one; git push -q ../hub.git master; cd ..
A=http://127.0.0.1:18765/auth/git
GIT_TERMINAL_PROMPT=0 git clone $A/hub.git c1; echo "rc=$?"
GIT_TERMINAL_PROMPT=0 git clone http://ada:wrong@127.0.0.1:18765/auth/git/hub.git c2; echo "rc=$?"
git clone -q http://ada:secret@127.0.0.1:18765/auth/git/hub.git c3; echo "rc=$?"; git -C c3 remote get-url origin
echo "http://ada:secret@127.0.0.1%3a18765" > ~/.git-credentials; git config --global credential.helper store
git clone $A/hub.git c4; echo "rc=$?"; git -C c4 log --oneline
GIT_TERMINAL_PROMPT=0 git clone http://bob@127.0.0.1:18765/auth/git/hub.git c5; echo "rc=$?"
