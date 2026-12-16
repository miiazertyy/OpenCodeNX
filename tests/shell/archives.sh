# Compressors, tar, zip and unzip next to the real ones (gzip, bzip2, xz, GNU tar,
# Info-ZIP): the same output, messages included.
exec 2>&1
mkdir gz && cd gz
printf 'hello world\nhello world\nhello world\n' > a.txt
cp a.txt b.txt
gzip -k a.txt; echo "k=$?"; ls a.txt*
zcat a.txt.gz
gzip -t a.txt.gz; echo "t=$?"
gzip -tv a.txt.gz
gzip a.txt; echo "again=$?"
rm a.txt; gunzip a.txt.gz; ls a.txt*; cat a.txt
gzip -c a.txt b.txt | gunzip | wc -l
echo xx > c.gz; gunzip c.gz; echo "bad=$?"
gzip nosuch; echo "missing=$?"
mkdir d; gzip d; echo "dir=$?"
gunzip a.txt; echo "suffix=$?"
gzip -k a.txt; gzip -k a.txt.gz; echo "has=$?"
cat a.txt | gzip | gzip -d
printf '' | gzip | gzip -dc | wc -c
gzip -c a.txt > x.gz; echo garbage >> x.gz; zcat x.gz; echo "garbage=$?"
gzip -c a.txt > z0.gz; head -c 10 /dev/zero >> z0.gz; zcat z0.gz | wc -l; echo "zeros=$?"
gzip -c a.txt | head -c 25 > tr.gz; zcat tr.gz; echo "trunc=$?"
zcat -f a.txt
bzip2 -k b.txt; bzcat b.txt.bz2; bzip2 -tv b.txt.bz2; bzip2 -k b.txt; echo "bex=$?"
bzip2 -vk -f b.txt
bunzip2 -c b.txt.bz2 | wc -l
cat b.txt.bz2 b.txt.bz2 | bzcat | wc -l
echo junk > j.bz2; bunzip2 j.bz2; echo "bj=$?"
bzip2 nosuch; echo "bm=$?"; bzip2 d; echo "bd=$?"
# -T1: xz 5.6 and later compress in threads by default, which adds sizes to
# the block headers; one thread gives the same bytes with every version.
xz -T1 -k b.txt; xzcat b.txt.xz; xz -l b.txt.xz; xz -t b.txt.xz; echo "xt=$?"
xz -tv b.txt.xz
xz -k b.txt; echo "xe=$?"
{ xz -k b.txt.xz; echo "xs=$?"; } 2>&1 | tr '`' "'"   # xz before 5.6 quoted `like this'
xz d; echo "xd=$?"; xz nosuch; echo "xm=$?"
echo junk > j.xz; unxz j.xz; echo "xj=$?"
head -c 20 b.txt.xz > tr.xz; xz -dc tr.xz; echo "xtr=$?"
xz -dk b.txt; echo "xu=$?"
lzma -k b.txt; ls b.txt.lzma; unlzma -c b.txt.lzma; xz -dc b.txt.lzma | wc -l
seq 1 20000 > big; gzip -9 -k big; bzip2 -k big; xz -T1 -k big; zcat big.gz | tail -1; bzcat big.bz2 | md5sum; xzcat big.xz | md5sum; md5sum < big
ls -l big.bz2 big.xz | awk '{print $5, $9}'
xz -l big.xz b.txt.xz
gzip -l a.txt.gz
gzip -l nosuch.gz; echo "lm=$?"
cd .. && mkdir tar && cd tar
O="--owner=0 --group=0 --numeric-owner --sort=name --mtime=2023-11-14T22:13:20"
mkdir -p t/sub t/empty && echo hi > t/sub/x && echo yo > t/y && printf 'abc' > t/sub/z.o
tar $O -cvf t.tar t; echo "c=$?"
tar tf t.tar
tar tvf t.tar
tar --full-time -tvf t.tar t/y
mkdir ex; tar xvf t.tar -C ex; echo "x=$?"; cat ex/t/y; ls ex/t
tar xf t.tar -C ex t/y nosuch; echo "nf=$?"
tar xf t.tar -C nosuchdir; echo "nd=$?"
tar tf nosuch.tar; echo "na=$?"
tar tf t/y; echo "nt=$?"
: > empty.tar; tar tf empty.tar; echo "et=$?"
head -c 1024 /dev/zero > z.tar; tar tf z.tar; echo "zt=$?"
tar cf e.tar; echo "ce=$?"
tar cf e.tar nosuch; echo "cn=$?"
tar $O -czf t.tgz t; tar tzf t.tgz 2>/dev/null | head -3; tar tf t.tgz | wc -l
tar $O -cjf t.tbz t; tar tf t.tbz | wc -l
tar $O -cJf t.txz t; tar tf t.txz | wc -l
tar $O -caf t.tar.gz t; gzip -t t.tar.gz && echo gz-ok
tar $O -cf - t | tar tf - | wc -l
tar $O -cf - t | tar -tzf - 2>&1 | head -2
tar -xOf t.tar t/y
tar $O -cf x.tar --exclude='*.o' t; tar tf x.tar
tar $O -cf x.tar --exclude=sub t; tar tf x.tar
mkdir ex2; tar xf t.tar -C ex2 --strip-components=1 -v; ls ex2
tar xf t.tar --wildcards -C ex2 't/s*' -v
tar tf t.tar 't/*'; echo "wc=$?"
tar xkf t.tar -C ex; echo "k=$?"
tar xf t.tar -C ex --skip-old-files; echo "skip=$?"
tar $O -cf y.tar -C t y sub -v; tar tf y.tar
echo new > n.txt; tar $O -rf t.tar n.txt; tar tf t.tar | tail -2
tar --delete -f t.tar n.txt; tar tf t.tar | tail -1
tar $O --transform 's/^t/T/' -cf tr.tar t; tar tf tr.tar 2>/dev/null | head -2
tar tvf tr.tar --show-transformed-names 2>/dev/null | head -1
long=$(printf 'd%.0s' $(seq 1 60))/$(printf 'f%.0s' $(seq 1 70)); mkdir -p "$(dirname $long)"; echo L > $long
tar $O -cf l.tar d*; tar tf l.tar | awk '{print length($0)}'
tar $O --format=ustar -cf lu.tar d*; tar tf lu.tar | awk '{print length($0)}'
tar $O --format=pax -cf lp.tar d*; tar tf lp.tar | awk '{print length($0)}'
mkdir ex3; tar xf l.tar -C ex3; cat ex3/$long
tar $O -cf a.tar /tmp/nonexistent-file-xyz 2>&1; echo "abs=$?"
tar $O -cf s.tar ./t/y; tar tf s.tar
# -cvv lists the file as it is on disk: a fixed time, so a minute can't tick over between runs.
touch -d '2024-01-02 03:04:05' t/y
tar $O -cvvf v.tar t/y
tar -tvf v.tar | wc -l
# The archive says 0/0; who owns the files depends on who runs the test.
{ tar dvf v.tar; echo "d=$?"; } 2>&1 | grep -v 'id differs'
echo changed > t/y; { tar df v.tar; echo "d2=$?"; } 2>&1 | grep -v 'id differs'
tar xvvf v.tar -C ex
cat t.tar | tar t | wc -l
cd .. && mkdir zip && cd zip
printf 'hello world\nhello world\nhello world\n' > a.txt
mkdir -p t/sub; echo hi > t/sub/x; echo yo > t/y
touch -d '2023-11-14 22:13:20' a.txt t/y t/sub/x t/sub t
zip -r z.zip a.txt t; echo "c=$?"
zip z.zip a.txt
zip -d z.zip t/y
unzip -l z.zip
unzip -v z.zip
unzip -t z.zip
unzip -t z.zip a.txt
mkdir ex; unzip -o z.zip -d ex; echo "x=$?"; cat ex/a.txt
unzip z.zip -d ex < /dev/null; echo "prompt=$?"
printf 'y\n' | unzip z.zip a.txt -d ex; echo "yes=$?"
unzip -n z.zip -d ex; echo "n=$?"
unzip -p z.zip a.txt | head -1
unzip -c z.zip t/sub/x
unzip -Z1 z.zip
unzip -o z.zip 't/*' -d ex3
unzip -o z.zip -x 't/*' -d ex4
unzip -qo z.zip -d ex5; ls ex5
unzip -jo z.zip -d ex6; ls ex6
unzip z.zip nosuch -d ex; echo "nm=$?"
unzip nosuch.zip; echo "nz=$?"
unzip a.txt; echo "notzip=$?"
zip q.zip nosuch; echo "zn=$?"
zip q.zip a.txt nosuch; echo "zp=$?"
rm -f q.zip; zip -j q.zip t/y; zip -0 q.zip a.txt; zip -T q.zip; unzip -l q.zip
echo hi > 'sp ace.txt'; zip -q q.zip 'sp ace.txt'; unzip -Z1 q.zip
zip -q -r r.zip t -x '*/x'; unzip -Z1 r.zip
zip -q -r -D r2.zip t; unzip -Z1 r2.zip
seq 1 5000 > big; zip -q b.zip big; unzip -v b.zip | sed -n 4p | cut -c1-30
zip -9 -q b9.zip big; unzip -v b9.zip | sed -n 4p | cut -c1-30
cd t && zip -qr ../dot.zip . && cd .. && unzip -Z1 dot.zip
zip -q m.zip noext; zip -q noext a.txt; ls noext*
cp a.txt mv.txt; zip -qm mv.zip mv.txt; ls mv.txt; echo "m=$?"
sleep 1; echo changed >> a.txt; zip -u z.zip a.txt t/sub/x; unzip -p z.zip a.txt | tail -1
zip -f z.zip a.txt; echo "f=$?"

# compress (.Z), read by gzip -d.
cd .. && mkdir lzw && cd lzw
base64 -d > n.Z <<'B64'
H52QMRTIUDBDAQ0FNRTYUHBDAQ4FORTEgCExYIyBMQrGOBgjYYyFMRrGeBgjogyKMgLKGCijoIyD
MhLKWCijoYyHMiLOoDgj4IyBMwrOODgj4YyFMxrOeDgjIg2KNALSGEijII2DNBLSWEijIY2HNCLW
oFgjYI2BNQrWOFgjYY2FNRrWeFgjog2KNgLaGGijoI2DNhLaWGijoY2HNiLeoHgj4I2BNwreOHgj
4Y2FNxreeHgjIg6KOALiGIijII6DOBLiWIijIY6HOCLmoJgjYI6BOQrmOJgjYY6FORrmeJgj4kSK
Ey3CwAhDIwyOMDzCAAlDJAySMIxPrGjxYkWNGyt6/FhR5MiKxk9KTLkeY8v1HGOuB1lzPcmcEnfm
t/gzv8ah+Xl0VH4iLZWfcU9JFJWCGFWlIEdZKQhSVwqSFJZEY2Fo0VkYarQWhh69haFIc2Fo3F0S
5ZUiRn2lyFFgKYJUWIokJSbRYjda9NiNGk12o0eX3SjSZjca95lEoSGJUWlIcpQakiC1hiRJsUk0
m5UW3WalRrtZ6dFvVoo0nJUmwYASDCotJ1Bza8IU3Zo0VbcmTtkJtF1KKnmXkkvhpSQTeSnZdF5K
Jqm3kkorCfTeSjDJtxJN9a2EE34todSTQP215BKALck0YEs2GdiSSQm+pNJUAjn4EkwRvkQThS/h
dGFMKJUlEIcxufRhTDKJGJNNJcZkEoozqbSXQC3OBBOMM9E040w42VgTSo0JtGNNLvlYk0xB1mQT
kTWZdORNKo0mEJM3wfTkTTRJeRNOVeaEUm0CaZmTS13mJBOYOdk0Zk46mUkQmgMDxeZORL25E1Jy
7sRUnT3xFINP3vUkVHg9GUVeT0qd15NO6v3kU6I/CfUSQfL9hFR9PzGFX1A8XRoUUEERBGBQRg0Y
lFIGBqVTgkP5hOpQQl1FUIRDIUXhUExdWBRPthYFVFoEfViUUSIWpVSJRemE4lE+HXuUUH8RBONR
SM14FFM2JsVTtUkBFRlBPiZlVJBJKUVkUjoduZRP5i4l1GkEPbkUUlIuxVSVTfFEb1NA5UZQl00Z
BWZTSo3ZlFMCAw==
B64
gzip -dc n.Z | md5sum
zcat n.Z | tail -2
cp n.Z m.Z; gunzip m.Z; wc -l m
