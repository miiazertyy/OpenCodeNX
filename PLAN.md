# OpenCodeNX — Master Plan

> **opencode, but on the Nintendo Switch.**
> An AI agent that runs natively on a homebrew-enabled Switch. You ask it
> things and it does them *on the console*: it reads and edits files on the
> SD card, runs commands, installs homebrew, writes and runs code, fixes broken
> configs, and explains what it did. You can use it from the couch with a
> controller, or from your phone/PC browser over WiFi.

> **Next:** [PLAN-0.2.md](PLAN-0.2.md) is the plan for the next round
> (keyboard, speed, folders, commands, web, multitasking, live console control).

This document maps **every feature of [opencode](https://opencode.ai)** onto
the Switch, then adds what only makes sense on a console. Each item has a
status:

- ✅ done (in this repository, built and tested on the host build)
- 🚧 in progress / partial
- 📋 planned
- ❌ not possible on Switch (with the reason and the replacement)

Code layout and conventions come from
[TomoToolNX](https://github.com/miiazertyy/TomoToolNX), a large Switch app
already in production: SDL2 + libnx, curl on worker threads, an embedded HTTP
server that serves a gzipped WebUI, a GitHub-release self-updater checked by
SHA-256, `swkbd` for text, and devkitPro's official Docker image in CI.

---

## 0. Architecture

```
┌──────────────────────────────── OpenCodeNX.nro ───────────────────────────────┐
│                                                                               │
│   Switch UI (SDL2)           Embedded HTTP server        Host CLI (Linux/mac) │
│   chat · markdown · tools    REST + SSE (/event)         run · chat · serve   │
│   dialogs · palettes         WebUI for phone/PC          (same core, tests)   │
│           │                          │                          │             │
│           └──────────────┬───────────┴──────────────────────────┘             │
│                          ▼                                                    │
│                ┌──────────────────── core (portable C++20) ─────────────────┐ │
│                │ Engine: sessions · agent loop · events · undo/redo         │ │
│                │ Providers: OpenAI-compatible · Anthropic (streaming, tools) │ │
│                │ Tools: read/write/edit/patch/glob/grep/list/shell/web/...  │ │
│                │ nxsh: built-in POSIX-like shell (no OS shell on Switch)     │ │
│                │ Permissions · Agents · Commands · Skills · AGENTS.md rules  │ │
│                │ Config (JSONC) · JSON · HTTP/SSE (curl) · VFS · ZIP         │ │
│                └────────────────────────────┬───────────────────────────────┘ │
│                                             ▼                                 │
│                platform: switch (libnx: ns, set, psm, bpc, nifm, applet)      │
│                          host   (POSIX, sandboxed "SD card" directory)        │
└───────────────────────────────────────────────────────────────────────────────┘
```

* **One core, two targets.** Everything except the UI and the platform layer
  is plain C++20 that builds both with devkitA64 (Switch) and with the host
  compiler. The host build (`opencodenx` CLI) gives fast iteration, unit tests
  and real end-to-end tests against live model APIs. CI builds both.
* **Virtual SD root.** Tools see the SD card as `/` (`/switch`, `/atmosphere`,
  `/config`, …). On the Switch this is `sdmc:/`. On the host it maps to a
  sandbox directory (`--root`), so tests never touch the real filesystem.
* **No OS shell on the Switch**, so the `shell` tool runs **nxsh**, our own
  interpreter: pipes, redirects, `&&`/`||`/`;`, quotes, variables, globs and
  ~70 built-in commands (`ls cat grep find cp mv rm mkdir sed sort uniq wc
  head tail du df tree diff sha256sum unzip curl wget …`).
* **Threads.** The UI runs on the main thread. Every busy session runs its
  agent loop on a worker thread. A permission or question request blocks the
  worker until the UI (console *or* WebUI) answers.
* **Persistence.** Everything lives in `sdmc:/switch/OpenCodeNX/`:
  `opencodenx.json` (config), `auth.json` (API keys), `sessions/*.json`,
  `snapshots/`, `agents/`, `commands/`, `skills/`, `AGENTS.md`, `logs/`.

---

## 1. Built-in tools (opencode → OpenCodeNX)

| opencode tool | OpenCodeNX | Status | Notes |
|---|---|---|---|
| `read` (offset/limit, numbered lines, dirs, images, PDF) | `read` | ✅ | Numbered lines, 2,000 lines / 50 KiB per page, directory listing, png/jpg sent to vision models. 📋 Album screenshots. ❌ PDF (no reader on device). |
| `write` | `write` | ✅ | Creates parent folders. Snapshot taken first, so it can be undone. |
| `edit` (oldString/newString/replaceAll) | `edit` | ✅ | Exact match, then opencode's fallback matchers (trimmed lines, block anchors, whitespace, indentation, escapes). CRLF-aware. Must read first; refuses stale files. Returns a diff. |
| `patch` (`*** Add/Update/Delete File`) | `patch` | ✅ | Same envelope format as opencode/Codex. |
| `glob` | `glob` | ✅ | `**`, `*`, `?`, `[...]`, `{a,b}`; newest first; limit 100. |
| `grep` | `grep` | ✅ | ECMAScript regex or literal, `include` filter, case options, limit 100. |
| `list` (V1) | `list` | ✅ | Tree view with ignore patterns. |
| `shell` / `bash` | `shell` (nxsh) | ✅ | Built-in interpreter, timeout, truncated output (full output kept in a file). 📋 `background: true`. |
| `webfetch` (markdown/text/html) | `webfetch` | ✅ | HTML → Markdown/text converter, 5 MiB limit, 120 s max. |
| `websearch` | `websearch` | ✅ | Exa's keyless endpoint (like opencode), DuckDuckGo fallback, Brave/Tavily with a key (`websearch.provider`). |
| `todowrite` / `todoread` | `todowrite` / `todoread` | ✅ | `todo.updated` events; checklist in the console UI and the WebUI. |
| `question` | `question` | ✅ | Multiple choice, multi-select, free-form answer always allowed. Answered from the CLI, the API, and the console and WebUI dialogs. |
| `skill` | `skill` | ✅ | Loads `SKILL.md` from the skills folders. |
| `subagent` / `task` | `task` | ✅ | Runs a child session (`general`/`explore`/custom) and returns its result. 📋 Background children with follow-ups. |
| `generate_image` | — | 📋 | Through an image-model provider, saved to `/switch/OpenCodeNX/images/`. |
| `execute` (Code Mode, JS) | `lua` | 📋 | Embedded Lua 5.4 sandbox with `fs`, `http`, `sys` and `tools.*` bindings. This is also how the agent "codes" on the console. |
| MCP tools `<server>_<tool>` | same | 📋 | Remote MCP (streamable HTTP + SSE) is possible. ❌ Local stdio MCP (no processes on Switch). |
| `opencode_session_rename/move` | `session_rename` | 📋 | |
| worktree tools | — | ❌ | No git on device. Replaced by snapshots. |
| browser tools | — | ❌ | No browser engine for automation. `webfetch` covers reading. |
| LSP diagnostics (V1) | `diagnostics` | 📋 | Built-in checkers instead of LSP: JSON/JSONC, INI (Atmosphère `system_settings.ini`, hekate `hekate_ipl.ini`), Lua syntax. Run after every edit and fed back to the model, like opencode's LSP. |
| formatters | `format` | 📋 | Built-in: JSON pretty-print, INI normalise, trailing-whitespace and EOL fixes. |

### Switch-only tools

The tools below work on the host build against a simulated console (fake
titles, simulated power actions). The libnx platform layer (`src/switch/`) does it for real on the console.

| Tool | What it does | Status |
|---|---|---|
| `sysinfo` | Firmware, Atmosphère version, console model, battery and charger, SD/NAND free space, IP/WiFi, language/region, memory, applet vs title-override mode | ✅ |
| `titles` | Installed games and apps (name, title ID, version, size), search | ✅ |
| `homebrew` | List NROs with NACP name/author/version; launch one (chainload with `envSetNextLoad`); delete | ✅ |
| `appstore` | Homebrew App Store (fortheusers) repo: search, info, install, update, remove. Uses hb-appstore's own `manifest.install` format and `.get/packages` folder, so both apps agree on what is installed | ✅ |
| `github_install` | Install the latest (or a tagged) release of any GitHub homebrew: `.nro` → `/switch/<name>/`, `.zip` → extracted to the SD root or a folder | ✅ |
| `power` | Reboot, shut down (always asks) | ✅ |
| `cheats` | List/enable/disable Atmosphère cheats per title (`/atmosphere/contents/<tid>/cheats/<bid>.txt`) | 📋 |
| `mods` | List/enable/disable LayeredFS mods per title (`romfs/`, `exefs/` folders) | 📋 |
| `sysmodules` | List background modules (`toolbox.json`), enable/disable via `boot2.flag` | 📋 |
| `overlays` | Tesla overlays in `/switch/.overlays` | 📋 |
| `saves` | Back up and restore game saves to the SD card (JKSV style) | 📋 |
| `album` | List screenshots/videos; send a screenshot to a vision model | 📋 |
| `screenshot` | Capture OpenCodeNX's own screen for the model (UI bug reports) | 📋 |
| `ini` | Get/set keys in INI files without rewriting comments | 📋 |
| `hosts` | Manage `/atmosphere/hosts/*.txt` (DNS-blocking Nintendo servers) | 📋 |
| `nxlink` | Send logs to `nxlink -s` on a PC for debugging | 📋 |

---

## 2. Agents

| opencode | OpenCodeNX | Status |
|---|---|---|
| `build` (primary, everything allowed) | `build`: can edit, run nxsh, install. Destructive things ask by default | ✅ |
| `plan` (primary, edits denied) | `plan`: read-only, proposes a plan; edits/installs denied, write commands in nxsh ask | ✅ |
| `general` (subagent) | `general` | ✅ |
| `explore` (subagent, read-only) | `explore` | ✅ |
| hidden `title`, `summary`, `compaction` | `title`, `compaction` | ✅ |
| Custom agents in Markdown (`agents/*.md` + frontmatter) | `/switch/OpenCodeNX/agents/*.md` (`description`, `mode`, `model`, `temperature`, `steps`, `tools`, `permission`, `color`, `hidden`, `disabled`) | ✅ |
| Custom agents in JSON (`agent`/`agents` key) | same | ✅ |
| Agent cycling (Tab/Shift+Tab) | **L / R** (Tab in the WebUI) | ✅ |
| `steps` limit (last step forces a text answer) | same | ✅ |
| Per-agent model, temperature, prompt | same | ✅ |
| `default_agent` | same | ✅ |
| Switch-specific: `installer` (homebrew/packages), `doctor` (diagnoses CFW setups: missing sigpatches, broken sysmodules, bad configs) | 📋 |

---

## 3. Slash commands and controls

opencode's TUI commands, each with a controller binding. **X** opens the
command palette; everything is also reachable there.

| Command | Action | Status |
|---|---|---|
| `/new` | New session | ✅ |
| `/sessions` (**Y**) | Session list: open, rename, delete, fork | ✅ |
| `/models` | Model picker (built-in providers + your config + live `/models` list) | ✅ (live list in the picker 📋) |
| `/agents` | Agent picker (**L/R** cycle) | ✅ |
| `/undo` / `/redo` | Revert the last turn and every file it changed / restore it | ✅ |
| `/compact` | Summarise the conversation to free context | ✅ |
| `/export` | Session → Markdown file on the SD card | ✅ |
| `/init` | Creates `AGENTS.md` describing this console's setup (CFW, folders, homebrew) | ✅ |
| `/help` (**−**) | Controls and commands | ✅ |
| `/themes` | opencode, tokyonight, catppuccin, gruvbox, nord, matrix… | ✅ |
| `/details` | Show/hide tool output | ✅ |
| `/thinking` | Show/hide reasoning | ✅ |
| `/rename`, `/fork`, `/delete` | Session management | ✅ |
| `/connect` | Enter an API key for a provider (swkbd, or paste from the WebUI) | ✅ |
| `/btw <q>` | Side question with session context, not added to history | 📋 |
| `/share` | Upload the session (as a GitHub gist, with your token) | 📋 |
| `/mcps` | MCP servers | 📋 |
| `/editor` | ❌ no external editor; the WebUI is the "big keyboard" | ❌ |
| Custom commands (`commands/*.md`, `$ARGUMENTS`, `$1..$n`, `` !`cmd` `` via nxsh, `agent`, `model`, `subtask`) | same | ✅ |
| `!command` prompt (shell mode) | runs nxsh directly, output stays in the session | ✅ |
| `@file` mentions (with `#20-45` ranges) | file picker (**ZL+A**) or typed `@path` | ✅ typed `@path`, WebUI autocomplete; 🚧 console picker |
| Prompt history (Up/Down) | dpad ←/→ on the input box / ↑ in the WebUI | ✅ |
| Interrupt (Esc) | **B** while running (Esc in the WebUI) | ✅ |
| Queue/steer while busy | prompts typed while busy are queued | 📋 |

**Controller map** (shown with **−**): **A** type a prompt · **B** back / stop ·
**X** commands · **Y** sessions · **L/R** agent · **ZL/ZR** page up/down ·
sticks/dpad scroll · **+** menu · **−** help. Touch works everywhere. A USB
keyboard types straight into the prompt (Enter sends, Shift+Enter new line).

---

## 4. Permissions

opencode V2 rules, plus the V1 shorthand:

* Rules `{action, resource, effect}` with `allow` / `ask` / `deny`; `*` and `?`
  wildcards; **last matching rule wins**; global rules, then agent rules. ✅
* V1 shorthand `"permission": {"edit": "ask", "shell": {"rm *": "ask"}}` is
  accepted and converted. ✅
* Replies: **Allow once**, **Always** (adds an allow rule for the proposed
  pattern, kept for the session and its subagents, and answers other pending
  requests it now covers), **Reject** (stops the turn) or **Reject with a
  message** (the model gets the feedback and continues). ✅ 📋 Saving
  "Always" rules to the config.
* Shell: nxsh parses the command line itself, so **every simple command in a
  pipeline is checked separately**, and output redirects (`>`, `>>`) and
  write commands (`rm`, `mv`, `cp`, `sed -i`, `unzip -d`, `curl -o`…) are
  also checked as `edit` on the target paths. Paths only known at run time
  are checked again just before each write. ✅
* Actions: `read edit shell webfetch websearch todo question skill subagent
  install uninstall power launch doom_loop`. ✅
* Switch defaults: everything that only reads is allowed. Writing inside
  `/atmosphere`, `/bootloader`, `/Nintendo`, `/emuMMC`, `/config/sys-patch`
  and boot files (`payload.bin`, `boot.dat`, `hbmenu.nro`…) asks; `/Nintendo`
  is refused outright by the tools. Write commands in nxsh (`rm mv cp …`) ask.
  `install`, `uninstall`, `power` and `launch` ask. ✅
* **Auto-approve** (opencode's "yolo"; never for `power`): ✅ engine, CLI `--yes`, console and WebUI Settings toggle.
* `policies` (hard deny that nothing overrides). 📋

---

## 5. Configuration

`/switch/OpenCodeNX/opencodenx.json` (JSONC: comments and trailing commas),
the same shape as `opencode.json`:

```jsonc
{
  "$schema": "https://raw.githubusercontent.com/miiazertyy/OpenCodeNX/main/schema.json",
  "model": "deepseek/deepseek-chat",
  "small_model": "deepseek/deepseek-chat",   // titles, summaries
  "default_agent": "build",
  "theme": "opencode",
  "provider": {
    "deepseek": { "options": { "apiKey": "{env:DEEPSEEK_API_KEY}" } },
    "lan-ollama": {
      "name": "Ollama on my PC", "api": "openai",
      "options": { "baseURL": "http://192.168.1.20:11434/v1" },
      "models": { "qwen3-coder": { "limit": { "context": 65536 } } }
    }
  },
  "permission": { "edit": "allow", "shell": { "*": "allow", "rm *": "ask" } },
  "agent": { "plan": { "model": "deepseek/deepseek-reasoner" } },
  "command": { "cleanup": { "template": "Find and delete leftover .part files under $ARGUMENTS" } },
  "instructions": ["/switch/OpenCodeNX/rules/*.md"],
  "compaction": { "auto": true },
  "server": { "enabled": true, "port": 4096, "password": "" },
  "tls_verify": true,
  "autoupdate": true
}
```

| Key | Status |
|---|---|
| `model`, `small_model`, `default_agent` | ✅ |
| `provider`/`providers` (built-in presets + custom OpenAI-compatible/Anthropic) | ✅ |
| `{env:NAME}` and `{file:path}` substitution | ✅ |
| `permission` (V1) / `permissions` (V2) | ✅ |
| `agent`/`agents`, `command`/`commands` | ✅ |
| `instructions` (paths, globs; 📋 URLs) | ✅ |
| `tools` (enable/disable tools globally) | ✅ |
| `compaction` (`auto`) ✅, `keep.tokens` 📋 (old tool outputs are pruned past ~40k tokens) | 🚧 |
| `server` (`enabled`, `port`, `password`) | ✅ |
| `tls_verify`, `snapshots`, `tool_output` ✅; `theme` ✅; `autoupdate` 📋 | 🚧 |
| `skills` (extra folders) | ✅ |
| `mcp` | 📋 |
| `formatter`, `lsp` → built-in checkers | 📋 |
| `keybinds` (button remapping) | 📋 |
| Project configs (`.opencode/` walking up from the working directory) | ✅ (`/.../.opencodenx/` and `opencodenx.json`) |
| `auth.json` (API keys apart from the config, like opencode) | ✅ |

---

## 6. Providers and models

* **OpenAI-compatible Chat Completions** with streaming, tool calls, reasoning
  (`reasoning_content`), usage and cost: DeepSeek, OpenAI, OpenRouter, Groq,
  Mistral, xAI, Together, Fireworks, Cerebras, Google Gemini (OpenAI
  endpoint), opencode Zen, Ollama / LM Studio / vLLM / llama.cpp on your LAN. ✅
* **Anthropic Messages API** with streaming, tools and thinking blocks. ✅
* Built-in presets: only an API key is needed. ✅
* Live model list from each provider's `/models`. 🚧 (provider API done, picker 📋)
* `provider/model` references; per-agent and per-command models. ✅
* Retries with backoff on 429/5xx and network errors (5 attempts, 2 s → 30 s). ✅
* Token and cost tracking per message and session ✅; context-window gauge ✅ (console and WebUI status lines).
* models.dev catalog download for limits and prices. 📋
* OAuth sign-ins (Copilot, ChatGPT, Claude): ❌ for now (no browser on
  device). 📋 Device-code flows are possible later (show the code and a QR).
* Variants (`#high` reasoning effort). 📋

---

## 7. Sessions

| Feature | Status |
|---|---|
| Multiple sessions, persisted on the SD card | ✅ |
| Automatic titles (small model) | ✅ |
| Streaming text and reasoning, tool cards with live status | ✅ |
| Undo/redo of turns **and the files they changed** (snapshots before every write/edit/patch/rm/mv) | ✅ |
| Auto-compaction near the context limit + `/compact` (summary + old tool output pruning) | ✅ |
| Retry on "context too long" after compacting | ✅ |
| Fork (copy a session up to a message) | ✅ |
| Rename, delete (with children) | ✅ |
| Export to Markdown | ✅ |
| Child sessions for subagents (`parentID`) | ✅ |
| Interrupt | ✅ |
| Per-session agent and model | ✅ |
| Session stats (tokens, cost) | ✅ |
| Share links | 📋 |
| Import/export JSON | 📋 |
| Pinned / archived sessions | 📋 |

---

## 8. Rules, skills, instructions

* `AGENTS.md`: global `/switch/OpenCodeNX/AGENTS.md`, the project root's and
  the working folder's (`CLAUDE.md` as fallback). ✅ 📋 Walking every parent
  folder.
* `instructions` from the config (files and globs). ✅
* Skills: `/switch/OpenCodeNX/skills/<id>/SKILL.md` (+ project
  `.opencodenx/skills`, `skills` config paths), frontmatter `name`/`description`. ✅
* Built-in skills shipped in romfs: `atmosphere` (folder layout and configs),
  `homebrew-dev` (writing Lua scripts on the console), `troubleshooting`. 📋
* The environment block in the system prompt describes the console: firmware,
  Atmosphère version, free space, the date, the working directory, and what
  `/` means. ✅

---

## 9. Server, WebUI and clients

opencode is a client/server app; OpenCodeNX does the same on the console:

* **Embedded HTTP server** (BSD sockets, a thread per connection, max 12) ✅
* **Server-Sent Events** `GET /event`: session, message, part, permission,
  question, todo and status events. ✅
* **REST API** modelled on opencode's:
  `GET/POST /session`, `GET/PATCH/DELETE /session/:id`,
  `GET /session/:id/message`, `POST /session/:id/message` (waits),
  `POST /session/:id/prompt_async`, `POST /session/:id/abort|command|shell`,
  `POST /session/:id/revert|unrevert|summarize|fork`, `GET /session/:id/todo|children|export`,
  `GET /permission`, `POST /permission/:id/reply` (and opencode's
  `/session/:id/permissions/:id`), `GET /question`, `POST /question/:id/reply|reject`,
  `GET /config`, `GET /config/providers`, `GET /agent`, `GET /command`,
  `PUT|DELETE /auth/:provider`, `GET|PUT /file`, `GET /file/list`, `GET /find/file`. ✅
* **WebUI** (one gzipped HTML file in the NRO): chat with Markdown, tool
  cards, diffs, permission/question prompts, session list, model/agent
  pickers and API-key entry, settings, attachments, and a real keyboard. ✅
  📋 A QR code on the console opens it.
* **Password** (`server.password`, HTTP Basic, like `OPENCODE_SERVER_PASSWORD`) ✅
* **Host CLI**: `opencodenx run "…"` (non-interactive, for scripts/CI),
  `opencodenx` (interactive chat, slash commands, `!shell`), `opencodenx
  serve` (same server and WebUI on a PC), `models`, `sessions`, `export`,
  `sh`, `auth`. ✅
* `opencodenx --attach http://<switch-ip>:4096`: drive the console from a PC
  terminal. 📋
* ACP / IDE integration. 📋

---

## 10. Plugins, MCP, extensibility

* **Lua plugins** (`/switch/OpenCodeNX/plugins/*.lua`) with
  `tool.execute.before/after`, `session.idle`, custom tools and commands
  (opencode's JS plugins). 📋
* **Remote MCP servers** (streamable HTTP, SSE fallback, headers, OAuth
  later): tools as `<server>_<tool>`, prompts as `/<server>:<prompt>`. 📋
* **Custom tools** as Lua files. 📋

---

## 11. Switch app polish

| Feature | Status |
|---|---|
| opencode-style dark TUI look (square panels, text key hints), JetBrains Mono with fallback to the system font for CJK/symbols | ✅ |
| Markdown: headings, bold/italic, inline code, code blocks, lists, quotes, rules | ✅ |
| Diff rendering for edits (green/red) | ✅ |
| Software keyboard (`swkbd`), USB keyboard, touch | ✅ |
| Themes | ✅ |
| Status bar: agent, model, tokens, context %, cost, server address, battery, time | ✅ |
| Toasts | ✅ |
| CPU boost while the model streams (`appletSetCpuBoostMode`) | ✅ |
| Don't sleep while working (`appletSetAutoSleepDisabled`) | ✅ |
| Self-updater from GitHub releases with SHA-256 check (from TomoToolNX) | 📋 |
| Title-override (full RAM) detection (`sysinfo`) ✅, warning in applet mode 📋 | 🚧 |
| Sounds, haptics | 📋 |
| Languages (i18n) | 📋 |
| QR code for the WebUI | 📋 |

---

## 12. Milestones

1. **M1: core + host CLI** ✅. JSON/HTTP/config/providers, agent loop, all
   file tools, nxsh, permissions, sessions, undo/redo, compaction. Tested
   end-to-end against DeepSeek.
2. **M2: Switch app** ✅. SDL2 chat UI, dialogs, palettes, swkbd, Switch
   tools (sysinfo/titles/homebrew/appstore/github_install/power). Builds as
   an NRO in CI.
3. **M3: server + WebUI** ✅. Remote control from phone/PC (API and WebUI).
4. **M4: coding on the console** 📋. Lua runtime, diagnostics,
   formatters, built-in skills, `doctor` agent.
5. **M5: ecosystem** 📋. MCP, plugins, share, models.dev, self-updater,
   saves/cheats/mods tools, i18n.

## 13. Safety

* Snapshots before every file change; `/undo` restores them.
* Critical folders ask before writes; `power`/`install`/`launch` always ask.
* Nothing is written outside the SD card (NAND and system partitions are never
  mounted for writing).
* API keys live only in `auth.json`/the config on your SD card and go only to
  the provider you configured. TLS certificates are checked by default.
* The WebUI can be protected with a password, and is off when WiFi is off.
