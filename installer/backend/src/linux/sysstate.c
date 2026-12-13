/* gk3l：同一块盘上 Windows 卷的状态（休眠、BitLocker）与 systemd-boot 的 EFI 变量。
 *
 * 休眠：Windows 休眠（快速启动的"关机"也是休眠）时它缓存着 ESP 的 FAT，这边写了、Windows 醒来再写就可能把 FAT
 *   写坏。判据：任一 NTFS 卷的 hiberfil.sys 以 hibr / HIBR 开头（与 ntfs-3g 自己的休眠检查相同）。读法是内核的 ntfs3
 *   只读挂载：只读时 ntfs3 不重放、不清空 $LogFile（fs/ntfs3/fsntfs.c 的 ntfs_loadlog_and_replay），不往卷上写任何东西，
 *   也不因为卷在休眠而拒绝只读挂载。测试容器的内核没有 ntfs3：GK3_NTFS_MOUNT 换成一条挂载命令（如 "ntfs-3g -o ro"）。
 * EFI 变量：efivarfs 里的文件是 4 字节属性 + 值（systemd-boot 的变量是 UTF-16LE 字符串，读出时转成 UTF-8）；删与改写之前
 *   先去掉不可变标记。
 *   GK3_EFIVARS=<目录>：测试时当作 efivarfs。 */
#define _GNU_SOURCE
#include "sysstate.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include "disk.h"
#include "files.h"
#include "lx.h"

#define LOADER_GUID "4a67b082-0a4c-41cf-b6c7-440b29bb8c4f"

/* 0 = 在休眠；1 = 没在休眠；2 = 挂不上，判断不了 */
static int ntfs_hibernated(const char *dev)
{
    const char *cmd = getenv("GK3_NTFS_MOUNT"), *run = getenv("GK3_RUNDIR");
    char dir[256], hib[300];
    int rc, mounted = 0;
    if (!run || !*run)
        run = "/run/gaokun3";
    if (cmd && *cmd) {
        char buf[512], *argv[16], *save = NULL;
        int argc = 0;
        snprintf(buf, sizeof buf, "%s", cmd);
        snprintf(dir, sizeof dir, "%s/ntfs.XXXXXX", run);
        if (gk3l_mkdirs(run) || !mkdtemp(dir))
            return 2;
        for (char *t = strtok_r(buf, " ", &save); t && argc < 13; t = strtok_r(NULL, " ", &save))
            argv[argc++] = t;
        argv[argc++] = (char *)dev;
        argv[argc++] = dir;
        argv[argc] = NULL;
        if (gk3l_run(argv, NULL, 0) == 0)
            mounted = 1;
        else
            rmdir(dir);
    } else if (!gk3l_mount_tmp(dev, "ntfs3", 1, dir, sizeof dir)) {
        mounted = 1;
    }
    if (!mounted)
        return 2;
    snprintf(hib, sizeof hib, "%.250s/hiberfil.sys", dir);
    /* 只读开头 4 字节：hiberfil.sys 可能有几个 GiB */
    {
        int fd = open(hib, O_RDONLY | O_CLOEXEC);
        uint8_t b[4];
        rc = 1;
        if (fd >= 0) {
            if (read(fd, b, 4) == 4 && (!memcmp(b, "hibr", 4) || !memcmp(b, "HIBR", 4)))
                rc = 0;
            close(fd);
        }
    }
    gk3l_umount_tmp(dir);
    return rc;
}

void gk3l_win_state(const char *disk, gk3l_win *w)
{
    gk3l_kpart kp[256];
    size_t nk = gk3l_kernel_parts(disk, kp, 256);
    int unk = 0;
    memset(w, 0, sizeof *w);
    for (size_t i = 0; i < nk; i++) {
        char dev[96], fs[64], label[256];
        snprintf(dev, sizeof dev, "/dev/%.63s", kp[i].name);
        gk3l_blkid(dev, fs, sizeof fs, label, sizeof label);
        if (!strcmp(fs, "BitLocker")) {
            w->bitlocker = 1;
        } else if (!strcmp(fs, "ntfs") && w->hibernated != 1) {
            switch (ntfs_hibernated(dev)) {
            case 0:
                w->hibernated = 1;
                snprintf(w->hib_part, sizeof w->hib_part, "%s", dev);
                break;
            case 2:
                unk = 1;
                break;
            }
        }
    }
    /* 有 BitLocker 卷（里面的 NTFS 这边读不到）或有 NTFS 卷挂不上，而别的都没在休眠：判断不了 */
    if (w->hibernated != 1 && (w->bitlocker || unk))
        w->hibernated = -1;
}

/* ── EFI 变量 ── */

static const char *efivars_dir(void)
{
    static char d[256];
    const char *t = getenv("GK3_EFIVARS");
    if (t && *t)
        return gk3l_is_dir(t) ? t : NULL;
    snprintf(d, sizeof d, "/sys/firmware/efi/efivars");
    {
        char probe[320];
        snprintf(probe, sizeof probe, "%s/SecureBoot-8be4df61-93ca-11d2-aa0d-00e098032b8c", d);
        /* 还没挂就挂一次（live 的 systemd 一般已经挂了） */
        if (!gk3l_exists(probe) && mount("efivarfs", d, "efivarfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) && errno != EBUSY)
            return NULL;
    }
    return gk3l_is_dir(d) ? d : NULL;
}

int gk3l_loader_var(const char *name, char *out, size_t cap)
{
    const char *d = efivars_dir();
    char p[512];
    uint8_t *b;
    size_t n, k = 0;
    int e;
    if (!d)
        return 2;
    snprintf(p, sizeof p, "%s/%s-" LOADER_GUID, d, name);
    e = gk3l_read_file(p, &b, &n, 4096);
    if (e == ENOENT)
        return 1;
    if (e)
        return 2;
    /* 4 字节属性之后是 UTF-16LE，转成 UTF-8，同 Windows 后端（gk3w_loader_var_read 经 WideCharToMultiByte）：两个后端读到的
     * 值相同。以前把 ASCII 以外的码元都记成 '?'，带汉字的值（例如文件名带汉字的 BLS 条目在 Visor 下的 ID）读成 ??，被
     * bootmgr 当作通配。读到 NUL 为止；不成对的代理记成 U+FFFD；放不下时同 Windows 得空串 */
    for (size_t i = 4; i + 1 < n; i += 2) {
        uint32_t c = b[i] | (uint32_t)b[i + 1] << 8;
        char u[4];
        size_t m;
        if (!c)
            break;
        if (c >= 0xD800 && c <= 0xDBFF && i + 3 < n) {
            uint32_t lo = b[i + 2] | (uint32_t)b[i + 3] << 8;
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        if (c >= 0xD800 && c <= 0xDFFF)
            c = 0xFFFD;
        if (c < 0x80) {
            u[0] = (char)c, m = 1;
        } else if (c < 0x800) {
            u[0] = (char)(0xC0 | c >> 6), u[1] = (char)(0x80 | (c & 0x3F)), m = 2;
        } else if (c < 0x10000) {
            u[0] = (char)(0xE0 | c >> 12), u[1] = (char)(0x80 | (c >> 6 & 0x3F)), u[2] = (char)(0x80 | (c & 0x3F)), m = 3;
        } else {
            u[0] = (char)(0xF0 | c >> 18), u[1] = (char)(0x80 | (c >> 12 & 0x3F)), u[2] = (char)(0x80 | (c >> 6 & 0x3F));
            u[3] = (char)(0x80 | (c & 0x3F)), m = 4;
        }
        if (k + m >= cap) {
            k = 0;
            break;
        }
        memcpy(out + k, u, m);
        k += m;
    }
    out[k] = 0;
    free(b);
    return 0;
}

/* efivarfs 的文件默认带不可变标记（防止误删），chattr -i 的同一个 ioctl */
static void drop_immutable(const char *p)
{
    int fd = open(p, O_RDONLY | O_CLOEXEC), fl = 0;
    if (fd < 0)
        return;
    if (ioctl(fd, FS_IOC_GETFLAGS, &fl) == 0 && (fl & FS_IMMUTABLE_FL)) {
        fl &= ~FS_IMMUTABLE_FL;
        (void)ioctl(fd, FS_IOC_SETFLAGS, &fl);
    }
    close(fd);
}

int gk3l_loader_var_delete(const char *name)
{
    const char *d = efivars_dir();
    char p[512];
    if (!d)
        return -1;
    snprintf(p, sizeof p, "%s/%s-" LOADER_GUID, d, name);
    if (!gk3l_exists(p))
        return 0;
    drop_immutable(p);
    if (unlink(p) && errno != ENOENT)
        return -1;
    return gk3l_exists(p) ? -1 : 0;
}

int gk3l_loader_var_write(const char *name, const char *value)
{
    const char *d = efivars_dir();
    size_t n = strlen(value), len = 4 + 2 * (n + 1);
    char p[512];
    uint8_t *b;
    int fd, ok;
    if (!d || !(b = calloc(1, len)))
        return -1;
    snprintf(p, sizeof p, "%s/%s-" LOADER_GUID, d, name);
    b[0] = 0x07;   /* EFI_VARIABLE_NON_VOLATILE | BOOTSERVICE_ACCESS | RUNTIME_ACCESS */
    for (size_t i = 0; i < n; i++)
        b[4 + 2 * i] = (uint8_t)value[i];
    drop_immutable(p);
    /* 属性与值要在同一次 write 里：efivarfs 把一次 write 当作一次 SetVariable，旧值整个换掉，所以也不截断 */
    fd = open(p, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    ok = fd >= 0 && write(fd, b, len) == (ssize_t)len;
    if (fd >= 0 && close(fd))
        ok = 0;
    free(b);
    return ok ? 0 : -1;
}
