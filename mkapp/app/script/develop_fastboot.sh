#!/bin/sh
#
# develop_fastboot.sh - Template /mnt/extsd/develop.sh for UART-free testing,
# inspection, optimization, and emergency rollback on HDZero BoxPro.
#
# HOW TO USE (NO UART REQUIRED):
#   1. Copy this file to the root of your SD card and rename it to:
#        /mnt/extsd/develop.sh
#   2. (Optional) Copy your newly built HDZGOGGLE binary to:
#        /mnt/extsd/HDZGOGGLE
#   3. Copy mkapp/app/script/optimize_linux_boot.sh to:
#        /mnt/extsd/optimize_linux_boot.sh
#   4. Boot the goggles:
#      - On first boot, it automatically creates /mnt/extsd/boot_inspect.log
#        (read-only, 100% safe) so you can inspect your Linux init scripts,
#        dmesg, /proc/cmdline, and U-Boot env without UART.
#      - To apply Linux /etc/init.d boot optimizations on the next boot,
#        create an empty file named /mnt/extsd/RUN_BOOT_OPTIMIZE on the SD card.
#        (The flag file is deleted BEFORE running so it can never boot-loop.)
#      - To roll back /etc/init.d changes at any time, create an empty file
#        named /mnt/extsd/RUN_BOOT_RESTORE on the SD card and power on.
#
# UNCERTAIN / UNTESTED:
#   Assumes the BoxPro OS init script invokes /mnt/extsd/develop.sh when
#   present on the SD card, matching standard HDZero Goggle / BoxPro behavior.

OPT_SCRIPT="/mnt/extsd/optimize_linux_boot.sh"
if [ ! -f "${OPT_SCRIPT}" ] && [ -f "/mnt/app/script/optimize_linux_boot.sh" ]; then
    OPT_SCRIPT="/mnt/app/script/optimize_linux_boot.sh"
fi

# Emergency rollback trigger (one-shot, removes flag before running)
if [ -f /mnt/extsd/RUN_BOOT_RESTORE ] && [ -f "${OPT_SCRIPT}" ]; then
    rm -f /mnt/extsd/RUN_BOOT_RESTORE
    sync
    sh "${OPT_SCRIPT}" --restore
fi

# Opt-in Linux /etc/init.d optimization trigger (one-shot)
if [ -f /mnt/extsd/RUN_BOOT_OPTIMIZE ] && [ -f "${OPT_SCRIPT}" ]; then
    rm -f /mnt/extsd/RUN_BOOT_OPTIMIZE
    sync
    sh "${OPT_SCRIPT}" --apply-init
fi

# Launch custom SD card HDZGOGGLE binary if present, else internal binary.
# Start HDZGOGGLE FIRST so inspection doesn't delay analog video bring-up!
if [ -x /mnt/extsd/HDZGOGGLE ]; then
    /mnt/extsd/HDZGOGGLE &
elif [ -f /mnt/extsd/HDZGOGGLE ]; then
    chmod +x /mnt/extsd/HDZGOGGLE
    /mnt/extsd/HDZGOGGLE &
else
    /mnt/app/app/HDZGOGGLE &
fi

# One-shot background boot inspection (runs 3s after HDZGOGGLE launches)
if [ ! -f /mnt/extsd/boot_inspect.log ] && [ -f "${OPT_SCRIPT}" ]; then
    (sleep 3; sh "${OPT_SCRIPT}" --inspect) &
fi
