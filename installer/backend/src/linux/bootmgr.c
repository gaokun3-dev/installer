/* gk3l：只换启动管理器。已经装好 Android、还在用 systemd-boot 的盘（只经 OTA 升级、没有重新运行过安装器）
 * 换成新布局：Visor、gk3boot 的第一级、loader/entries/gk3-android.conf；不动任何分区与 misc。gk3boot 的第二级是 ROM 的
 * 一部分（boot_a、boot_b 镜像的 second 段），这里不装。
 *
 *   gk3l bootmgr --disk /dev/X [--visor DIR] [--gk3boot DIR] [--sdboot FILE] [--bitlocker-confirmed]
 *
 * --visor、--gk3boot、--sdboot 的找法同 gk3l apply（espfs.h 的 gk3l_bootset_load）。
 * 步骤（../espinst.c 的 GK3W_EI_BOOTMGR）：
 *   预检（只读，不过就什么都不改）：盘上有 Android 的分区（misc、boot_a、boot_b 各恰好一个，否则 ERR no-android），
 *      boot_a、boot_b 至少一槽的 second 段里有随带的第一级认得的第二级（否则 ERR boot-no-gk3boot：换上第一级之后 Android
 *      起不来；../release.h 的 gk3w_s2_check_slots）、ESP 恰好一个、FAT、没在别处挂着、读得了；Windows 卷没在休眠；空间
 *      （按重新安装的下限）；回落路径要换成 Visor 而盘上有 BitLocker 卷时要 --bitlocker-confirmed（Linux 这边暂停不了
 *      BitLocker）。
 *   写 ESP，依次为：
 *    - 第一级（内容不同才写）；gk3-android.conf（内容不同才写）。
 *    - 删旧布局的条目、<mid>/android 与 <mid>/rescue、以前的版本目录（这三样都是留下的条目引用的留着；删后 <mid>/ 空了
 *      一并删）、指针文件 current 与登记文件 trial；EFI/visor/boot.conf 是我们写的、已经过时（之后用旧安装器重装过）时，
 *      删除之前先写好下一步的 boot.conf。
 *    - Visor 的资源与 boot.conf：default= 沿用原来的默认项（EFI/visor/boot.conf 里的，回落路径上是 systemd-boot 或它
 *      已经过时时不用；否则 LoaderEntryDefault，否则 loader.conf 的 default，换成 Visor 的 ID；../espinst.c 的
 *      bootmgr_default）。
 *    - 回落路径换成 Visor（原件按 apply 的规则留 .before-gaokun3）。
 *    - 卸下重挂逐个比对。
 *   EFI 变量：LoaderEntryDefault 在它的意思已写进 boot.conf 时删（从 systemd-boot 换过来），沿用 boot.conf 时它是 Visor
 *      永远匹配不到的写法也删；LoaderEntryOneShot 的值是我们写的、又不是 gk3-android（gk3w_our_stale_oneshot）才删；LoaderConfigTimeout 在回落路径
 *      这次换成 Visor、而原来的不是 Visor 时删。Live 内核带 efi=noruntime 时读不了也删不掉：默认项只看 ESP 上的配置，删不掉
 *      的同 apply 报 NOTE loadervar-stuck。
 * 用户自己的条目、EFI/Linux/、别的发行版的目录、loader/loader.conf、EFI/systemd/、已有的 .before-gaokun3 一概不动。
 * 进度：1 check → 80 bootloader → 100 done。 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../esp.h"
#include "../espinst.h"
#include "../proto.h"
#include "../release.h"
#include "disk.h"
#include "espfs.h"
#include "files.h"
#include "gk3core.h"
#include "lx.h"
#include "sysstate.h"

#define ESP_TYPE "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"

/* 删 EFI 变量：[ours] 不为空时只删它认得的值；删不掉报 NOTE loadervar-stuck */
static void drop_var(const char *name, int (*ours)(const char *value))
{
    char val[256];
    int r = gk3l_loader_var(name, val, sizeof val);
    if (r == 2) {
        gk3l_log("cannot read EFI variables (efivarfs unavailable); %s not checked", name);
        return;
    }
    if (r == 1)
        return;
    if (ours && !ours(val)) {
        gk3l_log("the EFI variable %s='%s' is not ours, kept", name, val);
        return;
    }
    if (gk3l_loader_var_delete(name) == 0) {
        gk3l_log("deleted the EFI variable %s (was '%s')", name, val);
    } else {
        gk3w_line l = {0};
        gk3l_log("warning: the EFI variable %s='%s' cannot be deleted", name, val);
        gk3w_line_begin(&l, "NOTE");
        gk3w_line_kv(&l, "code", "loadervar-stuck");
        gk3w_line_kv(&l, "name", name);
        gk3w_line_kv(&l, "value", val);
        (void)gk3w_line_emit(&l, stdout);
        gk3w_line_free(&l);
    }
}

/* gk3w_s2_check_slots 读盘用 */
static int disk_read(void *ctx, uint64_t off, void *buf, size_t len)
{
    return gk3l_pread(ctx, buf, len, off);
}

int gk3l_cmd_bootmgr(int argc, char **argv)
{
    const char *disk_arg = gk3l_arg(argc, argv, "--disk");
    static gk3l_disk d;
    static gk3w_bootset bs;
    static gk3w_ei ei;
    static gk3l_efs efs;
    char name[64], dev[96] = "", dir[256] = "", fs[64], label[256], where[4096];
    int rc = 1, opened = 0, mounted = 0, err, n_esp = 0, blconfirmed = gk3l_flag(argc, argv, "--bitlocker-confirmed");
    uint32_t esp_idx = 0;
    uint64_t esp_bytes = 0, boot_off[2] = {0, 0}, boot_bytes[2] = {0, 0};
    gk3w_touched T = GK3W_TOUCHED_NO;

    memset(&ei, 0, sizeof ei);
    if (!disk_arg)
        return gk3l_err(T, "usage", "usage: bootmgr --disk /dev/X [--visor DIR] [--gk3boot DIR] [--sdboot FILE] [--bitlocker-confirmed]", 0);
    if (gk3l_whole_disk_name(disk_arg, name, sizeof name))
        return gk3l_err_kv(T, "disk-open", "disk", disk_arg, "--disk is not a whole disk", 0);
    if (gk3l_sys_gate())
        return 1;

    /* ── 预检 ── */
    gk3w_progress(1, "check");
    if (gk3l_bootset_load(&bs, gk3l_arg(argc, argv, "--sdboot"), NULL, gk3l_arg(argc, argv, "--visor"), gk3l_arg(argc, argv, "--gk3boot"), T))
        goto out;
    if ((err = gk3l_disk_open(&d, name, 0))) {
        gk3l_err_kv(T, err == EACCES || err == EPERM ? "not-root" : "disk-open", "disk", disk_arg, "cannot open the disk", err);
        goto out;
    }
    opened = 1;
    if (gk3l_disk_read_table(&d) || strcmp(d.table, "gpt")) {
        gk3l_err_kv(T, "disk-not-gpt", "disk", d.path, "the disk has no usable GPT partition table (disk not touched)", 0);
        goto out;
    }
    if (!gk3l_disk_kernel_ok(&d)) {
        gk3l_err(T, "kernel-stale", "the kernel's view of the partitions differs from the partition table on disk; reboot and try again (disk not touched)", 0);
        goto out;
    }
    {
        /* 有 Android：gk3boot 要的 misc、boot_a、boot_b 各恰好一个 */
        static const char *const need[3] = {"misc", "boot_a", "boot_b"};
        int hits[3] = {0, 0, 0};
        char bad[64] = "";
        for (uint32_t i = 0; i < d.g.num_entries; i++) {
            gk3_gpt_part q;
            char type[37], n[GK3_GPT_NAME_CHARS * 4 + 1];
            if (gk3_gpt_get(&d.g, i, &q) != GK3_OK)
                continue;
            gk3l_guid_upper(q.type_guid, type);
            gk3l_gpt_name_utf8(&d.g, i, n, sizeof n);
            for (int k = 0; k < 3; k++)
                hits[k] += !strcmp(n, need[k]);
            for (int k = 0; k < 2; k++)
                if (!strcmp(n, need[1 + k])) {
                    boot_off[k] = q.first_lba * d.bs;
                    boot_bytes[k] = (q.last_lba - q.first_lba + 1) * d.bs;
                }
            if (!strcmp(type, ESP_TYPE)) {
                n_esp++;
                esp_idx = q.index;
                esp_bytes = (q.last_lba - q.first_lba + 1) * d.bs;
            }
        }
        for (int k = 0; k < 3; k++)
            if (hits[k] != 1)
                snprintf(bad + strlen(bad), sizeof bad - strlen(bad), "%s%s", bad[0] ? "," : "", need[k]);
        if (bad[0]) {
            gk3l_err_kv(T, "no-android", "names", bad, "this disk has no complete Android installation (misc, boot_a and boot_b, one each); install Android with apply instead (disk not touched)", 0);
            goto out;
        }
    }
    {
        const char *why[2];
        char ver[2][GK3_S2_VER_MAX + 1];
        int r = gk3w_s2_check_slots(disk_read, &d, boot_off, boot_bytes, why, ver, T);
        for (int k = 0; k < 2; k++)
            if (why[k])
                gk3l_log("boot_%c: no gk3boot second stage for this first stage (%s)%s", 'a' + k, why[k],
                         r ? "" : "; when the first stage picks this slot, it marks it unbootable and uses the other one");
            else
                gk3l_log("boot_%c: gk3boot %s second stage", 'a' + k, ver[k]);
        if (r)
            goto out;
    }
    if (n_esp != 1) {
        gk3l_err(T, n_esp ? "esp-ambiguous" : "esp-missing", n_esp ? "this disk has more than one EFI system partition (disk not touched)" : "this disk has no EFI system partition (disk not touched)", 0);
        goto out;
    }
    {
        const gk3l_kpart *k = gk3l_kernel_find(d.kp, d.nk, esp_idx);
        snprintf(dev, sizeof dev, "/dev/%s", k ? k->name : "");
        if (k && !gk3l_mount_of(k->devno, where, sizeof where)) {
            gk3l_err_kv(T, "esp-busy", "mnt", where, "the EFI system partition is mounted; unmount it first (disk not touched)", 0);
            goto out;
        }
    }
    gk3l_blkid(dev, fs, sizeof fs, label, sizeof label);
    if (strcmp(fs, "vfat")) {
        gk3l_err_kv2(T, "esp-not-fat", "esp", dev, "fs", fs, "the EFI system partition is not FAT (disk not touched)", 0);
        goto out;
    }
    if ((err = gk3l_mount_tmp(dev, "vfat", 1, dir, sizeof dir))) {
        gk3l_err_kv(T, "esp-mount", "esp", dev, "cannot mount the EFI system partition (disk not touched)", err);
        goto out;
    }
    mounted = 1;
    {
        /* 本机的 machine-id 目录（旧布局的直连条目与内核所在）：ESP 根目录下第一个（按字节序）32 位十六进制的目录 */
        DIR *dd = opendir(dir);
        struct dirent *de;
        while (dd && (de = readdir(dd))) {
            char p[4400];
            snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
            if (gk3w_is_machine_id(de->d_name) && gk3l_is_dir(p) && (!ei.mid[0] || strcmp(de->d_name, ei.mid) < 0))
                memcpy(ei.mid, de->d_name, 33);
        }
        if (dd)
            closedir(dd);
    }
    gk3l_efs_init(&efs, dir, dev);
    ei.mode = GK3W_EI_BOOTMGR;
    ei.bs = &bs;
    /* 写 boot.conf 时用：原来的默认项。读不了 EFI 变量（efi=noruntime）时只看 ESP 上的配置 */
    switch (gk3l_loader_var("LoaderEntryDefault", ei.var_default, sizeof ei.var_default)) {
    case 0:
        ei.var_default_known = 1;
        gk3l_log("EFI variable LoaderEntryDefault='%s'", ei.var_default);
        break;
    case 1:
        ei.var_default_known = 1;
        ei.var_default[0] = 0;
        break;
    default:
        ei.var_default_known = 0;
        ei.var_default[0] = 0;
        break;
    }
    if (gk3w_ei_scan(&ei, &efs.fs, T) || gk3w_ei_space(&ei, &efs.fs, esp_bytes >> 20, 1, T))
        goto out;
    gk3l_log("ESP: %zu old entries and files to remove, %zu entries to disable, %zu old directories to remove; "
             "other systems on it: %s; Android already on it: %s",
             ei.n_del, ei.n_dis, ei.n_rmd, gk3w_esp_others(ei.windows, ei.foreign, 0) ? "yes" : "no", ei.android ? "yes" : "no");
    if ((err = gk3l_umount_tmp(dir))) {
        gk3l_err_kv(T, "esp-umount", "esp", dev, "cannot unmount the EFI system partition after checking it (disk not touched)", err);
        goto out;
    }
    mounted = 0;
    if (ei.windows) {
        gk3l_win w;
        gk3l_win_state(d.name, &w);
        gk3l_log("Windows volumes: bitlocker=%s hibernated=%s%s%s", w.bitlocker ? "yes" : "no",
                 w.hibernated == 1 ? "yes" : w.hibernated ? "unknown" : "no", w.hib_part[0] ? " part=" : "", w.hib_part);
        if (w.hibernated == 1) {
            gk3l_err_kv(T, "esp-windows-hibernated", "part", w.hib_part,
                        "Windows is hibernated or in Fast Startup: writing the shared EFI system partition now could let Windows corrupt it when it resumes. Shut Windows down with Fast Startup off, then try again (disk not touched)", 0);
            goto out;
        }
        if (w.hibernated < 0)
            gk3l_log("warning: cannot tell whether Windows is hibernated (a BitLocker volume, or an NTFS volume that does not mount); make sure Windows was shut down with Fast Startup off");
        if (w.bitlocker && ei.aa_change && !blconfirmed) {
            gk3l_err(T, "bitlocker-key-unconfirmed",
                     "a Windows volume is BitLocker-encrypted and this replaces EFI/BOOT/BOOTAA64.EFI: Windows may ask for the 48-digit recovery key next time. Confirm that you have the recovery key (--bitlocker-confirmed) (disk not touched)", 0);
            goto out;
        }
    }

    /* ══ 从这里起写 ESP ══ */
    T = GK3W_TOUCHED_YES;
    gk3w_progress(80, "bootloader");
    if ((err = gk3l_mount_tmp(dev, "vfat", 0, dir, sizeof dir))) {
        gk3l_err_kv(T, "esp-mount", "esp", dev, "cannot mount the EFI system partition for writing", err);
        goto out;
    }
    mounted = 1;
    gk3l_efs_init(&efs, dir, dev);
    if (gk3w_ei_run(&ei, &efs.fs, GK3W_EI_ALL) || gk3l_esp_verify(dev, dir, sizeof dir, &mounted, &ei, T))
        goto out;
    gk3l_log("ESP: Visor and the gk3boot %s first stage in place; %zu files written, read back from the disk and verified", bs.ver,
             ei.n_written);
    /* ── EFI 变量 ── */
    if (ei.drop_var_default)
        drop_var("LoaderEntryDefault", NULL);
    drop_var("LoaderEntryOneShot", gk3w_our_stale_oneshot);
    if (ei.drop_timeout)
        drop_var("LoaderConfigTimeout", NULL);
    gk3w_progress(100, "done");
    rc = 0;
out:
    if (mounted)
        gk3l_umount_tmp(dir);
    if (opened)
        gk3l_disk_close(&d);
    gk3w_ei_free(&ei);
    gk3w_bootset_free(&bs);
    return rc;
}
