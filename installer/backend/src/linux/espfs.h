/* gk3l：gk3w_efs（../espinst.h）的 POSIX 实现，根是 ESP 的挂载点或本地目录（--visor / --gk3boot）。 */
#ifndef GK3L_ESPFS_H
#define GK3L_ESPFS_H

#include "../espinst.h"

typedef struct {
    gk3w_efs fs;                /* fs.ctx 指回本结构 */
    char root[4096];
    char dev[96];               /* 非空：这是 ESP（ERR 带 esp=）；空：本地目录（ERR 的 file= 是完整路径） */
    int err;                    /* 上一次失败的 errno（成功的操作清零） */
} gk3l_efs;

void gk3l_efs_init(gk3l_efs *x, const char *root, const char *dev);

/* 挂载点 root 上的 ESP 有没有 Android（gk3w_esp_android 的规则；esp-info 的 gaokun3= 与 remove-installer 共用）：
 * 1 有、0 没有、-1 读不了 */
int gk3l_esp_android(const char *root);

/* 读入要装的东西（apply 与 bootmgr 共用）：
 *   随带的 systemd-boot：sdboot_arg，否则 GK3_SDBOOT，否则依次找 /usr/share/gaokun3/、rel（发布目录，可为 NULL）、
 *   /usr/lib/systemd/boot/efi/ 下的 systemd-bootaa64.efi（只用来判定回落路径上的 systemd-boot 是不是我们装的）；
 *   Visor：visor_arg，否则 GK3_VISOR，否则 /usr/share/gaokun3/visor；gk3boot：gk3boot_arg，否则 GK3_GK3BOOT，否则
 *   /usr/share/gaokun3/gk3boot（installer/backend/visor/fetch.sh、gk3boot/fetch.sh 的输出，Live 根文件系统里打包的位置）。
 * 失败已报 ERR（sdboot-missing / visor-missing / gk3boot-missing，touched 照 t），返回 -1 */
int gk3l_bootset_load(gk3w_bootset *b, const char *sdboot_arg, const char *rel, const char *visor_arg, const char *gk3boot_arg,
                      gk3w_touched t);

/* E12 / B7：卸下 ESP、丢掉缓存、只读挂回去，逐个比对 e 写过的文件，再卸下。dir 是挂载点（读写挂着；成功或失败后
 * *mounted 照实际情况）。失败已报 ERR（touched 照 t），返回 -1 */
int gk3l_esp_verify(const char *dev, char *dir, size_t cap, int *mounted, const gk3w_ei *e, gk3w_touched t);

#endif
