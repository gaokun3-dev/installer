/* Windows：ESP 卷与本地目录上的文件操作（gk3w_efs 的 Win32 实现，../espinst.h），以及找 ESP。apply（双系统安装）、
 * bootmgr（只换启动管理器）与 media（写入本机磁盘）共用。 */
#ifndef GK3W_ESPW_H
#define GK3W_ESPW_H

#include <windows.h>

#include <stddef.h>
#include <stdint.h>

#include "../espinst.h"
#include "disk.h"

typedef struct {
    wchar_t root[MAX_PATH];     /* \\?\Volume{…}\ */
    size_t root_len;
    char mid[33];
    int windows;                /* EFI\Microsoft\Boot\bootmgfw.efi 在 */
} gk3w_esp;

/* gk3w_efs 的 Win32 实现：根是 ESP 的卷（gk3w_esp.root），或本地目录（--visor / --gk3boot，ERR 的 file= 是完整路径）。
 * 写入一律读回比对（gk3w_write_file_verify、gk3w_replace_file_verify） */
typedef struct {
    gk3w_efs fs;                /* fs.ctx 指回本结构 */
    wchar_t root[MAX_PATH];     /* 以 \ 结尾 */
    size_t root_len;
    int esp;
    DWORD err;                  /* 上一次失败的 Win32 错误码（成功的操作清零） */
} gk3w_wefs;
/* root 是 UTF-16 路径；esp = 1：ESP 的卷 */
void gk3w_wefs_init(gk3w_wefs *x, const wchar_t *root, int esp);

/* 这块盘上唯一的 ESP：找到它、打开它的卷、确认是 FAT32，记下 Windows 启动管理器在不在。*part 指向 d->lay 里的
 * 表项（重读分区表之后失效）。失败已报 ERR（touched 照 T），返回 -1 */
int gk3w_esp_open(gk3w_disk *d, gk3w_esp *e, const PARTITION_INFORMATION_EX **part, gk3w_touched T);
/* ESP 上已有 Android：旧布局的条目、新布局的 gk3-android.conf 或第一级（gk3w_esp_android；读不了也算有） */
int gk3w_esp_has_android_entries(const gk3w_esp *e);
/* ESP 根目录下第一个（按字节序）32 位十六进制的目录名 */
int gk3w_esp_pick_mid(const gk3w_esp *e, char out[33]);

#endif
