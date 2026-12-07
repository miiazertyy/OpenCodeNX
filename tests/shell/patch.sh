# patch: unified, context, normal and git diffs, offsets, fuzz, reversed
# patches, rejects, backups, -o, -r, -d, Prereq and nxsh's own diff output
# fed back in. Messages go to stdout so they are compared too.
exec 2>&1
# ── p1 ──
mkdir p1 && cd p1
seq 1 20 > a
cat > u.diff <<'EOF'
--- a/a	2024-01-02 10:00:00.000000000 +0000
+++ b/a	2024-01-02 10:00:01.000000000 +0000
@@ -2,7 +2,7 @@
 2
 3
 4
-5
+five
 6
 7
 8
@@ -12,7 +12,7 @@ func
 12
 13
 14
-15
+fifteen
 16
 17
 18
EOF
echo "== plain"
patch < u.diff; echo "rc=$?"; cat a | tr '\n' ' '; echo
echo "== again (reversed)"
patch < u.diff; echo "rc=$?"; ls; cat a.rej
rm -f a.rej
echo "== -R"
patch -R < u.diff; echo "rc=$?"; cat a | tr '\n' ' '; echo
echo "== -p1"
patch -p1 < u.diff; echo "rc=$?"
echo "== -p1 -R --dry-run"
patch -p1 -R --dry-run < u.diff; echo "rc=$?"; cat a | tr '\n' ' '; echo
echo "== -N"
patch -p1 -N < u.diff; echo "rc=$?"; ls; rm -f a.rej
echo "== -t"
patch -p1 -t < u.diff; echo "rc=$?"; cat a | tr '\n' ' '; echo
echo "== -f"
patch -p1 -f < u.diff; echo "rc=$?"; cat a | tr '\n' ' '; echo; ls; cat a.rej; rm -f a.rej
echo "== offset"
seq 1 20 > a; (echo x; echo y; cat a) > a2; mv a2 a
patch -p1 < u.diff; echo "rc=$?"; ls; rm -f a.orig
echo "== fuzz"
seq 1 20 | sed 's/^2$/TWO/;s/^18$/EIGHTEEN/' > a
patch -p1 < u.diff; echo "rc=$?"; cat a | tr '\n' ' '; echo; ls; rm -f a.orig
echo "== fail"
seq 1 20 | sed 's/^4$/FOUR/;s/^3$/THREE/;s/^6$/SIX/' > a
patch -p1 < u.diff; echo "rc=$?"; cat a.rej; ls; rm -f a.orig a.rej
echo "== -F0"
seq 1 20 | sed 's/^2$/TWO/' > a
patch -F0 -p1 < u.diff; echo "rc=$?"; rm -f a.orig a.rej
echo "== cant find"
mkdir sub; mv u.diff sub/; cd sub
patch -p1 < u.diff; echo "rc=$?"
patch -t -p1 < u.diff; echo "rc=$?"
cd ..
echo "== garbage"
echo hello | patch; echo "rc=$?"
patch -i nope; echo "rc=$?"
patch -Q; echo "rc=$?"
patch --fuzz=x < /dev/null; echo "rc=$?"
patch --strip; echo "rc=$?"
patch --re x; echo "rc=$?"
patch a b c; echo "rc=$?"
: | patch; echo "rc=$?"
cd ..

# ── p2 ──
mkdir p2 && cd p2
printf 'one\ntwo\nthree\nfour\nfive\n' > f
echo "== context"
cat > c.diff <<'EOF'
*** f	2024-01-02 10:00:00.000000000 +0000
--- f	2024-01-02 10:00:01.000000000 +0000
***************
*** 1,5 ****
  one
! two
  three
- four
  five
--- 1,5 ----
  one
! TWO
  three
  five
+ six
EOF
patch < c.diff; echo "rc=$?"; cat f
echo "== context again"
patch < c.diff; echo "rc=$?"; cat f.rej; rm -f f.rej
echo "== normal"
printf 'one\ntwo\nthree\n' > g
cat > n.diff <<'EOF'
2c2
< two
---
> 2
3a4
> four
EOF
patch g < n.diff; echo "rc=$?"; cat g
patch < n.diff; echo "rc=$?"
patch g n.diff; echo "rc=$?"; ls; cat g.rej; rm -f g.rej g.orig
echo "== new and delete"
cat > nd.diff <<'EOF'
--- /dev/null	1970-01-01 00:00:00.000000000 +0000
+++ dir/new.txt	2024-01-02 10:00:01.000000000 +0000
@@ -0,0 +1,2 @@
+hello
+world
--- old.txt	2024-01-02 10:00:00.000000000 +0000
+++ /dev/null	1970-01-01 00:00:00.000000000 +0000
@@ -1,2 +0,0 @@
-bye
-now
EOF
printf 'bye\nnow\n' > old.txt
mkdir dir
patch -p0 < nd.diff; echo "rc=$?"; ls; cat dir/new.txt
echo "== again"
patch -p0 < nd.diff; echo "rc=$?"; ls; ls dir
rm -rf dir old.txt*
echo "== delete differs"
printf 'bye\nnow\nextra\n' > old.txt
patch -p0 < nd.diff; echo "rc=$?"; ls; cat old.txt
rm -rf dir* old.txt*
echo "== no newline"
printf 'a\nb' > h
cat > nn.diff <<'EOF'
--- h
+++ h
@@ -1,2 +1,2 @@
 a
-b
\ No newline at end of file
+c
EOF
patch < nn.diff; echo "rc=$?"; od -c h
cat > nn2.diff <<'EOF'
--- h
+++ h
@@ -1,2 +1,3 @@
 a
 c
+d
\ No newline at end of file
EOF
patch < nn2.diff; echo "rc=$?"; od -c h
echo "== -o and -r"
seq 1 5 > k
cat > k.diff <<'EOF'
--- k
+++ k
@@ -1,3 +1,3 @@
 1
-2
+TWO
 3
@@ -3,3 +3,3 @@
 3
-9
+NINE
 5
EOF
patch -o out.txt k k.diff; echo "rc=$?"; cat out.txt; ls; cat k.rej
rm -f k.rej out.txt
patch -r my.rej < k.diff; echo "rc=$?"; ls; cat my.rej
patch -r - < k.diff; echo "rc=$?"; ls
rm -f my.rej
echo "== -b"
seq 1 5 > k
patch -b -s k < k.diff; echo "rc=$?"; ls; cat k.orig | head -2
rm -f k.* 
echo "== -o -"
seq 1 5 > k
head -6 k.diff 2>/dev/null
cd ..

# ── p4 ──
mkdir p4 && cd p4
mkdir -p src/lib
seq 1 10 > src/x.c
seq 1 10 > src/lib/y.c
seq 1 10 > x.c
cat > m.diff <<'EOF'
Index: src/x.c
===================================================================
--- a/src/x.c	2024-01-02 10:00:00.000000000 +0000
+++ b/src/x.c	2024-01-02 10:00:01.000000000 +0000
@@ -1,4 +1,4 @@
 1
-2
+two
 3
 4
@@ -7,4 +7,4 @@
 7
 8
-9
+nine
 10
Index: src/lib/y.c
--- a/src/lib/y.c	2024-01-02 10:00:00.000000000 +0000
+++ b/src/lib/y.c	2024-01-02 10:00:01.000000000 +0000
@@ -3,3 +3,3 @@
 3
-4
+four
 5
EOF
echo "== default strip"
patch < m.diff; echo "rc=$?"; ls; cat x.c | head -3
echo "== -p1"
patch -p1 < m.diff; echo "rc=$?"; head -3 src/x.c; sed -n 4p src/lib/y.c
echo "== -d"
patch -d src -p2 -R < m.diff; echo "rc=$?"; head -3 src/x.c
patch -d nosuch -p1 < m.diff; echo "rc=$?"
echo "== -s and fail"
seq 1 10 > src/x.c
sed -i 's/^9$/NINE/' src/x.c
patch -s -p1 < m.diff; echo "rc=$?"; ls src; cat src/x.c.rej
rm -f src/x.c.rej src/*.orig src/lib/*.orig
echo "== reject formats"
seq 1 10 | sed 's/^2$/X/' > src/x.c
patch -p1 --reject-format=context < m.diff; echo "rc=$?"; cat src/x.c.rej
rm -f src/x.c.rej src/*.orig src/lib/*.orig
seq 1 10 | sed 's/^2$/X/' > src/x.c
patch -p1 --no-backup-if-mismatch -R < m.diff; echo "rc=$?"; ls src src/lib
rm -f src/x.c.rej
echo "== context diff reversed, unified rejects"
printf 'one\ntwo\nthree\n' > f
cat > c.diff <<'EOF'
*** f
--- f
***************
*** 1,3 ****
  one
! two
  three
--- 1,3 ----
  one
! 2
  three
EOF
patch -R < c.diff; echo "rc=$?"; cat f.rej; rm -f f.rej f.orig
patch --reject-format=unified < c.diff; echo "rc=$?"; cat f
patch --reject-format=unified < c.diff; echo "rc=$?"; cat f.rej; rm -f f.rej f.orig
echo "== -l"
printf 'a  b\nc\td\n' > w
printf -- '--- w\n+++ w\n@@ -1,2 +1,2 @@\n a b\n-c d\n+changed\n' | patch; echo "rc=$?"
printf -- '--- w\n+++ w\n@@ -1,2 +1,2 @@\n a b\n-c d\n+changed\n' | patch -l; echo "rc=$?"; cat w; rm -f w.*
echo "== fuzz at start"
printf 'A\nb\nc\nd\ne\n' > z
printf -- '--- z\n+++ z\n@@ -1,4 +1,4 @@\n a\n-b\n+B\n c\n d\n' | patch; echo "rc=$?"; cat z; rm -f z.*
printf 'a\nb\nc\n' > z
printf -- '--- z\n+++ z\n@@ -1,3 +1,4 @@\n+new first\n a\n b\n c\n' | patch; echo "rc=$?"; cat z
printf 'x\na\nb\nc\n' > z
printf -- '--- z\n+++ z\n@@ -1,3 +1,4 @@\n+new first\n a\n b\n c\n' | patch; echo "rc=$?"; ls z*; rm -f z.*
echo "== same file twice"
seq 1 6 > t
printf -- '--- t\n+++ t\n@@ -1,2 +1,2 @@\n-1\n+one\n 2\n--- t\n+++ t\n@@ -5,2 +5,2 @@\n 5\n-7\n+six\n' | patch; echo "rc=$?"; head -1 t; cat t.rej
rm -f t.*   # whether t.orig is left differs (2.8 keeps the first backup only): see the unit test
echo "== quoting"
printf -- '--- nofile\n+++ nofile\n@@ -1 +1 @@\n-a\n+b\n' | patch --quoting-style=c -f; echo "rc=$?"
printf -- "--- it's\n+++ it's\n@@ -0,0 +1 @@\n+b\n" | patch; echo "rc=$?"; ls
cd ..

# ── p5 ──
mkdir p5 && cd p5
echo "== rfc934"
printf 'a\nb\n' > r
printf -- '- --- r\t2024-01-01 00:00:00 +0000\n- +++ r\t2024-01-01 00:00:00 +0000\n@@ -1,2 +1,2 @@\n a\n--b\n-+B\n' | patch; echo "rc=$?"; cat r
echo "== context: old lines omitted"
printf 'one\ntwo\nthree\n' > f
cat > c.diff <<'EOF'
*** f	Mon Jan  1 00:00:00 2024
--- f	Mon Jan  1 00:00:01 2024
***************
*** 1,3 ****
--- 1,4 ----
  one
  two
+ inserted
  three
EOF
patch < c.diff; echo "rc=$?"; cat f
patch -R < c.diff; echo "rc=$?"; cat f
echo "== context: new lines omitted"
cat > c2.diff <<'EOF'
*** f
--- f
***************
*** 1,3 ****
  one
- two
  three
--- 1,2 ----
EOF
patch < c2.diff; echo "rc=$?"; cat f
echo "== old-style context"
printf 'one\ntwo\nthree\n' > f
cat > c3.diff <<'EOF'
*** f
--- f
***************
*** 1,3
  one
! two
  three
--- 1,3
  one
! deux
  three
EOF
patch < c3.diff; echo "rc=$?"; cat f
echo "== prereq"
printf 'version 1.2\nbody\n' > pr
printf 'Prereq: 1.2\n--- pr\n+++ pr\n@@ -1,2 +1,2 @@\n version 1.2\n-body\n+BODY\n' | patch; echo "rc=$?"; cat pr
printf 'Prereq: 9.9\n--- pr\n+++ pr\n@@ -1,2 +1,2 @@\n version 1.2\n-BODY\n+body\n' | patch; echo "rc=$?"; cat pr
printf 'Prereq: 9.9\n--- pr\n+++ pr\n@@ -1,2 +1,2 @@\n version 1.2\n-BODY\n+body\n' | patch -t; echo "rc=$?"
printf 'Prereq: 9.9\n--- pr\n+++ pr\n@@ -1,2 +1,2 @@\n version 1.2\n-BODY\n+body\n' | patch -f; echo "rc=$?"; cat pr
echo "== backup names"
seq 1 3 > bk
D='--- bk\n+++ bk\n@@ -1,3 +1,3 @@\n 1\n-2\n+X\n 3\n'
printf -- "$D" | patch -b -z .bak; echo "rc=$?"; ls bk*
printf -- "$D" | patch -R -b -B pre_; echo "rc=$?"; ls *bk*
printf -- "$D" | patch -b -Y old_; echo "rc=$?"; ls *bk*
printf -- "$D" | patch -R -b -V numbered; echo "rc=$?"; ls *bk*
printf -- "$D" | patch -b; echo "rc=$?"; ls *bk*
rm -f *bk*
echo "== dry run create/delete"
printf 'x\n' > del
printf -- '--- /dev/null\n+++ cre\n@@ -0,0 +1 @@\n+c\n--- del\n+++ /dev/null\n@@ -1 +0,0 @@\n-x\n' | patch --dry-run; echo "rc=$?"; ls
echo "== -o several"
seq 1 3 > o1; seq 1 3 > o2
printf -- '--- o1\n+++ o1\n@@ -1,3 +1,3 @@\n 1\n-2\n+A\n 3\n--- o2\n+++ o2\n@@ -1,3 +1,3 @@\n 1\n-2\n+B\n 3\n' | patch -o all.out; echo "rc=$?"; cat all.out; cat o1
printf -- '--- o1\n+++ o1\n@@ -1,3 +1,3 @@\n 1\n-2\n+A\n 3\n' | patch -o - ; echo "rc=$?"
echo "== git with -p1 in subdir"
mkdir -p pkg/src; printf 'int a;\nint b;\n' > pkg/src/m.c
cat > gd.diff <<'EOF'
diff --git a/pkg/src/m.c b/pkg/src/m.c
index 83db48f..bf269f4 100644
--- a/pkg/src/m.c
+++ b/pkg/src/m.c
@@ -1,2 +1,3 @@
 int a;
 int b;
+int c;
EOF
patch -p1 --forward < gd.diff; echo "rc=$?"; cat pkg/src/m.c
patch -p1 --forward < gd.diff; echo "rc=$?"; ls pkg/src
patch < gd.diff; echo "rc=$?"
echo "== misordered"
seq 1 10 > mo
printf -- '--- mo\n+++ mo\n@@ -7,3 +7,3 @@\n 7\n-8\n+E\n 9\n@@ -2,3 +2,3 @@\n 2\n-3\n+C\n 4\n' | patch; echo "rc=$?"; tr '\n' ' ' < mo; echo; cat mo.rej
cd ..

# ── p6 ──
mkdir p6 && cd p6
mkdir -p old/src new/src
seq 1 50 > old/src/a.txt
seq 1 50 | sed 's/^10$/ten/;s/^40$/forty/;/^25$/d' > new/src/a.txt
printf 'gone\n' > old/src/del.txt
printf 'fresh\nfile\n' > new/src/add.txt
printf 'same\n' > old/same.txt; cp old/same.txt new/same.txt
diff -ruN old new > d.patch
echo "diff rc=$?"
cp -r old work
cd work
patch -p1 < ../d.patch; echo "rc=$?"
cd ..
diff -r work new && echo "work == new"
cd work
patch -p1 -R < ../d.patch; echo "rc=$?"
cd ..
diff -r work old && echo "work == old"
diff -u old/src/a.txt new/src/a.txt > one.patch
cp old/src/a.txt x.txt
patch x.txt one.patch; echo "rc=$?"
cmp x.txt new/src/a.txt && echo same
diff old/src/a.txt new/src/a.txt > normal.patch
cp old/src/a.txt y.txt
patch y.txt normal.patch; echo "rc=$?"
cmp y.txt new/src/a.txt && echo same
diff -c old/src/a.txt new/src/a.txt > ctx.patch
cp old/src/a.txt z.txt
patch z.txt ctx.patch; echo "rc=$?"
cmp z.txt new/src/a.txt && echo same
cd ..
