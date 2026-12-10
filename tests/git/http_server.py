# A tiny smart-HTTP git server for tests/git/compare.sh: runs the host's
# git http-backend for each request. /git/<repo> serves ROOT/<repo>, and
# /auth/git/<repo> does the same behind Basic auth (ada:secret).
# Usage: python3 -I http_server.py PORT ROOT
import http.server, os, subprocess, sys
PORT, ROOT = int(sys.argv[1]), sys.argv[2]
BACKEND = os.path.join(subprocess.run(["git", "--exec-path"], capture_output=True, text=True).stdout.strip(), "git-http-backend")
class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def go(self):
        path, _, query = self.path.partition("?")
        # /auth/...: wants Basic ada:secret.
        if path.startswith("/auth/"):
            import base64
            want = "Basic " + base64.b64encode(b"ada:secret").decode()
            if self.headers.get("Authorization") != want:
                self.send_response(401)
                self.send_header("WWW-Authenticate", 'Basic realm="test"')
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            path = path[5:]
        pre = "/git"
        if not path.startswith(pre + "/"):
            self.send_error(404); return
        n = int(self.headers.get("Content-Length") or 0)
        body = self.rfile.read(n) if n else b""
        if self.headers.get("Transfer-Encoding", "").lower() == "chunked":
            body = b""
            while True:
                size = int(self.rfile.readline().strip(), 16)
                if size == 0:
                    self.rfile.readline(); break
                body += self.rfile.read(size); self.rfile.readline()
        env = {"GIT_PROJECT_ROOT": ROOT, "GIT_HTTP_EXPORT_ALL": "1",
               "GIT_CONFIG_NOSYSTEM": "1", "HOME": "/nonexistent", "PATH": os.environ.get("PATH", ""),
               "REQUEST_METHOD": self.command, "PATH_INFO": path[len(pre):], "QUERY_STRING": query,
               "CONTENT_TYPE": self.headers.get("Content-Type", ""), "CONTENT_LENGTH": str(len(body)),
               "REMOTE_ADDR": "127.0.0.1", "GIT_HTTP_MAX_REQUEST_BUFFER": "100M"}
        if self.headers.get("Content-Encoding"): env["HTTP_CONTENT_ENCODING"] = self.headers["Content-Encoding"]
        if self.headers.get("Git-Protocol"): env["GIT_PROTOCOL"] = self.headers["Git-Protocol"]
        out = subprocess.run([BACKEND], input=body, env=env, capture_output=True).stdout
        head, _, rest = out.partition(b"\r\n\r\n")
        if not _:
            head, _, rest = out.partition(b"\n\n")
        status = 200; hdrs = []
        for line in head.decode("latin1").splitlines():
            k, _, v = line.partition(":")
            if k.lower() == "status": status = int(v.split()[0])
            else: hdrs.append((k, v.strip()))
        self.send_response(status)
        for k, v in hdrs: self.send_header(k, v)
        self.send_header("Content-Length", str(len(rest)))
        self.end_headers()
        self.wfile.write(rest)
    do_GET = go
    do_POST = go
    def log_message(self, *a): sys.stderr.write((a[0] % a[1:]) + "\n")
http.server.ThreadingHTTPServer(("127.0.0.1", PORT), H).serve_forever()
