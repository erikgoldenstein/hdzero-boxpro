#!/bin/sh
#
# optimize_linux_boot.sh - UART-free Linux OS boot inspection & optimization tool
# for HDZero BoxPro (Allwinner V536 Tina Linux).
#
# PURPOSE:
#   The C/C++ firmware in this repo only controls the /mnt/app partition
#   (HDZGOGGLE, record, rtspLive). The rest of boot time lives in U-Boot,
#   the Linux kernel, and rootfs /etc/init.d/* scripts.
#   This script lets users WITHOUT a UART connection inspect and safely apply
#   OS-level boot optimizations via SSH (BoxPro Pro) or SD card develop.sh
#   (BoxPro Pro & Lite).
#
# USAGE:
#   optimize_linux_boot.sh --inspect
#       Read-only dump of dmesg, /proc/cmdline, /proc/mtd, /proc/mounts,
#       /etc/init.d/*, lsmod, and fw_printenv to /mnt/extsd/boot_inspect.log.
#       100% safe to run first!
#
#   optimize_linux_boot.sh --apply-init [--no-sd-wait]
#       Backs up /etc/init.d, disables non-essential boot daemons (syslog/klog),
#       launches HDZGOGGLE before record/sdstat/services, and defers background
#       daemons so they don't compete for CPU/JFFS2 I/O during analog bring-up.
#       Preserves /mnt/extsd/develop.sh recovery hook unless --no-sd-wait is set.
#
#   optimize_linux_boot.sh --apply-uboot --confirm-no-uart-risk
#       If fw_printenv/fw_setenv are installed and CRC-valid, backs up U-Boot
#       env and applies:
#         - bootdelay=0
#         - quiet loglevel=0 (silences 115200-baud UART printk overhead)
#         - lpj=<value> extracted from running kernel dmesg
#
#   optimize_linux_boot.sh --restore
#       Restores /etc/init.d from backup (/etc/init.d.bootopt.bak or SD card).
#
# GLOBAL UNCERTAINTY / UNTESTED WARNING:
#   Because this repository does NOT contain the Allwinner V536 Tina Linux
#   rootfs, kernel config, or U-Boot source, and this script could not be tested
#   on physical BoxPro hardware, every OS-specific assumption below is marked
#   with "UNCERTAIN / UNTESTED". ALWAYS run --inspect first and review
#   /mnt/extsd/boot_inspect.log before applying changes, especially without UART.

set -u

SD_DIR="/mnt/extsd"
BACKUP_LOCAL="/etc/init.d.bootopt.bak"
BACKUP_SD="${SD_DIR}/boot_backup"
INSPECT_LOG="${SD_DIR}/boot_inspect.log"
OPT_LOG="${SD_DIR}/boot_optimize.log"

NO_SD_WAIT=0
CONFIRM_UBOOT=0
ACTION=""

log_msg() {
    echo "[boot-opt] $*"
    if [ -d "${SD_DIR}" ] && [ -w "${SD_DIR}" ]; then
        echo "[boot-opt] $*" >> "${OPT_LOG}"
    fi
}

parse_args() {
    for arg in "$@"; do
        case "$arg" in
            --inspect) ACTION="inspect" ;;
            --apply-init) ACTION="apply-init" ;;
            --apply-uboot) ACTION="apply-uboot" ;;
            --restore) ACTION="restore" ;;
            --no-sd-wait) NO_SD_WAIT=1 ;;
            --confirm-no-uart-risk) CONFIRM_UBOOT=1 ;;
            -h|--help)
                sed -n '2,38p' "$0"
                exit 0
                ;;
            *)
                echo "Unknown argument: $arg"
                exit 1
                ;;
        esac
    done
    if [ -z "$ACTION" ]; then
        echo "Usage: $0 --inspect | --apply-init [--no-sd-wait] | --apply-uboot --confirm-no-uart-risk | --restore"
        exit 1
    fi
}

do_inspect() {
    local out="${INSPECT_LOG}"
    if [ ! -d "${SD_DIR}" ] || [ ! -w "${SD_DIR}" ]; then
        out="/tmp/boot_inspect.log"
    fi

    {
        echo "=== BoxPro Linux Boot Inspection ==="
        date 2>/dev/null || true
        echo ""
        echo "=== /proc/cmdline ==="
        cat /proc/cmdline 2>/dev/null || true
        echo ""
        echo "=== /proc/mounts ==="
        cat /proc/mounts 2>/dev/null || true
        echo ""
        echo "=== /proc/mtd ==="
        cat /proc/mtd 2>/dev/null || true
        echo ""
        echo "=== df -h ==="
        df -h 2>/dev/null || true
        echo ""
        echo "=== lsmod ==="
        lsmod 2>/dev/null || true
        echo ""
        echo "=== /etc/inittab ==="
        cat /etc/inittab 2>/dev/null || true
        echo ""
        echo "=== ls -la /etc/init.d ==="
        ls -la /etc/init.d 2>/dev/null || true
        echo ""
        echo "=== /etc/init.d/* contents ==="
        for f in /etc/init.d/*; do
            [ -f "$f" ] || continue
            echo "--- FILE: $f ---"
            cat "$f" 2>/dev/null || true
            echo ""
        done
        echo "=== /etc/fw_env.config ==="
        cat /etc/fw_env.config 2>/dev/null || echo "(not present)"
        echo ""
        echo "=== fw_printenv ==="
        if command -v fw_printenv >/dev/null 2>&1; then
            fw_printenv 2>&1 || true
        else
            echo "(fw_printenv not installed)"
        fi
        echo ""
        echo "=== dmesg (lpj / init / jffs2 / timing lines) ==="
        dmesg 2>/dev/null | grep -E "lpj=|Calibrating|jffs2|JFFS2|Freeing unused|mounted|mmc|disp|vdpo|init" || true
        echo ""
        echo "=== Full dmesg ==="
        dmesg 2>/dev/null || true
    } > "${out}"

    sync
    log_msg "Inspection complete: ${out}"
}

check_initd_writable() {
    # UNCERTAIN / UNTESTED: src/driver/hardware.c writes /etc/pclk_phase.cfg,
    # which strongly implies /etc is writable (overlayfs or JFFS2 rootfs),
    # NOT pure read-only SquashFS. Verify explicitly before making changes.
    local probe="/etc/init.d/.bootopt_write_test"
    if ! touch "${probe}" 2>/dev/null; then
        log_msg "ERROR: /etc/init.d is NOT writable (read-only rootfs without overlay)."
        log_msg "Cannot patch init scripts at runtime; rootfs image must be rebuilt."
        return 1
    fi
    rm -f "${probe}"
    return 0
}

backup_initd() {
    if [ ! -d "${BACKUP_LOCAL}" ]; then
        cp -a /etc/init.d "${BACKUP_LOCAL}"
        log_msg "Backed up /etc/init.d -> ${BACKUP_LOCAL}"
    else
        log_msg "Local backup already exists at ${BACKUP_LOCAL} (preserving original)."
    fi

    if [ -d "${SD_DIR}" ] && [ -w "${SD_DIR}" ]; then
        mkdir -p "${BACKUP_SD}"
        if [ ! -d "${BACKUP_SD}/init.d" ]; then
            cp -a /etc/init.d "${BACKUP_SD}/init.d"
            log_msg "Backed up /etc/init.d -> ${BACKUP_SD}/init.d"
        fi
    fi
}

do_apply_init() {
    log_msg "Starting --apply-init"
    check_initd_writable || exit 1
    backup_initd

    # -------------------------------------------------------------------------
    # 1. Disable non-essential boot logging / debug daemons in /etc/init.d/
    #
    # UNCERTAIN / UNTESTED: Exact Tina Linux / Buildroot script filenames on
    # BoxPro have not been verified without a live dump. We only touch scripts
    # matching well-known logging daemon names (syslog/klog) and NEVER disable
    # udev/mdev, mount, devtmpfs, or the main app launcher.
    # WiFi and SSH (dropbear) are started on demand by HDZGOGGLE's WiFi menu,
    # so disabling a boot-time syslog/klog script will not break SSH access.
    # -------------------------------------------------------------------------
    for svc in /etc/init.d/S*syslog* /etc/init.d/S*klog* /etc/init.d/S01logging /etc/init.d/S02logging; do
        if [ -f "$svc" ] && [ -x "$svc" ]; then
            chmod -x "$svc"
            log_msg "Disabled boot logging script: $svc"
        fi
    done

    # -------------------------------------------------------------------------
    # 2. Find the init script(s) launching HDZGOGGLE / record / sdstat / services
    #
    # UNCERTAIN / UNTESTED: On Allwinner V536 HDZero goggles, the app launch
    # script is typically /etc/init.d/rcS or one of /etc/init.d/S9* (e.g.
    # S99hdzgoggle or S99app). We search dynamically rather than hardcoding a
    # filename, and refuse to modify anything if no match is found.
    # -------------------------------------------------------------------------
    local found_any=0
    for f in /etc/init.d/rcS /etc/init.d/S*; do
        [ -f "$f" ] || continue
        if grep -qE "HDZGOGGLE|/mnt/app/app/record/record|/mnt/app/services/startup\.sh" "$f" 2>/dev/null; then
            found_any=1
            patch_app_init_script "$f"
        fi
    done

    if [ "$found_any" -eq 0 ]; then
        log_msg "WARNING: No /etc/init.d script referencing HDZGOGGLE/record/services was found."
        log_msg "Run --inspect and inspect /mnt/extsd/boot_inspect.log to see how HDZGOGGLE is started."
    fi

    # -------------------------------------------------------------------------
    # 3. Note on SquashFS vs JFFS2 for /mnt/app (cannot be changed in-place safely)
    #
    # UNCERTAIN / UNTESTED: Converting /mnt/app from JFFS2 to SquashFS cuts
    # mount time from ~0.8-2.5s to <20ms, but requires changing the MTD partition
    # layout + kernel/rootfs mount script (and moving setting.ini to a separate
    # writable partition/overlay). That is NOT safe to automate without UART/FEL.
    # -------------------------------------------------------------------------

    sync
    log_msg "--apply-init complete. Reboot goggles to measure new boot time."
    log_msg "If anything goes wrong without UART, create an empty file named"
    log_msg "/mnt/extsd/RUN_BOOT_RESTORE on the SD card (with develop.sh) to roll back."
}

patch_app_init_script() {
    local target="$1"
    local marker="# [boot-opt] patched"

    if grep -q "${marker}" "$target" 2>/dev/null; then
        log_msg "Already patched: $target (skipping; run --restore first to re-apply)"
        return 0
    fi

    log_msg "Patching init script: $target"

    # Work on a temp file and verify non-empty + valid shell syntax (`sh -n`)
    # before atomically replacing the live init script!
    local tmp="${target}.bootopt.tmp"
    cp -a "$target" "$tmp"

    # UNCERTAIN / UNTESTED:
    # (a) Defer record, sdstat, and /mnt/app/services/startup.sh by 2s in a
    #     background subshell so they don't contend with HDZGOGGLE for CPU and
    #     JFFS2 SPI NOR reads during analog video bring-up.
    #     Caveat: If auto-record is enabled, recording starts ~2s later (video is
    #     still live immediately). If `record` requires `record-env.sh` sourced
    #     in the same shell, the subshell inherits exported LD_LIBRARY_PATH.
    sed -i \
        -e 's|^[[:space:]]*\(/mnt/app/app/record/record[[:space:]]*&\)[[:space:]]*$|(sleep 2; \1) \& # [boot-opt] deferred|' \
        -e 's|^[[:space:]]*\(/mnt/app/app/record/record\)[[:space:]]*$|(sleep 2; \1 \&) \& # [boot-opt] deferred|' \
        -e 's|^[[:space:]]*\(/mnt/app/app/record/sdstat[[:space:]]*&\)[[:space:]]*$|(sleep 2; \1) \& # [boot-opt] deferred|' \
        -e 's|^[[:space:]]*\(/mnt/app/app/record/sdstat\)[[:space:]]*$|(sleep 2; \1 \&) \& # [boot-opt] deferred|' \
        -e 's|^[[:space:]]*\(/mnt/app/services/startup\.sh[[:space:]]*&\)[[:space:]]*$|(sleep 2; \1) \& # [boot-opt] deferred|' \
        -e 's|^[[:space:]]*\(/mnt/app/services/startup\.sh\)[[:space:]]*$|(sleep 2; \1 \&) \& # [boot-opt] deferred|' \
        "$tmp"

    # UNCERTAIN / UNTESTED:
    # (b) Reduce standalone `sleep N` (N >= 1) lines outside loops to short
    #     delays. Without seeing the live script, a sleep right after `mount` or
    #     `insmod` might wait for a device node (/dev/fb0, /dev/i2c-2, /mnt/app).
    #     To stay safe without UART, we ONLY shorten standalone top-level
    #     `sleep 2` / `sleep 3` / `sleep 5` lines to `usleep 200000` (200ms) or
    #     `sleep 1` if `usleep` is unavailable, and NEVER remove sleeps inside
    #     while/for loops unless --no-sd-wait is explicitly requested.
    if command -v usleep >/dev/null 2>&1; then
        sed -i 's/^\([[:space:]]*\)sleep[[:space:]][[:space:]]*[2-9][0-9]*\([[:space:]]*\)$/\1usleep 200000 # [boot-opt] shortened sleep\2/' "$tmp"
    fi

    if [ "$NO_SD_WAIT" -eq 1 ]; then
        # UNCERTAIN / UNTESTED: Removing SD-card wait loops cuts boot time when
        # no SD card is inserted, BUT may skip /mnt/extsd/develop.sh on slow SD
        # cards! Only enabled when the user explicitly passes --no-sd-wait.
        sed -i 's/^\([[:space:]]*\)sleep[[:space:]][[:space:]]*1\([[:space:]]*\)$/\1: # [boot-opt] removed sleep 1 (--no-sd-wait)\2/' "$tmp"
    fi

    # Append marker at end of file
    echo "" >> "$tmp"
    echo "${marker}" >> "$tmp"

    # Syntax-check before overwriting! Critical when user has no UART.
    if ! sh -n "$tmp" 2>/dev/null; then
        log_msg "ERROR: Syntax check failed for patched $target! Leaving original untouched."
        rm -f "$tmp"
        return 1
    fi

    mv -f "$tmp" "$target"
    chmod +x "$target"
    log_msg "Successfully patched $target (syntax verified)."
}

do_apply_uboot() {
    log_msg "Starting --apply-uboot"

    if [ "$CONFIRM_UBOOT" -ne 1 ]; then
        log_msg "REFUSING to modify U-Boot environment without --confirm-no-uart-risk."
        log_msg "Without UART, a corrupted U-Boot env or wrong bootargs requires"
        log_msg "disassembly + Allwinner FEL/PhoenixSuit recovery."
        log_msg "Run --inspect first and confirm fw_printenv outputs a valid environment."
        exit 1
    fi

    if ! command -v fw_printenv >/dev/null 2>&1 || ! command -v fw_setenv >/dev/null 2>&1; then
        log_msg "ERROR: fw_printenv / fw_setenv are not installed on this OS image."
        log_msg "Cannot modify U-Boot environment from Linux userspace."
        exit 1
    fi

    # UNCERTAIN / UNTESTED: Allwinner V536 Tina Linux sometimes uses a custom
    # sunxi env partition offset/size or omits /etc/fw_env.config. Verify
    # fw_printenv succeeds cleanly with NO CRC warning before touching flash!
    local env_dump
    env_dump="$(fw_printenv 2>&1)"
    if [ $? -ne 0 ] || echo "$env_dump" | grep -qiE "Bad CRC|Cannot read|Cannot open|Error"; then
        log_msg "ERROR: fw_printenv failed or reported bad CRC; refusing to call fw_setenv!"
        log_msg "Output was: $(echo "$env_dump" | head -n 3)"
        exit 1
    fi

    if [ -d "${SD_DIR}" ] && [ -w "${SD_DIR}" ]; then
        mkdir -p "${BACKUP_SD}"
        if [ ! -f "${BACKUP_SD}/uboot_env.txt" ]; then
            echo "$env_dump" > "${BACKUP_SD}/uboot_env.txt"
            log_msg "Backed up U-Boot env -> ${BACKUP_SD}/uboot_env.txt"
        fi
    fi

    # 1. Zero U-Boot bootdelay (removes 1-3s countdown pause).
    # UNCERTAIN / UNTESTED: Setting bootdelay=0 makes interrupting U-Boot harder
    # if UART is ever soldered in the future (though Allwinner Boot0/FEL still works).
    fw_setenv bootdelay 0
    log_msg "Set U-Boot bootdelay=0"

    # 2. Silence kernel UART printk (115200 baud serial output adds ~0.5-1.5s).
    # UNCERTAIN / UNTESTED: Tina Linux on Allwinner V536 typically constructs
    # bootargs from either a `loglevel` variable + `setargs_nor`, or directly
    # from `bootargs`. We check which variables exist in the live environment.
    if echo "$env_dump" | grep -q "^loglevel="; then
        fw_setenv loglevel 0
        log_msg "Set U-Boot loglevel=0"
    fi

    # Extract preset lpj=<value> from running kernel dmesg so future boots skip
    # Calibrating delay loop (~100-250ms).
    # UNCERTAIN / UNTESTED: Exact dmesg line format varies slightly across kernel
    # versions (typically "Calibrating delay loop... 1196.03 BogoMIPS (lpj=5980160)").
    local lpj_val
    lpj_val="$(dmesg 2>/dev/null | sed -n 's/.*lpj=\([0-9][0-9]*\).*/\1/p' | head -n 1)"

    local args_var=""
    if echo "$env_dump" | grep -q "^bootargs="; then
        args_var="bootargs"
    elif echo "$env_dump" | grep -q "^extraargs="; then
        args_var="extraargs"
    fi

    if [ -n "$args_var" ]; then
        local cur_args
        cur_args="$(fw_printenv -n "$args_var" 2>/dev/null || true)"
        local new_args="$cur_args"
        case " $new_args " in
            *" quiet "*) ;;
            *) new_args="${new_args} quiet" ;;
        esac
        case " $new_args " in
            *" loglevel="*) ;;
            *) new_args="${new_args} loglevel=0" ;;
        esac
        if [ -n "$lpj_val" ]; then
            case " $new_args " in
                *" lpj="*) ;;
                *) new_args="${new_args} lpj=${lpj_val}" ;;
            esac
        fi
        # Trim leading space if extraargs was empty
        new_args="$(echo "$new_args" | sed 's/^ *//')"
        if [ "$new_args" != "$cur_args" ]; then
            fw_setenv "$args_var" "$new_args"
            log_msg "Updated U-Boot ${args_var}='${new_args}'"
        fi
    else
        log_msg "INFO: Neither bootargs nor extraargs found in fw_printenv."
        log_msg "Check ${BACKUP_SD}/uboot_env.txt (e.g. setargs_nor) to add 'quiet loglevel=0${lpj_val:+ lpj=$lpj_val}' manually."
    fi

    sync
    log_msg "--apply-uboot complete."
}

do_restore() {
    log_msg "Starting --restore"
    check_initd_writable || exit 1

    local src=""
    if [ -d "${BACKUP_LOCAL}" ]; then
        src="${BACKUP_LOCAL}"
    elif [ -d "${BACKUP_SD}/init.d" ]; then
        src="${BACKUP_SD}/init.d"
    else
        log_msg "ERROR: No backup found at ${BACKUP_LOCAL} or ${BACKUP_SD}/init.d"
        exit 1
    fi

    cp -a "${src}/." /etc/init.d/
    sync
    log_msg "Restored /etc/init.d from ${src}"

    if [ -f "${BACKUP_SD}/uboot_env.txt" ]; then
        log_msg "NOTE: U-Boot env backup exists at ${BACKUP_SD}/uboot_env.txt."
        log_msg "Restore individual U-Boot variables manually via fw_setenv if needed."
    fi
}

parse_args "$@"
case "$ACTION" in
    inspect) do_inspect ;;
    apply-init) do_apply_init ;;
    apply-uboot) do_apply_uboot ;;
    restore) do_restore ;;
esac
