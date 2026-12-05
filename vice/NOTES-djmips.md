# djmips/vice: what we changed, and what is next

Fork of VICE-Team/svn-mirror (shallow clone at upstream 12ccc7f), github.com/djmips/vice.
Remotes: `origin` = upstream, `djmips` = the fork, `backup` = djmips/vice-snapshot-backup (private).

## Branches (each on top of the one before)

| Branch | Head | What |
|---|---|---|
| `coverage` | 4c03ad5 | Logs every executed address (C64 + drive 8) to `$VICE_COVER`. Hooks in the CPU cores, no cpuhistory, ~2% slower. |
| `pad-warp-rewind` | da101c5 | `src/padhold.c`: XInput pad, hold RT = warp, hold LT+RT = rewind. 10-minute ring of snapshots (key + XOR delta, zlib). **Has the 71.6-minute wrap bug; use snapshot-mem.** |
| `snapshot-mem` | eee6f64 | `snapshot.c` can write/read a snapshot in memory (`snapshot_mem_write_begin/_take`, `snapshot_mem_read_begin`); padhold uses it. Plus the wrap fix. |
| `tmnt-overlay` | f9343db | TMNT collision boxes drawn over the picture (`src/tmntbox.c`): CPU hook at `$6752`, `$6A42`, `$3191`, `$38BB` records each test as the game makes it; the VIC-II line hook (`viciisc/vicii.c`) draws them. `VICE_TMNTBOX=1` or pad Back turns it on. Also the pad init fix. Plus the tick profiler (`VICE_TMNTPROF=<file.csv>`): one line per game tick (cycles, CIA2-timer idle, IRQ, VIC stolen, room, objects) and `<file>.pc` (cycles per address: main, IRQ, after-the-wait); hooks in `6510dtvcore.c` (per instruction, interrupt entry, RTI, stolen-cycle total). Coverage (`VICE_COVER`) also logs RAM writes per level (`w ADDR CTX`) and every TMNT file load (`L SEQ NAME DEST LEVEL ROOM IMAGE` / `E SEQ FIRST LAST STORES`, hook at the loader's `$0303`). Then `VICE_PADRING=<n>` (the rewind ring's size, for testing) = `-v8`, and RAM reads per level (`r ADDR CTX`) = `-v9`. **`E:\tmnt\cover\play-build.cmd` still uses `x64sc-box-v7.exe`**; `-v9` is for the memory census. `x64sc-box.exe` is still `-v5` (the file was in use). |
| `snapshot-coverage` | b753eb3 | Old snapshot of the first coverage attempt (on `backup` only). |

All pushed to `djmips`. None is merged into `main`; `main` is plain upstream.

## Build and run

- Build dir `E:\tools\vice-build-cov` (configure `--enable-gtk3ui --disable-arch --disable-pdf-docs
  --with-png --without-residfp --disable-cpuhistory`).
- Rebuild (Git Bash):
  `cd /e && MSYSTEM=UCRT64 CHERE_INVOKING=1 /e/tools/msys64/usr/bin/bash -lc 'cd /e/tools/vice-build-cov/src && make -j8 x64sc.exe'`
  After a `Makefile.am` change, run `./autogen.sh` in this repo the same way first.
- The exe only runs from `E:\tools\vice-cover\bin` (the DLLs are there): copy it in under a new name.
- Exes there: `x64sc.exe` (coverage only), `x64sc-pad.exe` (**current**, = `-v5`: memory snapshots, wrap fix, first pad look due at once),
  `x64sc-pad-v4.exe` (wrap fix, but the pad can stay dead up to 35.8 min after start), `x64sc-pad-v1/-v2/-v3.exe` (older; all have the wrap bug), `x64sc-old.exe` (cpuhistory coverage).
- Play: `VICE_COVER=E:\tmnt\cover\sessionN.txt x64sc-pad.exe -config E:\tmnt\cover\vice.ini -8 <disk>`.
  Or `E:\tmnt\cover\play-build.cmd FOLDER [DISK] [--profile]` (replaced play-debug.cmd on 2026-12-03): runs `x64sc-box-v7.exe` on FOLDER's disks with FOLDER's own vice.ini, snapshots and `coverage.txt`; `--profile` adds `profile.csv`.
  A `.vsf` saved by VICE holds no disk: attach the same disk side with `-8` before loading it.
- Test without a pad: `VICE_PADTEST="w100-400,r600-700"` (warp frames 100-400, rewind 600-700);
  logs each save/restore with sizes, microseconds and CRCs.
- Pause on Start is djmips's own mapping in VICE's joystick settings, not in padhold.

## Measured

- Snapshot every 10 frames: 0.6 ms delta / 1.7 ms key (file version: ~9 ms). Restore 2.2 ms (file: ~15 ms).
- Delta ~1-3 KB packed, key ~7-46 KB. 3600 entries = 10 min NTSC / 12 min PAL.
- CRC round trips: 0 mismatches in tests t4, t7, t9. Monitor dump/undump to files still works.

## Lessons

- `tick_t` is `uint32_t` microseconds and wraps every 71.6 minutes: compare `(int32_t)(now - deadline) < 0`.
- Rewind snapshots carry no disk and no ROMs (`machine_write_snapshot(name, 0, 0, 0)`), so a rewind never
  touches the .d64. Drive state (1541 RAM/CPU) is in them.
- A restored snapshot switches the 1541 to the cycle-exact rotation model and loses the wobble phase
  (drive-snapshot.c "TODO: verify"); fine for play, bad for exact replays.

## To do

- **Smooth reverse, Mesen-style** (method from Mesen2, GPL-3; no code copied): record pad input per frame,
  keep 30-frame blocks; to rewind, restore the block start, replay it at full speed capturing frames, show
  them in reverse; on release, stop on the exact frame shown. Now we step back 10 frames per 2 shown.
- Rewind length and snapshot interval as VICE resources (now `#define`s in padhold.c).
- A status line or OSD mark while rewinding / warping.
- DirectInput pads (LT/RT share one Z axis there); now only XInput.
- **Disk attach is silent when it fails** (hit 2026-12-01 with TMHT: TMHT1.D64 slipped into drive 9, and
  every later attach to drive 8 failed). `attach.c` (~line 628) refuses an image that is already in another
  drive and only logs "already mounted on drive 9:0"; the GTK attach dialog (`arch/gtk3/uidiskattach.c`)
  shows "failed to attach" in the status bar for a moment. Plan, preferred first:
  - attaching an image that is in another drive moves it (detach it there, attach here);
  - the window title names the image in each drive (8, 9, ...);
  - otherwise: an error dialog naming the drive that holds it, or allow the same image in several drives
    when all but one are read-only.
- **TMHT hung once at the end of a level load** (2026-12-01, `hung_after_dam.vsf` in the TMNT project;
  the same level end from `TMNT_dam_complete_press_fire_to_continue.vsf` loaded fine). The crack's loader
  ($0300) reads the level file with KERNAL ACPTR ($EE13); the hang is at the EOI handshake: C64 looping at
  $EE30-$EE3A with CIA1 timer B already run out (CRB=$08) but its ICR flag never seen; drive waiting at
  $E9C0. Suspect: padhold's snapshot every 10 frames (or a rewind restore) during the load disturbing the
  CIA1 timer B / ICR state. Test: load many times in a test window with and without VICE_PADTEST saves;
  if confirmed, skip snapshots while the PC is in the KERNAL serial routines ($ED00-$EEFF).
- Coverage: session logs -> cover JSON (`E:\tmnt\cover\to_json.py`), rerun the disassembler.
- Maybe: squash the three branches into one feature on a `djmips-main`, if we want one build branch.
