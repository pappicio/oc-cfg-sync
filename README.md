# OpenCreator Config Sync (oc-cfg-sync)

OpenCreator plugin for the **Creator 5** that keeps the Klipper config of the **SBC** (tunneled mode) aligned with the SoC config of [opencreator-fs](https://github.com/FlashForge-C5-Modding-Group/opencreator-fs) (`fs/usr/data/config`), file by file and **section by section / macro by macro**, like a small Beyond Compare.

Nothing is written to the SBC without your confirmation, and every write is backed up first.

## Install

On the Creator 5 (SSH):

```
oc-plugin install https://github.com/pappicio/oc-cfg-sync.git
```

Then open `http://<printer>:8791/`.

Needs Entware `curl` (HTTPS to GitHub): the installer adds it with `opkg` if missing.

## How it works

- **Check diff** downloads the SoC `.cfg` files from GitHub into `/tmp/oc-cfg-sync/soc` (one GitHub API call for the file list, then `raw.githubusercontent.com`), and the SBC `.cfg` files through Moonraker (`/server/files`, root `config`) into `/tmp/oc-cfg-sync/sbc`.
- The page compares them. Files: only on SoC → **Add**, only on SBC → **Delete** (or keep), on both → section list.
- Sections (`[section]`, `[gcode_macro X]`, `[include ...]`, same name on both sides):

| | status | actions |
|---|---|---|
| 🟢 | identical | - |
| 🟢🔵 | tunnel equivalent (e.g. `creator5_beeper` ↔ `creator5_remote_beeper`) | View |
| 🔵 | differs only by the tunnel rules (paths, `ttyS*` → `ttyGS*`) | Compare, Replace |
| 🟣 | differs only in comments (checkbox in the header) | Compare, Replace |
| 🟡 | only on SoC | Add |
| ⚪ | only on SBC | Delete |
| ◯ | SoC-only / SBC-only by rules | Add / Delete with a warning |
| 🔴 | different | Compare, Replace |

- **Compare** (or double-click a section/macro): SoC on the left (tunnel rules applied), SBC on the right, lines aligned like Beyond Compare. Select lines with click, drag, Ctrl+click or Shift+click, right-click on the SoC side: **Copy to SBC** (only that direction; on the SBC side right-click deletes or inserts lines). Double-click a line to edit it (Enter = new line, Esc = done, paste of several lines works); Undo, Realign, then **Apply to SBC copy**.
- ⚠ warnings when what you copy contains SoC-only things (`/usr/data`, `/opt/bin`, `/dev/ttyS*`, `cmd_pwm`, ...) or when you delete SBC-only things (`creator5_remote_beeper`, `temperature_sensor host_pi`, ...).
- All edits go to a working copy; **Save to SBC** shows the full change and writes the file through Moonraker. The `SAVE_CONFIG` block of the SBC is never touched.
- **Backups**: before every write or delete the SBC file is copied to `config/oc-cfg-sync-backup/<date>/<file>.bak` on the SBC; the Backups button shows them, with View and Restore.
- **Restart Klipper** is separate and refused while printing.

The daemon (`src/oc_cfg_sync.c`, static C) only moves files; parsing, rules and diffs run in the browser, so it uses almost no RAM on the printer.

## Rules

`rules.json` (plugin folder) holds the SoC → SBC mapping and `ignore_files` (default: `grumpyscreen.cfg`, `plugins/**` oc-plugin links, Klipper's `printer-*.cfg` autosave backups, `*variables.cfg`; hidden folders like `.opencreator-updater/` are always skipped): paths, MCU serial ports, section pairs, SoC-only / SBC-only sections and files, warning patterns. To customize it, copy it to the plugin data folder (`/usr/data/opencreator/plugins/.data/oc-cfg-sync/rules.json`): that copy wins and survives updates.

## Settings

Settings button: text size (this browser), files/folders to ignore (one pattern per line, `*` any name, `**` any folders; hidden `.folders` like `.opencreator-updater/` are always ignored), SoC repository, branch, folder, SBC Moonraker URL (default: the tunnel's, `OC_MOONRAKER_URL` from oc-plugin; set it if the printer is not tunneled), Moonraker API key if required. Saved in the plugin data folder.

## Build

```
make CROSS_COMPILE=/path/to/mips-xburst2-linux-gnu-
```

produces `bin/oc-cfg-sync` (static, MIPS32r2 / nan2008). Commit it: `install.sh` refuses to install without it.

## License

GPL-3.0
