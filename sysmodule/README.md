# The OpenCodeNX sysmodule: console control

The OpenCodeNX sysmodule (`ocnxd` in the code) is an Atmosphère sysmodule
(program id `420000000000C0DE`) that lets
OpenCodeNX's agent use the console itself while a game runs:

* **Screen:** JPEG screenshots of what's on the TV (`caps:sc`, firmware 9.0.0+).
* **Controller:** a virtual Pro Controller (`hid:dbg`'s HDLS, 7.0.0+): buttons,
  sticks, timed sequences, recording the player's own controller and playing it
  back; touch (taps and swipes) and a keyboard (typing into the system
  keyboard) through `hid:dbg`'s auto-pilot states.
* **Game memory:** through Atmosphère's cheat service `dmnt:cht`: the running
  game's memory map, reads and writes (with addresses like `main+0x1234` or
  pointer paths like `[heap+0x10]+0x8`), searches (a value, or an unknown one
  narrowed with changed/unchanged/increased/decreased), frozen addresses,
  pausing the game, and cheats in Atmosphère's own format (added, toggled,
  removed, and saved to `/atmosphere/contents/<program id>/cheats/<build id>.txt`).
* **Apps:** the installed games and apps, the running one, closing it, and
  removing one (with a typed confirmation). Closing goes through the HOME
  menu, as a player does it: HOME, X, Close. The game or app is asked to
  quit, so it saves and ends by itself. Ending its process at once
  (`pm:shell`) loses what it hasn't saved and shows "an error occurred", so
  that takes an explicit `"force": true`.

OpenCodeNX installs it on its first start (with Atmosphère; Settings,
Console control turns it off), writes `/switch/OpenCodeNX/console-control.json`
with a random token, starts it, and updates it when the app carries a newer
one. Its API listens on `127.0.0.1:4097` only, unless the user turns on
local-network access; even then it answers private addresses only, and every
request needs the token (`Authorization: Bearer <token>`, or `?token=`).

While the app is closed, it also answers on the WebUI's port (4096, the
`"web"` part of `console-control.json`), so a browser keeps one address: `/`
is a page to see and drive the console, `/console/v1/...` is the API for the
browsers the app signed in (their tokens' SHA-256 are in `devices.json`), and
the app's routes answer `503 {"closed": true}` until it is back. The app asks
for the port when it opens (`POST /v1/web/release`) and gives it back when it
closes (`POST /v1/web/take`).

Four threads, started once, serve the connections: a thread per connection
leaked on the console (libnx frees a thread only when it is joined), and the
system's thread limit, shared by every system module, ran out. The serving
loop keeps each connection until its request starts, so the spare
connections browsers open ahead hold no thread, and reads what a browser
still sends after the answer until it closes (closing with unread data
resets the connection, and the browser drops the answer).

`/switch/OpenCodeNX/logs/sysmodule.log` (with every other log of
OpenCodeNX in `logs/`; an older sysmodule's `sysmodule/web.log` moves there)
says what happened on the WebUI's port: when the sysmodule took it or gave it to the app, why it couldn't
take it, the page loads and every answer other than 200.

When the console's network goes down or comes back (sleep, Wi-Fi
reconnecting, at boot), a port can stop working: every connection to it
fails ("Software caused connection abort"). The sysmodule then closes it
and opens it again, at once the first time and after 1, 2, 5, 10 and 30 s
while it keeps failing, and its log says so once ("every connection
fails ... so it is opened again", "open again", "connections come in
again"). It used to log each failure, ten lines a second, and answer
nothing until the console restarted. The app's and the chat agent's
servers do the same (`src/core/accept_health.hpp`), and say so in
`logs/server.log` and `logs/agentd.log`.

### Memory

The sysmodule takes about 2.2 MB of the system's memory while it runs: its
code (about 300 KB), a 128 KB main stack, a 512 KB buffer for the
pictures of the screen and a 1.28 MB heap, which holds the socket pool
(384 KB), four request threads with 64 KB stacks and, while the console is
controlled or watched, the dot on its screen (about 290 KB: the GPU's
transfer memory and its layer's buffers, let go of after a minute off).
The pictures' buffer is theirs alone: screenshots and the live view take
turns with it (a screenshot goes first), so they work however little of
the heap is free. A request body is 512 KB at
most and nests lists and objects 32 deep at most; input steps are built
one at a time from the body's text, and a recording is written as text,
so a minute of stick moves stays a few hundred KB. A request that would
run the heap out is answered `503` ("short of memory") instead. The log
has `memory:` lines: the heap in use at the start, then each time its
high-water mark grows by 64 KB.

The system's memory, which every sysmodule shares, must never run out:
at 0 system services and Atmosphère's own fatal handler fail, and the
console crashes. So, once a second, the sysmodule checks what is free
(the System resource limit and the System pool, whichever is less):

* under 6 MB, it stops the chat agent at once (it is the one that grows;
  the sysmodule's own memory is fixed);
* it doesn't start under 3 MB free. Once running, its memory never grows,
  so ending would only lose console control: it ends, giving its own 2 MB
  back, only under 1 MB free for 5 checks in a row. Either way it writes
  why in `/switch/OpenCodeNX/sysmodule/stopped.txt`, which the app's
  **+ › Console control** and the overlay show. The app starts it again
  only with 9 MB free.

The chat agent starts only with 20 MB free (the console loads 3.5 MB of
it before it can check), takes 6 to 8 MB, leaves 10 MB, and quits by
itself under 5 MB.

Memory isn't the only limit system programs share: threads, events and
IPC sessions have one too. When the threads run out, Atmosphère's fatal
handler can't start its own and the console crashes ("limit reached").
The chat agent starts only with 64 of each left, the sysmodule stops it
under 32, and it quits by itself under 24 threads. `logs/sysmodule.log` has a
`limits:` line every 10 minutes and whenever one runs short, and an
`app:` line each time the game or app on the screen changes, and a
`virtual controller:` line each time it is plugged in or unplugged, with
who for.

The virtual controller is plugged in only while someone uses it. The
first button or stick move plugs it in (touches and typing go another
way). Who uses it comes with the input (`"who"`: an agent's session), and
it is unplugged once nobody does: a session when its turn is over (the
app says so at `/v1/input/controller`), 30 s after it turned to something
else or waits for the user, or 3 minutes after its last input if it never
says anything again; a browser 3 s after its page closed, or a minute
after its last press; input that names nobody after 10 s. A session that
asked for it to stay keeps it between turns, for 10 minutes after its
last use. When the game or app changes, it stays only for who pressed
something in the last 10 s.

If the console crashes as it starts, a sysmodule starting at boot would
make it crash at every start until it's deleted. So when the console has
been on for under 2 minutes as it starts, it counts the start in
`sysmodule/boot-guard`, and resets the count after running 3 minutes;
at the fourth start in a row that didn't, it removes its `boot2.flag`,
writes why in `sysmodule/disabled.txt` and ends. The app then leaves it
off and says so in **+ › Console control**; **Restart the sysmodule**
turns it on again.

### The chat agent (OpenCodeNX-chat)

While the app is closed, the app's routes (`/app`, `/session`...) answer
`503 {"closed": true, "agent": "stopped"}`, and the console page offers
**Start the chat**. That button (`POST /console/chat`, for an allowed
browser) or A in the overlay (`POST /v1/agent/start`, with the control
token) makes the sysmodule start a second program, OpenCodeNX-chat
(`0x420000000000C0DF`, built from `../agentd`), with `pm:shell`; nothing
starts it by itself, since a page left open used to keep it running and
its memory then kept games from starting. It is the app's engine and
WebUI server built without the UI, git, node, Python, Lua, TinyCC or SSH
(about 3 MB of code). Its heap is 6 to 8 MB of the system pool, and it
starts only with 20 MB free, so 10 MB stay for games and the system
(otherwise the reason is in `/switch/OpenCodeNX/agentd/error.txt`); see
"Memory" for when it is stopped.
It takes the port like the app (`POST /v1/web/release` with
`{"by": "agent"}`), quits 5 minutes after the last message or action
once no turn is running (open pages don't keep it), and stops when the
app opens: the app's release makes the sysmodule ask it to quit
(`POST /agentd/quit`, with the control token), then stops it. The app
installs it in `/atmosphere/contents/420000000000C0DF/exefs.nsp` with the
sysmodule, and its WebUI files in `/switch/OpenCodeNX/agentd/romfs`.
`"agent": false` in the `"web"` part turns it off (the app's setting
**Chat with OpenCodeNX closed**). Its log is
`/switch/OpenCodeNX/logs/agentd.log`.

Using any of this in online games can get a console banned from Nintendo's
online services. Use it offline.

## The API

All bodies are JSON; replies are `{"ok": true, ...}` or
`{"ok": false, "error": "..."}`.

| Route | What it does |
| --- | --- |
| `GET /v1/ping` | `{"name":"OpenCodeNX","version":...}`, no token needed |
| `GET /v1/status` | firmware, Atmosphère, what works, the running app, the controller (`"controller"`, and `"controller_for"`: who uses it), the search, the dot (`"dot"`: `off`, `watched` or `controlled`; `"dot_error"` when it couldn't show) |
| `GET /v1/report.zip` | the report for help (`src/core/report.hpp`): every log, the newest Atmosphère fatal and crash reports and `report.txt` (versions, memory, this status, the sysmodules, mods and overlays on the SD card), written to `/switch/OpenCodeNX/logs/report.zip` and sent from there (`/console/v1/report.zip` on the Web UI's port) |
| `GET /v1/screen.jpg[?overlays=1]` | a screenshot |
| `POST /v1/input` `{"steps":[...], "who"?, "keep_ms"?, "overlay"?: true}` | runs input steps (below) for `who`, whose virtual controller stays plugged in `keep_ms` more (above says how long otherwise); while the overlay's panel is open they go to the game behind it, or to the panel with `"overlay": true` |
| `POST /v1/input/release` | lets go of everything and unplugs the virtual controller, whoever uses it |
| `POST /v1/input/controller` `{"who", "state"}` | the virtual controller itself: `on` plugs it in and keeps it for `who` between turns (`keep_ms`, 10 minutes), `idle` when `who` does something else, `done` when its turn is over (its steps stop and what it held is let go), `off` unplugs it even if it asked for it to stay; `{"controller": bool}` says whether it's still plugged in |
| `GET /v1/live` (WebSocket) | the live controller: buttons, sticks, touch and keys held for as long as the browser holds them (below) |
| `GET /v1/live/video[?video=h264&fps=N&overlays=1]` (WebSocket) | the live picture: JPEG pictures, or the game's video (below) |
| `POST /v1/input/record` `{"seconds":5}` | records the player's controller as steps |
| `GET /v1/process/info` | the game's program id, build id and memory areas |
| `POST /v1/process/pause`, `/resume` | pauses or resumes the game |
| `GET /v1/memory/regions` | the game's memory map |
| `POST /v1/memory/read` `{"address", "size"}` or `{"address", "type"}` | bytes as hex, or a typed value |
| `POST /v1/memory/write` `{"address", "hex"}` or `{"address", "type", "value"}` | writes |
| `POST /v1/memory/search` `{"new", "type", "cmp", "value", "where"}` | starts or narrows a search |
| `GET /v1/memory/results?offset=&limit=` | the matches with their values now |
| `POST /v1/memory/freeze` `{"address", "type", "value"?}`, `/unfreeze`; `GET /v1/memory/frozen` | frozen addresses |
| `GET /v1/cheats`; `POST /v1/cheats/add` `{"text", "enabled"}`, `/toggle` `{"id"}`, `/remove` `{"id"}`, `/save` | cheats |
| `GET /v1/apps`; `POST /v1/apps/remove` `{"id", "confirm"}` | apps |
| `GET /v1/sysmodules` (`?all=1`) | the installed sysmodules: `id`, `name`, `boot` (starts with the console), `running`, `memory` (bytes), `needs_restart`; the memory `pools` and `system_free`; with `all=1` every process with its RAM |
| `POST /v1/sysmodules` `{"id", "on"}` | on: starts it now and with the console; off: stops it and takes its `boot2.flag` away. One whose `toolbox.json` asks for a restart (or that has none) changes at the next one |
| `POST /v1/apps/close` `{"force"?, "self"?}` | closes the running game or app from the HOME menu (up to 30 s; the answer says whether it closed), or ends it at once with `"force": true`. When it is OpenCodeNX itself, `"self": true` is needed: its agent asking for this would end its own turn |
| `GET /v1/users` | the console's users, in the user picker's order, and who played last |
| `POST /v1/apps/pick_user` `{"user"?, "within_ms"?}` or `{"cancel": true}` | for the next `within_ms` (90 s), when the system's user picker opens, picks `user` (a name or its number; whoever played last by default) with the virtual controller: left to the first user, right to this one, A |
| `GET /v1/agent`; `POST /v1/agent` `{"url", "token", "name"}` or `{"url", "gone": true}` | the OpenCodeNX servers that control this console say where they are (every minute), for the in-game overlay |
| `GET /v1/overlay?state=N` | the overlay, every half second while its panel is open: `0` hidden, `1` it holds the controller, `2` it let go; `{"through": bool}`: whether the input coming goes to the game. Input waits up to 2 s for the overlay to let go of the controller (or, for `"overlay": true`, to take it back); 2 s after the last input it takes it back |

Types are `u8 s8 u16 s16 u32 s32 u64 s64 f32 f64`. Search comparisons are
`eq ne gt lt ge le` (with a value), `changed unchanged increased decreased`,
and `unknown` for a first search that keeps every value (256 MB at most; the
results live in `/switch/OpenCodeNX/sysmodule/`).

Input steps: `{"press": "A"}` (or `["ZL","R"]`, `"A+B"`, with `ms` and `gap`),
`{"hold": [...]}`, `{"release": [...] | "all"}`,
`{"stick": "left", "x": -1..1, "y": -1..1, "ms"?}`,
`{"set": {"buttons": [...], "left": [x, y], "right": [x, y]}}`,
`{"wait": ms}`, `{"touch": [x, y], "ms"?}`, `{"swipe": [[x, y], ...], "ms"?}`,
`{"type": "text"}`, `{"key": "Enter"}`, `{"repeat": n, "steps": [...]}`.
Buttons: `A B X Y L R ZL ZR PLUS MINUS UP DOWN LEFT RIGHT LSTICK RSTICK HOME CAPTURE`.

### The dot

While something controls the console (a browser holding `/v1/live`, input
steps from `/v1/input`, the user picker's presses) the sysmodule shows an
orange dot at the top right of the screen, and a green one while
something only watches it (`/v1/live/video`, `/v1/screen.jpg`), as an
iPhone does for its camera and microphone. It shows at once and goes 3
seconds after the last of it. It is a 24x24 layer of its own (a managed vi
layer, as the overlay's panel is) over everything, only on the TV's and
the handheld screen's layer stacks, so it isn't in screenshots, the
console's videos or the game video; its memory goes back after a minute
off. When it can't show, `/v1/status` says why in `"dot_error"`, the log
has the same line, and it's tried again 10 seconds later.

### Live control

`/v1/live` and `/v1/live/video` are WebSockets (the token as `?token=` or
a Bearer header), for one browser each: a second one takes over, and the
first is closed with code 4000. On the WebUI's port, while the app is
closed, they are `/console/v1/live` and `/console/v1/live/video`; the app
passes the same paths through to the sysmodule while it's open.

`/v1/live` answers `{"ok":true}` and takes text messages as things change:
`{"pad": [buttons, lx, ly, rx, ry]}` (button bits: A 1, B 2, X 4, Y 8,
LSTICK 16, RSTICK 32, L 64, R 128, ZL 256, ZR 512, PLUS 1024, MINUS 2048,
LEFT 4096, UP 8192, RIGHT 16384, DOWN 32768, HOME 262144, CAPTURE 524288;
sticks -32767..32767), `{"touch": [x, y]}` and `{"touch": null}` (1280x720),
`{"keys": [modifiers, usage...]}` (a USB keyboard's, up to six keys), and
`{"ping": 1}`. What it holds stays down until the browser lets go, leaves,
or sends nothing for 3 seconds (`{"released": ...}` says so). The agent's
input steps stop when the browser takes the controller. The browser hears
when the virtual controller is plugged in and unplugged (`{"controller":
true, "by": "the browser, the agent"}`, `{"controller": false}`), and
`{"unplug": true}` from it unplugs it.

`/v1/live/video` sends binary messages whose first byte says what follows:
1, a JPEG picture; 2, the time in microseconds (8 bytes, little-endian)
and then one H.264 picture in Annex B form (SPS and PPS before each key
frame); 3, a byte of channels and 4 of rate (little-endian), then the
game's sound as 16-bit little-endian PCM, interleaved (48 kHz stereo,
about 16 ms a message). A text message comes first and whenever that
changes: `{"video": "jpeg" | "h264", "fps": N, "why": "...", "source":
"...", "sound": true}` (`sound` when there is sound to have).
`fps` (1-30, 15 by default) paces the pictures. With `video=h264` it sends
the running game's video: from
[Switch Frame Tap](https://github.com/TomasUribe/switch-frame-tap) when it
runs (program `0100000000000C20`, its Connection set to Network: the
sysmodule is its viewer, on `127.0.0.1:9950`, or `"frame_tap": "IP:PORT"`
in `console-control.json`), up to 1080p60; else the console's recorder
(grc:d), 720p30. While there is none (the HOME menu) it sends pictures,
and `why` says why. Sound comes from Switch Frame Tap, with `sound=1` or `{"sound": true}`.
The browser may send `{"fps": N}`, `{"overlays": true}`, `{"sound": bool}`
and `{"key": true}` (a key frame now, after its player started over). The
recorder is never begun while SysDVR or Switch Frame Tap runs: a second
user makes it stop the console.

## Building

`make` in this folder with devkitPro (`devkitpro/devkita64`) builds
`OpenCodeNX.nsp`; the app's own `make` builds it first and carries it in its romfs.
The server, the input sequences, the memory search and the cheat parser are
portable C++ (`ctl_*.cpp`); the host build runs them over a pretend console
(`backend_fake.cpp`) in `oc_tests` (`ocnxd_server`, `ocnxd_config`).
`dmntcht.c` is OpenCodeNX's own client for `dmnt:cht`, written from the
service's command ids and argument layouts.
