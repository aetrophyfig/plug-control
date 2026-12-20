PLUG CONTROL 1.8.0
==================
Switch your Alexa smart plugs from the Windows tray, next to the clock.

INSTALLING
- Run PlugControlSetup.exe and click Install. It installs for your Windows user only, so no
  administrator permission is needed. It adds a Start menu entry and an entry in
  Settings > Apps > Installed apps.
- If an older copy of Plug Control is running or set to start with Windows, setup closes it
  and moves its sign-in and settings over, so you don't have to sign in again. Leave
  "Remove the old copy" ticked to delete the old folder's files.
- To update later, run a newer PlugControlSetup.exe. Your settings stay.
- The first time, Windows may say "Windows protected your PC" because this app isn't signed
  with a paid certificate. Click "More info", then "Run anyway".

USING IT
- Click the plug icon in the tray to open the panel. Press On or Off next to a plug.
- Drag a plug's row (not its buttons) up or down to change the order.
- The sliders at the top set Echo volumes (they snap to every 10; the mouse wheel moves 10).
  With two or more sliders, Link makes them move together. Drag a slider's name to reorder.
- The panel also shows what each Echo is playing, with previous / play-pause / next buttons.
- Right-click the icon for: Refresh plug list, Settings, Start with Windows, Sign in again /
  Sign out, Uninstall and Quit.
- Windows 11 may tuck new tray icons under the ^ arrow. Drag the icon onto the taskbar to keep
  it in view.

SETTINGS (right-click the tray icon > Settings...)
- General: start with Windows, which Echo the commands go through, light/dark panel, what's
  playing on or off, and the pop-up messages (on/off, how long, sound).
- Plugs: for each plug, your own name for it, whether it shows in the panel, a dot on the tray
  icon while it's on, and automatic turn-off:
    "After it has been on for ..."  counts from when Plug Control first sees it on.
    "Every day at ..."              turns it off at that time if it's still on. If the PC was
                                    asleep at that time, it happens when the PC wakes up.
  Timers need Plug Control running. While the PC is locked it still checks once a minute for
  them (and not at all if no timers are set).
- Echos: your own name for each Echo, which ones get a volume slider (up to 4), and Link.
- Keypad: which key switches which plug (up to 6), and the knob's three keys, its Echo, the
  volume step per click, and the volume to un-mute to. Click a key box and press the key on
  the keypad (or any key or combination); Backspace clears it. "Default keys" puts back
  F16-F19 and F22-F24. Only keys that have a job are taken from other programs.
- Advanced: how often plug status is checked (5-60 seconds), the wait between commands,
  a troubleshooting log (off unless you turn it on), and where the data is kept.

KEYPAD (defaults)
    F16  Heat Press      F17  Fan      F18  Exhaust      F19  not used yet
    F22 / F23 (knob)     Volume of AE Trophy Alexa down / up, 5 per click
    F24 (knob press)     Mute; press again to go back to the volume it had
- A key checks the plug's real status first, then switches it the other way. A message slides
  up above the tray ("Exhaust: turning on"). Quick knob turns are gathered into one change,
  sent when you pause; the message shows the volume now and where you're taking it.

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
