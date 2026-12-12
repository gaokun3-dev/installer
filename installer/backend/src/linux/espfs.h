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

#endif
