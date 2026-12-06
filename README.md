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

<img src="assets/screenshots/console-chat.png" width="860" alt="OpenCodeNX on the console: a chat where the agent read a config file and shows the change it made as a diff">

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

## What it does

| | |
|---|---|
| **Chat with an agent** | It works with tools, like OpenCode: `read`, `write`, `edit`, `patch`, `list`, `glob`, `grep`, todos, questions, skills and subagents. Replies stream in, with the reasoning, tokens and cost |
| **A shell on the console** | `nxsh`, built in: pipes, redirects, variables, loops, about 80 commands (`grep`, `find`, `sed`, `jq`, `unzip`, `curl`, `wget`…), and `sh` / `bash` scripts with arguments. `!ls /switch` runs a command from the prompt |
| **The Switch itself** | `sysinfo` (firmware, Atmosphère, emuMMC or sysMMC, storage, battery), installed `titles`, `homebrew` (list and launch NROs), the Homebrew App Store, `github_install` for GitHub releases, and `power` |
| **System data** | The agent works on `/atmosphere`, `/bootloader`, `/Nintendo`, `/emuMMC` and the boot files too. Those writes ask first with a red prompt and the diff, and the old files are backed up |
| **Permissions like OpenCode** | Reads are allowed; changes ask. *Allow once*, *Allow always* (for the session) and *Reject with a message* all work. Auto-approve skips system data unless you turn on **Expert mode** |
| **Undo and redo** | Every write is snapshotted first, so `/undo` reverts a turn together with every file it changed |
| **Agents and commands** | Build and Plan (read-only), plus your own agents and commands as Markdown files, the same format as OpenCode's |
| **Every OpenCode model** | The same catalog as OpenCode: every provider and model on [models.dev](https://models.dev) that speaks the OpenAI, Responses or Anthropic API (300+ providers), plus OpenCode Zen's live list with its free models first. It ships inside the app and refreshes once a day. Servers on your network work too (Ollama, LM Studio, llama.cpp…) |
| **Log in with claude.ai** | Anthropic can use your Claude Pro/Max subscription instead of an API key: pick "Log in with claude.ai", sign in on your phone and paste the code back. Works from the console and the WebUI |
| **Connect from your phone** | Pick a provider and scan the QR code: your phone opens the key page and sends the key straight to the console. With OpenRouter you just sign in, and OpenCodeNX gets its own key |
| **Phone & PC** | A WebUI with the same chat, prompts, pickers and settings. Scan the QR code on the home screen to sign a phone in, no password to type |
| **Updates** | Checks GitHub for a new release, shows what's new and installs it itself, checked against GitHub's SHA-256 first |
| **Feels like a phone** | Touch scrolling follows your finger and flings; the stick steps through menus like the d-pad and scrolls smoothly everywhere else |

---

## Two ways to use it

<table>
<tr>
<td width="50%"><img src="assets/screenshots/webui.png" alt="The WebUI in a desktop browser: the sessions on the left, a chat with tool calls and a diff, and the prompt box"></td>
<td width="50%"><img src="assets/screenshots/console-home.png" alt="The home screen on the console: the OpenCodeNX logo, the agent and model, the buttons, and the WebUI address with a QR code beside it"></td>
</tr>
<tr>
<td valign="top">

**WebUI**

The console runs a small server. Scan the QR code on the home screen with
your phone, or type the address and the code under it in a PC browser.

Nicer for long prompts and a real keyboard. Same chat, same permission
prompts, same model and agent pickers.

</td>
<td valign="top">

**On the Switch**

The whole app with a controller or the touchscreen. **A** opens the
keyboard, **X** the commands, **Y** the sessions, and **+** everything
else.

Nothing else needed, and nothing else on the network.

</td>
</tr>
</table>

<details>
<summary><b>More of it</b></summary>

<br>

<table>
<tr>
<td width="50%"><img src="assets/screenshots/console-system.png" alt="A system data prompt: a red header, the edit to Atmosphère's system_settings.ini as a diff, and the allow and reject buttons"></td>
<td width="50%"><img src="assets/screenshots/console-phone.png" alt="Phone and PC: the server switch, the address, sign-in by QR code, the code to type instead, the paired devices, and a big QR code"></td>
</tr>
<tr>
<td width="50%"><img src="assets/screenshots/console-commands.png" alt="The command palette: sessions, undo and redo, compact, export, models and agents"></td>
<td width="50%" align="center"><img src="assets/screenshots/webui-phone.png" width="300" alt="The WebUI on a phone"></td>
</tr>
</table>

</details>

---

## Controls

| Button | Does |
|---|---|
| **A** | Type a prompt (software keyboard). A USB keyboard also works |
| **X** | Command palette |
| **Y** | Sessions |
| **L / R** | Switch agent (Build, Plan…) |
| **+** | Menu: models, providers and keys, Phone & PC, themes, updates, settings, the performance overlay |
| **−** | Help |
| D-pad, left stick | Move in menus; in the chat, scroll |
| Right stick, **ZL / ZR** | Scroll |
| **← / →** | Previous and next prompt from history |
| **B** twice | Stop the agent while it works |
| Touch | Tap to press, drag to scroll, flick to fling |

In a permission prompt: **A** allows once, **X** allows always, **B**
rejects, and **Y** rejects with a message for the agent.

Prompts work like OpenCode's: `/command` runs a command (`/new`, `/undo`,
`/compact`, `/models`, `/export`…), `!ls /switch` runs a shell command, and
`@/path/to/file` attaches a file.

---

## Install

1. Download `OpenCodeNX.nro` from the
   [latest release](https://github.com/miiazertyy/OpenCodeNX/releases/latest).
   (Development builds are in the
   [build workflow](https://github.com/miiazertyy/OpenCodeNX/actions/workflows/build.yml)'s
   artifacts.)
2. Put it in `/switch/OpenCodeNX/` on your SD card.
3. Launch it from the Homebrew Menu. Title-override mode (hold **R** while
   starting a game) gives it the most memory; applet mode works too.

**Then:** ask something. Until you connect a provider, OpenCodeNX uses one
of OpenCode Zen's free models (Big Pickle, marked **Free** in **+ › Models**).
For more, press **+**, open **Providers & API keys**, and pick a provider:
send the key from your phone with the QR code, sign in with OpenRouter, log
in with claude.ai (a Claude Pro/Max subscription), or type it. A free
OpenCode key keeps the free models at $0, and a DeepSeek key is a cheap way
to get more.

When a newer version is out, OpenCodeNX says so. **+ › Updates** shows what's
new: **Update now** downloads and checks it, and it takes its place when you
close the app (or straight away with **Restart now**).

---

## Configuration

Everything lives in `sdmc:/switch/OpenCodeNX/`:

| File | Holds |
|---|---|
| `opencodenx.json` | The model, theme, server settings, permission rules, providers, agents and instructions. It uses OpenCode's keys, and an `opencode.json` is read too |
| `auth.json` | API keys and the claude.ai login, kept apart from the config the way OpenCode does it |
| `agents/*.md`, `commands/*.md`, `skills/*/SKILL.md`, `AGENTS.md` | The same as their OpenCode counterparts |
| `sessions/` | The saved conversations |
| `backups/` | Copies of system files from before the agent changed them |
| `devices.json` | The phones and browsers signed in with the QR code (only a hash of each token) |
| `cache/models.tsv.gz` | The model catalog from models.dev and OpenCode Zen, refreshed once a day. Set `"models_refresh": false` to keep the built-in one |

```json
{
  "model": "deepseek/deepseek-chat",
  "theme": "opencode",
  "server": { "enabled": true, "port": 4096, "password": "" },
  "permission": { "edit": { "/switch/*": "allow" } }
}
```

## Claude.ai login

Instead of an Anthropic API key you can use your **Claude Pro/Max
subscription**. In **Providers & API keys** pick Anthropic, then **Log in
with claude.ai**: scan the QR code with your phone, tap the link, sign in
with your Claude account, and paste the code back on the phone — nothing to
type on the Switch. The WebUI offers the same flow with copy-paste, and a
typed-link fallback exists for phones that cannot scan. The login is saved
in `auth.json` as an OAuth credential and refreshes itself when it expires.

Claude Code's own login is meant for Anthropic's apps — OpenCodeNX uses the
same public sign-in flow as the community OpenCode plugins, and like them it
may stop working if Anthropic changes their OAuth setup. If you prefer, an
Anthropic API key works exactly as before.

---

<details>
<summary><b>Building</b></summary>

<br>

The NRO is built with devkitPro's official Docker image:

```bash
docker run --rm -v "$PWD":/src -w /src devkitpro/devkita64:latest make -j8
```

Or natively with devkitA64, libnx and the `switch-sdl2`, `switch-sdl2_ttf`,
`switch-curl` and `switch-zlib` portlibs:

```bash
make -j8
```

A build is a development build (0.0.0-dev) unless it is made for a release.
To release, publish a release on GitHub with a new tag like `0.2.0` (named
`0.2.0` too). The build workflow starts by itself, builds that version (the
app, the Homebrew Menu and the WebUI all show it) and attaches
`OpenCodeNX.nro`, which the app's updater then finds. Pushing a tag
(`git tag -a 0.2.0 -m "What's new" && git push origin 0.2.0`) does the same
and makes the release itself, with the tag's message as its notes.

The portable core also builds on Linux and macOS. The build gives you the
`opencodenx` CLI (`run`, an interactive chat, `serve` for the API and WebUI),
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
touched.

</details>

---

## Credits

| | |
|---|---|
| [OpenCode](https://opencode.ai) | The design, tools, agents and look this port follows |
| [TomoToolNX](https://github.com/miiazertyy/TomoToolNX) | The app structure, the embedded server and WebUI approach, Phone & PC and the updater |
| [JetBrains Mono](https://github.com/JetBrains/JetBrainsMono) | The console font (SIL Open Font License 1.1, see `romfs/fonts/OFL.txt`) |
| [QR Code generator library](https://www.nayuki.io/page/qr-code-generator-library) | QR codes, by Project Nayuki (MIT License, see `src/ui/qrcodegen.hpp`) |
| devkitPro, libnx, SDL2, curl | The toolchain and libraries everything runs on |

OpenCodeNX is licensed under the GNU GPL v3 (see [LICENSE](LICENSE)).
