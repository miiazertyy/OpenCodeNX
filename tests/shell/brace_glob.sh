# Brace expansion and globbing.
echo {a,b,c}
echo x{1,2}y
echo {1..5} {5..1} {01..03} {a..e} {0..10..5}
echo pre{A,B{1,2}}post
echo "{not,expanded}" '{a,b}'
echo {single}
mkdir -p g/sub && touch g/a.txt g/b.txt g/c.log g/.hidden g/sub/d.txt
echo g/*.txt
echo g/?.log
echo g/[ab].txt
echo g/*
echo "g/*.txt"
echo g/*.none
shopt -s nullglob
echo "nullglob: [" g/*.none "]"
shopt -u nullglob
shopt -s dotglob
echo g/*
shopt -u dotglob
cd g
for f in *.txt; do echo "file: $f"; done
echo */
shopt -s globstar
echo **/*.txt
cd ..
x="g/*.txt"
echo $x
echo "$x"
set -f
echo g/*
set +f
