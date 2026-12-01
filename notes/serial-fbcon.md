# Serial/FBCon bringup (2026-11-29)

## Status (FACT)
- B baseline (TWRP 4.19 kernel + our Alpine ramdisk) boots to userspace.
- Screen log: bcon-log (userspace fbdev renderer) works on MTK_FB (no VT/fbcon in kernel). -s 2 readable on 720x1600.
- Backlight: lcd-backlight is LED mode 4; rcS must also set /sys/class/leds/*lcd-backlight*.
- COM6 serial: works. Gadget ACM 	tyGS0 appeared; watcher mknods from /sys/class/tty/ttyGS*/dev if needed, then setsid cttyhack|/bin/sh loop. cttyhack missing in busybox -> fallback required.
- Verified: echo __SILEX_OK__; id; uname -a over COM6 returned root and 4.19.248-niigo-enanan-yoka-e.

## Key fixes
- scripts/fbcon-log.c: scale arg -s, RGB offset/bpp/ll diagnostics, msync+FBIOPAN_DISPLAY.
- overlay/etc/init.d/rcS: backlight LED scan; fbcon-log retry; raw_dump_log to p40 tail (tmpfile+dd count=256); periodic 30s dump; SERIAL/GADGET diagnostics; ttyGS watcher with sysfs mknod + cttyhack fallback.
- ootfs-alpine/etc/inittab: ttyGS0 respawn removed (handled by rcS after gadget bind).

## Images
- Current: dist/recovery-twrpkernel-ourd-fblog.img SHA256 4865145bfa84ea150ec55377a5a5bbc9acda799ae30052571e3b44083c7f39b2

## Open
- 7.1 kernel recovery boot: lk_crash / no userspace evidence. See investigation.
