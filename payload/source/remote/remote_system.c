/* The system update over RF, the remote's side: remote_system.h */
#include "remote_system.h"
#include "remote_blob.h"
#include "remote_power.h"
#include "remote_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#define SYS_DIR         "/mnt/data/kernel6"
/* in RAM: flash is written once, by the unpacking, and does not hold up the transfer */
#define SYS_PART        "/tmp/remote_system.part"
#define SYS_PART_OLD    SYS_DIR "/system.part"
#define SYS_NEW         SYS_DIR "/system.new"
#define SYS_BUSYBOX     SYS_DIR "/busybox"
#define SYS_UNCONFIRMED SYS_DIR "/rootfs.unconfirmed"
#define SYS_BY_RF       SYS_DIR "/system.rf"
#define SYS_CONFIRM_MS  (10u * 60u * 1000u)
/* besides the unpacked files: the previous kernel (3 MB at most), the settings */
#define SYS_ROOM_BYTES  (6u * 1024u * 1024u)

/* RAM left to remote_ui and the installer while the bundle is in /tmp */
#define SYS_RAM_BYTES   (12u * 1024u * 1024u)

static bool s_unconfirmed;
static uint64_t s_start_ms;
static uint8_t s_part_fmt;

static const char *sys_part_name(uint8_t fmt) {
    switch (fmt) {
    case RF_SYS_PART_MD5SUMS:    return "MD5SUMS";
    case RF_SYS_PART_INSTALL_SH: return "install.sh";
    case RF_SYS_PART_LAYOUT_SH:  return "layout.sh";
    case RF_SYS_PART_USB_GADGET: return "usb_gadget.sh";
    case RF_SYS_PART_INIT:       return "init";
    case RF_SYS_PART_UIMAGE:     return "uImage";
    case RF_SYS_PART_ROOTFS:     return "rootfs.sqfs";
    default:                     return NULL;
    }
}

static bool sys_part_exec(uint8_t fmt) {
    return fmt == RF_SYS_PART_INSTALL_SH || fmt == RF_SYS_PART_LAYOUT_SH ||
           fmt == RF_SYS_PART_USB_GADGET || fmt == RF_SYS_PART_INIT;
}

static uint64_t ram_available(void) {
    unsigned long kb = 0;
    char line[96];
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return 0;
    while (fgets(line, sizeof(line), f) && sscanf(line, "MemAvailable: %lu", &kb) != 1) {}
    fclose(f);
    return (uint64_t)kb * 1024;
}

/* U-Boot-NG starts this remote: it is in the UBI volume "kernel" (the same test as the bundle's
 * install.sh). Without it, a remote whose kernel write was cut needs a serial cable. */
static bool has_uboot_ng(void) {
    for (int i = 0; i < 16; i++) {
        char path[48], name[16] = "", head[42] = "";
        snprintf(path, sizeof(path), "/sys/class/ubi/ubi0_%d/name", i);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        bool kernel = fgets(name, sizeof(name), f) && strcmp(name, "kernel\n") == 0;
        fclose(f);
        if (!kernel) continue;
        snprintf(path, sizeof(path), "/dev/ubi0_%d", i);
        if (!(f = fopen(path, "r"))) return false;
        size_t n = fread(head, 1, sizeof(head), f);   /* a uImage header, its name at 32 */
        fclose(f);
        return n == sizeof(head) && memcmp(head + 32, "U-Boot-NG ", 10) == 0;
    }
    return false;
}

static uint8_t accept_system(uint8_t fmt, uint32_t size, uint32_t crc) {
    (void)crc;
    struct utsname un;
    if (fmt != RF_BLOB_FMT_TAR || uname(&un) != 0 || strncmp(un.release, "6.", 2) != 0 ||
        access(SYS_DIR "/init", F_OK) != 0)
        return RF_BLOB_BAD_KIND;
    if (!has_uboot_ng()) return RF_BLOB_NO_UBOOTNG;
    if (access(SYS_UNCONFIRMED, F_OK) == 0) return RF_BLOB_BUSY;
    /* the restart at the end switches a remote on battery off, and a kernel write must not be cut */
    if (!remote_on_external_power()) return RF_BLOB_NO_POWER;
    struct statvfs sv;
    if (statvfs(SYS_DIR, &sv) != 0 ||
        (uint64_t)sv.f_bavail * sv.f_frsize < (uint64_t)size + SYS_ROOM_BYTES)
        return RF_BLOB_NO_SPACE;
    /* flash gets the whole bundle, unpacked; /tmp has a part of it already on a resume */
    uint32_t left = size - remote_blob_held();
    if (statvfs("/tmp", &sv) != 0 || (uint64_t)sv.f_bavail * sv.f_frsize < left ||
        ram_available() < (uint64_t)left + SYS_RAM_BYTES)
        return RF_BLOB_NO_SPACE;
    return RF_BLOB_OK;
}

static uint8_t install_system(const char *path, uint8_t *detail) {
    if (!remote_on_external_power()) return RF_BLOB_NO_POWER; /* taken off the cradle meanwhile */
    char cmd[512];
    snprintf(cmd, sizeof(cmd),
             "rm -rf " SYS_NEW " && mkdir " SYS_NEW " && " SYS_BUSYBOX " tar -xf %s -C " SYS_NEW
             " && sh " SYS_NEW "/install.sh check " SYS_NEW, path);
    int rc = system(cmd);
    if (rc != 0) {
        *detail = rc != -1 && WIFEXITED(rc) ? (uint8_t)WEXITSTATUS(rc) : 0xFF;
        if (system("rm -rf " SYS_NEW) != 0) printf("[!] System update: " SYS_NEW " not removed\n");
        return RF_BLOB_INSTALL_FAILED;
    }
    printf("[*] System update from the Hub: checked, installing\n");
    fflush(stdout);
    /* after this function's ACK, in a session of its own: it ends with a restart */
    rc = system("(sleep 3; [ -x /data/safe_reboot.sh ] && export SYS_REBOOT=/data/safe_reboot.sh; "
                "exec " SYS_BUSYBOX " setsid sh " SYS_NEW "/install.sh apply " SYS_NEW
                ") >/data/system_update.log 2>&1 &");
    return rc == 0 ? RF_BLOB_OK : RF_BLOB_INSTALL_FAILED;
}

static uint8_t sys_part_preflight(void) {
    struct utsname un;
    if (uname(&un) != 0 || strncmp(un.release, "6.", 2) != 0 ||
        access(SYS_DIR "/init", F_OK) != 0)
        return RF_BLOB_BAD_KIND;
    if (!has_uboot_ng()) return RF_BLOB_NO_UBOOTNG;
    if (access(SYS_UNCONFIRMED, F_OK) == 0) return RF_BLOB_BUSY;
    if (!remote_on_external_power()) return RF_BLOB_NO_POWER;
    return RF_BLOB_OK;
}

static uint8_t accept_system_part(uint8_t fmt, uint32_t size, uint32_t crc) {
    (void)crc;
    if (fmt != RF_SYS_PART_APPLY && !sys_part_name(fmt)) return RF_BLOB_BAD_KIND;
    uint8_t pre = sys_part_preflight();
    if (pre != RF_BLOB_OK) return pre;
    if (fmt == RF_SYS_PART_APPLY) {
        if (size > 64) return RF_BLOB_TOO_LARGE;
        s_part_fmt = fmt;
        return RF_BLOB_OK;
    }
    struct statvfs sv;
    uint32_t left = size > remote_blob_held() ? size - remote_blob_held() : 0;
    if (statvfs(SYS_DIR, &sv) != 0 ||
        (uint64_t)sv.f_bavail * sv.f_frsize < (uint64_t)left + SYS_ROOM_BYTES)
        return RF_BLOB_NO_SPACE;
    /* Fresh staging dir on the first file (MD5SUMS) so leftovers from an earlier aborted run go */
    if (fmt == RF_SYS_PART_MD5SUMS && remote_blob_held() == 0) {
        if (system("rm -rf " SYS_NEW " && mkdir -p " SYS_NEW) != 0) return RF_BLOB_NO_SPACE;
    } else if (mkdir(SYS_NEW, 0755) != 0 && access(SYS_NEW, W_OK) != 0) {
        return RF_BLOB_NO_SPACE;
    }
    s_part_fmt = fmt;
    return RF_BLOB_OK;
}

static uint8_t install_system_part(const char *path, uint8_t *detail) {
    if (!remote_on_external_power()) return RF_BLOB_NO_POWER;
    if (s_part_fmt == RF_SYS_PART_APPLY) {
        unlink(path);
        char cmd[512];
        snprintf(cmd, sizeof(cmd), "sh " SYS_NEW "/install.sh check " SYS_NEW);
        int rc = system(cmd);
        if (rc != 0) {
            *detail = rc != -1 && WIFEXITED(rc) ? (uint8_t)WEXITSTATUS(rc) : 0xFF;
            if (system("rm -rf " SYS_NEW) != 0) printf("[!] System update: " SYS_NEW " not removed\n");
            return RF_BLOB_INSTALL_FAILED;
        }
        printf("[*] Multi-part system update from the Hub: checked, installing\n");
        fflush(stdout);
        rc = system("(sleep 3; [ -x /data/safe_reboot.sh ] && export SYS_REBOOT=/data/safe_reboot.sh; "
                    "exec " SYS_BUSYBOX " setsid sh " SYS_NEW "/install.sh apply " SYS_NEW
                    ") >/data/system_update.log 2>&1 &");
        return rc == 0 ? RF_BLOB_OK : RF_BLOB_INSTALL_FAILED;
    }
    const char *name = sys_part_name(s_part_fmt);
    if (!name) return RF_BLOB_BAD_KIND;
    char dst[128];
    snprintf(dst, sizeof(dst), SYS_NEW "/%s", name);
    if (sys_part_exec(s_part_fmt)) chmod(path, 0755);
    if (rename(path, dst) != 0) return RF_BLOB_NO_SPACE;
    return RF_BLOB_OK;
}

static const remote_blob_kind_t s_kind = {
    .kind = RF_BLOB_KIND_SYSTEM,
    .path = SYS_PART,
    .accept = accept_system,
    .install = install_system,
    .stream = false,
};
static const remote_blob_kind_t s_kind_part = {
    .kind = RF_BLOB_KIND_SYSTEM_PART,
    .path = SYS_NEW "/.part",
    .accept = accept_system_part,
    .install = install_system_part,
    .stream = false,
};

void remote_system_init(void) {
    unlink(SYS_PART); /* of an earlier run: its chunk list is gone, it cannot be resumed */
    unlink(SYS_PART_OLD);
    s_unconfirmed = access(SYS_BY_RF, F_OK) == 0 && access(SYS_UNCONFIRMED, F_OK) == 0;
    /* system.new of a refused or cut install, from before this boot (a running install.sh apply
     * changes it after the boot) */
    struct stat st;
    struct sysinfo si;
    if (stat(SYS_NEW, &st) == 0 && sysinfo(&si) == 0 && st.st_mtime < time(NULL) - si.uptime &&
        system("rm -rf " SYS_NEW) != 0)
        printf("[!] System update: " SYS_NEW " not removed\n");
    /* confirmed by something else (the USB installer), or a cut after the confirm's first sync:
     * a later unconfirmed update would write this kernel.old back next to a newer root file system */
    if (access(SYS_UNCONFIRMED, F_OK) != 0 && access(SYS_DIR "/rootfs.sqfs.new", F_OK) != 0 &&
        access(SYS_DIR "/rootfs.sqfs.staged", F_OK) != 0 && access(SYS_NEW, F_OK) != 0 &&
        (access(SYS_DIR "/kernel.old", F_OK) == 0 || access(SYS_BY_RF, F_OK) == 0)) {
        unlink(SYS_DIR "/kernel.old");
        unlink(SYS_DIR "/kernel.old.md5");
        unlink(SYS_BY_RF);
        sync();
    }
    s_start_ms = get_monotonic_ms();
    remote_blob_register(&s_kind);
    remote_blob_register(&s_kind_part);
}

void remote_system_tick(uint64_t now_ms) {
    if (!s_unconfirmed) return;
    if (g_last_hub_frame_ms) {
        s_unconfirmed = false;
        /* the mark first: without it a kernel.old left by a cut is never written back */
        unlink(SYS_UNCONFIRMED);
        sync();
        unlink(SYS_DIR "/kernel.old");
        unlink(SYS_DIR "/kernel.old.md5");
        unlink(SYS_BY_RF);
        sync();
        printf("[+] The system from the last update works: confirmed\n");
    } else if (now_ms - s_start_ms > SYS_CONFIRM_MS && remote_on_external_power()) {
        s_unconfirmed = false;
        printf("[-] No Hub since the system update: restarting into the previous system\n");
        fflush(stdout);
        if (system("if [ -x /data/safe_reboot.sh ]; then /data/safe_reboot.sh; else reboot; fi >/dev/null 2>&1 &") != 0)
            printf("[-] The restart did not start\n");
    }
}
