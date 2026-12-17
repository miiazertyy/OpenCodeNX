# The in-game overlay

`opencodenx.ovl`, an overlay for nx-ovlloader (the Tesla menu or Ultrahand
loads it). The app puts it in `/switch/.overlays` when console control is
turned on (Settings, Console control), and takes it away when it's turned
off.

It is a panel on the left of the screen, over the running game:

* **Agent:** the sessions of the OpenCodeNX that controls the console (the
  app itself, or OpenCodeNX on a PC with the console's address in its
  settings). Every OpenCodeNX server with console control tells the sysmodule
  where it is and gives it a token for the overlay (`POST /v1/agent`, every
  minute); the overlay asks the sysmodule (`GET /v1/agent`). It shows a session's
  last messages (`/session/ID/brief`), answers its permission prompts and
  questions, stops it, and asks it something from its own keyboard. While
  the panel is hidden, a banner at the top says when the agent asks
  something.
* **Tasks:** the agent's background tasks, and stopping one.
* **Cheats** and **Values:** the game's cheats (on or off) and frozen
  values (let go), through the sysmodule.
* **Macros:** controller sequences in
  `/switch/OpenCodeNX/console/sequences` (the console tool's `record`, or
  "Record a macro" here), played on the game.

L and R change tabs and B closes the overlay. Minus hides the panel and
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

The overlay process has a few MB of memory: the two framebuffers and the
linear copy take about 2 MB, and the overlay asks the agent for short
replies (`?brief=1`, the last 12 messages in short).

`make` here (devkitPro) builds `opencodenx.ovl`; the app's Makefile builds
it and packs it into the app.
