[中文](README.md) | [English](README.en.md)

# uuyc-wayland-bridge

A generic **Wayland → GNOME Mutter D-Bus bridge** that enables NetEase **UU Remote (`uuyc`)** to work as a **controlled host** on non-GNOME Wayland compositors (such as **KDE Plasma Wayland**, Hyprland, Sway, etc.).

## Why This Project?

On Linux, NetEase UU Remote (`uuyc`) only implements host capture/input backends for X11 (`X11DesktopAccess`) and GNOME Mutter's private D-Bus interfaces (`MutterDesktopAccess`). On non-GNOME Wayland compositors such as KDE Plasma 6 Wayland, host control reports `unavailable`.

This project bridges the gap with two lightweight pure-C components without modifying `uuyc` binaries:

1. **`mutter-wayland-bridge` ([src/bridge.c](src/bridge.c))**:
   - Implements `org.gnome.Mutter.DisplayConfig`, `org.gnome.Mutter.RemoteDesktop`, and `org.gnome.Mutter.ScreenCast` on the user session D-Bus.
   - Queries real monitor geometry and logical layout via standard Wayland protocols (`wl_output` + `xdg-output-unstable-v1`), supporting **per-monitor streaming and switching**.
   - Forwards screen capture and pointer/keyboard input to standard **XDG Desktop Portal** (`org.freedesktop.portal.ScreenCast` / `org.freedesktop.portal.RemoteDesktop`) and PipeWire.
   - Written in pure C (`glib-2.0` / `gio-2.0` and `wayland-client`).

2. **`libuuyc_dbus_fix.so` ([src/uuyc_dbus_fix.c](src/uuyc_dbus_fix.c))**:
   - Injected into `uuyc.service` via `LD_PRELOAD`, allowing root-owned `uuyc_server` to authenticate with the user session's `dbus-broker` (`AUTH EXTERNAL` / `SO_PEERCRED`) and pass peer-credential checks.

> If `org.gnome.Mutter.RemoteDesktop` is already owned (e.g., on a real GNOME session), `mutter-wayland-bridge` exits immediately without interfering.

## Features

- Screen capture via PipeWire
- Mouse movement (absolute & relative), button clicks, scrolling, and keyboard input forwarding
- Independent multi-monitor streaming and live monitor switching from the controller
- Pure C implementation with `systemd` unit integration
- Ready-to-build Arch Linux (`pacman`) and Debian / Ubuntu (`.deb`) packaging

## Build Dependencies

- `gcc`
- `pkg-config`
- `glib-2.0` / `gio-2.0`
- `wayland-client` and `wayland-scanner`

Manual build:

```bash
make
```

## Packaging & Installation

### Arch Linux (`pacman`)

```bash
make arch
sudo pacman -U build/arch/uuyc-wayland-bridge-0.1.0-1-x86_64.pkg.tar.zst
```

### Debian / Ubuntu (`.deb`)

```bash
make deb
sudo apt install ./build/uuyc-wayland-bridge_0.1.0_amd64.deb
```

## Usage

After installing the package, enable the user bridge service and restart `uuyc.service`:

```bash
systemctl --user enable --now uuyc-wayland-bridge.service
sudo systemctl restart uuyc.service
```

1. Approve the XDG Desktop Portal authorization prompt on first launch.
2. For independent multi-monitor switching, select **each individual monitor** in the portal dialog.
3. Connect from your UU Remote controller to view, control, and switch monitors.

## Notes

- `libuuyc_dbus_fix.so` includes `geteuid` offset hooks tuned for `uuyc` `4.48.7.27441`. If a future `uuyc` update breaks host mode, set `UUYC_DBUS_FIX_DEBUG=1` in `uuyc.service` to inspect `/tmp/uuyc_dbus_fix.log`.
- If you previously created a manual `override.conf` under `/run/systemd/system/uuyc.service.d/` or `/etc/systemd/system/uuyc.service.d/`, remove it before installing the package so `/usr/lib/systemd/system/uuyc.service.d/10-wayland-bridge.conf` takes effect cleanly.

## License

Licensed under the [MIT License](LICENSE).
