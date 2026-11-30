<img src="assets/icon.svg" width="64" height="64" alt="">

# bosto-driver

A small userspace Linux driver, in C, for the Bosto / SZ PING-IT
**"[T501] Driver Inside Tablet"** (USB `08f2:6811`). Out of the box Linux only
uses the small *mobile area* printed on the tablet. This driver makes the
**whole drawing surface** work, along with the pen buttons and all 12 express
keys. With several displays, a keyboard shortcut (**Super+Alt+T**) lets you
confine the pen to one of them.

Created in [T3 Code](https://t3.codes).

## How it works

The tablet starts in a plain HID mode meant for phones, and its standard pen
reports only cover the mobile area. The vendor's macOS driver sends one
command when the tablet is attached, feature report `08 03 00 00 00 00 00 00`.
That switches the tablet to a vendor mode in which everything arrives as
64-byte report `0x06` covering the full surface, with 12-bit X/Y.

`bosto-driver`:

1. finds the tablet's `/dev/hidraw*` nodes through sysfs and sends that command
   to the interface whose report descriptor declares feature report 8;
2. decodes the vendor reports (layout documented in
   [`src/protocol.h`](src/protocol.h));
3. creates virtual input devices with `/dev/uinput` that GNOME/KDE/X11 use like
   any other mouse or tablet, with the full surface mapped to the whole
   desktop;
4. waits for the tablet to be plugged in or re-plugged, and re-sends the command
   if the tablet falls back to mobile mode (e.g. after a USB reset on resume);
5. listens on `$XDG_RUNTIME_DIR/bosto-driver.sock` for which display the pen
   should cover (see [Choosing a display](#choosing-a-display)).

The driver is a userspace program, not a kernel module, and needs only libc and
the kernel headers. The optional display picker, `bosto-display`, needs GTK 4.

## Build and test

```sh
make          # builds ./bosto-driver and ./bosto-display; object files go in build/
make test     # replays real captures from this tablet through the decoder
```

`bosto-display` is built only if the GTK 4 development files are installed
(`sudo apt install libgtk-4-dev` on Debian/Ubuntu, `gtk4-devel` on Fedora).
Without them, `make` builds the driver alone and says so.

## Run

The driver needs read/write access to the tablet's `/dev/hidraw*` nodes and to
`/dev/uinput`. Most desktops already give the logged-in user `/dev/uinput`
(check with `getfacl /dev/uinput`); the hidraw nodes need the udev rule below.

```sh
./bosto-driver            # run in the foreground (Ctrl+C to stop)
./bosto-driver --dump     # also print every report and what was sent
```

**Note:** once the driver has switched the tablet, the tablet stays in full-area
mode until it is unplugged. If you stop the driver, unplug and replug the tablet
to get the stock (mobile area) behaviour back.

## Install

```sh
sudo make install                     # binaries, udev rule, systemd user units
sudo udevadm control --reload && sudo udevadm trigger
systemctl --user daemon-reload
systemctl --user enable --now bosto-driver bosto-display
bosto-display --install-shortcut      # Super+Alt+T opens the display picker
```

This installs:

- `/usr/local/bin/bosto-driver` and `/usr/local/bin/bosto-display`
- `/etc/udev/rules.d/70-bosto-tablet.rules`, which gives the logged-in user
  access to the tablet's hidraw nodes
- `/usr/local/lib/systemd/user/bosto-driver.service`, which runs the driver
  in your desktop session and waits for the tablet to be plugged in
- `/usr/local/lib/systemd/user/bosto-display.service`, which keeps the pen on
  its chosen display when displays change (see below)

`sudo make uninstall` removes them.

## Choosing a display

By default the tablet covers all displays together, stretched over the whole
desktop. To use it on one display only, press **Super+Alt+T**. A window shows
your displays as they are arranged. Click one, or press its number, to keep the
pen on it. *All displays* (or `0`) goes back to the default. `Esc` closes
the window without changing anything.

![The display picker](assets/picker.png)

The same from a terminal:

```sh
bosto-display --list          # numbered displays; * marks the current choice
bosto-display --select 2      # or --select DP-2, or --select all
```

Behind the scenes `bosto-display` tells the driver where that display sits on
the desktop, and the driver only sends positions inside it. The choice is
saved in `~/.local/state/bosto-driver/display` and survives restarts.

If displays are plugged in, unplugged or rearranged, the `bosto-display`
service (`bosto-display --background`) moves the pen's area to match. If the
chosen display is unplugged, the pen covers all displays until that display
comes back. Without that service the area only updates the next time you open
the picker.

**The shortcut:** `bosto-display --install-shortcut` adds a GNOME custom
shortcut. Running it again updates that entry rather than adding another. For
other keys use `--install-shortcut='<Ctrl><Super>t'`. The command refuses keys
that GNOME already uses, and `--remove-shortcut` removes the shortcut. On other
desktops, bind `bosto-display` to a key in the desktop's keyboard settings.

## Configuration

The driver reads `~/.config/bosto-driver/config` if it exists. To start one
from the defaults:

```sh
mkdir -p ~/.config/bosto-driver
bosto-driver --print-config > ~/.config/bosto-driver/config
```

The settings you are most likely to touch:

| Setting | Default | Meaning |
|---|---|---|
| `mode` | `mouse` | `mouse`: absolute mouse with a normal cursor everywhere, no pressure. `tablet`: a real pen with pressure and tilt (see below). |
| `key1` … `key12` | vendor layout | Express keys, numbered top to bottom then the next column. Key combos (`ctrl+shift+z`, `bracketleft`, `kpplus`, …), `mouse-left/right/middle`, `scroll-up/down`, or `none`. |
| `pen_lower`, `pen_upper` | `stylus`, `stylus2` | Pen buttons: right and middle click in mouse mode, or any action above. |
| `click_force` | `130` | Raw force for a click (~870 = full force). Lower it for lighter taps, raise it if it clicks without touching. |
| `click_slop_mm` | `1.5` (mouse) | How far the pen must move while pressed before the pointer follows, so taps don't become tiny drags. |
| `area` / `aspect` | whole surface | Use part of the surface, e.g. `aspect = 16:9` so circles stay round on a 16:9 screen. |
| `size_mm` | `254 152.4` | Physical size of the surface (10 × 6 in). |

Default express keys, top to bottom: `e`, `b`, `ctrl+minus`, `ctrl+equal`,
`[`, `]`, scroll up, `tab`, scroll down, `space`, `ctrl`, `alt`.

### Mouse mode vs tablet mode

In **tablet** mode, apps receive real pen events with pressure and tilt. On
GNOME (Wayland) the cursor is then drawn by the app under the pen, and on the
setup this was tested on it stayed invisible over app windows. **Mouse** mode
avoids that and is the default. Switch with `mode = tablet` if you want pressure
in a drawing app that draws its own brush cursor.

## Hardware quirks handled

These come from captures of this tablet and are covered by `make test`:

- **The tablet's "touching" flag is really "strong signal".** It stays on with
  the pen a millimetre above the surface, so drags never let go and quick taps
  merge into one press. It also drops out when pressing hard with a tilted
  pen. Contact is therefore taken from pressure, with hysteresis.
- **Pressure is inverted and sags when hovering close**: about 1640 far away,
  up to ~60 lower just above the surface, about 740 at full force. The no-force
  value is tracked automatically.
- **Taps slide 0.4–1.2 mm**, which apps would see as tiny drags (e.g. a tap
  on selected text not deselecting it). The click slop absorbs this.
- **When the pen is pulled away quickly**, the tablet repeats its last report
  ~220 ms later, still claiming contact. These stale reports are ignored so
  they cannot cause phantom clicks.
- **Positions just past the top/left edge** arrive as `0xf000 | distance` and
  are clamped to the edge.

## Troubleshooting

- *"tablet found, but its /dev/hidraw nodes are not accessible"*: install the
  udev rule, then replug the tablet.
- *"cannot create virtual devices via /dev/uinput"*: uncomment the uinput line
  in `udev/70-bosto-tablet.rules`, reinstall it, and log in again.
- *Clicks feel too stiff or too eager*: adjust `click_force`.
- *The display picker says the driver is not running*: start it
  (`systemctl --user start bosto-driver`). The picker talks to it through
  `$XDG_RUNTIME_DIR/bosto-driver.sock`.
- To investigate anything else, run `bosto-driver --dump`. It prints each raw
  report, how it was decoded, and what was sent to the desktop.

## License

Copyright (C) 2026 Antoni Kucharski

bosto-driver is free software: you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free Software
Foundation, either version 2 of the License, or (at your option) any later
version. See [LICENSE](LICENSE) for the full text.

SPDX-License-Identifier: GPL-2.0-or-later
