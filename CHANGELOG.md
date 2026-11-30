# Changelog

## 0.0.1 (2026-11-30)

First release.

- `bosto-driver`: switches the [T501] tablet (USB `08f2:6811`) into vendor mode
  so the whole drawing surface works, and exposes it through uinput in mouse
  mode (default) or tablet mode with pressure and tilt. Handles both pen
  buttons, 12 remappable express keys, replugging and suspend.
- `bosto-display`: GTK 4 picker for which monitor the pen covers, opened with
  Super+Alt+T (`--install-shortcut`), plus `--list` and `--select` for the
  terminal. The choice persists and follows monitor changes.
- udev rule, systemd user services, and `make test` replaying captured
  sessions from the tablet.
