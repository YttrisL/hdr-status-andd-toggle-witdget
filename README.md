# HDR Status & Toggle widget for Windows

A tiny always-on-top overlay that shows, at a glance, whether HDR is on or off, and switches it with one click.

Windows only gives you the HDR switch deep in *Settings → System → Display*, or the `Win + Alt + B` shortcut
which acts on all screens at once. This widget sits wherever you put it, tells you the
state, and lets you pick exactly which monitors it controls.

It works best with multiple monitors, where it can sit on a side screen while you play on the HDR one, but it
works just as well on a single monitor.

![The states, on a dark and a light background](docs/states.png)

| Text | Meaning |
|---|---|
| **HDR OFF** (white) | HDR is off |
| **HDR ON** (green) | HDR is on |
| **HDR N/A** (grey) | None of your chosen monitors can do HDR (or none is connected) |

## Features

- **Live HDR state**, read straight from Windows every second. It also follows changes made elsewhere
  (`Win + Alt + B`, Windows settings).
- **One click to switch**: off becomes on, on becomes off. Dragging the widget (when it isn't locked) never
  switches anything.
- **Choose your monitors**: one, several, or every HDR-capable monitor. Right-click → *HDR monitors* and tick
  the ones you want.
- **Gamma correction** (optional): while HDR is on, loads a gamma 2.2, 2.4, 2.6, 2.8 or 3.0 curve so SDR content
  stops looking washed out. Right-click → *Gamma correction*. Off by default. (You should really only use 2.2, but others are available if you have need for them.)
- **Put it anywhere**: drag it anywhere, even over the taskbar, then lock it. It comes back to the same spot
  after a reboot.
- **App exceptions**: list the apps it shouldn't stay on top of. When one of them is in front of the widget, the
  widget steps aside.
- **Your words, your colors**: rename every state and pick its color in a small text file. Changes show up
  instantly. Three text sizes, aligned left, center or right.
- **Blends into your taskbar** (optional): the *Default* theme is bold outlined text, readable over anything.
  The *Windows 10* and *Windows 11* themes use the taskbar clock's own font, size and smoothing, without outline:
  *Medium* is the clock's size, *Small* and *Large* one step down and up. Their white text turns black on a light
  taskbar. The match was checked at 100 % display scaling with a dark taskbar.
- **Featherweight**: one ~260 KB native exe, no runtime to install, no admin rights, about 0.1 % of one CPU core
  and a few MB of RAM. It never steals focus and has no taskbar button. It doesn't use the network.

## Install

1. Download this repository (*Code → Download ZIP*) and extract it.
2. Right-click `Install.ps1` → *Run with PowerShell*. It copies the widget to `%APPDATA%\HdrToggleWidget`, next
   to its settings, sets it to start with Windows and starts it. No admin rights needed.

Rather not install anything? Just run `HdrToggleWidget.exe` from wherever you like.
To update, simply run the latest `Install.ps1` again: your position, settings and labels are kept.
Don't want it at startup? Untick **Start with Windows** in its right-click menu.

## Use

- **Click** the text to switch HDR: on if it is off, off if it is on.
- **Drag** the text to move it (while *Lock position* is off). A click that doesn't move still switches HDR.
- **Right-click** for the menu: turn HDR on or off, choose the monitors, gamma correction, lock position, theme,
  text size, text align, edit settings, start with Windows, diagnostics, exit.

### Choosing the monitors

Right-click → **HDR monitors**. *All HDR-capable monitors* is the default. Tick one or several monitors to
control only those: the widget then reads and switches only them, and the others are left alone. A monitor that
can't do HDR is listed greyed out. Unticking the last monitor goes back to *All*.

- With several monitors chosen, the widget shows **HDR ON** only when *all* of them are on. If one is still off,
  it shows **HDR OFF**, and a click turns them all on.
- A monitor that is unplugged right now stays in your list, so it is picked up again when it comes back.

### Gamma correction

With HDR on, Windows shows SDR content (the desktop, most apps and games) with the sRGB curve, not the pure
gamma 2.2 most monitors and content are made for. Shadows come out lifted and washed out. Right-click →
**Gamma correction** and pick **Gamma 2.2**, **2.4**, **2.6**, **2.8** or **3.0** (a higher gamma gives darker
shadows). **No gamma correction** is the default, and your choice is kept in the settings file.

- The curve is loaded by the widget itself, with no helper program, as soon as a monitor is really in HDR mode,
  and **taken off** when HDR goes off, when you pick *No gamma correction*, and when you exit the widget.
- It only touches the monitors the widget controls (see *Choosing the monitors*), and leaves HDR content alone.
- It follows the *SDR content brightness* slider of Windows, and loads the curve again if Windows resets it
  (switching HDR, sleep, opening Windows settings...).
- If the widget is killed instead of exited (Task Manager, a crash), it can't take the curve off: it stays until
  Windows resets it, for example at the next restart.
- `--on` from the command line does not load a curve: only the running widget does.
- On a monitor connected to an AMD graphics card the AMD variant of the curve is used, on any other the NVIDIA
  one (like HDR Gamma Fix). If the graphics driver refuses the curve, *Diagnostics* says so.

### Settings file

Labels and settings live in one file, `%APPDATA%\HdrToggleWidget\settings.ini`: right-click → **Edit settings…**
opens it, and changes apply as soon as you save. Labels are under `[Labels]`, colors under `[Colors]` as
`#RRGGBB`. App exceptions go in `HideOver`, separated by `;` (for example `HideOver=vmconnect.exe;mstsc.exe` to
add Remote Desktop).

The theme is `Theme`: `Default`, `Windows10` or `Windows11` (also in the right-click menu).

`TextAlign` places the text in the widget, which is as wide as its longest label: `Left`, `Center` (default) or
`Right` (also in the right-click menu, under *Text align*).

The monitors are in `Monitors`, separated by `;`. Empty means every HDR-capable monitor. Each entry can be:

| Entry | Matches |
|---|---|
| `DELA1B2#4352` | one monitor, by the id the menu writes (right-click → *Diagnostics* lists them) |
| `DELA1B2` | every monitor of that model |
| `DELL AW3423DW` | a monitor by its name |
| `2` or `Display 2` | the monitor Windows calls *Display 2* in *Settings → System → Display* |

For example `Monitors=1;2`, or `Monitors=DELA1B2#4352`.

The gamma is in `Gamma`: `none` (the default), `2.2`, `2.4`, `2.6`, `2.8` or `3.0`. Any other value from `1.0` to
`4.0` works too (for example `Gamma=2.35`).

### From the command line

`HdrToggleWidget.exe --on`, `--off` or `--toggle` switches the chosen monitors without showing the widget, which
is handy for a shortcut or a hotkey tool. The exit code is `0` when done, `2` if Windows did not switch a monitor
and `3` if there is no HDR-capable monitor to switch.

## Privacy

The widget never connects to the internet: it only asks Windows about your monitors, switches HDR, loads the gamma
curve into your graphics driver when you choose one, and writes its own settings file. Nothing about you or your
PC leaves your computer.

## Compatibility

Windows 11 and Windows 10 (version 1709 or later). On Windows 11 24H2 and later, where *HDR* and *automatic color
management* are separate settings, the widget follows the **Use HDR** switch.

So far it has been tested on Windows 11 inside a virtual machine: reading the state, switching it, choosing the
monitors and the settings file all work there. A virtual display never really enters HDR mode, so it hasn't been
tried on a physical HDR monitor yet. If a monitor refuses to switch, right-click → *Diagnostics* says what
Windows reports for it. The gamma curves match the reference LUT of HDR Gamma Fix to the last digit and the
loading logic was tested against a simulated graphics driver, but a virtual display has no gamma ramp, so the
effect on a real screen hasn't been seen yet.

## Build from source

Install Visual Studio 2022 (or Build Tools 2022) with *Desktop development with C++*, then run `build.cmd`.

## License

[MIT](LICENSE)

## Credits

The gamma curves come from [Dylan Raga](https://github.com/dylanraga)'s sRGB-to-gamma research and
[LUT generator](https://dylanraga.github.io/gen-srgb-to-gamma-lut/), as used by the
[HDR Gamma Fix](https://github.com/kaeldrin-gh/HDR-Gamma-Fix) tray app (MIT). This widget reimplements the
formula; it doesn't bundle HDR Gamma Fix or Argyll CMS.
