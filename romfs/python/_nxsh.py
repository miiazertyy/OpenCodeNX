"""nxsh's side of CPython on WASI (OpenCodeNX).

WASI gives a program no processes and no sockets of its own: commands and
connections go through the devices nxsh_python.cpp opens under /dev/nxsh/.
Commands run in nxsh (its built-ins, functions and scripts) when the
process "starts", with the stdin it was given; their output is there once
they are done.
"""

import errno
import io
import os
import sys

_next_pid = [2000]


def _dev(path, flags=os.O_RDWR):
    try:
        return os.open("/dev/nxsh/" + path, flags)
    except OSError as e:
        # Without the device's path in the message.
        raise OSError(e.errno, os.strerror(e.errno)) from None


def _exchange(path, req):
    import json

    fd = _dev(path)
    try:
        data = (json.dumps(req) + "\n").encode()
        while data:
            data = data[os.write(fd, data):]
        chunks = []
        while True:
            b = os.read(fd, 1 << 16)
            if not b:
                break
            chunks.append(b)
    finally:
        os.close(fd)
    return json.loads(b"".join(chunks))


def _flush():
    for f in (sys.stdout, sys.stderr):
        try:
            f.flush()
        except Exception:
            pass


def system(command):
    _flush()
    ans = _exchange("run", {"shell": True, "cmd": os.fsdecode(command), "cwd": os.getcwd()})
    return (ans.get("status", 127) & 0xFF) << 8


# ── subprocess ──


class _StdinPipe(io.RawIOBase):
    """stdin=PIPE: what is written; closing it starts the command."""

    def __init__(self, proc):
        super().__init__()
        self._proc = proc
        self.data = bytearray()

    def writable(self):
        return True

    def write(self, b):
        if self.closed:
            raise ValueError("write to closed file")
        if self._proc._started:
            raise BrokenPipeError(errno.EPIPE, os.strerror(errno.EPIPE))
        self.data += b
        return len(b)

    def close(self):
        if not self.closed:
            super().close()
            self._proc._start()


class _OutPipe(io.RawIOBase):
    """stdout=PIPE or stderr=PIPE: the command's output, once it ran."""

    def __init__(self, proc, which):
        super().__init__()
        self._proc = proc
        self._which = which
        self._data = None
        self._pos = 0

    def readable(self):
        return True

    def readinto(self, b):
        if self._data is None:
            self._proc._start()
            self._data = self._proc._outputs.get(self._which) or b""
        n = min(len(b), len(self._data) - self._pos)
        b[:n] = self._data[self._pos:self._pos + n]
        self._pos += n
        return n


def _read_all(f):
    if hasattr(f, "fileno"):
        try:
            fd = f.fileno()
        except (OSError, io.UnsupportedOperation):
            fd = None
        if fd is not None:
            f = fd
    if isinstance(f, int):
        chunks = []
        while True:
            b = os.read(f, 1 << 16)
            if not b:
                break
            chunks.append(b)
        return b"".join(chunks)
    data = f.read()
    return data.encode() if isinstance(data, str) else data


def _write_all(f, data):
    if isinstance(f, int):
        while data:
            data = data[os.write(f, data):]
        return
    if isinstance(f, io.TextIOBase) and hasattr(f, "buffer"):
        f.flush()
        f = f.buffer
    try:
        f.write(data)
    except TypeError:
        f.write(data.decode(errors="replace"))
    f.flush()


class Popen:
    """subprocess.Popen, with the command run by nxsh."""

    def __init__(self, args, bufsize=-1, executable=None, stdin=None, stdout=None, stderr=None,
                 preexec_fn=None, close_fds=True, shell=False, cwd=None, env=None,
                 universal_newlines=None, startupinfo=None, creationflags=0,
                 restore_signals=True, start_new_session=False, pass_fds=(), *,
                 user=None, group=None, extra_groups=None, encoding=None, errors=None,
                 text=None, umask=-1, pipesize=-1, process_group=None):
        import base64
        import subprocess as sp

        self.args = args
        self.returncode = None
        self.stdin = self.stdout = self.stderr = None
        self.encoding = encoding
        self.errors = errors
        self.text_mode = bool(encoding or errors or text or universal_newlines)
        _next_pid[0] += 1
        self.pid = _next_pid[0]
        self._started = False
        self._outputs = {}
        self._files = {}
        self._stdin_pipe = None
        req = {}
        if shell:
            if isinstance(args, (str, bytes, os.PathLike)):
                req["cmd"] = os.fsdecode(args)
            else:
                req["cmd"] = os.fsdecode(args[0]) if args else ""
            req["shell"] = True
        else:
            if isinstance(args, (str, bytes, os.PathLike)):
                argv = [args]
            else:
                argv = list(args)
            if not argv:
                raise IndexError("list index out of range")
            argv = [os.fsdecode(a) for a in argv]
            if executable is not None:
                argv[0] = os.fsdecode(executable)
            req["argv"] = argv
        if cwd is not None:
            cwd = os.fsdecode(cwd)
            if not os.path.isdir(cwd):
                raise FileNotFoundError(errno.ENOENT, os.strerror(errno.ENOENT), cwd)
            req["cwd"] = os.path.abspath(cwd)
        else:
            req["cwd"] = os.getcwd()
        if env is not None:
            req["env"] = {os.fsdecode(k): os.fsdecode(v) for k, v in env.items()}
        if "argv" in req:
            ans = _exchange("run", dict(req, check=True))
            if ans.get("error") == "ENOENT":
                raise FileNotFoundError(errno.ENOENT, os.strerror(errno.ENOENT), req["argv"][0])
        self._req = req

        if stdin == sp.PIPE:
            self._stdin_pipe = _StdinPipe(self)
            self.stdin = io.BufferedWriter(self._stdin_pipe)
            if self.text_mode:
                self.stdin = io.TextIOWrapper(self.stdin, encoding=self.encoding, errors=self.errors,
                                              write_through=True)
        elif stdin == sp.DEVNULL:
            req["stdin"] = ""
        elif stdin is not None:
            req["stdin"] = base64.b64encode(_read_all(stdin)).decode()
        for which, spec in (("stdout", stdout), ("stderr", stderr)):
            if spec is None:
                req[which] = "inherit"
            elif spec == sp.PIPE:
                req[which] = "pipe"
                f = io.BufferedReader(_OutPipe(self, which))
                if self.text_mode:
                    f = io.TextIOWrapper(f, encoding=self.encoding, errors=self.errors)
                setattr(self, which, f)
            elif spec == sp.DEVNULL:
                req[which] = "devnull"
            elif spec == sp.STDOUT and which == "stderr":
                req[which] = "stdout"
            else:
                req[which] = "pipe"
                self._files[which] = spec
        if self._stdin_pipe is None:
            self._start()

    def _start(self):
        import base64

        if self._started:
            return
        self._started = True
        req = self._req
        if self._stdin_pipe is not None and "stdin" not in req:
            req["stdin"] = base64.b64encode(bytes(self._stdin_pipe.data)).decode()
        if "inherit" in (req.get("stdout"), req.get("stderr")):
            _flush()
        ans = _exchange("run", req)
        if ans.get("error") == "ENOENT":
            self.returncode = 127
            return
        for which in ("stdout", "stderr"):
            data = base64.b64decode(ans[which]) if which in ans else None
            self._outputs[which] = data
            if which in self._files and data:
                _write_all(self._files[which], data)
        self.returncode = ans.get("status", 1)

    def _close_stdin(self):
        if self.stdin is not None and not self.stdin.closed:
            try:
                self.stdin.close()
            except BrokenPipeError:
                pass
        self._start()

    def poll(self):
        return self.returncode

    def wait(self, timeout=None):
        self._close_stdin()
        return self.returncode

    def communicate(self, input=None, timeout=None):
        if input is not None and self.stdin is not None and not self._started:
            if self.text_mode and isinstance(input, bytes):
                input = input.decode(self.encoding or "utf-8", self.errors or "strict")
            self.stdin.write(input)
        self._close_stdin()
        out = err = None
        if self.stdout is not None:
            out = self.stdout.read()
            self.stdout.close()
        if self.stderr is not None:
            err = self.stderr.read()
            self.stderr.close()
        return out, err

    def send_signal(self, sig):
        pass

    def terminate(self):
        pass

    def kill(self):
        pass

    def __enter__(self):
        return self

    def __exit__(self, exc_type, value, traceback):
        if self.stdout:
            self.stdout.close()
        if self.stderr:
            self.stderr.close()
        self.wait()

    def __repr__(self):
        return f"<{self.__class__.__name__}: returncode: {self.returncode} args: {self.args!r}>"

    def __class_getitem__(cls, item):
        import types
        return types.GenericAlias(cls, item)


def patch_subprocess(mod):
    Popen.__module__ = mod.__name__
    mod.Popen = Popen


# ── socket ──


def _quote(s):
    from urllib.parse import quote
    return quote(str(s), safe="")


def _sock_error(e):
    if e.errno == errno.ETIMEDOUT:
        return TimeoutError("timed out")
    return OSError(e.errno, os.strerror(e.errno))


def patch_socket(mod):
    import _socket

    cls = mod.socket
    base_init = cls.__init__
    nonblock = getattr(mod, "SOCK_NONBLOCK", 0) | getattr(mod, "SOCK_CLOEXEC", 0)

    def __init__(self, family=-1, type=-1, proto=-1, fileno=None):
        if family == -1:
            family = mod.AF_INET
        if type == -1:
            type = mod.SOCK_STREAM
        if proto == -1:
            proto = 0
        if fileno is None:
            if type & ~nonblock != mod.SOCK_STREAM:
                raise OSError(errno.EPROTONOSUPPORT, "python3 on the console has TCP sockets only")
            fileno = _dev("socket")
        base_init(self, family, type, proto, fileno)

    def _timeout_query(self):
        t = self.gettimeout()
        return "" if t is None else "?timeout=%r" % t

    def connect(self, address):
        host, port = address[0], address[1]
        try:
            fd = _dev("connect/%d/%s/%d%s" % (self.fileno(), _quote(host), int(port), _timeout_query(self)))
        except OSError as e:
            raise _sock_error(e) from None
        os.close(fd)

    def connect_ex(self, address):
        try:
            connect(self, address)
        except TimeoutError:
            return errno.ETIMEDOUT
        except OSError as e:
            return e.errno
        return 0

    def bind(self, address):
        host, port = address[0], address[1]
        fd = _dev("bind/%d/%s/%d" % (self.fileno(), _quote(host or "0.0.0.0"), int(port)))
        os.close(fd)

    def listen(self, backlog=128):
        os.close(_dev("listen/%d/%d" % (self.fileno(), max(int(backlog), 0))))

    def _accept(self):
        t = self.gettimeout()
        q = "?nonblock=1" if t == 0 else ("" if t is None else "?timeout=%r" % t)
        try:
            fd = _dev("accept/%d%s" % (self.fileno(), q))
        except OSError as e:
            if e.errno == errno.EAGAIN:
                raise BlockingIOError(errno.EAGAIN, os.strerror(errno.EAGAIN)) from None
            raise _sock_error(e) from None
        return fd, _addr(fd, True)

    def accept(self):
        fd, addr = _accept(self)
        sock = mod.socket(self.family, self.type, self.proto, fileno=fd)
        if mod.getdefaulttimeout() is None and self.gettimeout():
            sock.setblocking(True)
        return sock, addr

    def _addr(fd, peer):
        d = _dev("addr/%d" % fd)
        try:
            text = os.read(d, 512).decode()
        finally:
            os.close(d)
        fam, ph, pp, sh, sp = text.split()
        host, port = (ph, pp) if peer else (sh, sp)
        if host == "-":
            raise OSError(errno.ENOTCONN, os.strerror(errno.ENOTCONN))
        return (host, int(port)) if fam == "4" else (host, int(port), 0, 0)

    def getpeername(self):
        return _addr(self.fileno(), True)

    def getsockname(self):
        return _addr(self.fileno(), False)

    def setsockopt(self, level, optname, value, optlen=None):
        return None

    def getsockopt(self, level, optname, buflen=None):
        if optname == getattr(mod, "SO_TYPE", None):
            v = mod.SOCK_STREAM
        else:
            v = 0
        return v.to_bytes(4, sys.byteorder) if buflen else v

    for f in (__init__, connect, connect_ex, bind, listen, accept, getpeername, getsockname,
              setsockopt, getsockopt):
        setattr(cls, f.__name__, f)
    cls._accept = _accept

    def _resolve(host):
        if isinstance(host, bytes):
            host = host.decode("idna")
        try:
            fd = _dev("resolve/" + _quote(host))
        except OSError:
            raise mod.gaierror(getattr(mod, "EAI_NONAME", -2), "Name or service not known") from None
        try:
            text = os.read(fd, 1 << 16).decode()
        finally:
            os.close(fd)
        return [line.split(" ", 1) for line in text.splitlines() if " " in line]

    services = {"http": 80, "https": 443, "ftp": 21, "ssh": 22, "smtp": 25, "imap": 143, "imaps": 993,
                "pop3": 110, "pop3s": 995, "domain": 53, "telnet": 23}

    def getaddrinfo(host, port, family=0, type=0, proto=0, flags=0):
        if isinstance(port, bytes):
            port = port.decode()
        if isinstance(port, str):
            if port.isdigit():
                port = int(port)
            elif port in services:
                port = services[port]
            else:
                raise mod.gaierror(getattr(mod, "EAI_SERVICE", -8), "Servname not supported for ai_socktype")
        port = int(port or 0)
        if host is None:
            passive = flags & getattr(mod, "AI_PASSIVE", 1)
            addrs = [("4", "0.0.0.0" if passive else "127.0.0.1")]
        else:
            addrs = _resolve(host)
        out = []
        for fam, addr in addrs:
            af = mod.AF_INET6 if fam == "6" else mod.AF_INET
            if family not in (0, getattr(mod, "AF_UNSPEC", 0), af):
                continue
            sa = (addr, port, 0, 0) if af == mod.AF_INET6 else (addr, port)
            out.append((af, mod.SOCK_STREAM, getattr(mod, "IPPROTO_TCP", 6), "", sa))
        if not out:
            raise mod.gaierror(getattr(mod, "EAI_NONAME", -2), "Name or service not known")
        return out

    def gethostbyname(host):
        for fam, addr in _resolve(host):
            if fam == "4":
                return addr
        raise mod.gaierror(getattr(mod, "EAI_NONAME", -2), "Name or service not known")

    def gethostbyname_ex(host):
        return host, [], [a for f, a in _resolve(host) if f == "4"]

    def gethostname():
        return os.environ.get("HOSTNAME") or "localhost"

    herror = getattr(mod, "herror", OSError)

    def gethostbyaddr(ip):
        if isinstance(ip, bytes):
            ip = ip.decode()
        try:
            addr = _resolve(ip)[0][1]
        except (OSError, IndexError):
            raise herror(1, "Unknown host") from None
        try:
            fd = _dev("name/" + _quote(addr))
        except OSError:
            raise herror(1, "Unknown host") from None
        try:
            name = os.read(fd, 2048).decode().strip()
        finally:
            os.close(fd)
        return name, [], [addr]

    def getnameinfo(sockaddr, flags):
        host, port = sockaddr[0], sockaddr[1]
        name = host
        if not flags & getattr(mod, "NI_NUMERICHOST", 1):
            try:
                name = gethostbyaddr(host)[0]
            except OSError:
                if flags & getattr(mod, "NI_NAMEREQD", 8):
                    raise mod.gaierror(getattr(mod, "EAI_NONAME", -2), "Name or service not known") from None
        serv = str(port)
        if not flags & getattr(mod, "NI_NUMERICSERV", 2):
            serv = {v: k for k, v in services.items()}.get(int(port), serv)
        return name, serv

    _socket.getaddrinfo = getaddrinfo
    for f in (gethostbyname, gethostbyname_ex, gethostname, gethostbyaddr, getnameinfo):
        setattr(_socket, f.__name__, f)
        setattr(mod, f.__name__, f)
