<img src="assets/icon.svg" width="64" height="64" alt="">

# bosto-driver

Linux driver for the Bosto / SZ PING-IT **[T501] Driver Inside Tablet**
(USB `08f2:6811`).

On its own, Linux only uses the small *mobile area* printed on this tablet.
bosto-driver makes the **whole drawing surface** work, along with both pen
buttons and all 12 express keys. With several monitors, **Super+Alt+T** keeps
the pen on one of them.

Created in [T3 Code](https://t3.codes).

- Full 10 × 6 in surface, in mouse mode (default) or tablet mode with pressure and tilt
- Remappable express keys and pen buttons
- Per-monitor mapping that is remembered and follows monitors being plugged in or rearranged
- Recovers after replugging and suspend
- Plain C userspace program: libc and kernel headers only, plus GTK 4 for the display picker

## Install

You need `make`, a C compiler and, for the display picker, the GTK 4
development files (`libgtk-4-dev` on Debian/Ubuntu, `gtk4-devel` on Fedora).

```sh
git clone https://github.com/akucharsk/bosto-driver.git && cd bosto-driver
make && make test
sudo make install
sudo udevadm control --reload && sudo udevadm trigger
systemctl --user daemon-reload
systemctl --user enable --now bosto-driver bosto-display
bosto-display --install-shortcut
```

Then replug the tablet. This installs both programs to `/usr/local/bin`, a udev
rule that gives the logged-in user access to the tablet, and two systemd user
services: the driver, and a helper that keeps the pen on its monitor when
monitors change. `sudo make uninstall` removes them.

To try the driver without installing, run `./bosto-driver` (add `--dump` to see
every report). The tablet stays in full-area mode until it is unplugged.

## Choosing a display

The pen covers all monitors by default. Press **Super+Alt+T**, then click a
monitor or press its number. *All displays* (`0`) goes back to the default and
`Esc` closes the window.

![The display picker](assets/picker.png)

From a terminal:

```sh
bosto-display --list          # * marks the current choice
bosto-display --select 2      # or --select DP-2, or --select all
```

The choice is saved in `~/.local/state/bosto-driver/display`. If the chosen
monitor is unplugged, the pen covers all monitors until it comes back.

`--install-shortcut` adds a GNOME custom shortcut and refuses keys GNOME
already uses; pass other keys as `--install-shortcut='<Ctrl><Super>t'`, or
undo it with `--remove-shortcut`. On other desktops, bind `bosto-display` to a
key yourself.

## Configuration

Optional, in `~/.config/bosto-driver/config`. Start from the defaults with
`bosto-driver --print-config > ~/.config/bosto-driver/config`.

| Setting | Default | Meaning |
|---|---|---|
| `mode` | `mouse` | `mouse`: absolute mouse, normal cursor, no pressure. `tablet`: pen with pressure and tilt; on GNOME Wayland the app draws the cursor, so it may be invisible. |
| `key1` … `key12` | vendor layout | Express keys, top to bottom, then the next column: key combos (`ctrl+shift+z`, `bracketleft`, …), `mouse-left/right/middle`, `scroll-up/down` or `none`. |
| `pen_lower`, `pen_upper` | `stylus`, `stylus2` | Pen buttons (right and middle click in mouse mode), or any action above. |
| `click_force` | `130` | Force needed for a click (~870 is full force). |
| `click_slop_mm` | `1.5` (mouse), `0` (tablet) | How far a pressed pen must move before the pointer follows, so taps don't turn into drags. |
| `area`, `aspect` | whole surface | Use part of the surface, e.g. `aspect = 16:9`. |

## Troubleshooting

- **"tablet found, but its /dev/hidraw nodes are not accessible"**: install the udev rule, then replug the tablet.
- **"cannot create virtual devices via /dev/uinput"**: uncomment the uinput line in `udev/70-bosto-tablet.rules`, reinstall it and log in again.
- **The picker says the driver is not running**: `systemctl --user start bosto-driver`.
- **Clicks too stiff or too eager**: adjust `click_force`.
- **Anything else**: `bosto-driver --dump` prints each raw report and what was sent to the desktop.

How the driver talks to the tablet, and the hardware quirks it works around, are
described in [docs/hardware.md](docs/hardware.md).

## License

[GPL-2.0-or-later](LICENSE). Copyright (C) 2026 Antoni Kucharski.
