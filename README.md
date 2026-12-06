# OpenCodeNX

**[opencode](https://opencode.ai), but on your Nintendo Switch.**

OpenCodeNX is an AI agent that runs as homebrew on the console. You ask it
for something and it does it *on the Switch*: it reads and edits files on the
SD card, fixes broken configs, runs shell commands, installs homebrew, and
tells you what it changed. You can use it from the couch with a controller,
or from a phone or PC browser on the same Wi-Fi.

![OpenCodeNX on the Switch](assets/screenshots/console-home.png)

> OpenCodeNX is an unofficial, fan-made port. It is not affiliated with or
> endorsed by the opencode project. The opencode name and logo belong to
> their owners. Nintendo Switch is a trademark of Nintendo.

## What it can do

* **Chat with an agent that acts on the console.** It has file tools (`read`,
  `write`, `edit`, `patch`, `list`, `glob`, `grep`), a built-in shell (`nxsh`,
  which also runs `sh` and `bash` scripts),
  `webfetch`, `websearch`, todos, questions, skills and subagents, the same set
  as opencode.
* **Switch tools.** `sysinfo` (firmware, Atmosphère, storage, battery, applet
  or title-override mode), `titles`, `homebrew`, `appstore` (the Homebrew App
  Store), `github_install` (install a release from GitHub), and `power`.
* **Permissions like opencode.** Reads are allowed. Writes to system data
  (`/atmosphere`, `/bootloader`, `/Nintendo`, `/emuMMC` and the boot files)
  ask first with a red prompt and the diff, and the old files are copied to
  `/switch/OpenCodeNX/backups/`. *Allow once*, *Allow always* (for the
  session) and *Reject with a message* all work. Auto-approve skips system
  data unless you turn on **Expert mode**.
* **Undo and redo.** Every write is snapshotted first, so `/undo` reverts a
  turn together with every file it changed.
* **Build and Plan agents, plus custom agents and commands.** Plan is
  read-only. Custom agents and commands are Markdown files, the same format as
  opencode's.
* **Many providers.** DeepSeek, OpenAI, Anthropic, OpenRouter, Groq, Mistral,
  xAI, Gemini, opencode Zen, or any OpenAI-compatible server on your network
  (Ollama, LM Studio, llama.cpp…). It streams replies, shows reasoning, and
  tracks tokens and cost.
* **A WebUI.** The app serves a WebUI with the same chat, permission prompts,
  model and agent pickers, settings and file uploads. It's handy when you want
  a real keyboard. Scan the QR code on the home screen to sign a phone in: no
  password to type.
* **Connect a provider from your phone.** Pick a provider and scan the QR code:
  your phone opens the key page and sends the key straight to the console.
  With OpenRouter you can sign in instead, and OpenCodeNX gets its own key.

| On the console | In a browser |
|---|---|
| ![Chat with a diff](assets/screenshots/console-chat.png) | ![WebUI](assets/screenshots/webui.png) |
| ![Command palette](assets/screenshots/console-commands.png) | ![WebUI on a phone](assets/screenshots/webui-phone.png) |

## Install

1. Get `OpenCodeNX.nro` from the latest
   [release](../../releases/latest). (Development builds are in the
   [build workflow](../../actions/workflows/build.yml)'s artifacts.)
2. Copy it to `sdmc:/switch/OpenCodeNX/OpenCodeNX.nro`.
3. Launch it from the Homebrew Menu. Title-override mode (hold **R** while
   starting a game) gives it the full memory. Applet mode works too, with less
   memory.
4. Press **+**, open **Providers & API keys**, and enter a key. A DeepSeek key
   is the cheapest way to start. You can also paste the key from the WebUI.

OpenCodeNX checks for a new release when it starts. **+ › Updates** shows
what's new and downloads it; the update is checked (size, SHA-256) and
installed when you close the app, or straight away with *Restart now*.

The home screen shows the WebUI address, `http://<switch-ip>:4096`, with a QR
code beside it. Scan it with a phone on the same Wi-Fi to sign that phone in,
or type the code shown under it in a PC browser. **Settings › Phone & PC**
lists the signed-in devices and can remove them.

## Controls

| Button | Action |
|---|---|
| **A** | Type a prompt (software keyboard). A USB keyboard also works. |
| **X** | Command palette |
| **Y** | Sessions |
| **L / R** | Switch agent (Build, Plan…) |
| **+** | Menu: models, providers and keys, themes, settings |
| **−** | Help |
| **↑ / ↓**, right stick, **ZL / ZR** | Scroll |
| **← / →** | Previous and next prompt from history |
| **B** twice | Stop the agent while it works |

In a permission prompt: **A** allows once, **X** allows always, **B**
rejects, and **Y** rejects with a message for the agent.

Prompts work like opencode's: `/command` runs a command (`/new`, `/undo`,
`/compact`, `/models`, `/export`…), `!ls /switch` runs a shell command, and
`@/path/to/file` attaches a file.

## Configuration

Everything lives in `sdmc:/switch/OpenCodeNX/`:

* `opencodenx.json` holds the model, theme, server settings, permission
  rules, providers, agents and instructions. It uses opencode's keys, and an
  `opencode.json` is read too.
* `auth.json` holds API keys, kept apart from the config the way opencode
  does it.
* `agents/*.md`, `commands/*.md`, `skills/*/SKILL.md` and `AGENTS.md` work
  like their opencode counterparts.
* `sessions/` holds the saved conversations.

```json
{
  "model": "deepseek/deepseek-chat",
  "theme": "opencode",
  "server": { "enabled": true, "port": 4096, "password": "" },
  "permission": { "edit": { "/switch/*": "allow" } }
}
```

## Building

The NRO is built with devkitPro's official Docker image:

```bash
docker run --rm -v "$PWD":/src -w /src devkitpro/devkita64:latest make -j8
```

Or natively with devkitA64, libnx and the `switch-sdl2`, `switch-sdl2_ttf`,
`switch-curl` and `switch-zlib` portlibs:

```bash
make -j8
```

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
touched. [PLAN.md](PLAN.md) maps every opencode feature to the Switch and
tracks what's done, and [PLAN-0.2.md](PLAN-0.2.md) is what comes next.

## Credits

* [opencode](https://opencode.ai), whose design, tools, agents and look this
  port follows.
* [TomoToolNX](https://github.com/miiazertyy/TomoToolNX), whose app structure,
  embedded server and WebUI approach are reused here.
* [JetBrains Mono](https://github.com/JetBrains/JetBrainsMono), the console
  font (SIL Open Font License 1.1, see `romfs/fonts/OFL.txt`).
* [QR Code generator library](https://www.nayuki.io/page/qr-code-generator-library)
  by Project Nayuki (MIT License, see `src/ui/qrcodegen.hpp`).
* devkitPro, libnx, SDL2 and curl.

OpenCodeNX is licensed under the GNU GPL v3 (see [LICENSE](LICENSE)).
