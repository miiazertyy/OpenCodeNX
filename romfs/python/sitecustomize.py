# nxsh's start for CPython on WASI (OpenCodeNX, src/core/nxsh_python.cpp).
#
# wasi-libc starts every program in "/": this goes to the shell's directory
# and gives sys.argv[0] back as it was typed. subprocess, os.system and
# os.popen run commands through nxsh, and socket goes through the console's
# sockets (_nxsh.py); ssl is nxsh's own (ssl.py).
import os
import sys


class _NxshLoader:
    """A module's loader, which hands the module to _nxsh once it ran."""

    def __init__(self, loader, name):
        self._loader = loader
        self._name = name

    def __getattr__(self, attr):
        return getattr(self._loader, attr)

    def create_module(self, spec):
        return self._loader.create_module(spec)

    def exec_module(self, module):
        self._loader.exec_module(module)
        import _nxsh
        getattr(_nxsh, "patch_" + self._name)(module)


class _NxshFinder:
    """Finds subprocess and socket as usual, with _NxshLoader around them."""

    names = ("subprocess", "socket")

    def find_spec(self, name, path=None, target=None):
        if name not in self.names:
            return None
        for finder in sys.meta_path:
            if finder is self or not hasattr(finder, "find_spec"):
                continue
            spec = finder.find_spec(name, path, target)
            if spec is not None:
                spec.loader = _NxshLoader(spec.loader, name)
                return spec
        return None


def _nxsh_start():
    # Once a process: a subinterpreter runs this again, and wasi-libc has one
    # working directory for them all. putenv marks the process without
    # putting the mark in os.environ (and in what subprocess passes on).
    if "_NXSH_STARTED" not in os.environ:
        os.putenv("_NXSH_STARTED", "1")
        pwd = os.environ.get("PWD")
        if pwd:
            try:
                os.chdir(pwd)
            except OSError:
                pass
        argv0 = os.environ.pop("_NXSH_ARGV0", None)
        if argv0 is not None and sys.argv:
            sys.argv[0] = argv0
    # What subprocess runs as python3 again.
    sys.executable = os.path.join(sys.prefix, "python.wasm")
    sys.meta_path.insert(0, _NxshFinder())
    for name in _NxshFinder.names:
        if name in sys.modules:
            import _nxsh
            getattr(_nxsh, "patch_" + name)(sys.modules[name])

    def system(command):
        """Run command in nxsh; its status as a wait status (status << 8)."""
        import _nxsh
        return _nxsh.system(command)

    os.system = system


_nxsh_start()
del _nxsh_start
