# How bosto-driver works

## The protocol

The tablet starts in a plain HID mode meant for phones, and its standard pen
reports only cover the small mobile area. The vendor's macOS driver sends one
command when the tablet is attached, feature report `08 03 00 00 00 00 00 00`.
That switches the tablet to a vendor mode in which everything arrives as
64-byte report `0x06` covering the full surface, with 12-bit X/Y. The report
layout is documented in [`src/protocol.h`](../src/protocol.h).

`bosto-driver`:

1. finds the tablet's `/dev/hidraw*` nodes through sysfs and sends that command
   to the interface whose report descriptor declares feature report 8;
2. decodes the vendor reports;
3. creates virtual input devices with `/dev/uinput` that GNOME, KDE and X11 use
   like any other mouse or tablet;
4. waits for the tablet to be plugged in or re-plugged, and re-sends the command
   if the tablet falls back to mobile mode (e.g. after a USB reset on resume);
5. listens on `$XDG_RUNTIME_DIR/bosto-driver.sock` for which display the pen
   should cover.

## Display mapping

The virtual device's X/Y axes run from 0 to 32767, and the desktop stretches
that range over all monitors. To keep the pen on one monitor, `bosto-display`
sends the driver that monitor's position and size on the desktop
(`NAME WxH+X+Y DESKWxDESKH`). The driver then only emits values inside the
monitor's share of the range, rounded so that the pointer cannot land on a
neighbouring monitor. The socket is private to the user (mode 0600, peer uid
checked) and takes one request per connection: `get` or `set <display>`.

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
