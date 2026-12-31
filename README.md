[中文](README.md) | [English](README.en.md)

# uuyc-wayland-bridge

一个通用的 **Wayland → GNOME Mutter D-Bus 桥接器**，用于让网易 **UU 远程 (`uuyc`)** 在非 GNOME 的 Wayland 桌面环境（如 **KDE Plasma Wayland**、Hyprland、Sway 等）下正常作为**被控端**使用。

## 为什么需要这个项目？

Linux 版网易 UU 远程（`uuyc`）目前在被控端仅支持 X11（`X11DesktopAccess`）或 GNOME Mutter 的私有 D-Bus 接口（`MutterDesktopAccess`），在 KDE Plasma 6 Wayland 等纯 Wayland 合成器下会提示被控不可用（`unavailable`）。

本项目通过两个轻量级纯 C 组件，在无需修改 `uuyc` 本身二进制的前提下打通了通用 Wayland 环境：

1. **`mutter-wayland-bridge`（[src/bridge.c](src/bridge.c)）**：
   - 在用户会话 D-Bus 上实现 `org.gnome.Mutter.DisplayConfig`、`org.gnome.Mutter.RemoteDesktop` 和 `org.gnome.Mutter.ScreenCast` 接口。
   - 通过标准 Wayland 协议（`wl_output` + `xdg-output-unstable-v1`）读取真实显示器拓扑与逻辑坐标，支持**多显示器独立画面与切换**。
   - 将画面采集与鼠标/键盘控制转发到标准的 **XDG Desktop Portal**（`org.freedesktop.portal.ScreenCast` / `org.freedesktop.portal.RemoteDesktop`）和 PipeWire。
   - 纯 C 编写（仅依赖 `glib-2.0` / `gio-2.0` 和 `wayland-client`）。

2. **`libuuyc_dbus_fix.so`（[src/uuyc_dbus_fix.c](src/uuyc_dbus_fix.c)）**：
   - 以 `LD_PRELOAD` 方式注入 `uuyc.service`，解决以 `root` 身份运行的 `uuyc_server` 访问用户态 D-Bus（`dbus-broker` `AUTH EXTERNAL` / `SO_PEERCRED`）与 Wayland 套接字时的权限及身份校验问题。

> 如果检测到当前会话已经存在原生的 `org.gnome.Mutter.RemoteDesktop`（即原生 GNOME 环境），`mutter-wayland-bridge` 会自动退出，不会干扰原生 GNOME。

## 功能特性

- 支持桌面画面采集（PipeWire）
- 支持鼠标移动（绝对/相对坐标）、点击、滚轮及键盘输入转发
- 支持多显示器独立显示与主控端自由切换屏幕
- 纯 C 实现，内存占用低，提供 `systemd` 服务集成
- 提供 Arch Linux (`pacman`) 与 Debian / Ubuntu (`.deb`) 打包脚本

## 构建依赖

- `gcc`
- `pkg-config`
- `glib-2.0` / `gio-2.0`
- `wayland-client` 与 `wayland-scanner`

手动编译：

```bash
make
```

## 打包与安装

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

## 使用方法

安装完成后，启用用户级桥接服务并重启 `uuyc.service`：

```bash
systemctl --user enable --now uuyc-wayland-bridge.service
sudo systemctl restart uuyc.service
```

1. 启动后系统会弹出 XDG Desktop Portal（如 KDE）的屏幕共享与远程控制授权框。
2. 如需在主控端独立切换多个显示器，请在授权框中**分别勾选各个显示器**后点击授权。
3. 之后即可通过 UU 远程主控端正常连接、控制并切换屏幕。

## 注意事项

- **手机 / iPad 软键盘与中文输入映射**：`uuyc_server` 在移动端软键盘输入字符时会默认模拟 GNOME/IBus 专用的 `Ctrl+Shift+U <十六进制码点> Enter` 序列（例如按 `1` 会发 `Ctrl+Shift+U` + `3` `1` + `Enter`），在 KDE/Qt 锁屏界面或非 IBus 环境下会导致多打数字并误触发回车。`mutter-wayland-bridge` 现已内置自动识别与解码：
  - 将 `Ctrl+Shift+U <hex> Enter` 与 `NotifyKeyboardKeysym` 中的 ASCII 字符、大写字母、Shift 符号（如 `!@#$%`）及功能键直接转换为标准 Linux `evdev` 键码 + 真实 `KEY_LEFTSHIFT` 按键（锁屏密码框同样生效）。
  - 将中文及非 ASCII Unicode 字符通过剪贴板（KDE Klipper D-Bus，非 KDE 环境回退 `wl-copy` / Portal keysym）批量粘贴上屏并自动恢复原文本剪贴板。
  - 可通过环境变量微调或排错：
    - `UUYC_INPUT_DEBUG=1`：在 `journalctl --user -u uuyc-wayland-bridge.service -f` 中打印收到的所有键盘 `keycode` / `keysym` 与解码过程。
    - `UUYC_CTRL_SHIFT_U=1|0`（默认 `1`）：是否启用 `Ctrl+Shift+U <hex> Enter` 解码。
    - `UUYC_INVERT_SCROLL=1|0`（默认 `1`）：修正 Mutter 与 `xdg-desktop-portal-kde` 之间滚轮方向相反的问题；如在非 KDE 合成器上方向相反可设为 `0`。
    - `UUYC_KEYSYM_MODE=evdev|portal`（默认 `evdev`）：设为 `portal` 可退回原始直接透传行为。
    - `UUYC_UNICODE_MODE=clipboard|portal`（默认 `clipboard`）：控制中文/Unicode 字符提交方式。
    - `UUYC_UNICODE_PASTE=ctrl_v|ctrl_shift_v|shift_insert`（默认 `ctrl_v`）：设置剪贴板粘贴快捷键（如主要在终端输入中文可改为 `ctrl_shift_v`）。
- `libuuyc_dbus_fix.so` 中的 `geteuid` 偏移适配于 `uuyc` `4.48.7.27441`。若后续 `uuyc` 升级导致被控失效，可在 `uuyc.service` 环境中添加 `UUYC_DBUS_FIX_DEBUG=1`，查看 `/tmp/uuyc_dbus_fix.log` 进行排查。
- 若之前手动在 `/run/systemd/system/uuyc.service.d/` 或 `/etc/systemd/system/uuyc.service.d/` 添加过临时 `override.conf`，安装正式包前请先清理，以免覆盖包内提供的 `/usr/lib/systemd/system/uuyc.service.d/10-wayland-bridge.conf`。

## 开源协议

本项目基于 [MIT License](LICENSE) 开源。
