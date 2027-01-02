# OpenCreator Config Sync (oc-cfg-sync)

A web tool for the **Flashforge Creator 5 / 5 Pro** running OpenCreator that keeps the Klipper configuration of the **SBC** (Raspberry Pi, Radxa, Orange Pi... used in **tunneled mode**) aligned with the official **SoC configuration** published in [opencreator-fs](https://github.com/FlashForge-C5-Modding-Group/opencreator-fs) (`fs/usr/data/config`).

> **Disclaimer**
>
> This plugin is provided "as is", without warranty of any kind, express or implied. Whoever installs or uses it does so entirely at
> their own risk and under their own full responsibility. To the maximum extent permitted by law, the author accepts no
> liability of any kind for any damage, loss or injury, direct or indirect, to the printer, to prints, to property, to data or
> to people, arising from installing it, using it or not being able to use it. By installing it you accept these terms.

Native C daemon: **~740 kB RAM** on the printer.

Think of it as a small **Beyond Compare for Klipper configs**:

- it compares the two configurations **file by file** and **section by section / macro by macro** (`[stepper_x]`, `[gcode_macro START_PRINT]`, `[include ...]`, ...);
- it knows the **differences that the tunnel needs** (paths, MCU serial ports, the remote beeper, ...) and does not report them as real differences;
- it lets you copy **single lines, groups of lines, whole sections or whole files** from the SoC version to the SBC, edit any line by hand, and **always asks for confirmation** before writing;
- every write is **backed up first**, and backups can be viewed and restored from the page.

It also compares **the printer and the SBC with each other**, in both directions, calibrations included: see [The two sides](#the-two-sides).

In the rest of this manual the left side is called SoC and the right side SBC, as when the repository is compared with a tunneled
printer. With other sides the page shows their names.

---

## Contents

- [Requirements](#requirements)
- [Installation](#installation)
- [Opening the page](#opening-the-page)
- [The two sides](#the-two-sides)
- [Backups and .conflict files](#backups-and-conflict-files)
- [Quick start](#quick-start)
- [The page](#the-page)
  - [Header](#header)
  - [File list](#file-list)
  - [Section list](#section-list)
  - [Statuses](#statuses)
  - [Section actions](#section-actions)
- [Compare view (line by line)](#compare-view-line-by-line)
  - [Selecting lines](#selecting-lines)
  - [Right-click menu](#right-click-menu)
  - [Editing a line](#editing-a-line)
  - [Toolbar](#toolbar)
- [Your own settings: my-printer.cfg](#your-own-settings-my-printercfg)
- [Editing SBC files](#editing-sbc-files)
- [Saving to the SBC](#saving-to-the-sbc)
- [Warnings](#warnings)
- [Backups and restore](#backups-and-restore)
- [Config check and safe restart](#config-check-and-safe-restart)
- [Settings](#settings)
- [Read-only: different on purpose](#read-only-different-on-purpose)
- [Rules (rules.json)](#rules-rulesjson)
- [Ignored files](#ignored-files)
- [How it works](#how-it-works)
- [Files and folders used](#files-and-folders-used)
- [HTTP API](#http-api)
- [Security notes](#security-notes)
- [Building](#building)
- [Tests](#tests)
- [Troubleshooting](#troubleshooting)
- [Uninstall](#uninstall)
- [License](#license)

---

## Printer or SBC?

There is a version for the SBC too, [oc-tunneled-cfg-sync](https://github.com/pappicio/oc-tunneled-cfg-sync): same page, same
source (opencreator-fs), same backups. One is enough: if an SBC is found the installer asks **here or on the SBC**, and it stops if
the other one is already installed. Its settings are copied first if there are none here (not the API key, nor a customized
`rules.json`).

## Requirements

- Creator 5 / 5 Pro with OpenCreator and the OpenCreator plugin manager (`oc-plugin`).
- **Entware** (`/opt/bin/opkg`): the installer adds `curl` and `ca-bundle` if they are missing. Entware `curl` is used for HTTPS to GitHub (the system `curl` of the printer has no SSL).
- Internet access from the printer (GitHub) for **Check diff**.
- An SBC running Klipper + Moonraker (tunneled mode). In tunneled mode the plugin finds the SBC's Moonraker by itself; otherwise set its URL in [Settings](#settings).

The plugin runs **on the Creator**, also when the Creator is in tunneled mode (Klipper and Moonraker stopped on the printer). It does not install anything of its own on the SBC: it only reads and writes config files through the SBC's Moonraker.

---

## Installation

On the Creator (SSH):

```
oc-plugin install https://github.com/pappicio/oc-cfg-sync.git
```

The installer:

1. refuses to install anywhere but a Creator (`/usr/data/opencreator` must exist);
2. checks that the compiled daemon `bin/oc-cfg-sync` is present and runs;
3. installs Entware `curl` + `ca-bundle` if missing;
4. checks that GitHub is reachable over HTTPS (a warning only);
5. prints the page address.

The daemon is an oc-plugin **startup item** (type `service`): oc-plugin starts it at boot and restarts it if it stops. No init scripts or other services are added.

Update: `oc-plugin update oc-cfg-sync`. Remove: `oc-plugin remove oc-cfg-sync`.

---

## Opening the page

```
http://<printer-ip>:8791/
http://<printer IP>:8791/
```

The manifest has `"open_link": "http://<printer IP>:8791"`, so dashboards that read it (for example the api-server dashboard) show a button that opens the page.

The header shows the version of the daemon.

---

## The two sides

Two menus at the top choose what is compared. The **left** side is read, the **right** side is written.

| Left | Right | How |
|---|---|---|
| **Repo** (opencreator-fs on GitHub) | **SBC** | with the tunnel rules: paths, serial ports, beeper |
| **Repo** | **SoC** (the printer) | 1:1 |
| **SoC** | **SBC** | with the tunnel rules |
| **SBC** | **SoC** | with the same rules, read backwards |

The page starts from Repo to the machine that runs Klipper now, and the choice stays until the tab is closed. The repository is only
read. A line whose path has no equivalent on the other machine is marked, and never copied.

- **Invert** swaps the two sides. The file that is open stays open.
- **Copy file to ... &rarr;** copies a whole file, except what is different on purpose. It asks before deleting what is only on the right
  and before copying calibrations.
- **&larr; Copy file to ...** does the same the other way: it inverts the sides, then copies that file.

**Calibrations.** Between SoC and SBC, `printer.cfg` also shows the `SAVE_CONFIG` block, one row for each section (`[extruder]`,
`[probe]`, `[bed_mesh default]`...), and each one can be copied. **Compare Calibrations**, after Check diff, goes
straight there. Those of the repository are not of your printer: they are never copied.
After saving calibrations on the machine that runs Klipper, restart Klipper at once: it still has the old values in memory, and a
`SAVE_CONFIG` before the restart writes them back.

**The machine that is not running Klipper** can be compared and written too. This printer is read and written directly in its folder
(`/usr/data/opencreator/klipper/config/`), so its Moonraker may be off. The SBC is reached through its Moonraker, which must be on.
What is written on the machine that is not in use is read when the printer goes to that mode.

A write is refused while the machine that runs Klipper is printing, and when a file has changed since the last **Check diff**.

## Backups and .conflict files

**Backups** shows what is on the machine of the right side. When Klipper restarts and works, the page offers to open it.

| What | Deleted with |
|---|---|
| backups made by this plugin | one date at a time, or all of them |
| `*.conflict`: an update that OpenCreator could not merge with your changes | one button; your files stay as they are, without that update |
| `*.mine`, `*.before-save-fix`: your own version of a file, kept by the OpenCreator updater | another button: check first that you do not need them |

Nothing is deleted by itself, and every button asks first. What is deleted cannot be recovered.

## Quick start

1. Open the page and press **Check diff**.
2. Pick a file on the left: files with a red dot have real differences.
3. In the section list, **double-click** a red section (or press **Compare**).
4. Select the SoC lines you want (click, drag, Ctrl+click, Shift+click), **right-click → Copy to SBC**.
5. Press **Apply to SBC copy...**, confirm.
6. Press **Save to SBC...**, check the change list, confirm.
7. When you are done with all files, press **Restart Klipper**.

Nothing is written to the SBC before step 6.

---

## The page

### Header

| Control | What it does |
|---|---|
| **Left / right menus, Invert** | What is compared, see [The two sides](#the-two-sides). |
| **Compare Calibrations** | Between SoC and SBC only: opens `printer.cfg` at its calibrations. |
| **Check diff** | Downloads the two sides, then compares everything. If some files have unsaved changes, it asks before discarding them. |
| **comments don't count as differences** | When ticked, a section that differs only in comments (lines starting with `#` or `;`, and inline comments) is shown as *differs only in comments* instead of *different*. |
| Source / target | `SoC: owner/repo@branch/folder → SBC: Moonraker URL` |
| **Backups** | The backups and the `.conflict` files of the right side: View, Restore, Delete. |
| **Check config** | Checks the SBC configuration as Klipper reads it, see [Config check](#config-check-and-safe-restart). |
| **Restart Klipper** | Config check first, then restart, then follows Klipper's state; on error shows where and why, and can restore this session's changes. |
| **Settings** | Text size, ignore list, repository, Moonraker URL, API key. |

### File list

Every `.cfg` file found on either side (minus the [ignored files](#ignored-files)), with a coloured dot and a short summary, for example `2 different, 3 to add, 1 tunnel rules`.

| Case | What you can do |
|---|---|
| File on **both** sides | Open it: section list. |
| File **only on the SoC** | **Add to SBC...**: shows the whole file with the tunnel rules already applied and any [warnings](#warnings), then writes it. A file in `soc_only_files` is marked *SoC-only file (rules)* and the confirmation is red. |
| File **only on the SBC** | **Edit**, or **Delete from SBC...**: after a warning it first removes every `[include ...]` that names the file, in any SBC config (paths are resolved relative to the including file, e.g. `[include ../extra/x.cfg]` in a subfolder), then deletes the file, all with backups. Otherwise Klipper would stop with "include file does not exist". Wildcard includes (`[include KAMP_LiTE/*.cfg]`) are left alone: Klipper accepts a wildcard that matches nothing. |

A dot after the name means the file has changes not yet saved to the SBC.

### Section list

For a file present on both sides, every section and macro is listed once, in SoC order. Sections found only on the SBC are placed right after the SBC section that precedes them. Extra rows:

- **(top of file)**: lines before the first section, when they differ;
- **SAVE_CONFIG block**: the SBC's calibration block (`#*# <--- SAVE_CONFIG --->` to the end of the file). With the repository on the left it is shown for information and never changed; between SoC and SBC it is compared section by section.

Comment lines directly above a section header (after a blank line) belong to that section and move with it.

**Double-click** a row (or press **Compare**) to open the [compare view](#compare-view-line-by-line) under it. Double-click again, or **Close**, to close it.

### Statuses

| Dot | Status | Meaning |
|---|---|---|
| 🟢 | identical | Same content (spaces at line ends and blank lines don't count). |
| 🟢 with blue ring | tunnel equivalent | A pair of sections that do the same job on the two sides, from `section_pairs` in the rules. Example: SoC `[creator5_beeper]` ↔ SBC `[creator5_remote_beeper]`. Nothing to do. |
| 🔵 | differs only by tunnel rules | Once the [rules](#rules-rulesjson) are applied to the SoC version (paths, MCU serial ports) it is identical to the SBC. Usually nothing to do. |
| 🟣 | differs only in comments | Only with the header checkbox ticked. |
| 🟡 | only on SoC | Missing on the SBC: probably new in opencreator-fs. |
| ◯ | SoC-only (rules) | Missing on the SBC on purpose (`soc_only_sections`), e.g. `[danger_options]`, `[c5_mcu_flash]`. |
| ⚪ | only on SBC | Present only on the SBC: yours, or removed from opencreator-fs. |
| ◯ | SBC-only (rules) | Needed by the tunnel (`sbc_only_sections`), e.g. `[temperature_sensor host_pi]`. |
| 🔴 | different | Real differences. |
| light blue | read-only | Different on purpose, listed in Settings: see [Read-only](#read-only-different-on-purpose). |

A ⚠ with a number next to a section name means the SoC version contains things that do not belong on the SBC (see [Warnings](#warnings)); hover it for the list.

### Section actions

All of these change only the **working copy** of the file. **Save to SBC...** writes it.

| Button | On | What it does |
|---|---|---|
| **Compare** | any section | Opens the line-by-line compare view (same as double-click). |
| **Replace** | 🔵 🟣 🔴 | Replaces the SBC section with the SoC one, tunnel rules applied. Shows both versions and the warnings before confirming. |
| **Add** | 🟡 ◯ | Adds the SoC section to the SBC file, tunnel rules applied, right after the closest previous SoC section that exists on the SBC (so the order follows the SoC file). |
| **Delete** | ⚪ ◯ | Removes the section from the SBC file. Sections listed in `sbc_only_sections` get a red warning. |
| **View** | tunnel equivalent | Shows the two sections side by side. |
| **Revert** | file | Drops every unsaved change of the file. |

---

## Compare view (line by line)

Double-click a section (or press **Compare**): two aligned panes open under it.

- **Left: SoC**, with the tunnel rules already applied (paths converted, MCU serial ports replaced). You can edit it as a scratch pad, but it is **never saved** anywhere.
- **Right: SBC**: the result that will go into the SBC file.

Lines are aligned like in Beyond Compare: equal lines face each other, a changed line faces its counterpart, a line that exists on one side only faces a hatched gap.

| Colour | Meaning |
|---|---|
| none | Same line on both sides. |
| red (left) / green (right) | Changed line. |
| yellow (left) + gap (right) | Line only on the SoC. |
| blue (right) + gap (left) | Line only on the SBC. |

Long lines wrap; line numbers are counted separately for each side.

### Selecting lines

Selection never starts editing:

| Mouse | Selection |
|---|---|
| **Click** a line (text or number) | That line only. |
| **Click and drag** across lines | Every line between start and end. Dragging selects whole lines, not text. |
| **Ctrl+click** (Cmd on Mac) | Adds or removes one line. |
| **Shift+click** | Range from the last clicked line. |

A selection belongs to one side: selecting on the right clears the left one and vice versa. Gaps can be selected too: copying a gap from the SoC removes the SBC line facing it, exactly like Beyond Compare.

### Right-click menu

Right-click a line (if it isn't selected, it becomes the selection). `Esc` or a click elsewhere closes the menu.

On the **SoC side**:

| Item | What it does |
|---|---|
| **Copy to SBC → (n lines)** | Every selected SoC line replaces the SBC line facing it (or fills the gap). A selected SoC gap removes the SBC line facing it. |
| **Copy whole section to SBC →** | The whole SBC side becomes the SoC side. |

On the **SBC side** (nothing can go to the SoC):

| Item | What it does |
|---|---|
| **Delete on SBC (n lines)** | Removes the selected SBC lines. |
| **Insert empty line below** | Adds an empty SBC line under the last selected one and starts editing it. |

### Editing a line

**Double-click** a line to edit it: the cursor goes where you clicked and the line gets a dark background. Only one line is edited at a time.

| Key | While editing |
|---|---|
| typing | Changes the line. |
| **Enter** | Splits the line at the cursor: a new line is created under it and the editing moves there. |
| **Backspace** at the start of a line | Joins it with the previous line of the same side (an empty line is removed). |
| **↑ / ↓** | Moves the editing to the previous / next line of the same side. |
| **Paste** | One line: inserted at the cursor. Several lines: they become separate lines. Always plain text. |
| **Esc** | Stops editing (a click elsewhere does the same). |

Home / End follow the wrapped line on screen, like any editor with word wrap; Ctrl+Home / Ctrl+End go to the start / end of the whole line.

### Toolbar

| Button | What it does |
|---|---|
| **Undo** | Takes back the last copy, delete, insert, line split/join, paste or typing session (up to 100 steps). |
| **Realign** | Re-runs the line alignment on the current content of both sides (useful after many manual edits). |
| **All SoC → SBC** | Copies every line (same as *Copy whole section*). |
| **Close** | Closes the view without applying anything. |
| **Apply to SBC copy...** | Shows the resulting SBC section with any warnings and, after confirmation, puts it into the working copy of the file. If the SBC side is left empty, the section is removed (red confirmation). The `[section]` header line must stay. |

---

## Your own settings: my-printer.cfg

As the [OpenCreator guide](https://opencreatorcfw.github.io/cfw/configs-guide/overrides/) explains, the clean way to change settings is a file of your own, `my-printer.cfg`, included at the end of `printer.cfg`: Klipper merges sections with the same name and the value read last wins, so the shipped files stay untouched and **OC updates never create `.conflict` files** for your changes. Editing the shipped files works too (that's what *Apply to SBC copy* does), but an update that touches the same lines writes a `.conflict` file beside it.

oc-cfg-sync helps with both:

- **Add**: if `my-printer.cfg` is missing on the SBC, a **+ Add my-printer.cfg** button sits at the top of the file list. It shows exactly what changes and, after confirmation (with backups), creates the file with a short header and adds the include to `printer.cfg` just above the `SAVE_CONFIG` block, right below `[include plugins/*.cfg]`:

  ```
  [include plugins/*.cfg]
  [include my-printer.cfg]

  #*# <---------------------- SAVE_CONFIG ---------------------->
  ```

  If `[include plugins/*.cfg]` is missing it is added too (oc-plugin links its plugins there; with no plugin installed the wildcard simply matches nothing, which Klipper accepts).
- **Automatic include**: if `my-printer.cfg` already exists but `printer.cfg` does not include it, **Check diff adds the include by itself** (and `[include plugins/*.cfg]` if missing), with a backup, and tells you what it added. Without the include Klipper would ignore the file.
- **Save to my-printer.cfg...** in the compare view: prepare the section on the SBC side as you want it (copy lines from the SoC, edit), then press it instead of *Apply*. The section is written to `my-printer.cfg` (replacing the same section there, or added at the end) and **the shipped file is not changed**. The dialog shows exactly what is written:
  - **only the options that differ** from the current shipped version (recommended, as in the guide: only the options you list change). Untick to write the whole section;
  - a macro is always written whole (its `gcode` is a single option, and a macro defined again replaces the shipped one);
  - **calibration values**: `SAVE_CONFIG` refuses to save an option that comes from an included file. If the section has options that `SAVE_CONFIG` already stores in `printer.cfg` (e.g. `[extruder]` `pid_kp`, `[probe]` `z_offset`), they are listed and left out by default.
- `my-printer.cfg` is always first in the file list, marked *your override file* (*not included!* if the include is missing). In `printer.cfg`, `[include my-printer.cfg]` and `[include plugins/*.cfg]` are shown as *SBC-only (rules)*.
- The file name can be changed in [Settings](#settings).

Remember that an override can only change options: it cannot remove a section or an option. To turn something off, comment it out where it is.

---

## Editing SBC files

Every SBC file can be edited directly:

- **Edit** (files only on the SBC, like `my-printer.cfg`) or **Edit SBC file** (files on both sides) opens the file in a single-pane editor that works exactly like the SBC side of the compare view: click / drag / Ctrl / Shift to select lines, right-click to delete lines or insert an empty line, double-click to edit a line, Enter for a new line below, Backspace to join, paste of several lines, Esc to stop, Undo.
- The `SAVE_CONFIG` block is not shown in the editor and is kept as it is.
- **Save to SBC...** shows the changes, makes a backup and writes the file. **Close** asks before dropping unsaved editor changes.

---

## Saving to the SBC

**Save to SBC...** (top right of a file, enabled when the file has unsaved changes) opens a summary of every change in the file (`-` line now on the SBC, `+` new line, a few lines of context) plus the [warnings](#warnings) about the new lines. On **Save to SBC**:

1. the file is read again; if it has changed since the last Check diff nothing is written, otherwise it is copied to the [backup folder](#backups-and-restore);
2. the new file is written;
3. the page shows the backup name.

Klipper is **not** restarted: use **Restart Klipper** when all files are done.

---

### Path pairs (tunneled)

**Settings → Creator path = SBC path** lists the pairs used to rewrite Creator paths for the SBC, one
`creator=sbc` per line. Defaults (from `rules.json`): klippy-env, klipper, moonraker, moonraker-env,
moonraker-timelapse, the OpenCreator Moonraker scripts, config, gcodes. Add your own pairs there, with any text. The last one is ` SOC= Tunneled`, for the macros that write the mode in their messages: the
space in front counts, so `PRINT_SOC` is left alone; **Restore
defaults** goes back to the rules. A line that still holds `/usr/data` or `/usr/prog` after the pairs has no SBC
equivalent: it is not copied (struck through on the SoC side, commented out when a whole section or file is
added): set it by hand on the SBC side.

In the `command:` of `oc_shaper_graph` the page also adds `--klippy $HOME/klipper/klippy`: without it
`shaper_graph.py` looks for Klipper in the Creator's own path.

### Save all

While files have unsaved changes the header shows **Save all (N)**: it saves them one after the other, each with
its own list of changes to confirm. The *Unsaved changes* prompt of **Check diff** offers **Save all first** too.

### Files of plugins

Files in `plugins/` are links to the plugins' own files (made by oc-plugin): they are ignored in the list, but the
config check still reads them, because Klipper does. **Edit** on a problem opens such a file to show it, but
Moonraker does not allow saving it (HTTP 403): fix it in the plugin.

## Warnings

Before every copy, add, replace or save the page scans the lines that would go to the SBC for SoC-specific content that the rules could not convert (`soc_patterns`), for example:

- `/usr/data/...` paths, `/usr/prog/...`, Entware `/opt/bin/...`;
- `/dev/ttyS*` serial ports (the SBC uses `/dev/ttyGS*`);
- `cmd_pwm` (the SoC buzzer binary);
- SoC Python paths in `gcode_shell_command`.

Each hit shows the line number, the reason and the line. With warnings the confirm button turns red: you can still go on, the decision is yours.

Deleting a section listed in `sbc_only_sections` (tunnel beeper, host temperature sensor, ...) and adding a SoC-only section or file give a warning too.

Comment lines are not scanned.

---

## Backups and restore

Before every save, delete or restore, the SBC file is copied **on the SBC** to:

```
~/printer_data/config/oc-cfg-sync-backup/<YYYYmmdd-HHMMSS>/<path>.bak
```

The `.bak` extension keeps Klipper from ever including them. The folder is visible in Mainsail/Fluidd too.

**Backups** lists them by date. For each file:

- **View** shows the backup;
- **Restore...** shows what would change against the current SBC file and, after confirmation, puts the backup back (the current file is backed up first, so a restore can be undone too).

Nothing is deleted by itself: see [Backups and .conflict files](#backups-and-conflict-files).

---

## Config check and safe restart

oc-cfg-sync checks the SBC configuration **the way Klipper reads it**: it starts from `printer.cfg`, follows every `[include ...]` (relative paths and wildcards, also into ignored files such as the oc-plugin links in `plugins/`), merges sections with the same name, and reports what would stop Klipper or looks wrong. It checks the files **saved on the SBC** (unsaved changes in the page are listed apart).

It runs after every **Check diff**, with **Check config** in the header, and before every **Restart Klipper**.

**Errors** (Klipper would stop at startup):

| Check | Example |
|---|---|
| Include of a file that does not exist | `[include missing/nope.cfg]` |
| Include loop | A includes B, B includes A |
| Malformed or empty section header | `[bad header`, `[]` |
| Option outside any section | an option above the first `[section]` |
| Line that is not an option | `this is not an option` (not commented) |
| Indented line without an option above | a gcode line under a section with no `gcode:` |
| Option or macro name with spaces | `[gcode_macro MY MACRO]` |
| Macro / `delayed_gcode` without `gcode`, `gcode_shell_command` without `command` | checked on the merged config, so a `gcode:` in another file counts |
| Template errors in `gcode` and `*_gcode` options | `{% if %}` never closed, `{% endfor %}` without `{% for %}`, unbalanced `{ }` |
| Macro variable that is not a Python literal | `variable_mode: fast` (must be `'fast'`) |
| `rename_existing` clashes | two macros renaming to the same command, or to the name of an existing macro |
| Text inside the SAVE_CONFIG block without `#*#` | |

**Warnings**: an option set twice in the same section (the last wins), an option that `SAVE_CONFIG` also stores (SAVE_CONFIG would refuse to save it), a SAVE_CONFIG block outside `printer.cfg`.

**Notes**: a section defined in several files (which file wins), files not included anywhere (Klipper ignores them), includes that cannot be checked (absolute paths, outside the config folder), non-ASCII characters in config lines.

Where problems are shown:

- **File list**: a red **Config check** entry at the top with the totals; files with errors turn red with `✖ n error(s)` / `⚠ n warning(s)`.
- **Config check view** (click the entry or **Check config**): every item grouped by file, with line, section, message, a suggestion and **Go**, which opens the file in the editor with the line selected (files outside the list, like plugin links, are shown around the line).
- **Inside a file**: the same items in a panel at the top.

### Restart Klipper

1. Refused while the printer is printing or paused.
2. The config check runs; the dialog lists errors and warnings (with **Go**) and files with unsaved changes. With errors the button becomes **Restart anyway** (red); **Show problems** opens the full list.
3. After the restart the page follows Klipper's state through Moonraker (up to 2 minutes):
   - **ready**: confirmed;
   - **error / shutdown**: the dialog shows Klipper's own message, **where** it is (file, line, section, found from the message and the config check) and a **suggestion** (missing option, unknown section or option, missing include, template error, unknown MCU in a pin, pin used twice, command registered twice, `rename_existing` target missing, MCU not reachable, parsing error...).
4. **Restore and restart** (offered when files were changed since the last good restart): puts back the version of every file from before this session (from the backups; files created in the session are removed, deleted files come back), re-reads everything and restarts Klipper again.

---

## Settings

| Setting | Default | Notes |
|---|---|---|
| **Override file** | `my-printer.cfg` | Your own settings file on the SBC, see [my-printer.cfg](#your-own-settings-my-printercfg). |
| **Text size** | +2 | -2 to +10 points over the base size. Applied at once, kept in this browser (Cancel restores the old size). |
| **Files / folders to ignore** | from `rules.json` | One pattern per line, see [Ignored files](#ignored-files). **Restore defaults** puts back the list from `rules.json`. Applied at once. |
| **SoC repository** | `FlashForge-C5-Modding-Group/opencreator-fs` | `owner/repo` on GitHub, e.g. your fork. |
| **Branch / tag** | `main` | |
| **Config folder in the repository** | `fs/usr/data/config` | |
| **SBC Moonraker URL** | empty = the tunnel's | Empty uses `OC_MOONRAKER_URL` given by oc-plugin (the SBC's Moonraker on a tunneled printer, see `oc-plugin moonraker --find`). Set it (e.g. `http://192.168.1.197:7125`) if the Creator is not tunneled, otherwise the page would compare the Creator with itself. |
| **Moonraker API key** | empty | Only if the SBC's Moonraker requires one (HTTP 401). It is never shown back (`********`). |

Settings (except text size) are stored on the printer in `/usr/data/opencreator/plugins/.data/oc-cfg-sync/settings.conf`, kept across updates. Values cannot contain spaces or quotes. Repository, branch, folder and Moonraker changes are used by the next **Check diff**.

---

## Read-only: different on purpose

Some macros must differ between SoC and SBC: `[gcode_macro _OC_FIRST_SETUP]`, for example, tells the owner of a tunneled printer to
calibrate what the SoC reads from FlashForge's files. **Settings > Read-only** lists them, one per line:

| Line | What it covers |
|---|---|
| `[gcode_macro NAME]`, `[section]` | the whole macro or section, in any file |
| any other text, as in the compare view | that line only, e.g. `pin: PA1` |

`*` is anything, upper and lower case are the same. They get a light blue dot and do not count as differences. **View** shows the two sides,
without copying or editing; in a section with a read-only line that line is skipped and the rest works as usual, without **Replace**.
Only in tunneled mode. An empty list turns it off; **Restore defaults** puts back the one of `rules.json` (`read_only`).

---

## Rules (rules.json)

`rules.json` in the plugin folder describes how the SoC config maps to the tunneled SBC. To customize it, copy it to `/usr/data/opencreator/plugins/.data/oc-cfg-sync/rules.json`: that copy wins and survives updates.

| Key | Meaning |
|---|---|
| `path_map` | `[from, to]` pairs applied to the SoC text (longest first). Default: `/usr/data/opencreator/klipper/config` → `~/printer_data/config`, `/usr/data/firmwareRes/config` → `~/printer_data/config/firmwareRes`, `/usr/data/gcodes` → `~/printer_data/gcodes`, `/usr/data/power_loss_recovery.json` → `~/printer_data/power_loss_recovery.json`. |
| `serial_map` | Section → `serial:` value on the SBC. Default: `[mcu]` → `/dev/ttyGS0`, `[mcu eheaterboard]` → `/dev/ttyGS1`, `[mcu eboard]` → `/dev/ttyGS2`, `[mcu levelboard]` → `/dev/ttyGS3`. |
| `section_pairs` | SoC section → SBC section that replaces it (*tunnel equivalent*). Default: `creator5_beeper` → `creator5_remote_beeper`. |
| `soc_only_sections` | Sections that normally stay off the SBC: `creator5_beeper`, `danger_options`, `c5_mcu_flash`. |
| `sbc_only_sections` | Sections the tunnel needs: `creator5_remote_beeper`, `temperature_sensor host_pi`, `include plugins/*.cfg` (the override include is added automatically). |
| `read_only` | Default [read-only](#read-only-different-on-purpose) list: `[gcode_macro _OC_FIRST_SETUP]`. |
| `ignore_files` | Default ignore list (see below). |
| `soc_only_files` | Files that normally stay off the SBC: `ace/*`, `grumpyscreen.cfg`, `printer.dryer.cfg`. |
| `soc_patterns` | `{"re": regex, "msg": text}` warnings for content going to the SBC. |
| `sbc_patterns` | The same for SBC-specific content. |

Section names are compared in lower case with single spaces, as Klipper does (`[gcode_macro START_PRINT]` = `[gcode_macro start_print]`).

---

## Ignored files

Ignored files are left out of the list, the compare and every action.

- **Always ignored**: anything inside a hidden folder or named with a leading dot (`.opencreator-updater/`, `.theme/`, `.fluidd-theme/`, ...). The daemon does not even download them.
- **Default list** (`ignore_files`, editable in Settings):

| Pattern | Why |
|---|---|
| `grumpyscreen.cfg` | Screen config of the printer, not used by Klipper. |
| `plugins/**` | Links made by oc-plugin on the SBC. |
| `printer-*.cfg` | Klipper's automatic `SAVE_CONFIG` backups (`printer-20261216_120000.cfg`). |
| `*variables.cfg` | `save_variables` data files. |
| `backup/**`, `backups/**` | Backup folders made by other tools. |

Pattern syntax: `*` any name (one folder level), `**` any number of folders, `?` one character. Examples: `ace/*`, `printer.dryer.cfg`, `KAMP_LiTE/**`. Only `.cfg` files are ever compared (`moonraker.conf` and similar are not).

---

## How it works

```
 browser  ───────── HTTP :8791 ─────────  oc-cfg-sync (C, on the Creator)
 (index.html: parse, rules,                   │  /opt/bin/curl
  compare, merge, confirm)                    ├── GitHub API + raw.githubusercontent.com → /tmp/oc-cfg-sync/repo
                                              ├── config folder of this printer ⇄ /tmp/oc-cfg-sync/soc
                                              └── SBC Moonraker /server/files (root=config) ⇄ /tmp/oc-cfg-sync/sbc
```

- **Daemon** (`src/oc_cfg_sync.c`, static C, single process, ~600 KB binary, **~740 kB RAM** measured on a Creator 5 Pro, `VmRSS` = `VmHWM`): serves the page and moves files. **Check diff** makes one GitHub API call for the file list (`git/trees/<branch>?recursive=1`) and then downloads each `.cfg` from `raw.githubusercontent.com`; it lists and downloads the SBC files through Moonraker. Saves, deletes, backups and restarts go through Moonraker too. 
- **Page** (`web/index.html`, no external libraries): parsing into sections, rules, statuses, alignment (LCS diff), merge and every confirmation run in the browser, so the daemon uses almost no RAM or CPU on the printer.

---

## Files and folders used

| Where | What |
|---|---|
| Creator `/usr/data/opencreator/plugins/oc-cfg-sync/` | The plugin (daemon, page, rules). |
| Creator `/usr/data/opencreator/plugins/.data/oc-cfg-sync/` | `settings.conf`, optional custom `rules.json`. |
| Creator `/tmp/oc-cfg-sync/` | Downloaded copies (`repo/`, `soc/`, `sbc/`). RAM, emptied when the daemon starts; Check diff refills it. |
| Creator `/tmp/oc-plugin-oc-cfg-sync-oc-cfg-sync.log` | Daemon log (`oc-plugin logs oc-cfg-sync`). |
| SBC `~/printer_data/config/` | The files you save. |
| SBC `~/printer_data/config/oc-cfg-sync-backup/` | Backups. |

---

## HTTP API

Used by the page; handy for scripts.

| Method | Path | |
|---|---|---|
| GET | `/` | The page. |
| POST | `/api/fetch?left=repo\|soc\|sbc&right=soc\|sbc[&cached=1]` | Check diff: download both sides (`cached`: only what is not here yet), return the lists. |
| GET | `/api/list?left=&right=` | Lists from the last Check diff (`left`, `right`, `backups`, `leftovers`, `source_left`, `source_right`, `error`). |
| GET | `/api/file?side=repo\|soc\|sbc&path=REL` | A downloaded file. |
| GET | `/api/get?side=soc\|sbc&path=REL` | A file as it is now (backups, conflicts). |
| POST | `/api/save?side=soc\|sbc&path=REL` | Body = new content. Backup, then write. Returns `backup`. 409 if the file has changed since the last check, or during a print on the machine in use. |
| POST | `/api/delete?side=soc\|sbc&path=REL` | Backup, then delete. |
| POST | `/api/clean?side=soc\|sbc&what=backups\|conflict\|mine[&date=]` | Deletes for good the backups (all, or of a date) or the files left by the OpenCreator updater. |
| GET | `/api/state` | Printer state from the machine that runs Klipper (`print_stats`). |
| GET | `/api/mr?what=server_info\|printer_info` | Moonraker `/server/info` (`klippy_state`) or `/printer/info` (`state_message`), for the restart check. |
| POST | `/api/restart[?force=1]` | Klipper restart (409 while printing without `force`). |
| GET | `/api/rules` | Effective `rules.json`. |
| GET/POST | `/api/settings` | Read / save settings (form-encoded). |

---

## Security notes

- The page has no login, like the other OpenCreator pages: keep it on your LAN.
- Paths are checked by the daemon: only plain relative names (`a-z A-Z 0-9 . _ - + /`), no `..`, only `.cfg` files can be written; on the printer never through a link that leaves the config folder. **Backups** deletes only backups, `.conflict`, `.mine` and `.before-save-fix`.
- `curl` is started directly (no shell), so file names and settings cannot inject commands.
- The API key is stored on the printer and never sent back to the page.

---

## Building

On the Ubuntu VM with the Ingenic toolchain:

```
make clean && make CROSS_COMPILE=/home/ubuntu/ingenic-toolchain/mips-xburst2-linux-toolchain-r6.0.0/bin/mips-xburst2-linux-gnu-
```

Output: `bin/oc-cfg-sync` (static, MIPS32r2, hard-float, nan2008, stripped). Commit it: `install.sh` refuses to install without it. `make STATIC=0` links dynamically.

---

## Tests

`test/` holds an x86 test suite (not for the printer):

```
sh test/run_tests.sh
```

It needs `git`, `gcc`, `curl`, `python3`, Playwright (`pip install playwright`) and Chrome or Chromium. It:

- clones the SoC and SBC configs from GitHub (sparse checkout);
- builds the daemon natively into `test/work/` (`bin/` is left alone);
- starts a fake GitHub API (file list) and a fake Moonraker (`test/fake_moonraker.py`) over a copy of `opencreator-tunnel/pi/config`, plus files that must be ignored;
- `test_api.py`: fetch, file serving, path traversal refused, save with backup, delete, printer state, settings;
- `test_ui.py` (headless Chrome): Add my-printer.cfg (file + include below `[include plugins/*.cfg]`, SAVE_CONFIG untouched), automatic include (also with `[include plugins/*.cfg]` missing), Save to my-printer.cfg (only changed options, calibration options left out, shipped file unchanged), single-pane editor, delete of a file included from two places (one relative path) with its includes removed, config check on a file full of errors (each error found on the right line, no false errors on the real config), Go, restart with a simulated Klipper error located with its suggestion, Restore and restart, ignored files, statuses, hover and single click do not edit, drag multi-select, Ctrl multi-select, copy to SBC, delete on SBC, Undo, double-click editing with Enter and Esc, Apply, Save with backup, ignore list in Settings, text size.

`test/work/` is git-ignored.

---

## Troubleshooting

| Problem | Check |
|---|---|
| Page does not open | `oc-plugin status oc-cfg-sync`, `oc-plugin logs oc-cfg-sync`. |
| Old behaviour after an update | The header versions: rebuild `bin/oc-cfg-sync`, `oc-plugin update oc-cfg-sync`, reload the page. |
| `GitHub file list failed (HTTP 403)` | GitHub API rate limit (60 requests/hour per IP without a token): wait a bit. |
| `GitHub ... (HTTP 0)` | No internet or no Entware `curl`/`ca-bundle` on the printer. |
| `Moonraker ...: file list failed (HTTP 0, not reachable)` | Wrong Moonraker URL or SBC off. Set it in Settings, or run `oc-plugin moonraker --find`. |
| `HTTP 401` | The SBC's Moonraker wants an API key: set it in Settings. |
| The SBC is not found | Set its Moonraker URL in Settings. |
| A file I don't care about is listed | Add it to the ignore list in Settings. |
| Restart refused | The printer is printing or paused. |

---

## Uninstall

```
oc-plugin remove oc-cfg-sync
```

Stops the daemon and deletes `/tmp/oc-cfg-sync`. Backups on the SBC (`config/oc-cfg-sync-backup/`) are kept; with `--keep-data` the settings are kept too.

---

## License

GNU General Public License v3.0 (GPL-3.0).

## What it installs or checks

The OpenCreator plugins work together, so installing or updating any of them checks that these are present on both
machines, and installs the missing ones:

| Machine | Plugin | What it is for |
|---|---|---|
| Creator 5 (SoC) | [api-server](https://github.com/pappicio/api-server) | dashboard of the Creator, SoC / tunneled switch, sync with the SBC |
| SBC | [oc-plugin manager for SBC](https://github.com/pappicio/oc-plugin-manager-for-SBC-) | `oc-plugin` on the SBC: installs and starts its plugins |
| SBC | [oc-tunneled-mode-monitor](https://github.com/pappicio/oc-tunneled-mode-monitor) | dashboard of the SBC, SoC / tunneled switch, sync with the Creator |

The two machines find each other with OpenCreator's own link ([oc-plugin link](https://opencreatorcfw.github.io/cfw/rpi-klipper/link/)): mDNS is not needed any more. The plugins opencreator-mdns and oc-tunneled-mdns are removed when all the plugins on both machines are up to date.

For itself, this plugin also installs or checks:

- Entware `curl` with HTTPS, if missing

- **At install** it asks if an SBC is connected. If yes, it asks IP address (suggested when the two are linked), user `[pi]`,
  SSH port `[22]` and password. Without an SBC, only the Creator side is installed.
- What is already there is updated only when its repository has a newer version; its settings stay. The password goes to `ssh` only and is not stored.
- **An update** asks for the other machine only if something is missing there or too old.
- If the other machine is off or the password is wrong, this plugin is installed all the same.
- During a print nothing of this is installed. To run the check later, from the plugin folder: `sh scripts/oc-peer.sh`
- **Uninstalling** removes only this plugin, never the ones in the table.
