/* Windows 卸载对 ESP 做的事（uninstall.c 开头的第 0 步里 ESP 的部分与第 1、2 步）。拆成函数，gk3w uninstall 按
 * 扫描 → 判定 → 照做的顺序调用；test/test_esp.c 在 Windows 上对本地目录直接调用（VHD 上的完整卸载要管理员权限）。
 * root：ESP 的根，以 \ 结尾（\\?\Volume{…}\，或测试时的本地目录）。 */
#ifndef GK3W_UNINST_H
#define GK3W_UNINST_H

#include <windows.h>

#include <stddef.h>
#include <stdint.h>

#include "../esp.h"
#include "../proto.h"

typedef struct {
    /* gk3w_uesp_scan：ESP 的现状 */
    unsigned our_entries, install_dirs, foreign;
    int bootmgfw, fallback_bak, gk3boot, gaokun3, gk3recovery;
    int conf_ours;              /* EFI/visor/boot.conf 是我们写的（读不了算不是） */
    int conf_bak;               /* EFI/visor/boot.conf.before-gaokun3 在 */
    /* gk3w_uesp_plan：怎么做 */
    uint8_t *winboot;           /* 要写进回落路径的内容（NULL = 不写） */
    size_t winboot_len;
    int need_restore;           /* 回落路径要改写（现在的与 winboot 不同） */
    int restore_original;       /* winboot 是装之前的原件（1b） */
    int keep_bak_file;          /* BOOTAA64.EFI.before-gaokun3 是别的系统的原件，留着（1a） */
    int visor_after;            /* 卸载之后回落路径上是 Visor */
    gk3w_visor_action vact;     /* EFI/visor/ 怎么办 */
} gk3w_uesp;

/* 只读：我们的启动项、安装目录、别的系统的启动项与 UKI、EFI/visor/boot.conf 是不是我们的 */
void gk3w_uesp_scan(const wchar_t *root, gk3w_uesp *u);
/* 只读：回落路径怎么还原（gk3w_fallback_decide）、EFI/visor/ 怎么办（gk3w_visor_uninstall_decide）、空间够不够。
 * 失败已报 ERR（touched 照 T），返回 -1 */
int gk3w_uesp_plan(const wchar_t *root, gk3w_uesp *u, gk3w_touched T);
/* 第 1、2 步：还原回落路径、删 ESP 上我们的东西。失败已报 ERR（touched=yes），返回 -1；再跑一次结果不变 */
int gk3w_uesp_run(const wchar_t *root, gk3w_uesp *u);
void gk3w_uesp_free(gk3w_uesp *u);

#endif
