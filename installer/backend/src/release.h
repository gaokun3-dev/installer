/* 安装文件：boot.img 的体检、发版校验清单（install-artifacts.sha256）、super 等 sparse 镜像（可带 zstd）的流式展开。
 * Windows 与 Linux 共用，平台只提供"读文件"与"写到盘上"两个回调。 */
#ifndef GK3W_RELEASE_H
#define GK3W_RELEASE_H

#include <stddef.h>
#include <stdint.h>

#include "gk3core.h"
#include "proto.h"
#include "sparse.h"

#define GK3W_BOOT_MAX (64u << 20)      /* boot.img 的上限：与 boot 分区同大 */
#define GK3W_IO_CHUNK (4u << 20)

typedef struct {
    uint8_t *img;               /* 整个 boot.img（调用方读进来，malloc） */
    size_t len;
    gk3_bootimg b;
    char cmdline[GK3_BOOT_ARGS_SIZE + GK3_BOOT_EXTRA_ARGS_SIZE + 1];
    int first_stage;            /* ramdisk里有first_stage_ramdisk/（recovery放在boot里，BOARD_USES_RECOVERY_AS_BOOT）：
                                 * 直连条目要加androidboot.force_normal_boot=1，否则启动的是recovery */
} gk3w_boot;

typedef enum {
    GK3W_BOOT_OK = 0,
    GK3W_BOOT_UNPACK,           /* 头解析不了，或声明的长度超出文件 */
    GK3W_BOOT_NOT_V2,           /* 不是带 dtb 的 v2，或内核不是 PE、dtb 不是 FDT（与 gk3-bootimg.py 相同的体检） */
    GK3W_BOOT_NO_CMDLINE,       /* 没有内核命令行 */
    GK3W_BOOT_BAD_CMDLINE,      /* 命令行里有非 ASCII 或控制字符 */
} gk3w_boot_err;

/* 体检bi->img[0, bi->len)，填好bi->b、bi->cmdline与bi->first_stage */
gk3w_boot_err gk3w_boot_check(gk3w_boot *bi);
/* 给日志与 `!!` 的英文说明（末尾带"disk not touched"） */
const char *gk3w_boot_strerror(gk3w_boot_err e);

/* gk3boot 的第二级随 ROM 放在 boot 镜像的 second 段里，ESP 上只有第一级（gk3core.h 的"两级加载"）。第一级拒绝启动
 * second 段里没有它认得的第二级的槽，所以安装之前要确认要写的 boot.img 带着第二级，只换启动管理器之前要确认盘上至少
 * 一槽带着。判据同第一级（gk3boot 的 efi/stage1/stage1.c 的 load_s2）：second 段不空、不超过 GK3_S2IMG_MAX，
 * gk3_s2img_check 通过（PE、标记 "gk3boot-second s1abi=2 <版本>"）。第一级 ABI 取自编进来的 libgk3core（GK3_S1_ABI），
 * 与随带的第一级出自同一提交（gk3boot/fetch.sh 核对）。
 *
 * b 是解析过的头，s 是 second 段（b->second_size 字节；大小不合格时不读，可为 NULL）。通过返回 NULL，把第二级的版本串
 * 写进 ver（GK3_S2_VER_MAX + 1 字节）；否则返回原因（ERR 的 why=）：empty（second 段是空的）、too-large、not-pe、
 * bad-pe（不是 ARM64 的 EFI 程序）、no-marker（没有这一版第一级认得的标记） */
const char *gk3w_s2_check(const gk3_bootimg *b, const uint8_t *s, char *ver);
/* 安装时 gk3w_s2_check 不通过：ERR bootimg-no-gk3boot why=<原因> 的 `!!` 说明 */
#define GK3W_BOOTIMG_NO_GK3BOOT                                                                                            \
    "boot.img has no gk3boot second stage that this installer's first stage accepts (in its second section); the first " \
    "stage would refuse to boot Android from it (disk not touched)"

/* 读整块盘：off 起 len 字节到 buf（off 与 len 是 4096 的倍数加上分区的起点，buf 按 4096 对齐），0 成功 */
typedef int (*gk3w_disk_read_fn)(void *ctx, uint64_t off, void *buf, size_t len);
/* 盘上一个 boot 分区（起点 base、大小 bytes 字节）里的第二级：读头（前 4 KiB）按分区大小解析，再读 second 段。返回值同
 * gk3w_s2_check，另有 header（头解析不了）、read（读不了）与 nomem */
const char *gk3w_s2_check_part(gk3w_disk_read_fn rd, void *ctx, uint64_t base, uint64_t bytes, char *ver);
/* 只换启动管理器之前：盘上的 boot_a、boot_b（起点 base[k]、大小 bytes[k] 字节）里各有没有第一级认得的第二级
 * （gk3w_s2_check_part）。结果写进 why[k]（NULL = 有，版本串在 ver[k]）。有一槽就够：第一级把没有第二级的那一槽标为
 * 不可启动，换到另一槽。两槽都没有时换上第一级之后 Android 就起不来了（第一级走终止路径）：报 ERR boot-no-gk3boot
 * boot_a=<原因> boot_b=<原因>（touched 照 t），返回 -1 */
int gk3w_s2_check_slots(gk3w_disk_read_fn rd, void *ctx, const uint64_t base[2], const uint64_t bytes[2], const char *why[2],
                        char ver[2][GK3_S2_VER_MAX + 1], gk3w_touched t);

/* install-artifacts.sha256 里 name 那一行的 sha256（小写 hex）；没有返回 -1 */
int gk3w_manifest_hash(const uint8_t *m, size_t len, const char *name, char out[65]);

typedef struct {
    void *ctx;
    /* 读最多 cap 字节；返回读到的字节数，0 = 文件尾，< 0 = 读错 */
    long (*read)(void *ctx, uint8_t *buf, size_t cap);
    uint64_t size;              /* 文件总长（进度用，必须非零） */
} gk3w_reader;

/* 把 sparse 镜像（zst = 1 时先 zstd 解码）展开写到 sink；sink 为 NULL 时只校验（动盘之前的完整试解）。
 * limit：展开后不得超过的字节数。prog = 1 时按读入的压缩字节在 stderr 上报 `PROGRESS 30→70 write-super`。
 * 返回 0 成功；失败时 *why 是原因（英文代码，进 ERR 的 why=）。*blk_sz（可为 NULL）是镜像的块大小。 */
int gk3w_image_run(const gk3w_reader *r, int zst, uint64_t limit, const gk3w_sparse_sink *sink, int prog, const char **why,
                   uint32_t *blk_sz);

/* 按 4096 对齐分配（无缓冲 I/O 的缓冲区）与释放 */
void *gk3w_aligned_alloc(size_t n);
void gk3w_aligned_free(void *p);

#endif
