"""Lets CPython's test suite start threads on WASI.

test.support.threading_helper takes WASI to have no threads, so the
tests that need them skip. nxsh runs CPython's wasi-threads build, which
has them: CI (.github/workflows/build.yml) runs this on the unpacked
test suite before running the tests in tools/python_tests.txt.

    python3 tools/python_tests_threads.py PATH/test/support/threading_helper.py
"""
import sys

path = sys.argv[1]
with open(path, encoding="utf-8") as f:
    text = f.read()
old = '    elif sys.platform == "wasi":\n        return False\n'
new = ('    elif sys.platform == "wasi":\n'
       '        import _thread  # OpenCodeNX: nxsh runs the wasi-threads build\n'
       '        return True\n')
if old not in text:
    sys.exit("python_tests_threads.py: the WASI check isn't where it was in " + path)
with open(path, "w", encoding="utf-8") as f:
    f.write(text.replace(old, new))
