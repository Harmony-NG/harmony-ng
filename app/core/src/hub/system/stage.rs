//! Room preparation, firmware extraction, and system staging for Linux 6.18
//! (`docs/APP_TOOLS_CONTRACTS.md` §7.3.3 `M3.4 make_room`, `M3.5 stage_system`;
//! ported from `tools/install_kernel6.py`).
//!
//! Uses [`crate::squashfs`] to read Logitech's Bluetooth PSKEY firmware files
//! out of a stock `root.bin` backup without external archive tools, and uses
//! [`crate::hub::stock_export::Remote`] with [`crate::ssh::Limits`] so every
//! command runs against deterministic fake-Hub fixtures in CI.
//!
//! No kernel flash write happens here (`write_kernel` and `restart_wait` belong
//! to the following M3 PR).

use std::time::Duration;

use md5::{Digest, Md5};
use serde::Serialize;
use thiserror::Error;

use crate::hub::stock_export::{Remote, SshError};
use crate::hub::system::backup::{
    cleanup_limits, hex_lower, parse_md5_token, set_led, step_limits,
};
use crate::hub::system::{
    free_kb, kernel_tag, size_walk_cmd, SystemError, LED_WRITING, REDEPLOYABLE, RESCUE_SCRIPTS,
    STOCK_COPIES, STOCK_ERA, STOCK_UNUSED_PKG,
};
use crate::output::Output;
use crate::squashfs::{self, ImageError, STOCK_FIRMWARE};
use crate::ssh::{quote, Limits};

/// Removes stock-era binaries in `/data/harmony/bin` except Dropbear/SSH/SCP,
/// which the stock Hub still needs until the Linux 6.18 kernel is written.
pub const STOCK_ERA_BIN_CMD: &str =
    "for f in /data/harmony/bin/*; do case \"${f##*/}\" in dropbear*|scp|ssh) ;; \
     *) rm -rf \"$f\" ;; esac; done; true";

/// Removes non-executable overlay copies of stock programs that pre-4.x
/// Harmony-NG releases created in `/data`.
pub const STOCK_COPIES_RM_CMD: &str =
    "for p in /usr/bin/hal /usr/sbin/bluetoothd /usr/bin/dbus-daemon /usr/bin/watchdog \
     /opt/luaworks/luaworks; do [ -f \"$p\" ] && [ ! -x \"$p\" ] && rm -f \"$p\"; done; true";

const QUICK_TIMEOUT: Duration = Duration::from_secs(30);
const UPLOAD_TIMEOUT: Duration = Duration::from_secs(900);
const KERNEL_INCOMPLETE_MARK: &str = "/tmp/harmony_kernel_incomplete";

/// Default limits for staging operations (15 min overall, non-cancelled).
pub fn default_limits() -> Limits<'static> {
    Limits {
        timeout: UPLOAD_TIMEOUT,
        cancelled: &|| false,
    }
}

/// Errors returned by `hub::system::stage`.
#[derive(Debug, Error)]
pub enum StageError {
    #[error(transparent)]
    System(#[from] SystemError),

    #[error(transparent)]
    Ssh(#[from] SshError),

    #[error(transparent)]
    Image(#[from] ImageError),

    #[error("free space on {path} could not be measured; nothing was staged")]
    FreeSpaceUnknown { path: String },

    #[error("file count on /data could not be measured; nothing was changed")]
    FileSizeUnknown,

    #[error("not enough space on {path}: need {need_kb} KB, have {free_kb} KB")]
    NoRoom {
        path: String,
        need_kb: u64,
        free_kb: u64,
        removed: Vec<String>,
        kernel_incomplete: bool,
    },

    #[error("upload to {path} failed (exit status {status:?})")]
    UploadFailed { path: String, status: Option<u32> },

    #[error("checksum mismatch after uploading {path}")]
    Md5Mismatch { path: String },

    #[error("remote command failed: {0}")]
    CommandFailed(&'static str),

    #[error("missing required rescue script: {0}")]
    MissingScript(&'static str),

    #[error("root file system image is empty")]
    EmptyRootfs,
}

/// Result of inspecting previously staged files (`prepare_staged`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct StagedState {
    pub rootfs_staged: bool,
    pub stale: Vec<String>,
    pub stale_kb: u64,
}

impl StagedState {
    /// Free space including stale files that [`stage_system`] removes first.
    pub fn room_kb(&self, free: Option<u64>) -> Option<u64> {
        free.map(|f| f.saturating_add(self.stale_kb))
    }
}

/// Inputs for [`make_room`].
#[derive(Debug, Clone)]
pub struct RoomPlan<'a> {
    pub data_top: &'a str,
    pub need_kb: u64,
    pub stale_kb: u64,
    pub prefix: &'a str,
    pub first_cmd: Option<&'a str>,
    pub always: &'a [&'a str],
    pub if_short: &'a [&'a str],
}

/// Summary of what [`make_room`] removed and how much space remained.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct RoomOutcome {
    pub free_kb: u64,
    pub removed: Vec<String>,
    pub ran_first: bool,
}

/// Inputs for [`stage_system`].
#[derive(Debug, Clone)]
pub struct StageRequest<'a> {
    pub kernel6_dir: &'a str,
    pub data_top: &'a str,
    pub has_uboot_ng: bool,
    pub kernel_uimage_header: &'a [u8],
    pub rootfs: &'a [u8],
    /// Rescue scripts `(filename, contents)` required when `!has_uboot_ng`.
    /// CRLF line endings are normalized to LF before upload.
    pub rescue_scripts: &'a [(&'a str, &'a [u8])],
    /// Optional static BusyBox for the fallback boot when `!has_uboot_ng`.
    pub rescue_busybox: Option<&'a [u8]>,
}

/// Outcome of the optional fallback-boot BusyBox step.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum BusyboxState {
    SkippedUbootNg,
    Missing,
    Reused,
    Staged,
    DeferredNoRoom,
    DeferredFailed,
}

/// Verified result of [`stage_system`].
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct StageOutcome {
    pub rootfs_staged: bool,
    pub rootfs_reused: bool,
    pub scripts_staged: Vec<String>,
    pub kernel_tag: Option<String>,
    pub busybox: BusyboxState,
}

impl Output for StageOutcome {
    fn render_text(&self) -> String {
        let root_state = if self.rootfs_reused {
            "reused"
        } else {
            "staged"
        };
        let tag = self.kernel_tag.as_deref().unwrap_or("none");
        format!(
            "rootfs: {root_state} (kernel_tag={tag})\nscripts: {}\nbusybox: {:?}",
            self.scripts_staged.len(),
            self.busybox
        )
    }
}

/// KiB required to stage `rootfs_len` bytes (32 KiB when already staged).
pub fn need_kb(rootfs_len: u64, rootfs_staged: bool) -> u64 {
    if rootfs_staged {
        32
    } else {
        rootfs_len / 1024 + 256
    }
}

/// KiB required to stage the optional fallback-boot BusyBox.
pub fn busybox_kb(busybox_len: u64) -> u64 {
    busybox_len / 1024 + 64
}

/// Parse `ls -ld` output from [`crate::hub::system::file_walk_cmd`] and return
/// the largest `count` files outside `exclude_prefixes` as `(kib, path)`.
pub fn parse_largest_files(
    ls_out: &str,
    exclude_prefixes: &[&str],
    count: usize,
) -> Vec<(u64, String)> {
    let mut files = Vec::new();
    for line in ls_out.lines() {
        let mut fields = line.split_whitespace();
        let (
            Some(_mode),
            Some(_links),
            Some(_owner),
            Some(_group),
            Some(size_s),
            Some(_m),
            Some(_d),
            Some(_t),
        ) = (
            fields.next(),
            fields.next(),
            fields.next(),
            fields.next(),
            fields.next(),
            fields.next(),
            fields.next(),
            fields.next(),
        )
        else {
            continue;
        };
        let Some(path) = fields.next() else {
            continue;
        };
        let Ok(size) = size_s.parse::<u64>() else {
            continue;
        };
        if exclude_prefixes
            .iter()
            .any(|p| path == *p || path.starts_with(&format!("{p}/")))
        {
            continue;
        }
        files.push((size.div_ceil(1024), path.to_owned()));
    }
    files.sort_by(|a, b| b.0.cmp(&a.0).then_with(|| a.1.cmp(&b.1)));
    files.truncate(count);
    files
}

/// Shell command to copy the stock Bluetooth PSKEY firmware files from
/// `/lib/firmware` into `target_dir` on a stock 2.6.31 Hub.
pub fn copy_stock_firmware_cmd(target_dir: &str) -> String {
    let dst = quote(target_dir);
    let srcs = STOCK_FIRMWARE
        .iter()
        .map(|name| quote(&format!("/lib/firmware/{name}")))
        .collect::<Vec<_>>()
        .join(" ");
    format!("mkdir -p {dst} && cp {srcs} {dst}/")
}

/// Extract all three [`STOCK_FIRMWARE`] PSKEY files from Logitech's `root.bin`
/// SquashFS 4.0 old-LZMA image (`hng_core::squashfs`).
pub fn extract_stock_firmware(root_bin: &[u8]) -> Result<Vec<(String, Vec<u8>)>, StageError> {
    let image = squashfs::Image::open(root_bin)?;
    let mut out = Vec::with_capacity(STOCK_FIRMWARE.len());
    for name in STOCK_FIRMWARE {
        let data = image.read(&format!("lib/firmware/{name}"))?;
        out.push((name.to_owned(), data));
    }
    Ok(out)
}

/// Upload `data` to `remote_path` via `cat >` (never `scp`) and verify its MD5
/// on the Hub. If uploading a temporary `.new` file fails after starting, the
/// caller handles cleanup with [`cleanup_limits`].
pub fn push_verified(
    remote: &mut dyn Remote,
    data: &[u8],
    remote_path: &str,
    limits: &Limits,
) -> Result<String, StageError> {
    let cmd = format!("cat > {}", quote(remote_path));
    let out = remote.exec(&cmd, data, &step_limits(limits, UPLOAD_TIMEOUT))?;
    if !out.success() {
        return Err(StageError::UploadFailed {
            path: remote_path.to_owned(),
            status: out.status,
        });
    }
    let expected = hex_lower(&Md5::digest(data));
    let md5_cmd = format!("md5sum {}", quote(remote_path));
    let md5_out = remote.exec(&md5_cmd, b"", &step_limits(limits, QUICK_TIMEOUT))?;
    if !md5_out.success() {
        return Err(StageError::Md5Mismatch {
            path: remote_path.to_owned(),
        });
    }
    let got = parse_md5_token(&md5_out.stdout_text());
    if got.as_deref() != Some(expected.as_str()) {
        return Err(StageError::Md5Mismatch {
            path: remote_path.to_owned(),
        });
    }
    Ok(expected)
}

fn push_temp_verified(
    remote: &mut dyn Remote,
    data: &[u8],
    temp_path: &str,
    limits: &Limits,
) -> Result<String, StageError> {
    let res = push_verified(remote, data, temp_path, limits);
    if res.is_err() {
        // Always attempt cleanup with an uncancelled budget: a mid-transfer
        // cancel, timeout, or disconnect may already have written part of temp_path.
        let rm = format!("rm -f {}; true", quote(temp_path));
        let _ = remote.exec(&rm, b"", &cleanup_limits());
    }
    res
}

/// Upload any missing [`STOCK_FIRMWARE`] files into `target_dir`, extracting
/// them from `root_bin` (`hng_core::squashfs`) only when at least one is missing.
/// Returns the number of files uploaded.
pub fn push_missing_firmware(
    remote: &mut dyn Remote,
    target_dir: &str,
    root_bin: &[u8],
    limits: &Limits,
) -> Result<usize, StageError> {
    let quick = step_limits(limits, QUICK_TIMEOUT);
    let mkdir = format!("mkdir -p {}", quote(target_dir));
    if !remote.exec(&mkdir, b"", &quick)?.success() {
        return Err(StageError::CommandFailed("mkdir firmware dir"));
    }
    let ls_cmd = format!("ls {} 2>/dev/null; true", quote(target_dir));
    let have_out = remote.exec(&ls_cmd, b"", &quick)?;
    let have_text = have_out.stdout_text();
    let have: Vec<&str> = have_text.split_whitespace().collect();
    let missing: Vec<&str> = STOCK_FIRMWARE
        .iter()
        .copied()
        .filter(|name| !have.contains(name))
        .collect();
    if missing.is_empty() {
        return Ok(0);
    }
    let image = squashfs::Image::open(root_bin)?;
    let mut added = 0;
    for name in missing {
        let data = image.read(&format!("lib/firmware/{name}"))?;
        let dst = format!("{target_dir}/{name}");
        push_verified(remote, &data, &dst, limits)?;
        added += 1;
    }
    Ok(added)
}

/// Inspect `kernel6_dir` for an already-staged matching `rootfs.sqfs` and any
/// stale files that [`stage_system`] will remove before uploading.
///
/// On Hubs with U-Boot-NG (`has_uboot_ng == true`), an old fallback-boot
/// `busybox` is also counted as stale (matching upstream `install_kernel6.py`).
pub fn prepare_staged(
    remote: &mut dyn Remote,
    kernel6_dir: &str,
    rootfs: &[u8],
    has_uboot_ng: bool,
    limits: &Limits,
) -> Result<StagedState, StageError> {
    let quick = step_limits(limits, QUICK_TIMEOUT);
    let want_md5 = hex_lower(&Md5::digest(rootfs));
    let check_cmd = format!(
        "md5sum {} 2>/dev/null; true",
        quote(&format!("{kernel6_dir}/rootfs.sqfs"))
    );
    let have_out = remote.exec(&check_cmd, b"", &quick)?;
    let rootfs_staged =
        parse_md5_token(&have_out.stdout_text()).as_deref() == Some(want_md5.as_str());

    let mut names = vec!["rootfs.sqfs.new", "rootfs.sqfs.failed", "busybox.new"];
    if !rootfs_staged {
        names.push("rootfs.sqfs");
    }
    if has_uboot_ng {
        names.push("busybox");
    }
    let stale: Vec<String> = names.iter().map(|n| format!("{kernel6_dir}/{n}")).collect();
    let quoted = stale.iter().map(|p| quote(p)).collect::<Vec<_>>().join(" ");
    let size_cmd = format!(
        "for f in {quoted}; do [ -f \"$f\" ] && ls -ld \"$f\"; done 2>/dev/null | \
         awk '{{ if ($NF ~ /busybox(\\.new)?$/) s += $5 / 2; else s += $5 }} \
         END {{ print int(s / 1024) }}'; true"
    );
    let size_out = remote.exec(&size_cmd, b"", &quick)?;
    let stale_kb = size_out.stdout_text().trim().parse::<u64>().unwrap_or(0);

    Ok(StagedState {
        rootfs_staged,
        stale,
        stale_kb,
    })
}

/// Check whether a stock 2.6.31 Hub's `/data` partition has enough estimated
/// room (`free + stale_kb + removable_kb / 2 >= need_kb`) before stopping
/// services or deleting anything (`tools/install_kernel6.py: from_stock_room`).
pub fn check_stock_room(
    remote: &mut dyn Remote,
    need_kb: u64,
    stale_kb: u64,
    limits: &Limits,
) -> Result<u64, StageError> {
    let free = free_kb(remote, "/data", limits)?
        .map(|f| f.saturating_add(stale_kb))
        .ok_or_else(|| StageError::FreeSpaceUnknown {
            path: "/data".to_owned(),
        })?;
    let mut removable = Vec::with_capacity(STOCK_ERA.len() + 1 + REDEPLOYABLE.len() + 1);
    removable.extend_from_slice(&STOCK_ERA);
    removable.push("/data/harmony/bin");
    removable.extend_from_slice(&REDEPLOYABLE);
    removable.extend_from_slice(&STOCK_UNUSED_PKG);

    let size_out = remote.exec(
        &size_walk_cmd(&removable, &STOCK_COPIES),
        b"",
        &step_limits(limits, QUICK_TIMEOUT),
    )?;
    let files_kb = size_out
        .stdout_text()
        .trim()
        .parse::<u64>()
        .map_err(|_| StageError::FileSizeUnknown)?;
    if free.saturating_add(files_kb / 2) < need_kb {
        return Err(StageError::NoRoom {
            path: "/data".to_owned(),
            need_kb,
            free_kb: free,
            removed: Vec::new(),
            kernel_incomplete: false,
        });
    }
    Ok(free)
}

fn kernel_incomplete(remote: &mut dyn Remote) -> bool {
    let cmd = format!("[ -e {KERNEL_INCOMPLETE_MARK} ] && echo y; true");
    remote
        .exec(&cmd, b"", &cleanup_limits())
        .is_ok_and(|o| o.stdout_text().trim() == "y")
}

/// Remove files listed in `plan` until `plan.data_top` has at least
/// `plan.need_kb` KiB free (including `plan.stale_kb`).
///
/// Refuses without deleting anything when free space cannot be measured.
pub fn make_room(
    remote: &mut dyn Remote,
    plan: &RoomPlan<'_>,
    limits: &Limits,
) -> Result<RoomOutcome, StageError> {
    let quick = step_limits(limits, QUICK_TIMEOUT);
    if free_kb(remote, plan.data_top, limits)?.is_none() {
        return Err(StageError::FreeSpaceUnknown {
            path: plan.data_top.to_owned(),
        });
    }

    let mut removed = Vec::new();
    let mut ran_first = false;
    if let Some(first) = plan.first_cmd {
        ran_first = true;
        if !remote.exec(first, b"", &quick)?.success() {
            return Err(StageError::CommandFailed("make_room first_cmd"));
        }
    }
    if !plan.always.is_empty() {
        let targets = plan
            .always
            .iter()
            .map(|p| quote(&format!("{}{p}", plan.prefix)))
            .collect::<Vec<_>>()
            .join(" ");
        let cmd = format!("rm -rf {targets}; true");
        let _ = remote.exec(&cmd, b"", &quick)?;
        for p in plan.always {
            removed.push((*p).to_owned());
        }
    }

    for path in plan.if_short {
        let cur = free_kb(remote, plan.data_top, limits)?.map(|f| f.saturating_add(plan.stale_kb));
        if cur.is_some_and(|f| f >= plan.need_kb) {
            break;
        }
        let target = format!("{}{path}", plan.prefix);
        let cmd = format!("rm -rf {}; true", quote(&target));
        let _ = remote.exec(&cmd, b"", &quick)?;
        removed.push((*path).to_owned());
    }

    let final_free =
        free_kb(remote, plan.data_top, limits)?.map(|f| f.saturating_add(plan.stale_kb));
    match final_free {
        None => Err(StageError::FreeSpaceUnknown {
            path: plan.data_top.to_owned(),
        }),
        Some(free) if free < plan.need_kb => {
            let incomplete = !removed.is_empty() && kernel_incomplete(remote);
            Err(StageError::NoRoom {
                path: plan.data_top.to_owned(),
                need_kb: plan.need_kb,
                free_kb: free,
                removed,
                kernel_incomplete: incomplete,
            })
        }
        Some(free) => Ok(RoomOutcome {
            free_kb: free,
            removed,
            ran_first,
        }),
    }
}

fn normalize_lf(bytes: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'\r' && bytes.get(i + 1) == Some(&b'\n') {
            out.push(b'\n');
            i += 2;
        } else {
            out.push(bytes[i]);
            i += 1;
        }
    }
    out
}

/// Stage `rootfs.sqfs`, its `rootfs.sqfs.kernel` CRC tag, and (when U-Boot-NG
/// is absent) the rescue scripts and optional fallback-boot BusyBox into
/// `req.kernel6_dir` (`docs/APP_TOOLS_CONTRACTS.md` §7.3.3 `M3.5 stage_system`).
pub fn stage_system(
    remote: &mut dyn Remote,
    req: &StageRequest<'_>,
    prepared: &StagedState,
    limits: &Limits,
) -> Result<StageOutcome, StageError> {
    if req.rootfs.is_empty() {
        return Err(StageError::EmptyRootfs);
    }
    if !req.has_uboot_ng {
        for script in RESCUE_SCRIPTS {
            if !req.rescue_scripts.iter().any(|(name, _)| *name == script) {
                return Err(StageError::MissingScript(script));
            }
        }
    }

    let quick = step_limits(limits, QUICK_TIMEOUT);
    set_led(remote, LED_WRITING, limits);

    let failed_mark = format!("{}/rootfs.sqfs.failed", req.kernel6_dir);
    let mut rm_list = vec![quote(&failed_mark)];
    for path in &prepared.stale {
        rm_list.push(quote(path));
    }
    let prep_cmd = format!(
        "mkdir -p {}; rm -f {}; true",
        quote(req.kernel6_dir),
        rm_list.join(" ")
    );
    if !remote.exec(&prep_cmd, b"", &quick)?.success() {
        return Err(StageError::CommandFailed("prepare kernel6 dir"));
    }

    let mut scripts_staged = Vec::new();
    if !req.has_uboot_ng {
        for script in RESCUE_SCRIPTS {
            let (_, raw) = req
                .rescue_scripts
                .iter()
                .find(|(name, _)| *name == script)
                .ok_or(StageError::MissingScript(script))?;
            let normalized = normalize_lf(raw);
            let dst = format!("{}/{script}", req.kernel6_dir);
            push_verified(remote, &normalized, &dst, limits)?;
            scripts_staged.push((*script).to_owned());
        }
        let chmod_cmd = format!("chmod 755 {}/*.sh", quote(req.kernel6_dir));
        if !remote.exec(&chmod_cmd, b"", &quick)?.success() {
            return Err(StageError::CommandFailed("chmod rescue scripts"));
        }
    }

    let tag = kernel_tag(req.kernel_uimage_header);
    let tag_path = format!("{}/rootfs.sqfs.kernel", req.kernel6_dir);
    let rootfs_dst = format!("{}/rootfs.sqfs", req.kernel6_dir);
    let rootfs_tmp = format!("{rootfs_dst}.new");

    if !prepared.rootfs_staged {
        push_temp_verified(remote, req.rootfs, &rootfs_tmp, limits)?;
        let finish_res = (|| -> Result<(), StageError> {
            if let Some(ref t) = tag {
                let write_tag = format!("echo {t} > {}", quote(&tag_path));
                if !remote.exec(&write_tag, b"", &quick)?.success() {
                    return Err(StageError::CommandFailed("write rootfs.sqfs.kernel"));
                }
            }
            let mv_cmd = format!("mv -f {} {}", quote(&rootfs_tmp), quote(&rootfs_dst));
            if !remote.exec(&mv_cmd, b"", &quick)?.success() {
                return Err(StageError::CommandFailed("rename rootfs.sqfs"));
            }
            Ok(())
        })();
        if let Err(err) = finish_res {
            let rm = format!("rm -f {}; true", quote(&rootfs_tmp));
            let _ = remote.exec(&rm, b"", &cleanup_limits());
            return Err(err);
        }
    } else if let Some(ref t) = tag {
        let write_tag = format!("echo {t} > {}", quote(&tag_path));
        if !remote.exec(&write_tag, b"", &quick)?.success() {
            return Err(StageError::CommandFailed("write rootfs.sqfs.kernel"));
        }
    }

    let busybox = if req.has_uboot_ng {
        BusyboxState::SkippedUbootNg
    } else if let Some(bb) = req.rescue_busybox {
        let bb_dst = format!("{}/busybox", req.kernel6_dir);
        let bb_tmp = format!("{bb_dst}.new");
        let want_md5 = hex_lower(&Md5::digest(bb));
        let have_cmd = format!("md5sum {} 2>/dev/null; true", quote(&bb_dst));
        let have = remote.exec(&have_cmd, b"", &quick)?;
        if parse_md5_token(&have.stdout_text()).as_deref() == Some(want_md5.as_str()) {
            BusyboxState::Reused
        } else if free_kb(remote, req.data_top, limits)?
            .is_some_and(|free| free < busybox_kb(bb.len() as u64))
        {
            BusyboxState::DeferredNoRoom
        } else {
            match push_temp_verified(remote, bb, &bb_tmp, limits) {
                Ok(_) => {
                    let finish = format!(
                        "chmod 755 {} && mv -f {} {}",
                        quote(&bb_tmp),
                        quote(&bb_tmp),
                        quote(&bb_dst)
                    );
                    if remote.exec(&finish, b"", &quick).is_ok_and(|o| o.success()) {
                        BusyboxState::Staged
                    } else {
                        let rm = format!("rm -f {}; true", quote(&bb_tmp));
                        let _ = remote.exec(&rm, b"", &cleanup_limits());
                        BusyboxState::DeferredFailed
                    }
                }
                Err(_) => BusyboxState::DeferredFailed,
            }
        }
    } else {
        BusyboxState::Missing
    };

    Ok(StageOutcome {
        rootfs_staged: true,
        rootfs_reused: prepared.rootfs_staged,
        scripts_staged,
        kernel_tag: tag,
        busybox,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::hub::stock_export::Output as Answer;
    use std::collections::BTreeMap;
    use std::io::Write;

    fn ok(out: &str) -> Answer {
        Answer {
            status: Some(0),
            stdout: out.as_bytes().to_vec(),
            stderr: Vec::new(),
        }
    }

    fn uimage_header(dcrc: [u8; 4]) -> [u8; 64] {
        let mut hdr = [0u8; 64];
        hdr[..4].copy_from_slice(&[0x27, 0x05, 0x19, 0x56]);
        hdr[24..28].copy_from_slice(&dcrc);
        hdr
    }

    fn sample_scripts() -> Vec<(&'static str, &'static [u8])> {
        vec![
            ("rc.sh", b"#!/bin/sh\r\necho rc\r\n"),
            ("udhcpc.sh", b"#!/bin/sh\necho dhcp\n"),
            ("modprobe.sh", b"#!/bin/sh\necho mod\n"),
            ("usb_gadget.sh", b"#!/bin/sh\necho usb\n"),
        ]
    }

    struct FakeHub {
        files: BTreeMap<String, Vec<u8>>,
        free_kb: Option<u64>,
        size_walk_out: &'static str,
        corrupt_md5_path: Option<String>,
        fail_upload_path: Option<String>,
        kernel_incomplete: bool,
        commands: Vec<String>,
    }

    impl FakeHub {
        fn new(free_kb: Option<u64>) -> Self {
            Self {
                files: BTreeMap::new(),
                free_kb,
                size_walk_out: "0\n",
                corrupt_md5_path: None,
                fail_upload_path: None,
                kernel_incomplete: false,
                commands: Vec::new(),
            }
        }
    }

    fn unquote_first(s: &str) -> Option<String> {
        let rest = s.strip_prefix('\'')?;
        let end = rest.find('\'')?;
        Some(rest[..end].to_owned())
    }

    impl Remote for FakeHub {
        fn exec(
            &mut self,
            command: &str,
            input: &[u8],
            _limits: &Limits,
        ) -> Result<Answer, SshError> {
            self.commands.push(command.to_owned());
            if command.contains("/sys/class/input/input0/led") {
                return Ok(ok(""));
            }
            if command.contains("df -k") {
                return match self.free_kb {
                    Some(free) => Ok(ok(&format!("{free} 10240\n"))),
                    None => Ok(ok("0 0\n")),
                };
            }
            if command.contains("awk '{ s += $5 }") {
                return Ok(ok(self.size_walk_out));
            }
            if command.contains("awk '{ if ($NF ~ /busybox") {
                return Ok(ok("128\n"));
            }
            if command.starts_with("[ -e /tmp/harmony_kernel_incomplete ]") {
                return Ok(ok(if self.kernel_incomplete { "y\n" } else { "" }));
            }
            if let Some(rest) = command.strip_prefix("cat > ") {
                let path = unquote_first(rest).unwrap_or_default();
                if self.fail_upload_path.as_deref() == Some(path.as_str()) {
                    return Ok(Answer {
                        status: Some(1),
                        ..Answer::default()
                    });
                }
                self.files.insert(path, input.to_vec());
                return Ok(ok(""));
            }
            if let Some(rest) = command.strip_prefix("md5sum ") {
                let path = unquote_first(rest).unwrap_or_default();
                if self.corrupt_md5_path.as_deref() == Some(path.as_str()) {
                    return Ok(ok(&format!("{}  {path}\n", "0".repeat(32))));
                }
                if let Some(data) = self.files.get(&path) {
                    let md5 = hex_lower(&Md5::digest(data));
                    return Ok(ok(&format!("{md5}  {path}\n")));
                }
                return Ok(ok(""));
            }
            if let Some(rest) = command
                .strip_prefix("mv -f ")
                .or_else(|| command.split_once("&& mv -f ").map(|(_, r)| r))
            {
                let src = unquote_first(rest).unwrap_or_default();
                let after = rest.strip_prefix(&format!("'{src}' ")).unwrap_or_default();
                let dst = unquote_first(after).unwrap_or_default();
                if let Some(data) = self.files.remove(&src) {
                    self.files.insert(dst, data);
                }
                return Ok(ok(""));
            }
            if let Some(rest) = command
                .strip_prefix("rm -f ")
                .or_else(|| command.split_once("; rm -f ").map(|(_, r)| r))
            {
                let mut cur = rest;
                while let Some(idx) = cur.find('\'') {
                    let tail = &cur[idx + 1..];
                    let Some(end) = tail.find('\'') else { break };
                    self.files.remove(&tail[..end]);
                    cur = &tail[end + 1..];
                }
                return Ok(ok(""));
            }
            if command.starts_with("rm -rf ") {
                // Simulate freeing 1024 KB when removing /data/harmony/www.
                if command.contains("/data/harmony/www") {
                    if let Some(ref mut f) = self.free_kb {
                        *f += 1024;
                    }
                }
                return Ok(ok(""));
            }
            if let Some(rest) = command.strip_prefix("ls ") {
                let dir = unquote_first(rest).unwrap_or_default();
                let prefix = format!("{dir}/");
                let names: Vec<String> = self
                    .files
                    .keys()
                    .filter_map(|k| k.strip_prefix(&prefix).map(str::to_owned))
                    .collect();
                return Ok(ok(&names.join("\n")));
            }
            if let Some(rest) = command.strip_prefix("echo ") {
                if let Some((val, tail)) = rest.split_once(" > ") {
                    let path = unquote_first(tail).unwrap_or_default();
                    self.files.insert(path, format!("{val}\n").into_bytes());
                    return Ok(ok(""));
                }
            }
            Ok(ok(""))
        }

        fn exec_to(
            &mut self,
            _command: &str,
            _out: &mut dyn Write,
            _idle: Duration,
            _limits: &Limits,
            _progress: &mut dyn FnMut(u64),
        ) -> Result<(Option<u32>, Vec<u8>), SshError> {
            unreachable!("stage does not stream from Hub")
        }
    }

    #[test]
    fn stages_rootfs_scripts_tag_and_busybox_on_non_uboot_ng_hub() {
        let mut hub = FakeHub::new(Some(4096));
        let rootfs = b"squashfs-image-bytes";
        let bb = b"static-mips-busybox";
        let scripts = sample_scripts();
        let hdr = uimage_header([0xde, 0xad, 0xbe, 0xef]);

        let prepared =
            prepare_staged(&mut hub, "/cache/kernel6", rootfs, false, &default_limits()).unwrap();
        assert!(!prepared.rootfs_staged);
        assert!(prepared
            .stale
            .contains(&"/cache/kernel6/rootfs.sqfs".to_owned()));
        assert!(!prepared
            .stale
            .contains(&"/cache/kernel6/busybox".to_owned()));

        let req = StageRequest {
            kernel6_dir: "/cache/kernel6",
            data_top: "/data",
            has_uboot_ng: false,
            kernel_uimage_header: &hdr,
            rootfs,
            rescue_scripts: &scripts,
            rescue_busybox: Some(bb),
        };
        let out = stage_system(&mut hub, &req, &prepared, &default_limits()).unwrap();
        assert!(out.rootfs_staged);
        assert!(!out.rootfs_reused);
        assert_eq!(out.scripts_staged.len(), 4);
        assert_eq!(out.kernel_tag.as_deref(), Some("deadbeef"));
        assert_eq!(out.busybox, BusyboxState::Staged);
        assert!(out.render_text().contains("rootfs: staged"));

        // CRLF was normalized to LF for rc.sh
        assert_eq!(
            hub.files.get("/cache/kernel6/rc.sh").unwrap(),
            b"#!/bin/sh\necho rc\n"
        );
        assert_eq!(hub.files.get("/cache/kernel6/rootfs.sqfs").unwrap(), rootfs);
        assert_eq!(
            hub.files.get("/cache/kernel6/rootfs.sqfs.kernel").unwrap(),
            b"deadbeef\n"
        );
        assert_eq!(hub.files.get("/cache/kernel6/busybox").unwrap(), bb);
        assert!(!hub.files.contains_key("/cache/kernel6/rootfs.sqfs.new"));
        assert!(!hub.files.contains_key("/cache/kernel6/busybox.new"));

        // Second run reuses both rootfs and busybox
        let prepared2 =
            prepare_staged(&mut hub, "/cache/kernel6", rootfs, false, &default_limits()).unwrap();
        assert!(prepared2.rootfs_staged);
        let out2 = stage_system(&mut hub, &req, &prepared2, &default_limits()).unwrap();
        assert!(out2.rootfs_reused);
        assert_eq!(out2.busybox, BusyboxState::Reused);
    }

    #[test]
    fn uboot_ng_hub_skips_scripts_and_busybox_and_marks_old_busybox_stale() {
        let mut hub = FakeHub::new(Some(4096));
        let rootfs = b"k6-rootfs";
        let prepared =
            prepare_staged(&mut hub, "/cache/kernel6", rootfs, true, &default_limits()).unwrap();
        assert!(prepared
            .stale
            .contains(&"/cache/kernel6/busybox".to_owned()));

        let hdr = uimage_header([1, 2, 3, 4]);
        let req = StageRequest {
            kernel6_dir: "/cache/kernel6",
            data_top: "/data",
            has_uboot_ng: true,
            kernel_uimage_header: &hdr,
            rootfs,
            rescue_scripts: &[],
            rescue_busybox: Some(b"ignored"),
        };
        let out = stage_system(&mut hub, &req, &prepared, &default_limits()).unwrap();
        assert!(out.scripts_staged.is_empty());
        assert_eq!(out.busybox, BusyboxState::SkippedUbootNg);
        assert!(!hub.files.contains_key("/cache/kernel6/busybox"));
        assert!(!hub.files.contains_key("/cache/kernel6/rc.sh"));
    }

    #[test]
    fn cleans_up_temp_rootfs_on_md5_mismatch_and_defers_optional_busybox() {
        let mut hub = FakeHub::new(Some(4096));
        hub.corrupt_md5_path = Some("/cache/kernel6/rootfs.sqfs.new".to_owned());
        let scripts = sample_scripts();
        let prepared = prepare_staged(
            &mut hub,
            "/cache/kernel6",
            b"rootfs",
            false,
            &default_limits(),
        )
        .unwrap();
        let req = StageRequest {
            kernel6_dir: "/cache/kernel6",
            data_top: "/data",
            has_uboot_ng: false,
            kernel_uimage_header: &[],
            rootfs: b"rootfs",
            rescue_scripts: &scripts,
            rescue_busybox: Some(b"bb"),
        };
        let err = stage_system(&mut hub, &req, &prepared, &default_limits()).unwrap_err();
        assert!(matches!(err, StageError::Md5Mismatch { .. }));
        assert!(!hub.files.contains_key("/cache/kernel6/rootfs.sqfs.new"));
        assert!(!hub.files.contains_key("/cache/kernel6/rootfs.sqfs"));

        // Optional BusyBox deferred when space is short
        let mut low = FakeHub::new(Some(10));
        let prep_low = prepare_staged(
            &mut low,
            "/cache/kernel6",
            b"rootfs",
            false,
            &default_limits(),
        )
        .unwrap();
        let out = stage_system(&mut low, &req, &prep_low, &default_limits()).unwrap();
        assert_eq!(out.busybox, BusyboxState::DeferredNoRoom);

        // Optional BusyBox deferred (and .new cleaned) when upload fails
        let mut fail_bb = FakeHub::new(Some(4096));
        fail_bb.fail_upload_path = Some("/cache/kernel6/busybox.new".to_owned());
        let prep_bb = prepare_staged(
            &mut fail_bb,
            "/cache/kernel6",
            b"rootfs",
            false,
            &default_limits(),
        )
        .unwrap();
        let out_bb = stage_system(&mut fail_bb, &req, &prep_bb, &default_limits()).unwrap();
        assert_eq!(out_bb.busybox, BusyboxState::DeferredFailed);
        assert!(!fail_bb.files.contains_key("/cache/kernel6/busybox.new"));
    }

    #[test]
    fn extracts_and_uploads_only_missing_pskey_firmware_via_squashfs() {
        let image = squashfs::fixture::firmware_image(&[
            ("csr8811-a06.psr", b"a06-data"),
            ("csr8811-a08.psr", b"a08-data"),
            ("csr8811-a08-pb1.psr", b"pb1-data"),
        ]);
        let extracted = extract_stock_firmware(&image).unwrap();
        assert_eq!(extracted.len(), 3);
        assert_eq!(extracted[0].0, "csr8811-a06.psr");
        assert_eq!(extracted[0].1, b"a06-data");

        let mut hub = FakeHub::new(Some(4096));
        hub.files.insert(
            "/kernel6/firmware/csr8811-a06.psr".to_owned(),
            b"existing".to_vec(),
        );
        let added = push_missing_firmware(&mut hub, "/kernel6/firmware", &image, &default_limits())
            .unwrap();
        assert_eq!(added, 2);
        assert_eq!(
            hub.files.get("/kernel6/firmware/csr8811-a06.psr").unwrap(),
            b"existing"
        );
        assert_eq!(
            hub.files.get("/kernel6/firmware/csr8811-a08.psr").unwrap(),
            b"a08-data"
        );
        assert_eq!(
            push_missing_firmware(&mut hub, "/kernel6/firmware", &image, &default_limits())
                .unwrap(),
            0
        );
        assert!(matches!(
            extract_stock_firmware(b"not-a-squashfs"),
            Err(StageError::Image(ImageError::NotSquashfs))
        ));
    }

    #[test]
    fn check_stock_room_and_make_room_guards() {
        let mut hub = FakeHub::new(Some(500));
        hub.size_walk_out = "2000\n";
        assert_eq!(
            check_stock_room(&mut hub, 1400, 0, &default_limits()).unwrap(),
            500
        );
        assert!(matches!(
            check_stock_room(&mut hub, 1600, 0, &default_limits()),
            Err(StageError::NoRoom {
                need_kb: 1600,
                free_kb: 500,
                ..
            })
        ));

        let plan = RoomPlan {
            data_top: "/data",
            need_kb: 1200,
            stale_kb: 0,
            prefix: "",
            first_cmd: Some(STOCK_ERA_BIN_CMD),
            always: &STOCK_ERA,
            if_short: &REDEPLOYABLE,
        };
        let outcome = make_room(&mut hub, &plan, &default_limits()).unwrap();
        assert!(outcome.ran_first);
        assert!(outcome.free_kb >= 1200);
        assert!(outcome.removed.contains(&"/data/harmony/www".to_owned()));

        // Unknown free space refuses before running any rm
        let mut unknown = FakeHub::new(None);
        assert!(matches!(
            make_room(&mut unknown, &plan, &default_limits()),
            Err(StageError::FreeSpaceUnknown { .. })
        ));
        assert!(!unknown.commands.iter().any(|c| c.starts_with("rm -rf")));

        // Still short after removals reports kernel_incomplete
        let mut short = FakeHub::new(Some(100));
        short.kernel_incomplete = true;
        let short_plan = RoomPlan {
            if_short: &["/data/harmony/icons.tar.gz"],
            ..plan
        };
        assert!(matches!(
            make_room(&mut short, &short_plan, &default_limits()),
            Err(StageError::NoRoom {
                kernel_incomplete: true,
                ..
            })
        ));
    }

    #[test]
    fn helpers_parse_largest_files_and_stay_busybox_safe() {
        let ls = "\
-rw-r--r-- 1 root root 1024 Jan 1 00:00 /data/keep.bin
-rw-r--r-- 1 root root 4096 Jan 1 00:00 /data/harmony/www/index.js
-rw-r--r-- 1 root root 2049 Jan 1 00:00 /data/big.bin
";
        let largest = parse_largest_files(ls, &["/data/harmony/www"], 5);
        assert_eq!(
            largest,
            vec![
                (3, "/data/big.bin".to_owned()),
                (1, "/data/keep.bin".to_owned())
            ]
        );
        assert_eq!(need_kb(1024 * 1024, false), 1024 + 256);
        assert_eq!(need_kb(1024 * 1024, true), 32);
        assert_eq!(busybox_kb(1024 * 100), 164);

        let fw_cmd = copy_stock_firmware_cmd("/kernel6/firmware");
        for cmd in [STOCK_ERA_BIN_CMD, STOCK_COPIES_RM_CMD, fw_cmd.as_str()] {
            for forbidden in ["head ", "tail ", "grep -E", "scp ", "sha256sum"] {
                assert!(!cmd.contains(forbidden), "{forbidden:?} in {cmd}");
            }
        }
    }

    #[test]
    fn cleans_temp_file_with_uncancelled_budget_on_cancelled_upload() {
        struct CancelAwareHub {
            removed: bool,
        }
        impl Remote for CancelAwareHub {
            fn exec(
                &mut self,
                command: &str,
                _input: &[u8],
                limits: &Limits,
            ) -> Result<Answer, SshError> {
                if command.starts_with("cat > ") {
                    return Err(SshError::Transport("cancelled".to_owned()));
                }
                if command.starts_with("rm -f ") {
                    assert!(!(limits.cancelled)(), "cleanup must not be cancelled");
                    self.removed = true;
                    return Ok(ok(""));
                }
                Ok(ok(""))
            }
            fn exec_to(
                &mut self,
                _command: &str,
                _out: &mut dyn Write,
                _idle: Duration,
                _limits: &Limits,
                _progress: &mut dyn FnMut(u64),
            ) -> Result<(Option<u32>, Vec<u8>), SshError> {
                unreachable!()
            }
        }

        let mut hub = CancelAwareHub { removed: false };
        let cancelled = Limits {
            timeout: Duration::from_secs(30),
            cancelled: &|| true,
        };
        let err = push_temp_verified(
            &mut hub,
            b"data",
            "/cache/kernel6/rootfs.sqfs.new",
            &cancelled,
        )
        .unwrap_err();
        assert!(matches!(err, StageError::Ssh(_)));
        assert!(hub.removed);
    }
}
