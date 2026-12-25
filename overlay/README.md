# The in-game overlay

`opencodenx.ovl`, an overlay for nx-ovlloader (the Tesla menu or Ultrahand
loads it). The app puts it in `/switch/.overlays` when console control is
turned on (Settings, Console control), and takes it away when it's turned
off.

It is a panel on the left of the screen, over the running game, with one
thing in it, so it costs the game little:

* **Agent:** the sessions of the OpenCodeNX that controls the console (the
  app itself, or OpenCodeNX on a PC with the console's address in its
  settings). Every OpenCodeNX server with console control tells the sysmodule
  where it is and gives it a token for the overlay (`POST /v1/agent`, every
  minute); the overlay asks the sysmodule (`GET /v1/agent`). It shows a session's
  last messages (`/session/ID/brief`), answers its permission prompts and
  questions, stops it, and asks it something from its own keyboard. While
  the panel is hidden, a banner at the top says when the agent asks
  something. With the app closed, writing to it starts the chat agent
  (`POST /v1/agent/start`).

The agent's tasks, the game's cheats, frozen values and macros are in the
app and the WebUI's Console tab (the overlay had tabs for them; it asked
the sysmodule for each every few seconds). It asks how the agent is
doing every 5 s while hidden (1.5 s while a message waits), 2.5 s while
shown (0.5 s while a message waits, 1 s while the agent works), and the
sysmodule's status every 4 s.

Beside "OpenCodeNX" at the top, what OpenCodeNX takes of the console:
the memory of the overlay, the sysmodule and the chat agent (when it runs),
and their share of the processor's four cores (the overlay's from its two
threads' time, the sysmodule's from its `/v1/status`, `"usage"`), updated
with each status.

The model list (+ in a chat) comes from an agent. With none answering, the
overlay starts the chat agent and shows the list once it answers.

Its two threads (the screen, and one for its requests and the SD card's
reads in turn) come out of what every system program shares.

On firmware older than 23.0.1 it only says that console control needs
23.0.1 or later, and makes no requests (the app doesn't install it there).

The WebUI's address is at the top right (the app's port when OpenCodeNX
runs on the console, or the PC's address for OpenCodeNX on a PC): a tap on it, or ZR on the home
screen, shows it as a QR code (`ovl_qr.cpp`, a small encoder of its own: the
app's qrcodegen took 10 KB of the overlay's packed size), and A,
B, ZR or a tap closes it.

While the agent's input (the console tool, the WebUI's controller)
is meant for the game, it goes there with the panel open: every half
second the overlay tells the sysmodule whether it holds the controller
(`GET /v1/overlay?state=1`, or 2 once it let go, 0 hidden) and hears
whether input is coming (`"through"`). Then it lets go of the controller,
takes no input but its key combo, and says "The agent is playing" at the
top; the sysmodule waits up to 2 seconds for it to let go before pressing,
and 2 seconds after the last input the overlay takes the controller back.
Input sent with `"overlay": true` waits for the overlay to hold the
controller instead, so it lands on the panel.

B closes the overlay. Minus hides the panel and
keeps the agent's questions coming as a line at the top of the screen; the
menu's key combo (`L+DDOWN+RS` unless `/config/ultrahand/config.ini` or
`/config/tesla/config.ini` says otherwise) shows it again.

## How it's made

Its own small framework, not libtesla: `main.cpp` makes a managed vi layer
over everything (448x720 pixels, RGBA4444, on every layer stack), reads
the controller and the touch screen, and while the panel is shown keeps
the game and the system applets from getting the controller (hid:sys
EnableAppletToGetInput). Everything else is portable C++ (`ovl_*.cpp`):
drawing into the layer's buffer, text from the console's system fonts
with stb_truetype (`src/third_party/stb`), a small HTTP client, and the
screens. The host build runs the same code in the `overlay_app` test
against a pretend console and a real OpenCodeNX server;
`OCNX_OVERLAY_PNG=<dir>` saves what it draws.

## Its log

`/switch/OpenCodeNX/logs/overlay.log`, for reports (an older overlay's
`overlay.log` moves there). Each line starts with the seconds the console
has been on, so it lines up with `logs/sysmodule.log` (the sysmodule's own
uptime is logged when it first answers).
It has:

* each request that fails, once when it starts failing and when its
  reason changes (then after 10, 100 and 1000 in a row), with how: refused
  (nothing listens on that port), no answer while connecting, connected
  and sent but nothing came, an answer cut short (bytes of how many), the
  connection closing without an answer, or what the server answered;
  then "works again after N failures". Answers that took 3 s or more.
* the agents the sysmodule names (address, and how long ago each said
  where it is; older than 5 minutes is left out), the chat agent's
  state, the sysmodule's build, and what the session list says when it
  doesn't load;
* what the overlay said (its toasts), shown and hidden, and the start
  (with the overlay's build) and close.

No token goes in it. The same line again is counted ("(3 more times)").
Past 64 KB it becomes `logs/overlay.log.1` and a new one starts.

The HTTP client reads an answer until its `Content-Length` (or last
chunk) is in, not only until the server closes, and an answer shorter
than its `Content-Length` is an error ("the answer was cut short")
instead of an empty list.

The overlay process has a few MB of memory: the two framebuffers and the
linear copy take about 2 MB, and the overlay asks the agent for short
replies (`?brief=1`, the last 12 messages in short).

`make` here (devkitPro) builds `opencodenx.ovl`; the app's Makefile builds
it and packs it into the app.
