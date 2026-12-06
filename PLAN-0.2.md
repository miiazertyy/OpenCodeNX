# OpenCodeNX: plan for 0.2

This plan covers everything asked for after 0.1. For each request it says
what is wrong today (when something is broken), what gets built, how it is
checked, and how big it is. [PLAN.md](PLAN.md) stays the full feature map;
finished items move there.

**Sizes:** **S** about a day · **M** a few days · **L** one to two weeks ·
**XL** several weeks.

**Testing:** everything is tested in the host build and the desktop preview
of the console UI. Items marked 🎮 also need a check on a real Switch,
because they use console services the preview can't imitate.

Each phase ends with a build, the tests, and a push to `main`.

---

## Order

| Phase | What | Size |
|---|---|---|
| 1 | Fix what feels broken: stick and touch scrolling, the agent's instructions, system folders, the QR code, connecting a provider from a phone, a first pass of the README | M |
| 2 | Make it fast: measure, redraw only on change, a lighter renderer, faster sessions and network | L |
| 3 | The built-in keyboard | L |
| 4 | Folders like VS Code: workspaces, explorer, editor, NAND and save data | L |
| 5 | Every command: a bash-compatible shell, Python, git, JavaScript, Lua, SSH, and a paired-PC runner | XL |
| 6 | Full web access: HTTP sessions, curl and wget, a browser the agent drives | XL |
| 7 | Multitasking: background tasks, jobs, and working out of focus | M |
| 8 | Live console control: background service, screen capture, virtual controller, game memory, launching apps, in-game overlay, mini-apps | XL |
| 9 | README in the TomoToolNX style, releases and the self-updater | M |

Phase 2 comes before the keyboard on purpose. The keyboard, the explorer and
the browser all draw a lot, so they should be built on the new renderer and
input model instead of being ported to it afterwards.

---

## Phase 1: fix what feels broken

### 1.1 Joystick scrolling in menus (S, 🎮)

**Status:** done (🎮 items still need a check on a real Switch).

**Now:** the stick calls the chat's scroll code every frame, 60 times a
second. In a menu, every 38 px of scroll moves the highlight one row, so a
full push moves it about 60 rows a second. In the permission dialog any push,
however light, moves one line every frame.

**Fix:**
* In menus the left stick works like the d-pad: one step when pushed, then
  repeats after a short delay, faster the further it is pushed (about 4 to 15
  rows a second).
* The right stick scrolls the list itself, smoothly, in pixels per second
  rather than per frame, so the speed doesn't depend on the frame rate.
* The same goes for the permission and question dialogs and every other
  scrollable panel.

**Check:** a unit test for the speed curve, and the preview with a controller.

### 1.2 Touch scrolling that follows the finger (M, 🎮)

**Status:** done (🎮 items still need a check on a real Switch).

**Now:** dragging in a menu or dialog moves the highlight row by row, like
pressing arrow keys, instead of moving the content. In the chat the first
12 px of a drag are lost and nothing keeps moving after you let go.

**Fix:** one scroll model for every scrollable area (chat, menus, dialogs,
and later the explorer and keyboard panels):
* The content sticks to the finger, 1:1.
* A flick keeps going and slows down, like on a phone. Touching it again
  stops it.
* A soft stop at both ends.
* A tap still selects, and a drag never selects by accident.
* A drag scrolls whatever is under the finger, not always the top window.
* A scroll bar shows while scrolling, and dragging it jumps.

TomoToolNX's touch code (velocity tracking, and "a finger that stopped
before lifting doesn't fling") is the starting point.

**Check:** the preview with mouse drags, plus tests that replay recorded
touch tracks.

### 1.3 Instructions that say what it can do (S)

**Status:** done.

**Now:** the system prompt lists limits ("There is no git, python,
compiler…", "Never touch /Nintendo"), and so do some tool descriptions.

**Fix:**
* Rewrite the system prompt and the tool descriptions around what the agent
  can do and how: which tool or command does what, where things live, and how
  to get or build what's missing. No list of limits.
* Safety lives in the permission system. The agent is told to explain risky
  changes and that backups are automatic, not that something is forbidden.
* When something really fails, the tool's error says why at that moment and
  what to try instead.
* A test fails the build if "can't / cannot / never / there is no" lines
  creep back into the prompts.

### 1.4 System folders (S)

**Status:** done.

**Now:** the file tools, the shell and the App Store tool refuse any write
under `/Nintendo` and `/emuMMC`, whatever you answer.

**Fix (the SD card part; NAND and saves are in 4.5):**
* The hard refusals go. Writing under `/Nintendo`, `/emuMMC`, `/atmosphere`,
  `/bootloader` and the boot files goes through a permission prompt with a red
  "system data" header and the diff.
* Every such write is backed up first: the usual snapshot, plus a copy under
  `/switch/OpenCodeNX/backups/` that stays after the session is gone.
* These prompts are never auto-approved, even with auto-approve on, unless
  **Expert mode** is turned on in Settings.

**Check:** unit tests for the new permission tier.

### 1.5 QR code for the WebUI (S)

**Status:** done.

* A QR code on the home screen beside the WebUI address, and a big one when
  you tap the address in the top bar.
* A **Phone & PC** page in Settings, like TomoToolNX's: server on or off, the
  address, the password, and the QR code.
* The QR code carries a one-time pairing code, so scanning it signs the phone
  in without typing the password. Paired devices can be listed and removed.
* Encoder: Nayuki's QR Code generator (MIT, every QR size), drawn as sharp
  squares.

**Check:** a test decodes the QR code from a preview screenshot.

### 1.6 Connecting a provider without typing a key (M)

**Status:** done. OpenRouter documents only localhost and https return
addresses, so the phone page also offers its "headless" sign-in: OpenRouter
shows a code and you paste it on the phone.

* **Connect from your phone:** in Providers, pick one and a QR code appears.
  Your phone opens a page on the console that links to the provider's key page
  and sends the key straight to the console. Nothing is typed on the Switch.
* **Sign in with OpenRouter:** OpenRouter has an official sign-in for apps
  (OAuth with PKCE). You sign in on your phone, approve, and OpenCodeNX gets
  its own key automatically. Claude and the other models then work without
  handling a key; usage is paid with OpenRouter credits. To verify first:
  that OpenRouter accepts the console's local address as the return address.
* **Claude Pro/Max sign-in like Claude Code:** **built** (see
  [Claude Pro/Max sign-in](#claude-promax-sign-in)). "Log in with claude.ai"
  in Providers walks through the same browser sign-in, and the credential is
  stored in auth.json.

### 1.7 README, first pass (S)

The new structure from 9.1 with today's features, so it isn't waiting on
everything else. Each later phase adds its own screenshots.

---

## Phase 2: make it fast

### 2.1 Measure first (S)

**Status:** done. Settings has a **Performance overlay** (frames per second,
frame time, draw calls, CPU, memory), and `opencodenx-ui --bench` measures a
150-turn chat, 500 saved sessions and a model streaming a 1500-word answer
(a fake server on 127.0.0.1) on the desktop. The desktop numbers, before and
after the first round (the overlay gives the console's own):

| | Before | After |
|---|---|---|
| Draw calls per frame | 805 | 3 |
| Frames drawn in 2 s with nothing changing | 120 | 2 (4 with the desktop's blinking caret) |
| Listing 500 sessions after a restart | 18.6 ms, reads all 500 files | 1.9 ms, reads the index |
| Listing them again | 18.5 ms | 1.3 ms |
| The 150-turn chat on disk | 875 KB | 771 KB |
| Saving it | on the agent's lock, every change | after the lock, at most twice a second |
| Events a browser receives for the answer | 1501 (311 KB) | 162 (53 KB) |
| `.nro` | 11.97 MB | 11.56 MB |

The bench draws with SDL's software renderer, which is slower at batched
triangles than at single copies, so its render times say little about the
console's GPU; the draw call count is what carries over.

What the code shows today:
* The `.nro` is 11.8 MB, and only 0.8 MB of that is fonts and data. Most of
  the rest is the graphics stack SDL2 brings in on the Switch (Mesa and
  OpenGL), which also slows down start-up and uses memory.
* The screen is redrawn 60 times a second even when nothing changes.
* Opening the session list reads and parses every saved session in full.
* Every change to a session rewrites its whole file, pretty-printed, on the
  SD card.
* A streaming message is laid out again from its first line every time a few
  words arrive.

Before changing anything: a performance overlay (frame time, draw calls,
memory, CPU), turned on from Settings, and a host benchmark that replays a
long session. The numbers before and after each step get recorded in this
file.

### 2.2 The work (L)

**Status:** 1, 3, 5 (the index, compact files and saving after the lock;
not the append-only log), 6 and 9 done. 2 (the renderer) is next and needs a
check on a real console; 4, 7, 8 and 10 after it.

1. **Redraw only when something changed:** input, new text, an animation or
   a timer. When idle, CPU and GPU use drops to almost nothing, which also
   saves battery.
2. **A lighter renderer:** replace SDL2 on the console with a renderer on
   deko3d (devkitPro's own small GPU library) or a software renderer on the
   libnx framebuffer, whichever measures better. SDL2 stays for the desktop
   preview, behind the same interface. The USB keyboard and touch then come
   straight from libnx.
3. **Text in one batch per frame** instead of one draw call per letter, with
   the glyph atlas built once.
4. **Incremental layout:** streaming text only lays out its last paragraph
   again, and long sessions only lay out what is on screen and close to it.
5. **Sessions:** a small index (title, dates, cost) so the list opens at
   once. Saves become an append-only log that is compacted now and then,
   instead of rewriting the whole file. Compact JSON.
6. **Events:** streaming pieces are grouped every ~30 ms for the console UI
   and the WebUI.
7. **Network:** provider connections stay open between requests
   (keep-alive, TLS session reuse, HTTP/2 where curl has it), and DNS answers
   are cached.
8. **Threads:** the UI on its own core, network and parsing on others; CPU
   boost only while working (already the case).
9. **Build:** link-time optimisation, removal of unused code, and a size
   check in CI so it doesn't creep back.
10. **WebUI:** long chats only render the messages near the screen.

**Goals** (to be confirmed by the measurements): idle CPU near 0%, start-up
under a second, the session list under 100 ms with 500 sessions, and the
`.nro` under 6 MB. Big runtimes such as Python (5.2) are downloaded on first
use, so they don't count against that.

---

## Phase 3: the built-in keyboard (L, 🎮)

**Choice:** Settings, Keyboard: **Built-in** (the default) or **Nintendo
keyboard**. The built-in one works everywhere text is typed: the prompt,
search boxes, dialogs, the editor (4.3) and the terminal.

**Layouts:**
* QWERTY (US, UK), AZERTY (French, Belgian), QWERTZ (German, Swiss),
  Dvorak, Colemak.
* Spanish, Italian, Portuguese, Nordic, Turkish, Polish, Russian,
  Ukrainian, Greek.
* Japanese romaji to kana and Korean Hangul. Kanji and Chinese candidates
  need a dictionary, so they come later.
* Emoji, symbols and a number pad.
* **Code:** Tab, Esc, Ctrl, arrows, ``{ } [ ] < > | ~ ` $``, and a row of
  common shell commands.
* Your own layouts as JSON files in `/switch/OpenCodeNX/keyboards/`.

**Placement, like iPadOS:**
* Docked along the bottom; the chat moves up so nothing is hidden.
* Floating: a smaller keyboard you drag anywhere by its handle, which snaps
  to the edges.
* Split for thumbs in handheld mode, and one-handed left or right.
* Resizable, with adjustable opacity. The position is remembered for each
  mode.
* With a controller: hold **ZL** and move the right stick to move it.

**Typing:**
* **Touch:** a key preview pops up, long-press gives accents (é è ê ë…),
  and dragging on the space bar moves the text cursor like a trackpad.
* **Controller:** the stick or d-pad moves between keys, **A** types, **B**
  deletes, **Y** is space, **X** is shift (twice for caps lock), **L/R** move
  the text cursor, **ZR** sends, **+** changes layout and **−** hides the
  keyboard.
* **Dual-stick mode:** each stick picks keys on its own half, which is much
  faster with a controller.

**Editing:** cursor movement, selection (handles on touch, or **ZL** and the
stick), copy, cut and paste with a clipboard shared with the WebUI, undo and
redo, and multiple lines.

**Suggestion bar:** word suggestions for the current language, `/commands`,
`@file` paths, recent prompts and your own snippets.

**Feel:** key sounds, a short HD Rumble click, and the app's theme.

**Check:** preview tests for every layout, a schema test for layout files,
and screenshot review.

---

## Phase 4: folders like VS Code (L)

### 4.1 Workspaces

* **Open Folder…** with a folder browser, recent folders, and pinned ones
  (`/atmosphere`, `/switch`, `/config`, `/bootloader`).
* Each session has a workspace folder. Relative paths, `AGENTS.md` and the
  project config come from it, it shows in the status bar, and it can be
  changed per session.

### 4.2 Explorer

A file tree side panel with search, new, rename and delete, and git status
colours once git is in (5.3).

### 4.3 Editor

Tabs, syntax highlighting (JSON, INI, Lua, Python, JavaScript, C/C++,
Markdown, shell), line numbers, find and replace, and the built-in keyboard.
Edits by the agent show up live.

### 4.4 Changes

The files the agent changed in this session, each with its diff and its own
undo, like opencode's list of modified files.

### 4.5 System data, part 2 (🎮)

More places to open as folders:
* The NAND partitions SYSTEM, USER, SAFE and PRODINFOF.
* Game saves for each user, like JKSV, written back properly.
* System saves.
* Installed games' romfs, read-only.

Writing to them goes through the same "system data" prompt with an automatic
backup (1.4). The app shows whether you are on sysMMC or emuMMC, and warns
that going online after editing system files can get a console banned.

### 4.6 WebUI

The same explorer, editor and changes view.

---

## Phase 5: every command (XL)

Homebrew on the Switch can't start other programs as separate processes, so
there is no `bash` or `python` binary to run. They get built into OpenCodeNX
instead, and anything that needs a full computer runs on a paired PC.

### 5.1 A bash-compatible shell

* **Language:** the shell (nxsh) learns functions, arrays, arithmetic,
  `case`, `[[ ]]`, here-documents, `$( )`, subshells, `source`, aliases,
  traps, background jobs (`&`, `jobs`, `wait`, `kill`) and history.
* **Names:** `bash` and `sh` run it, so `#!/bin/bash` scripts work.
* **More commands:**
  * awk (the original, ported), the full sed, `find -exec`, xargs.
  * tar, gzip, xz, zstd, zip, jq, xxd, base64, md5/sha.
  * dd, stat, touch, date, env, printf, seq, tee, tr, cut, paste, nl, fold,
    rev, shuf.
  * sleep, time, timeout, watch, which, ps, kill, uname, free, uptime.
  * nc, a TCP ping, and a one-line static file server.

### 5.2 Python

* CPython 3.12 or newer, built for the Switch with threads, sockets, TLS,
  zlib, json and sqlite3. The standard library ships zipped.
* `pip install` for pure-Python packages.
* `subprocess` runs commands through the shell.
* It is downloaded on first use (about 15 to 20 MB), so the `.nro` stays
  small.

### 5.3 git

libgit2 over HTTPS: clone, fetch, pull, push (with a token from `auth.json`),
status, diff, log, commit, branch, checkout, stash and tags.

### 5.4 JavaScript and Lua

* QuickJS as `node` and `qjs`, with a Node-like set: fs, path, process and
  fetch.
* Lua 5.4 as `lua`.

### 5.5 SSH

libssh2: `ssh user@host command`, `scp` and `sftp`, to run commands on any
machine you own.

### 5.6 Paired-PC runner

* `opencodenx runner` runs on a PC, a Mac, a Linux box or a Raspberry Pi,
  and pairs with the console by QR code.
* The agent gets a remote shell there with the real bash, Python, git,
  compilers, Docker and a browser (6.5).
* With devkitPro on the runner, the agent can build an `.nro` and install it
  on the console in one go.
* Files sync both ways.

### 5.7 C on the console (stretch)

TinyCC compiling into memory through libnx's JIT support, for quick C
experiments.

**Check:**
* Shell scripts are run in nxsh and in real bash on the host, and must give
  the same output.
* A subset of Python's own test suite.
* git against a local test repository.

---

## Phase 6: full web access (XL)

### 6.1 An HTTP tool with sessions

Any method, headers, body, file uploads and cookies. Named sessions keep
cookies and logins across calls and across restarts.

### 6.2 curl and wget in the shell

The usual options: `-X -H -d -F -o -O -L -I -u -b -c -k -s -w`, and wget's
`-r -c -O -q`.

### 6.3 A browser the agent drives, on the console

* **Engine:** an HTML/CSS parser and DOM (lexbor), JavaScript (QuickJS) with
  the browser APIs most pages use (DOM, events, fetch and XHR, timers,
  storage, cookies), and a layout renderer for screenshots.
* **Actions:** open, read (as text, Markdown or an element tree), click,
  type, select, submit, scroll, wait, screenshot, run JavaScript, and tabs.
* **Coverage:** server-rendered sites and most pages with simple scripts
  work. Big single-page web apps may not; those go through 6.5.

### 6.4 The console's own browser

The Switch's web applet shows a page to you (logins, captchas, reading) and
then hands control back to the agent.

### 6.5 A real Chromium through the runner (5.6)

Full fidelity, with screenshots sent back to the console.

### 6.6 Downloads

Downloads to the SD card with progress and resume.

**Check:** a local test site with forms, cookies and scripts, compared
against Playwright.

---

## Phase 7: multitasking (M)

* **Sessions:** several sessions can work at once (the engine already allows
  it). The session list shows what each one is doing.
* **Background subagents:** `task` with `background: true` returns at once,
  and the result arrives in the session when it is done. `task_status`,
  `task_wait` and `task_cancel` manage them.
* **Background shell jobs:** `cmd &`, `jobs`, `wait` and `kill`, with the
  output saved to files.
* **Prompt queue:** prompts sent while the agent works are queued, or steer
  the current turn.
* **Tasks panel** (**X**, Tasks): everything running, with progress and
  cancel.
* **Notifications:** a toast, the overlay (8.6), and a sound or rumble when
  a task finishes or needs permission.
* **Pressing HOME:** in title-override mode the app keeps working ("no
  suspend" focus mode), and sleep stays blocked while it works (already the
  case).
* **Scheduled tasks** ("every Sunday, check for Atmosphère updates") are run
  by the background service (8.1).

**Check:** engine tests with a fake provider running tasks in parallel.

---

## Phase 8: live console control (XL, 🎮)

Only one app can be in front on the Switch. To keep working while a game
runs, OpenCodeNX needs a part that runs in the background.

### 8.1 The OpenCodeNX service

* A sysmodule that Atmosphère starts at boot. It runs the agent engine on a
  small memory budget, the WebUI server, and the device tools below.
* The `.nro` and the overlay become screens for it.
* Off by default. It needs a password and pairing, and listens on the local
  network only.

### 8.2 Screen capture

What is on screen, as a picture the model can see (the console's screenshot
service, like sys-botbase), plus a live view in the WebUI.

### 8.3 Virtual controller

Press buttons, move the sticks, touch the screen, type, and play back
recorded sequences (virtual input devices, like sys-botbase).

### 8.4 Game memory

Search, read, write and freeze values in the running game, and create
Atmosphère cheats, through Atmosphère's cheat service (like EdiZon and
Breeze).

### 8.5 Apps

Launch games and homebrew, close the running game, see what is running, and
install or remove.

### 8.6 In-game overlay

A Tesla/Ultrahand overlay to chat with the agent, answer permission prompts
and see tasks without leaving the game.

### 8.7 Mini-apps ("virtual homebrew apps")

* The agent writes small apps in Lua or JavaScript, with a simple UI kit:
  buttons, lists, a canvas, input, sound, files and network.
* They run inside OpenCodeNX.
* They can be exported as a real `.nro` in `/switch`, with their own name
  and icon.

Using these tools in online games can get a console banned, and the tools
say so.

---

## Phase 9: README, releases, updater (M)

### 9.1 README in the TomoToolNX style

* A centred icon and tagline, and badges (release, downloads, build,
  licence, platform).
* An animated clip recorded by the app itself (a tour mode in the desktop
  preview, saved as WebP).
* NOTE and TIP callouts.
* A "What it does" table, and "Two ways to use it" (console and WebUI) side
  by side.
* A "More of it" gallery, controls, install, and a credits table.
* The build details folded away.

### 9.2 Releases

**Status:** done (moved up to phase 1, as asked).

Pushing a tag builds the `.nro` and publishes a GitHub release with it.

### 9.3 Self-updater

**Status:** done (moved up to phase 1, as asked). Also in the WebUI's
Settings.

It checks the releases, shows what's new, downloads the update, checks its
SHA-256, and replaces itself. This comes from TomoToolNX.

---

## Claude Pro/Max sign-in

Built on request. Anthropic offers "Log in with claude.ai" (OAuth 2.0 + PKCE
against `claude.ai/oauth/authorize`, tokens from `platform.claude.com`), and
the community opencode plugins use the same public client id and endpoints.
OpenCodeNX implements that flow:

* Providers → Anthropic → "Log in with claude.ai" shows a link; you sign in on
  a phone or PC and paste the code back (console and WebUI).
* The credential lives in auth.json as `"type": "oauth"` and refreshes itself.
* Requests carry the Bearer token, the oauth beta flags, Claude Code's
  billing header and `mcp_` PascalCase tool names, because subscription
  requests go through Claude Code's server-side checks.

Caveats, as before:

* Anthropic doesn't allow other apps to offer that login. Its Agent SDK
  documentation says third-party developers may not offer claude.ai login
  or subscription rate limits unless Anthropic has approved them.
* Anthropic may block apps that reuse Claude Code's sign-in, or change the
  endpoints, at any time. If that happens, the API key path keeps working.

So this is an unofficial convenience on the user's own console, like the
community plugins it mirrors — not an Anthropic-approved integration.

---

## Decisions

These are the defaults the work will use unless you say otherwise.

1. **"Virtual homebrew apps"** is read as the agent-made mini-apps of 8.7.
   If you meant something else, for example running other homebrew inside
   OpenCodeNX, say so.
2. **Raw boot partitions and PRODINFO** (the console's unique keys and
   calibration): writing to them needs an automatic full backup first and
   typing a confirmation word. A lost PRODINFO without a backup can't be
   recovered.
3. **Python** is the full CPython as a separate download, rather than the
   much smaller MicroPython, which runs far fewer scripts.
4. **Expert mode** (auto-approving system data writes) is off by default.
