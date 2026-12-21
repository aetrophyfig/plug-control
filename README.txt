PLUG CONTROL 1.9.4
==================
Switch your Alexa smart plugs from the Windows tray, next to the clock.

INSTALLING
- Run PlugControlSetup.exe and click Install. It installs for your Windows user only, so no
  administrator permission is needed. It adds a Start menu entry and an entry in
  Settings > Apps > Installed apps.
- If an older copy of Plug Control is running or set to start with Windows, setup closes it
  and moves its sign-in and settings over, so you don't have to sign in again. Leave
  "Remove the old copy" ticked to delete the old folder's files.
- Updates install themselves (see UPDATES below). You can also run a newer
  PlugControlSetup.exe by hand; your settings stay.
- The first time, Windows may say "Windows protected your PC" because this app isn't signed
  with a paid certificate. Click "More info", then "Run anyway".

USING IT
- Click the plug icon in the tray to open the panel. Press On or Off next to a plug.
- Drag a plug's row (not its buttons) up or down to change the order.
- The sliders at the top set Echo volumes (they snap to every 10; the mouse wheel moves 5).
  With two or more sliders, Link makes them move together. Drag a slider's name to reorder.
- The panel also shows what each Echo is playing, with previous / play-pause / next buttons.
- Right-click the icon for: Refresh plug list, Settings, Check for updates, Start with Windows,
  Sign in again / Sign out, Uninstall and Quit.
- The tray icon is red while the plugs it follows are off, and green while one is on (hover
  over it to see which). It follows the plugs ticked in Settings > Plugs, or every plug if
  none are ticked.
- Windows 11 may tuck new tray icons under the ^ arrow. Drag the icon onto the taskbar to keep
  it in view.

SETTINGS (right-click the tray icon > Settings...)
- General: start with Windows, which Echo the commands go through, light/dark panel, what's
  playing on or off, and the pop-up messages (on/off, how long, sound).
- Plugs: for each plug, your own name for it, whether it shows in the panel, whether the tray
  icon turns green while it's on, and automatic turn-off:
    "After it has been on for ..."  counts from when Plug Control first sees it on.
    "Every day at ..."              turns it off at that time if it's still on. If the PC was
                                    asleep at that time, it happens when the PC wakes up.
  Timers need Plug Control running. While the PC is locked it still checks once a minute for
  them (and not at all if no timers are set).
- Echos: your own name for each Echo, which ones get a volume slider (up to 4), and Link.
- Keypad: which key switches which plug (up to 6), and the knob's three keys, its Echo, the
  volume step per click. Click a key box and press the key on
  the keypad (or any key or combination); Backspace clears it. "Default keys" puts back
  F16-F19 and F22-F24. Only keys that have a job are taken from other programs.
- Advanced: how often plug status is checked (5-60 seconds), the wait between commands,
  a troubleshooting log (off unless you turn it on), automatic updates with a "Check now"
  button, and where the data is kept.

KEYPAD (defaults)
    F16  Heat Press      F17  Fan      F18  Exhaust      F19  not used yet
    F22 / F23 (knob)     Volume of AE Trophy Alexa down / up, 5 per click
    F24 (knob press)     Pause or play what AE Trophy Alexa is playing
- A key checks the plug's real status first, then switches it the other way. A message slides
  up above the tray ("Exhaust: turning on"): green when a plug turns on, red when it turns
  off (timers' turn-offs too). Quick knob turns are gathered into one change,
  sent when you pause; the message shows the volume now and where you're taking it.
- With Link on in the panel, the knob sets every Echo that has a slider to the same volume,
  just like dragging a linked slider (only if the knob's Echo has a slider itself).
- Linked Echos are changed together with one request to Amazon.
- The knob press first checks what the Echo is playing right now (so it's right even if the
  music was paused from the Alexa app), then pauses it or plays it. If the Echo is in a
  group, the whole group pauses or plays.

UPDATES
- Plug Control looks for a new version on GitHub (github.com/aetrophyfig/plug-control) a few
  minutes after it starts and then every 6 hours. A new version is downloaded, checked against
  its SHA-256 checksum, and installed once no command is on its way and the panel and Settings
  are closed. Plug Control restarts by itself and a message says "Plug Control updated to ...".
- Turn it off in Settings > Advanced. "Check now" there (or "Check for updates" in the tray
  menu) asks before installing.
- Only the copy installed by PlugControlSetup.exe updates itself.

GOOD TO KNOW
- This uses the same unofficial Alexa connection as before, so Amazon's limits still apply:
  Amazon turns away about half of all commands at random, however they are spaced. When that
  happens Plug Control tries again every 5-10 seconds for up to 45 seconds. A refused command
  does nothing, so retrying never switches a plug twice.
- Plug status is checked every 5 seconds (adjustable). While the PC is locked or asleep it
  stops checking, and catches up as soon as you're back.
- Commands are sent as a typed "turn on <plug name>" to an Echo, exactly like saying it, so
  they always use the plug's name in Alexa, whatever you call it in Plug Control.
- If Amazon changes something on its side, this may stop working until it is updated.

FILES
- The program: %LOCALAPPDATA%\Programs\Plug Control (PlugControl.exe and this README.txt).
- Your data: %LOCALAPPDATA%\Plug Control (settings.json, login.json, and debug.log if the log
  is on). The Amazon sign-in in login.json is encrypted for your Windows account, so the file
  is no use on another PC or account. No passwords are ever stored.

UNINSTALLING
- Settings > Apps > Installed apps > Plug Control > Uninstall, or right-click the tray icon >
  Uninstall Plug Control. It removes the program, the Start menu and desktop shortcuts,
  "Start with Windows" and the Installed apps entry. Leave "Also delete my Amazon sign-in and
  settings" ticked to remove the data folder too; nothing else on the PC is touched.
- Optional, on Amazon's side: in your Amazon account under Content & Devices > Devices (or in
  the Alexa app), remove the entry named like "(your name)'s Plug Control".

-------------------------------------------------------------------------------
Plug Control includes cJSON:

Copyright (c) 2009-2017 Dave Gamble and cJSON contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
