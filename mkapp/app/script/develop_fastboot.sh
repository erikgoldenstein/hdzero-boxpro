#!/bin/sh
#
# develop_fastboot.sh - Safe-by-default /mnt/extsd/develop.sh template for
# UART-free inspection, testing, and emergency rollback on HDZero BoxPro.
#
# SAFE BY DEFAULT (NO WRITES TO FLASH, NO DOUBLE-LAUNCH):
#   1. Copy this file to the root of your SD card and rename it to:
#        /mnt/extsd/develop.sh
#   2. Copy mkapp/app/script/optimize_linux_boot.sh to:
#        /mnt/extsd/optimize_linux_boot.sh
#   3. Boot the goggles:
#      - By default, this script ONLY creates a read-only boot dump at
#        /mnt/extsd/boot_inspect.log and does NOT modify /etc or U-Boot, and
#        does NOT launch a second HDZGOGGLE instance.
#
# OPTIONAL OPT-IN SD FLAG FILES (all OFF by default):
#   /mnt/extsd/LAUNCH_SD_HDZGOGGLE
#       After verifying in boot_inspect.log that stock init skips launching
#       /mnt/app/app/HDZGOGGLE when develop.sh exists, create this empty file
#       (alongside /mnt/extsd/HDZGOGGLE) to boot the SD card binary.
#   /mnt/extsd/RUN_BOOT_OPTIMIZE
#       One-shot (deleted before running): applies conservative /etc/init.d
#       optimizations (--apply-init --confirm-init-risk, WITHOUT shortening or
#       removing any sleep waits). Never touches U-Boot.
#   /mnt/extsd/RUN_BOOT_RESTORE
#       One-shot emergency rollback (always active): restores /etc/init.d from
#       backup.
#
# UNCERTAIN / UNTESTED:
#   Assumes the BoxPro OS init script invokes /mnt/extsd/develop.sh when
#   present on the SD card, matching standard HDZero Goggle / BoxPro behavior.
#   This script writes /mnt/extsd/DEVELOP_HOOK_SEEN each time it runs; if that
#   file never appears after a boot, the hook is not run and SD rollback will
#   NOT work, so optimize_linux_boot.sh refuses to modify init or U-Boot.

# Prove to optimize_linux_boot.sh that stock init really runs this hook, so
# the RUN_BOOT_RESTORE rollback below is reachable without UART. It refuses
# --apply-init / --apply-uboot until this marker exists.
date > /mnt/extsd/DEVELOP_HOOK_SEEN 2>/dev/null || : > /mnt/extsd/DEVELOP_HOOK_SEEN

OPT_SCRIPT="/mnt/extsd/optimize_linux_boot.sh"
if [ ! -f "${OPT_SCRIPT}" ] && [ -f "/mnt/app/script/optimize_linux_boot.sh" ]; then
    OPT_SCRIPT="/mnt/app/script/optimize_linux_boot.sh"
fi

# Emergency rollback trigger (always active; one-shot, removes flag before running)
if [ -f /mnt/extsd/RUN_BOOT_RESTORE ] && [ -f "${OPT_SCRIPT}" ]; then
    rm -f /mnt/extsd/RUN_BOOT_RESTORE
    sync
    sh "${OPT_SCRIPT}" --restore
fi

# Opt-in conservative /etc/init.d optimization trigger (one-shot; never touches
# U-Boot and never passes --shorten-sleeps or --no-sd-wait).
if [ -f /mnt/extsd/RUN_BOOT_OPTIMIZE ] && [ -f "${OPT_SCRIPT}" ]; then
    rm -f /mnt/extsd/RUN_BOOT_OPTIMIZE
    sync
    sh "${OPT_SCRIPT}" --apply-init --confirm-init-risk
fi

# Opt-in custom SD-card HDZGOGGLE launch (guards against double-launching if
# stock init already launched HDZGOGGLE).
if [ -f /mnt/extsd/LAUNCH_SD_HDZGOGGLE ]; then
    if ! pidof HDZGOGGLE >/dev/null 2>&1; then
        if [ -x /mnt/extsd/HDZGOGGLE ]; then
            /mnt/extsd/HDZGOGGLE &
        elif [ -f /mnt/extsd/HDZGOGGLE ]; then
            chmod +x /mnt/extsd/HDZGOGGLE
            /mnt/extsd/HDZGOGGLE &
        else
            /mnt/app/app/HDZGOGGLE &
        fi
    fi
fi

# Safe read-only one-shot background boot inspection (runs 3s after boot)
if [ ! -f /mnt/extsd/boot_inspect.log ] && [ -f "${OPT_SCRIPT}" ]; then
    (sleep 3; sh "${OPT_SCRIPT}" --inspect) &
fi
