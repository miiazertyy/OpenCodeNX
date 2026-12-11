#!/usr/bin/env bash
# python_wasi.sh — builds the CPython that nxsh's python3 runs
# (src/core/nxsh_python.cpp): CPython's own WASI build (Platforms/WASI) with
# the WASI SDK, with zlib and SQLite built for WASI too, and packs it into
# python-wasi.zip: python/python.wasm, the standard library in
# python/lib/python315.zip, and the licences. The app downloads that zip from
# its GitHub release the first time python3 runs.
#
# CI runs it (.github/workflows/build.yml); it needs bash, curl, python3,
# make, a C compiler for the build Python, and zip. Every download is checked
# against the SHA-256 written here.
#
#   tools/python_wasi.sh OUT_DIR
set -euo pipefail

PY_VERSION=3.15.3
PY_SHA256=56662f9aa410e0477977b21dcda5f81884e5e0083c915e7259d2f4ccde4fb1a8
WASI_SDK=33
WASI_SDK_SHA256=0ba8b5bfaeb2adf3f29bab5841d76cf5318ab8e1642ea195f88baba1abd47bce
ZLIB_VERSION=1.4
ZLIB_SHA256=02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584
SQLITE=3550000
SQLITE_YEAR=2026
SQLITE_SHA256=c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782

export TERM="${TERM:-dumb}"   # Platforms/WASI asks tput for colours
OUT=$(mkdir -p "${1:?usage: python_wasi.sh OUT_DIR}" && cd "$1" && pwd)
WORK=$(mktemp -d)
cd "$WORK"

fetch() {   # url file sha256
    curl -fsSL --retry 4 -o "$2" "$1"
    echo "$3  $2" | sha256sum -c --quiet -
}

echo "== The WASI SDK $WASI_SDK"
fetch "https://github.com/WebAssembly/wasi-sdk/releases/download/wasi-sdk-$WASI_SDK/wasi-sdk-$WASI_SDK.0-x86_64-linux.tar.gz" \
      wasi-sdk.tar.gz "$WASI_SDK_SHA256"
tar -xzf wasi-sdk.tar.gz
SDK="$WORK/wasi-sdk-$WASI_SDK.0-x86_64-linux"
CC="$SDK/bin/clang --target=wasm32-wasip1"
AR="$SDK/bin/llvm-ar"
DEPS="$WORK/deps"
mkdir -p "$DEPS/include" "$DEPS/lib"

echo "== zlib $ZLIB_VERSION"
fetch "https://zlib.net/zlib-$ZLIB_VERSION.tar.gz" zlib.tar.gz "$ZLIB_SHA256"
tar -xzf zlib.tar.gz
(
    cd "zlib-$ZLIB_VERSION"
    for f in adler32 compress crc32 deflate gzclose gzlib gzread gzwrite infback inffast inflate inftrees trees uncompr zutil; do
        $CC -O2 -D_LARGEFILE64_SOURCE=1 -c "$f.c" -o "$f.o"
    done
    "$AR" rcs "$DEPS/lib/libz.a" ./*.o
    cp zlib.h zconf.h "$DEPS/include/"
)

echo "== SQLite $SQLITE"
fetch "https://www.sqlite.org/$SQLITE_YEAR/sqlite-amalgamation-$SQLITE.zip" sqlite.zip "$SQLITE_SHA256"
unzip -q sqlite.zip
(
    cd "sqlite-amalgamation-$SQLITE"
    # SQLite's own __wasi__ settings: no threads, no extensions loaded.
    $CC -O2 -DSQLITE_OMIT_WAL -DSQLITE_ENABLE_FTS5 -DSQLITE_ENABLE_MATH_FUNCTIONS -DSQLITE_DQS=0 \
        -D_WASI_EMULATED_GETPID -D_WASI_EMULATED_MMAN -c sqlite3.c -o sqlite3.o
    "$AR" rcs "$DEPS/lib/libsqlite3.a" sqlite3.o
    cp sqlite3.h "$DEPS/include/"
)

echo "== CPython $PY_VERSION"
fetch "https://www.python.org/ftp/python/$PY_VERSION/Python-$PY_VERSION.tar.xz" Python.tar.xz "$PY_SHA256"
tar -xJf Python.tar.xz
cd "Python-$PY_VERSION"
export WASI_SDK_PATH="$SDK"
python3 Platforms/WASI build-python --quiet
# The extension modules are linked in (Modules/Setup.local, made by the
# step above); zlib and _sqlite3 find their libraries here.
ZLIB_CFLAGS="-I$DEPS/include" ZLIB_LIBS="-L$DEPS/lib -lz" \
LIBSQLITE3_CFLAGS="-I$DEPS/include" LIBSQLITE3_LIBS="-L$DEPS/lib -lsqlite3 -lwasi-emulated-getpid -lwasi-emulated-mman" \
    python3 Platforms/WASI build-host --quiet --host-runner true
HOSTDIR=cross-build/wasm32-wasip1
grep -E "^(zlib|_sqlite3|_decimal|pyexpat|_hashlib|_ssl|_ctypes|_bz2|_lzma|_zstd|_socket|select)" "$HOSTDIR/Modules/Setup.stdlib" || true
STAGE="$WORK/stage"
make -C "$HOSTDIR" install DESTDIR="$STAGE" >/dev/null

echo "== Packing"
PREFIX="$STAGE/usr/local"
LIB="$PREFIX/lib/python3.15"
PKG="$WORK/pkg/python"
mkdir -p "$PKG/lib/python3.15/site-packages" "$PKG/lib/python3.15/lib-dynload"
WASM=$(ls "$PREFIX"/bin/python3.15*.wasm | head -1)
cp "$WASM" "$PKG/python.wasm"
"$SDK/bin/llvm-strip" --strip-debug "$PKG/python.wasm" 2>/dev/null || "$SDK/bin/llvm-objcopy" --strip-debug "$PKG/python.wasm"
# The standard library as one zip, as the embeddable distributions have it:
# each module's source, and its bytecode beside it (unchecked-hash .pyc, so
# no timestamps are compared). Left out: the test suite, the GUI and
# Tk modules, ensurepip's wheels, and ssl (nxsh puts its own beside it).
(
    cd "$LIB"
    BUILD_PY=$(ls "$WORK/Python-$PY_VERSION"/cross-build/*/python 2>/dev/null | grep -v wasm32 | head -1)
    # The test suite holds files that are meant not to compile: it is left out.
    # -d: the code names its file as the zip does (zipimport keeps the name the
    # bytecode has), so tracebacks and warnings point at python315.zip/...
    "${BUILD_PY:-python3}" -m compileall -q -b --invalidation-mode unchecked-hash \
        -d /switch/OpenCodeNX/python/lib/python315.zip \
        -x '(^|/)(test|idlelib|tkinter|turtledemo|ensurepip|site-packages|config-3\.15-[^/]*)/' . >/dev/null
    zip -q -9 -r -X "$PKG/lib/python315.zip" . \
        -x '*/__pycache__/*' 'test/*' 'idlelib/*' 'tkinter/*' 'turtledemo/*' 'ensurepip/*' 'config-3.15-*' \
           'site-packages/*' 'lib-dynload/*' 'ssl.py' 'ssl.pyc' '*/_test*' '_test*'
    # The test suite on its own, sources only: CI runs part of it with nxsh.
    zip -q -9 -r -X "$OUT/python-wasi-tests.zip" test -x '*/__pycache__/*'
)
cp "$WORK/Python-$PY_VERSION/LICENSE" "$PKG/LICENSE-CPython.txt"
sed -n '/Copyright/,/jloup@gzip.org/p' "$WORK/zlib-$ZLIB_VERSION/zlib.h" > "$PKG/LICENSE-zlib.txt"
cat > "$PKG/README.txt" <<EOF
CPython $PY_VERSION for WASI (wasm32-wasip1), as OpenCodeNX's python3 runs it.

Built by tools/python_wasi.sh in https://github.com/miiazertyy/OpenCodeNX from
  Python-$PY_VERSION.tar.xz          sha256 $PY_SHA256
  the WASI SDK $WASI_SDK                sha256 $WASI_SDK_SHA256
  zlib $ZLIB_VERSION                     sha256 $ZLIB_SHA256
  SQLite $SQLITE (public domain)   sha256 $SQLITE_SHA256
CPython is under the PSF License (LICENSE-CPython.txt), zlib under its own
licence (LICENSE-zlib.txt).
EOF
echo "$PY_VERSION" > "$PKG/VERSION"
(cd "$WORK/pkg" && zip -q -9 -r -X "$OUT/python-wasi.zip" python)
sha256sum "$OUT/python-wasi.zip" | cut -d' ' -f1 > "$OUT/python-wasi.zip.sha256"
ls -l "$PKG/python.wasm" "$PKG/lib/python315.zip" "$OUT/python-wasi.zip"
