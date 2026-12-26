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

## Hardware Validation Status

**Host-tested only; not yet validated on hardware.** Specifically to verify on real Goggles 3 (`01.00.1600`) with an O4 Air Unit Lite:
- Whether Android `vold` auto-mounts the O4 Air Unit Lite under `/mnt/media_rw/<name>` when connected via USB-C OTG.
- Power delivery and thermal behavior during extended transfers.
