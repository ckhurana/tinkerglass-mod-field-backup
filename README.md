# Field Backup (`field_backup`)

A standalone [tinkerglass](https://github.com/tinkerglass-org/tinkerglass) mod for DJI Goggles 3 (`zv902`, fw `01.00.1600`): back up footage directly from a drone connected over USB-C OTG (such as a DJI O4 Air Unit Lite) to the goggles' microSD card without a phone or PC.

## Features

- **Zero `dji_glasses` hooks:** Runs as a standalone `tg_ui` process (`use: ["ui"]`) with full joystick and RC Motion 3 pointer support (SDK `1.9.0`).
- **Three backup modes:**
  - **New since last backup** — skips files already recorded in `backed_up.idx` (matched by relative path, size, and mtime).
  - **Backup all** — copies every matching file from the connected source `DCIM/`.
  - **Select files** — pick individual clips with an inline **Preview** modal showing filename, size, date, backed-up state, and MP4/MOV duration & resolution parsed directly from container headers.
- **Preserves original filenames by default** (`Original`), with optional **Date prefix** and **Backup prefix** renaming schemes.
- **Safe copying:** Streams in `256 KiB` chunks to a `.partial` file, guards free space on the destination SD card, verifies by **Size** (default) or **SHA-256**, and atomically renames into place.
- **Optional delete prompt:** Off by default (`confirm_delete`). Only offered after a verified copy completes, behind an explicit confirmation dialog.

## Development & Packaging

```sh
# Pack standalone mod release archive with Tinkerglass CLI
tg dev pack --dir=../tinkerglass-mod-field-backup

# Run static compatibility checks
tg dev check --dir=../tinkerglass-mod-field-backup
```

## Hardware Notes (DJI Goggles 3 + O4 Air Unit Lite)

- **Power the drone / O4 Air Unit Lite with a LiPo battery (props off)** — or use a **USB-C OTG power-injection adapter / powered hub with a 5V power bank** — before plugging into the goggles' USB-C port. USB-only power from the goggles lights the O4 LED but does not supply enough current for the O4's USB storage controller to enumerate.
- Use a **USB-C OTG adapter** on the goggles side plus a **USB-A to USB-C data cable** to the drone.
- Android `vold` on Goggles 3 (`01.00.1600`) does not auto-mount USB mass-storage devices; `field_backup` automatically mounts any connected `/dev/block/sd*` partition (such as a USB flash drive) or whole-disk superfloppy (such as the O4 Air Unit Lite's raw `/dev/block/sda`) using `exfat`/`vfat`/`msdos` — **read-only by default** (`MS_RDONLY`), switching to read-write only when `confirm_delete` is enabled.
- Scans `DCIM/` if present, otherwise scans the drive root (up to 3 folders deep), so regular pendrives and cameras work too.
