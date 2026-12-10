git init -q a; cd a
echo one > f; git add f; git commit -q -m base
cat > ../m1 <<'M'
From 1234567890abcdef1234567890abcdef12345678 Mon Sep 17 00:00:00 2001
From: =?UTF-8?q?Ren=C3=A9=20Dupont?= <rene@example.com>
Date: Tue, 1 Dec 2026 10:02:00 +0100
Subject: [PATCH v2 1/1] =?UTF-8?q?Caf=C3=A9=20r?=
 =?UTF-8?q?ecipe?=
MIME-Version: 1.0
Content-Type: text/plain; charset=UTF-8
Content-Transfer-Encoding: 8bit

Some text before.

-- >8 --
From: Real Author <real@example.com>
Subject: the real subject

The real body.
---
 f | 2 +-
 1 file changed, 1 insertion(+), 1 deletion(-)

diff --git a/f b/f
index 5626abf..f719efd 100644
--- a/f
+++ b/f
@@ -1 +1 @@
-one
+two
-- 
2.43.0

M
git am ../m1; git log -1 --format='%an <%ae>%n%ad%n%B' --date=iso
git reset -q --hard HEAD~1
git am --scissors ../m1; git log -1 --format='%an <%ae>%n%B'
git reset -q --hard HEAD~1
cat > ../m2 <<'M'
From: Plain Person <plain@example.com>
Subject: Re: [PATCH] =?ISO-8859-1?Q?na=EFve?= fix
Date: Wed, 2 Dec 2026 08:00:00 -0500
Content-Type: text/plain; charset="iso-8859-1"
Content-Transfer-Encoding: quoted-printable

Body with =E9 and a soft=
 break.

--- a/f
+++ b/f
@@ -1 +1 @@
-one
+three
M
git am ../m2; git log -1 --format='%an <%ae>%n%ad%n%B' --date=iso
git am ../m2; echo rc=$?
git am --abort
printf "not a mail\n" > ../m3
git am ../m3; echo rc=$?
cat > ../m4 <<'M'
From: Empty <e@example.com>
Subject: [PATCH] nothing

just words
M
git am ../m4; echo rc=$?
git am --allow-empty; echo rc=$?
git log -1 --format='%s %an' | cat
git am ../m1 ../m2 >/dev/null 2>&1; git am ../m1; echo rc=$?
git am --quit; ls .git/rebase-apply 2>&1
git status --short
