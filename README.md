<div align="center">

<img src="icon.jpg" width="110" alt="">

# OpenCodeNX

**[OpenCode](https://opencode.ai), but on your Nintendo Switch.**

An AI agent that runs as homebrew on the console. Ask it for something and it
does it *on the Switch*: it reads and edits files on the SD card, fixes broken
configs, runs shell scripts, installs homebrew, and tells you what it changed.
Use it from the couch with a controller, or from your phone over Wi-Fi.

[![Release](https://img.shields.io/github/v/release/miiazertyy/OpenCodeNX?color=fab283&label=download)](https://github.com/miiazertyy/OpenCodeNX/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/miiazertyy/OpenCodeNX/total?color=fab283)](https://github.com/miiazertyy/OpenCodeNX/releases)
[![Build](https://github.com/miiazertyy/OpenCodeNX/actions/workflows/build.yml/badge.svg)](https://github.com/miiazertyy/OpenCodeNX/actions/workflows/build.yml)
[![License](https://img.shields.io/badge/license-GPL--3.0-fab283)](LICENSE)
![Platform](https://img.shields.io/badge/platform-Nintendo%20Switch-fab283)
![Built with](https://img.shields.io/badge/C%2B%2B-devkitA64%20%C2%B7%20libnx-fab283)

<img src="assets/tour.webp" width="860" alt="A tour of OpenCodeNX on the console: a prompt typed in, the agent reading Atmosphère's system settings, a red system-data prompt with its edit as a diff, allowed, the agent's answer, then the commands, the sessions, the Tokyo Night theme and Phone & PC">

</div>

---

> [!NOTE]
> Needs a Switch that can run homebrew. OpenCode Zen's free models work
> without a key (Zen limits how much you can use them that way; a free
> OpenCode key lifts that), and every other provider takes an API key or, for
> OpenRouter, a sign-in. Every file the agent changes is snapshotted, so
> `/undo` puts a whole turn back. System files are also copied to
> `/switch/OpenCodeNX/backups/` before they change.

> [!TIP]
> Stuck, or want something added?
> [Open an issue](https://github.com/miiazertyy/OpenCodeNX/issues/new).

> OpenCodeNX is an unofficial, fan-made port. It is not affiliated with or
> endorsed by the OpenCode project. The OpenCode name and logo belong to
> their owners. Nintendo Switch is a trademark of Nintendo.

---
<table>
<tr>
<td width="50%"><img src="assets/screenshots/webui.png" alt="The WebUI in a desktop browser, in OpenCode's design: the sessions on the left, a chat where the agent edited Atmosphère's settings with the edit open as a diff, and the prompt box"></td>
<td width="50%"><img src="assets/screenshots/console-home.png" alt="The home screen on the console, like OpenCode's terminal app: the OpenCodeNX logo, the prompt with the agent and model under it, the R agents and X commands hints, and the WebUI's address at the top"></td>
</tr>
<tr>
<td valign="top">

**WebUI**

It looks and works like OpenCode's web app: session tabs, a home page
with your projects and sessions.

</td>
<td valign="top">

**On the Switch**

The whole app with a controller or the touchscreen. **A** opens the
keyboard, **X** the commands, **Y** the sessions, and **+** for the settings.

</td>
</tr>
</table>

<details>
<summary><b>More of it</b></summary>

<br>

<table>
<tr>
<td width="50%"><img src="assets/screenshots/console-chat.png" alt="A chat where the agent edited Atmosphère's system settings: the change as a diff, then its answer, and the side panel with the context used"></td>
<td width="50%"><img src="assets/screenshots/console-homebrew-app.png" alt="A homebrew app the agent wrote in Lua: Split the bill, with sliders for the bill and the people, a tip choice, a toggle, and what each person pays"></td>
</tr>
<tr>
<td width="50%"><img src="assets/screenshots/console-system.png" alt="A system data prompt: a red header, the edit to Atmosphère's system_settings.ini as a diff, and the allow and reject buttons"></td>
<td width="50%"><img src="assets/screenshots/console-phone.png" alt="Phone and PC: the server switch, the address, sign-in by QR code, the code to type instead, the paired devices and PCs, and two QR codes: one for OpenCode's app, one for a browser"></td>
</tr>
<tr>
<td width="50%"><img src="assets/screenshots/console-commands.png" alt="The command palette: new, switch, rename and archive sessions, jump to a message, find, ask a side question, fork, undo and redo"></td>
<td width="50%" align="center"><img src="assets/screenshots/webui-phone.png" width="300" alt="The WebUI on a phone"></td>
</tr>
<tr>
<td width="50%"><img src="assets/screenshots/console-editor.png" alt="The code editor: tabs for config.json, README.md and main.lua, the path as breadcrumbs, line numbers and Lua in colour, and the buttons at the bottom"></td>
<td width="50%"><img src="assets/screenshots/console-explorer.png" alt="The explorer on the left: the SD card as a tree, with the files the agent changed marked in green and orange"></td>
</tr>
<tr>
<td width="50%"><img src="assets/screenshots/webui-editor.png" alt="The WebUI's editor: main.lua with line numbers and Lua in colour, and the attach, copy path, download and save buttons"></td>
<td width="50%"><img src="assets/screenshots/webui-folders.png" alt="The WebUI's Open folder window: places on the left, the folders of switch/lumen on the right, and the Open lumen button"></td>
</tr>
<tr>
<td width="50%"><img src="assets/screenshots/webui-terminal.png" alt="The WebUI's terminal panel under a chat: nxsh greps Atmosphère's settings, then git, lua and node print their versions"></td>
<td width="50%"><img src="assets/screenshots/webui-console.png" alt="The WebUI's Console tab beside a chat: a picture of the console's screen, and the controller's buttons and sticks below it"></td>
</tr>
<tr>
<td width="50%"><img src="assets/screenshots/console-keyboard.png" alt="The built-in keyboard under a chat, suggesting the switch/ folder for an @file being typed"></td>
<td width="50%"><img src="assets/screenshots/console-keyboard-floating.png" alt="The floating keyboard, small like the iPad's, in AZERTY, holding e to show è é ê ë and more"></td>
</tr>
</table>

</details>

---

## Controls

| Button | Does |
|---|---|
| **A** | Type a prompt with the built-in keyboard (see below). A USB keyboard also works |
| **X** | Command palette |
| **Y** | Sessions |
| **L / R** | Switch agent (Build, Plan…) |
| **+** | Menu: models, providers and keys, Phone & PC, the FTP server and MTP over USB, themes, updates, settings, the performance overlay, and Drawing: GPU (SDL2) or CPU (the framebuffer, without SDL2's window), from the next start |
| **−** | Help |
| D-pad, left stick | Move in menus; in the chat, scroll |
| Right stick, **ZL / ZR** | Scroll |
| **← / →** | Previous and next prompt from history |
| **B** twice | Stop the agent while it works |
| Touch | Tap to press, drag to scroll, flick to fling |

The menus speak English, French, Spanish, German, Russian, Chinese
(simplified) and Japanese: the console's language, or the one picked in
**+** › Settings › Language (Settings › General in the WebUI). The overlay and
the WebUI follow. The texts are in `romfs/lang.tsv`, a line each: corrections
are welcome, and `python3 tools/lang.py` checks the file.

The screens follow OpenCode's terminal app, made for touch and the
controller: the sessions you opened sit as tabs along the top (tap one to
switch, **×** to close it, **+ New session** for a new one), the home screen
has the prompt under the logo with the buttons beside it, and each answer
ends with `■ Build · model · time · speed in tokens per second`. When
thinking is hidden, a `+ 2 thoughts` line stands for it: tap it to show
the thinking.

In a permission prompt: **A** allows once, **X** allows always, **B**
rejects, and **Y** rejects with a message for the agent.

Prompts work like OpenCode's: `/command` runs a command (`/new`, `/undo`,
`/compact`, `/models`, `/open`, `/edit`…), `!ls /switch` runs a shell
command, and `@/path/to/file` attaches a file.

These work in the app and the WebUI:

| Command | Does |
|---|---|
| `/btw` | Asks a side question about the chat, answered without adding to it |
| `/timeline` | Lists your messages, to jump to one or carry on from there |
| `/fork` | Copies the session up to a message into a new one |
| `/find` | Finds text in the chat (in the WebUI, the browser's own search does) |
| `/archive` | Puts the session away; the session list has a row for the archived ones |
| `/stats` | Sessions, tokens and cost, by day and by model |
| `/status` | The version, the model, the WebUI's address, MCP servers, plugins and references |
| `/skills`, `/mcps`, `/pair` | The skills, the MCP servers and plugins, Phone & PC |
| `/automation` | Has the agent make or change prompts that run on a schedule |
| `/reload` | Reads the settings, agents, commands and skills again |

On a wide screen, a panel at the side of the chat shows how full the model's
window is, what the session cost, the MCP servers and the to-do list;
`/sidebar` hides it. **+** on a model makes it a favorite, and on a
session pins it: both come first in their lists.

`/effort` (also `/variants` and `/thinking`, as in OpenCode) changes how
much the model reasons: Opus 5.5 goes from `low` to `max`, GPT-5.1 from
`none` to `high`, Gemini 2.5 Flash can turn thinking off. The levels come from
the model catalog, so each model only offers the ones it takes. The pick is
remembered for that model, shows after its name under the prompt (tap it for
the next one), and each answer says which one it used. In the WebUI it is the
chip next to the model, and **ctrl+t** steps through them. `/thinking hide`
and `/thinking show` hide or show what the model thinks.

### The keyboard

**A** opens OpenCodeNX's own keyboard under the chat, so you can still
read while you type. Tap the keys, or use the controller:

| Button | Does |
|---|---|
| D-pad, left stick | Move between the keys |
| **A** | Press the key. Hold it for accents (é è ê ë…) |
| **B** | Delete. Hold it to keep deleting, then whole words |
| **Y** | Space |
| **X** | Shift. Twice quickly for caps lock |
| **L / R** | Move the cursor |
| **ZL** | Take the first suggestion |
| **ZR** | Send |
| **+** | Next layout |
| **−** | Hide the keyboard |

With your fingers: hold a key for its accents, slide on the space bar to
move the cursor, hold delete to keep deleting, and tap in the prompt to put
the cursor there. The bar above the keys suggests `/commands`, files and
folders after `@`, shell commands after `!`, words from your chat, and your
last prompts when the prompt is empty.

**+ › Keyboard** sets the rest:

* **Where it sits:** docked at the bottom, floating like the iPad's small
  keyboard (drag it by the bar at its bottom, or hold **ZL** and push the
  right stick; it snaps to the edges), split
  for thumbs, or one-handed on the left or the right.
* **Key size and opacity**, and a row of **code keys**: Tab, Esc, Ctrl,
  arrows and brackets. Ctrl + A, C, X, V, Z and Y select all, copy, cut,
  paste, undo and redo.
* **Dual-stick typing:** each stick points at a key on its half of the
  keyboard, and **L** and **R** type them. Faster than the d-pad once you
  are used to it.
* **Snippets:** put `{"fix": "Fix the failing tests and run them again"}`
  in `sdmc:/switch/OpenCodeNX/snippets.json`, then type `;fix` and pick it.
* **Rumble on each key**, a short HD Rumble click.
* The **Nintendo keyboard**, if you prefer it.

Built-in layouts: English (US and UK), Français (AZERTY), Deutsch and
Schweiz (QWERTZ), Español, Italiano, Português, Svenska / Suomi, Norsk /
Dansk, Polski, Türkçe, Dvorak, Colemak, Русский, Українська, Ελληνικά,
한국어 (2-set, letters join into syllables as you type) and 日本語 (romaji
turns into kana). The first time, the layout follows the console's language.

<details>
<summary><b>Making your own layout</b></summary>

<br>

Put a JSON file in `sdmc:/switch/OpenCodeNX/keyboards/` and pick it in
**+ › Keyboard › Layouts**. A row is a string of keys, or a list where a key
can say what shift types, its long-press choices and its width:

```json
{
  "id": "my-azerty",
  "name": "My AZERTY",
  "currency": "€",
  "rows": [
    "azertyuiop",
    "qsdfghjklm",
    ["w", "x", "c", "v", "b", "n", {"out": "é", "shift": "É", "more": ["è", "ê"]}]
  ]
}
```

Shift, delete and the bottom row are added around your rows. Up to 5 rows
of up to 14 keys. A layout with the id of a built-in one replaces it.
`"compose": "hangul"` or `"kana"` joins letters as the Korean and Japanese
layouts do.

</details>

### Folders, files and the editor

Like VS Code, OpenCodeNX works in a folder of your SD card.

* **Open folder** (**X › Open folder**, `/open`, or tap the folder in the
  status bar): your recent folders, and places to start from such as
  `/switch`, `/atmosphere`, `/config` and `/bootloader`. The agent works
  there: relative paths, `AGENTS.md` and the project's config come from
  it. Each session keeps its own folder, and new sessions start in the last
  one you opened.
* **Explorer** (`/files`): the folder as a tree on the left. **A** opens a
  folder or a file, **X** creates, renames, duplicates and deletes, **Y**
  attaches the file to your prompt as `@path`, and **−** searches every
  file name in the folder. The files the agent changed in this session are
  marked: green for new, orange for changed, red for deleted. In a git
  repository the marks follow `git status` instead (a folder shows what it
  holds), and what `.gitignore` leaves out is drawn faint.
* **Editor** (`/edit path`, or **A** on a file): tabs, line numbers, and
  colours for JSON, INI and TOML, YAML, Lua, Python, JavaScript, C and C++,
  Markdown, shell scripts and diffs.

  | Button | Does |
  |---|---|
  | **A** | Type with the built-in keyboard. Its **ZR** starts a new, indented line, and the right stick moves the cursor |
  | **X** | Save |
  | **Y** | Find. **ZL / ZR** jump between the matches |
  | **+** | Replace, go to line, reload, attach to the prompt, close tabs |
  | **L / R** | Switch tabs |
  | **−** | Undo |
  | D-pad, left stick | Move the cursor. The right stick scrolls |
  | **B** | Back to the chat. The tabs stay open |

  When the agent edits an open file, the editor shows the new version
  right away. If you have unsaved edits, it tells you instead of replacing
  them. Saving system data (`/atmosphere`, `/bootloader`…) asks first and
  keeps a copy of the old file in `backups/`.
* **Changes** (`/changes`, or tap "3 files changed" in the status bar):
  what the agent changed in this session, with each file's diff. **Y**
  undoes one file and leaves the rest, like OpenCode's list of modified
  files.

The WebUI has all of this too: the side panel's **Files** (with the same
git colours) and **Changes** tabs, the editor, and **Settings › Folders**.

Pictures show in the chat: the console's screenshots, images the agent
read, and the ones you attach, under the line that made them. In the WebUI
a click shows one full size, and a click on a file's path in a Read, Write
or Edit line opens it (pictures included). On the console, a tap on a Read,
Write or Edit line opens its file in the editor.

#### Beyond the SD card

**Open folder › Console** opens what's on the console itself, and the agent
can work there too:

| Folder | What it is |
|---|---|
| `/@saves/<user>/<game [id]>` | Each user's game saves, like JKSV. **Device** holds the saves that belong to no user |
| `/@nand/system`, `/@nand/user` | The NAND partitions |
| `/@system-saves/<id>` | The system's own saves |
| `/@romfs/<game [id]>` | Installed games' files, read-only. Mods go in `/atmosphere/contents/<id>/romfs` |
| `/@nand/safe`, `/@nand/prodinfof` | Read-only: PRODINFOF holds the console's calibration data, which can't be made again |

Changes there are system data: they ask first and keep a copy of the old
file in `backups/`, and a save is written back as soon as you save it.
Close a game before changing its save. The folder picker shows whether
you're on sysMMC or emuMMC. Going online after changing system files can
get a console banned.

### The Web

The agent reads pages with **webfetch** (as Markdown, text or HTML) and
searches with **websearch**. For APIs, forms and logins it has **http**:
any method, headers, a JSON, form or raw body, file uploads, and downloads
saved to the SD card. Give a request a session name and its cookies and
headers are kept in `web-sessions/`, so a login made once still holds in
the next request and after a restart; the cookies are in the file format
the shell's `curl -b` and `-c` read. Requests that can change something on
a server (anything but GET, HEAD and OPTIONS) ask first, and **Always**
allows that site from then on.

For sites that only work with their scripts running, the agent has a
**browser**: pages are parsed and their JavaScript runs on the console (in
QuickJS, with a DOM, CSS selectors and the cascade, fetch, XHR, cookies,
storage, history and tabs). The agent reads each page as Markdown in which
every link and control has a ref, and clicks, types, picks options, presses
keys and sends forms by those refs, as a person would. Give it the name of
an http session and the two share their cookies. The console browser builds
no layout of its own; with a paired PC that has Chrome, Chromium or Edge, a
**screenshot** shows the page as Chrome draws it (`opencodenx screenshot`
runs there with the browser's cookies), attached for the model and saved in
`screenshots/`. For what only you can do (a sign-in, a captcha), the agent
**shows** you the page: in the Switch's own browser on the console's screen, or
in a Chrome window on the paired PC, whose cookies then come back so the
sign-in holds for the agent too. Downloads saved with **http** show their progress, and one
that stops part way resumes where it stopped.

---
<details>
<summary><b>The Shell</b></summary>

The Switch can't start other programs, so OpenCodeNX has its own shell,
nxsh, built to run bash scripts the way bash does. `bash`, `sh` and
`#!/bin/bash` scripts all run in it, for the agent and after `!` in the
chat.

* **The language:** functions and `local`, arrays and `declare -A`,
  `[[ ]]` with `=~`, `case`, `for`/`while`/`until`/`select`, `$(( ))`,
  here-documents, `<(cmd)`, `${var//a/b}` and the other expansions,
  brace and extended globs, `set -euo pipefail`, `trap`, `getopts`,
  `read`, `printf`, `exec 3>file`, and jobs with `&`, `jobs` and `wait`.
* **At a terminal** (the WebUI's, or `opencodenx term` on a PC): the
  prompt from `PS1` and `~/.bashrc`, lines edited as in bash (the arrows,
  **Ctrl A/E/K/U/W**, Tab completion, history in `~/.bash_history` with
  **Ctrl R**), `>` for a line that goes on, **Ctrl C** to stop a command,
  background jobs reported when they end, `read -p`, `-s` and `-n`, and
  `stty`, `tput`, `clear` and `reset`.
* **Checked against Linux:** the scripts in `tests/shell/` run in nxsh
  and in the real bash with GNU coreutils, GNU sed, GNU grep, GNU tar, gzip, xz,
  GNU patch, GNU bc and dc, OpenBSD netcat, iputils ping, Python's http.server,
  Info-ZIP, Lua, curl and GNU Wget on every build, and must print the same
  thing.
* **Commands:** `help` lists the ones built in. They take the options
  GNU's do and print what GNU's print:
  * text: `awk`, `sort -k`, `uniq`, `cut`, `paste`,
    `join`, `comm`, `tr`, `fold`, `column`, `expand`, `tac`, `nl`,
    `expr`, `seq`, `shuf`, `split`;
  * `sed` (GNU sed 4.9): every command (hold space, `N`/`D`/`P`, branches,
    `a`/`i`/`c`, `r`/`R`/`w`/`W`, `y`, `l`, `e`, `F`, `z`), every address
    (`first~step`, `addr,+N`, `addr,~N`, `0,/re/`, `/re/I`, `M`), `s`
    with `g`, `N`, `p`, `w`, `e`, `I`, `M` and `\U`/`\L`/`\u`/`\l`, and
    `-n`, `-i[SUFFIX]`, `-E`, `-s`, `-z`, `-l`, `-f`, `--posix`,
    `--sandbox`, `--debug`, with GNU's messages and exit statuses. Its
    regular expressions are glibc's: POSIX basic and extended syntax with
    GNU's `\w`, `\b`, `\<`, `\+`, back-references and the longest
    leftmost match, in the C locale or UTF-8;
  * `grep`, `egrep`, `fgrep` (GNU grep 3.11): `-E`, `-F`, `-G` and `-P`
    (Perl patterns with `\K`, lookarounds and `(?i)`), `-e`/`-f`, `-i`,
    `-v`, `-w`, `-x`, `-c`, `-l`/`-L`, `-o`, `-q`, `-s`, `-m`, `-n`, `-b`,
    `-H`/`-h`, `--label`, `-Z`, `-z`, context with `-A`/`-B`/`-C` and
    `--group-separator`, `--color` with `GREP_COLORS`, binary files as GNU
    sees them, `-r`/`-R` with `--include`, `--exclude` and
    `--exclude-dir`, and GNU's warnings, messages and exit statuses.
    `[[ =~ ]]` and `expr :` use the same regular expressions as glibc;
  * `lua`: Lua 5.4 with its whole standard library and the real
    interpreter's options (`-e`, `-l`, `-i`, `-E`, `-W`, `-`, `arg`).
    Files, `io.popen`, `os.execute`, `os.getenv` and `os.exit` go through
    the shell, a run that loops for ever stops at the time limit, and one
    can't take more than 256 MB;
  * `node`: Node.js 22's own library (`fs`, `path`, `events`, streams,
    `buffer`, `util`, `assert`, `readline`, `url`, `zlib` with gzip,
    deflate, Brotli (byte for byte as Node's) and zstd,
    `child_process` through the shell, `fetch`, `vm` with contexts of
    their own and timeouts, `v8`'s serializer byte for byte,
    `AsyncLocalStorage` across timers, awaits and I/O, `domain`,
    `MessageChannel` and `BroadcastChannel` with transfer lists, source
    maps, the `WebSocket` client over `ws:` and `wss:`, `_stream_wrap`'s
    sockets over any JS stream), CommonJS and ES
    modules (`require()` of an ES module too, `import.meta.main`, imports
    with a query or hash, and `module.registerHooks()`'s resolve and load
    hooks for both), TypeScript files (`.ts`,
    `.mts`, `.cts`, and `-e` code) with their types stripped as Node 22
    does, on the QuickJS engine, with Node's error messages, syntax errors
    and stack traces. `node -i` (or `node` with nothing to
    run) is Node's REPL, with its commands, `.editor`, `.save`, `.load`
    and top-level `await`.
    `net`, `dgram` (UDP, with broadcast and multicast), `dns` (lookups,
    and `resolve*()` asking the network's DNS servers itself for every
    record type, over TCP when a reply is too big), `http`, `https` and
    `tls` run on the console's sockets. `tls` and `https` are clients and
    servers on Mbed TLS (TLS 1.2 and 1.3): ALPN, SNI (`SNICallback`,
    `addContext`), client certificates, session resumption (a server's
    `newSession` and `resumeSession` too), the Finished messages and the
    shared signature algorithms, TLS over any stream, and Node's checks
    and errors, worded as OpenSSL words them;
    the trusted roots are the console's own. `http2` runs on nghttp2:
    clients and servers over TLS (h2, `createSecureServer`) or h2c (plain
    TCP or any socket you give it), the compat API, trailers, server push,
    `respondWithFile()`, ping, settings, `altsvc` and
    `performServerHandshake()`, with Node's frames on the wire.
    `crypto` is Node's own, on Mbed TLS with the rest in JavaScript, and
    gives what OpenSSL gives, byte for byte and error for error: every
    digest Node lists (SHA-3, SHAKE, BLAKE2, SM3 and SHA-512/256 too),
    HMAC, PBKDF2, HKDF and scrypt; AES (CBC, CTR, CFB, OFB, GCM, CCM,
    OCB, XTS, key wrap), ARIA, Camellia, SM4, ChaCha20-Poly1305, Triple
    DES and the CMS key wrap (every cipher `getCiphers()` lists); RSA (PKCS#1, OAEP,
    PSS, X9.31, keys of any size), ECDSA and ECDH on every curve
    `getCurves()` lists (the binary ones too), Ed25519, Ed448, X25519, X448, DSA and Diffie-Hellman
    with the MODP groups; keys read and written as PEM, DER, JWK, PKCS#1,
    PKCS#8 (encrypted too), SPKI and SEC1; `X509Certificate` (also from
    `tls` sockets), `Certificate` (SPKAC), primes, and Web Crypto
    (`crypto.subtle`, `CryptoKey`). An SM2 key read from DER stays an
    ECDSA key (OpenSSL makes it an SM2 one, which signs with SM3). Web
    streams go both ways with Node's (`Readable.toWeb()`, `fromWeb()`,
    `Duplex.toWeb()`), and `CompressionStream` runs on zlib. `Intl`
    speaks English, as a Node built with small ICU does: `NumberFormat`
    writes numbers, ranges and their parts as Node 22's does, byte for
    byte; `DateTimeFormat` (and dates' `toLocaleString()`) every option,
    style and range, in every time zone with ICU's names for it, and
    `TZ` sets `Date`'s local time as in Node; `Collator` and
    `localeCompare()` sort in CLDR's root order (Han characters by code
    point, where ICU has radical and stroke); `Segmenter` finds
    grapheme clusters, words (with `isWordLike`) and sentences by
    Unicode 17's rules (ICU's dictionaries for Chinese, Japanese and
    Thai words are not there: a Han character is a word, a Thai run is
    one); `Locale` (with CLDR's likely subtags for `maximize()` and
    `minimize()`, and each region's calendars, week and time zones),
    `ListFormat`, `RelativeTimeFormat`, `PluralRules`,
    `getCanonicalLocales` (with CLDR's aliases) and `supportedValuesOf`
    are there too (not `DisplayNames`). `WebAssembly` runs on the wasm3
    interpreter, with V8's checks, traps and messages: modules, instances,
    memories (shared ones too), tables, globals, tags and exceptions,
    imports from JavaScript and other instances, WebAssembly 2.0 with
    memory64, multiple memories, tail calls, atomics, typed function
    references and `try_table` exceptions (no SIMD, no legacy `try`);
    `wasi` runs WASI programs as Node's uvwasi does, with their
    arguments, environment, clocks and files under the preopened
    directories. `worker_threads` runs each `Worker` on a thread of its
    own, with a copy of the shell: messages, `MessageChannel` ports sent
    between threads, `BroadcastChannel`, `SharedArrayBuffer` with
    `Atomics.wait` and `notify`, `workerData`, `terminate()`, and the
    Worker's output and uncaught errors in its parent. There is no PSK or
    PKCS#12 in `tls`; `cluster`, `inspector` and `trace_events` load and
    answer like Node's in a program with one process;
  * `python3` (and `python`): CPython 3.15 built for WASI, on the same
    wasm3 interpreter. The NRO carries it (about 18 MB): the first time
    `python3` runs, it asks (at a terminal, or with the session's
    permission prompt) and unpacks it into `/switch/OpenCodeNX/python`.
    After an update that brings a newer one, it asks once more. A
    `python-wasi.zip` put in `/switch/OpenCodeNX` is used instead;
    `python3 --runtime install [ZIP]`, `remove` and `version` look after
    it. Scripts, `-c`, `-m`, the REPL and `#!/usr/bin/env python3`
    files run in the shell's folder with its variables; `threading` runs
    each thread on a thread of its own (wasi-threads: wasm3 instances on
    one shared memory); `subprocess` and `os.system` run nxsh commands;
    `socket`, `ssl` (Mbed TLS with the console's roots), `urllib` and
    `http.client` use the console's network; `zlib`, `bz2`, `lzma`,
    `compression.zstd`, `sqlite3`, `hashlib`, `decimal`, `zoneinfo` and
    `pyexpat` are there. **Ctrl C** stops it. There is no `ctypes`, `mmap`
    or `curses`, the SD card has no links, and two `sqlite3` connections
    to one file block each other;
  * `pip` (and `pip3`, `python3 -m pip`): `install` (from PyPI or `-i`,
    `--extra-index-url`, `-f`, `-r` files with hashes, `-c`, extras,
    markers, `--pre`, `-U`, `--no-deps`, `--target`, `--dry-run`),
    `download`, `uninstall`, `list` (`-o`, `--format`), `freeze`, `show
    -f`, `check` and `hash`, with pip's messages. Packages come as wheels
    that are pure Python (`py3-none-any` and the like); console scripts
    become commands. Packages that need compiling can't be installed;
  * `tcc`: TinyCC, a C compiler. `tcc -run prog.c [args]` compiles a C
    program into memory and runs it in the shell's folder with its
    stdin, stdout, files and variables; `-c` writes `.o` files that a
    later `-run` links in, `-E` prints the preprocessed source, and `-I`,
    `-D`, `-U`, `-W`, `-g`, `-O` and `-std` work as in tcc. Its C library
    has stdio, stdlib (`malloc` up to 256 MB, `qsort`, `system`),
    string, ctype, math, time, setjmp and the basics of unistd, with the
    headers in `/switch/OpenCodeNX/tcc/include`. **Ctrl C** stops a
    program while it reads, writes, sleeps or allocates. On the console
    the code runs in the code memory the system gives JIT compilers (not
    tried on a console yet). There are no threads, sockets or
    executables;
  * files: `ls`, `find` (with `-exec`, `-printf`, `-o`, `!`, `-prune`,
    `-delete`), `xargs`, `stat -c`, `touch -d`, `dd`, `mktemp`, `diff`,
    `cmp`, `od`, `xxd`, `hexdump`;
  * `patch`: unified, context and normal diffs and git's (new, deleted,
    renamed and copied files), with GNU's offsets and fuzz, reversed-patch
    check, `-p`, `-R`, `-N`, `--dry-run`, `.rej` files and `.orig` backups;
  * `bc`: numbers of any size with a `scale`, `ibase` and `obase`,
    functions with `auto` variables and array parameters, `if`, `while`,
    `for`, `print`, `read()`, the `-l` math library (`s`, `c`, `a`, `l`,
    `e`, `j`) and GNU's line wrapping, messages and `-s`/`-w` checks;
  * `dc`: the reverse-Polish calculator, with bc's numbers, registers
    that are stacks with arrays, strings and macros (tail calls, `q`,
    `Q`), `?`, `!`, `-e`/`-f`, `~/.dcrc` and GNU's messages;
  * `nc` (OpenBSD netcat): TCP and UDP clients and listeners (`-l`,
    `-k`), port scans with `-z` over lists and ranges, `-v` reports,
    `-w`/`-q` timers, `-N`, `-C`, `-d`, `-s`/`-p`, `-4`/`-6`, telnet
    answers (`-t`) and SOCKS 4/5 and HTTP CONNECT proxies (`-x`, `-X`);
  * `serve`: a file server on port 8000 that answers as
    `python3 -m http.server` does: folder listings, `index.html`, the
    MIME type of each file, `HEAD`, `If-Modified-Since`, keep-alive with
    `-p HTTP/1.1`, its error pages and its log, with `-b`, `-d` and a
    port, and HTTPS with `--tls-cert`, `--tls-key` and
    `--tls-password-file` (Python 3.14's options, on Mbed TLS); on the
    console it also prints the address to open from a phone or PC;
  * `ftpd`: the app's FTP server for a folder (port 2121, `-p`, `-u`,
    `-P`), until it is stopped; the menu's FTP server is the same one;
  * `ping` (iputils): echo requests with iputils' reply lines and
    statistics, `-c`, `-i`, `-W`, `-w`, `-s`, `-t`, `-p`, `-q`, `-D`, `-O`
    and `-4`/`-6`. Where ICMP isn't allowed (the console, a locked-down
    container) it times TCP connections to port 80 instead and says so;
  * `tcping`: times TCP connections to a port, in ping's format, and says
    whether the port is open, closed or silent;
  * `watch` (procps): runs a command every `-n` seconds with its title
    line, `-g`, `-e`, `-q`, `-x`, `-t` and `-p`; the output is a stream,
    so it prints each screen that changes;
  * `ssh`, `scp` and `sftp` (OpenSSH 10's, on libssh2): `ssh` runs
    commands on other machines with stdin, stdout, stderr and the exit
    status passed through, reads `~/.ssh/config` (`Host`, `Match`,
    `Include`), keeps `known_hosts` as OpenSSH does (hashed names, the
    warning for a changed key) and logs in with Ed25519, ECDSA and RSA
    keys (with passphrases), passwords and keyboard-interactive; `-G`,
    `-Q`, `-N`, `-s`, `-tt`, `-W` and the `-o` options. Jump hosts work
    (`-J` and `ProxyJump`, in chains), and so does a `ProxyCommand` of
    `ssh -W`, `nc`, `ncat`, `connect-proxy` or `socat`, straight or
    through a SOCKS4, SOCKS5 or HTTP proxy (the console runs no other
    programs). Ports forward with `-L`, `-R` and `-D` (a SOCKS4/5 proxy,
    on either side) or `LocalForward`, `RemoteForward` and
    `DynamicForward`, with `GatewayPorts` and `ExitOnForwardFailure`, and
    `-f` keeps the connection going in the background (`ps` lists it,
    `kill` stops it). `ssh-agent` keeps keys in the app (`-t`, `-a`,
    `-k`, a command to run under it) and `ssh-add` adds, lists (`-l`,
    `-L`), tests (`-T`), removes and locks them; `ssh` logs in with the
    agent's keys and forwards it with `-A`, so the far side's `ssh` and
    `git` sign with them. Security keys (`-sk` types) need a USB device
    the console doesn't have, so they say so. `scp` and `sftp` go through
    all of this too. `scp` copies files and
    folders over SFTP (`-r`, `-p`, globs, `-O` for the old protocol, and
    remote to remote through the console) and `sftp` runs its commands
    from `-b` or stdin. `ssh-keygen` makes keys in OpenSSH's format
    (`-t`, `-b`, `-N`, `-C`), changes passphrases and comments, prints
    fingerprints and their pictures, and does `-y`, `-e`, `-i`, `-F`, `-R`
    and `-H`. `ssh-keyscan`, `ssh-copy-id` and `sshpass` come with them.
    At a terminal, `ssh` gives the far side one too (`-t`, `-T` and
    `RequestTTY` as OpenSSH decides), passes on its size, takes the `~.`,
    `~?` and `~~` escapes (`-e`, `EscapeChar`), and asks for passwords,
    passphrases and new host keys in OpenSSH's words. The agent's commands
    have no terminal to ask on, so there a new host is added as with
    `accept-new`, and passwords come from `sshpass` or `SSH_ASKPASS`;
  * `git` (git 2.43's commands and messages, on libgit2): `init`,
    `status` (long, short, porcelain v1 and v2), `add` (`--chmod` too), `rm`, `mv`,
    `commit` (`-a`, `--amend`, `--fixup`, `-C`, `--trailer`..., and the
    message in `$GIT_EDITOR` when none is given, as git asks for it), `log` and
    `show` with git's formats (`--graph` too, and `--color` like git's),
    `diff` (with `--stat`, `--raw`, `--color` and the combined diffs git
    shows during a conflict), `branch` and `tag` (with `--sort` and `--format`),
    `for-each-ref` (every format atom, `version:` sorting, `%(if)` and
    `%(align)`, the quoting options and the filters), `worktree` (`add`,
    `list`, `lock`, `unlock`, `move`, `remove`, `prune`, `repair`; and the
    other work trees' branches in `branch`, `checkout` and `branch -d`),
    `bisect` (`start`, `good`, `bad`, `skip` with ranges, `run`, `replay`,
    `log`, `visualize`, `reset`, custom terms and pathspecs, picking the
    same commits as git), `notes` (`add`, `append`, `copy`, `edit`, `show`,
    `list`, `remove`, `prune`, `merge` with its strategies and `--commit`;
    the notes `log`, `show` and `format-patch` print, and notes carried over
    by `commit --amend` and `rebase` when `notes.rewriteRef` is set), `switch`,
    `checkout` (`--ours`, `--theirs`, `-m`), `restore`, `reset`, `merge`
    (several branches at once too, with git's octopus strategy),
    `rebase` (`-i` with every todo command, `-r`/`--rebase-merges` that
    redoes the merges, `--update-refs`, `--onto`, `--root`, `-x`,
    `--autostash`, `--autosquash`, fork points, `--apply` with `am`'s
    patches and messages,
    and `--continue`, `--skip`, `--abort`, `--edit-todo` after a stop),
    `stash`, `tag`, `cherry-pick`, `revert`, `apply` (hunks found where
    lines moved, as git finds them, and `-v` saying where they went),
    `blame`, `grep`,
    `clean`, `describe` (several `--match` and `--exclude`), `reflog` (`expire` and `delete` too), `format-patch` (the same mails as git's:
    non-ASCII names and subjects encoded, cover letters with their
    shortlog and diffstat, `--thread`, `--base`, `-v`, `--rfc`, signoffs,
    binary patches), `am` (mailboxes from `format-patch` or any mail with
    a patch: encoded names and subjects, quoted-printable and base64
    bodies, in-body headers, `--scissors`; `-3`, `-s`, `-k`, `-m`, and
    `--continue`, `--skip`, `--abort`, `--quit`, `--allow-empty`,
    `--show-current-patch` after a stop), `archive` (tar, tar.gz
    and zip, the same bytes as git's, with `export-subst` and
    `export-ignore`), `submodule` (`add`, `status`, `init`, `update` with
    `--remote`, `--merge`, `--rebase` and `--recursive`, `deinit`, `sync`,
    `foreach`, `summary`, `absorbgitdirs`, `set-url`, `set-branch`; and
    submodules in `status`, `diff --submodule`, `mv` and `rm`), the
    housekeeping commands: `gc` (`--auto`, `--prune`, cruft packs),
    `prune`, `repack` (`-a`, `-A`, `-d`, `--cruft`), `prune-packed`,
    `pack-refs`, `count-objects`, `commit-graph`, `fsck` (git's dangling,
    unreachable and broken-link reports, `--lost-found`, `--root`,
    `--tags`, `--connectivity-only`) and `maintenance` (`run` with its
    tasks, `register`, `unregister`), and the plumbing
    commands, and the other repositories: `clone` (`--depth`, `--bare`,
    `--mirror`, `-b`, `--single-branch`, `--recurse-submodules`,
    `--separate-git-dir`), `fetch` (`--prune`, `--tags`,
    `--all`), `pull` (merge, fast-forward or `--rebase`), `push` (`-u`, `--tags`,
    `--force-with-lease`, `--delete`, `--porcelain`), `remote` and
    `ls-remote`, over HTTPS, SSH (with the `ssh` command's keys and
    `GIT_SSH_COMMAND`) or local paths, with stored credentials from
    `~/.git-credentials`. Every file it changes can be undone with the session;
  * checksums: `md5sum`, `sha1sum`, `sha256sum`, `sha512sum` (with `-c`),
    `cksum`;
  * archives: `tar` (create, extract, list, append, update, `--delete`;
    GNU, ustar and pax formats; it sees by itself how an archive is
    compressed), `gzip`/`gunzip`/`zcat` (and old `.Z` files), `bzip2`,
    `xz`/`lzma`, `zstd`, `zip` and `unzip`;
  * system: `date -d`, `timeout`, `uname`, `id`, `ps`, `free`, `uptime`,
    `nproc`;
  * network: `curl` on libcurl, as curl has it (`-X`, `-H`, `-d` and
    `--data-urlencode`, `--json`, `-F` uploads, `-G`, `-o`, `-O`, `-J`,
    `-L`, `-I`, `-i`, `-u`, cookies with `-b` and `-c`, `-k`, `-w`, `-C -`
    to resume, `-T`, `-v`, and curl's exit codes; `file://` is the SD
    card), `wget` as GNU Wget has it (`-c` to resume, retries that pick
    up where a dropped connection stopped, `-O`, `-P`, `-N`, `-nc`, `-S`,
    `--spider`, `-i`, `-q`/`-nv` and its log, dots or a bar at a terminal,
    and whole sites with `-r`, `-l`, `-np`, `-A`/`-R`, `-p`, `-k`, `-m` and
    robots.txt); and `jq`, `base64`.
* **Safe:** a script that nests too deeply stops with an error instead of
  crashing the app.
</details>

---

### Background work

The agent can start subagents and shell commands in the background and keep
working while they run, several at once: a build, a download, a server, or
two searches side by side. A command's output goes to `jobs/<id>.log` as it
comes. When one ends, the agent hears about it and goes on with its result;
meanwhile it can check on them, wait for one or stop one
(`task_status`, `task_wait`, `task_cancel`). Every session works on its own,
so several sessions can be busy at the same time, and the session lists show
what each one is doing ("thinking", "shell: make", "waiting for permission").

* **Tasks**: on the console, **X › Tasks** (or the "tasks running" count at
  the bottom) lists them with their state and time; A opens a subagent's
  session or a command's output, X stops one. In the WebUI they are in the
  side panel's **Tasks** tab.
* A toast and a short rumble say when a task ends, or when a session needs
  you. The console stays awake while anything works, and in title override
  the HOME menu leaves OpenCodeNX running until the work is done. With the
  WebUI on, it keeps running behind the HOME menu even when idle, so the
  WebUI and the overlay keep working. Started from the album, the system
  pauses it there: close it instead, and the chat agent takes over.

**Automations** are prompts that run by themselves: at a time, every so
often, or on days of the week. Make them in the WebUI's Automations page, or
ask the agent ("every weekday at 9, check my homebrew for updates", "remind
me here in 20 minutes") or type `/automation`; the agent asks before it adds
or changes one. They run while OpenCodeNX is open, and one missed while it
was closed waits for its next time.

### Other sessions

The agent can look at your other chats when you refer to one: list them,
search their text, and read the part it needs, from before a summary too.
When you ask, it can also rename a session, start a new one, send a prompt to
another or stop it; those last three ask first (the `session` permission).

### MCP servers

Tools from MCP servers join the agent's own, named `server_tool` as in
OpenCode, and ask before they run like any other tool. Add servers in the
WebUI (**Settings › Extensions**), or in the `mcp` section of
`opencodenx.json`, which takes OpenCode's form:

```json
{
  "mcp": {
    "github": {
      "type": "remote",
      "url": "https://api.githubcopilot.com/mcp/",
      "headers": { "Authorization": "Bearer {env:GITHUB_TOKEN}" }
    },
    "notes": { "type": "local", "command": ["node", "/switch/mcp/notes.js"], "environment": { "NOTES_DIR": "/notes" } }
  }
}
```

* **Remote servers** speak MCP's streamable HTTP, or the older HTTP + SSE
  form for servers that still use it.
* **Local servers** run in nxsh on the console, so a server written for
  `node` or `python3` runs there as it is. On a PC, `"nxsh": true` does the
  same; without it the command runs as a program of the PC.
* A server that stops is started again; one that fails says why in the
  list. On the console, **+ › MCP servers & plugins** shows each one's
  state and turns it on or off; in the WebUI, Extensions also edits and
  removes them. Header and environment values stay on the console: the
  WebUI shows dots in their place.
* A server's **resources** (documents, records) are there for the agent to
  list and read, pictures included, and its **prompts** are commands:
  `/github:review_pr 42` fills in the prompt's arguments in order.
* `opencodenx mcp` lists the servers and their tools on a PC, and
  `"enabled": false` keeps one in the file but off.

### Plugins

OpenCode plugins run on the console too, in JavaScript or TypeScript. Put
their files in `/switch/OpenCodeNX/plugin/` (for every project) or a
project's `.opencode/plugin/`, or name them in the `plugin` list of
`opencodenx.json`, as in OpenCode:

```json
{ "plugin": ["./tools/notify.js", "opencode-wakatime", ["my-plugin", { "level": 2 }]] }
```

```js
// /switch/OpenCodeNX/plugin/guard.js
import { tool } from "@opencode-ai/plugin";

export const Guard = async ({ directory, $, client }) => ({
  "tool.execute.before": async (input, output) => {
    if (input.tool === "read" && output.args.filePath.endsWith(".env")) throw new Error("Don't read .env files");
  },
  event: async ({ event }) => {
    if (event.type === "session.idle") await client.tui.showToast({ body: { message: "Done", variant: "success" } });
  },
  tool: {
    today: tool({ description: "Today's date", args: {}, execute: async () => (await $`date`.text()).trim() }),
  },
});
```

* Both of OpenCode's shapes load: a plugin function returning hooks
  (`@opencode-ai/plugin`), and `Plugin.define({ id, setup })`
  (`@opencode/plugin`), whose `ctx.tool.transform`, `ctx.tool.hook`,
  `ctx.permission.hook`, `ctx.shell.hook` and `ctx.event.subscribe` work.
* The hooks that run: `tool`, `tool.execute.before` and `.after`, `event`
  (every event, as OpenCode's bus sends it), `permission.ask`, `shell.env`,
  `chat.params` and `experimental.chat.system.transform`. The others load
  without error, and the Extensions page lists them as not used.
* A plugin gets `client` (OpenCode's SDK, on the console's own server),
  `$` (Bun's shell, on nxsh), `directory` and `project`. `tool.schema`
  builds the arguments as zod does, and a plugin's own zod works too.
* Packages are read from a `node_modules` folder on the SD card (in the
  project, or `/switch/OpenCodeNX/node_modules`): install them on a PC with
  `npm install` and copy the folder.
* The plugins run in one `node` of nxsh with the app. With the app closed,
  the chat agent goes without them. **+ › MCP servers & plugins** and the
  WebUI's **Settings › Extensions** list what loaded, their tools and hooks,
  and why a plugin failed.

### Files from a PC: FTP and MTP

Two switches in the **+** menu share the SD card with a PC, without taking
the card out:

* **FTP server**: on port 5000 (+ › FTP server sets the port, a user name
  and a password). Type the address it shows (`ftp://192.168.x.x:5000`) in
  FileZilla, WinSCP, Windows Explorer or Finder. Passive and active mode,
  resumed transfers, MLSD, renames and dates all work. Without a password
  anyone on the network can change the card, so set one on a network you
  don't trust.
* **MTP over USB**: connect the console to a PC with a USB-C cable in
  handheld mode, and the card shows up as a "Nintendo Switch" device, like
  a phone: Windows Explorer and Linux file managers open it as it is, and
  on a Mac OpenMTP or Android File Transfer does. Copy, rename, move and
  delete files and folders.

Both stay on across restarts until they are turned off, and only the SD
card is shared (never the system's own partitions).

### OpenCode's phone app

OpenCode's own app for iPhone works with the console as with an OpenCode
server: its sessions, their messages, the agent's answers as they come,
permission prompts, questions, models and agents. The console speaks
OpenCode's newer HTTP API (`/api`, with its event stream) next to the one
the WebUI uses, and every answer is checked against OpenCode's published
schema in the tests.

1. Open **+ › Phone & PC**. It shows two QR codes: the top one, **OpenCode
   app**, holds what `opencode pair` shows for the app to scan; the one
   under it, **Browser**, is a link for the phone's camera, which opens the
   WebUI signed in. The WebUI has the app's code too, in **Settings › Phone
   & PC**, with a link to copy for a phone that has both the WebUI and
   OpenCode's app on it.
2. In the app, tap **Scan Pairing Code** and scan the top one (or tap
   **Paste** there with the link copied). It signs in with that one-time
   code, as with `opencode serve`. The app's other
   form, an address and a password, only works if you set a password
   (`server.password`); with the QR code there's nothing to type.

The phone has to reach the console's address, so it must be on the same
Wi-Fi, or on a VPN such as Tailscale that reaches the console's network. OpenCode's own tunnel (the `opentunnel.xyz` addresses) is for its
desktop server and doesn't reach a console. The console tells the app what
it is (its version reads `2.4.5+opencodenx…`): it is OpenCodeNX answering
in OpenCode's format, not OpenCode itself.

### A paired PC

For what the console has no tools for (a compiler, `npm install` with
native modules, a devkitPro build), pair a PC and the agent sends that work
there.

1. Build `opencodenx` on the PC (see **Building**).
2. Run `opencodenx runner CODE` with the code from **+ › Phone & PC**. It
   finds the console on the network by itself; or give it the address under
   the QR code, `opencodenx runner http://192.168.1.20:4096/auth/connect/CODE`.
3. Leave it running. It connects again by itself, and the PC shows up
   under **Paired PCs** on the console and in the WebUI's settings.

* **The runner tool:** while a PC is connected, the agent has a tool that
  runs a command there, with the output as it comes. It asks first, like
  the shell, and the session's folder goes with it: the files are copied
  to `~/OpenCodeNX/` on the PC before the command and the changes come
  back after, so they are in the session's undo like any other edit.
  A file changed on both sides is kept as the console has it before the
  command, and as the PC has it after. `node_modules/`, `__pycache__/`, `.venv/` and the
  folders and patterns in a `.runnerignore` stay where they are.
* **From the shell:** `runner make` does the same from nxsh (`-n` without
  copying the folder), and `runner` alone lists the PCs.
* **A terminal on the PC:** the screen button in the WebUI's terminal
  panel opens bash on the PC in a tab, in its copy of the session's folder
  (`vim`, `top` and the rest work, and the changes come back when it
  ends). `runner -t` does the same at any nxsh terminal.
* **Homebrew:** `--install FILE.nro` (and the tool's `install`) puts a
  built `.nro` in its `/switch/` folder on the SD card, after asking.
* **Options:** `--workspace DIR` for another folder on the PC, `--name NAME`
  for the name the console shows, and `--forget` to unpair.
* **Safe:** the code works once. The PC and the console agree on a key
  from it (X25519), and everything between them is encrypted and checked
  (ChaCha20-Poly1305). Commands run on the PC as you, in its workspace.
  Remove the PC on the console and it is cut off.

---
### Homebrew apps

**Menu › Homebrew** lists every `.nro` on the SD card (`/switch`, like the
homebrew menu) with its name, version and author; **A** opens one
(OpenCodeNX closes and the app starts). The agent sees the same list with
the `homebrew` tool, along with each app's icon, and can start or delete an
app when you ask.

Ask the agent for a new one ("a tip calculator", "a reaction game", "a
to-do list for the couch") and it makes a real homebrew app: it writes it
in Lua or JavaScript and builds `/switch/<id>/<id>.nro`, with its own name,
version and icon in the homebrew menu. Its sources sit next to it in
`/switch/<id>/source/`, so you can ask for changes later.

* **What they can do:** draw (rectangles, lines, circles, text in the
  console's font, PNG images), read the buttons, sticks and touch screen,
  build menus with a small ui kit (buttons, toggles, sliders, choices, text
  fields with the keyboard; the D-pad moves between them), keep data across
  runs (in `/config/<id>/`), and fetch from the web.
* **How the agent checks its work:** it runs the app without a screen,
  presses buttons on given frames, and looks at a picture of the result
  and at the widgets as text, before it builds it.
* **Leaving one:** **+** and **−** together. Started from OpenCodeNX, it
  comes back to OpenCodeNX; started from the homebrew menu, it goes back
  there.
* **Size:** each app is a copy of OpenCodeNX's program (about 20 MB, without
  Python) that starts straight into the app.
* On a PC, `opencodenx-ui --app DIR` runs one in a window.

---
<details>
<summary><b>Console control</b></summary>
### Console control

With Atmosphère, the agent gets a `console` tool for the console itself,
while a game runs. It's on from the first start (**Settings › Console
control** turns it off): the app installs the OpenCodeNX sysmodule, a small
background service of its own that starts with the console and keeps
working when the app is closed, and updates it with the app. It needs
firmware 23.0.1 or later: on an older one the app installs none of it (the
sysmodule, its chat agent, the overlay) and **Console control** says so.

* **Few threads:** the threads every system program shares are few, and
  Atmosphère's error screen needs some to show. The sysmodule keeps four,
  the overlay two, and the chat agent a handful at most; the chat agent
  never takes the console's last 8, and ends only when the console stays
  short of them for 5 seconds.
* **Light in the background:** the sysmodule keeps no web page and no
  video of its own. The WebUI is the app's: it answers while OpenCodeNX
  is open (and while the chat agent below runs). The sysmodule only looks
  every few seconds whether the app still answers, to know when it closed.
* **When it doesn't answer:** **Settings › Console control** says why:
  not installed, the console wouldn't start it, it stopped with an error
  (with the name of Atmosphère's crash report), or it runs without
  answering (with the last line of its log). **Restart the sysmodule** is
  in the same menu, and the app also restarts it once by itself when it
  starts. The `console` tool's errors give the same reason.
* **When the port is taken:** if another program has the WebUI's port
  (4096), the app takes the next free one, says which, and moves back to
  4096 once it's free.
* **Chat with the app closed:** the overlay keeps chatting while the app
  is closed. Write to the agent there (or press A): the sysmodule starts
  a second, smaller service, OpenCodeNX-chat, which runs the agent (and,
  while it runs, the WebUI at the usual address) on its own. It stops 5
  minutes after its last message once the agent is done, and as soon as
  the app opens. When
  it stops, its process ends for sure: if something in it hangs, it ends
  itself 20 seconds later, and the sysmodule stops one still there, so
  the next game or homebrew starts normally. It reads your sessions,
  settings and sign-ins from the SD card, and offers only the models of
  the providers you've connected. Its tools are the files, the web,
  `bash` with nxsh's own commands, and the console; `git`, `node`,
  `python3`, `lua`, `tcc` and `ssh` run in the app. It takes 6 to 16 MB
  of the console's system memory, which other sysmodules share, and
  starts only when 10 MB more stay free for games: when there isn't
  enough, the overlay says so (the reason is in
  `/switch/OpenCodeNX/agentd/error.txt`, and its log in `logs/agentd.log`,
  with each turn and model call: the request's size and how long it took
  to send, when the first word came, and the memory left). A long chat
  fits: its model request is written while it goes, a message at a time,
  with no copy of the chat in memory. A model call that runs short of
  memory squeezes the chat's oldest messages to their gist in memory
  (the SD card keeps them whole) and is made again; a turn that still
  runs short ends with the reason in the chat (and in the log, where it
  was), where OpenCodeNX can carry it on.
  **Phone & PC › Chat with OpenCodeNX closed** turns it off.
* **A task keeps going when OpenCodeNX closes:** if the agent is working
  when you close the app, the sysmodule starts the chat agent and it
  carries the task on (when there's memory for it); when the app opens
  again, it carries on whatever the chat agent was doing. Otherwise the
  app picks the task up the next time it opens (within 30 minutes). That
  goes for any end: closed from the HOME menu or by Settings, a crash, or
  the console going off (the task is noted on the SD card as it runs). A
  task that is cut off again each time is carried on twice, then waits for
  you.
* **The console's memory comes first:** the sysmodule and the chat agent
  never take the system memory the console needs. When it runs low, the
  chat agent stops (under 6 MB free, or when the system's shared threads,
  events or IPC sessions run short). The sysmodule doesn't start under
  3 MB free; once running its memory never grows, so it ends only in an
  emergency (under 1 MB for 5 seconds), saying why in **+ › Console
  control** and in the overlay; the app starts it again when there's room. If the console crashes as it starts several times in
  a row, the sysmodule turns itself off instead of starting with it again:
  **+ › Console control › Restart the sysmodule** turns it back on.

* **Screen:** the agent sees what the console shows, and the WebUI's
  **Console** tab shows a picture of it, taken when the tab opens, on
  **New picture**, and a moment after each button, key or touch (no live
  video: it cost the console too much in the background). A tap, a long
  press or a drag on the picture touches the screen there, and the
  buttons below it press the controller's. Buttons and sticks stay down for as long as you hold them,
  with the mouse, a finger or the keyboard (WASD and TFGH for the sticks,
  the arrows for the D-pad, the rest as the tab lists), and a controller
  plugged into the computer plays as one more. **Keys type on the
  console** sends what you type as a USB keyboard instead, for text
  fields. If the browser goes quiet for 3 seconds while it holds something
  (a dropped connection), everything is let go.
* **The dot:** as an iPhone does for its camera and microphone, a dot at
  the top right of the console's screen says it's being used from
  elsewhere: orange while it's controlled (the virtual controller is
  plugged in, or something touches the screen or types), green while it's
  only watched (the Console tab's pictures, or the agent's screenshots).
  It goes 10 seconds after the last press and 3 after the last look, and
  isn't in screenshots.
* **Controller:** buttons, sticks, touch, swipes and typing on a virtual
  controller, in sequences with holds and waits. A sequence played on the
  real controller and the touch screen can be recorded and played back
  later.
* **Plugged in only while it's used:** the first button press or stick
  move plugs the virtual controller in (touching the screen and typing
  don't need it), and it unplugs itself when whoever used it is done: the
  agent when its turn ends or you stop it, the **Console** tab when you
  leave it or after a minute without a press, a macro when it has played.
  Ask the agent to keep it to play along as a second player, or to unplug
  it; the **Console** tab has an **Unplug** button.
* **Game memory:** the running game's memory regions, reading and writing
  (`main+0x1234`, `[heap+0x40]+0x8` for a pointer), searches that narrow
  down a value as it changes, freezing a value, and pausing the game.
* **Cheats:** Atmosphère's cheats for the running game: list, add, turn on
  or off, remove, and save to the game's cheat file.
* **Apps:** what runs, the installed games, starting one (from the app),
  closing it and removing it (asked each time). The agent closes a game
  the way you do, from the HOME menu (HOME, X, Close), so it quits by
  itself; ending one that hangs is a question of its own. When a game the agent
  starts asks who is playing, the sysmodule picks the user (whoever played
  last, or the one the agent names), since the app has closed by then.
* **Sysmodules:** the agent sees the installed ones (sys-clk,
  MissionControl, sys-ftpd...), which run, the RAM each takes and what is
  left, and switches them on or off (asked each time), right away or, for
  those that need it, at the next restart.
* **In a game:** with nx-ovlloader and the Tesla menu or Ultrahand, the
  overlay menu has OpenCodeNX: a panel over the game with the agent's
  sessions (ask it something from its keyboard, answer its permission
  prompts and questions). It keeps to that, so it costs the game little:
  the agent's tasks, the game's cheats, frozen values and macros are in
  the app and the WebUI's Console tab. At the top it shows what
  OpenCodeNX takes of the console (the memory of the overlay, the
  sysmodule and the chat agent, and their share of the processor). B
  closes it, − hides it. While it's hidden, a banner says
  when the agent asks something. When no agent answers (the app closed,
  or paused behind the HOME menu after starting from the album), the
  overlay reads the sessions and their last messages straight from the SD
  card, and a message typed there waits and goes as soon as an agent
  answers (it starts the chat without the app when that's stopped, as
  soon as the keyboard opens). A new session's chat opens at once with
  your message and says what it waits for, and you can start another
  meanwhile. A
  message that doesn't reach the agent is kept in the chat and goes again
  once it answers (Y sends it now, X removes it); when that's OpenCodeNX paused behind the HOME menu, Y
  closes it and the chat agent sends it. The keyboard has the app's
  layouts (your console's language picks the first, the globe key the
  next), suggests words (ZL takes the first) and shows the chat above
  what you write. Type with your thumbs, or with the controller: A types,
  B deletes, Y is space, X shift, L and R move the cursor, + sends, and a
  letter held shows its accents. The chat scrolls with the d-pad
  or left stick (held, it speeds up), the right stick, L and R a page, ZR
  and ZL the newest and oldest, or a finger that drags and flings it. The
  agent's thinking shows above its answer, dimmed behind a bar, with how
  long it thought ("Thinking…" while it does). The model is picked there
  too: + in a session, or the Model row for new sessions, lists the recent
  models, the free ones and each connected provider's (a provider with
  many opens on its own list); the session's model shows under its title.
  The WebUI's address is at the top right, as in the app: tap it (or ZR
  on the home screen) for a QR code to open it on a phone. While the
  agent presses buttons, moves the sticks or touches the screen, the panel
  can stay open: its input goes to the game behind it, and the panel lets
  go of the controller and shows what happens ("The agent is playing" at
  the top), then takes the controller back 2 seconds after its last
  input. The agent can also use the panel itself when it means to (the
  console tool's `overlay: true`).
  When its session list doesn't load,
  send the `/switch/OpenCodeNX/logs/` folder with the report: it says which request failed and how, and holds no keys.
  (After sleep or a Wi-Fi reconnect, the console's ports could stop
  answering until it restarted, which the overlay showed as this. The
  sysmodule, the app and the chat agent now open them again by
  themselves.)
* **From a PC:** with "Also from the local network" on, a PC running
  OpenCodeNX can control the console: put the address and the token from
  the settings in `opencodenx.json` as
  `"console": {"url": "http://CONSOLE-IP:4097", "token": "..."}`.
  `opencodenx console-sim` runs a pretend console for trying it on a PC.
* **With the app closed:** the sysmodule keeps working without the app, so a
  PC set up as above can run automations on the console while you play
  ("every morning at 7:05, collect the daily reward"). Run
  `opencodenx serve` on the PC and make the automation in its WebUI. To
  let it press buttons with nobody there to answer, add
  `"permission": {"console": "allow"}` to the PC's `opencodenx.json`;
  otherwise answer its prompts in the PC's WebUI or in the overlay, which
  finds the PC's server by itself. From a PC, the agent starts a game
  from the HOME menu with the controller, as you would. The console has to
  be awake and on the network.
* **Restarts by itself:** when a task needs a reboot (after installing a
  sysmodule or Atmosphère, say), the agent restarts the console through
  hekate straight back into Atmosphère, without stopping at hekate's menu,
  and carries on with the task once the console is up: in OpenCodeNX when
  you open it, or by itself in the chat with the app closed when that's
  on. It boots the hekate_ipl.ini entry that starts Atmosphère on the
  storage in use (emuMMC or sysMMC). On an unpatched console (Erista),
  Atmosphère restarts into hekate's payload set to boot that entry once,
  as Hekate Toolbox does; on a patched one (Mariko, with a modchip),
  hekate_ipl.ini's autoboot is set for that one start and put back as it
  was once the console is up. The agent can also stop at hekate's menu.
  Each restart asks first.
* Each action asks first, like the shell. **Using console control in
  online games can get the console banned from Nintendo's online
  services.** The API is in [sysmodule/README.md](sysmodule/README.md).
</details>

### Report for help

When something goes wrong, **+ › Report for help** puts what's needed to
find out why in one zip, `/switch/OpenCodeNX/logs/report.zip`, and shows
a QR code that downloads it on a phone. The WebUI has it too (**Settings ›
About › Report for help**). In it: every
OpenCodeNX log, the console's newest Atmosphère fatal and crash reports,
and `report.txt` with the versions, the memory, and the sysmodules, game
mods and overlays on the SD card. No API keys and no chats.

---

## Install

1. Download `OpenCodeNX.nro` from the
   [latest release](https://github.com/miiazertyy/OpenCodeNX/releases/latest).
   (Development builds are in the
   [build workflow](https://github.com/miiazertyy/OpenCodeNX/actions/workflows/build.yml)'s
   artifacts. [OpenCodeNX Dev Installer](devinstaller/README.md), a small app of its
   own, downloads the newest one onto the SD card and starts it. The first
   time, it asks for a GitHub token from your phone, with a QR code, so builds
   come straight from GitHub.)
2. Put it in `/switch/OpenCodeNX/` on your SD card.
3. Launch it from the Homebrew Menu. Title-override mode (hold **R** while
   starting a game) gives it the most memory; applet mode works too.

**Then:** ask something. Until you connect a provider, OpenCodeNX uses one
of OpenCode Zen's free models (Big Pickle, marked **Free** in **+ › Models**).
For more, press **+**, open **Providers & API keys**, and pick a provider:
send the key from your phone with the QR code, sign in with OpenRouter, log
in with claude.ai (a Claude Pro/Max subscription), or type it. A free
OpenCode key keeps the free models at $0, and a DeepSeek key is a cheap way
to get more. When a model writes a tool call as text in its own markup
instead of making it (DeepSeek's `<｜DSML｜function_calls>` now and then),
OpenCodeNX hides the markup, runs the call and carries on.

When a newer version is out, OpenCodeNX says so. **+ › Updates** shows what's
new: **Update now** downloads and checks it, and it takes its place when you
close the app (or straight away with **Restart now**). A download that stalls
picks up where it stopped. **Test the update** goes through all of it (the
check, the download, its size, SHA-256 and NRO header, renaming next to the
app) without installing anything, and lists each step with ✓ or ✗; the
WebUI's Settings has the same **Test** button.

---

## Configuration

Everything lives in `sdmc:/switch/OpenCodeNX/`. Each file and folder there
has one job; folders are made when something is first written to them, and
the app clears out what older versions left (logs move to `logs/`, folders
made ahead of use go while empty).

**Your settings and your own files**

| File or folder | Holds |
|---|---|
| `opencodenx.json` | The model, theme, server settings, permission rules, providers, agents and instructions. It uses OpenCode's keys (the old names and OpenCode 2's), and an `opencode.json` is read too |
| `auth.json` | API keys and the claude.ai login, kept apart from the config the way OpenCode does it |
| `state.json` | What you set in the app's menus (the model you picked, the theme, the keyboard, the text size...); it wins over `opencodenx.json` |
| `agents/*.md`, `commands/*.md`, `skills/*/SKILL.md`, `AGENTS.md` | The same as their OpenCode counterparts |
| `keyboards/*.json`, `snippets.json` | Your own keyboard layouts, and the snippets you type as `;name` |
| `automations.json` | The prompts you set to run on a schedule |
| `devices.json` | The phones and browsers signed in, with the QR code or allowed on the console (only a hash of each token) |
| `runners.json` | The paired PCs, each with the key it connects with |
| `console-control.json` | The sysmodule's settings: its port, its token, the WebUI's port (where it looks whether the app is open) |
| `console/sequences/` | Button sequences and macros recorded for console control |
| `.ssh/`, `.gitconfig`, `.config/` | `ssh`'s keys and known hosts, and git's settings: this folder is the home folder (`~`) of the shell |

**What OpenCodeNX keeps for you**

| Folder | Holds |
|---|---|
| `sessions/` | The saved conversations, and `sessions.index` (their titles and times, so the list opens without reading each one) |
| `blobs/<session>/` | The pictures the tools returned in each conversation (screenshots, images read from files), kept out of the conversation's file so it stays small. Deleting a conversation deletes them |
| `snapshots/<session>/` | Each file as it was before the agent changed it in that conversation, for undo and the diff |
| `backups/` | Copies of system files from before the agent changed them |
| `exports/` | Conversations exported as Markdown |
| `plans/` | The plans written in plan mode |
| `screenshots/` | Pages the browser tool saved as pictures |
| `jobs/` | What background tasks printed |
| `tool-output/` | The whole output of a tool call that was cut short in the chat (kept 7 days) |
| `web-sessions/` | The http tool's named sessions: each one's cookies and saved headers, so its logins last across restarts |
| `runner/` | What a paired PC's folder looked like at its last sync |

**Downloaded and unpacked**

| File or folder | Holds |
|---|---|
| `OpenCodeNX.nro` | The app itself, where the Homebrew Menu finds it (+ › Updates and the Dev Installer install it here) |
| `cache/` | The model catalog from models.dev and OpenCode Zen (`models.tsv.gz`), refreshed once a day (set `"models_refresh": false` to keep the built-in one), and the instructions and skills your config names by address |
| `repos/` | The Git repositories in your config's `references`, fetched again once a day |
| `python/` | CPython, unpacked the first time `python3` runs |
| `tcc/` | TinyCC's headers and libraries, from the app |
| `agentd/` | The chat agent's copy of the WebUI's files (`romfs/`), and why it last stopped (`error.txt`) |
| `sysmodule/` | The sysmodule's state: whether it started at boot (`boot-guard`), why it stopped (`stopped.txt`, `disabled.txt`), a memory search's results |
| `.cache/` | Programs' caches (scp's temporary files) |

**Logs**

Every log is in `logs/`, so a report needs only that folder (none of them
holds a key or a token). Each keeps its last 64 KB; the older part goes to
`<name>.1`.

| Log | Says |
|---|---|
| `logs/exit.log` | How far the app's last exit got (when it closes with an error, the step it stopped at) |
| `logs/server.log` | The app's WebUI port: when it stopped working and was opened again |
| `logs/console-control.log` | Why console control wasn't answering, as **+ › Console control** said it |
| `logs/agentd.log` | The chat agent (the app closed): when it started and stopped, and why; each turn and model call |
| `logs/sysmodule.log` | The sysmodule: its port, when the app opened and closed, the chat agent, memory |
| `logs/overlay.log` | The in-game overlay: what it asked and how each request failed |

```json
{
  "model": "deepseek/deepseek-chat",
  "theme": "opencode",
  "server": { "enabled": true, "port": 4096, "password": "" },
  "permission": { "edit": { "/switch/*": "allow" } }
}
```

**A project's own settings.** When you work in a folder, what it keeps for
OpenCode is used too: its `opencode.json`, its `.opencode/` folder (agents,
commands, skills, plugins and settings), and skills in `.claude/skills/` and
`.agents/skills/`.

**More of OpenCode's settings:**

```json
{
  "references": {
    "docs": { "path": "/switch/docs", "description": "Notes about my homebrew" },
    "libnx": { "repository": "switchbrew/libnx", "description": "The library's source" }
  },
  "instructions": ["CONTRIBUTING.md", "https://example.com/rules.md"],
  "skills": ["/switch/my-skills", "https://example.com/skills/"],
  "compaction": { "auto": true, "buffer": "20%" },
  "automations": true
}
```

* `references`: folders and Git repositories the agent is told about and may
  look in when they help. A repository is cloned to `repos/` and refreshed
  once a day; `branch` picks one, and `hidden` keeps an entry out of what the
  agent is told. `/status` shows each one.
* `instructions` and `skills` take addresses as well as files and folders.
* `compaction.buffer`: how much of the model's window stays free before the
  chat is summed up, as a share or a number of tokens.
* `automations`: `false` stops scheduled prompts from starting by themselves.

<details>
<summary><b>Building</b></summary>

<br>

The NRO is built with devkitPro's official Docker image:

```bash
docker run --rm -v "$PWD":/src -w /src devkitpro/devkita64:latest sh -c "apt-get update && apt-get install -y brotli && make -j8"
```

Or natively with devkitA64, libnx and the `switch-sdl2`, `switch-sdl2_ttf`,
`switch-curl` and `switch-zlib` portlibs. A `python-wasi.zip` in the
repository's folder (from `tools/python_wasi.sh`, or the build workflow's
`python-wasi` artifact) goes into the NRO for `python3`; `PYTHON_WASI=path`
names another. With the `brotli` tool installed,
the files in the NRO's romfs are packed with Brotli; without it, with gzip,
and the NRO is about 270 KB bigger:

```bash
make -j8
```

A build is a development build unless it is made for a release: CI names
it after its commit (`dev-5959ce0`, shown in **+ › Updates**), and a local
`make` says `0.0.0-dev`.
To release, publish a release on GitHub with a new tag like `0.2.0` (named
`0.2.0` too). The build workflow starts by itself, builds that version (the
app, the Homebrew Menu and the WebUI all show it) and attaches
`OpenCodeNX.nro`, which the app's updater then finds. It is the only file a
release needs: CPython and the console-control sysmodule are inside it. The
workflow checks that a release gets that one file, unpacked (an NRO, not a
zip, and not the Dev Installer), takes any other file off the release, and checks
the copy GitHub then serves. (GitHub's own "Source code" archives show on
every release; they aren't files on it.) Pushing a tag
(`git tag -a 0.2.0 -m "What's new" && git push origin 0.2.0`) does the same
and makes the release itself, with the tag's message as its notes.

The portable core also builds on Linux and macOS. The build gives you the
`opencodenx` CLI (`run`, an interactive chat, `serve` for the API and WebUI,
`sh` for a script and `term` for nxsh at your terminal),
the unit tests, and `opencodenx-ui`, a desktop preview of the console
interface. It needs CMake, libcurl, zlib, and optionally SDL2 + SDL2_ttf for
the preview:

```bash
cmake -S . -B build && cmake --build build -j8
```

```bash
./build/oc_tests
```

```bash
./build/opencodenx-ui --root ./sdcard
```

`--root` points the virtual SD card at a folder, so nothing outside it is
touched. `--soft` draws the way the console's CPU drawing does (+ › Drawing):
into pixels in memory, with the same fonts and colours as SDL2.

The clip at the top comes from the preview too: `--tour DIR` plays a script
on it, with a scripted model on 127.0.0.1 in place of a real one, and keeps
the frames; `tools/tour_webp.py` (it needs Pillow) makes the WebP:

```bash
./build/opencodenx-ui --tour /tmp/tour && python3 tools/tour_webp.py /tmp/tour/frames assets/tour.webp --width 0 --quality 85
```

`opencodenx tool NAME JSON` runs one tool; with `OCNX_TOOL_IMAGES=DIR` it
keeps the pictures the tool returns (a homebrew app's screen, a page's
screenshot) in DIR.

</details>

---

## Credits

| | |
|---|---|
| [OpenCode](https://opencode.ai) | The design, tools, agents and look this port follows. The WebUI uses its web app's colours, sizes, wording and icons (MIT License, see `romfs/web/opencode-license.txt`) |
| [TomoToolNX](https://github.com/miiazertyy/TomoToolNX) | The app structure, the embedded server and WebUI approach, Phone & PC and the updater |
| [JetBrains Mono](https://github.com/JetBrains/JetBrainsMono) | The console font (SIL Open Font License 1.1, see `romfs/fonts/OFL.txt`) |
| [Inter](https://github.com/rsms/inter) and OpenMono | The WebUI's fonts, as in OpenCode (SIL Open Font License 1.1, see `romfs/web/`) |
| [QR Code generator library](https://www.nayuki.io/page/qr-code-generator-library) | QR codes, by Project Nayuki (MIT License, see `src/ui/qrcodegen.hpp`) |
| [The One True AWK](https://www.cs.princeton.edu/~bwk/btl.mirror/) | `awk`, by Aho, Weinberger and Kernighan, run inside the app (see `src/third_party/awk/LICENSE`) |
| [Lua](https://www.lua.org) | `lua`, by PUC-Rio, run inside the app (MIT License, see `src/third_party/lua/LICENSE`) |
| [QuickJS](https://bellard.org/quickjs/) | The JavaScript engine under `node`, by Fabrice Bellard and Charlie Gordon (MIT License, see `src/third_party/quickjs/LICENSE`) |
| [TinyCC](https://repo.or.cz/tinycc.git) | `tcc`, the Tiny C Compiler by Fabrice Bellard and its contributors, with a few changes marked "OpenCodeNX" (GNU LGPL v2.1, see `src/third_party/tinycc/COPYING`) |
| [wasm3](https://github.com/wasm3/wasm3) | The WebAssembly interpreter under `node`'s `WebAssembly`, by Volodymyr Shymanskyy and Steven Massey, with a few changes marked "OpenCodeNX" (MIT License, see `src/third_party/wasm3/LICENSE`) |
| [Node.js](https://nodejs.org) | `node`'s library is Node's own lib/, its natives written for the console; its HTTP parser follows llhttp's rules (MIT License, see `romfs/js/node/LICENSE`) |
| [Unicode CLDR](https://cldr.unicode.org) and [ICU](https://icu.unicode.org) | `node`'s `Intl` in English: number and date patterns, names and time zones read from Node 22's ICU by `tools/intl_*.js`, the root collation order from CLDR's `allkeys_CLDR.txt`, its likely subtags from `likelySubtags.xml`, and the break properties of the Unicode Character Database (Unicode License v3, see `romfs/js/node/LICENSE-unicode.txt`) |
| [Brotli](https://github.com/google/brotli) | The Brotli under `node`'s `zlib`, by the Brotli authors, its static tables made at first use (MIT License, see `src/third_party/brotli/LICENSE`) |
| [nghttp2](https://nghttp2.org) | The HTTP/2 library under `node`'s `http2`, by Tatsuhiro Tsujikawa and its contributors (MIT License, see `src/third_party/nghttp2/COPYING`) |
| [Mbed TLS](https://www.trustedfirmware.org/projects/mbed-tls/) | The TLS under `node`'s `tls`, `https` and `http2` and the cryptography under libssh2 and `git`, by the Mbed TLS contributors, with a few changes marked "OpenCodeNX" (Apache License 2.0 or GNU GPL v2+, see `src/third_party/mbedtls/LICENSE`) |
| [libssh2](https://libssh2.org) | The SSH library under `ssh`, `scp` and `sftp`, by Sara Golemon, Daniel Stenberg and its contributors, on Mbed TLS with OpenCodeNX's code for Ed25519, curve25519, AES-GCM and OpenSSH key files (BSD 3-Clause License, see `src/third_party/libssh2/COPYING`) |
| [libgit2](https://libgit2.org) | The Git library under `git`, by the libgit2 contributors, on Mbed TLS and libssh2, with a few changes marked "OpenCodeNX" (GNU GPL v2 with a linking exception; its xdiff is GNU LGPL v2.1+; see `src/third_party/libgit2/COPYING`) |
| [llhttp](https://github.com/nodejs/llhttp) | The HTTP parser under `git`'s HTTPS, by Fedor Indutny and its contributors (MIT License, see `src/third_party/libgit2/deps/llhttp/LICENSE`) |
| [TweetNaCl](https://tweetnacl.cr.yp.to) | Ed25519 and curve25519 for libssh2 and `ssh-keygen`, by Daniel J. Bernstein, Wesley Janssen, Tanja Lange, Peter Schwabe, Matthew Dempsky and Sjaak Smetsers (public domain) |
| [OpenSSH](https://www.openssh.com) | `ssh`, `scp`, `sftp`, `ssh-keygen`, `ssh-keyscan`, `ssh-copy-id`, `ssh-agent` and `ssh-add` follow its options, messages, `ssh_config`, agent protocol and file formats (BSD licenses) |
| [sshpass](https://sourceforge.net/projects/sshpass/) | `sshpass` takes its options, messages and exit codes (GNU GPL v2+) |
| [undici](https://github.com/nodejs/undici) and [ws](https://github.com/websockets/ws) | `node`'s `WebSocket` client is ported from undici's, whose frames follow ws (MIT License, see `romfs/js/node/LICENSE`) |
| [amaro](https://github.com/nodejs/amaro) and [swc](https://swc.rs) | `node`'s TypeScript type stripping follows amaro's strip-only mode and swc's fast strip: what is blanked and the errors (MIT License and Apache License 2.0, see `romfs/js/node/LICENSE`) |
| [GNU sed](https://www.gnu.org/software/sed/) | `sed` is a port of its compile.c, execute.c and debug.c, and its regular expressions follow glibc's regcomp.c and regexec.c; the Unicode classes and case tables come from glibc's C.UTF-8 locale (GNU GPL v3, GNU LGPL v2.1+) |
| [GNU grep](https://www.gnu.org/software/grep/) | `grep` is a port of its grep.c, the matching rules of dfasearch.c and kwsearch.c, dfa.c's pattern warnings and gnulib's exclude.c (GNU GPL v3) |
| [GNU patch](https://www.gnu.org/software/patch/) | `patch` is a port of its logic and messages (GNU GPL v3) |
| [GNU bc](https://www.gnu.org/software/bc/) | `bc` and `dc` are ports: bc's grammar, byte code, number routines and math library, and dc's evaluator (GNU GPL v3) |
| [OpenBSD netcat](https://man.openbsd.org/nc.1) | `nc` is a port of its netcat.c and socks.c, as Debian's netcat-openbsd builds them (BSD licenses, see `src/third_party/netcat/LICENSE`) |
| [iputils](https://github.com/iputils/iputils) | `ping` follows its ping.c and ping_common.c: options, messages, schedule and statistics (BSD License, notice in `src/core/nxsh_ping.cpp`) |
| [procps-ng](https://gitlab.com/procps-ng/procps) | `watch` follows its watch.c: options, title line and exit codes (GNU LGPL v2.1+) |
| [CPython](https://www.python.org) | `python3` is CPython for WASI, built by `tools/python_wasi.sh` with the [WASI SDK](https://github.com/WebAssembly/wasi-sdk), zlib, bzip2, liblzma, zstd and SQLite, carried in the NRO and unpacked on first use (PSF License, `LICENSE-CPython.txt` in the runtime) |
| [pip](https://pip.pypa.io) | `pip` follows its commands, options and messages, and the version, specifier, marker and wheel rules of the Python packaging standards (MIT License) |
| [Python's http.server](https://docs.python.org/3/library/http.server.html) | `serve` answers as it does; the MIME table and error page are Python's (PSF License, see `src/third_party/python/LICENSE`) |
| zlib, bzip2, XZ Utils' liblzma, zstd | The compressors behind `gzip`, `bzip2`, `xz`, `zstd`, `tar` and `zip` |
| devkitPro, libnx, SDL2, curl | The toolchain and libraries everything runs on |

OpenCodeNX is licensed under the GNU GPL v3 (see [LICENSE](LICENSE)).
