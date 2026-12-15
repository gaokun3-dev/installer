import 'package:gk3_common/backend/protocol.dart';

import '../l10n/app_localizations.dart';
import '../model.dart';

/// 写入类的错误码。走到这些步骤时已经以管理员身份打开了磁盘，此时再报 Windows 错误 5（拒绝访问），
/// 多半是安全软件拦下了这一次写入
const _writeCodes = {'disk-write', 'set-layout', 'super-write', 'mkfs', 'misc-init', 'esp-write', 'gpt-backup'};

/// gk3w 的 ERR code=… → 给用户看的一句话（代码定义在 installer/backend/src/win/*.c）。
/// 没收录的代码照原样报出，用户截图时也能对上日志。[media]：写的是 U 盘（gk3w media），打开磁盘、读磁盘信息失败时说的是 U 盘；
/// [internal]：写入本机磁盘的安装介质（GK3LIVE 放不下时说的是所选的未分配空间）；[repair]：修复引导（gk3w bootmgr）
String errText(L10n l, Gk3Record err, {bool media = false, bool internal = false, bool repair = false}) {
  final code = err['code'];
  return switch (code) {
    _ when _writeCodes.contains(code) && err['winerr'] == '5' => l.errWriteDenied,
    'disk-open' when media => l.errMediaOpen,
    'disk-sector' || 'disk-size' when media => l.errMediaOpen,
    'disk-write' || 'set-layout' || 'super-write' || 'misc-init' => l.errDiskWrite,
    'disk-verify' || 'esp-verify' || 'super-bad-lp' => l.errDiskVerify,
    'mkfs' => l.errFormat,
    'esp-write' => l.errEspWrite,
    'esp-mount' || 'esp-unreadable' => l.errEspRead,
    'esp-not-fat' => l.errEspNotFat,
    'esp-missing' => l.errEspMissing,
    'esp-ambiguous' => l.errEspAmbiguous,
    'live-missing' => l.errLiveMissing,
    'live-unrecognized' => l.errLiveUnrecognized,
    'disk-layout' || 'disk-not-gpt' => l.errPartTable,
    'verify-layout' || 'update-properties' => l.errLayoutVerify,
    'disk-sector' || 'disk-size' => l.errDiskInfo,
    'gpt-backup' => l.errGptBackup,
    'gpt-full' when internal => l.errGptFullLive,
    'gpt-full' => l.errGptFull,
    'zst-corrupt' || 'sha-mismatch' || 'bootimg-unpack' => l.errRelease,
    // boot.img 的 second 段里没有随带的第一级认得的 gk3boot 第二级（release.h 的 gk3w_s2_check）
    'bootimg-no-gk3boot' => l.errBootimgNoGk3boot,
    // second 段里的第二级要更新的第一级（标记的 s1abi 比随带的第一级大）：要更新的安装器。安装、制作安装介质与修复引导
    // （盘上的 boot_a、boot_b，release.h 的 gk3w_s1_check_disk；ESP 上已是更新的第一级）都会报，修复引导另有一句
    'bootimg-newer-gk3boot' when repair => l.errRepairNewerGk3boot,
    'bootimg-newer-gk3boot' => l.errBootimgNewerGk3boot,
    'release-no-boot' || 'release-no-super' || 'release-open' => l.errReleaseMissing,
    'not-removable' => l.errMediaNotUsb,
    'media-too-small' when internal => l.errLiveTooSmall(fmtMib(int.tryParse(err['need_mib']) ?? 0)),
    'media-read' when internal => l.errLiveRead,
    'bad-region' when internal => l.errLayoutChanged,
    'media-too-small' => l.errMediaTooSmall(fmtMib(int.tryParse(err['need_mib']) ?? 0)),
    'live-exists' => l.errLiveExists,
    'boot-needs-repair' => l.errBootNeedsRepair,
    // 只有 gk3w bootmgr（修复引导）报：盘上的 misc、boot_a、boot_b 不是各恰好一个
    'no-android' => l.errNoAndroid,
    // 同上：换上第一级之后它不会启动 Android —— boot_a、boot_b 的 second 段里都没有随带的第一级认得的 gk3boot 第二级，
    // 或者带着第二级的那一槽在 misc 的 BCAB 里不可启动（release.h 的 gk3w_s1_check_disk）
    'boot-no-gk3boot' => l.errBootNoGk3boot,
    'livecd-open' || 'livecd-iso' || 'livecd-incomplete' || 'livecd-names' => l.errLiveCd,
    'media-in-use' => l.errMediaInUse,
    'media-read' => l.errMediaRead,
    'media-changed' => l.errMediaChanged,
    'media-readonly' => l.errMediaReadOnly,
    'media-is-source' => l.errMediaIsSource,
    'esp-has-android' => l.errInstalled,
    'plan' || 'bad-region' => l.errPlan,
    'layout-changed' => l.errLayoutChanged,
    'fallback-conflict' => l.errFallbackConflict,
    'no-windows-bootmgr' || 'no-windows-boot' || 'default-os-no-windows' => l.errNoBootmgr,
    'wrong-model' => l.errWrongModel,
    'secure-boot-on' => l.errSecureBoot,
    'fast-startup-on' => l.errFastStartup,
    'bitlocker-key-required' => l.errBitlocker,
    'bitlocker-key-format' when err['group'].isNotEmpty => l.errBitlockerGroup(err['group']),
    'bitlocker-key-format' => l.errBitlockerFormat,
    'bitlocker-key-wrong' => l.errBitlockerWrong,
    'bitlocker-no-recovery-key' => l.errBitlockerNoKey,
    'bitlocker-unverifiable' => l.errBitlockerUnverifiable,
    'bitlocker-suspend-failed' => l.errBitlockerSuspend,
    'bitlocker-converting' => l.errBitlockerConverting,
    'shrink-query' => l.errShrinkQuery,
    'mft-move-failed' => l.errMftFailed,
    'mft-open' || 'mft-extents' || 'volume-bitmap' || 'not-ntfs' => l.errMftRead,
    'volume-open' => l.errVolumeOpen,
    'low-battery' => l.errLowBattery,
    'esp-full' || 'esp-full-min' || 'esp-ota-room' || 'esp-win-reserve' || 'esp-too-small' => l.errEspFull,
    'partlabel-conflict' || 'android-unconfirmed' || 'foreign-content' || 'bad-part-type' || 'misc-too-big' || 'disk-read' =>
      l.errPartsUnclear,
    'not-system-disk' || 'not-vhd' || 'disk-open' => l.errDisk,
    'manifest-unavailable' => l.releaseNone,
    'dl-sums' || 'dl-sums-missing' || 'dl-failed' || 'dl-http' => l.errDownload,
    'dl-write' => l.errDownloadWrite,
    'dl-space' => l.errDownloadSpace(fmtMib(err.intOf('need_mib'))),
    'backend-failed' => l.errBackendFailed,
    'internal' || 'uuid' || 'random' || 'nomem' || 'usage' => l.errUnknown,
    // visor-missing、gk3boot-missing：随安装器分发的 Visor 与 gk3boot 文件缺失或不对（espinst.c 的 gk3w_bootset_load）
    'backend-missing' || 'tool-missing' || 'visor-missing' || 'gk3boot-missing' => l.errBackendMissing,
    'hash-failed' => l.errRelease,
    'not-admin' => l.errNotAdmin,
    _ => l.errOther(code),
  };
}

/// 进度代码（gk3w apply 的 PROGRESS、下载的 dl-*）→ 一句话
String progressText(L10n l, Gk3Progress p) => switch (p.code) {
      'check' || 'verify-sha' || 'test-zst' => l.prVerify,
      'plan' => l.prPlan,
      'write-gpt' => l.prGpt,
      'format' => l.prFormat,
      'write-super' when p['total_mib'].isNotEmpty => l.prSuperMib(p['done_mib'], p['total_mib']),
      'write-super' => l.prSuper,
      'write-boot' => l.prBoot,
      'bootloader' => l.prBootloader,
      'lock' => l.prMediaLock,
      'write-media' => l.prMediaWrite,
      'verify-media' => l.prMediaVerify,
      'partition' => l.prMediaPartition,
      'done' => l.prDone,
      'dl-sums' => l.prDlSums,
      'dl-start' || 'dl' when p['pct'].isNotEmpty => l.prDlPct(p['name'], p['pct']),
      'dl-start' || 'dl' => l.prDl(p['name']),
      'dl-verify' => l.prDlVerify(p['name']),
      'dl-done' || 'dl-ready' => l.prDlDone,
      _ => p.text,
    };
