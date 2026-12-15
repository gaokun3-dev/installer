/* Windows：只换启动管理器，对应 gk3l bootmgr。已经装好 Android、还在用 systemd-boot 的盘（只经 OTA 升级、
 * 没有重新运行过安装器）换成新布局：Visor、gk3boot 的第一级、loader/entries/gk3-android.conf；不动任何分区与 misc。
 * gk3boot 的第二级是 ROM 的一部分（boot_a、boot_b 镜像的 second 段），这里不装。
 *
 *   gk3w bootmgr --disk N --visor DIR --gk3boot DIR --sdboot FILE --backup-dir DIR [--real-disk [--bitlocker-key -]]
 *
 * --sdboot 是随带的 systemd-boot，同 apply 只用来判定回落路径上的 systemd-boot 是不是我们装的（决定换上 Visor 之前要不要
 * 留 .before-gaokun3）。--backup-dir 同 apply：动盘之前把分区表备份进去（bootmgr 不改分区表，这份备份只是留底）。
 * 步骤（../espinst.c 的 GK3W_EI_BOOTMGR，与 gk3l bootmgr 相同）：
 *   预检（只读，不过就什么都不改）：--real-disk 时先过安装前检查（gk3w_sys_gate，同 apply：机型、Secure Boot、快速启动、
 *      BitLocker 恢复密钥、电量）；盘上有 Android 的分区（misc、boot_a、boot_b 各恰好一个，否则 ERR no-android），boot_a、
 *      boot_b 至少一槽的 second 段里有随带的第一级认得的第二级（否则 ERR boot-no-gk3boot，同 gk3l bootmgr）；ESP 恰好一个、
 *      FAT32；真实磁盘上 Windows 启动管理器要在（同 apply）；空间按重新安装的下限。回落路径要换成 Visor 而系统卷的
 *      BitLocker 保护开着时，第一次写盘之前暂停保护到下次重启。
 *   写 ESP 同 gk3l bootmgr（以前的版本目录、current 与 trial 清理时删掉，我们写的 boot.conf 已经过时时删除之前先写好新的；
 *      boot.conf 沿用原来的默认项），只是不卸下重挂比对，而是每个文件写完立即读回核对；清理旧布局的删除之后与全部写完之后
 *      各把整卷写到介质一次。
 *   EFI 变量只限真实磁盘：LoaderEntryDefault 在它的意思已写进 boot.conf 时删（从 systemd-boot 换过来），沿用 boot.conf 时它是
 *      Visor 永远匹配不到的写法也删；LoaderEntryOneShot 的值是我们写的、又不是 gk3-android（gk3w_our_stale_oneshot）才删；LoaderConfigTimeout 在
 *      回落路径这次换成 Visor、而原来的不是 Visor 时删。VHD 测试时这是 PC 自己的固件变量，不读也不碰（默认项只看 ESP 上的
 *      配置；NOTE efivars-skipped）。
 * 用户自己的条目、EFI/Linux/、别的发行版的目录、loader/loader.conf、EFI/systemd/、已有的 .before-gaokun3 一概不动。
 * 引导文件本来就完好（写 ESP 时没有写、删、停用任何文件）时报 NOTE code=nothing-to-do，Windows 安装器的"修复引导"据此提示无需修复。
 * 进度：1 check → 80 bootloader → 100 done。 */
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "../esp.h"
#include "../espinst.h"
#include "../proto.h"
#include "../release.h"
#include "disk.h"
#include "espw.h"
#include "gk3core.h"
#include "win.h"

/* gk3w_s2_check_slots 读盘用（无缓冲的句柄：偏移、长度与缓冲区按扇区对齐，gk3w_s2_check_part 都按 4096 对齐） */
static int disk_read(void *ctx, uint64_t off, void *buf, size_t len)
{
    return len > 0xFFFFFFFFu ? -1 : gk3w_pread(((gk3w_disk *)ctx)->h, buf, (DWORD)len, off);
}

int gk3w_cmd_bootmgr(int argc, wchar_t **argv)
{
    const wchar_t *visor_dir = gk3w_arg(argc, argv, L"--visor"), *gk3boot_dir = gk3w_arg(argc, argv, L"--gk3boot"),
                  *sdboot_path = gk3w_arg(argc, argv, L"--sdboot"), *backup_dir = gk3w_arg(argc, argv, L"--backup-dir"),
                  *blkey = gk3w_arg(argc, argv, L"--bitlocker-key");
    uint64_t num;
    int rc = 1, opened = 0, real = gk3w_flag(argc, argv, L"--real-disk");
    char key[128] = "";
    gk3w_sys sys;
    gk3w_disk d;
    gk3w_esp esp;
    const PARTITION_INFORMATION_EX *esp_part = NULL;
    static gk3w_bootset bs;
    static gk3w_ei ei;
    static gk3w_wefs efs, src;
    gk3w_touched T = GK3W_TOUCHED_NO;

    memset(&sys, 0, sizeof sys);
    memset(&esp, 0, sizeof esp);
    memset(&ei, 0, sizeof ei);
    if (gk3w_arg_u64(argc, argv, L"--disk", &num) || num > 255 || !visor_dir || !gk3boot_dir || !sdboot_path || !backup_dir)
        return gk3w_err(T, "usage",
                        "usage: bootmgr --disk N --visor DIR --gk3boot DIR --sdboot FILE --backup-dir DIR [--real-disk [--bitlocker-key -]]", 0);
    /* 恢复密钥只从标准输入读：参数会原样记进安装日志 */
    if (blkey && (wcscmp(blkey, L"-") || gk3w_read_key_stdin(key, sizeof key))) {
        gk3w_wipe(key, sizeof key);
        return gk3w_err(T, "usage", "--bitlocker-key takes - and reads the recovery key from standard input", 0);
    }
    if (real) {
        gk3w_sys_read(&sys);
        if (gk3w_sys_gate(&sys, blkey ? key : NULL, GK3W_GATE_APPLY)) {
            gk3w_wipe(key, sizeof key);
            return 1;
        }
    }
    gk3w_wipe(key, sizeof key);
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);

    /* ── 预检 ── */
    gk3w_progress(1, "check");
    if (gk3w_read_file(sdboot_path, &bs.sd, &bs.sd_len, 16u << 20) || bs.sd_len < 2 || memcmp(bs.sd, "MZ", 2)) {
        gk3w_err(T, "tool-missing", "systemd-boot (--sdboot) is unreadable or not a PE file", 0);
        goto out;
    }
    gk3w_wefs_init(&src, visor_dir, 0);
    if (gk3w_bootset_visor(&bs, &src.fs, T))
        goto out;
    gk3w_wefs_init(&src, gk3boot_dir, 0);
    if (gk3w_bootset_gk3boot(&bs, &src.fs, T))
        goto out;
    gk3w_log("Visor %zu bytes with %zu resource files; gk3boot %s", bs.visor_len, bs.n_assets, bs.ver);
    if (gk3w_disk_open((DWORD)num, real, &d, T))
        goto out;
    opened = 1;
    {
        /* 有 Android：gk3boot 要的 misc、boot_a、boot_b 各恰好一个 */
        static const wchar_t *const need[3] = {L"misc", L"boot_a", L"boot_b"};
        static const char *const need_u8[3] = {"misc", "boot_a", "boot_b"};
        int hits[3] = {0, 0, 0};
        char bad[64] = "", ver[2][GK3_S2_VER_MAX + 1];
        uint64_t boot_off[2] = {0, 0}, boot_bytes[2] = {0, 0};
        const char *why[2];
        for (DWORD i = 0; i < d.lay->PartitionCount; i++) {
            const PARTITION_INFORMATION_EX *p = &d.lay->PartitionEntry[i];
            wchar_t wn[GK3_GPT_NAME_CHARS + 1];
            if (p->PartitionStyle != PARTITION_STYLE_GPT || !p->PartitionLength.QuadPart)
                continue;
            memcpy(wn, p->Gpt.Name, sizeof p->Gpt.Name);
            wn[GK3_GPT_NAME_CHARS] = 0;
            for (int k = 0; k < 3; k++)
                hits[k] += !wcscmp(wn, need[k]);
            for (int k = 0; k < 2; k++)
                if (!wcscmp(wn, need[1 + k])) {
                    boot_off[k] = (uint64_t)p->StartingOffset.QuadPart;
                    boot_bytes[k] = (uint64_t)p->PartitionLength.QuadPart;
                }
        }
        for (int k = 0; k < 3; k++)
            if (hits[k] != 1)
                snprintf(bad + strlen(bad), sizeof bad - strlen(bad), "%s%s", bad[0] ? "," : "", need_u8[k]);
        if (bad[0]) {
            gk3w_err_kv(T, "no-android", "names", bad, "this disk has no complete Android installation (misc, boot_a and boot_b, one each); install Android with apply instead (disk not touched)", 0);
            goto out;
        }
        {
            int r = gk3w_s2_check_slots(disk_read, &d, boot_off, boot_bytes, why, ver, T);
            for (int k = 0; k < 2; k++)
                if (why[k])
                    gk3w_log("boot_%c: no gk3boot second stage for this first stage (%s)%s", 'a' + k, why[k],
                             r ? "" : "; when the first stage picks this slot, it marks it unbootable and uses the other one");
                else
                    gk3w_log("boot_%c: gk3boot %s second stage", 'a' + k, ver[k]);
            if (r)
                goto out;
        }
    }
    if (gk3w_esp_open(&d, &esp, &esp_part, T))
        goto out;
    /* 真实磁盘：同 apply，Windows 启动管理器不在就无从判断回落路径上的文件该不该留 */
    if (real && !esp.windows) {
        gk3w_err(T, "no-windows-bootmgr", "EFI/Microsoft/Boot/bootmgfw.efi is missing from the EFI system partition: the Windows boot files of this disk are incomplete; repair them first (disk not touched)", 0);
        goto out;
    }
    /* 旧布局的直连条目与内核所在的 machine-id 目录；没有就留空（清理时只按名字删旧条目） */
    (void)gk3w_esp_pick_mid(&esp, ei.mid);
    gk3w_wefs_init(&efs, esp.root, 1);
    ei.mode = GK3W_EI_BOOTMGR;
    ei.bs = &bs;
    /* 写 boot.conf 时用：原来的默认项。VHD 测试时不读（那是这台 PC 的变量），只看 ESP 上的配置 */
    if (real) {
        int r = gk3w_loader_var_read(L"LoaderEntryDefault", ei.var_default, sizeof ei.var_default);
        ei.var_default_known = r >= 0;
        if (r)
            ei.var_default[0] = 0;
        else
            gk3w_log("EFI variable LoaderEntryDefault=%s", ei.var_default);
    }
    if (gk3w_ei_scan(&ei, &efs.fs, T) || gk3w_ei_space(&ei, &efs.fs, (uint64_t)esp_part->PartitionLength.QuadPart >> 20, 1, T))
        goto out;
    gk3w_log("ESP: %zu old entries and files to remove, %zu entries to disable, %zu old directories to remove; "
             "other systems on it: %s; Android already on it: %s",
             ei.n_del, ei.n_dis, ei.n_rmd, gk3w_esp_others(ei.windows, ei.foreign, 0) ? "yes" : "no", ei.android ? "yes" : "no");
    if (gk3w_gpt_backup(&d, backup_dir, L"bootmgr", T))
        goto out;
    /* 回落路径要换成 Visor：启动链变了，BitLocker 保护开着的话 Windows 下次启动会要求输入恢复密钥（同 apply） */
    if (real && ei.aa_change && gk3w_sys_bitlocker_on(&sys) && gk3w_bitlocker_suspend(sys.system_drive, 1)) {
        gk3w_err(T, "bitlocker-suspend-failed", "cannot suspend BitLocker protection of the system volume; Windows would ask for the recovery key after the boot chain changes (disk not touched)", 0);
        goto out;
    }

    /* ══ 从这里起写 ESP ══ */
    T = GK3W_TOUCHED_YES;
    gk3w_progress(80, "bootloader");
    if (gk3w_ei_run(&ei, &efs.fs, GK3W_EI_ALL))
        goto out;
    gk3w_log("ESP: Visor and the gk3boot %s first stage in place; %zu files written and verified", bs.ver, ei.n_written);
    /* 一个文件也没写、没删、没停用：引导文件本来就完好（界面据此说"无需修复"）。EFI 变量照常处理 */
    if (!ei.n_written && !ei.n_del && !ei.n_dis && !ei.n_rmd) {
        gk3w_line l = {0};
        gk3w_line_begin(&l, "NOTE");
        gk3w_line_kv(&l, "code", "nothing-to-do");
        (void)gk3w_line_emit(&l, stdout);
        gk3w_line_free(&l);
    }
    /* ── EFI 变量 ── */
    if (real) {
        if (ei.drop_var_default)
            gk3w_loader_var_delete(L"LoaderEntryDefault", NULL);
        gk3w_loader_var_delete(L"LoaderEntryOneShot", gk3w_our_stale_oneshot);
        if (ei.drop_timeout)
            gk3w_loader_var_delete(L"LoaderConfigTimeout", NULL);
    } else {
        gk3w_line l = {0};
        gk3w_line_begin(&l, "NOTE");
        gk3w_line_kv(&l, "code", "efivars-skipped");
        gk3w_line_kv(&l, "why", "vhd");
        (void)gk3w_line_emit(&l, stdout);
        gk3w_line_free(&l);
    }
    gk3w_progress(100, "done");
    rc = 0;
out:
    if (opened)
        gk3w_disk_close(&d);
    gk3w_ei_free(&ei);
    gk3w_bootset_free(&bs);
    return rc;
}
