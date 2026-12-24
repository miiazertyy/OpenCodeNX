// ctl_web.cpp: what the sysmodule serves on the Web UI's port while the app
// is closed: a page to see and drive the console, for the browsers the app
// allowed (their tokens are in devices.json, as SHA-256).
#include "ctl.hpp"

#include <cstring>

namespace ocnxd {

namespace {

// SHA-256 (FIPS 180-4), for the device tokens' hashes.
struct Sha256 {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t buf[64];
    size_t used = 0;
    uint64_t bits = 0;

    static uint32_t ror(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void block(const uint8_t* p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = hh + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void add(const uint8_t* p, size_t n) {
        bits += (uint64_t)n * 8;
        while (n--) {
            buf[used++] = *p++;
            if (used == 64) { block(buf); used = 0; }
        }
    }
    std::string hex() {
        uint64_t b = bits;
        uint8_t one = 0x80, zero = 0;
        add(&one, 1);
        while (used != 56) add(&zero, 1);
        uint8_t len[8];
        for (int i = 0; i < 8; i++) len[i] = (uint8_t)(b >> (56 - 8 * i));
        add(len, 8);
        static const char* d = "0123456789abcdef";
        std::string s;
        for (uint32_t v : h)
            for (int i = 28; i >= 0; i -= 4) s += d[(v >> i) & 15];
        return s;
    }
};

}  // namespace

std::string sha256_hex(const std::string& s) {
    Sha256 x;
    x.add((const uint8_t*)s.data(), s.size());
    return x.hex();
}

std::string moved_page(int port) {
    std::string p = std::to_string(port);
    return "<!doctype html><html lang=en><head><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\">"
           "<title>OpenCodeNX</title></head><body style=\"background:#0a0a0a;color:#eee;font:16px system-ui,sans-serif;padding:24px\">"
           "<p>OpenCodeNX is open on port " + p + ". <a id=go style=\"color:#fab283\" href=\"/\">Open it</a></p>"
           "<script>var u=location.protocol+\"//\"+location.hostname+\":" + p + "/\"+location.search+location.hash;"
           "document.getElementById(\"go\").href=u;location.replace(u);</script></body></html>";
}

const char* web_page() {
    return R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>OpenCodeNX</title>
<style>
:root{color-scheme:dark;--bg:#0a0a0a;--panel:#161616;--bd:#2a2a2a;--text:#ededed;--muted:#8f8f8f;--pri:#fab283;--bad:#e06c75}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--text);font:14px/1.45 ui-sans-serif,system-ui,-apple-system,"Segoe UI",sans-serif}
header{display:flex;align-items:center;gap:12px;padding:12px 16px;border-bottom:1px solid var(--bd)}
.logo{font:600 16px ui-monospace,Menlo,Consolas,monospace;letter-spacing:.5px}.logo b{color:var(--pri);font-weight:600}
.dot{width:8px;height:8px;background:var(--muted)}.dot.on{background:#7fd88f}
main{max-width:1100px;margin:0 auto;padding:16px;display:grid;gap:16px}
.note{background:var(--panel);border:1px solid var(--bd);padding:12px 14px;color:var(--muted)}
.note b{color:var(--text)}
#scr{width:100%;aspect-ratio:16/9;background:#000;border:1px solid var(--bd);display:block;cursor:crosshair;object-fit:contain;touch-action:none;user-select:none}
.pad{display:flex;flex-wrap:wrap;gap:16px;align-items:flex-start}
.grp{display:grid;gap:4px}.row{display:flex;gap:4px}
button{background:var(--panel);color:var(--text);border:1px solid var(--bd);padding:8px 12px;min-width:44px;font:inherit;cursor:pointer}
button:hover{border-color:#555}button:active{background:#222}button.pri{background:var(--pri);color:#111;border-color:var(--pri)}
input{background:var(--panel);color:var(--text);border:1px solid var(--bd);padding:8px 10px;font:inherit;min-width:0;flex:1}
.cap{color:var(--muted);font-size:12px;margin:0 0 4px}
#app{color:var(--muted)}#err{color:var(--bad);min-height:1.4em}
</style></head><body>
<header><span class="logo">opencode<b>nx</b></span><span class="dot" id="dot"></span><span id="app">Console</span></header>
<main>
<div class="note" id="closed"><b>OpenCodeNX is closed on the console.</b> This page drives the console until it opens again, then the chats come back here by themselves.</div>
<div class="note" id="chat" hidden></div>
<div class="note" id="signin" hidden><b>This browser isn't allowed yet.</b> Open OpenCodeNX on the console and reload this page: the console asks whether to allow it.</div>
<div id="live" hidden>
<img id="scr" alt="The console's screen" title="Tap, hold or drag to touch the screen" draggable="false">
<p class="cap">Tap, hold or drag on the picture to touch the console's screen. Games may ignore touches while the console is docked. <span id="lv"></span> <button id="unplug" hidden title="The virtual controller unplugs itself when nobody uses it">Unplug the controller</button></p>
<p id="err"></p>
<div class="pad">
<div class="grp"><p class="cap">D-pad</p><div class="row"><button data-b="UP">&uarr;</button></div><div class="row"><button data-b="LEFT">&larr;</button><button data-b="DOWN">&darr;</button><button data-b="RIGHT">&rarr;</button></div></div>
<div class="grp"><p class="cap">Buttons</p><div class="row"><button data-b="X">X</button><button data-b="Y">Y</button></div><div class="row"><button data-b="B">B</button><button data-b="A" class="pri">A</button></div></div>
<div class="grp"><p class="cap">Shoulders</p><div class="row"><button data-b="ZL">ZL</button><button data-b="L">L</button><button data-b="R">R</button><button data-b="ZR">ZR</button></div><div class="row"><button data-b="MINUS">&minus;</button><button data-b="PLUS">+</button><button data-b="HOME">HOME</button><button data-b="CAPTURE">Capture</button></div></div>
<div class="grp" style="flex:1;min-width:240px"><p class="cap">Type on the console's keyboard</p><div class="row"><input id="txt" placeholder="Text" autocomplete="off"><button id="send">Type</button></div><div class="row"><button id="close">Close the running app</button><button id="report" title="Every log and the console's newest crash reports in one zip, to send when something goes wrong. No API keys and no chats.">Report for help</button></div></div>
</div>
</div>
</main>
<script>
const PW = localStorage.getItem("oc.pw") || "";
const H = PW ? { Authorization: "Bearer " + PW } : {};
const $ = s => document.querySelector(s);
let busy = false, shot = null;
async function api(method, path, body) {
  const r = await fetch("/console/v1/" + path, { method, headers: body ? Object.assign({ "Content-Type": "application/json" }, H) : H, body: body ? JSON.stringify(body) : undefined });
  if (r.status === 401) { $("#signin").hidden = false; $("#live").hidden = true; throw new Error("not allowed"); }
  const d = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(d.error || r.statusText);
  return d;
}
function err(e) {
  // fetch() fails with a TypeError ("NetworkError…", "Failed to fetch") when nothing answers.
  const gone = e instanceof TypeError;
  if (gone) $("#dot").classList.remove("on");
  $("#err").textContent = !e ? "" : gone ? "The console stopped answering: the sysmodule ended or the console is asleep or off the network. " +
    "Opening the OpenCodeNX app starts it again (+ \u203a Console control says why it ended)." : e.message || String(e);
}
async function steps(s) {
  if (busy) return;
  busy = true;
  try { await api("POST", "input", { steps: s }); err(); } catch (e) { err(e); }
  busy = false;
  frame();
}
async function frame() {
  if (vok && Date.now() - lastPic < 2500) return;   // the live picture comes: no need to ask
  try {
    const r = await fetch("/console/v1/screen.jpg", { headers: H });
    if (r.status === 401) { $("#signin").hidden = false; $("#live").hidden = true; return; }
    if (!r.ok) return;
    const u = URL.createObjectURL(await r.blob());
    $("#scr").src = u;
    if (shot) URL.revokeObjectURL(shot);
    shot = u;
    $("#live").hidden = false;
  } catch (e) {}
}
async function status() {
  try {
    const s = await api("GET", "status");
    $("#dot").classList.add("on");
    $("#app").textContent = s.app && s.app.name ? "Running: " + s.app.name : "Console: HOME menu or no game";
  } catch (e) { $("#dot").classList.remove("on"); }
}
// The live controller (/console/v1/live): buttons stay down while held, the
// finger follows the pointer. The live picture (/console/v1/live/video).
const BTN = { A: 1, B: 2, X: 4, Y: 8, LSTICK: 16, RSTICK: 32, L: 64, R: 128, ZL: 256, ZR: 512, PLUS: 1024, MINUS: 2048, LEFT: 4096, UP: 8192, RIGHT: 16384, DOWN: 32768, HOME: 262144, CAPTURE: 524288 };
const wsUrl = p => (location.protocol === "https:" ? "wss://" : "ws://") + location.host + "/console/v1/" + p + (PW ? (p.includes("?") ? "&" : "?") + "password=" + encodeURIComponent(PW) : "");
let lastPic = 0, picErr = "";
let ws = null, ok = false, vws = null, vok = false, held = new Map(), keys = new Set(), sent = "", ping = 0, touching = false;
const send = o => { if (ok) ws.send(JSON.stringify(o)); };
function live() {
  if (!ws) {
    ws = new WebSocket(wsUrl("live"));
    ws.onopen = () => { ok = true; sent = ""; $("#lv").textContent = "Live: buttons stay down while you hold them."; };
    ws.onmessage = e => { try { const d = JSON.parse(e.data); if (d.controller !== undefined) $("#unplug").hidden = !d.controller; } catch (x) {} };
    ws.onclose = () => { ws = null; ok = false; $("#lv").textContent = ""; $("#unplug").hidden = true; };
  }
  if (!vws) {
    vws = new WebSocket(wsUrl("live/video?fps=15"));
    vws.binaryType = "arraybuffer";
    vws.onmessage = e => {
      if (typeof e.data === "string") {
        // {"video": mode, ...}, or {"error": why the picture didn't come}.
        vok = true;
        let d = {};
        try { d = JSON.parse(e.data); } catch (x) {}
        if (d.error) { picErr = "Live picture: " + d.error; $("#err").textContent = picErr; }
        return;
      }
      const u8 = new Uint8Array(e.data);
      if (u8[0] !== 1) return;
      lastPic = Date.now();
      if (picErr) { if ($("#err").textContent === picErr) $("#err").textContent = ""; picErr = ""; }
      if (busy2 && Date.now() - busy2 < 3000) return;   // the last one still decodes
      const u = URL.createObjectURL(new Blob([u8.subarray(1)], { type: "image/jpeg" })), old = shot;
      busy2 = Date.now();
      $("#scr").onload = $("#scr").onerror = () => { busy2 = 0; if (old) URL.revokeObjectURL(old); };
      $("#scr").src = shot = u;
      $("#live").hidden = false;
    };
    vws.onclose = () => { vws = null; vok = false; };
  }
  let b = 0;
  for (const n of held.values()) b |= BTN[n];
  for (const k of keys) b |= BTN[KEYS[k]] || 0;
  const j = JSON.stringify([b, 0, 0, 0, 0]);
  if (ok && (j !== sent || Date.now() - ping > 1000)) { send(j !== sent ? { pad: JSON.parse(j) } : { ping: 1 }); sent = j; ping = Date.now(); }
}
let busy2 = 0;   // when the picture being decoded came
setInterval(() => { if (!document.hidden) live(); }, 20);
document.querySelectorAll("[data-b]").forEach(b => {
  b.onpointerdown = e => { e.preventDefault(); b.setPointerCapture(e.pointerId); held.set(e.pointerId, b.dataset.b); b.t = Date.now(); };
  b.onpointerup = b.onpointercancel = e => {
    held.delete(e.pointerId);
    if (!ok && e.type === "pointerup") steps([{ press: b.dataset.b, ms: Math.min(5000, Math.max(60, Date.now() - b.t)) }]);
  };
});
// A tap is a touch, a long press a held touch, a drag a swipe along the path.
let finger = null;
const spot = e => {
  const r = $("#scr").getBoundingClientRect();
  return [Math.min(1279, Math.max(0, Math.round((e.clientX - r.left) / r.width * 1280))), Math.min(719, Math.max(0, Math.round((e.clientY - r.top) / r.height * 720)))];
};
const far = (a, b, d) => Math.hypot(a[0] - b[0], a[1] - b[1]) >= d;
$("#scr").addEventListener("pointerdown", e => {
  e.preventDefault(); $("#scr").setPointerCapture(e.pointerId); finger = { t: Date.now(), pts: [spot(e)] };
  if (ok) { touching = true; send({ touch: spot(e) }); }
});
$("#scr").addEventListener("pointermove", e => {
  if (touching) return send({ touch: spot(e) });
  if (finger && finger.pts.length < 40 && far(spot(e), finger.pts[finger.pts.length - 1], 12)) finger.pts.push(spot(e));
});
$("#scr").addEventListener("pointercancel", () => { finger = null; if (touching) { touching = false; send({ touch: null }); } });
$("#scr").addEventListener("pointerup", e => {
  if (touching) { touching = false; finger = null; return send({ touch: null }); }
  if (!finger) return;
  const f = finger, p = spot(e), ms = Math.min(5000, Math.max(80, Date.now() - f.t));
  finger = null;
  if (far(p, f.pts[f.pts.length - 1], 4)) f.pts.push(p);
  steps(far(f.pts[f.pts.length - 1], f.pts[0], 12) ? [{ swipe: f.pts, ms }] : [{ touch: f.pts[0], ms }]);
});
$("#unplug").onclick = () => send({ unplug: true });
$("#send").onclick = () => { const t = $("#txt").value; if (t) { $("#txt").value = ""; steps([{ type: t }]); } };
$("#txt").onkeydown = e => { if (e.key === "Enter") $("#send").onclick(); };
$("#report").onclick = async () => {
  const b = $("#report");
  b.disabled = true; b.textContent = "Making it\u2026";
  try {
    const r = await fetch("/console/v1/report.zip", { headers: H });
    if (r.status === 401) { $("#signin").hidden = false; throw new Error("not allowed"); }
    if (!r.ok) throw new Error((await r.json().catch(() => ({}))).error || r.statusText);
    const m = /filename="([^"]+)"/.exec(r.headers.get("content-disposition") || "");
    const a = document.createElement("a");
    a.href = URL.createObjectURL(await r.blob()); a.download = m ? m[1] : "opencodenx-report.zip";
    document.body.appendChild(a); a.click(); a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), 4000);
  } catch (e) { err(e); }
  b.disabled = false; b.textContent = "Report for help";
};
$("#close").onclick = async () => {
  if (!confirm("Close the running game or app?")) return;
  try { await api("POST", "apps/close", { self: true }); err(); }
  catch (e) {
    if (!confirm(e.message + ". End it now? What it hasn't saved is lost.")) return err(e);
    try { await api("POST", "apps/close", { self: true, force: true }); err(); } catch (x) { err(x); }
  }
  status();
};
const KEYS = { ArrowUp: "UP", ArrowDown: "DOWN", ArrowLeft: "LEFT", ArrowRight: "RIGHT", Enter: "A", Backspace: "B", Escape: "B" };
document.onkeydown = e => {
  if (e.target.tagName === "INPUT" || !KEYS[e.key]) return;
  e.preventDefault();
  if (ok) keys.add(e.key); else if (!e.repeat) steps([{ press: KEYS[e.key] }]);
};
document.onkeyup = e => { keys.delete(e.key); };
window.onblur = () => { keys.clear(); held.clear(); };
// The chat (the app, or its chat agent while the app is closed) takes this
// address again: its Web UI comes back. The chat agent starts only from the
// button: it takes memory games need, so it never runs unasked.
function showChat(a) {
  const n = $("#chat");
  n.hidden = a === "off";
  n.textContent = "";
  if (a === "starting") {
    n.innerHTML = "<b>Starting the chat…</b> The WebUI comes back here in a few seconds.";
  } else if (!a || a === "stopped" || a === "running") {
    n.innerHTML = "<b>Chat without the app:</b> it takes about 10 MB of the console's memory while it runs, " +
                  "and stops after 5 minutes unused. ";
    const b = document.createElement("button");
    b.textContent = "Start the chat";
    b.className = "pri";
    b.onclick = () => {
      b.disabled = true;
      fetch("/console/chat", { method: "POST", headers: H }).then(r => r.json()).then(j => showChat(j.agent || "starting"), () => { b.disabled = false; });
    };
    n.append(b);
  } else {
    n.innerHTML = "<b>The chat isn't available with OpenCodeNX closed:</b> ";
    n.append(a);
  }
}
function chat() {
  fetch("/app", { headers: H }).then(r => {
    if (r.status !== 503) return location.reload();
    return r.json().then(j => showChat(j.agent || ""));
  }).catch(() => {});
}
setInterval(chat, 3000);
chat();
setInterval(() => { if (!document.hidden && !busy) frame(); }, 1000);
document.addEventListener("visibilitychange", () => { if (document.hidden) { held.clear(); keys.clear(); if (ws) ws.close(); if (vws) vws.close(); } });
setInterval(status, 5000);
status(); frame();
</script></body></html>
)HTML";
}

}  // namespace ocnxd
