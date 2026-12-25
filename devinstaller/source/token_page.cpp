// token_page.cpp: the page a phone or PC pastes a GitHub token into, served
// by the Dev Installer on the local network (see devinstaller.hpp).
#include "devinstaller.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cctype>
#include <chrono>
#include <cstring>

namespace devinstaller {

const char* kTokenUrl = "https://github.com/settings/tokens/new?description=OpenCodeNX%20Dev%20Installer";

namespace {

// In OpenCode's dark theme, as the console's screen: square corners, a bar
// down the left of the panel, the accent for what to press.
const char* kPage = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="referrer" content="no-referrer">
<title>OpenCodeNX Dev Installer: a GitHub token</title>
<style>
:root{color-scheme:dark}
*{box-sizing:border-box}
body{margin:0;background:#0a0a0a;color:#eee;font:15px/1.6 "JetBrains Mono",ui-monospace,SFMono-Regular,Menlo,Consolas,monospace}
main{max-width:660px;margin:0 auto;padding:44px 20px 64px}
.mark{font-weight:700;font-size:30px;letter-spacing:.01em}
.mark .o{color:#9a9a9a}.mark .n{color:#fab283}
.sub{color:#808080;margin:0 0 30px}
.panel{background:#141414;border-left:4px solid #fab283;padding:24px 26px;margin-bottom:22px}
.panel.done{border-left-color:#7fd88f}
h1{font-size:17px;margin:0 0 8px}
p{margin:0}
.muted{color:#808080}
ol{list-style:none;padding:0;margin:24px 0 0;counter-reset:s}
ol li{counter-increment:s;position:relative;padding-left:40px;margin-bottom:22px}
ol li:last-child{margin-bottom:0}
ol li::before{content:counter(s);position:absolute;left:0;top:0;width:26px;height:26px;line-height:26px;text-align:center;background:#1e1e1e;color:#fab283;font-weight:700}
.btn,button{display:inline-block;margin-top:10px;background:#fab283;color:#0a0a0a;border:0;padding:10px 18px;font:inherit;font-weight:700;text-decoration:none;cursor:pointer}
button:disabled{opacity:.5;cursor:default}
input[type=password],input[type=text]{display:block;width:100%;background:#0a0a0a;color:#eee;border:1px solid #3c3c3c;padding:11px 12px;font:inherit;margin:10px 0 0}
input:focus{outline:none;border-color:#fab283}
.row{display:flex;gap:16px;align-items:center;flex-wrap:wrap}
.row label{margin-top:10px;color:#808080;cursor:pointer}
#msg{min-height:1.6em;margin-top:12px}
.ok{color:#7fd88f}.err{color:#e06c75}
kbd{font:inherit;background:#1e1e1e;border:1px solid #3c3c3c;padding:0 6px}
small{display:block;color:#808080;font-size:13px;line-height:1.6}
@media(max-width:480px){main{padding:28px 14px 48px}.panel{padding:18px 16px}ol li{padding-left:36px}}
</style></head><body><main>
<div class="mark"><span class="o">open</span>code<span class="n">nx</span></div>
<div class="sub">Dev Installer &middot; a GitHub token for faster downloads</div>
<div class="panel" id="panel">
<h1>Builds straight from GitHub</h1>
<p class="muted">Without a token, the Dev Installer gets builds through nightly.link, a free service that is sometimes slow or down. With one, they come straight from GitHub.</p>
<ol>
<li><b>Make a token.</b> This opens GitHub with it filled in. Sign in if it asks, leave every box unticked, pick how long it lasts, and press <b>Generate token</b> at the bottom.<br>
<a class="btn" href="TOKEN_URL" target="_blank" rel="noopener noreferrer">Make a token on GitHub</a></li>
<li><b>Copy it.</b> GitHub shows it only once. It starts with <kbd>ghp_</kbd>.</li>
<li><b>Paste it here and send it.</b> The console checks it with GitHub, then keeps it on the SD card.
<input id="t" type="password" autocomplete="off" autocapitalize="off" autocorrect="off" spellcheck="false" placeholder="ghp_...">
<div class="row"><button id="send">Send to the console</button><label><input type="checkbox" id="show"> Show it</label></div>
<div id="msg"></div></li>
</ol></div>
<small>With no box ticked, the token can only read public repositories. It goes from this page to your console over your local network, and the console sends it only to GitHub. It is kept in /switch/OpenCodeNX/github-token.txt: delete that file to take it off.</small>
</main>
<script>
const t=document.getElementById("t"),b=document.getElementById("send"),m=document.getElementById("msg");
document.getElementById("show").onchange=e=>{t.type=e.target.checked?"text":"password"};
async function send(){
  const v=t.value.trim();
  if(!v){t.focus();return}
  b.disabled=true;m.className="muted";m.textContent="Checking it with GitHub...";
  try{
    const r=await fetch(location.pathname.replace(/\/+$/,"")+"/token",{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({token:v})});
    const j=await r.json();
    m.className=j.ok?"ok":"err";m.textContent=j.message;
    if(j.ok){document.getElementById("panel").classList.add("done");t.value="";t.disabled=true;b.textContent="Saved";return}
  }catch(e){m.className="err";m.textContent="The console didn't answer. Is the Dev Installer still showing this page's address?"}
  b.disabled=false;
}
b.onclick=send;
t.addEventListener("keydown",e=>{if(e.key==="Enter")send()});
</script></body></html>
)HTML";

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void send_all(int c, const std::string& s) {
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    for (size_t off = 0; off < s.size();) {
        ssize_t n = send(c, s.data() + off, s.size() - off, flags);
        if (n <= 0) return;
        off += (size_t)n;
    }
}

void answer(int c, const std::string& status, const std::string& type, const std::string& body) {
    send_all(c, "HTTP/1.1 " + status + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(body.size()) +
                    "\r\nCache-Control: no-store\r\nReferrer-Policy: no-referrer\r\nX-Content-Type-Options: nosniff\r\n"
                    "Connection: close\r\n\r\n" + body);
}

// One request: its method, path (without the query) and body. 3 s and 16 KB
// at most.
bool read_request(int c, std::string& method, std::string& path, std::string& body) {
    std::string req;
    char buf[2048];
    const int64_t deadline = now_ms() + 3000;
    size_t head = std::string::npos, want = 0;
    while (true) {
        if (head == std::string::npos && (head = req.find("\r\n\r\n")) != std::string::npos) {
            std::string h = req.substr(0, head);
            for (char& ch : h) ch = (char)tolower((unsigned char)ch);
            size_t cl = h.find("\r\ncontent-length:");
            want = head + 4 + (cl == std::string::npos ? 0 : (size_t)strtoul(h.c_str() + cl + 17, nullptr, 10));
        }
        if (head != std::string::npos && req.size() >= want) break;
        if (req.size() > 16384 || want > 16384) return false;
        int left = (int)(deadline - now_ms());
        if (left <= 0) return false;
        pollfd p{c, POLLIN, 0};
        if (poll(&p, 1, left) <= 0) return false;
        ssize_t n = recv(c, buf, sizeof buf, 0);
        if (n <= 0) return false;
        req.append(buf, (size_t)n);
    }
    size_t sp = req.find(' '), sp2 = sp == std::string::npos ? sp : req.find(' ', sp + 1);
    if (sp2 == std::string::npos || sp2 > head) return false;
    method = req.substr(0, sp);
    path = req.substr(sp + 1, sp2 - sp - 1);
    if (size_t q = path.find('?'); q != std::string::npos) path.resize(q);
    body = req.substr(head + 4, want - head - 4);
    return true;
}

}  // namespace

std::string token_page_html() {
    std::string page = kPage;
    page.replace(page.find("TOKEN_URL"), 9, kTokenUrl);
    return page;
}

std::string clean_token(const std::string& in, std::string& err) {
    std::string t = in;
    auto trim = [&] {
        size_t a = 0, b = t.size();
        while (a < b && (isspace((unsigned char)t[a]) || t[a] == '"' || t[a] == '\'')) a++;
        while (b > a && (isspace((unsigned char)t[b - 1]) || t[b - 1] == '"' || t[b - 1] == '\'')) b--;
        t = t.substr(a, b - a);
    };
    trim();
    for (const char* lead : {"bearer ", "token "})   // pasted with what goes before it in a header
        if (t.size() > strlen(lead) && strncasecmp(t.c_str(), lead, strlen(lead)) == 0) {
            t.erase(0, strlen(lead));
            trim();
        }
    err.clear();
    if (t.empty()) err = "Paste the token first.";
    else if (t.size() > 255) err = "That's longer than any GitHub token.";
    else {
        for (char c : t)
            if (!isalnum((unsigned char)c) && c != '_') {
                err = "That isn't a GitHub token: GitHub's are letters, digits and _ only, like ghp_...";
                break;
            }
        if (err.empty() && t.size() < 30) err = "That's too short for a GitHub token (ghp_ and 36 more).";
    }
    return err.empty() ? t : "";
}

TokenPage::~TokenPage() { stop(); }

bool TokenPage::start(int port_from, const std::string& code, std::string& err) {
    stop();
    code_ = code;
    const int tries = port_from ? 10 : 1;
    for (int i = 0; i < tries; i++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            err = "no socket for the page";
            return false;
        }
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons((uint16_t)(port_from ? port_from + i : 0));
        socklen_t al = sizeof a;
        if (bind(fd, (sockaddr*)&a, sizeof a) == 0 && listen(fd, 4) == 0 && getsockname(fd, (sockaddr*)&a, &al) == 0) {
            fd_ = fd;
            port_ = ntohs(a.sin_port);
            return true;
        }
        close(fd);
    }
    err = "ports " + std::to_string(port_from) + " to " + std::to_string(port_from + tries - 1) + " are taken";
    return false;
}

void TokenPage::stop() {
    if (fd_ >= 0) close(fd_);
    fd_ = -1;
    port_ = 0;
}

void TokenPage::step(int wait_ms, const OnToken& on_token) {
    if (fd_ < 0) return;
    pollfd p{fd_, POLLIN, 0};
    if (poll(&p, 1, wait_ms) <= 0) return;
    int c = accept(fd_, nullptr, nullptr);
    if (c < 0) return;
    std::string method, path, body;
    const std::string home = "/" + code_;
    if (!read_request(c, method, path, body)) {
        close(c);
        return;
    }
    if (method == "GET" && (path == home || path == home + "/")) {
        answer(c, "200 OK", "text/html; charset=utf-8", token_page_html());
    } else if (method == "POST" && path == home + "/token") {
        oc::Json j, out = oc::Json::object();
        std::string message;
        bool ok = false;
        if (!oc::Json::parse(body, j, nullptr, false) || !j["token"].is_string())
            message = "The console didn't get a token: send it from the page.";
        else
            ok = on_token(j["token"].str(), message);
        out["ok"] = ok;
        out["message"] = message;
        answer(c, "200 OK", "application/json", out.dump());
    } else if (path == "/favicon.ico") {
        answer(c, "204 No Content", "text/plain", "");
    } else {
        answer(c, "404 Not Found", "text/plain; charset=utf-8",
               "This isn't the page's address. Open the one the Dev Installer shows on the console: it ends in a code.\n");
    }
    close(c);
}

}  // namespace devinstaller
