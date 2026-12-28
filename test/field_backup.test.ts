import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { after, before, test } from "node:test";
import { fileURLToPath } from "node:url";

const HERE = dirname(fileURLToPath(import.meta.url));
const MOD_DIR = resolve(HERE, "..");
const TG_DIR = process.env.TG_SDK ?? (existsSync(join(MOD_DIR, "tinkerglass")) ? join(MOD_DIR, "tinkerglass") : resolve(MOD_DIR, "../tinkerglass"));
const SDK_DIR = join(TG_DIR, "device/sdk");
const UI_DIR = join(TG_DIR, "device/lib/ui");
const TMP = mkdtempSync(join(tmpdir(), "field-backup-test-"));
const BIN = join(TMP, "field_backup");
const PROBE_BIN = join(TMP, "probe_test");
const DRONE_DIR = join(TMP, "drone");
const DEST_DIR = join(TMP, "sd_backup");
const DATA_DIR = join(TMP, "data");
const CFG_FILE = join(TMP, "field_backup.conf");

function compiler(): { cmd: string; extra: string[] } {
  if (process.platform === "darwin" && existsSync("/Library/Developer/CommandLineTools/usr/bin/clang")) {
    const sdk = "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk";
    return { cmd: "/Library/Developer/CommandLineTools/usr/bin/clang", extra: existsSync(sdk) ? ["-isysroot", sdk] : [] };
  }
  return { cmd: "cc", extra: [] };
}

function makeSyntheticMp4(width: number, height: number, durationS: number): Buffer {
  const atom = (type: string, payload: Buffer): Buffer => {
    const h = Buffer.alloc(8);
    h.writeUInt32BE(8 + payload.length, 0);
    h.write(type, 4, 4, "ascii");
    return Buffer.concat([h, payload]);
  };
  const mvhd = Buffer.alloc(100);
  mvhd.writeUInt8(0, 0); // version 0
  mvhd.writeUInt32BE(1000, 12); // timescale
  mvhd.writeUInt32BE(durationS * 1000, 16); // duration
  const tkhd = Buffer.alloc(84);
  tkhd.writeUInt8(0, 0); // version 0
  tkhd.writeUInt32BE(width << 16, 76);
  tkhd.writeUInt32BE(height << 16, 80);
  const trak = atom("trak", atom("tkhd", tkhd));
  const moov = atom("moov", Buffer.concat([atom("mvhd", mvhd), trak]));
  const ftyp = atom("ftyp", Buffer.from("isom\0\0\0\0isom"));
  return Buffer.concat([ftyp, moov]);
}

before(() => {
  mkdirSync(join(DRONE_DIR, "DCIM", "100MEDIA"), { recursive: true });
  mkdirSync(DEST_DIR, { recursive: true });
  mkdirSync(DATA_DIR, { recursive: true });

  writeFileSync(join(DRONE_DIR, "DCIM", "100MEDIA", "DJI_20261226120000_0001_D.MP4"), makeSyntheticMp4(3840, 2160, 12));
  writeFileSync(join(DRONE_DIR, "DCIM", "100MEDIA", "DJI_20261226120000_0001_D.SRT"), "1\n00:00:00,000 --> 00:00:01,000\n");
  writeFileSync(CFG_FILE, "dest_folder=Field_Backup\nnaming=Original\ninclude_srt=1\nverify=SHA-256\nconfirm_delete=0\n");

  const { cmd, extra } = compiler();
  const baseFlags = [
    ...extra, "-O2", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Werror", "-std=gnu11",
    "-fstack-protector-strong", "-D_FORTIFY_SOURCE=2",
    `-I${SDK_DIR}`, `-I${join(MOD_DIR, "gen")}`, `-I${join(MOD_DIR, "src")}`,
  ];
  const srcs = ["sha256.c", "source.c", "manifest.c", "copy.c", "main.c"].map((f) => join(MOD_DIR, "src", f));

  // Compile CLI test binary (no UI)
  execFileSync(cmd, [...baseFlags, "-DOTG_NO_UI", ...srcs, "-o", BIN], { stdio: "inherit" });

  // Type-check full tg_ui code path against SDK 1.9.0 headers
  execFileSync(cmd, [...baseFlags, `-I${UI_DIR}`, "-fsyntax-only", join(MOD_DIR, "src/main.c")], { stdio: "inherit" });

  // Compile tiny MP4 probe driver
  const probeC = join(TMP, "probe.c");
  writeFileSync(
    probeC,
    `#include <stdio.h>\n#include "source.h"\nint main(int argc, char **argv){ (void)argc; otg_media_info_t i; otg_mp4_probe(argv[1], &i); printf("%d %dx%d %.0f\\n", i.ok, i.width, i.height, i.duration_s); return 0; }\n`,
  );
  execFileSync(cmd, [...baseFlags, probeC, join(MOD_DIR, "src/source.c"), "-o", PROBE_BIN], { stdio: "inherit" });
});

after(() => {
  rmSync(TMP, { recursive: true, force: true });
});

test("MP4 header probe extracts resolution and duration", () => {
  const out = execFileSync(PROBE_BIN, [join(DRONE_DIR, "DCIM", "100MEDIA", "DJI_20261226120000_0001_D.MP4")])
    .toString()
    .trim();
  assert.equal(out, "1 3840x2160 12");
});

test("original filenames preserved, SHA-256 verified, and incremental backup skips copied files", () => {
  const run1 = execFileSync(
    BIN,
    ["--cli", `--src=${DRONE_DIR}`, `--dest=${DEST_DIR}`, `--data=${DATA_DIR}`, "--mode=new"],
    { env: { ...process.env, TG_CONFIG_FILE: CFG_FILE } },
  ).toString().trim();
  assert.match(run1, /scanned=2 selected=2 copied=2 skipped=0 failed=0 deleted=0/);
  assert.equal(existsSync(join(DEST_DIR, "DJI_20261226120000_0001_D.MP4")), true);
  assert.equal(existsSync(join(DEST_DIR, "DJI_20261226120000_0001_D.SRT")), true);

  // Second run: nothing new
  const run2 = execFileSync(
    BIN,
    ["--cli", `--src=${DRONE_DIR}`, `--dest=${DEST_DIR}`, `--data=${DATA_DIR}`, "--mode=new"],
    { env: { ...process.env, TG_CONFIG_FILE: CFG_FILE } },
  ).toString().trim();
  assert.match(run2, /scanned=2 selected=0 copied=0 skipped=0 failed=0/);

  // Add a new clip -> only the new clip is backed up
  writeFileSync(join(DRONE_DIR, "DCIM", "100MEDIA", "DJI_20261226120500_0002_D.MP4"), makeSyntheticMp4(1920, 1080, 5));
  const run3 = execFileSync(
    BIN,
    ["--cli", `--src=${DRONE_DIR}`, `--dest=${DEST_DIR}`, `--data=${DATA_DIR}`, "--mode=new"],
    { env: { ...process.env, TG_CONFIG_FILE: CFG_FILE } },
  ).toString().trim();
  assert.match(run3, /scanned=3 selected=1 copied=1 skipped=0 failed=0/);
});

test("optional Backup prefix naming and non-default delete flag behave safely", () => {
  const altDest = join(TMP, "sd_backup_prefixed");
  const outSafe = execFileSync(
    BIN,
    ["--cli", `--src=${DRONE_DIR}`, `--dest=${altDest}`, `--data=${DATA_DIR}`, "--mode=all", "--naming=Backup prefix", "--delete"],
    { env: { ...process.env, TG_CONFIG_FILE: CFG_FILE } },
  ).toString().trim();
  // confirm_delete=0 in config -> nothing deleted even if --delete passed
  assert.match(outSafe, /copied=3 .*deleted=0/);
  assert.equal(existsSync(join(altDest, "BK_DJI_20261226120000_0001_D.MP4")), true);
  assert.equal(existsSync(join(DRONE_DIR, "DCIM", "100MEDIA", "DJI_20261226120000_0001_D.MP4")), true);

  // Enable confirm_delete=1 with verify=Size -> skipped same-size files are NOT deleted
  const delSizeCfg = join(TMP, "del_size.conf");
  writeFileSync(delSizeCfg, "dest_folder=Field_Backup\nnaming=Original\ninclude_srt=1\nverify=Size\nconfirm_delete=1\n");
  const outDelSize = execFileSync(
    BIN,
    ["--cli", `--src=${DRONE_DIR}`, `--dest=${DEST_DIR}`, `--data=${DATA_DIR}`, "--mode=all", "--delete"],
    { env: { ...process.env, TG_CONFIG_FILE: delSizeCfg } },
  ).toString().trim();
  assert.match(outDelSize, /skipped=3 failed=0 deleted=0/);
  assert.equal(existsSync(join(DRONE_DIR, "DCIM", "100MEDIA", "DJI_20261226120000_0001_D.MP4")), true);

  // Enable confirm_delete=1 with verify=SHA-256 -> verified matching files are deleted
  const delCfg = join(TMP, "del.conf");
  writeFileSync(delCfg, "dest_folder=Field_Backup\nnaming=Original\ninclude_srt=1\nverify=SHA-256\nconfirm_delete=1\n");
  const outDel = execFileSync(
    BIN,
    ["--cli", `--src=${DRONE_DIR}`, `--dest=${DEST_DIR}`, `--data=${DATA_DIR}`, "--mode=all", "--delete"],
    { env: { ...process.env, TG_CONFIG_FILE: delCfg } },
  ).toString().trim();
  assert.match(outDel, /skipped=3 failed=0 deleted=3/);
  assert.equal(existsSync(join(DRONE_DIR, "DCIM", "100MEDIA", "DJI_20261226120000_0001_D.MP4")), false);
  // Destination copies remain intact
  assert.equal(existsSync(join(DEST_DIR, "DJI_20261226120000_0001_D.MP4")), true);
});
