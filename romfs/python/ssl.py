"""TLS for python3 on the console (OpenCodeNX).

CPython's ssl module is OpenSSL's; this one is nxsh's. The connection's TLS
runs in nxsh, on Mbed TLS: a socket wrapped here keeps its fd, and what
goes through it from then on is the clear text. The client side only, as
http.client, urllib and the like use it: SSLContext, wrap_socket(),
create_default_context(), getpeercert(), cipher(), version(),
selected_alpn_protocol(). No TLS servers and no memory BIOs.
"""

import base64 as _base64
from collections import namedtuple as _namedtuple
import enum as _enum
import os as _os
import socket as _socket
import sys as _sys

import _nxsh

OPENSSL_VERSION = "Mbed TLS (OpenCodeNX nxsh)"
OPENSSL_VERSION_INFO = (3, 0, 0, 0, 0)
OPENSSL_VERSION_NUMBER = 0x30000000
_OPENSSL_API_VERSION = OPENSSL_VERSION_INFO

HAS_SNI = True
HAS_ALPN = True
HAS_NPN = False
HAS_ECDH = True
HAS_NEVER_CHECK_COMMON_NAME = True
HAS_TLSv1 = HAS_TLSv1_1 = False
HAS_TLSv1_2 = HAS_TLSv1_3 = True
HAS_SSLv2 = HAS_SSLv3 = False
HAS_PSK = HAS_PSK_TLS13 = HAS_PHA = False

CHANNEL_BINDING_TYPES = []


class _IntEnum(_enum.IntEnum):
    pass


class _IntFlag(_enum.IntFlag):
    pass


_SSLMethod = _IntEnum("_SSLMethod", {"PROTOCOL_TLS": 2, "PROTOCOL_TLS_CLIENT": 16, "PROTOCOL_TLS_SERVER": 17})
PROTOCOL_TLS = PROTOCOL_SSLv23 = _SSLMethod.PROTOCOL_TLS
PROTOCOL_TLS_CLIENT = _SSLMethod.PROTOCOL_TLS_CLIENT
PROTOCOL_TLS_SERVER = _SSLMethod.PROTOCOL_TLS_SERVER


class VerifyMode(_IntEnum):
    CERT_NONE = 0
    CERT_OPTIONAL = 1
    CERT_REQUIRED = 2


CERT_NONE, CERT_OPTIONAL, CERT_REQUIRED = VerifyMode.CERT_NONE, VerifyMode.CERT_OPTIONAL, VerifyMode.CERT_REQUIRED


class VerifyFlags(_IntFlag):
    VERIFY_DEFAULT = 0
    VERIFY_CRL_CHECK_LEAF = 4
    VERIFY_CRL_CHECK_CHAIN = 12
    VERIFY_X509_STRICT = 32
    VERIFY_ALLOW_PROXY_CERTS = 64
    VERIFY_X509_TRUSTED_FIRST = 32768
    VERIFY_X509_PARTIAL_CHAIN = 524288


globals().update(VerifyFlags.__members__)


class Options(_IntFlag):
    OP_ALL = 0x80000050
    OP_NO_SSLv2 = 0
    OP_NO_SSLv3 = 0x02000000
    OP_NO_TLSv1 = 0x04000000
    OP_NO_TLSv1_1 = 0x10000000
    OP_NO_TLSv1_2 = 0x08000000
    OP_NO_TLSv1_3 = 0x20000000
    OP_CIPHER_SERVER_PREFERENCE = 0x00400000
    OP_SINGLE_DH_USE = 0
    OP_SINGLE_ECDH_USE = 0
    OP_NO_COMPRESSION = 0x00020000
    OP_NO_TICKET = 0x00004000
    OP_NO_RENEGOTIATION = 0x40000000
    OP_ENABLE_MIDDLEBOX_COMPAT = 0x00100000
    OP_IGNORE_UNEXPECTED_EOF = 0x00000080
    OP_LEGACY_SERVER_CONNECT = 0x00000004
    OP_ENABLE_KTLS = 0x00000008


globals().update(Options.__members__)


class TLSVersion(_enum.IntEnum):
    MINIMUM_SUPPORTED = -2
    MAXIMUM_SUPPORTED = -1
    SSLv3 = 0x0300
    TLSv1 = 0x0301
    TLSv1_1 = 0x0302
    TLSv1_2 = 0x0303
    TLSv1_3 = 0x0304


class AlertDescription(_IntEnum):
    ALERT_DESCRIPTION_CLOSE_NOTIFY = 0
    ALERT_DESCRIPTION_HANDSHAKE_FAILURE = 40
    ALERT_DESCRIPTION_BAD_CERTIFICATE = 42
    ALERT_DESCRIPTION_CERTIFICATE_EXPIRED = 45
    ALERT_DESCRIPTION_UNKNOWN_CA = 48
    ALERT_DESCRIPTION_INTERNAL_ERROR = 80


globals().update(AlertDescription.__members__)


class SSLErrorNumber(_IntEnum):
    SSL_ERROR_SSL = 1
    SSL_ERROR_WANT_READ = 2
    SSL_ERROR_WANT_WRITE = 3
    SSL_ERROR_WANT_X509_LOOKUP = 4
    SSL_ERROR_SYSCALL = 5
    SSL_ERROR_ZERO_RETURN = 6
    SSL_ERROR_WANT_CONNECT = 7
    SSL_ERROR_EOF = 8
    SSL_ERROR_INVALID_ERROR_CODE = 10


globals().update(SSLErrorNumber.__members__)


class SSLError(OSError):
    library = None
    reason = None

    def __str__(self):
        return self.strerror if self.strerror else super().__str__()


class SSLZeroReturnError(SSLError):
    pass


class SSLWantReadError(SSLError):
    pass


class SSLWantWriteError(SSLError):
    pass


class SSLSyscallError(SSLError):
    pass


class SSLEOFError(SSLError):
    pass


class SSLCertVerificationError(SSLError, ValueError):
    verify_code = None
    verify_message = None


CertificateError = SSLCertVerificationError
socket_error = OSError


class _ASN1Object(_namedtuple("_ASN1Object", "nid shortname longname oid")):
    __slots__ = ()


class Purpose(_ASN1Object, _enum.Enum):
    SERVER_AUTH = (129, "serverAuth", "TLS Web Server Authentication", "1.3.6.1.5.5.7.3.1")
    CLIENT_AUTH = (130, "clientAuth", "TLS Web Client Authentication", "1.3.6.1.5.5.7.3.2")


class DefaultVerifyPaths(tuple):
    __slots__ = ()
    cafile = property(lambda self: self[0])
    capath = property(lambda self: self[1])
    openssl_cafile_env = property(lambda self: self[2])
    openssl_cafile = property(lambda self: self[3])
    openssl_capath_env = property(lambda self: self[4])
    openssl_capath = property(lambda self: self[5])


def get_default_verify_paths():
    cafile = _os.environ.get("SSL_CERT_FILE")
    return DefaultVerifyPaths((cafile, _os.environ.get("SSL_CERT_DIR"), "SSL_CERT_FILE", None, "SSL_CERT_DIR", None))


def RAND_bytes(n):
    return _os.urandom(n)


def RAND_status():
    return True


def RAND_add(string, entropy):
    pass


PEM_HEADER = "-----BEGIN CERTIFICATE-----"
PEM_FOOTER = "-----END CERTIFICATE-----"


def DER_cert_to_PEM_cert(der_cert_bytes):
    f = _base64.standard_b64encode(der_cert_bytes).decode("ascii")
    ss = [PEM_HEADER]
    ss += [f[i:i + 64] for i in range(0, len(f), 64)]
    ss.append(PEM_FOOTER + "\n")
    return "\n".join(ss)


def PEM_cert_to_DER_cert(pem_cert_string):
    if not pem_cert_string.startswith(PEM_HEADER):
        raise ValueError("Invalid PEM encoding; must start with %s" % PEM_HEADER)
    if not pem_cert_string.strip().endswith(PEM_FOOTER):
        raise ValueError("Invalid PEM encoding; must end with %s" % PEM_FOOTER)
    d = pem_cert_string.strip()[len(PEM_HEADER):-len(PEM_FOOTER)]
    return _base64.decodebytes(d.encode("ASCII", "strict"))


class SSLContext:
    """A context: what to trust and how to check the server."""

    sslsocket_class = None
    sslobject_class = None

    def __new__(cls, protocol=None, *args, **kwargs):
        return object.__new__(cls)

    def __init__(self, protocol=None):
        if protocol is None:
            protocol = PROTOCOL_TLS
        self.protocol = _SSLMethod(protocol)
        client = self.protocol == PROTOCOL_TLS_CLIENT
        self._verify_mode = CERT_REQUIRED if client else CERT_NONE
        self._check_hostname = client
        self.options = Options.OP_ALL | Options.OP_NO_SSLv3 | Options.OP_NO_COMPRESSION
        self.verify_flags = VerifyFlags.VERIFY_X509_TRUSTED_FIRST
        self.minimum_version = TLSVersion.MINIMUM_SUPPORTED
        self.maximum_version = TLSVersion.MAXIMUM_SUPPORTED
        self.post_handshake_auth = None
        self.hostname_checks_common_name = False
        self.keylog_filename = None
        self.sni_callback = None
        self.security_level = 2
        self._default_roots = False
        self._cafiles = []
        self._cadata = []
        self._alpn = []

    @property
    def verify_mode(self):
        return self._verify_mode

    @verify_mode.setter
    def verify_mode(self, value):
        value = VerifyMode(value)
        if value == CERT_NONE and self._check_hostname:
            raise ValueError("Cannot set verify_mode to CERT_NONE when check_hostname is enabled.")
        self._verify_mode = value

    @property
    def check_hostname(self):
        return self._check_hostname

    @check_hostname.setter
    def check_hostname(self, value):
        value = bool(value)
        if value and self._verify_mode == CERT_NONE:
            self._verify_mode = CERT_REQUIRED
        self._check_hostname = value

    def load_default_certs(self, purpose=Purpose.SERVER_AUTH):
        if not isinstance(purpose, _ASN1Object):
            raise TypeError(purpose)
        self._default_roots = True

    def set_default_verify_paths(self):
        self._default_roots = True

    def load_verify_locations(self, cafile=None, capath=None, cadata=None):
        if cafile is None and capath is None and cadata is None:
            raise TypeError("cafile, capath and cadata cannot be all omitted")
        if cafile is not None:
            cafile = _os.fsdecode(cafile)
            if not _os.path.isfile(cafile):
                raise FileNotFoundError(2, "No such file or directory")
            self._cafiles.append(_os.path.abspath(cafile))
        if capath is not None:
            capath = _os.fsdecode(capath)
            for name in sorted(_os.listdir(capath)):
                p = _os.path.join(capath, name)
                if _os.path.isfile(p):
                    self._cafiles.append(_os.path.abspath(p))
        if cadata is not None:
            if isinstance(cadata, str):
                self._cadata.append(cadata)
            else:
                self._cadata.append(DER_cert_to_PEM_cert(bytes(cadata)))

    def load_cert_chain(self, certfile, keyfile=None, password=None):
        raise NotImplementedError("python3 on the console has no client certificates")

    def set_ciphers(self, ciphers):
        pass

    def get_ciphers(self):
        return []

    def set_alpn_protocols(self, alpn_protocols):
        names = []
        for p in alpn_protocols:
            b = p.encode("ascii") if isinstance(p, str) else bytes(p)
            if not 0 < len(b) <= 255:
                raise ValueError("ALPN protocols must be 1 to 255 in length")
            names.append(b.decode("ascii"))
        self._alpn = names

    def set_npn_protocols(self, npn_protocols):
        pass

    def set_ecdh_curve(self, name):
        pass

    def set_servername_callback(self, callback):
        self.sni_callback = callback

    def load_dh_params(self, path):
        pass

    def session_stats(self):
        return {}

    def cert_store_stats(self):
        return {"x509": len(self._cafiles) + len(self._cadata), "crl": 0, "x509_ca": 0}

    def get_ca_certs(self, binary_form=False):
        return []

    def wrap_socket(self, sock, server_side=False, do_handshake_on_connect=True,
                    suppress_ragged_eofs=True, server_hostname=None, session=None):
        return SSLSocket._create(sock=sock, server_side=server_side,
                                 do_handshake_on_connect=do_handshake_on_connect,
                                 suppress_ragged_eofs=suppress_ragged_eofs,
                                 server_hostname=server_hostname, context=self, session=session)

    def wrap_bio(self, incoming, outgoing, server_side=False, server_hostname=None, session=None):
        raise NotImplementedError("python3 on the console has no memory BIOs (asyncio's TLS needs them)")

    def _settings(self, host, timeout):
        req = {"host": host or "", "verify": self._verify_mode != CERT_NONE,
               "check_hostname": self._check_hostname, "default_roots": self._default_roots,
               "alpn": self._alpn, "timeout": timeout}
        if self.minimum_version > 0:
            req["min"] = int(self.minimum_version)
        if self.maximum_version > 0:
            req["max"] = int(self.maximum_version)
        if self.options & Options.OP_NO_TLSv1_2:
            req["min"] = TLSVersion.TLSv1_3
        if self.options & Options.OP_NO_TLSv1_3:
            req["max"] = TLSVersion.TLSv1_2
        pem = []
        for f in self._cafiles:
            with open(f) as fh:
                pem.append(fh.read())
        pem += self._cadata
        if pem:
            req["cadata"] = "\n".join(pem)
        return req


class MemoryBIO:
    def __init__(self):
        raise NotImplementedError("python3 on the console has no memory BIOs")


class SSLObject:
    def __init__(self, *args, **kwargs):
        raise TypeError(f"{self.__class__.__name__} does not have a public constructor.")


class SSLSession:
    pass


def _tuples(v):
    if isinstance(v, list):
        return tuple(_tuples(x) for x in v)
    return v


class SSLSocket(_socket.socket):
    """A socket with TLS on it, made by SSLContext.wrap_socket()."""

    def __init__(self, *args, **kwargs):
        raise TypeError(f"{self.__class__.__name__} does not have a public constructor. "
                        "Instances are returned by SSLContext.wrap_socket().")

    @classmethod
    def _create(cls, sock, server_side=False, do_handshake_on_connect=True, suppress_ragged_eofs=True,
                server_hostname=None, context=None, session=None):
        if sock.getsockopt(_socket.SOL_SOCKET, _socket.SO_TYPE) != _socket.SOCK_STREAM:
            raise NotImplementedError("only stream sockets are supported")
        if server_side:
            raise NotImplementedError("python3 on the console has no TLS servers (nxsh's serve --tls-cert has)")
        if context.check_hostname and not server_hostname:
            raise ValueError("check_hostname requires server_hostname")
        timeout = sock.gettimeout()
        kwargs = dict(family=sock.family, type=sock.type, proto=sock.proto, fileno=sock.fileno())
        self = cls.__new__(cls, **kwargs)
        super(SSLSocket, self).__init__(**kwargs)
        sock.detach()
        self.settimeout(timeout)
        self._context = context
        self.server_side = False
        self.server_hostname = server_hostname
        self.do_handshake_on_connect = do_handshake_on_connect
        self.suppress_ragged_eofs = suppress_ragged_eofs
        self._tls = None
        try:
            self.getpeername()
            connected = True
        except OSError:
            connected = False
        self._connected = connected
        if connected and do_handshake_on_connect:
            try:
                self.do_handshake()
            except BaseException:
                self.close()
                raise
        return self

    @property
    def context(self):
        return self._context

    @context.setter
    def context(self, ctx):
        self._context = ctx

    @property
    def session(self):
        return None

    @property
    def session_reused(self):
        return False

    def connect(self, addr):
        super().connect(addr)
        self._connected = True
        if self.do_handshake_on_connect:
            self.do_handshake()

    def connect_ex(self, addr):
        rc = super().connect_ex(addr)
        if rc == 0:
            self._connected = True
            if self.do_handshake_on_connect:
                self.do_handshake()
        return rc

    def do_handshake(self, block=False):
        if self._tls is not None:
            return
        req = self._context._settings(self.server_hostname, self.gettimeout())
        try:
            ans = _nxsh._exchange("tls/%d" % self.fileno(), req)
        except OSError as e:
            raise SSLError(e.errno, _os.strerror(e.errno)) from None
        if not ans.get("ok"):
            err = ans.get("error") or "handshake failed"
            reason = ans.get("reason")
            no = ans.get("errno")
            if no is not None:
                import errno as _errno
                if no == _errno.ETIMEDOUT:
                    raise TimeoutError(err)
                raise OSError(no, err)
            if reason == "CERTIFICATE_VERIFY_FAILED":
                e = SSLCertVerificationError(1, "[SSL: CERTIFICATE_VERIFY_FAILED] " + err)
                e.verify_code = ans.get("verify_code")
                e.verify_message = err.split(": ", 1)[-1]
            elif reason == "UNEXPECTED_EOF_WHILE_READING":
                e = SSLEOFError(8, "[SSL: UNEXPECTED_EOF_WHILE_READING] " + err)
            else:
                e = SSLError(1, "[SSL: %s] %s" % (reason or "SSL", err))
            e.library = "SSL"
            e.reason = reason
            raise e
        self._tls = ans

    def _check(self):
        if self._tls is None:
            raise ValueError("handshake not done yet")

    def getpeercert(self, binary_form=False):
        if self._tls is None:
            raise ValueError("handshake not done yet")
        der = self._tls.get("cert")
        if binary_form:
            return _base64.b64decode(der) if der else None
        if self._context.verify_mode == CERT_NONE or not der:
            return {}
        p = self._tls.get("peer") or {}
        cert = {}
        for k in ("subject", "issuer"):
            cert[k] = _tuples(p.get(k, []))
        cert["version"] = p.get("version")
        cert["serialNumber"] = p.get("serialNumber")
        cert["notBefore"] = p.get("notBefore")
        cert["notAfter"] = p.get("notAfter")
        if p.get("subjectAltName"):
            cert["subjectAltName"] = _tuples(p["subjectAltName"])
        return cert

    def get_verified_chain(self):
        c = self.getpeercert(True)
        return [c] if c else []

    get_unverified_chain = get_verified_chain

    def selected_alpn_protocol(self):
        return self._tls.get("alpn") if self._tls else None

    def selected_npn_protocol(self):
        return None

    def cipher(self):
        if self._tls is None:
            return None
        return (self._tls.get("cipher"), self._tls.get("version"), self._tls.get("bits"))

    def shared_ciphers(self):
        return None

    def compression(self):
        return None

    def version(self):
        return self._tls.get("version") if self._tls else None

    def pending(self):
        return 0

    def read(self, len=1024, buffer=None):
        if buffer is not None:
            return self.recv_into(buffer, len)
        return self.recv(len)

    def write(self, data):
        return self.send(data)

    def unwrap(self):
        self.shutdown(_socket.SHUT_WR)
        return self

    def verify_client_post_handshake(self):
        raise SSLError("not a server")

    def get_channel_binding(self, cb_type="tls-unique"):
        return None


SSLContext.sslsocket_class = SSLSocket
SSLContext.sslobject_class = SSLObject


def create_default_context(purpose=Purpose.SERVER_AUTH, *, cafile=None, capath=None, cadata=None):
    if not isinstance(purpose, _ASN1Object):
        raise TypeError(purpose)
    if purpose == Purpose.SERVER_AUTH:
        context = SSLContext(PROTOCOL_TLS_CLIENT)
    else:
        context = SSLContext(PROTOCOL_TLS_SERVER)
    if cafile or capath or cadata:
        context.load_verify_locations(cafile, capath, cadata)
    elif context.verify_mode != CERT_NONE:
        context.load_default_certs(purpose)
    return context


def _create_unverified_context(protocol=None, *, cert_reqs=CERT_NONE, check_hostname=False,
                               purpose=Purpose.SERVER_AUTH, certfile=None, keyfile=None,
                               cafile=None, capath=None, cadata=None):
    if protocol is None:
        protocol = PROTOCOL_TLS_CLIENT if purpose == Purpose.SERVER_AUTH else PROTOCOL_TLS_SERVER
    context = SSLContext(protocol)
    context.check_hostname = check_hostname
    if cert_reqs is not None:
        context.verify_mode = cert_reqs
    if cafile or capath or cadata:
        context.load_verify_locations(cafile, capath, cadata)
    elif context.verify_mode != CERT_NONE:
        context.load_default_certs(purpose)
    return context


_create_default_https_context = create_default_context
_create_stdlib_context = _create_unverified_context


def get_server_certificate(addr, ssl_version=PROTOCOL_TLS_CLIENT, ca_certs=None, timeout=_socket._GLOBAL_DEFAULT_TIMEOUT):
    host, port = addr
    context = _create_unverified_context() if ca_certs is None else create_default_context(cafile=ca_certs)
    with _socket.create_connection(addr, timeout=timeout) as sock:
        with context.wrap_socket(sock, server_hostname=host) as sslsock:
            return DER_cert_to_PEM_cert(sslsock.getpeercert(True))


def get_protocol_name(protocol_code):
    return _SSLMethod(protocol_code).name



